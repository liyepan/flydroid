/* App-private directory fd. Original flydroid code. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fd = -1;
static char g_root[4096];

void fd_set_err(char *err, size_t err_len, const char *op, const char *path) {
    if (!err || err_len == 0) return;
    int e = errno ? errno : EIO;
    snprintf(err, err_len, "%s %s: %s", op ? op : "error", path ? path : "", strerror(e));
}

int fd_safe_name(const char *name) {
    if (!name || !name[0]) return 0;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 0;
    if (name[0] == '/' || name[0] == '\\') return 0;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p == '/' || *p == '\\' || *p < 0x20) return 0;
    }
    return 1;
}

int fd_sandbox_active(void) { return g_fd >= 0; }

void fd_sandbox_end(void) {
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_root[0] = 0;
}

int fd_sandbox_begin(const char *files_dir, char *err, size_t err_len) {
    fd_sandbox_end();
    if (!files_dir || !files_dir[0]) {
        errno = EINVAL;
        fd_set_err(err, err_len, "open", files_dir ? files_dir : "");
        return -1;
    }
    size_t n = strlen(files_dir);
    if (n >= sizeof(g_root)) {
        errno = ENAMETOOLONG;
        fd_set_err(err, err_len, "open", files_dir);
        return -1;
    }
    memcpy(g_root, files_dir, n + 1);
    while (n > 1 && g_root[n - 1] == '/') g_root[--n] = 0;
    /* Follow parent symlinks only to enter the app directory. Never modify them. */
    g_fd = open(g_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (g_fd < 0) {
        fd_set_err(err, err_len, "open", g_root);
        g_root[0] = 0;
        return -1;
    }
    return 0;
}

/* Relative path under the sandbox. Empty means the sandbox root itself. */
static int rel_of(const char *path, char *rel, size_t rel_len) {
    if (g_fd < 0 || !path) {
        errno = EPERM;
        return -1;
    }
    size_t rn = strlen(g_root);
    if (!strcmp(path, g_root)) {
        if (rel_len) rel[0] = 0;
        return 0;
    }
    if (strncmp(path, g_root, rn) || path[rn] != '/') {
        errno = EPERM;
        return -1;
    }
    const char *p = path + rn + 1;
    if (strlen(p) >= rel_len) {
        errno = ENAMETOOLONG;
        return -1;
    }
    /* Reject . and .. so a guest name cannot climb out. */
    const char *c = p;
    while (*c) {
        const char *slash = strchr(c, '/');
        size_t n = slash ? (size_t)(slash - c) : strlen(c);
        if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) {
            errno = EPERM;
            return -1;
        }
        if (!slash) break;
        c = slash + 1;
    }
    snprintf(rel, rel_len, "%s", p);
    return 1;
}

