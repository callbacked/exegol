# exegol

<img width="640" height="311" alt="image" src="https://github.com/user-attachments/assets/c2fc9843-8a91-4c83-92b4-a64a21d6f355" />


temp root for the meta quest 3 on build `53145330047400520`, kernel `5.10.252-g7372e2d97607`, android 14.

i made it to unlock my own quest 3 on this build with [quest3unlocker](https://github.com/GoshaByte/Quest3Unlocker). quest3unlocker did not support build 474 yet, and its rpmb and keymaster unlock steps need root first. exegol is the temp root stage that fills that gap.

exegol gives an unprivileged adb shell a uid 0 command channel on the running headset. the root lasts until reboot. for bootloader unlock and persistent root, use the [quest3unlocker build-474 fork](https://github.com/callbacked/Quest3Unlocker).

<strong><ins>i tested it on my own quest 3 (<code>eureka</code>, slot <code>_b</code>), so ymmv.</ins></strong>

i did all of this on a macbook. other platforms may need small adjustments.

## warnings

- use only on a headset you own.
- exegol does not wipe data. if you use quest3unlocker for a first bootloader unlock, that step wipes `metadata`, `userdata`, and `vision`. back up first.
- a failed run can panic and reboot the headset. reboot and try again.
- the root payload writes `0` to `/sys/fs/selinux/enforce`.

## how it works

exegol uses a missing check in `io_wqe_remove_pending()`. the upstream fix is [commit `eb6ed6cb33d2`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?id=eb6ed6cb33d2d4163e1b190b660d37cb701c09f3), merged in 5.10.258. the bug leaves a stale `hash_tail[0]` pointer. exegol uses that pointer to run one io_uring request twice, which drops one extra `percpu_ref_put()` on a live `io_rsrc_node`.

the node is then freed while a blocked request still points at it. a blocked `sendmsg` control buffer takes the freed memory. a fake `percpu_ref` and `delayed_work` call `call_usermodehelper_exec_work()`. its init callback, `umh_pipe_setup()`, writes a pipe file pointer over `selinux_state.enforcing`. the low byte is zero, so selinux becomes permissive. the helper then runs `rootpayload` as uid 0.

details are in [WRITEUP.md](WRITEUP.md).

## requirements

- quest 3 on build `53145330047400520`, kernel `5.10.252-g7372e2d97607`
- the script checks model, device, build, and kernel, and stops if the shell is already root
- usb debugging enabled and authorized
- `adb`
- docker, or an `aarch64-linux-gnu-gcc` cross compiler

other builds have different symbols and may not have this bug.

## build

```sh
cd exegol
./scripts/build.sh
```

this writes static arm64 binaries to `bin/`.

## run

connect the headset, keep it awake, then run:

```sh
./scripts/run_root.sh
```

or pass a serial:

```sh
./scripts/run_root.sh YOUR_SERIAL
```

the script pushes the binaries, creates bucket files, finds a bucket-0 inode, starts the exploit, and waits for root. keep `rsrc_exploit` running while you use the temp root.

## root command channel

`/data/local/tmp/su` runs a script from stdin through the root payload.

```sh
printf 'id; cat /sys/fs/selinux/enforce\n' | adb shell /data/local/tmp/su
```

a good run writes `/data/local/tmp/q3rootproof` and `/data/local/tmp/exegol.log`.

## quest3unlocker

run the [quest3unlocker build-474 fork](https://github.com/callbacked/Quest3Unlocker) while exegol is active. it sets rpmb ovr0 to `0x1f`, patches `/system`, flashes `boot_b`, `vbmeta_b`, and `vbmeta_system_b`, and wipes `metadata`, `userdata`, and `vision`. after reboot, root comes from the patched `build.prop` and `init`.

## troubleshooting

- `bucket-0 search failed`: the hash changes every boot. run it again or reboot.
- `root did not appear`: check `/data/local/tmp/exegol.log`. reboot and retry.
- device reboots mid-run: wait for android, then run it again.

## files

```text
src/rsrc_exploit.c   io_uring chain and fake kernel objects
src/iowq_oracle.c    bucket-0 inode search
src/rootpayload.c    uid 0 payload and command loop
src/su.c             client for the command loop
scripts/build.sh     arm64 static build
scripts/run_root.sh  device setup and launcher
```

## credit

the upstream fix for the io_uring bug is [this commit](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/commit/?id=eb6ed6cb33d2d4163e1b190b660d37cb701c09f3). the rpmb unlock and boot fix come from [quest3unlocker](https://github.com/GoshaByte/Quest3Unlocker) and its upstream research.

## agent prompt

<details>
<summary>copy this into your coding agent</summary>

```text
read this repo first, especially README.md: https://github.com/callbacked/exegol

help me follow the documented instructions on my machine. check the requirements and prerequisites from the README, adapt the steps for my OS, then use the documented build and run commands. if something fails, read the error and the documented log before changing anything. follow the README steps and warnings, and ask me before doing anything outside them. if it succeeds, help me verify the result with the documented command and explain what is temporary. keep my device serial out of files and screenshots.
```
</details>
