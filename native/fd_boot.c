/* Guest preparation, boot sequence, software framebuffer. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define FB_W 1080
#define FB_H 1920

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

static void put_px(uint8_t *fb, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= FB_W || y >= FB_H) return;
    uint8_t *p = fb + ((size_t)y * FB_W + (size_t)x) * 4;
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
    size_t bytes = (size_t)FB_W * FB_H * 4;
    uint8_t *fb = calloc(1, bytes);
    if (!fb) return;
    for (int y = 0; y < FB_H; y++) {
        for (int x = 0; x < FB_W; x++) {
            uint8_t *p = fb + ((size_t)y * FB_W + (size_t)x) * 4;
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
    for (char *line = strtok_r(tmp, "\n", &save); line && y < FB_H - 40; line = strtok_r(NULL, "\n", &save)) {
        draw_text(fb, 48, y, line, 3);
        y += 40;
    }
    snprintf(path, sizeof(path), "%s/fly/fb.rgba", root);
    fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) {
        uint32_t hdr[4] = { 0x46444246u, FB_W, FB_H, FB_W * 4 };
        write(fd, hdr, sizeof(hdr));
        write(fd, fb, bytes);
        close(fd);
    }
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

static int extract_stored_payload(const char *apex, const char *out_img) {
    int fd = open(apex, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t lh[30];
    if (pread(fd, lh, 30, 0) != 30) { close(fd); return -1; }
    /* Walk local headers until apex_payload.img. APEX zips are small. */
    off_t off = 0;
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return -1; }
    while (off + 30 < st.st_size) {
        if (pread(fd, lh, 30, off) != 30) break;
        if (lh[0] != 'P' || lh[1] != 'K' || lh[2] != 3 || lh[3] != 4) break;
        uint16_t method = (uint16_t)lh[8] | ((uint16_t)lh[9] << 8);
        uint32_t comp = (uint32_t)lh[18] | ((uint32_t)lh[19] << 8) | ((uint32_t)lh[20] << 16) | ((uint32_t)lh[21] << 24);
        uint16_t nlen = (uint16_t)lh[26] | ((uint16_t)lh[27] << 8);
        uint16_t elen = (uint16_t)lh[28] | ((uint16_t)lh[29] << 8);
        char name[128];
        if (nlen >= sizeof(name)) { close(fd); return -1; }
        if (pread(fd, name, nlen, off + 30) != nlen) break;
        name[nlen] = 0;
        off_t data = off + 30 + nlen + elen;
        if (!strcmp(name, "apex_payload.img")) {
            if (method != 0) { close(fd); return -1; }
            int out = fd_open_sb(out_img, O_CREAT | O_TRUNC | O_WRONLY, 0644);
            if (out < 0) { close(fd); return -1; }
            uint8_t *buf = malloc(comp ? comp : 1);
            if (!buf || pread(fd, buf, comp, data) != (ssize_t)comp || write(out, buf, comp) != (ssize_t)comp) {
                free(buf); close(out); close(fd); return -1;
            }
            free(buf);
            close(out);
            close(fd);
            return 0;
        }
        off = data + comp;
    }
    close(fd);
    return -1;
}

