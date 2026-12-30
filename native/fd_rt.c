/* flydroid guest runtime: ELF loader, path/uid rewrite, isolated binder.
 * Original code. SPDX-License-Identifier: Apache-2.0
 *
 * Usage:
 *   fd_rt <root> --binderd
 *   fd_rt <root> <guest-program> [args...]
 */
#define _GNU_SOURCE
#include "fd_binder.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <ucontext.h>
#include <unistd.h>

#if defined(__aarch64__)
#define NR_openat 56
#define NR_close 57
#define NR_ioctl 29
#define NR_mmap 222
#define NR_munmap 215
#define NR_execve 221
#define NR_getuid 174
#define NR_geteuid 175
#define NR_getgid 176
#define NR_getegid 177
#define NR_setuid 146
#define NR_setgid 144
#define NR_faccessat 48
#define NR_newfstatat 79
#define NR_readlinkat 78
#define NR_mkdirat 34
#define NR_unlinkat 35
#define NR_renameat 38
#define NR_symlinkat 36
#define NR_faccessat2 439
#define NR_statx 291
#define NR_openat2 437
#define NR_mount 40
#define NR_umount2 39
#define NR_chroot 51
#define NR_reboot 142
#elif defined(__x86_64__)
#define NR_open 2
#define NR_openat 257
#define NR_close 3
#define NR_ioctl 16
#define NR_mmap 9
#define NR_munmap 11
#define NR_execve 59
#define NR_getuid 102
#define NR_geteuid 107
#define NR_getgid 104
#define NR_getegid 108
#define NR_setuid 105
#define NR_setgid 106
#define NR_faccessat 269
#define NR_newfstatat 262
#define NR_readlinkat 267
#define NR_mkdirat 258
#define NR_unlinkat 263
#define NR_renameat 264
#define NR_symlinkat 266
#define NR_faccessat2 439
#define NR_statx 332
#define NR_openat2 437
#define NR_mount 165
#define NR_umount2 166
#define NR_chroot 161
#define NR_reboot 169
#else
#error unsupported arch
#endif

static char g_root[512];
static char g_rt[512];
static uid_t g_uid = 0, g_euid = 0, g_gid = 0, g_egid = 0;

/* Syscalls reissued by the SIGSYS handler must come from this stub.
 * The seccomp filter allows this address range so the handler does not trap itself. */
long fd_raw_syscall(long n, long a, long b, long c, long d, long e, long f);
extern char fd_raw_syscall_end[];

#if defined(__aarch64__)
__asm__(
".text\n"
".global fd_raw_syscall\n"
"fd_raw_syscall:\n"
"  mov x8, x0\n"
"  mov x0, x1\n"
"  mov x1, x2\n"
"  mov x2, x3\n"
"  mov x3, x4\n"
"  mov x4, x5\n"
"  mov x5, x6\n"
"  svc #0\n"
"  ret\n"
".global fd_raw_syscall_end\n"
"fd_raw_syscall_end:\n"
);
#elif defined(__x86_64__)
__asm__(
".text\n"
".global fd_raw_syscall\n"
"fd_raw_syscall:\n"
"  mov %rdi, %rax\n"
"  mov %rsi, %rdi\n"
"  mov %rdx, %rsi\n"
"  mov %rcx, %rdx\n"
"  mov %r8, %r10\n"
"  mov %r9, %r8\n"
"  mov 8(%rsp), %r9\n"
"  syscall\n"
"  ret\n"
".global fd_raw_syscall_end\n"
"fd_raw_syscall_end:\n"
);
#endif

static long raw6(long n, long a, long b, long c, long d, long e, long f) {
    return fd_raw_syscall(n, a, b, c, d, e, f);
}

static int starts_with(const char *s, const char *p) {
    size_t n = strlen(p);
    return strncmp(s, p, n) == 0 && (s[n] == 0 || s[n] == '/');
}

