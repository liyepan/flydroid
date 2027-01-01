/* flydroid guest runtime: ELF loader, path/uid rewrite, isolated binder.
 * Original code. SPDX-License-Identifier: Apache-2.0
 *
 * Usage:
 *   fd_rt <root> --binderd
 *   fd_rt <root> <guest-program> [args...]
 */
#define _GNU_SOURCE
#include "fd_binder.h"
#include "fd_display.h"
#include "fd_props.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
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
#define NR_mprotect 226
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
#define NR_write 64
#define NR_setreuid 145
#define NR_setregid 143
#define NR_setresuid 147
#define NR_setresgid 149
#define NR_setfsuid 151
#define NR_setfsgid 152
#define NR_setgroups 159
#define NR_capget 90
#define NR_capset 91
#define NR_prctl 167
#define NR_unshare 97
#define NR_setns 268
#define NR_swapon 224
#define NR_swapoff 225
#define NR_sethostname 161
#define NR_setdomainname 162
#define NR_init_module 105
#define NR_delete_module 106
#define NR_keyctl 219
#define NR_mknodat 33
#define NR_ioprio_set 30
#define NR_sched_setscheduler 119
#define NR_setpriority 140
#define NR_quotactl 60
#define NR_acct 89
#define NR_syslog 116
#define NR_adjtimex 171
#define NR_clock_settime 112
#define NR_clock_adjtime 266
#define NR_settimeofday 170
#define NR_rt_sigaction 134
#define NR_rt_sigprocmask 135
#define NR_add_key 217
#define NR_request_key 218
#define NR_finit_module 273
#define NR_bpf 280
#define NR_clone 220
#define NR_clone3 435
#define NR_ppoll 73
#define NR_pselect6 72
#define NR_epoll_pwait 22
#define NR_epoll_pwait2 441
#define NR_rt_sigsuspend 133
#define NR_sigaltstack 132
#define NR_fsync 82
#define NR_getpid 172
#define NR_getxattr 8
#define NR_lgetxattr 9
#define NR_memfd_create 279
#define NR_read 63
#define NR_lseek 62
#define NR_getcwd 17
#define NR_pread64 67
#define NR_kill 129
#elif defined(__x86_64__)
#define NR_open 2
#define NR_openat 257
#define NR_close 3
#define NR_ioctl 16
#define NR_mmap 9
#define NR_munmap 11
#define NR_mprotect 10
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
#define NR_write 1
#define NR_setreuid 113
#define NR_setregid 114
#define NR_setresuid 117
#define NR_setresgid 119
#define NR_setfsuid 122
#define NR_setfsgid 123
#define NR_setgroups 116
#define NR_capget 125
#define NR_capset 126
#define NR_prctl 157
#define NR_unshare 272
#define NR_setns 308
#define NR_swapon 167
#define NR_swapoff 168
#define NR_sethostname 170
#define NR_setdomainname 171
#define NR_init_module 175
#define NR_delete_module 176
#define NR_keyctl 250
#define NR_mknodat 259
#define NR_ioprio_set 251
#define NR_sched_setscheduler 144
#define NR_setpriority 141
#define NR_quotactl 179
#define NR_acct 163
#define NR_syslog 103
#define NR_adjtimex 159
#define NR_clock_settime 227
#define NR_clock_adjtime 305
#define NR_settimeofday 164
#define NR_rt_sigaction 13
#define NR_rt_sigprocmask 14
#define NR_add_key 248
#define NR_request_key 249
#define NR_finit_module 313
#define NR_bpf 321
#define NR_clone 56
#define NR_clone3 435
#define NR_ppoll 271
#define NR_pselect6 270
#define NR_epoll_pwait 281
#define NR_epoll_pwait2 441
#define NR_rt_sigsuspend 130
#define NR_sigaltstack 131
#define NR_fsync 74
#define NR_getpid 39
#define NR_getxattr 191
#define NR_lgetxattr 192
#define NR_memfd_create 319
#define NR_read 0
#define NR_lseek 8
#define NR_getcwd 79
#define NR_pread64 17
#define NR_kill 62
#else
#error unsupported arch
#endif

static char g_root[512];
static char g_exe[512];
static char g_rt[512];
static char g_native[512];
static char g_allow[12][512];
static int g_nallow;
static uid_t g_uid = 0, g_euid = 0, g_gid = 0, g_egid = 0;
static struct sigaction g_sigsys_act;
static volatile int g_sigsys_reinstall;
/* Kernel rt_sigaction layout, used only to remember a guest SIGSYS handler. */
struct fd_ksigaction {
    void *handler;
    unsigned long flags;
    void *restorer;
    unsigned long mask;
};
static struct fd_ksigaction g_guest_sigsys;
static int g_have_guest_sigsys;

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
".global fd_raw_clone\n"
"fd_raw_clone:\n"
"  mov x8, #220\n"
"  svc #0\n"
"  cbnz x0, 1f\n"
"  b fd_clone_child_fixup\n"
"1:\n"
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
".global fd_raw_clone\n"
"fd_raw_clone:\n"
"  mov $56, %eax\n"
"  mov %rcx, %r10\n"
"  syscall\n"
"  test %rax, %rax\n"
"  jnz 1f\n"
"  jmp fd_clone_child_fixup\n"
"1:\n"
"  ret\n"
".global fd_raw_syscall_end\n"
"fd_raw_syscall_end:\n"
);
#endif

long fd_raw_clone(long flags, long stack, long ptid, long tls_or_ctid, long ctid_or_tls);
void fd_clone_child_fixup(void);

static long raw6(long n, long a, long b, long c, long d, long e, long f) {
    return fd_raw_syscall(n, a, b, c, d, e, f);
}

static int g_logfd = -1;
static __thread char g_altstack[65536];
static __thread int g_alt_ready;

struct fd_saved_regs {
    uint64_t r[31];
    uint64_t sp, pc;
};
static struct fd_saved_regs g_saved;
static unsigned long g_clone_stack;

static void raw_write_all(int fd, const char *s, int n) {
    if (fd < 0 || n <= 0) return;
    raw6(NR_write, fd, (long)s, n, 0, 0, 0);
}

static void log_line(const char *s, int n) {
    raw_write_all(2, s, n);
    if (g_logfd >= 0) {
        raw_write_all(g_logfd, s, n);
        raw6(NR_fsync, g_logfd, 0, 0, 0, 0, 0);
    }
}

static void log_text(const char *s) {
    int n = 0;
    while (s[n]) n++;
    log_line(s, n);
}

static void open_logfd(void) {
    if (g_logfd >= 0 || !g_root[0]) return;
    char path[640];
    snprintf(path, sizeof(path), "%s/fly/sigsys.log", g_root);
    long fd = raw6(NR_openat, AT_FDCWD, (long)path, O_CREAT | O_APPEND | O_WRONLY | O_CLOEXEC, 0644, 0, 0);
    if (fd >= 0) g_logfd = (int)fd;
}

void fd_install_altstack(void) {
    if (g_alt_ready) return;
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = g_altstack;
    ss.ss_size = sizeof(g_altstack);
    if (raw6(NR_sigaltstack, (long)&ss, 0, 0, 0, 0, 0) == 0) g_alt_ready = 1;
}

static void unblock_sigsys(void) {
    unsigned long set = 1ul << (SIGSYS - 1);
    raw6(NR_rt_sigprocmask, SIG_UNBLOCK, (long)&set, 0, 8, 0, 0);
}

static unsigned long strip_sigsys_mask(unsigned long mask) {
    return mask & ~(1ul << (SIGSYS - 1));
}

