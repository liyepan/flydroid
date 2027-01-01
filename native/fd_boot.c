/* Guest preparation, boot sequence, software framebuffer. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd.h"
#include "fd_apex.h"
#include "fd_display.h"
#include "fd_props.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define FB_W_MAX 2160
#define FB_H_MAX 3840

static pid_t spawn_argv(const char *runtime, const char *root, char **gargv, const char *log_name, int sockfd);
static void snapshot_sigsys(const char *root);

static void set_status(const char *root, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/status.txt", root);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text);
        close(fd);
    }
}

static void append_log(const char *root, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/boot.log", root);
    int fd = open(path, O_CREAT | O_APPEND | O_WRONLY, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text);
        close(fd);
    }
}

/* 8x8 glyphs for status text, ASCII 32..90. Compact original font. */
static const uint8_t FONT[59][8] = {
    {0,0,0,0,0,0,0,0},
    {0x18,0x18,0x18,0x18,0x18,0,0x18,0},
    {0x6c,0x6c,0,0,0,0,0,0},
    {0x6c,0xfe,0x6c,0x6c,0xfe,0x6c,0,0},
    {0x18,0x7e,0xc0,0x7c,0x06,0xfc,0x18,0},
    {0xc6,0xcc,0x18,0x30,0x66,0xc6,0,0},
    {0x38,0x6c,0x38,0x76,0xdc,0xcc,0x76,0},
    {0x18,0x18,0x30,0,0,0,0,0},
    {0x0c,0x18,0x30,0x30,0x30,0x18,0x0c,0},
    {0x30,0x18,0x0c,0x0c,0x0c,0x18,0x30,0},
    {0,0x66,0x3c,0xff,0x3c,0x66,0,0},
    {0,0x18,0x18,0x7e,0x18,0x18,0,0},
    {0,0,0,0,0,0x18,0x18,0x30},
    {0,0,0,0x7e,0,0,0,0},
    {0,0,0,0,0,0x18,0x18,0},
    {0x06,0x0c,0x18,0x30,0x60,0xc0,0,0},
    {0x7c,0xc6,0xce,0xd6,0xe6,0xc6,0x7c,0},
    {0x18,0x38,0x18,0x18,0x18,0x18,0x7e,0},
    {0x7c,0xc6,0x06,0x1c,0x70,0xc6,0xfe,0},
    {0x7c,0xc6,0x06,0x3c,0x06,0xc6,0x7c,0},
    {0x1c,0x3c,0x6c,0xcc,0xfe,0x0c,0x1e,0},
    {0xfe,0xc0,0xfc,0x06,0x06,0xc6,0x7c,0},
    {0x3c,0x60,0xc0,0xfc,0xc6,0xc6,0x7c,0},
    {0xfe,0xc6,0x0c,0x18,0x30,0x30,0x30,0},
    {0x7c,0xc6,0xc6,0x7c,0xc6,0xc6,0x7c,0},
    {0x7c,0xc6,0xc6,0x7e,0x06,0x0c,0x78,0},
    {0,0x18,0x18,0,0,0x18,0x18,0},
    {0,0x18,0x18,0,0,0x18,0x18,0x30},
    {0x0c,0x18,0x30,0x60,0x30,0x18,0x0c,0},
    {0,0,0x7e,0,0x7e,0,0,0},
    {0x60,0x30,0x18,0x0c,0x18,0x30,0x60,0},
    {0x7c,0xc6,0x0c,0x18,0x18,0,0x18,0},
    {0x7c,0xc6,0xde,0xde,0xde,0xc0,0x7c,0},
    {0x38,0x6c,0xc6,0xfe,0xc6,0xc6,0xc6,0},
    {0xfc,0x66,0x66,0x7c,0x66,0x66,0xfc,0},
    {0x3c,0x66,0xc0,0xc0,0xc0,0x66,0x3c,0},
    {0xf8,0x6c,0x66,0x66,0x66,0x6c,0xf8,0},
    {0xfe,0x62,0x68,0x78,0x68,0x62,0xfe,0},
    {0xfe,0x62,0x68,0x78,0x68,0x60,0xf0,0},
    {0x3c,0x66,0xc0,0xc0,0xce,0x66,0x3e,0},
    {0xc6,0xc6,0xc6,0xfe,0xc6,0xc6,0xc6,0},
    {0x3c,0x18,0x18,0x18,0x18,0x18,0x3c,0},
    {0x1e,0x0c,0x0c,0x0c,0xcc,0xcc,0x78,0},
    {0xe6,0x66,0x6c,0x78,0x6c,0x66,0xe6,0},
    {0xf0,0x60,0x60,0x60,0x62,0x66,0xfe,0},
    {0xc6,0xee,0xfe,0xd6,0xc6,0xc6,0xc6,0},
    {0xc6,0xe6,0xf6,0xde,0xce,0xc6,0xc6,0},
    {0x7c,0xc6,0xc6,0xc6,0xc6,0xc6,0x7c,0},
    {0xfc,0x66,0x66,0x7c,0x60,0x60,0xf0,0},
    {0x7c,0xc6,0xc6,0xc6,0xd6,0xcc,0x7a,0},
    {0xfc,0x66,0x66,0x7c,0x6c,0x66,0xe6,0},
    {0x7c,0xc6,0x60,0x38,0x0c,0xc6,0x7c,0},
    {0x7e,0x5a,0x18,0x18,0x18,0x18,0x3c,0},
    {0xc6,0xc6,0xc6,0xc6,0xc6,0xc6,0x7c,0},
    {0xc6,0xc6,0xc6,0xc6,0x6c,0x38,0x10,0},
    {0xc6,0xc6,0xc6,0xd6,0xfe,0xee,0xc6,0},
    {0xc6,0x6c,0x38,0x38,0x6c,0xc6,0xc6,0},
    {0x66,0x66,0x66,0x3c,0x18,0x18,0x3c,0},
    {0xfe,0xcc,0x18,0x30,0x60,0xc6,0xfe,0},
};

