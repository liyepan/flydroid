/* Host helper for unpack and boot checks. SPDX-License-Identifier: Apache-2.0 */
#include "fd.h"
#include "fd_apex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void progress(const char *stage, int percent, const char *detail, void *user) {
    (void)user;
    fprintf(stderr, "[%s %d%%] %s\n", stage, percent, detail ? detail : "");
}

int main(int argc, char **argv) {
    char err[512] = {0};
    if (argc < 2) {
        fprintf(stderr, "usage: fd_host unpack ZIP OUT | erofs IMG OUT | boot ROOT RUNTIME | status ROOT\n");
        return 2;
    }
    if (!strcmp(argv[1], "unpack") && argc == 4) {
        if (fd_unpack_update_zip(argv[2], argv[3], progress, NULL, err, sizeof(err))) {
            fprintf(stderr, "unpack failed: %s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(argv[1], "erofs") && argc == 4) {
        char files[4096];
        snprintf(files, sizeof(files), "%s", argv[3]);
        char *slash = strrchr(files, '/');
        if (!slash || slash == files) { fprintf(stderr, "output needs a parent directory\n"); return 2; }
        *slash = 0;
        if (fd_sandbox_begin(files, err, sizeof(err)) || fd_mkdirs(argv[3], err, sizeof(err))) {
            fprintf(stderr, "sandbox: %s\n", err);
            return 1;
        }
        if (fd_extract_erofs(argv[2], argv[3], err, sizeof(err))) {
            fd_sandbox_end();
            fprintf(stderr, "erofs failed: %s\n", err);
            return 1;
        }
        fd_sandbox_end();
        return 0;
    }
    if (!strcmp(argv[1], "boot") && argc == 4) {
        if (fd_prepare_guest(argv[2], err, sizeof(err)) || fd_boot_guest(argv[2], argv[3], NULL, err, sizeof(err))) {
            fprintf(stderr, "boot failed: %s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(argv[1], "ldcheck") && argc == 3) {
        if (fd_linker_config_ok(argv[2], err, sizeof(err))) {
            fprintf(stderr, "%s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(argv[1], "status") && argc == 3) {
        char buf[2048];
        if (fd_boot_status(argv[2], buf, sizeof(buf))) return 1;
        fputs(buf, stdout);
        return 0;
    }
    fprintf(stderr, "bad args\n");
    return 2;
}