static int selinux_attr_path(const char *path) {
    if (!path) return 0;
    if (!strncmp(path, "/proc/self/attr/", 16) || !strncmp(path, "/proc/thread-self/attr/", 23)) return 1;
    return !strcmp(path, "/sys/fs/selinux/access") || !strcmp(path, "/sys/fs/selinux/context")
        || !strcmp(path, "/sys/fs/selinux/enforce") || !strcmp(path, "/sys/fs/selinux/status")
        || !strcmp(path, "/sys/fs/selinux/policyvers");
}

static const char *selinux_body(const char *path) {
    if (path && strstr(path, "enforce")) return "1\n";
    if (path && strstr(path, "policyvers")) return "33\n";
    if (path && (strstr(path, "/access") || strstr(path, "/context"))) return "1 1 1 1 0 0\n";
    return "u:r:servicemanager:s0";
}

static long open_selinux(const char *path) {
    long fd = raw6(NR_memfd_create, (long)"selinux", 0, 0, 0, 0, 0);
    if (fd < 0) return fd;
    const char *body = selinux_body(path);
    int n = 0;
    while (body[n]) n++;
    raw6(NR_write, fd, (long)body, n, 0, 0, 0);
    /* status is mmapped; give it a small zeroed page with enforcing=1. */
    if (path && strstr(path, "/status")) {
        uint32_t st[5] = { 1, 1, 1, 0, 0 };
        raw6(NR_write, fd, (long)st, (long)sizeof(st), 0, 0, 0);
    }
    raw6(NR_lseek, fd, 0, 0, 0, 0, 0);
    return fd;
}

void fd_clone_child_fixup(void) {
    /* Kernel already placed the child on its new stack with x0/rax = 0.
     * Resume at the guest PC saved when SIGSYS trapped the clone. */
    unsigned long sp = g_clone_stack ? (g_clone_stack & ~15ul) : g_saved.sp;
    uint64_t pc = g_saved.pc;
#if defined(__aarch64__)
    __asm__ volatile(
        "mov x9, %0\n"
        "ldp x1, x2, [x9, #8]\n"
        "ldp x3, x4, [x9, #24]\n"
        "ldp x5, x6, [x9, #40]\n"
        "ldp x7, x8, [x9, #56]\n"
        "ldp x10, x11, [x9, #80]\n"
        "ldp x12, x13, [x9, #96]\n"
        "ldp x14, x15, [x9, #112]\n"
        "ldp x16, x17, [x9, #128]\n"
        "ldp x18, x19, [x9, #144]\n"
        "ldp x20, x21, [x9, #160]\n"
        "ldp x22, x23, [x9, #176]\n"
        "ldp x24, x25, [x9, #192]\n"
        "ldp x26, x27, [x9, #208]\n"
        "ldp x28, x29, [x9, #224]\n"
        "ldr x30, [x9, #240]\n"
        "ldr x9, [x9, #72]\n"
        "mov sp, %1\n"
        "mov x0, #0\n"
        "br %2\n"
        :
        : "r"(g_saved.r), "r"(sp), "r"(pc)
        : "memory");
#elif defined(__x86_64__)
    /* Restore the guest register file, then resume after the trapped clone. */
    __asm__ volatile(
        "mov %0, %%rax\n"
        "mov 32(%%rax), %%r12\n"
        "mov 40(%%rax), %%r13\n"
        "mov 48(%%rax), %%r14\n"
        "mov 56(%%rax), %%r15\n"
        "mov 64(%%rax), %%rdi\n"
        "mov 72(%%rax), %%rsi\n"
        "mov 80(%%rax), %%rbp\n"
        "mov 88(%%rax), %%rbx\n"
        "mov 96(%%rax), %%rdx\n"
        "mov 0(%%rax), %%r8\n"
        "mov 8(%%rax), %%r9\n"
        "mov 16(%%rax), %%r10\n"
        "mov 24(%%rax), %%r11\n"
        "mov 112(%%rax), %%rcx\n"
        "mov %1, %%rsp\n"
        "xor %%eax, %%eax\n"
        "jmp *%2\n"
        :
        : "r"(g_saved.r), "r"(sp), "r"(pc)
        : "memory");
#endif
    __builtin_unreachable();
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

static void add_allow(const char *p) {
    if (!p || p[0] != '/' || g_nallow >= 12) return;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", p);
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    for (int i = 0; i < g_nallow; i++) if (!strcmp(g_allow[i], tmp)) return;
    snprintf(g_allow[g_nallow++], sizeof(g_allow[0]), "%s", tmp);
}

static void load_allow(void) {
    g_nallow = 0;
    const char *env = getenv("FLYDROID_ALLOW");
    if (env && env[0]) {
        char buf[2048];
        snprintf(buf, sizeof(buf), "%s", env);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) add_allow(tok);
    }
    add_allow(g_root);
    snprintf(g_native, sizeof(g_native), "%s", g_rt);
    char *slash = strrchr(g_native, '/');
    if (slash) *slash = 0;
    const char *nat = getenv("FLYDROID_NATIVE");
    if (nat && nat[0] == '/') snprintf(g_native, sizeof(g_native), "%s", nat);
    add_allow(g_native);
}

static int path_allowed(const char *in) {
    for (int i = 0; i < g_nallow; i++) if (starts_with(in, g_allow[i])) return 1;
    return 0;
}

/* Guest-visible hook path. The file stays in nativeLibraryDir so mmap/exec stay allowed. */
static int redirect_fly_lib(const char *in, char *out, size_t out_len) {
    if (!g_native[0] || !starts_with(in, "/fly/lib")) return 0;
    const char *rest = in + 8;
    if (rest[0] == 0) snprintf(out, out_len, "%s", g_native);
    else if (rest[0] == '/') snprintf(out, out_len, "%s%s", g_native, rest);
    else return 0;
    return 1;
}

static int path_prefix(const char *path, const char *pre) {
    size_t n = strlen(pre);
    if (!n || strncmp(path, pre, n)) return 0;
    return path[n] == 0 || path[n] == '/';
}

static void alt_root(char *alt, size_t alt_len) {
    alt[0] = 0;
    if (!strncmp(g_root, "/data/data/", 11)) snprintf(alt, alt_len, "/data/user/0/%s", g_root + 11);
    else if (!strncmp(g_root, "/data/user/0/", 13)) snprintf(alt, alt_len, "/data/data/%s", g_root + 13);
}

/* Kernel realpaths are host paths. The guest linker matches dir.* and
 * permitted.paths against those, so map the guest-root prefix back. */
static void guest_from_host(const char *in, char *out, size_t out_len) {
    if (!in) {
        if (out_len) out[0] = 0;
        return;
    }
    char alt[512];
    alt_root(alt, sizeof(alt));
    const char *prefs[2] = { g_root, alt };
    for (int i = 0; i < 2; i++) {
        if (!prefs[i][0] || !path_prefix(in, prefs[i])) continue;
        const char *rest = in + strlen(prefs[i]);
        if (!rest[0]) snprintf(out, out_len, "/");
        else snprintf(out, out_len, "%s", rest);
        return;
    }
    snprintf(out, out_len, "%s", in);
}

static int is_exe_link(const char *path) {
    if (!path) return 0;
    if (!strcmp(path, "/proc/self/exe") || !strcmp(path, "/proc/thread-self/exe")) return 1;
    if (strncmp(path, "/proc/", 6)) return 0;
    char *end = NULL;
    long pid = strtol(path + 6, &end, 10);
    if (!end || strcmp(end, "/exe")) return 0;
    return pid == raw6(NR_getpid, 0, 0, 0, 0, 0, 0);
}

static long copy_link_result(char *buf, size_t bufsiz, const char *text) {
    size_t n = strlen(text);
    if (n > bufsiz) n = bufsiz;
    memcpy(buf, text, n);
    return (long)n;
}