static int g_fb_w = 1080;
static int g_fb_h = 1920;

static void put_px(uint8_t *fb, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= g_fb_w || y >= g_fb_h) return;
    uint8_t *p = fb + ((size_t)y * (size_t)g_fb_w + (size_t)x) * 4;
    p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
}

static void draw_text(uint8_t *fb, int x, int y, const char *s, int scale) {
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 32);
        int idx = (ch >= 32 && ch <= 90) ? ch - 32 : 0;
        for (int row = 0; row < 8; row++) {
            uint8_t bits = FONT[idx][row];
            for (int col = 0; col < 8; col++) {
                if (bits & (0x80 >> col)) {
                    for (int dy = 0; dy < scale; dy++)
                        for (int dx = 0; dx < scale; dx++)
                            put_px(fb, x + col * scale + dx, y + row * scale + dy, 230, 240, 255);
                }
            }
        }
        x += 8 * scale;
    }
}

static void paint_status(const char *root) {
    char st[512] = "FLYDROID";
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/status.txt", root);
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, st, sizeof(st) - 1);
        if (n > 0) st[n] = 0;
        close(fd);
    }
    fd_display_size(root, &g_fb_w, &g_fb_h, NULL);
    size_t bytes = (size_t)g_fb_w * (size_t)g_fb_h * 4;
    uint8_t *fb = calloc(1, bytes);
    if (!fb) return;
    for (int y = 0; y < g_fb_h; y++) {
        for (int x = 0; x < g_fb_w; x++) {
            uint8_t *p = fb + ((size_t)y * (size_t)g_fb_w + (size_t)x) * 4;
            p[0] = (uint8_t)(12 + y / 40);
            p[1] = (uint8_t)(18 + x / 50);
            p[2] = 36;
            p[3] = 255;
        }
    }
    draw_text(fb, 48, 80, "FLYDROID", 6);
    /* status may contain newlines; draw first lines */
    int y = 220;
    char *save = NULL;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", st);
    for (char *line = strtok_r(tmp, "\n", &save); line && y < g_fb_h - 40; line = strtok_r(NULL, "\n", &save)) {
        draw_text(fb, 48, y, line, 3);
        y += 40;
    }
    fd_fb_write(root, g_fb_w, g_fb_h, fb, bytes);
    free(fb);
}

static int write_file(const char *path, const char *text) {
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    ssize_t w = write(fd, text, n);
    close(fd);
    return w == (ssize_t)n ? 0 : -1;
}

int fd_prepare_guest(const char *root, char *err, size_t err_len) {
    if (fd_sandbox_begin(root, err, err_len)) return -1;
    char path[1024];
    const char *dirs[] = { "dev", "proc", "sys", "data", "data/local", "data/local/tmp", "mnt", "fly", "fly/lib", "linkerconfig", "metadata", NULL };
    for (int i = 0; dirs[i]; i++) {
        snprintf(path, sizeof(path), "%s/%s", root, dirs[i]);
        if (fd_mkdirs(path, err, err_len)) { fd_sandbox_end(); return -1; }
    }
    snprintf(path, sizeof(path), "%s/dev/null", root);
    write_file(path, "");
    snprintf(path, sizeof(path), "%s/dev/zero", root);
    write_file(path, "");
    snprintf(path, sizeof(path), "%s/linkerconfig", root);
    if (fd_mkdirs(path, err, err_len)) { fd_sandbox_end(); return -1; }
    /* system-as-root style links expected by Android init */
    snprintf(path, sizeof(path), "%s/system/bin", root);
    if (access(path, R_OK) == 0) {
        char linkp[1024];
        snprintf(linkp, sizeof(linkp), "%s/bin", root);
        if (fd_symlink_sb("/system/bin", linkp, err, err_len)) { fd_sandbox_end(); return -1; }
    }
    snprintf(path, sizeof(path), "%s/dev/__properties__", root);
    if (fd_mkdirs(path, err, err_len)) { fd_sandbox_end(); return -1; }
    snprintf(path, sizeof(path), "%s/dev/__properties__/property_info", root);
    write_file(path, "");
    snprintf(path, sizeof(path), "%s/dev/socket", root);
    if (fd_mkdirs(path, err, err_len)) { fd_sandbox_end(); return -1; }
    snprintf(path, sizeof(path), "%s/fly/property_contexts", root);
    {
        char plat[1024];
        snprintf(plat, sizeof(plat), "%s/system/etc/selinux/plat_property_contexts", root);
        FILE *in = fopen(plat, "r");
        if (in) {
            FILE *out = fopen(path, "w");
            if (out) {
                char line[512];
                while (fgets(line, sizeof(line), in)) fputs(line, out);
                fclose(out);
            }
            fclose(in);
        } else {
            write_file(path, "ro.  u:object_r:system_prop:s0\n*\tu:object_r:default_prop:s0\n");
        }
    }
    fd_props_load(root);
    {
        char dens[64];
        int dw = 0, dh = 0, dd = 0;
        fd_display_size(root, &dw, &dh, &dd);
        snprintf(dens, sizeof(dens), "%d", dd);
        fd_props_set("ro.sf.lcd_density", dens);
        snprintf(dens, sizeof(dens), "%dx%d", dw, dh);
        fd_props_set("ro.flydroid.display", dens);
    }
    if (fd_activate_apexes(root, err, err_len)) { fd_sandbox_end(); return -1; }
    set_status(root, "guest prepared");
    paint_status(root);
    fd_sandbox_end();
    return 0;
}

