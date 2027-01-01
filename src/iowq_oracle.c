#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#define __NR_io_uring_enter 426
#define __NR_io_uring_register 427
#endif

struct ring {
    int fd;
    unsigned *sq_head, *sq_tail, *sq_mask, *sq_entries, *sq_flags, *sq_dropped, *sq_array;
    unsigned *cq_head, *cq_tail, *cq_mask, *cq_entries, *cq_overflow;
    struct io_uring_sqe *sqes;
    struct io_uring_cqe *cqes;
    void *sq_ring;
    void *cq_ring;
    size_t sq_ring_sz;
    size_t cq_ring_sz;
};

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int ring_setup(struct ring *r, unsigned entries) {
    struct io_uring_params p;
    memset(&p, 0, sizeof(p));
    r->fd = syscall(__NR_io_uring_setup, entries, &p);
    if (r->fd < 0) {
        perror("io_uring_setup");
        return -1;
    }
    r->sq_ring_sz = p.sq_off.array + p.sq_entries * sizeof(unsigned);
    r->cq_ring_sz = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe);
    if (p.features & IORING_FEAT_SINGLE_MMAP) {
        size_t sz = r->sq_ring_sz > r->cq_ring_sz ? r->sq_ring_sz : r->cq_ring_sz;
        r->sq_ring = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE,
                          r->fd, IORING_OFF_SQ_RING);
        if (r->sq_ring == MAP_FAILED) { perror("mmap sq"); return -1; }
        r->cq_ring = r->sq_ring;
    } else {
        r->sq_ring = mmap(NULL, r->sq_ring_sz, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_SQ_RING);
        r->cq_ring = mmap(NULL, r->cq_ring_sz, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_CQ_RING);
        if (r->sq_ring == MAP_FAILED || r->cq_ring == MAP_FAILED) {
            perror("mmap ring");
            return -1;
        }
    }
    r->sq_head = (unsigned *)((char *)r->sq_ring + p.sq_off.head);
    r->sq_tail = (unsigned *)((char *)r->sq_ring + p.sq_off.tail);
    r->sq_mask = (unsigned *)((char *)r->sq_ring + p.sq_off.ring_mask);
    r->sq_entries = (unsigned *)((char *)r->sq_ring + p.sq_off.ring_entries);
    r->sq_flags = (unsigned *)((char *)r->sq_ring + p.sq_off.flags);
    r->sq_dropped = (unsigned *)((char *)r->sq_ring + p.sq_off.dropped);
    r->sq_array = (unsigned *)((char *)r->sq_ring + p.sq_off.array);
    r->cq_head = (unsigned *)((char *)r->cq_ring + p.cq_off.head);
    r->cq_tail = (unsigned *)((char *)r->cq_ring + p.cq_off.tail);
    r->cq_mask = (unsigned *)((char *)r->cq_ring + p.cq_off.ring_mask);
    r->cq_entries = (unsigned *)((char *)r->cq_ring + p.cq_off.ring_entries);
    r->cq_overflow = (unsigned *)((char *)r->cq_ring + p.cq_off.overflow);
    r->cqes = (struct io_uring_cqe *)((char *)r->cq_ring + p.cq_off.cqes);
    r->sqes = mmap(NULL, p.sq_entries * sizeof(struct io_uring_sqe),
                   PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE,
                   r->fd, IORING_OFF_SQES);
    if (r->sqes == MAP_FAILED) { perror("mmap sqes"); return -1; }
    printf("setup entries=%u sq=%u cq=%u single=%d\n", entries, p.sq_entries,
           p.cq_entries, !!(p.features & IORING_FEAT_SINGLE_MMAP));
    return 0;
}

static int submit_sqe(struct ring *r, const struct io_uring_sqe *in) {
    unsigned tail = *r->sq_tail;
    unsigned idx = tail & *r->sq_mask;
    r->sqes[idx] = *in;
    r->sq_array[idx] = idx;
    __sync_synchronize();
    *r->sq_tail = tail + 1;
    int ret = syscall(__NR_io_uring_enter, r->fd, 1, 0, 0, NULL, 0);
    if (ret < 0) {
        fprintf(stderr, "enter submit: %s\n", strerror(errno));
        return -1;
    }
    return ret;
}

static int drain_cq(struct ring *r, int verbose) {
    unsigned head = *r->cq_head;
    unsigned tail = *r->cq_tail;
    while (head != tail) {
        struct io_uring_cqe *cqe = &r->cqes[head & *r->cq_mask];
        if (verbose) printf("cqe user=%#llx res=%d flags=%u\n",
                            (unsigned long long)cqe->user_data, cqe->res, cqe->flags);
        head++;
    }
    __sync_synchronize();
    *r->cq_head = head;
    return 0;
}

static uint64_t g_seen_ud[128];
static int g_seen_res[128];
static int g_seen_n;

static int seen_take(uint64_t want, int *res_out) {
    for (int i=0;i<g_seen_n;i++) {
        if (g_seen_ud[i]==want) {
            if (res_out) *res_out=g_seen_res[i];
            g_seen_ud[i]=g_seen_ud[g_seen_n-1];
            g_seen_res[i]=g_seen_res[g_seen_n-1];
            g_seen_n--;
            return 1;
        }
    }
    return 0;
}

static void seen_put(uint64_t ud, int res) {
    if (g_seen_n < (int)(sizeof(g_seen_ud)/sizeof(g_seen_ud[0]))) {
        g_seen_ud[g_seen_n]=ud; g_seen_res[g_seen_n]=res; g_seen_n++;
    }
}