#define MAPS_MAX 8
static int g_maps_fd[MAPS_MAX];
static char *g_maps_buf[MAPS_MAX];
static size_t g_maps_len[MAPS_MAX];
static size_t g_maps_off[MAPS_MAX];
static int g_maps_ready;

static void maps_init(void) {
    if (g_maps_ready) return;
    for (int i = 0; i < MAPS_MAX; i++) g_maps_fd[i] = -1;
    g_maps_ready = 1;
}

static int maps_slot(int fd) {
    maps_init();
    for (int i = 0; i < MAPS_MAX; i++) if (g_maps_fd[i] == fd) return i;
    return -1;
}

static void maps_forget(int fd) {
    int slot = maps_slot(fd);
    if (slot < 0) return;
    if (g_maps_buf[slot]) raw6(NR_munmap, (long)g_maps_buf[slot], g_maps_len[slot] + 1, 0, 0, 0, 0);
    g_maps_fd[slot] = -1;
    g_maps_buf[slot] = NULL;
}

static int fd_is_maps(int fd) {
    char link[64], target[256];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    long n = raw6(NR_readlinkat, AT_FDCWD, (long)link, (long)target, sizeof(target) - 1, 0, 0);
    if (n <= 0) return 0;
    target[n] = 0;
    size_t len = strlen(target);
    return len >= 5 && !strcmp(target + len - 5, "/maps") && strstr(target, "/proc/");
}

static void rewrite_maps(char *buf, size_t *len) {
    char alt[512];
    alt_root(alt, sizeof(alt));
    const char *prefs[2] = { g_root, alt };
    for (int p = 0; p < 2; p++) {
        if (!prefs[p][0]) continue;
        size_t plen = strlen(prefs[p]);
        char *src = buf;
        char *dst = buf;
        char *end = buf + *len;
        while (src < end) {
            if ((size_t)(end - src) >= plen && !strncmp(src, prefs[p], plen)
                && (src + plen == end || src[plen] == '/' || src[plen] == '\n' || src[plen] == ' ')) {
                src += plen;
                if (src == end || src[0] == '\n' || src[0] == ' ') *dst++ = '/';
                continue;
            }
            *dst++ = *src++;
        }
        *len = (size_t)(dst - buf);
        buf[*len] = 0;
    }
}

