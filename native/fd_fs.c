/* App-private path helpers. Original flydroid code. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

int fd_rm_rf(const char *path) {
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT ? 0 : -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return -1;
        struct dirent *de;
        int rc = 0;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char child[4096];
            if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >= (int)sizeof(child)) {
                rc = -1;
                break;
            }
            if (fd_rm_rf(child)) rc = -1;
        }
        closedir(d);
        if (rc) return -1;
        return rmdir(path);
    }
    return unlink(path);
}

static int mkdir_one(const char *path, char *err, size_t err_len) {
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return 0;
        /* A file or symlink is in the way. Replace it so a retry can continue. */
        if (fd_rm_rf(path)) {
            fd_set_err(err, err_len, "replace", path);
            return -1;
        }
    } else if (errno != ENOENT) {
        /* EACCES on a parent we do not own is handled by the caller. */
        if (errno == EACCES || errno == EPERM) return 1;
        fd_set_err(err, err_len, "stat", path);
        return -1;
    }
    if (mkdir(path, 0755) == 0) return 0;
    if (errno == EEXIST) {
        if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
        if (lstat(path, &st) == 0 && (S_ISLNK(st.st_mode) || S_ISREG(st.st_mode))) {
            if (fd_rm_rf(path) == 0 && mkdir(path, 0755) == 0) return 0;
        }
    }
    fd_set_err(err, err_len, "mkdir", path);
    return -1;
}

int fd_mkdirs(const char *path, char *err, size_t err_len) {
    if (!path || !path[0]) {
        errno = EINVAL;
        fd_set_err(err, err_len, "mkdir", path ? path : "");
        return -1;
    }
    char tmp[4096];
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        fd_set_err(err, err_len, "mkdir", path);
        return -1;
    }
    memcpy(tmp, path, n + 1);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;

    for (size_t i = 1; i <= n; i++) {
        if (tmp[i] != '/' && tmp[i] != 0) continue;
        char saved = tmp[i];
        tmp[i] = 0;
        /* Skip the empty prefix of an absolute path. */
        if (tmp[0] && !(tmp[0] == '/' && tmp[1] == 0)) {
            int rc = mkdir_one(tmp, err, err_len);
            if (rc < 0) return -1;
            /* rc == 1: this prefix is outside the app sandbox. Keep walking. */
        }
        tmp[i] = saved;
    }
    struct stat st;
    if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
    if (lstat(path, &st) != 0) fd_set_err(err, err_len, "mkdir", path);
    else {
        errno = ENOTDIR;
        fd_set_err(err, err_len, "mkdir", path);
    }
    return -1;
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
    if (!slash || slash == tmp) return 0;
    *slash = 0;
    return fd_mkdirs(tmp, err, err_len);
}