static void diag_path(const char *root, char *out, size_t n) {
    snprintf(out, n, "%s/fly/diag.log", root);
}

static void diag(const char *root, const char *text) {
    char path[1024];
    diag_path(root, path, sizeof(path));
    int fd = open(path, O_CREAT | O_APPEND | O_WRONLY, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text);
        close(fd);
    }
    /* filesDir is two levels above guest/root. */
    char files_log[1024];
    snprintf(files_log, sizeof(files_log), "%s/../../flydroid.log", root);
    fd = open(files_log, O_CREAT | O_APPEND | O_WRONLY, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text);
        close(fd);
    }
}

static void diag_tail(const char *root, const char *log_name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/%s", root, log_name);
    FILE *f = fopen(path, "r");
    if (!f) {
        diag(root, "  (no process log)");
        return;
    }
    char *lines[50];
    memset(lines, 0, sizeof(lines));
    int n = 0;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) {
        free(lines[n % 50]);
        lines[n % 50] = strdup(buf);
        n++;
    }
    fclose(f);
    int start = n > 50 ? n - 50 : 0;
    for (int i = start; i < n; i++) {
        char *line = lines[i % 50];
        if (!line) continue;
        size_t len = strlen(line);
        if (len && line[len - 1] == '\n') line[len - 1] = 0;
        char row[560];
        snprintf(row, sizeof(row), "  %s", line);
        diag(root, row);
    }
    for (int i = 0; i < 50; i++) free(lines[i]);
}

static pid_t spawn_rt(const char *runtime, const char *root, const char *prog, const char *log_name) {
    char *argv[] = { (char *)prog, NULL };
    return spawn_argv(runtime, root, argv, log_name, -1);
}

static pid_t spawn_argv(const char *runtime, const char *root, char **gargv, const char *log_name, int sockfd) {
    pid_t pid = fork();
    if (pid != 0) return pid;
    char logp[1024];
    snprintf(logp, sizeof(logp), "%s/fly/%s", root, log_name);
    int fd = open(logp, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) {
        dup2(fd, 1);
        dup2(fd, 2);
        close(fd);
    }
    if (sockfd >= 0) {
        dup2(sockfd, 3);
        setenv("ANDROID_SOCKET_zygote", "3", 1);
    }
    char *argv[16];
    int n = 0;
    argv[n++] = (char *)runtime;
    argv[n++] = (char *)root;
    for (int i = 0; gargv[i] && n < 15; i++) argv[n++] = gargv[i];
    argv[n] = NULL;
    /* Runtime lives in nativeLibraryDir, which the app is allowed to execute. */
    execv(runtime, argv);
    dprintf(2, "exec %s failed: %s\n", runtime, strerror(errno));
    _exit(127);
}

