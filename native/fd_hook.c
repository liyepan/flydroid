/* Guest libc preload: path rewrite and userspace binder when seccomp is unavailable.
 * Original flydroid code. SPDX-License-Identifier: Apache-2.0
 */
#define _GNU_SOURCE
#include "fd_binder.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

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
    return real_ioctl(fd, req, arg);
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
    static void *(*real_mmap)(void *, size_t, int, int, int, off_t);
    if (!real_mmap) real_mmap = dlsym(RTLD_NEXT, "mmap");
    if (fd >= 0 && fd_binder_is_fd(fd)) return fd_binder_mmap(fd, len);
    return real_mmap(addr, len, prot, flags, fd, off);
}

int close(int fd) {
    static int (*real_close)(int);
    if (!real_close) real_close = dlsym(RTLD_NEXT, "close");
    if (fd_binder_is_fd(fd)) {
        fd_binder_close(fd);
        return 0;
    }
    return real_close(fd);
}
