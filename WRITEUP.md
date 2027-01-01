# exegol write-up

## what this is

exegol is a temp root for the meta quest 3 on build `53145330047400520`, kernel `5.10.252-g7372e2d97607`. it starts from an unprivileged adb shell.

tested on `eureka`, slot `_b`, android 14, display `UP1A.231005.007.A1`, with `CONFIG_CFI_CLANG=y`, `CONFIG_DEBUG_LIST=y`, and 6 cpus.

## bug

the upstream fix for the missing check in `io_wq_remove_pending()` is [this commit](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?id=eb6ed6cb33d2d4163e1b190b660d37cb701c09f3):

```text
io-wq: check that the predecessor is hashed in io_wq_remove_pending()
```

when a cancelled hashed work item is the tail of its hash bucket, `io_wq_remove_pending()` updates `wq->hash_tail[]`. it checks if the previous item in `acct->work_list` has the same hash. it never checks if that previous item is hashed. non-hashed work reads as hash 0, so a bucket-0 work item can leave `hash_tail[0]` pointing at a non-hashed request.

non-hashed work leaves through the fast path in `io_get_next_work()`. that path does not clear `hash_tail[]`. after the non-hashed request is freed, `hash_tail[0]` still points at it. the io-wq lives on the task, so it survives ring close.

exegol uses that stale list state to run a request twice. the second run calls `io_dismantle_req()` again and drops one extra reference on the request's `io_rsrc_node`.

## chain

### 1. bucket-0 inode

the io-wq hash for a regular file comes from its inode. inode addresses change every boot, so exegol finds a bucket-0 file each time.

`iowq_oracle` blocks the only bound worker with an `OPENAT` on a read-leased file. it queues a pending nop, then a hashed bucket candidate write. it cancels the write, releases the lease, finishes the nop, and sends a second write to the same inode. if the inode is bucket 0, the second write stays pending. a 100 ms cqe timeout marks it.

### 2. run one request twice

the exploit uses a 256-entry ring and both bound and unbound work:

- `u` is a blocked pipe read in an unbound worker.
- `a` is a blocked fixed-file pipe read in an unbound worker. it holds an `io_rsrc_node` reference.
- three bound workers block on leased files.
- the bucket-0 write is cancelled behind a pending nop.
- a freed request slot is reused for a new hashed request `h1`.
- the unbound list is left with a stale pointer to `h1`.
- `h1`'s slot is reused for a fixed-file fadvise request.
- when `u` finishes, the stale unbound pointer runs that fadvise request a second time.

the fadvise request takes one `io_rsrc_node` reference at submit and drops it on first completion. the second run drops it again. that is the extra put.

### 3. free the node

`a` is still blocked and still holds its pointer to the node.

exegol updates the fixed-file slot used by the fadvise requests. the update switches the ring's resource node and drops the initial node reference. the extra put cancels the remaining live reference, so the node releases while `a` still points at it.

`io_rsrc_node_ref_zero()` marks the node done and queues `io_rsrc_put_work`. that work calls `kfree()` after one second.

### 4. leaks

exegol reads the raw tracefs buffer. it enables `kmalloc`, `kfree`, and page events through the `rss_stat` trigger.

- a posix timer allocation gives the kaslr slide
- the `kmalloc` event for the node gives its address
- the timer allocations give the fixed image base
- a faulted user page gives an order-0 pfn, so the direct-map alias is `rg_base + (pfn << 12)`

exegol tracks the node from `io_uring_setup()`. file registration allocates a second backup node. live requests use the setup node.

### 5. reclaim

the freed node is 72 bytes in `kmalloc-128`. exegol blocks 1536 threads on 48 filled unix stream sockets. each thread sends a 128-byte control buffer with `sendmsg()` and blocks on a full socket.

the control buffer starts with user data, so it can hold a fake `io_rsrc_node`. fill the sockets with one-byte writes. 4 kb writes leave room for the test message, so some threads return early and free the buffer. a raw `kmalloc` event confirms that a control buffer reused the freed node address.