static void report_child(const char *root, const char *name, pid_t pid, const char *log_name, int wait_ms) {
    int st = 0;
    pid_t r = 0;
    for (int waited = 0; waited < wait_ms; waited += 50) {
        r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        usleep(50000);
    }
    char reason[360] = {0};
    if (r != 0 && log_name) {
        char lpath[1024];
        snprintf(lpath, sizeof(lpath), "%s/fly/%s", root, log_name);
        FILE *lf = fopen(lpath, "r");
        if (lf) {
            char buf[512];
            while (fgets(buf, sizeof(buf), lf)) {
                char *nl = strchr(buf, '\n');
                if (nl) *nl = 0;
                if (buf[0] && strncmp(buf, "fd_rt:", 6)) snprintf(reason, sizeof(reason), "%s", buf);
            }
            fclose(lf);
        }
    }
    char line[512];
    if (r == 0) {
        snprintf(line, sizeof(line), "%s pid %d still running", name, (int)pid);
    } else if (r < 0) {
        snprintf(line, sizeof(line), "%s pid %d wait failed: %s", name, (int)pid, strerror(errno));
    } else if (WIFEXITED(st)) {
        if (reason[0]) snprintf(line, sizeof(line), "%s pid %d exit %d: %s", name, (int)pid, WEXITSTATUS(st), reason);
        else snprintf(line, sizeof(line), "%s pid %d exit %d: no stderr", name, (int)pid, WEXITSTATUS(st));
    } else if (WIFSIGNALED(st)) {
        if (reason[0]) snprintf(line, sizeof(line), "%s pid %d signal %d: %s", name, (int)pid, WTERMSIG(st), reason);
        else snprintf(line, sizeof(line), "%s pid %d signal %d", name, (int)pid, WTERMSIG(st));
    } else {
        snprintf(line, sizeof(line), "%s pid %d status %d", name, (int)pid, st);
    }
    diag(root, line);
    append_log(root, line);
    char svc[1024];
    snprintf(svc, sizeof(svc), "%s/fly/services.txt", root);
    int sfd = open(svc, O_CREAT | O_APPEND | O_WRONLY, 0644);
    if (sfd >= 0) {
        dprintf(sfd, "%s\n", line);
        close(sfd);
    }
    diag_tail(root, log_name);
    char trace[1024];
    snprintf(trace, sizeof(trace), "%s/fly/sigsys.on", root);
    if (access(trace, R_OK) == 0) {
        snapshot_sigsys(root);
        diag_tail(root, "sigsys.snap");
    }
}

static int log_cannot_link_default(const char *root, const char *log_name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/%s", root, log_name);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[512];
    int link = 0;
    while (fgets(buf, sizeof(buf), f)) {
        if (strstr(buf, "CANNOT LINK")) link = 1;
    }
    fclose(f);
    return link;
}

static void build_ld_library_path(const char *root, char *out, size_t n) {
    snprintf(out, n, "/system/lib64:/system_ext/lib64:/product/lib64:/vendor/lib64:/odm/lib64:/apex/com.android.art/lib64");
    char apex[1024];
    snprintf(apex, sizeof(apex), "%s/apex", root);
    DIR *d = opendir(apex);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || strchr(de->d_name, '@')) continue;
        char lib[1100];
        snprintf(lib, sizeof(lib), "%s/apex/%s/lib64", root, de->d_name);
        struct stat st;
        if (stat(lib, &st) || !S_ISDIR(st.st_mode)) continue;
        size_t used = strlen(out);
        if (used + strlen(de->d_name) + 16 >= n) break;
        snprintf(out + used, n - used, ":/apex/%s/lib64", de->d_name);
    }
    closedir(d);
}

static void copy_log(const char *root, const char *from, const char *to) {
    char src[1024], dst[1024];
    snprintf(src, sizeof(src), "%s/fly/%s", root, from);
    snprintf(dst, sizeof(dst), "%s/fly/%s", root, to);
    int in = open(src, O_RDONLY);
    if (in < 0) return;
    int out = open(dst, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (out < 0) { close(in); return; }
    char buf[4096];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0) write(out, buf, (size_t)n);
    close(in);
    close(out);
}

static void append_file_diag(const char *root, const char *log_name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/%s", root, log_name);
    FILE *f = fopen(path, "r");
    if (!f) {
        diag(root, "linker-list log missing");
        return;
    }
    char buf[512];
    int n = 0;
    while (fgets(buf, sizeof(buf), f)) {
        char *nl = strchr(buf, '\n');
        if (nl) *nl = 0;
        if (n < 40 || strstr(buf, "CANNOT LINK") || strstr(buf, "Linking executable")
            || strstr(buf, "Using config section") || strstr(buf, "using default configuration")) {
            char row[560];
            snprintf(row, sizeof(row), "  %s", buf);
            diag(root, row);
        }
        n++;
    }
    fclose(f);
    char sum[80];
    snprintf(sum, sizeof(sum), "linker-list lines %d", n);
    diag(root, sum);
}

static void cap_log(const char *root, const char *log_name, size_t keep) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/%s", root, log_name);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return; }
    long sz = ftell(f);
    if (sz < 0 || (size_t)sz <= keep) { fclose(f); return; }
    size_t half = keep / 2;
    char *head = malloc(half);
    char *tail = malloc(half);
    if (!head || !tail) { free(head); free(tail); fclose(f); return; }
    rewind(f);
    size_t hn = fread(head, 1, half, f);
    fseek(f, sz - (long)half, SEEK_SET);
    size_t tn = fread(tail, 1, half, f);
    fclose(f);
    f = fopen(path, "wb");
    if (!f) { free(head); free(tail); return; }
    fwrite(head, 1, hn, f);
    fputs("\n... truncated ...\n", f);
    fwrite(tail, 1, tn, f);
    fclose(f);
    free(head);
    free(tail);
}

static pid_t retry_ld_path(const char *runtime, const char *root, char **gargv, const char *log_name, int sockfd, const char *ldpath) {
    char first[64];
    snprintf(first, sizeof(first), "%s.first", log_name);
    copy_log(root, log_name, first);
    setenv("LD_LIBRARY_PATH", ldpath, 1);
    pid_t p = spawn_argv(runtime, root, gargv, log_name, sockfd);
    unsetenv("LD_LIBRARY_PATH");
    return p;
}