static int activate_apex_dir(const char *root, const char *dir, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, dir);
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t n = strlen(de->d_name);
        if (n < 6 || strcmp(de->d_name + n - 5, ".apex")) continue;
        char apex[1024], img[1024], dest[1024], name[128];
        snprintf(apex, sizeof(apex), "%s/%s", path, de->d_name);
        snprintf(name, sizeof(name), "%s", de->d_name);
        name[n - 5] = 0;
        snprintf(img, sizeof(img), "%s/fly/%s.img", root, name);
        snprintf(dest, sizeof(dest), "%s/apex/%s", root, name);
        if (extract_stored_payload(apex, img)) continue;
        uint8_t sb[1100];
        int fd = open(img, O_RDONLY);
        if (fd < 0) continue;
        ssize_t got = pread(fd, sb, sizeof(sb), 0);
        close(fd);
        int rc = -1;
        if (got > 1082 && sb[1080] == 0x53 && sb[1081] == 0xef) rc = fd_extract_ext4(img, dest, err, err_len);
        else rc = fd_extract_erofs(img, dest, err, err_len);
        fd_unlink_sb(img);
        if (rc) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);
    return 0;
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
    snprintf(path, sizeof(path), "%s/linkerconfig/ld.config.txt", root);
    write_file(path,
        "dir.system = /system/bin/\n"
        "dir.vendor = /vendor/bin/\n"
        "[system]\n"
        "namespace.default.isolated = false\n"
        "namespace.default.search.paths = /system/${LIB}\n"
        "namespace.default.search.paths += /system_ext/${LIB}\n"
        "namespace.default.search.paths += /product/${LIB}\n"
        "namespace.default.search.paths += /vendor/${LIB}\n"
        "namespace.default.search.paths += /odm/${LIB}\n"
        "namespace.default.asan.search.paths = /data/asan/system/${LIB}\n"
        "namespace.default.links = default\n"
        "namespace.default.permitted.paths = /system/${LIB}\n"
        "namespace.default.permitted.paths += /system_ext/${LIB}\n"
        "namespace.default.permitted.paths += /product/${LIB}\n"
        "namespace.default.permitted.paths += /vendor/${LIB}\n"
        "namespace.default.permitted.paths += /odm/${LIB}\n"
        "namespace.default.permitted.paths += /apex/com.android.runtime/${LIB}\n"
        "namespace.default.permitted.paths += /apex/com.android.runtime/${LIB}/bionic\n"
        "namespace.default.permitted.paths += /fly/lib\n"
        "namespace.default.search.paths += /apex/com.android.runtime/${LIB}\n"
        "namespace.default.search.paths += /apex/com.android.runtime/${LIB}/bionic\n"
        "namespace.default.search.paths += /fly/lib\n"
        "namespace.default.link.default.shared_libs = libc.so:libm.so:libdl.so:libdl_android.so\n");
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
    snprintf(path, sizeof(path), "%s/apex", root);
    if (fd_mkdirs(path, err, err_len)) { fd_sandbox_end(); return -1; }
    if (activate_apex_dir(root, "system/apex", err, err_len)) { fd_sandbox_end(); return -1; }
    if (activate_apex_dir(root, "system_ext/apex", err, err_len)) { fd_sandbox_end(); return -1; }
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
    /* Runtime lives in nativeLibraryDir, which the app is allowed to execute. */
    execl(runtime, runtime, root, prog, (char *)NULL);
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
    char line[256];
    if (r == 0) {
        snprintf(line, sizeof(line), "%s pid %d still running", name, (int)pid);
    } else if (r < 0) {
        snprintf(line, sizeof(line), "%s pid %d wait failed: %s", name, (int)pid, strerror(errno));
    } else if (WIFEXITED(st)) {
        snprintf(line, sizeof(line), "%s pid %d exit %d", name, (int)pid, WEXITSTATUS(st));
    } else if (WIFSIGNALED(st)) {
        snprintf(line, sizeof(line), "%s pid %d signal %d", name, (int)pid, WTERMSIG(st));
    } else {
        snprintf(line, sizeof(line), "%s pid %d status %d", name, (int)pid, st);
    }
    diag(root, line);
    append_log(root, line);
    diag_tail(root, log_name);
    diag_tail(root, "sigsys.log");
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
    setenv("FLYDROID_NATIVE", native, 1);
    setenv("FLYDROID_HOOK", "/fly/lib/libfd_hook.so", 1);
    setenv("FLYDROID_ROOT", root, 1);
    if (allow && allow[0]) setenv("FLYDROID_ALLOW", allow, 1);
    else setenv("FLYDROID_ALLOW", native, 1);
    {
        char line[768];
        snprintf(line, sizeof(line), "path allowlist %s", getenv("FLYDROID_ALLOW"));
        diag(root, line);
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
    snprintf(path, sizeof(path), "%s/fly/binder.pid", root);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", binder); close(fd); }

    const char *svc = NULL;
    snprintf(path, sizeof(path), "%s/system/bin/servicemanager", root);
    if (access(path, R_OK) == 0) svc = "/system/bin/servicemanager";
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

    /* Try hwservicemanager, then zygote. Failures are recorded, not hidden. */
    const char *next[] = { "/system/bin/hwservicemanager", "/system/bin/vndservicemanager", NULL };
    for (int i = 0; next[i]; i++) {
        snprintf(path, sizeof(path), "%s%s", root, next[i]);
        if (access(path, R_OK)) continue;
        const char *logn = i == 0 ? "hwservicemanager.log" : "vndservicemanager.log";
        pid_t p = spawn_rt(runtime_path, root, next[i], logn);
        report_child(root, next[i], p, logn, 600);
    }

    snprintf(path, sizeof(path), "%s/system/bin/surfaceflinger", root);
    if (access(path, R_OK) == 0) {
        pid_t p = spawn_rt(runtime_path, root, "/system/bin/surfaceflinger", "surfaceflinger.log");
        report_child(root, "surfaceflinger", p, "surfaceflinger.log", 800);
    }

    snprintf(path, sizeof(path), "%s/system/bin/app_process64", root);
    if (access(path, R_OK) == 0) {
        /* Zygote needs a fuller boot. Record that the binary is present. */
        append_log(root, "app_process64 present");
    }

    set_status(root, "boot diagnostics written");
    paint_status(root);

    snprintf(path, sizeof(path), "%s/fly/boot.pid", root);
    fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { dprintf(fd, "%d\n", sm); close(fd); }
    return 0;
}

int fd_boot_status(const char *root, char *buf, size_t buf_len) {
    char path[1024];
    diag_path(root, path, sizeof(path));
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(path, sizeof(path), "%s/fly/status.txt", root);
        fd = open(path, O_RDONLY);
    }
    if (fd < 0) { snprintf(buf, buf_len, "not started\n"); return 0; }
    ssize_t n = read(fd, buf, buf_len - 1);
    close(fd);
    if (n < 0) n = 0;
    buf[n] = 0;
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

int fd_fb_info(const char *root, int *w, int *h, int *stride) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/fb.rgba", root);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint32_t hdr[4];
    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || hdr[0] != 0x46444246u) { close(fd); return -1; }
    close(fd);
    if (w) *w = (int)hdr[1];
    if (h) *h = (int)hdr[2];
    if (stride) *stride = (int)hdr[3];
    return 0;
}

int fd_fb_copy(const char *root, void *dst, size_t dst_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/fb.rgba", root);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint32_t hdr[4];
    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) { close(fd); return -1; }
    size_t need = (size_t)hdr[1] * hdr[2] * 4;
    if (dst_len < need) { close(fd); return -1; }
    size_t got = 0;
    uint8_t *p = dst;
    while (got < need) {
        ssize_t n = read(fd, p + got, need - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    return got == need ? 0 : -1;
}

int fd_touch(const char *root, int action, int x, int y, int id) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/touch", root);
    int fd = open(path, O_CREAT | O_APPEND | O_WRONLY, 0644);
    if (fd < 0) return -1;
    dprintf(fd, "%d %d %d %d\n", action, x, y, id);
    close(fd);
    return 0;
}
