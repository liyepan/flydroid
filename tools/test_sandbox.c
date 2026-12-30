/* Host test: filesDir under a symlinked parent. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail(const char *msg) {
    fprintf(stderr, "FAIL %s\n", msg);
    return 1;
}

int main(void) {
    char err[256] = {0};
    if (system("rm -rf /tmp/fd-sb && mkdir -p /tmp/fd-sb/real/files /tmp/fd-sb/outside && "
               "ln -s /tmp/fd-sb/real /tmp/fd-sb/user0 && "
               "ln -s /tmp/fd-sb/outside /tmp/fd-sb/real/files/escape && "
               "echo keep > /tmp/fd-sb/outside/marker") != 0) {
        return fail("setup");
    }
    const char *files = "/tmp/fd-sb/user0/files";
    if (fd_sandbox_begin(files, err, sizeof(err))) return fail(err);

    /* Must not replace the symlinked parent or the sandbox root. */
    if (fd_mkdirs("/tmp/fd-sb/user0", err, sizeof(err)) == 0) return fail("replaced parent");
    if (fd_rm_rf(files) == 0) return fail("removed sandbox root");

    char guest[256];
    snprintf(guest, sizeof(guest), "%s/guest/root", files);
    if (fd_mkdirs(guest, err, sizeof(err))) return fail(err);

    /* A symlink inside filesDir may be replaced; its target must stay untouched. */
    char escape[256];
    snprintf(escape, sizeof(escape), "%s/escape/child", files);
    if (fd_mkdirs(escape, err, sizeof(err))) return fail(err);
    struct stat st;
    if (lstat("/tmp/fd-sb/user0", &st) || !S_ISLNK(st.st_mode)) return fail("parent symlink changed");
    if (access("/tmp/fd-sb/outside/marker", R_OK)) return fail("outside marker lost");
    if (access("/tmp/fd-sb/outside/child", F_OK) == 0) return fail("wrote through symlink");

    char linkp[256];
    snprintf(linkp, sizeof(linkp), "%s/guest/root/libc.so", files);
    if (fd_symlink_sb("/apex/com.android.runtime/lib64/bionic/libc.so", linkp, err, sizeof(err))) return fail(err);
    char target[256];
    ssize_t n = readlink(linkp, target, sizeof(target) - 1);
    if (n < 0) return fail("symlink missing");
    target[n] = 0;
    if (strcmp(target, "/apex/com.android.runtime/lib64/bionic/libc.so")) return fail("symlink followed or rewritten");
    if (lstat(linkp, &st) || !S_ISLNK(st.st_mode)) return fail("not stored as symlink");

    fd_sandbox_end();
    printf("sandbox ok\n");
    return 0;
}