static int guest_readable(const char *root, const char *guest) {
    char cur[1024];
    snprintf(cur, sizeof(cur), "%s", guest);
    for (int depth = 0; depth < 16; depth++) {
        char host[1280];
        snprintf(host, sizeof(host), "%s%s", root, cur);
        struct stat st;
        if (lstat(host, &st)) return 0;
        if (!S_ISLNK(st.st_mode)) return access(host, R_OK) == 0;
        char target[1024];
        ssize_t n = readlink(host, target, sizeof(target) - 1);
        if (n < 0) return 0;
        target[n] = 0;
        if (target[0] == '/') snprintf(cur, sizeof(cur), "%s", target);
        else {
            char *slash = strrchr(cur, '/');
            if (!slash) return 0;
            slash[1] = 0;
            strncat(cur, target, sizeof(cur) - strlen(cur) - 1);
        }
    }
    return 0;
}

static const char *first_readable(const char *root, const char **paths) {
    for (int i = 0; paths[i]; i++) if (guest_readable(root, paths[i])) return paths[i];
    return NULL;
}

static void snapshot_sigsys(const char *root) {
    char src[1024], dst[1024];
    snprintf(src, sizeof(src), "%s/fly/sigsys.log", root);
    snprintf(dst, sizeof(dst), "%s/fly/sigsys.snap", root);
    int in = open(src, O_RDONLY);
    if (in < 0) return;
    int out = open(dst, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (out < 0) { close(in); return; }
    char buf[4096];
    ssize_t n;
    size_t total = 0;
    char *all = NULL;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        char *next = realloc(all, total + (size_t)n + 1);
        if (!next) break;
        all = next;
        memcpy(all + total, buf, (size_t)n);
        total += (size_t)n;
    }
    close(in);
    if (all) {
        while (total > 0 && all[total - 1] != '\n') total--;
        write(out, all, total);
        fsync(out);
        free(all);
    }
    close(out);
}