static int resolve_guest(const char *guest, char *out, size_t out_len) {
    /* Resolve absolute guest symlinks inside the sandbox. The host kernel would
     * otherwise follow an absolute target such as /apex/... onto the host root. */
    char pending[1024];
    char built[1024];
    snprintf(pending, sizeof(pending), "%s", guest);
    for (int depth = 0; depth < 40; depth++) {
        built[0] = 0;
        size_t bl = 0;
        const char *p = pending;
        if (*p == '/') p++;
        int restarted = 0;
        while (*p) {
            const char *slash = strchr(p, '/');
            size_t n = slash ? (size_t)(slash - p) : strlen(p);
            if (n == 0) { p++; continue; }
            if (n == 1 && p[0] == '.') { p += slash ? n + 1 : n; continue; }
            if (bl + n + 2 >= sizeof(built)) return -1;
            built[bl++] = '/';
            memcpy(built + bl, p, n);
            bl += n;
            built[bl] = 0;
            char host[1200];
            snprintf(host, sizeof(host), "%s%s", g_root, built);
            struct stat sb;
            long rc = raw6(NR_newfstatat, AT_FDCWD, (long)host, (long)&sb, AT_SYMLINK_NOFOLLOW, 0, 0);
            if (rc == 0 && S_ISLNK(sb.st_mode)) {
                char target[1024];
                long tn = raw6(NR_readlinkat, AT_FDCWD, (long)host, (long)target, sizeof(target) - 1, 0, 0);
                if (tn < 0) return -1;
                target[tn] = 0;
                char next[1024];
                const char *rest = slash ? slash : "";
                if (target[0] == '/') snprintf(next, sizeof(next), "%s%s", target, rest);
                else {
                    char parent[1024];
                    snprintf(parent, sizeof(parent), "%s", built);
                    char *cut = strrchr(parent, '/');
                    if (cut) *cut = 0;
                    snprintf(next, sizeof(next), "%s/%s%s", parent, target, rest);
                }
                snprintf(pending, sizeof(pending), "%s", next);
                restarted = 1;
                break;
            }
            p += slash ? n + 1 : n;
        }
        if (!restarted) {
            if (snprintf(out, out_len, "%s%s", g_root, built[0] ? built : "") >= (int)out_len) return -1;
            return 0;
        }
    }
    return -1;
}

static void guest_path(const char *in, char *out, size_t out_len) {
    if (!in || in[0] != '/') {
        snprintf(out, out_len, "%s", in ? in : "");
        return;
    }
    if (starts_with(in, "/proc/self") || starts_with(in, "/proc/thread-self") || starts_with(in, "/dev/fd")
        || starts_with(in, g_root)) {
        snprintf(out, out_len, "%s", in);
        return;
    }
    /* Host character devices. The guest copies under root/dev are empty files. */
    if (!strcmp(in, "/dev/null") || !strcmp(in, "/dev/zero") || !strcmp(in, "/dev/urandom")
        || !strcmp(in, "/dev/random") || !strcmp(in, "/dev/ashmem")) {
        snprintf(out, out_len, "%s", in);
        return;
    }
    static const char *roots[] = {
        "/system", "/system_ext", "/product", "/vendor", "/odm", "/apex", "/data",
        "/mnt", "/linkerconfig", "/metadata", "/debug_ramdisk", "/second_stage_resources",
        "/cache", "/storage", "/sdcard", "/config", "/acct", "/oem", "/postinstall",
        "/dev", "/sys", "/proc", "/bin", NULL
    };
    for (int i = 0; roots[i]; i++) {
        if (starts_with(in, roots[i])) {
            if (resolve_guest(in, out, out_len)) snprintf(out, out_len, "%s%s", g_root, in);
            return;
        }
    }
    if (!strcmp(in, "/")) {
        snprintf(out, out_len, "%s", g_root);
        return;
    }
    snprintf(out, out_len, "%s", in);
}

static int is_binder_path(const char *p) {
    return p && (!strcmp(p, "/dev/binder") || !strcmp(p, "/dev/hwbinder") || !strcmp(p, "/dev/vndbinder")
        || !strcmp(p, "/dev/binderfs/binder"));
}

