/* Guest libc preload: path rewrite and userspace binder when seccomp is unavailable.
 * Original flydroid code. SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include "fd_binder.h"
#include "fd_props.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#define ASHMEM_MAX 64
static int g_ashmem_fd[ASHMEM_MAX];
static size_t g_ashmem_sz[ASHMEM_MAX];
static char g_ashmem_nm[ASHMEM_MAX][64];
static int g_ashmem_ready;

static void ashmem_ready(void) {
    if (g_ashmem_ready) return;
    for (int i = 0; i < ASHMEM_MAX; i++) g_ashmem_fd[i] = -1;
    g_ashmem_ready = 1;
}

static int ashmem_slot(int fd) {
    ashmem_ready();
    for (int i = 0; i < ASHMEM_MAX; i++) if (g_ashmem_fd[i] == fd) return i;
    return -1;
}

static int ashmem_open(void) {
    ashmem_ready();
    int fd = (int)syscall(SYS_memfd_create, "flydroid-ashmem", 0);
    if (fd < 0) return -1;
    for (int i = 0; i < ASHMEM_MAX; i++) {
        if (g_ashmem_fd[i] < 0) {
            g_ashmem_fd[i] = fd;
            g_ashmem_sz[i] = 0;
            g_ashmem_nm[i][0] = 0;
            return fd;
        }
    }
    return fd;
}

static int ashmem_ioctl(int fd, unsigned long req, void *arg) {
    int slot = ashmem_slot(fd);
    if (slot < 0) return -1;
    unsigned nr = req & 0xff;
    if (nr == 1 && arg) { snprintf(g_ashmem_nm[slot], sizeof(g_ashmem_nm[slot]), "%s", (char *)arg); return 0; }
    if (nr == 2 && arg) { snprintf((char *)arg, 256, "%s", g_ashmem_nm[slot]); return 0; }
    if (nr == 3) {
        size_t sz = (size_t)(uintptr_t)arg;
        if (ftruncate(fd, (off_t)sz)) return -1;
        g_ashmem_sz[slot] = sz;
        return 0;
    }
    if (nr == 4) return (int)g_ashmem_sz[slot];
    return 0;
}

static char g_root[512];
static char g_native[512];
static char g_allow[12][512];
static int g_nallow;

static int prefix_of(const char *path, const char *pre) {
    size_t n = strlen(pre);
    return !strncmp(path, pre, n) && (path[n] == 0 || path[n] == '/');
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
    const char *env = getenv("FLYDROID_ALLOW");
    if (env && env[0]) {
        char buf[2048];
        snprintf(buf, sizeof(buf), "%s", env);
        char *save = NULL;
        for (char *tok = strtok_r(buf, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) add_allow(tok);
    }
    if (g_root[0]) add_allow(g_root);
    const char *nat = getenv("FLYDROID_NATIVE");
    if (nat && nat[0] == '/') snprintf(g_native, sizeof(g_native), "%s", nat);
    if (g_native[0]) add_allow(g_native);
}

__attribute__((constructor)) static void init_root(void) {
    const char *r = getenv("FLYDROID_ROOT");
    if (r) snprintf(g_root, sizeof(g_root), "%s", r);
    load_allow();
    if (g_root[0]) fd_props_load(g_root);
    /* Linker has started. Put our SIGSYS handler back if the guest replaced it. */
    void (*reinstall)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "fd_reinstall_sigsys");
    if (reinstall) reinstall();
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *old) {
    static int (*real_sigaction)(int, const struct sigaction *, struct sigaction *);
    if (!real_sigaction) real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    if (sig == SIGSYS) {
        if (old) real_sigaction(SIGSYS, NULL, old);
        return 0;
    }
    if (act) {
        struct sigaction copy = *act;
        sigdelset(&copy.sa_mask, SIGSYS);
        return real_sigaction(sig, &copy, old);
    }
    return real_sigaction(sig, act, old);
}

int sigprocmask(int how, const sigset_t *set, sigset_t *old) {
    static int (*real_mask)(int, const sigset_t *, sigset_t *);
    if (!real_mask) real_mask = dlsym(RTLD_NEXT, "sigprocmask");
    if (set && (how == SIG_BLOCK || how == SIG_SETMASK)) {
        sigset_t copy = *set;
        sigdelset(&copy, SIGSYS);
        return real_mask(how, &copy, old);
    }
    return real_mask(how, set, old);
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *old) {
    return sigprocmask(how, set, old);
}