static int wait_for_cqe(struct ring *r, uint64_t want, int timeout_ms, int *res_out) {
    if (seen_take(want, res_out)) return 1;
    uint64_t end = now_ns() + (uint64_t)timeout_ms * 1000000ull;
    for (;;) {
        unsigned head = *r->cq_head;
        unsigned tail = *r->cq_tail;
        while (head != tail) {
            struct io_uring_cqe *cqe = &r->cqes[head & *r->cq_mask];
            uint64_t ud = cqe->user_data;
            int res = cqe->res;
            head++;
            __sync_synchronize();
            *r->cq_head = head;
            if (ud == want) {
                if (res_out) *res_out = res;
                return 1;
            }
            seen_put(ud, res);
        }
        if (now_ns() >= end) return 0;
        syscall(__NR_io_uring_enter, r->fd, 0, 0, 0, NULL, 0);
        usleep(200);
    }
}


static int reg_max_workers(struct ring *r, unsigned bound, unsigned unbound) {
    unsigned vals[2] = { bound, unbound };
    int ret = syscall(__NR_io_uring_register, r->fd,
                      IORING_REGISTER_IOWQ_MAX_WORKERS, vals, 2);
    if (ret < 0) { fprintf(stderr, "reg max: %s\n", strerror(errno)); return -1; }
    return 0;
}

static int test_file(const char *path, const char *leasepath) {
    struct ring r;
    memset(&r,0,sizeof(r));
    if (ring_setup(&r,64)<0) return 10;
    if (reg_max_workers(&r,1,1)<0) return 10;
    int ffd=open(path,O_RDWR|O_CLOEXEC);
    int lfd=open(leasepath,O_RDONLY|O_CLOEXEC);
    if (ffd<0 || lfd<0) { perror("open"); return 10; }
    char buf[4096]; memset(buf,'C',sizeof(buf));
    struct io_uring_sqe sqe;
    const uint64_t B0=0x100, PN=0x200, X=0x300, CX=0x400, H2=0x500;
    int res=0;
    if (fcntl(lfd,F_SETLEASE,F_RDLCK)<0) { perror("setlease"); return 10; }
    memset(&sqe,0,sizeof(sqe));
    sqe.opcode=IORING_OP_OPENAT; sqe.flags=IOSQE_ASYNC; sqe.fd=AT_FDCWD;
    sqe.addr=(uint64_t)(uintptr_t)leasepath; sqe.open_flags=O_WRONLY|O_CLOEXEC;
    sqe.user_data=B0;
    if (submit_sqe(&r,&sqe)<0) return 10;
    memset(&sqe,0,sizeof(sqe));
    sqe.opcode=IORING_OP_NOP; sqe.flags=IOSQE_ASYNC; sqe.user_data=PN;
    if (submit_sqe(&r,&sqe)<0) return 10;
    memset(&sqe,0,sizeof(sqe));
    sqe.opcode=IORING_OP_WRITE; sqe.flags=IOSQE_ASYNC; sqe.fd=ffd;
    sqe.addr=(uint64_t)(uintptr_t)buf; sqe.len=sizeof(buf); sqe.user_data=X;
    if (submit_sqe(&r,&sqe)<0) return 10;
    memset(&sqe,0,sizeof(sqe));
    sqe.opcode=IORING_OP_ASYNC_CANCEL; sqe.addr=X; sqe.user_data=CX;
    if (submit_sqe(&r,&sqe)<0) return 10;
    if (!wait_for_cqe(&r,CX,1000,&res)) { printf("CX timeout\n"); return 10; }
    printf("CX res=%d\n",res);
    if (fcntl(lfd,F_SETLEASE,F_UNLCK)<0) { perror("unlock"); return 10; }
    if (!wait_for_cqe(&r,B0,2000,&res)) { printf("B0 timeout\n"); return 10; }
    printf("B0 res=%d\n",res); if (res>=0) close(res);
    if (!wait_for_cqe(&r,PN,2000,&res)) { printf("PN timeout\n"); return 10; }
    printf("PN res=%d\n",res);
    memset(&sqe,0,sizeof(sqe));
    sqe.opcode=IORING_OP_WRITE; sqe.flags=IOSQE_ASYNC; sqe.fd=ffd;
    sqe.addr=(uint64_t)(uintptr_t)buf; sqe.len=sizeof(buf); sqe.user_data=H2;
    if (submit_sqe(&r,&sqe)<0) return 10;
    int got=wait_for_cqe(&r,H2,100,&res);
    printf("H2 got=%d res=%d\n",got,res);
    close(lfd); close(ffd); close(r.fd);
    return got ? 10 : 20;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGIO, SIG_IGN);
    if (argc < 2) {
        fprintf(stderr, "usage: %s prefix leasefile [count]\n", argv[0]);
        return 2;
    }
    if (argc == 2) {
        int rc = test_file(argv[1], "/data/local/tmp/iowq_lease");
        return rc;
    }
    if (argc == 3) {
        int rc = test_file(argv[1], argv[2]);
        printf("single rc=%d\n", rc);
        return rc;
    }
    int count = atoi(argv[3]);
    char path[256];
    for (int i=0;i<count;i++) {
        snprintf(path,sizeof(path),"%s%04d",argv[1],i);
        int rc=test_file(path,argv[2]);
        if (rc==20) { printf("FOUND %s\n",path); return 77; }
    }
    printf("none\n");
    return 10;
}