static long handle_open_path(int dirfd, const char *path, int flags, int mode) {
    if (path && path[0] == '/' && is_binder_path(path)) {
        int fd = fd_binder_open(g_root, path);
        return fd < 0 ? -ENOENT : fd;
    }
    char real[1024];
    guest_path(path, real, sizeof(real));
    return raw6(NR_openat, dirfd, (long)real, flags, mode, 0, 0);
}

static long dispatch(long nr, long *a) {
    char real[1024];
    switch (nr) {
    case NR_getuid: return g_uid;
    case NR_geteuid: return g_euid;
    case NR_getgid: return g_gid;
    case NR_getegid: return g_egid;
    case NR_setuid: g_uid = g_euid = (uid_t)a[0]; return 0;
    case NR_setgid: g_gid = g_egid = (gid_t)a[0]; return 0;
#ifdef NR_open
    case NR_open:
        return handle_open_path(AT_FDCWD, (const char *)a[0], (int)a[1], (int)a[2]);
#endif
    case NR_openat:
        return handle_open_path((int)a[0], (const char *)a[1], (int)a[2], (int)a[3]);
    case NR_faccessat:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_faccessat, a[0], (long)real, a[2], a[3], 0, 0);
    case NR_faccessat2:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_faccessat2, a[0], (long)real, a[2], a[3], 0, 0);
    case NR_newfstatat:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_newfstatat, a[0], (long)real, a[2], a[3], 0, 0);
    case NR_statx:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_statx, a[0], (long)real, a[2], a[3], a[4], 0);
    case NR_openat2: {
        const uint64_t *how = (const uint64_t *)a[2];
        int flags = how ? (int)how[0] : 0;
        int mode = how ? (int)how[1] : 0;
        return handle_open_path((int)a[0], (const char *)a[1], flags, mode);
    }
    case NR_readlinkat:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_readlinkat, a[0], (long)real, a[2], a[3], 0, 0);
    case NR_mkdirat:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_mkdirat, a[0], (long)real, a[2], 0, 0, 0);
    case NR_unlinkat:
        guest_path((const char *)a[1], real, sizeof(real));
        return raw6(NR_unlinkat, a[0], (long)real, a[2], 0, 0, 0);
    case NR_symlinkat: {
        char link[1024];
        guest_path((const char *)a[2], link, sizeof(link));
        return raw6(NR_symlinkat, a[0], a[1], (long)link, 0, 0, 0);
    }
    case NR_renameat: {
        char from[1024], to[1024];
        guest_path((const char *)a[1], from, sizeof(from));
        guest_path((const char *)a[3], to, sizeof(to));
        return raw6(NR_renameat, a[0], (long)from, a[2], (long)to, 0, 0);
    }
    case NR_ioctl:
        if (fd_binder_is_fd((int)a[0])) return fd_binder_ioctl((int)a[0], (unsigned long)a[1], (unsigned long)a[2]);
        return raw6(NR_ioctl, a[0], a[1], a[2], 0, 0, 0);
    case NR_mmap: {
        int fd = (int)a[4];
        if (fd >= 0 && fd_binder_is_fd(fd)) {
            void *m = fd_binder_mmap(fd, (unsigned long)a[1]);
            return m == MAP_FAILED ? -ENOMEM : (long)m;
        }
        return raw6(NR_mmap, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
    case NR_close:
        if (fd_binder_is_fd((int)a[0])) {
            fd_binder_close((int)a[0]);
            return 0;
        }
        return raw6(NR_close, a[0], 0, 0, 0, 0, 0);
    case NR_mount:
    case NR_umount2:
    case NR_chroot:
        return 0;
    case NR_reboot:
        _exit(0);
    case NR_execve: {
        const char *path = (const char *)a[0];
        char **argv = (char **)a[1];
        int argc = 0;
        while (argv && argv[argc]) argc++;
        char **nav = calloc((size_t)argc + 4, sizeof(char *));
        if (!nav) return -ENOMEM;
        nav[0] = g_rt;
        nav[1] = g_root;
        nav[2] = (char *)path;
        for (int i = 1; i < argc; i++) nav[2 + i] = argv[i];
        char *env_root = NULL;
        if (asprintf(&env_root, "FLYDROID_ROOT=%s", g_root) < 0) return -ENOMEM;
        char *envp[] = { env_root, (char *)"PATH=/system/bin:/vendor/bin", (char *)"ANDROID_ROOT=/system", NULL };
        return raw6(NR_execve, (long)g_rt, (long)nav, (long)envp, 0, 0, 0);
    }
    default:
        return raw6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
}

static void on_sigsys(int sig, siginfo_t *info, void *uctx) {
    (void)sig; (void)info;
    ucontext_t *uc = (ucontext_t *)uctx;
    long args[6];
#if defined(__aarch64__)
    long nr = (long)uc->uc_mcontext.regs[8];
    for (int i = 0; i < 6; i++) args[i] = (long)uc->uc_mcontext.regs[i];
    uc->uc_mcontext.regs[0] = (uint64_t)dispatch(nr, args);
#elif defined(__x86_64__)
    long nr = (long)uc->uc_mcontext.gregs[REG_RAX];
    args[0] = uc->uc_mcontext.gregs[REG_RDI];
    args[1] = uc->uc_mcontext.gregs[REG_RSI];
    args[2] = uc->uc_mcontext.gregs[REG_RDX];
    args[3] = uc->uc_mcontext.gregs[REG_R10];
    args[4] = uc->uc_mcontext.gregs[REG_R8];
    args[5] = uc->uc_mcontext.gregs[REG_R9];
    uc->uc_mcontext.gregs[REG_RAX] = dispatch(nr, args);
#endif
}

static int install_seccomp(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_sigsys;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    if (sigaction(SIGSYS, &sa, NULL)) return -1;

    int nrs[] = {
        NR_openat, NR_getuid, NR_geteuid, NR_getgid, NR_getegid, NR_setuid, NR_setgid,
        NR_faccessat, NR_faccessat2, NR_newfstatat, NR_statx, NR_openat2,
        NR_readlinkat, NR_mkdirat, NR_unlinkat, NR_symlinkat, NR_renameat,
        NR_ioctl, NR_mmap, NR_close, NR_mount, NR_umount2, NR_chroot, NR_reboot, NR_execve,
#ifdef NR_open
        NR_open,
#endif
    };
    int nn = (int)(sizeof(nrs) / sizeof(nrs[0]));
    /* filter: load nr; for each trapped nr, jeq trap; finally allow. Max insns generous. */
    struct sock_filter filt[256];
    uint64_t stub_lo = (uint64_t)(uintptr_t)fd_raw_syscall;
    uint64_t stub_hi = (uint64_t)(uintptr_t)fd_raw_syscall_end;
    int k = 0;
    /* Allow the handler's own syscall stub, identified by instruction pointer. */
    filt[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer) + 4);
    filt[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(stub_lo >> 32), 0, 4);
    filt[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer));
    filt[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)stub_lo, 0, 2);
    filt[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, (uint32_t)stub_hi, 1, 0);
    filt[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    filt[k++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    for (int i = 0; i < nn; i++) {
        filt[k++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)nrs[i], 0, 1);
        filt[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP);
    }
    filt[k++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog prog = { .len = (unsigned short)k, .filter = filt };
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return -1;
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) return -1;
    return 0;
}