static int guest_prefix(const char *path) {
    static const char *roots[] = {
        "/system", "/system_ext", "/product", "/vendor", "/odm", "/apex", "/data",
        "/linkerconfig", "/metadata", "/dev", "/proc", "/sys", "/bin", NULL
    };
    if (!path || path[0] != '/' || !g_root[0]) return 0;
    if (!strncmp(path, g_root, strlen(g_root))) return 0;
    for (int i = 0; i < g_nallow; i++) if (prefix_of(path, g_allow[i])) return 0;
    if (g_native[0] && prefix_of(path, "/fly/lib")) return 0;
    if (!strncmp(path, "/proc/self", 10) || !strncmp(path, "/dev/fd", 7)) return 0;
    if (!strcmp(path, "/dev/null") || !strcmp(path, "/dev/zero") || !strcmp(path, "/dev/urandom")
        || !strcmp(path, "/dev/random")) return 0;
    for (int i = 0; roots[i]; i++) {
        size_t n = strlen(roots[i]);
        if (!strncmp(path, roots[i], n) && (path[n] == 0 || path[n] == '/')) return 1;
    }
    return !strcmp(path, "/");
}

static void rewrite(const char *path, char *out, size_t n) {
    if (path && g_native[0] && prefix_of(path, "/fly/lib")) {
        const char *rest = path + 8;
        if (rest[0] == 0) snprintf(out, n, "%s", g_native);
        else snprintf(out, n, "%s%s", g_native, rest);
        return;
    }
    if (!guest_prefix(path)) {
        snprintf(out, n, "%s", path ? path : "");
        return;
    }
    /* Resolve one absolute symlink hop chain inside the guest root. */
    char cur[1024];
    snprintf(cur, sizeof(cur), "%s", path);
    for (int depth = 0; depth < 16; depth++) {
        char host[1280];
        snprintf(host, sizeof(host), "%s%s", g_root, cur);
        struct stat st;
        if (lstat(host, &st) || !S_ISLNK(st.st_mode)) {
            snprintf(out, n, "%s", host);
            return;
        }
        char target[1024];
        ssize_t tn = readlink(host, target, sizeof(target) - 1);
        if (tn < 0) break;
        target[tn] = 0;
        if (target[0] == '/') snprintf(cur, sizeof(cur), "%s", target);
        else {
            char *slash = strrchr(host, '/');
            if (slash) *slash = 0;
            snprintf(out, n, "%s/%s", host, target);
            return;
        }
    }
    snprintf(out, n, "%s%s", g_root, path);
}

static int is_binder(const char *path) {
    return path && (!strcmp(path, "/dev/binder") || !strcmp(path, "/dev/hwbinder") || !strcmp(path, "/dev/vndbinder"));
}

int open(const char *path, int flags, ...) {
    static int (*real_open)(const char *, int, ...);
    if (!real_open) real_open = dlsym(RTLD_NEXT, "open");
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (is_binder(path)) {
        int fd = fd_binder_open(g_root, path);
        if (fd < 0) { errno = ENOENT; return -1; }
        return fd;
    }
    if (path && !strcmp(path, "/dev/ashmem")) return ashmem_open();
    char real[1280];
    rewrite(path, real, sizeof(real));
    return real_open(real, flags, mode);
}

int openat(int dirfd, const char *path, int flags, ...) {
    static int (*real_openat)(int, const char *, int, ...);
    if (!real_openat) real_openat = dlsym(RTLD_NEXT, "openat");
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (path && path[0] == '/' && is_binder(path)) {
        int fd = fd_binder_open(g_root, path);
        if (fd < 0) { errno = ENOENT; return -1; }
        return fd;
    }
    if (path && !strcmp(path, "/dev/ashmem")) return ashmem_open();
    char real[1280];
    if (path && path[0] == '/') rewrite(path, real, sizeof(real));
    else snprintf(real, sizeof(real), "%s", path ? path : "");
    return real_openat(dirfd, real, flags, mode);
}

int ioctl(int fd, int req, ...) {
    static int (*real_ioctl)(int, int, ...);
    if (!real_ioctl) real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd_binder_is_fd(fd)) return (int)fd_binder_ioctl(fd, (unsigned long)req, (unsigned long)arg);
    if (ashmem_slot(fd) >= 0) return ashmem_ioctl(fd, (unsigned long)req, arg);
    return real_ioctl(fd, req, arg);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    static void *(*real_mmap)(void *, size_t, int, int, int, off_t);
    if (!real_mmap) real_mmap = dlsym(RTLD_NEXT, "mmap");
    if (fd >= 0 && fd_binder_is_fd(fd)) return fd_binder_mmap(fd, len);
    return real_mmap(addr, len, prot, flags, fd, off);
}