static int open_dir_at(int dirfd, const char *name) {
    return openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Walk to the parent of rel. Creates missing directories. Never leaves the sandbox fd. */
static int parent_fd(const char *rel, char *base, size_t base_len, int create, char *err, size_t err_len) {
    int fd = dup(g_fd);
    if (fd < 0) return -1;
    const char *slash = strrchr(rel, '/');
    if (!slash) {
        if (strlen(rel) >= base_len) {
            close(fd);
            errno = ENAMETOOLONG;
            return -1;
        }
        snprintf(base, base_len, "%s", rel);
        return fd;
    }
    size_t plen = (size_t)(slash - rel);
    char prefix[4096];
    if (plen >= sizeof(prefix)) {
        close(fd);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(prefix, rel, plen);
    prefix[plen] = 0;
    snprintf(base, base_len, "%s", slash + 1);
    char *save = NULL;
    for (char *tok = strtok_r(prefix, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        int next = open_dir_at(fd, tok);
        if (next < 0 && create && (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)) {
            struct stat st;
            if (fstatat(fd, tok, &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode)) {
                /* Replace only a name inside the sandbox, never the sandbox root. */
                if (S_ISDIR(st.st_mode)) {
                    close(fd);
                    errno = EISDIR;
                    return -1;
                }
                if (unlinkat(fd, tok, 0)) {
                    fd_set_err(err, err_len, "replace", tok);
                    close(fd);
                    return -1;
                }
            }
            if (mkdirat(fd, tok, 0755) && errno != EEXIST) {
                fd_set_err(err, err_len, "mkdir", tok);
                close(fd);
                return -1;
            }
            next = open_dir_at(fd, tok);
        }
        if (next < 0) {
            fd_set_err(err, err_len, "open", tok);
            close(fd);
            return -1;
        }
        close(fd);
        fd = next;
    }
    return fd;
}

int fd_lstat_sb(const char *path, struct stat *st) {
    char rel[4096];
    int kind = rel_of(path, rel, sizeof(rel));
    if (kind < 0) return -1;
    if (kind == 0) return fstat(g_fd, st);
    char base[256];
    char err[8];
    int pfd = parent_fd(rel, base, sizeof(base), 0, err, sizeof(err));
    if (pfd < 0) return -1;
    int rc = fstatat(pfd, base, st, AT_SYMLINK_NOFOLLOW);
    int saved = errno;
    close(pfd);
    errno = saved;
    return rc;
}

static int rm_at(int dirfd, const char *name) {
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dirfd, name, 0);
    int fd = open_dir_at(dirfd, name);
    if (fd < 0) return -1;
    /* Recurse with the directory fd. Names come from this directory only. */
    int dupfd = dup(fd);
    if (dupfd < 0) { close(fd); return -1; }
    /* Use fdopendir on a dup so closedir does not steal fd. */
    /* Implemented below via a small loop using getdents is unnecessary; use fdopendir. */
    close(fd);
    /* Re-open for listing. */
    fd = dupfd;
    char proc[64];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
    /* Stay inside the sandbox: list via the already-open directory fd, not a rebuilt path. */
    int rc = 0;
    /* fdopendir takes ownership of fd. */
    /* We cannot include dirent at the top without using it; include is fine. */
    extern int fd_rm_dirfd(int dirfd);
    rc = fd_rm_dirfd(fd);
    if (rc) return -1;
    return unlinkat(dirfd, name, AT_REMOVEDIR);
}

int fd_rm_dirfd(int dirfd);

#include <dirent.h>

int fd_rm_dirfd(int dfd) {
    DIR *d = fdopendir(dfd);
    if (!d) {
        close(dfd);
        return -1;
    }
    struct dirent *de;
    int rc = 0;
    int listfd = dirfd(d);
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (rm_at(listfd, de->d_name)) rc = -1;
    }
    closedir(d);
    return rc;
}

int fd_rm_rf(const char *path) {
    char rel[4096];
    int kind = rel_of(path, rel, sizeof(rel));
    if (kind < 0) return -1;
    if (kind == 0) {
        errno = EPERM; /* never delete or replace the sandbox root */
        return -1;
    }
    char base[256];
    char err[8];
    int pfd = parent_fd(rel, base, sizeof(base), 0, err, sizeof(err));
    if (pfd < 0) return errno == ENOENT ? 0 : -1;
    int rc = rm_at(pfd, base);
    close(pfd);
    return rc;
}

int fd_mkdirs(const char *path, char *err, size_t err_len) {
    char rel[4096];
    int kind = rel_of(path, rel, sizeof(rel));
    if (kind < 0) {
        fd_set_err(err, err_len, "mkdir", path ? path : "");
        return -1;
    }
    if (kind == 0) return 0; /* sandbox root already open; do not replace it */
    char base[256];
    int pfd = parent_fd(rel, base, sizeof(base), 1, err, err_len);
    if (pfd < 0) return -1;
    struct stat st;
    if (fstatat(pfd, base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISDIR(st.st_mode)) {
            close(pfd);
            return 0;
        }
        if (unlinkat(pfd, base, 0)) {
            fd_set_err(err, err_len, "replace", path);
            close(pfd);
            return -1;
        }
    } else if (errno != ENOENT) {
        fd_set_err(err, err_len, "stat", path);
        close(pfd);
        return -1;
    }
    if (mkdirat(pfd, base, 0755) && errno != EEXIST) {
        fd_set_err(err, err_len, "mkdir", path);
        close(pfd);
        return -1;
    }
    close(pfd);
    return 0;
}

int fd_mkdir_parent(const char *path, char *err, size_t err_len) {
    char tmp[4096];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        fd_set_err(err, err_len, "mkdir", path);
        return -1;
    }
    memcpy(tmp, path, n + 1);
    char *slash = strrchr(tmp, '/');
    if (!slash) return 0;
    *slash = 0;
    if (!strcmp(tmp, g_root) || tmp[0] == 0) return 0;
    return fd_mkdirs(tmp, err, err_len);
}

int fd_unlink_sb(const char *path) {
    return fd_rm_rf(path);
}

int fd_symlink_sb(const char *target, const char *linkpath, char *err, size_t err_len) {
    char rel[4096];
    int kind = rel_of(linkpath, rel, sizeof(rel));
    if (kind <= 0) {
        errno = EPERM;
        fd_set_err(err, err_len, "symlink", linkpath);
        return -1;
    }
    if (fd_mkdir_parent(linkpath, err, err_len)) return -1;
    char base[256];
    int pfd = parent_fd(rel, base, sizeof(base), 1, err, err_len);
    if (pfd < 0) return -1;
    struct stat st;
    if (fstatat(pfd, base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISDIR(st.st_mode)) {
            if (rm_at(pfd, base)) {
                fd_set_err(err, err_len, "replace", linkpath);
                close(pfd);
                return -1;
            }
        } else if (unlinkat(pfd, base, 0)) {
            fd_set_err(err, err_len, "replace", linkpath);
            close(pfd);
            return -1;
        }
    }
    /* Store the guest target as written, including an absolute target. Do not follow it. */
    if (symlinkat(target, pfd, base)) {
        fd_set_err(err, err_len, "symlink", linkpath);
        close(pfd);
        return -1;
    }
    close(pfd);
    return 0;
}

int fd_open_sb(const char *path, int flags, int mode) {
    char rel[4096];
    int kind = rel_of(path, rel, sizeof(rel));
    if (kind <= 0) {
        errno = EPERM;
        return -1;
    }
    char base[256];
    char err[128];
    int pfd = parent_fd(rel, base, sizeof(base), (flags & O_CREAT) ? 1 : 0, err, sizeof(err));
    if (pfd < 0) return -1;
    if (flags & O_CREAT) {
        struct stat st;
        if (fstatat(pfd, base, &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISREG(st.st_mode)) {
            if (rm_at(pfd, base)) {
                close(pfd);
                return -1;
            }
        }
    }
    int fd = openat(pfd, base, flags | O_NOFOLLOW | O_CLOEXEC, mode);
    int saved = errno;
    close(pfd);
    errno = saved;
    return fd;
}