static int maps_load(int fd) {
    int slot = maps_slot(fd);
    if (slot >= 0) return slot;
    maps_init();
    for (int i = 0; i < MAPS_MAX; i++) {
        if (g_maps_fd[i] >= 0) continue;
        size_t cap = 256 * 1024;
        char *buf = (char *)raw6(NR_mmap, 0, (long)cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (buf == MAP_FAILED) return -1;
        size_t got = 0;
        raw6(NR_lseek, fd, 0, SEEK_SET, 0, 0, 0);
        while (got + 1 < cap) {
            long n = raw6(NR_read, fd, (long)(buf + got), (long)(cap - got - 1), 0, 0, 0);
            if (n <= 0) break;
            got += (size_t)n;
        }
        buf[got] = 0;
        rewrite_maps(buf, &got);
        g_maps_fd[i] = fd;
        g_maps_buf[i] = buf;
        g_maps_len[i] = got;
        g_maps_off[i] = 0;
        return i;
    }
    return -1;
}

static long maps_read(int fd, char *buf, size_t count, long offset, int use_offset) {
    int slot = maps_load(fd);
    if (slot < 0) return -1;
    size_t off = use_offset ? (size_t)offset : g_maps_off[slot];
    if (off > g_maps_len[slot]) off = g_maps_len[slot];
    size_t n = g_maps_len[slot] - off;
    if (n > count) n = count;
    memcpy(buf, g_maps_buf[slot] + off, n);
    if (!use_offset) g_maps_off[slot] = off + n;
    return (long)n;
}

static void guest_path(const char *in, char *out, size_t out_len) {
    if (!in || in[0] != '/') {
        snprintf(out, out_len, "%s", in ? in : "");
        return;
    }
    if (starts_with(in, "/proc/self") || starts_with(in, "/proc/thread-self") || starts_with(in, "/dev/fd")
        || starts_with(in, g_root) || path_allowed(in)) {
        snprintf(out, out_len, "%s", in);
        return;
    }
    if (redirect_fly_lib(in, out, out_len)) return;
    /* Host character devices. The guest copies under root/dev are empty files. */
    if (!strcmp(in, "/dev/null") || !strcmp(in, "/dev/zero") || !strcmp(in, "/dev/urandom")
        || !strcmp(in, "/dev/random")) {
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

#define ASHMEM_MAX 64
static int g_ash_fd[ASHMEM_MAX];
static size_t g_ash_sz[ASHMEM_MAX];
static char g_ash_nm[ASHMEM_MAX][64];
static int g_ash_ready;

static void ashmem_init(void) {
    if (g_ash_ready) return;
    for (int i = 0; i < ASHMEM_MAX; i++) g_ash_fd[i] = -1;
    g_ash_ready = 1;
}

static int ashmem_slot_raw(int fd) {
    ashmem_init();
    for (int i = 0; i < ASHMEM_MAX; i++) if (g_ash_fd[i] == fd) return i;
    return -1;
}

static int ashmem_is_fd(int fd) { return ashmem_slot_raw(fd) >= 0; }

static void ashmem_forget(int fd) {
    int slot = ashmem_slot_raw(fd);
    if (slot >= 0) g_ash_fd[slot] = -1;
}

static long ashmem_open_raw(void) {
    ashmem_init();
    long fd = raw6(NR_memfd_create, (long)"flydroid-ashmem", 0, 0, 0, 0, 0);
    if (fd < 0) return fd;
    for (int i = 0; i < ASHMEM_MAX; i++) {
        if (g_ash_fd[i] < 0) {
            g_ash_fd[i] = (int)fd;
            g_ash_sz[i] = 0;
            g_ash_nm[i][0] = 0;
            break;
        }
    }
    return fd;
}

static long ashmem_ioctl_raw(int fd, unsigned long req, unsigned long arg) {
    int slot = ashmem_slot_raw(fd);
    if (slot < 0) return -1;
    unsigned nr = (unsigned)(req & 0xff);
    if (nr == 1 && arg) {
        snprintf(g_ash_nm[slot], sizeof(g_ash_nm[slot]), "%s", (char *)arg);
        return 0;
    }
    if (nr == 2 && arg) {
        snprintf((char *)arg, 256, "%s", g_ash_nm[slot]);
        return 0;
    }
    if (nr == 3) {
        if (ftruncate(fd, (off_t)arg)) return -errno;
        g_ash_sz[slot] = (size_t)arg;
        return 0;
    }
    if (nr == 4) return (long)g_ash_sz[slot];
    return 0;
}

static void log_linkerconfig_op(const char *op, const char *guest, const char *host, long rc) {
    int hit = guest && !strncmp(guest, "/linkerconfig", 13);
    if (!hit && host && strstr(host, "/linkerconfig")) hit = 1;
    if (!hit) return;
    char path[640];
    snprintf(path, sizeof(path), "%s/fly/linkerconfig-open.log", g_root);
    long fd = raw6(NR_openat, AT_FDCWD, (long)path, O_CREAT | O_APPEND | O_WRONLY | O_CLOEXEC, 0644, 0, 0);
    if (fd < 0) return;
    char line[768];
    int n = snprintf(line, sizeof(line), "%s %s -> %s rc=%ld\n", op, guest, host ? host : "", rc);
    if (n > 0) raw6(NR_write, fd, (long)line, n, 0, 0, 0);
    raw6(NR_close, fd, 0, 0, 0, 0, 0);
}

static long handle_open_path(int dirfd, const char *path, int flags, int mode) {
    if (path && path[0] == '/' && is_binder_path(path)) {
        int fd = fd_binder_open(g_root, path);
        return fd < 0 ? -ENOENT : fd;
    }
    if (path && !strcmp(path, "/dev/ashmem")) return ashmem_open_raw();
    if (path && path[0] == '/' && selinux_attr_path(path)) return open_selinux(path);
    char real[1024];
    guest_path(path, real, sizeof(real));
    long rc = raw6(NR_openat, dirfd, (long)real, flags, mode, 0, 0);
    log_linkerconfig_op("open", path, real, rc);
    return rc;
}

static int fd_guest_file(int fd) {
    char link[64], target[512];
    snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    long n = raw6(NR_readlinkat, AT_FDCWD, (long)link, (long)target, (long)sizeof(target) - 1, 0, 0);
    if (n <= 0) return 0;
    target[n] = 0;
    char alt[512];
    alt_root(alt, sizeof(alt));
    return path_prefix(target, g_root) || (alt[0] && path_prefix(target, alt));
}

static long mmap_guest_private(long *a) {
    size_t len = (size_t)a[1];
    int prot = (int)a[2];
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if ((int)a[3] & MAP_FIXED) flags |= MAP_FIXED;
    long m = raw6(NR_mmap, a[0], (long)len, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (m < 0 && m > -4096) return m;
    size_t got = 0;
    off_t off = (off_t)a[5];
    while (got < len) {
        long n = raw6(NR_pread64, a[4], m + (long)got, (long)(len - got), (long)(off + (off_t)got), 0, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    int want = prot ? prot : PROT_NONE;
    if (raw6(NR_mprotect, m, (long)len, want, 0, 0, 0)) {
        raw6(NR_munmap, m, (long)len, 0, 0, 0, 0);
        return -EACCES;
    }
    return m;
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
    case NR_faccessat: {
        if (selinux_attr_path((const char *)a[1])) return 0;
        guest_path((const char *)a[1], real, sizeof(real));
        long rc = raw6(NR_faccessat, a[0], (long)real, a[2], a[3], 0, 0);
        log_linkerconfig_op("access", (const char *)a[1], real, rc);
        return rc;
    }
    case NR_faccessat2: {
        guest_path((const char *)a[1], real, sizeof(real));
        long rc = raw6(NR_faccessat2, a[0], (long)real, a[2], a[3], 0, 0);
        log_linkerconfig_op("access", (const char *)a[1], real, rc);
        return rc;
    }
    case NR_newfstatat: {
        if (selinux_attr_path((const char *)a[1]) && a[2]) {
            struct stat *st = (struct stat *)a[2];
            memset(st, 0, sizeof(*st));
            st->st_mode = S_IFREG | 0644;
            st->st_size = 64;
            return 0;
        }
        guest_path((const char *)a[1], real, sizeof(real));
        long rc = raw6(NR_newfstatat, a[0], (long)real, a[2], a[3], 0, 0);
        log_linkerconfig_op("stat", (const char *)a[1], real, rc);
        return rc;
    }
    case NR_statx: {
        guest_path((const char *)a[1], real, sizeof(real));
        long rc = raw6(NR_statx, a[0], (long)real, a[2], a[3], a[4], 0);
        log_linkerconfig_op("stat", (const char *)a[1], real, rc);
        return rc;
    }
    case NR_openat2: {
        const uint64_t *how = (const uint64_t *)a[2];
        int flags = how ? (int)how[0] : 0;
        int mode = how ? (int)how[1] : 0;
        return handle_open_path((int)a[0], (const char *)a[1], flags, mode);
    }
    case NR_readlinkat: {
        const char *path = (const char *)a[1];
        char *buf = (char *)a[2];
        size_t bufsiz = (size_t)a[3];
        if (is_exe_link(path) && g_exe[0] && buf && bufsiz) return copy_link_result(buf, bufsiz, g_exe);
        guest_path(path, real, sizeof(real));
        long n = raw6(NR_readlinkat, a[0], (long)real, a[2], a[3], 0, 0);
        if (n <= 0 || !buf) return n;
        char tmp[1024];
        size_t copy = (size_t)n < sizeof(tmp) - 1 ? (size_t)n : sizeof(tmp) - 1;
        memcpy(tmp, buf, copy);
        tmp[copy] = 0;
        char *deleted = strstr(tmp, " (deleted)");
        if (deleted) *deleted = 0;
        char guest[1024];
        guest_from_host(tmp, guest, sizeof(guest));
        if (deleted) {
            size_t gl = strlen(guest);
            snprintf(guest + gl, sizeof(guest) - gl, " (deleted)");
        }
        return copy_link_result(buf, bufsiz, guest);
    }
    case NR_getcwd: {
        char *buf = (char *)a[0];
        size_t size = (size_t)a[1];
        long n = raw6(NR_getcwd, a[0], a[1], 0, 0, 0, 0);
        if (n <= 0 || !buf) return n;
        char guest[1024];
        guest_from_host(buf, guest, sizeof(guest));
        size_t need = strlen(guest) + 1;
        if (need > size) return -ERANGE;
        memcpy(buf, guest, need);
        return (long)need;
    }
    case NR_read:
        if (fd_is_maps((int)a[0])) return maps_read((int)a[0], (char *)a[1], (size_t)a[2], 0, 0);
        return raw6(NR_read, a[0], a[1], a[2], 0, 0, 0);
    case NR_pread64:
        if (fd_is_maps((int)a[0])) return maps_read((int)a[0], (char *)a[1], (size_t)a[2], a[3], 1);
        return raw6(NR_pread64, a[0], a[1], a[2], a[3], 0, 0);
    case NR_lseek: {
        int slot = maps_slot((int)a[0]);
        if (slot >= 0) {
            long off = a[1];
            if (a[2] == SEEK_CUR) off += (long)g_maps_off[slot];
            else if (a[2] == SEEK_END) off += (long)g_maps_len[slot];
            if (off < 0) return -EINVAL;
            g_maps_off[slot] = (size_t)off;
            return off;
        }
        return raw6(NR_lseek, a[0], a[1], a[2], 0, 0, 0);
    }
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
        if (ashmem_is_fd((int)a[0])) return ashmem_ioctl_raw((int)a[0], (unsigned long)a[1], (unsigned long)a[2]);
        return raw6(NR_ioctl, a[0], a[1], a[2], 0, 0, 0);
    case NR_mmap: {
        int fd = (int)a[4];
        if (fd >= 0 && fd_binder_is_fd(fd)) {
            void *m = fd_binder_mmap(fd, (unsigned long)a[1]);
            return m == MAP_FAILED ? -ENOMEM : (long)m;
        }
        /* App data cannot be mapped executable. Guest linker64 loads the
         * executable itself, so private guest-file maps are copied anonymously. */
        if (fd >= 0 && !((int)a[3] & MAP_SHARED) && fd_guest_file(fd)) {
            return mmap_guest_private(a);
        }
        long rc = raw6(NR_mmap, a[0], a[1], a[2], a[3], a[4], a[5]);
        if (fd >= 0 && (rc < 0 && rc > -4096) && ((int)a[2] & PROT_EXEC)) {
            return mmap_guest_private(a);
        }
        return rc;
    }
    case NR_close:
        if ((int)a[0] == g_logfd) return 0;
        maps_forget((int)a[0]);
        if (fd_binder_is_fd((int)a[0])) {
            fd_binder_close((int)a[0]);
            return 0;
        }
        ashmem_forget((int)a[0]);
        return raw6(NR_close, a[0], 0, 0, 0, 0, 0);
    case NR_mount:
    case NR_umount2:
    case NR_chroot:
    case NR_swapon:
    case NR_swapoff:
    case NR_sethostname:
    case NR_setdomainname:
    case NR_init_module:
    case NR_delete_module:
    case NR_keyctl:
    case NR_finit_module:
    case NR_mknodat:
    case NR_ioprio_set:
    case NR_setpriority:
    case NR_quotactl:
    case NR_acct:
    case NR_syslog:
    case NR_adjtimex:
    case NR_clock_settime:
    case NR_clock_adjtime:
    case NR_settimeofday:
    case NR_unshare:
    case NR_setns:
    case NR_setgroups:
        return 0;
    case NR_setresuid:
        g_uid = (uid_t)a[0]; g_euid = (uid_t)a[1]; return 0;
    case NR_setresgid:
        g_gid = (gid_t)a[0]; g_egid = (gid_t)a[1]; return 0;
    case NR_setreuid:
        g_uid = (uid_t)a[0]; g_euid = (uid_t)a[1]; return 0;
    case NR_setregid:
        g_gid = (gid_t)a[0]; g_egid = (gid_t)a[1]; return 0;
    case NR_setfsuid:
    case NR_setfsgid:
        return 0;
    case NR_sched_setscheduler:
        return 0;
    case NR_capget: {
        uint32_t *hdr = (uint32_t *)a[0];
        uint32_t *data = (uint32_t *)a[1];
        if (hdr && hdr[0] == 0) hdr[0] = 0x20080522u;
        if (data) {
            data[0] = data[1] = data[2] = 0xffffffffu;
            data[3] = data[4] = data[5] = 0xffffffffu;
        }
        return 0;
    }
    case NR_capset:
        return 0;
    case NR_prctl: {
        int op = (int)a[0];
        if (op == PR_SET_SECUREBITS || op == PR_CAPBSET_DROP || op == PR_SET_NO_NEW_PRIVS
            || op == PR_SET_KEEPCAPS || op == PR_CAPBSET_READ) {
            if (op == PR_CAPBSET_READ) return 1;
            return 0;
        }
        return raw6(NR_prctl, a[0], a[1], a[2], a[3], a[4], 0);
    }
    case NR_reboot:
        _exit(0);
    case NR_add_key:
    case NR_request_key:
    case NR_bpf:
        return -EPERM;
    case NR_rt_sigaction: {
        int signo = (int)a[0];
        if (signo == SIGSYS && !g_sigsys_reinstall) {
            /* Guest linker, bionic and libsigchain must not replace our handler. */
            if (a[1]) {
                memcpy(&g_guest_sigsys, (const void *)a[1], sizeof(g_guest_sigsys));
                g_have_guest_sigsys = 1;
            }
            if (a[2]) {
                long sz = a[3] ? a[3] : 8;
                raw6(NR_rt_sigaction, SIGSYS, 0, a[2], sz, 0, 0);
            }
            return 0;
        }
        if (a[1]) {
            struct fd_ksigaction copy;
            memcpy(&copy, (const void *)a[1], sizeof(copy));
            unsigned long before = copy.mask;
            copy.mask = strip_sigsys_mask(copy.mask);
            if (copy.mask != before) log_text("SIGSYS while masked: stripped from sa_mask\n");
            return raw6(NR_rt_sigaction, a[0], (long)&copy, a[2], a[3] ? a[3] : 8, 0, 0);
        }
        return raw6(NR_rt_sigaction, a[0], a[1], a[2], a[3] ? a[3] : 8, 0, 0);
    }
    case NR_rt_sigprocmask: {
        /* Keep SIGSYS unblocked. Linux sigset size is 8. */
        unsigned long setbuf = 0;
        const unsigned long *in = (const unsigned long *)a[1];
        unsigned long *use = (unsigned long *)a[1];
        if (in && ((int)a[0] == SIG_BLOCK || (int)a[0] == SIG_SETMASK)) {
            setbuf = strip_sigsys_mask(*in);
            if (setbuf != *in) log_text("SIGSYS while masked: stripped from sigprocmask\n");
            use = &setbuf;
        }
        return raw6(NR_rt_sigprocmask, a[0], (long)use, a[2], a[3] ? a[3] : 8, 0, 0);
    }
    case NR_rt_sigsuspend: {
        unsigned long setbuf = a[0] ? strip_sigsys_mask(*(const unsigned long *)a[0]) : 0;
        return raw6(NR_rt_sigsuspend, (long)&setbuf, a[1] ? a[1] : 8, 0, 0, 0, 0);
    }
    case NR_ppoll: {
        unsigned long setbuf = 0;
        long mask = a[3];
        if (mask) {
            setbuf = strip_sigsys_mask(*(const unsigned long *)mask);
            mask = (long)&setbuf;
        }
        return raw6(NR_ppoll, a[0], a[1], a[2], mask, a[4] ? a[4] : 8, 0);
    }
    case NR_epoll_pwait: {
        unsigned long setbuf = 0;
        long mask = a[4];
        if (mask) {
            setbuf = strip_sigsys_mask(*(const unsigned long *)mask);
            mask = (long)&setbuf;
        }
        return raw6(NR_epoll_pwait, a[0], a[1], a[2], a[3], mask, a[5] ? a[5] : 8);
    }
    case NR_epoll_pwait2: {
        unsigned long setbuf = 0;
        long mask = a[4];
        if (mask) {
            setbuf = strip_sigsys_mask(*(const unsigned long *)mask);
            mask = (long)&setbuf;
        }
        return raw6(NR_epoll_pwait2, a[0], a[1], a[2], a[3], mask, a[5] ? a[5] : 8);
    }
    case NR_pselect6: {
        unsigned long setbuf = 0;
        long pack = a[5];
        unsigned long local[2];
        if (pack) {
            const unsigned long *in = (const unsigned long *)pack;
            if (in[0]) {
                setbuf = strip_sigsys_mask(*(const unsigned long *)in[0]);
                local[0] = (unsigned long)&setbuf;
                local[1] = in[1] ? in[1] : 8;
                pack = (long)local;
            }
        }
        return raw6(NR_pselect6, a[0], a[1], a[2], a[3], a[4], pack);
    }
    case NR_clone: {
        unblock_sigsys();
        g_clone_stack = (unsigned long)a[1];
#if defined(__x86_64__)
        return fd_raw_clone(a[0], a[1], a[2], a[4], a[3]);
#else
        return fd_raw_clone(a[0], a[1], a[2], a[3], a[4]);
#endif
    }
    case NR_clone3: {
        const uint64_t *ca = (const uint64_t *)a[0];
        if (!ca) return -EINVAL;
        unblock_sigsys();
        unsigned long stack = (unsigned long)ca[5];
        unsigned long stack_size = (unsigned long)ca[6];
        g_clone_stack = stack ? stack + stack_size : 0;
#if defined(__x86_64__)
        return fd_raw_clone((long)ca[0], (long)g_clone_stack, (long)ca[3], (long)ca[2], (long)ca[7]);
#else
        return fd_raw_clone((long)ca[0], (long)g_clone_stack, (long)ca[3], (long)ca[7], (long)ca[2]);
#endif
    }
    case NR_getxattr:
    case NR_lgetxattr: {
        const char *name = (const char *)a[1];
        if (name && !strcmp(name, "security.selinux")) {
            const char *ctx = "u:r:servicemanager:s0";
            int n = 22;
            if (!a[2] || a[3] == 0) return n;
            if (a[3] < n) return -ERANGE;
            memcpy((void *)a[2], ctx, (size_t)n);
            return n;
        }
        return raw6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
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
        char *env_root = NULL, *env_allow = NULL, *env_native = NULL, *env_lib = NULL, *env_cfg = NULL;
        if (asprintf(&env_root, "FLYDROID_ROOT=%s", g_root) < 0) return -ENOMEM;
        const char *allow = getenv("FLYDROID_ALLOW");
        if (asprintf(&env_allow, "FLYDROID_ALLOW=%s", allow ? allow : "") < 0) return -ENOMEM;
        if (asprintf(&env_native, "FLYDROID_NATIVE=%s", g_native) < 0) return -ENOMEM;
        const char *cfg = getenv("LD_CONFIG_FILE");
        if (asprintf(&env_lib, "FLYUNUSED=1") < 0) return -ENOMEM;
        if (asprintf(&env_cfg, "LD_CONFIG_FILE=%s", cfg && cfg[0] ? cfg : "/linkerconfig/ld.config.txt") < 0) return -ENOMEM;
        char *env_ld = (char *)"FLYUNUSED_LD=1";
        const char *ldp = getenv("LD_LIBRARY_PATH");
        if (ldp && ldp[0] && asprintf(&env_ld, "LD_LIBRARY_PATH=%s", ldp) < 0) return -ENOMEM;
        char *envp[] = {
            env_root, env_allow, env_native, env_lib, env_cfg, env_ld,
            (char *)"LD_PRELOAD=/fly/lib/libfd_hook.so",
            (char *)"PATH=/system/bin:/vendor/bin",
            (char *)"ANDROID_ROOT=/system",
            (char *)"ANDROID_DATA=/data",
            NULL
        };
        return raw6(NR_execve, (long)g_rt, (long)nav, (long)envp, 0, 0, 0);
    }
    default:
        return raw6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
}

static const char *syscall_name(long nr) {
    switch (nr) {
    case NR_setuid: return "setuid";
    case NR_setgid: return "setgid";
    case NR_setresuid: return "setresuid";
    case NR_setresgid: return "setresgid";
    case NR_setgroups: return "setgroups";
    case NR_mount: return "mount";
    case NR_umount2: return "umount2";
    case NR_chroot: return "chroot";
    case NR_reboot: return "reboot";
    case NR_prctl: return "prctl";
    case NR_capset: return "capset";
    case NR_capget: return "capget";
    case NR_unshare: return "unshare";
    case NR_setns: return "setns";
    case NR_rt_sigaction: return "rt_sigaction";
    case NR_rt_sigprocmask: return "rt_sigprocmask";
    case NR_openat: return "openat";
    case NR_execve: return "execve";
    case NR_setreuid: return "setreuid";
    case NR_setregid: return "setregid";
    case NR_setfsuid: return "setfsuid";
    case NR_setfsgid: return "setfsgid";
    case NR_swapon: return "swapon";
    case NR_swapoff: return "swapoff";
    case NR_sethostname: return "sethostname";
    case NR_setdomainname: return "setdomainname";
    case NR_init_module: return "init_module";
    case NR_delete_module: return "delete_module";
    case NR_finit_module: return "finit_module";
    case NR_keyctl: return "keyctl";
    case NR_add_key: return "add_key";
    case NR_request_key: return "request_key";
    case NR_mknodat: return "mknodat";
    case NR_ioprio_set: return "ioprio_set";
    case NR_sched_setscheduler: return "sched_setscheduler";
    case NR_setpriority: return "setpriority";
    case NR_quotactl: return "quotactl";
    case NR_acct: return "acct";
    case NR_syslog: return "syslog";
    case NR_adjtimex: return "adjtimex";
    case NR_clock_settime: return "clock_settime";
    case NR_clock_adjtime: return "clock_adjtime";
    case NR_settimeofday: return "settimeofday";
    case NR_bpf: return "bpf";
    case NR_ioctl: return "ioctl";
    case NR_mmap: return "mmap";
    case NR_close: return "close";
    case NR_getuid: return "getuid";
    case NR_geteuid: return "geteuid";
    case NR_getgid: return "getgid";
    case NR_getegid: return "getegid";
    case NR_faccessat: return "faccessat";
    case NR_readlinkat: return "readlinkat";
    case NR_newfstatat: return "newfstatat";
    case NR_clone: return "clone";
    case NR_clone3: return "clone3";
    case NR_ppoll: return "ppoll";
    case NR_pselect6: return "pselect6";
    case NR_epoll_pwait: return "epoll_pwait";
    case NR_getxattr: return "getxattr";
    case NR_lgetxattr: return "lgetxattr";
    default: return "syscall";
    }
}

static void log_sigsys(siginfo_t *info, long nr, long *a, int handled) {
    char line[384];
    int n = snprintf(line, sizeof(line),
                     "SIGSYS pid=%ld nr=%ld name=%s arch=0x%x handled=%d args=%lx,%lx,%lx,%lx,%lx,%lx\n",
                     raw6(NR_getpid, 0, 0, 0, 0, 0, 0),
                     nr, syscall_name(nr), info ? (unsigned)info->si_arch : 0, handled,
                     (unsigned long)a[0], (unsigned long)a[1], (unsigned long)a[2],
                     (unsigned long)a[3], (unsigned long)a[4], (unsigned long)a[5]);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
    const char *trace = getenv("FLYDROID_SIGSYS");
    if (!trace || strcmp(trace, "1")) return;
    log_line(line, n);
}

static int syscall_handled(long nr) {
    switch (nr) {
    case NR_getuid: case NR_geteuid: case NR_getgid: case NR_getegid:
    case NR_setuid: case NR_setgid: case NR_setreuid: case NR_setregid:
    case NR_setresuid: case NR_setresgid: case NR_setfsuid: case NR_setfsgid:
    case NR_setgroups: case NR_openat: case NR_faccessat: case NR_faccessat2:
    case NR_newfstatat: case NR_statx: case NR_openat2:     case NR_readlinkat: case NR_getcwd: case NR_read: case NR_pread64: case NR_lseek:
    case NR_mkdirat: case NR_unlinkat: case NR_symlinkat: case NR_renameat:
    case NR_ioctl: case NR_mmap: case NR_close: case NR_mount: case NR_umount2:
    case NR_chroot: case NR_reboot: case NR_execve: case NR_prctl:
    case NR_capget: case NR_capset: case NR_unshare: case NR_setns:
    case NR_swapon: case NR_swapoff: case NR_sethostname: case NR_setdomainname:
    case NR_init_module: case NR_delete_module: case NR_finit_module:
    case NR_keyctl: case NR_add_key: case NR_request_key: case NR_bpf:
    case NR_mknodat:
    case NR_ioprio_set: case NR_sched_setscheduler: case NR_setpriority:
    case NR_quotactl: case NR_acct: case NR_syslog: case NR_adjtimex:
    case NR_clock_settime: case NR_clock_adjtime: case NR_settimeofday:
    case NR_rt_sigaction: case NR_rt_sigprocmask: case NR_rt_sigsuspend:
    case NR_ppoll: case NR_pselect6: case NR_epoll_pwait: case NR_epoll_pwait2:
    case NR_clone: case NR_clone3: case NR_getxattr: case NR_lgetxattr:
#ifdef NR_open
    case NR_open:
#endif
        return 1;
    default:
        return 0;
    }
}

#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1
#endif

static void chain_guest_sigsys(int sig, siginfo_t *info, void *uctx) {
    if (!g_have_guest_sigsys || !g_guest_sigsys.handler) return;
    if (g_guest_sigsys.handler == (void *)SIG_DFL || g_guest_sigsys.handler == (void *)SIG_IGN) return;
    if (g_guest_sigsys.flags & SA_SIGINFO) {
        void (*fn)(int, siginfo_t *, void *) = (void (*)(int, siginfo_t *, void *))g_guest_sigsys.handler;
        fn(sig, info, uctx);
    } else {
        void (*fn)(int) = (void (*)(int))g_guest_sigsys.handler;
        fn(sig);
    }
}

static void save_guest_regs(ucontext_t *uc) {
#if defined(__aarch64__)
    for (int i = 0; i < 31; i++) g_saved.r[i] = uc->uc_mcontext.regs[i];
    g_saved.sp = uc->uc_mcontext.sp;
    g_saved.pc = uc->uc_mcontext.pc;
#elif defined(__x86_64__)
    /* r0..r15 store the gregset slots we restore in the clone child. */
    for (int i = 0; i < 16; i++) g_saved.r[i] = (uint64_t)uc->uc_mcontext.gregs[i];
    g_saved.sp = (uint64_t)uc->uc_mcontext.gregs[REG_RSP];
    g_saved.pc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#endif
}

static void postmortem(int sig, siginfo_t *info, void *uctx) {
    (void)uctx;
    char line[96];
    int n = snprintf(line, sizeof(line), "postmortem signal %d addr %p\n", sig, info ? info->si_addr : NULL);
    if (n > 0) log_line(line, n);
    raw6(NR_rt_sigaction, sig, 0, 0, 8, 0, 0);
    raw6(NR_kill, raw6(NR_getpid, 0, 0, 0, 0, 0, 0), sig, 0, 0, 0, 0);
}

static void on_exit_log(void) {
    log_text("atexit\n");
}

static void on_sigsys(int sig, siginfo_t *info, void *uctx) {
    ucontext_t *uc = (ucontext_t *)uctx;
    fd_install_altstack();
    unblock_sigsys();
    save_guest_regs(uc);
    long args[6];
#if defined(__aarch64__)
    long nr = (long)uc->uc_mcontext.regs[8];
    for (int i = 0; i < 6; i++) args[i] = (long)uc->uc_mcontext.regs[i];
#elif defined(__x86_64__)
    long nr = (long)uc->uc_mcontext.gregs[REG_RAX];
    args[0] = uc->uc_mcontext.gregs[REG_RDI];
    args[1] = uc->uc_mcontext.gregs[REG_RSI];
    args[2] = uc->uc_mcontext.gregs[REG_RDX];
    args[3] = uc->uc_mcontext.gregs[REG_R10];
    args[4] = uc->uc_mcontext.gregs[REG_R8];
    args[5] = uc->uc_mcontext.gregs[REG_R9];
#else
    long nr = -1;
    memset(args, 0, sizeof(args));
#endif
    if (info) nr = info->si_syscall;
    /* Log first so a later fault still leaves the syscall identity on disk. */
    log_sigsys(info, nr, args, syscall_handled(nr));
    if (!info || info->si_code != SYS_SECCOMP) {
        chain_guest_sigsys(sig, info, uctx);
        return;
    }
#if defined(__aarch64__)
    uc->uc_mcontext.regs[0] = (uint64_t)dispatch(nr, args);
#elif defined(__x86_64__)
    uc->uc_mcontext.gregs[REG_RAX] = dispatch(nr, args);
#endif
}

void fd_reinstall_sigsys(void) {
    /* libc sigaction, not a raw syscall: the saved action carries the restorer.
     * The flag lets this one install through our own rt_sigaction trap. */
    fd_install_altstack();
    g_sigsys_reinstall = 1;
    sigaction(SIGSYS, &g_sigsys_act, NULL);
    g_sigsys_reinstall = 0;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGSYS);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
}

static int install_seccomp(void) {
    open_logfd();
    fd_install_altstack();
    atexit(on_exit_log);
    struct sigaction fatal;
    memset(&fatal, 0, sizeof(fatal));
    fatal.sa_sigaction = postmortem;
    fatal.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigaction(SIGSEGV, &fatal, NULL);
    sigaction(SIGABRT, &fatal, NULL);
    sigaction(SIGBUS, &fatal, NULL);
    sigaction(SIGILL, &fatal, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = on_sigsys;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    if (sigaction(SIGSYS, &sa, NULL)) return -1;
    g_sigsys_act = sa;
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, SIGSYS);
    sigprocmask(SIG_UNBLOCK, &unblock, NULL);

    int nrs[] = {
        NR_openat, NR_getuid, NR_geteuid, NR_getgid, NR_getegid, NR_setuid, NR_setgid,
        NR_setreuid, NR_setregid, NR_setresuid, NR_setresgid, NR_setfsuid, NR_setfsgid, NR_setgroups,
        NR_faccessat, NR_faccessat2, NR_newfstatat, NR_statx, NR_openat2,
        NR_readlinkat, NR_getcwd, NR_read, NR_pread64, NR_lseek,
        NR_mkdirat, NR_unlinkat, NR_symlinkat, NR_renameat,
        NR_ioctl, NR_mmap, NR_close, NR_mount, NR_umount2, NR_chroot, NR_reboot, NR_execve,
        NR_prctl, NR_capget, NR_capset, NR_unshare, NR_setns, NR_swapon, NR_swapoff,
        NR_sethostname, NR_setdomainname, NR_init_module, NR_delete_module, NR_keyctl,
        NR_mknodat, NR_ioprio_set, NR_sched_setscheduler, NR_setpriority, NR_quotactl,
        NR_acct, NR_syslog, NR_adjtimex, NR_clock_settime, NR_clock_adjtime, NR_settimeofday,
        NR_add_key, NR_request_key, NR_finit_module, NR_bpf,
        NR_rt_sigaction, NR_rt_sigprocmask, NR_rt_sigsuspend,
        NR_ppoll, NR_pselect6, NR_epoll_pwait, NR_epoll_pwait2,
        NR_getxattr, NR_lgetxattr,
#ifdef NR_open
        NR_open,
#endif
    };
    int nn = (int)(sizeof(nrs) / sizeof(nrs[0]));
    /* filter: load nr; for each trapped nr, jeq trap; finally allow. Max insns generous. */
    struct sock_filter filt[512];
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
    char hook[640];
    snprintf(hook, sizeof(hook), "%s/libfd_hook.so", g_native);
    if (access(hook, R_OK)) fprintf(stderr, "hook library missing %s\n", hook);
    else fprintf(stderr, "hook library readable\n");
    return 0;
}

static void *selftest_thread(void *arg) {
    (void)arg;
    unsigned long full = ~0ul;
    syscall(NR_rt_sigprocmask, SIG_SETMASK, &full, 0, 8);
    if (syscall(NR_setuid, 0) != 0) {
        fprintf(stderr, "thread SIGSYS failed\n");
        _exit(1);
    }
    return NULL;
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
    load_allow();

    if (!strcmp(argv[2], "--rewrite") && argc >= 4) {
        char out[1024];
        guest_path(argv[3], out, sizeof(out));
        puts(out);
        return 0;
    }
    if (!strcmp(argv[2], "--untranslate") && argc >= 4) {
        char out[1024];
        guest_from_host(argv[3], out, sizeof(out));
        puts(out);
        return 0;
    }
    if (!strcmp(argv[2], "--binderd")) return fd_binderd_main(g_root);
    if (!strcmp(argv[2], "--props")) return fd_props_serve(g_root);
    if (!strcmp(argv[2], "--composer")) return fd_composer_serve(g_root);
    if (!strcmp(argv[2], "--inputd")) return fd_inputd_serve(g_root);
    if (!strcmp(argv[2], "--probe")) return run_probe(g_root);
    if (!strcmp(argv[2], "--selftest")) {
        if (install_seccomp()) {
            fprintf(stderr, "selftest seccomp failed: %s\n", strerror(errno));
            return 1;
        }
        if (syscall(NR_setuid, 0) != 0) { fprintf(stderr, "setuid not emulated\n"); return 1; }
        if (syscall(NR_mount, 0, 0, 0, 0, 0) != 0) { fprintf(stderr, "mount not emulated\n"); return 1; }
        if (syscall(NR_chroot, 0) != 0) { fprintf(stderr, "chroot not emulated\n"); return 1; }
        if (syscall(NR_unshare, 0) != 0) { fprintf(stderr, "unshare not emulated\n"); return 1; }
        if (syscall(NR_sethostname, 0, 0) != 0) { fprintf(stderr, "sethostname not emulated\n"); return 1; }
        if (syscall(NR_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) { fprintf(stderr, "prctl not emulated\n"); return 1; }
        struct sigaction ign;
        memset(&ign, 0, sizeof(ign));
        ign.sa_handler = SIG_DFL;
        syscall(NR_rt_sigaction, SIGSYS, &ign, NULL, 8);
        unsigned long block = 1ul << (SIGSYS - 1);
        syscall(NR_rt_sigprocmask, SIG_BLOCK, &block, 0, 8);
        fd_reinstall_sigsys();
        if (syscall(NR_setgid, 0) != 0) { fprintf(stderr, "handler was replaced\n"); return 1; }
        if (syscall(NR_swapon, 0, 0) != 0) { fprintf(stderr, "swapon not emulated\n"); return 1; }
        unsigned long full = ~0ul;
        syscall(NR_rt_sigprocmask, SIG_SETMASK, &full, 0, 8);
        if (syscall(NR_getuid, 0) != 0) { fprintf(stderr, "SIGSYS stayed masked\n"); return 1; }
        pthread_t th;
        if (pthread_create(&th, NULL, selftest_thread, NULL) == 0) pthread_join(th, NULL);
        fprintf(stderr, "selftest ok\n");
        return 0;
    }

    snprintf(g_exe, sizeof(g_exe), "%s", argv[2]);
    if (g_exe[0] != '/') {
        char resolved[1024];
        guest_from_host(g_exe, resolved, sizeof(resolved));
        snprintf(g_exe, sizeof(g_exe), "%s", resolved);
    }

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
    uint64_t at_phdr = prog_elf.phdr;
    uint64_t at_phnum = prog_elf.phnum;
    char linker_guest[256];
    linker_guest[0] = 0;
    int linker_direct = 0;
    if (prog_elf.interp[0]) {
        char ip[1024];
        guest_path(prog_elf.interp, ip, sizeof(ip));
        if (access(ip, R_OK)) snprintf(ip, sizeof(ip), "%s", prog_elf.interp);
        if (load_elf(ip, &interp_elf)) {
            fprintf(stderr, "fd_rt: cannot load interpreter %s\n", ip);
            return 127;
        }
        /* Direct linker64 mode: AT_ENTRY is the linker's own entry, so bionic
         * loads argv[1] as the executable. AT_PHDR describes the linker. */
        entry = interp_elf.entry;
        at_base = 0;
        at_phdr = interp_elf.phdr;
        at_phnum = interp_elf.phnum;
        snprintf(linker_guest, sizeof(linker_guest), "%s", prog_elf.interp);
        linker_direct = 1;
        fprintf(stderr, "fd_rt: linker64 loads %s\n", g_exe);
    } else if (strstr(g_exe, "linker64")) {
        linker_direct = 1;
        fprintf(stderr, "fd_rt: linker64 direct %s\n", g_exe);
    }

    int gargc = argc - 2;
    if (gargc > 58) gargc = 58;
    size_t stack_size = 2 << 20;
    uint8_t *stack = mmap(NULL, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED) return 127;
    uint8_t *sp = stack + stack_size;
    char *gargv[64];
    if (linker_direct && prog_elf.interp[0]) {
        gargv[0] = linker_guest;
        gargv[1] = g_exe[0] ? g_exe : argv[2];
        for (int i = 1; i < gargc; i++) gargv[i + 1] = argv[i + 2];
        gargc += 1;
    } else {
        gargv[0] = g_exe[0] ? g_exe : argv[2];
        for (int i = 1; i < gargc; i++) gargv[i] = argv[i + 2];
    }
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

    char envbuf[13][4096];
    snprintf(envbuf[0], sizeof(envbuf[0]), "PATH=/system/bin:/vendor/bin");
    snprintf(envbuf[1], sizeof(envbuf[1]), "ANDROID_ROOT=/system");
    snprintf(envbuf[2], sizeof(envbuf[2]), "ANDROID_DATA=/data");
    snprintf(envbuf[3], sizeof(envbuf[3]), "LD_CONFIG_FILE=/linkerconfig/ld.config.txt");
    snprintf(envbuf[4], sizeof(envbuf[4]), "FLYUNUSED=1");
    snprintf(envbuf[5], sizeof(envbuf[5]), "FLYDROID_ROOT=%s", g_root);
    snprintf(envbuf[6], sizeof(envbuf[6]), "ANDROID_ART_ROOT=/apex/com.android.art");
    snprintf(envbuf[7], sizeof(envbuf[7]), "ANDROID_I18N_ROOT=/apex/com.android.i18n");
    snprintf(envbuf[8], sizeof(envbuf[8]), "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata");
    const char *zsock = getenv("ANDROID_SOCKET_zygote");
    int envc = 9;
    if (zsock && zsock[0]) {
        snprintf(envbuf[envc], sizeof(envbuf[envc]), "ANDROID_SOCKET_zygote=%s", zsock);
        envc++;
    }
    const char *ld_debug = getenv("LD_DEBUG");
    if (ld_debug && ld_debug[0] && envc < 13) {
        snprintf(envbuf[envc], sizeof(envbuf[envc]), "LD_DEBUG=%s", ld_debug);
        envc++;
    }
    const char *ld_path = getenv("LD_LIBRARY_PATH");
    if (ld_path && ld_path[0] && envc < 13) {
        snprintf(envbuf[envc], sizeof(envbuf[envc]), "LD_LIBRARY_PATH=%s", ld_path);
        envc++;
    }
    /* Guest path, redirected to nativeLibraryDir. A host /data/app path would be
     * rewritten into the guest root and the linker would not find the library. */
    char preload[640];
    const char *hook = getenv("FLYDROID_HOOK");
    if (hook && hook[0]) snprintf(preload, sizeof(preload), "LD_PRELOAD=%s", hook);
    else snprintf(preload, sizeof(preload), "LD_PRELOAD=/fly/lib/libfd_hook.so");
    uint64_t env_ptr[16];
    size_t plen = strlen(preload) + 1;
    sp -= plen;
    memcpy(sp, preload, plen);
    env_ptr[envc] = (uint64_t)sp;
    for (int i = envc - 1; i >= 0; i--) {
        size_t len = strlen(envbuf[i]) + 1;
        sp -= len;
        memcpy(sp, envbuf[i], len);
        env_ptr[i] = (uint64_t)sp;
    }
    sp = (uint8_t *)((uintptr_t)sp & ~0xfull);

    uint64_t aux[] = {
        3, at_phdr,
        4, 56,
        5, at_phnum,
        6, 4096,
        7, at_base,
        8, 0,
        9, entry,
        11, 0,
        12, 0,
        13, 0,
        14, 0,
        23, 0,
        25, at_random,
        16, 0,
        17, 100,
        31, 0,
        0, 0
    };
    /* AT_EXECFN: guest path, not the host fd_rt binary. */
    size_t exe_len = strlen(g_exe) + 1;
    sp -= exe_len;
    memcpy(sp, g_exe, exe_len);
    aux[31] = (uint64_t)sp;
    int auxc = (int)(sizeof(aux) / sizeof(aux[0]));
    size_t words = 1 + (size_t)gargc + 1 + (size_t)envc + 1 + 1 + (size_t)auxc;
    sp -= words * 8 + 64;
    sp = (uint8_t *)((uintptr_t)sp & ~0xfull);
    uint64_t *w = (uint64_t *)sp;
    *w++ = (uint64_t)gargc;
    for (int i = 0; i < gargc; i++) *w++ = argv_ptr[i];
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = env_ptr[i];
    *w++ = env_ptr[envc];
    *w++ = 0;
    for (int i = 0; i < auxc; i++) *w++ = aux[i];

    setenv("FLYDROID_EXE", g_exe, 1);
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