static void untranslate(char *buf, size_t n) {
    if (!buf || !g_root[0] || n == 0) return;
    buf[n < 1023 ? n : 1023] = 0;
    const char *prefs[2];
    char alt[512];
    alt[0] = 0;
    if (!strncmp(g_root, "/data/data/", 11)) snprintf(alt, sizeof(alt), "/data/user/0/%s", g_root + 11);
    else if (!strncmp(g_root, "/data/user/0/", 13)) snprintf(alt, sizeof(alt), "/data/data/%s", g_root + 13);
    prefs[0] = g_root;
    prefs[1] = alt;
    for (int i = 0; i < 2; i++) {
        if (!prefs[i][0]) continue;
        size_t plen = strlen(prefs[i]);
        if (strncmp(buf, prefs[i], plen)) continue;
        if (buf[plen] != 0 && buf[plen] != '/') continue;
        if (buf[plen] == 0) snprintf(buf, 1024, "/");
        else memmove(buf, buf + plen, strlen(buf + plen) + 1);
        return;
    }
}

ssize_t readlink(const char *path, char *buf, size_t bufsiz) {
    static ssize_t (*real_readlink)(const char *, char *, size_t);
    if (!real_readlink) real_readlink = dlsym(RTLD_NEXT, "readlink");
    char real[1280];
    if (path && path[0] == '/') rewrite(path, real, sizeof(real));
    else snprintf(real, sizeof(real), "%s", path ? path : "");
    const char *exe = getenv("FLYDROID_EXE");
    if (exe && exe[0] && path && (!strcmp(path, "/proc/self/exe") || !strcmp(path, "/proc/thread-self/exe"))) {
        size_t n = strlen(exe);
        if (n > bufsiz) n = bufsiz;
        memcpy(buf, exe, n);
        return (ssize_t)n;
    }
    ssize_t n = real_readlink(real, buf, bufsiz);
    if (n <= 0 || !buf) return n;
    char tmp[1024];
    size_t copy = (size_t)n < sizeof(tmp) - 1 ? (size_t)n : sizeof(tmp) - 1;
    memcpy(tmp, buf, copy);
    tmp[copy] = 0;
    untranslate(tmp, copy);
    size_t out = strlen(tmp);
    if (out > bufsiz) out = bufsiz;
    memcpy(buf, tmp, out);
    return (ssize_t)out;
}

ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t bufsiz) {
    static ssize_t (*real_readlinkat)(int, const char *, char *, size_t);
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    char real[1280];
    if (path && path[0] == '/') rewrite(path, real, sizeof(real));
    else snprintf(real, sizeof(real), "%s", path ? path : "");
    const char *exe = getenv("FLYDROID_EXE");
    if (exe && exe[0] && path && (!strcmp(path, "/proc/self/exe") || !strcmp(path, "/proc/thread-self/exe"))) {
        size_t n = strlen(exe);
        if (n > bufsiz) n = bufsiz;
        memcpy(buf, exe, n);
        return (ssize_t)n;
    }
    ssize_t n = real_readlinkat(dirfd, real, buf, bufsiz);
    if (n <= 0 || !buf) return n;
    char tmp[1024];
    size_t copy = (size_t)n < sizeof(tmp) - 1 ? (size_t)n : sizeof(tmp) - 1;
    memcpy(tmp, buf, copy);
    tmp[copy] = 0;
    untranslate(tmp, copy);
    size_t out = strlen(tmp);
    if (out > bufsiz) out = bufsiz;
    memcpy(buf, tmp, out);
    return (ssize_t)out;
}

char *getcwd(char *buf, size_t size) {
    static char *(*real_getcwd)(char *, size_t);
    if (!real_getcwd) real_getcwd = dlsym(RTLD_NEXT, "getcwd");
    char *got = real_getcwd(buf, size);
    if (got) untranslate(got, strlen(got));
    return got;
}

int close(int fd) {
    static int (*real_close)(int);
    if (!real_close) real_close = dlsym(RTLD_NEXT, "close");
    if (fd_binder_is_fd(fd)) {
        fd_binder_close(fd);
        return 0;
    }
    int slot = ashmem_slot(fd);
    if (slot >= 0) g_ashmem_fd[slot] = -1;
    return real_close(fd);
}

struct prop_info;

int __system_property_get(const char *name, char *value) {
    const char *v = fd_props_get(name);
    if (!v) {
        if (value) value[0] = 0;
        return 0;
    }
    size_t n = strlen(v);
    if (value) {
        memcpy(value, v, n + 1);
    }
    return (int)n;
}

const struct prop_info *__system_property_find(const char *name) {
    const fd_prop *p = fd_props_find(name);
    return p ? (const struct prop_info *)p : NULL;
}

void __system_property_read_callback(const struct prop_info *pi,
                                    void (*callback)(void *, const char *, const char *, uint32_t),
                                    void *cookie) {
    if (!pi || !callback) return;
    const fd_prop *p = (const fd_prop *)pi;
    callback(cookie, p->name, p->value, 1);
}

int __system_property_read(const struct prop_info *pi, char *name, char *value) {
    if (!pi) return 0;
    const fd_prop *p = (const fd_prop *)pi;
    if (name) snprintf(name, 96, "%s", p->name);
    if (value) snprintf(value, 384, "%s", p->value);
    return (int)strlen(p->value);
}