### 6. cfi and debug_list

the fake node has:

- `refs.percpu_count_ptr = 33` for atomic mode
- `refs.data` pointing at a fake `percpu_ref_data` in the user page
- `count = 1`
- `release` set to the `.cfi_jt` address of `io_rsrc_node_ref_zero`

the callback needs the `.cfi_jt` address. with `CONFIG_CFI_CLANG`, indirect callbacks point at jump-table entries. a direct function address fails the cfi check.

`CONFIG_DEBUG_LIST` checks both neighbors before a list delete. the fake list entry points at a scratch address in the user page. that address already contains the entry pointer, so the `next->prev == entry` check passes. the delete writes the chosen value to the scratch address.

the fake `rsrc_ref_list` has one entry. `llist_add()` adds it to an empty `rsrc_put_llist`, so `first_add` is true. the fake `io_rsrc_data` sets `quiesce = 1`, which makes the work delay zero.

### 7. fake work

the fake `io_ring_ctx` puts `rsrc_put_work` in the user page. the release calls:

```text
mod_delayed_work_on(WORK_CPU_UNBOUND, system_wq, &ctx->rsrc_put_work, 0)
```

the fake `work_struct.func` is the `.cfi_jt` address of `call_usermodehelper_exec_work`. the fake `delayed_work` and `subprocess_info` share memory. the `path` field overlaps `timer.entry.pprev`, so it must stay null until the work is queued. a polling thread waits for the `WORK_STRUCT_PWQ` bit in `work.data`, then writes the path.

### 8. selinux

the fake `subprocess_info` uses `umh_pipe_setup` as its init callback. that function treats `info->data` as a `coredump_params` pointer and writes:

```text
cp->file = files[1];
```

exegol sets `info->data` to `&selinux_state.enforcing - 0x10`. this puts a pipe `struct file *` over `selinux_state.enforcing`. the pointer is aligned, so its low byte is zero. that makes `enforcing` false. nearby state bytes change too, but this one byte is enough for selinux checks to return permissive.

this path does not call `call_usermodehelper_setup()`. the empty `CONFIG_STATIC_USERMODEHELPER_PATH` does not replace the path. the fake object supplies its own path, argv, and envp. the helper calls `kernel_execve()` on `/data/local/tmp/rootpayload`.

### 9. root payload

`rootpayload` runs as uid 0 with full capabilities in the kernel domain. it joins the init mount namespace with `setns()` on `/proc/1/ns/mnt`, since the usermode helper starts without some apex mounts. it writes `0` to `/sys/fs/selinux/enforce` and loops on the `q3root.sh` command channel.

the separate [quest3unlocker](https://github.com/GoshaByte/Quest3Unlocker) build-474 patch uses this root. it sets rpmb ovr0 flags from `0x1c` to `0x1f`, patches four `/system` blocks for the fbe boot fix and debug properties, flashes `boot_b`, `vbmeta_b`, and `vbmeta_system_b`, and wipes `metadata`, `userdata`, and `vision`. after reboot, `ro.secure=0` and `ro.debuggable=1` make `adbd` run as root.

## limits

- this needs the exact build and kernel symbols
- it needs writable tracefs
- heap reclaim can fail and panic the headset
- it holds 1536 blocked threads and must stay running
- first unlock wipes user data
- the payload leaves selinux permissive

## notes

the io-wq bug is fixed by an upstream linux stable commit. no cve is listed in the upstream entry. the selinux step uses `umh_pipe_setup()` and is part of this chain. it is not a separate selinux policy bug. it is a controlled kernel write that turns off enforcement.

the rpmb ovr0 rop and flash flow come from [quest3unlocker](https://github.com/GoshaByte/Quest3Unlocker) and its upstream research. public cves used by lantern ([cve-2026-98260](https://osv.dev/vulnerability/CVE-2026-98260), [cve-2026-52910](https://osv.dev/vulnerability/CVE-2026-52910)) are unrelated.