int fd_boot_guest(const char *root, const char *runtime_path, const char *allow, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/boot.pid", root);
    /* stop previous */
    fd_boot_stop(root);

    char diagp[1024];
    diag_path(root, diagp, sizeof(diagp));
    unlink(diagp);
    char sigsys[1024];
    snprintf(sigsys, sizeof(sigsys), "%s/fly/sigsys.log", root);
    unlink(sigsys);
    char openlog[1024];
    snprintf(openlog, sizeof(openlog), "%s/fly/linkerconfig-open.log", root);
    unlink(openlog);
    char files_log[1024];
    snprintf(files_log, sizeof(files_log), "%s/../../flydroid.log", root);
    unlink(files_log);
    diag(root, "flydroid boot diagnostics");
    diag(root, runtime_path);
    if (access(runtime_path, X_OK)) {
        char line[256];
        snprintf(line, sizeof(line), "runtime not executable: %s", strerror(errno));
        diag(root, line);
    } else {
        diag(root, "runtime executable from nativeLibraryDir path");
    }
    char native[512];
    snprintf(native, sizeof(native), "%s", runtime_path);
    char *slash = strrchr(native, '/');
    if (slash) *slash = 0;
    char hook[640];
    snprintf(hook, sizeof(hook), "%s/libfd_hook.so", native);
    if (access(hook, R_OK)) {
        char line[768];
        snprintf(line, sizeof(line), "hook library missing: %s", hook);
        diag(root, line);
    } else {
        diag(root, "hook library readable from nativeLibraryDir");
    }
    if (fd_prepare_guest(root, err, err_len)) return -1;
    setenv("FLYDROID_NATIVE", native, 1);
    setenv("FLYDROID_HOOK", "/fly/lib/libfd_hook.so", 1);
    setenv("FLYDROID_ROOT", root, 1);
    if (allow && allow[0]) setenv("FLYDROID_ALLOW", allow, 1);
    else setenv("FLYDROID_ALLOW", native, 1);
    {
        char trace[1024];
        snprintf(trace, sizeof(trace), "%s/fly/sigsys.on", root);
        if (access(trace, R_OK) == 0) setenv("FLYDROID_SIGSYS", "1", 1);
        else setenv("FLYDROID_SIGSYS", "0", 1);
    }
    {
        char line[768];
        snprintf(line, sizeof(line), "path allowlist %s", getenv("FLYDROID_ALLOW"));
        diag(root, line);
    }

    char svcp[1024];
    snprintf(svcp, sizeof(svcp), "%s/fly/services.txt", root);
    unlink(svcp);

    {
        char lerr[256];
        if (fd_sandbox_begin(root, lerr, sizeof(lerr))) diag(root, lerr);
        if (fd_write_linker_config(root, lerr, sizeof(lerr))) {
            diag(root, lerr);
        }
        char skip[1024];
        snprintf(skip, sizeof(skip), "%s/fly/linkerconfig.skip", root);
        if (access(skip, R_OK) == 0) {
            diag(root, "linkerconfig skipped after crash; using generated config");
        } else if (guest_readable(root, "/apex/com.android.runtime/bin/linkerconfig")) {
            char guest_dir[1024];
            snprintf(guest_dir, sizeof(guest_dir), "%s/fly/ldguest", root);
            fd_mkdirs(guest_dir, lerr, sizeof(lerr));
            char *largs[] = {
                (char *)"/apex/com.android.runtime/bin/linkerconfig",
                (char *)"--target", (char *)"/fly/ldguest", NULL
            };
            pid_t lp = spawn_argv(runtime_path, root, largs, "linkerconfig.log", -1);
            int lst = 0;
            pid_t lw = 0;
            for (int waited = 0; waited < 20000; waited += 50) {
                lw = waitpid(lp, &lst, WNOHANG);
                if (lw == lp) break;
                usleep(50000);
            }
            if (lw != lp) {
                kill(lp, SIGKILL);
                lw = waitpid(lp, &lst, 0);
            }
            char guest_cfg[1100];
            snprintf(guest_cfg, sizeof(guest_cfg), "%s/ld.config.txt", guest_dir);
            lerr[0] = 0;
            if (lw == lp && WIFEXITED(lst) && WEXITSTATUS(lst) == 0
                && !fd_linker_config_ok(guest_cfg, lerr, sizeof(lerr))
                && !fd_install_linker_config(guest_cfg, root, lerr, sizeof(lerr))) {
                diag(root, "guest linkerconfig accepted");
            } else {
                if (lerr[0]) diag(root, lerr);
                fd_write_linker_config(root, lerr, sizeof(lerr));
                diag(root, "linkerconfig fallback written");
            }
            char lline[256];
            if (lw == lp && WIFEXITED(lst)) {
                snprintf(lline, sizeof(lline), "linkerconfig pid %d exit %d", (int)lp, WEXITSTATUS(lst));
            } else if (lw == lp && WIFSIGNALED(lst)) {
                snprintf(lline, sizeof(lline), "linkerconfig pid %d signal %d", (int)lp, WTERMSIG(lst));
                int sfd = open(skip, O_CREAT | O_TRUNC | O_WRONLY, 0644);
                if (sfd >= 0) { dprintf(sfd, "signal %d\n", WTERMSIG(lst)); close(sfd); }
            } else {
                snprintf(lline, sizeof(lline), "linkerconfig pid %d wait failed", (int)lp);
            }
            diag(root, lline);
            {
                char logp[1024];
                snprintf(logp, sizeof(logp), "%s/fly/linkerconfig.log", root);
                FILE *lf = fopen(logp, "r");
                if (lf) {
                    char buf[256];
                    while (fgets(buf, sizeof(buf), lf)) {
                        if (strstr(buf, "postmortem")) {
                            char *nl = strchr(buf, '\n');
                            if (nl) *nl = 0;
                            diag(root, buf);
                        }
                    }
                    fclose(lf);
                }
            }
            {
                char svc[1024];
                snprintf(svc, sizeof(svc), "%s/fly/services.txt", root);
                int sfd = open(svc, O_CREAT | O_APPEND | O_WRONLY, 0644);
                if (sfd >= 0) { dprintf(sfd, "%s\n", lline); close(sfd); }
            }
            diag_tail(root, "linkerconfig.log");
        }
        char cfg[1024];
        snprintf(cfg, sizeof(cfg), "%s/linkerconfig/ld.config.txt", root);
        if (fd_linker_config_ok(cfg, lerr, sizeof(lerr))) {
            diag(root, lerr);
            snprintf(err, err_len, "linker config invalid");
            set_status(root, "linker config invalid");
            paint_status(root);
            fd_sandbox_end();
            return -1;
        }
        diag(root, "linker config ready");
        {
            char dir[1024], cfgp[1024];
            snprintf(dir, sizeof(dir), "%s/linkerconfig", root);
            snprintf(cfgp, sizeof(cfgp), "%s/linkerconfig/ld.config.txt", root);
            chmod(dir, 0755);
            chmod(cfgp, 0644);
            struct stat st;
            if (!stat(cfgp, &st)) {
                char mode[96];
                snprintf(mode, sizeof(mode), "ld.config.txt mode %o %s",
                         (unsigned)(st.st_mode & 0777),
                         (st.st_mode & 0004) ? "world-readable" : "not world-readable");
                diag(root, mode);
            } else {
                diag(root, "ld.config.txt missing after write");
            }
        }
        fd_sandbox_end();
    }
    {
        char *pargs[] = { (char *)"--props", NULL };
        pid_t props = spawn_argv(runtime_path, root, pargs, "props.log", -1);
        usleep(150000);
        report_child(root, "property-service", props, "props.log", 200);
        setenv("FLYDROID_PROPS_PID", "1", 0);
        char pp[32];
        snprintf(pp, sizeof(pp), "%d", (int)props);
        setenv("FLYDROID_PROPS_PID", pp, 1);
    }
    if (guest_readable(root, "/system/bin/linker64") || guest_readable(root, "/apex/com.android.runtime/bin/linker64")) {
        const char *linker = guest_readable(root, "/system/bin/linker64")
            ? "/system/bin/linker64" : "/apex/com.android.runtime/bin/linker64";
        char *largs[] = { (char *)linker, (char *)"--list", (char *)"/system/bin/surfaceflinger", NULL };
        diag(root, "linker-list starting");
        setenv("LD_DEBUG", "all", 1);
        pid_t lp = spawn_argv(runtime_path, root, largs, "linker-list.log", -1);
        report_child(root, "linker-list", lp, "linker-list.log", 8000);
        unsetenv("LD_DEBUG");
        cap_log(root, "linker-list.log", 256 * 1024);
        append_file_diag(root, "linker-list.log");
    } else {
        diag(root, "linker64 missing; linker-list skipped");
    }

    set_status(root, "starting binder");
    paint_status(root);
    pid_t probe = spawn_rt(runtime_path, root, "--probe", "probe.log");
    report_child(root, "probe", probe, "probe.log", 800);

    pid_t binder = spawn_rt(runtime_path, root, "--binderd", "binderd.log");
    usleep(200000);
    int binder_st = 0;
    if (waitpid(binder, &binder_st, WNOHANG) == binder) {
        report_child(root, "binderd", binder, "binderd.log", 0);
        snprintf(err, err_len, "binder broker exited");
        set_status(root, "binder broker failed");
        paint_status(root);
        return -1;
    }
    diag(root, "binderd still running");
    {
        char *cargs[] = { (char *)"--composer", NULL };
        pid_t composer = spawn_argv(runtime_path, root, cargs, "composer-virt.log", -1);
        usleep(80000);
        report_child(root, "virtual-composer", composer, "composer-virt.log", 200);
    }
    {
        char *iargs[] = { (char *)"--inputd", NULL };
        pid_t inputd = spawn_argv(runtime_path, root, iargs, "inputd.log", -1);
        usleep(50000);
        report_child(root, "inputd", inputd, "inputd.log", 150);
    }
    snprintf(path, sizeof(path), "%s/fly/binder.pid", root);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", binder); close(fd); }

    const char *svc = NULL;
    if (guest_readable(root, "/system/bin/servicemanager")) svc = "/system/bin/servicemanager";
    else {
        snprintf(path, sizeof(path), "%s/system/bin/apexd", root);
    }
    if (!svc) {
        snprintf(err, err_len, "servicemanager missing; unpack firmware first");
        set_status(root, "servicemanager missing");
        paint_status(root);
        return -1;
    }
    set_status(root, "starting servicemanager");
    paint_status(root);
    pid_t sm = spawn_rt(runtime_path, root, svc, "servicemanager.log");
    report_child(root, "servicemanager", sm, "servicemanager.log", 1200);
    char status[512];
    snprintf(status, sizeof(status), "servicemanager started pid %d", (int)sm);

    const char *hw_paths[] = {
        "/system/bin/hwservicemanager", "/system_ext/bin/hwservicemanager",
        "/system/system_ext/bin/hwservicemanager", NULL
    };
    const char *hw = first_readable(root, hw_paths);
    const char *next[] = {
        hw ? hw : "/system_ext/bin/hwservicemanager",
        "/vendor/bin/vndservicemanager",
        "/vendor/bin/hw/vendor.qti.hardware.display.allocator-service",
        "/vendor/bin/hw/android.hardware.power-service",
        NULL
    };
    diag(root, "software gralloc uses memfd ashmem");
    diag(root, "qti composer skipped; virtual composer owns the display");
    char ldpath[4096];
    build_ld_library_path(root, ldpath, sizeof(ldpath));
    {
        char line[4200];
        snprintf(line, sizeof(line), "LD_LIBRARY_PATH retry %s", ldpath);
        diag(root, line);
        const char *need[] = {
            "/system_ext/lib64/libdisplayconfig.system.qti.so",
            "/apex/com.android.art/lib64/libnativeloader.so",
            NULL
        };
        for (int i = 0; need[i]; i++) {
            char host[1280];
            snprintf(host, sizeof(host), "%s%s", root, need[i]);
            char msg[256];
            snprintf(msg, sizeof(msg), "%s %s", need[i], access(host, R_OK) == 0 ? "present" : "missing");
            diag(root, msg);
        }
    }
    const char *logs[] = {
        "hwservicemanager.log", "vndservicemanager.log", "allocator.log", "power.log"
    };
    for (int i = 0; next[i]; i++) {
        if (!guest_readable(root, next[i])) {
            char miss[256];
            snprintf(miss, sizeof(miss), "%s missing", next[i]);
            diag(root, miss);
            continue;
        }
        pid_t p = spawn_rt(runtime_path, root, next[i], logs[i]);
        report_child(root, next[i], p, logs[i], i == 3 ? 1500 : 500);
        if (log_cannot_link_default(root, logs[i])) {
            char note[160];
            snprintf(note, sizeof(note), "%s retry with LD_LIBRARY_PATH", next[i]);
            diag(root, note);
            char *rargv[] = { (char *)next[i], NULL };
            p = retry_ld_path(runtime_path, root, rargv, logs[i], -1, ldpath);
            report_child(root, next[i], p, logs[i], i == 3 ? 1500 : 500);
        }
    }

    if (guest_readable(root, "/system/bin/surfaceflinger")) {
        pid_t p = spawn_rt(runtime_path, root, "/system/bin/surfaceflinger", "surfaceflinger.log");
        report_child(root, "surfaceflinger", p, "surfaceflinger.log", 800);
        if (log_cannot_link_default(root, "surfaceflinger.log")) {
            diag(root, "surfaceflinger retry with LD_LIBRARY_PATH");
            char *rargv[] = { (char *)"/system/bin/surfaceflinger", NULL };
            p = retry_ld_path(runtime_path, root, rargv, "surfaceflinger.log", -1, ldpath);
            report_child(root, "surfaceflinger", p, "surfaceflinger.log", 800);
        }
    }

    if (guest_readable(root, "/system/bin/bootanimation")) {
        pid_t p = spawn_rt(runtime_path, root, "/system/bin/bootanimation", "bootanimation.log");
        report_child(root, "bootanimation", p, "bootanimation.log", 400);
        if (log_cannot_link_default(root, "bootanimation.log")) {
            diag(root, "bootanimation retry with LD_LIBRARY_PATH");
            char *rargv[] = { (char *)"/system/bin/bootanimation", NULL };
            p = retry_ld_path(runtime_path, root, rargv, "bootanimation.log", -1, ldpath);
            report_child(root, "bootanimation", p, "bootanimation.log", 400);
        }
    }

    if (guest_readable(root, "/system/bin/app_process64")) {
        int zsock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        char zpath[1024];
        snprintf(zpath, sizeof(zpath), "%s/dev/socket/zygote", root);
        unlink(zpath);
        struct sockaddr_un zaddr;
        memset(&zaddr, 0, sizeof(zaddr));
        zaddr.sun_family = AF_UNIX;
        snprintf(zaddr.sun_path, sizeof(zaddr.sun_path), "%s", zpath);
        if (zsock >= 0 && bind(zsock, (struct sockaddr *)&zaddr, sizeof(zaddr)) == 0) listen(zsock, 4);
        char *zargv[] = {
            (char *)"/system/bin/app_process64", (char *)"-Xzygote", (char *)"/system/bin",
            (char *)"--zygote", (char *)"--start-system-server", (char *)"--socket-name=zygote", NULL
        };
        pid_t zp = spawn_argv(runtime_path, root, zargv, "zygote.log", zsock);
        report_child(root, "zygote64", zp, "zygote.log", 1500);
        if (log_cannot_link_default(root, "zygote.log")) {
            diag(root, "zygote64 retry with LD_LIBRARY_PATH");
            zp = retry_ld_path(runtime_path, root, zargv, "zygote.log", zsock, ldpath);
            report_child(root, "zygote64", zp, "zygote.log", 1500);
        }
        if (zsock >= 0) close(zsock);
    }

    {
        const char *pp = getenv("FLYDROID_PROPS_PID");
        int pid = pp ? atoi(pp) : 0;
        int alive = pid > 1 && kill(pid, 0) == 0;
        if (!alive) {
            char *pargs[] = { (char *)"--props", NULL };
            pid_t props = spawn_argv(runtime_path, root, pargs, "props.log", -1);
            usleep(150000);
            report_child(root, "property-service", props, "props.log", 200);
        } else {
            char line[80];
            snprintf(line, sizeof(line), "property-service pid %d still running", pid);
            diag(root, line);
            char svc[1024];
            snprintf(svc, sizeof(svc), "%s/fly/services.txt", root);
            int sfd = open(svc, O_CREAT | O_APPEND | O_WRONLY, 0644);
            if (sfd >= 0) { dprintf(sfd, "%s\n", line); close(sfd); }
        }
    }

    set_status(root, "boot diagnostics written");
    snapshot_sigsys(root);

    snprintf(path, sizeof(path), "%s/fly/boot.pid", root);
    fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", sm); close(fd); }
    return 0;
}