typedef struct {
    uint8_t e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;

#define PT_LOAD 1
#define PT_INTERP 3
#define ET_DYN 3

typedef struct {
    uint64_t entry, base, phdr;
    uint16_t phnum;
    char interp[256];
} loaded_elf;

static int load_elf(const char *path, loaded_elf *out) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    Elf64_Ehdr eh;
    if (read(fd, &eh, sizeof(eh)) != (ssize_t)sizeof(eh) || memcmp(eh.e_ident, "\177ELF", 4)) {
        close(fd);
        return -1;
    }
    Elf64_Phdr *ph = calloc(eh.e_phnum, sizeof(Elf64_Phdr));
    if (!ph || pread(fd, ph, (size_t)eh.e_phnum * sizeof(Elf64_Phdr), (off_t)eh.e_phoff) < 0) {
        free(ph); close(fd); return -1;
    }
    uint64_t min_vaddr = UINT64_MAX, max_vaddr = 0;
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP && ph[i].p_filesz < sizeof(out->interp)) {
            pread(fd, out->interp, ph[i].p_filesz, (off_t)ph[i].p_offset);
            out->interp[sizeof(out->interp) - 1] = 0;
        }
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_vaddr < min_vaddr) min_vaddr = ph[i].p_vaddr;
        uint64_t end = ph[i].p_vaddr + ph[i].p_memsz;
        if (end > max_vaddr) max_vaddr = end;
    }
    if (min_vaddr == UINT64_MAX) { free(ph); close(fd); return -1; }
    uint64_t span = (max_vaddr - (min_vaddr & ~0xfffull) + 0xfffff) & ~0xfffffull;
    uint64_t base = 0;
    if (eh.e_type == ET_DYN) {
        void *hint = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (hint == MAP_FAILED) { free(ph); close(fd); return -1; }
        base = (uint64_t)hint;
    }
    for (int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        uint64_t vaddr = ph[i].p_vaddr + base;
        uint64_t page = vaddr & ~0xfffull;
        uint64_t off = vaddr - page;
        uint64_t map_len = (ph[i].p_memsz + off + 0xfff) & ~0xfffull;
        int prot = 0;
        if (ph[i].p_flags & 4) prot |= PROT_READ;
        if (ph[i].p_flags & 2) prot |= PROT_WRITE;
        if (ph[i].p_flags & 1) prot |= PROT_EXEC;
        void *m = mmap((void *)page, map_len, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (m == MAP_FAILED) { free(ph); close(fd); return -1; }
        if (ph[i].p_filesz) {
            if (pread(fd, (char *)m + off, ph[i].p_filesz, (off_t)ph[i].p_offset) < 0) {
                free(ph); close(fd); return -1;
            }
        }
        if (mprotect((void *)page, map_len, prot ? prot : PROT_READ)) {
            fprintf(stderr, "fd_rt: mprotect exec failed: %s\n", strerror(errno));
            free(ph); close(fd); return -1;
        }
        if (eh.e_phoff >= ph[i].p_offset && eh.e_phoff < ph[i].p_offset + ph[i].p_filesz) {
            out->phdr = vaddr + (eh.e_phoff - ph[i].p_offset);
        }
    }
    out->entry = eh.e_entry + base;
    out->base = base;
    out->phnum = eh.e_phnum;
    free(ph);
    close(fd);
    return 0;
}

