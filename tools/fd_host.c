/* Host helper for unpack and boot checks. SPDX-License-Identifier: Apache-2.0 */
#include "fd.h"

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
        if (fd_extract_erofs(argv[2], argv[3], err, sizeof(err))) {
            fprintf(stderr, "erofs failed: %s\n", err);
            return 1;
        }
        return 0;
    }
    if (!strcmp(argv[1], "boot") && argc == 4) {
        if (fd_prepare_guest(argv[2], err, sizeof(err)) || fd_boot_guest(argv[2], argv[3], err, sizeof(err))) {
            fprintf(stderr, "boot failed: %s\n", err);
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