int fd_boot_status(const char *root, char *buf, size_t buf_len) {
    snapshot_sigsys(root);
    char path[1024];
    char svc[1024];
    snprintf(svc, sizeof(svc), "%s/fly/services.txt", root);
    int sfd = open(svc, O_RDONLY);
    size_t used = 0;
    if (sfd >= 0) {
        ssize_t n = read(sfd, buf, buf_len - 1);
        close(sfd);
        if (n > 0) used = (size_t)n;
        buf[used] = 0;
    }
    diag_path(root, path, sizeof(path));
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(path, sizeof(path), "%s/fly/status.txt", root);
        fd = open(path, O_RDONLY);
    }
    if (fd < 0) {
        if (!used) snprintf(buf, buf_len, "not started\n");
        return 0;
    }
    if (used + 1 < buf_len) buf[used++] = '\n';
    ssize_t n = read(fd, buf + used, buf_len - used - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[used + (size_t)n] = 0;
    return 0;
}

void fd_boot_stop(const char *root) {
    char path[1024];
    const char *pids[] = { "boot.pid", "binder.pid", NULL };
    for (int i = 0; pids[i]; i++) {
        snprintf(path, sizeof(path), "%s/fly/%s", root, pids[i]);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        int pid = 0;
        if (fscanf(f, "%d", &pid) == 1 && pid > 1) kill(pid, SIGTERM);
        fclose(f);
        unlink(path);
    }
}