void jump_to(uint64_t entry, uint64_t sp);

#if defined(__aarch64__)
__asm__(
".text\n"
".global jump_to\n"
"jump_to:\n"
"  mov sp, x1\n"
"  mov x29, xzr\n"
"  mov x30, xzr\n"
"  br x0\n"
);
#elif defined(__x86_64__)
__asm__(
".text\n"
".global jump_to\n"
"jump_to:\n"
"  mov %rsi, %rsp\n"
"  xor %rbp, %rbp\n"
"  jmp *%rdi\n"
);
#endif

static int run_probe(const char *root) {
    struct utsname uts;
    if (uname(&uts) == 0) fprintf(stderr, "kernel %s %s %s\n", uts.sysname, uts.release, uts.machine);
    char ctx[256] = {0};
    int cfd = open("/proc/self/attr/current", O_RDONLY);
    if (cfd >= 0) {
        ssize_t n = read(cfd, ctx, sizeof(ctx) - 1);
        close(cfd);
        if (n > 0) { ctx[n] = 0; fprintf(stderr, "selinux %s\n", ctx); }
    } else {
        fprintf(stderr, "selinux context unavailable: %s\n", strerror(errno));
    }
    int efd = open("/sys/fs/selinux/enforce", O_RDONLY);
    if (efd >= 0) {
        char b[8] = {0};
        if (read(efd, b, sizeof(b) - 1) > 0) fprintf(stderr, "selinux enforce %s", b);
        close(efd);
    } else {
        fprintf(stderr, "selinux enforce unreadable: %s\n", strerror(errno));
    }
    void *anon = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (anon == MAP_FAILED) fprintf(stderr, "anon mmap failed: %s\n", strerror(errno));
    else if (mprotect(anon, 4096, PROT_READ | PROT_EXEC)) fprintf(stderr, "anon execmem failed: %s\n", strerror(errno));
    else fprintf(stderr, "anon execmem ok\n");
    if (anon != MAP_FAILED) munmap(anon, 4096);

    char linker[1024];
    snprintf(linker, sizeof(linker), "%s/system/bin/bootstrap/linker64", root);
    if (access(linker, R_OK)) snprintf(linker, sizeof(linker), "%s/apex/com.android.runtime/bin/linker64", root);
    int lfd = open(linker, O_RDONLY);
    if (lfd < 0) fprintf(stderr, "guest linker unreadable %s: %s\n", linker, strerror(errno));
    else {
        void *fm = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, lfd, 0);
        if (fm == MAP_FAILED) fprintf(stderr, "guest file mmap exec failed: %s\n", strerror(errno));
        else { fprintf(stderr, "guest file mmap exec ok\n"); munmap(fm, 4096); }
        close(lfd);
    }
    if (install_seccomp()) fprintf(stderr, "seccomp SIGSYS trap failed: %s\n", strerror(errno));
    else fprintf(stderr, "seccomp SIGSYS trap installed\n");
    fprintf(stderr, "seccomp user-notify not used\n");
    fprintf(stderr, "runtime %s\n", g_rt);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: fd_rt ROOT PROGRAM [args...]\n");
        return 2;
    }
    snprintf(g_root, sizeof(g_root), "%s", argv[1]);
    ssize_t n = readlink("/proc/self/exe", g_rt, sizeof(g_rt) - 1);
    if (n < 0) snprintf(g_rt, sizeof(g_rt), "%s", argv[0]);
    else g_rt[n] = 0;

    if (!strcmp(argv[2], "--binderd")) return fd_binderd_main(g_root);
    if (!strcmp(argv[2], "--probe")) return run_probe(g_root);

    char prog[1024];
    guest_path(argv[2], prog, sizeof(prog));
    if (access(prog, R_OK)) snprintf(prog, sizeof(prog), "%s", argv[2]);

    loaded_elf prog_elf, interp_elf;
    memset(&prog_elf, 0, sizeof(prog_elf));
    memset(&interp_elf, 0, sizeof(interp_elf));
    if (load_elf(prog, &prog_elf)) {
        fprintf(stderr, "fd_rt: cannot load %s: %s\n", prog, strerror(errno));
        return 127;
    }
    uint64_t entry = prog_elf.entry;
    uint64_t at_base = 0;
    if (prog_elf.interp[0]) {
        char ip[1024];
        guest_path(prog_elf.interp, ip, sizeof(ip));
        if (access(ip, R_OK)) snprintf(ip, sizeof(ip), "%s", prog_elf.interp);
        if (load_elf(ip, &interp_elf)) {
            fprintf(stderr, "fd_rt: cannot load interpreter %s\n", ip);
            return 127;
        }
        entry = interp_elf.entry;
        at_base = interp_elf.base;
    }

    int gargc = argc - 2;
    if (gargc > 60) gargc = 60;
    size_t stack_size = 2 << 20;
    uint8_t *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED) return 127;
    uint8_t *sp = stack + stack_size;
    char *gargv[64];
    gargv[0] = argv[2];
    for (int i = 1; i < gargc; i++) gargv[i] = argv[i + 2];
    uint64_t argv_ptr[64];
    for (int i = gargc - 1; i >= 0; i--) {
        size_t len = strlen(gargv[i]) + 1;
        sp -= len;
        memcpy(sp, gargv[i], len);
        argv_ptr[i] = (uint64_t)sp;
    }
    uint8_t rnd[16];
    int rfd = open("/dev/urandom", O_RDONLY);
    if (rfd >= 0) { read(rfd, rnd, sizeof(rnd)); close(rfd); }
    sp -= 16;
    memcpy(sp, rnd, 16);
    uint64_t at_random = (uint64_t)sp;

    char envbuf[6][768];
    snprintf(envbuf[0], sizeof(envbuf[0]), "PATH=/system/bin:/vendor/bin");
    snprintf(envbuf[1], sizeof(envbuf[1]), "ANDROID_ROOT=/system");
    snprintf(envbuf[2], sizeof(envbuf[2]), "ANDROID_DATA=/data");
    snprintf(envbuf[3], sizeof(envbuf[3]),
             "LD_LIBRARY_PATH=%s/system/lib64:%s/system_ext/lib64:%s/product/lib64:%s/vendor/lib64:%s/odm/lib64:%s/apex/com.android.runtime/lib64/bionic:%s/apex/com.android.runtime/lib64",
             g_root, g_root, g_root, g_root, g_root, g_root, g_root);
    snprintf(envbuf[4], sizeof(envbuf[4]), "LD_CONFIG_FILE=%s/linkerconfig/ld.config.txt", g_root);
    snprintf(envbuf[5], sizeof(envbuf[5]), "FLYDROID_ROOT=%s", g_root);
    char preload[640];
    const char *hook = getenv("FLYDROID_HOOK");
    if (hook && hook[0]) snprintf(preload, sizeof(preload), "LD_PRELOAD=%s", hook);
    else {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s", g_rt);
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0;
        snprintf(preload, sizeof(preload), "LD_PRELOAD=%s/libfd_hook.so", dir);
    }
    uint64_t env_ptr[8];
    size_t plen = strlen(preload) + 1;
    sp -= plen;
    memcpy(sp, preload, plen);
    env_ptr[6] = (uint64_t)sp;
    for (int i = 5; i >= 0; i--) {
        size_t len = strlen(envbuf[i]) + 1;
        sp -= len;
        memcpy(sp, envbuf[i], len);
        env_ptr[i] = (uint64_t)sp;
    }
    sp = (uint8_t *)((uintptr_t)sp & ~0xfull);

    uint64_t aux[] = {
        3, prog_elf.phdr,
        4, 56,
        5, prog_elf.phnum,
        6, 4096,
        7, at_base,
        8, 0,
        9, prog_elf.entry,
        11, 0,
        12, 0,
        13, 0,
        14, 0,
        23, 0,
        25, at_random,
        16, 0,
        17, 100,
        0, 0
    };
    int auxc = (int)(sizeof(aux) / sizeof(aux[0]));
    size_t words = 1 + (size_t)gargc + 1 + 7 + 1 + (size_t)auxc;
    sp -= words * 8 + 64;
    sp = (uint8_t *)((uintptr_t)sp & ~0xfull);
    uint64_t *w = (uint64_t *)sp;
    *w++ = (uint64_t)gargc;
    for (int i = 0; i < gargc; i++) *w++ = argv_ptr[i];
    *w++ = 0;
    for (int i = 0; i < 7; i++) *w++ = env_ptr[i];
    *w++ = 0;
    for (int i = 0; i < auxc; i++) *w++ = aux[i];

    if (install_seccomp()) {
        fprintf(stderr, "fd_rt: seccomp SIGSYS trap failed: %s\n", strerror(errno));
        fprintf(stderr, "fd_rt: seccomp user-notify not used\n");
    } else {
        fprintf(stderr, "fd_rt: seccomp SIGSYS trap installed\n");
        fprintf(stderr, "fd_rt: seccomp user-notify not used\n");
    }
    jump_to(entry, (uint64_t)sp);
    return 0;
}
