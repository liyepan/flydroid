/* Shared RGBA framebuffer, virtual composer, and userspace input. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd_display.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void display_path(const char *root, char *out, size_t n) {
    snprintf(out, n, "%s/fly/display.txt", root);
}

int fd_display_size(const char *root, int *w, int *h, int *density) {
    int dw = 1080, dh = 1920, dd = 420;
    char path[1024];
    display_path(root, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d %d %d", &dw, &dh, &dd) < 2) {
            dw = 1080;
            dh = 1920;
            dd = 420;
        }
        fclose(f);
    }
    if (dw < 16) dw = 16;
    if (dh < 16) dh = 16;
    if (dw > 2160) dw = 2160;
    if (dh > 3840) dh = 3840;
    if (w) *w = dw;
    if (h) *h = dh;
    if (density) *density = dd > 0 ? dd : 420;
    return 0;
}

int fd_set_display(const char *root, int w, int h, int density) {
    char fly[1024], path[1024];
    snprintf(fly, sizeof(fly), "%s/fly", root);
    mkdir(fly, 0755);
    display_path(root, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "%d %d %d\n", w, h, density);
    fclose(f);
    return 0;
}

int fd_fb_write(const char *root, int w, int h, const void *rgba, size_t len) {
    if (w <= 0 || h <= 0 || !rgba) return -1;
    size_t need = (size_t)w * (size_t)h * 4;
    if (len < need) return -1;
    char path[1024], tmp[1040];
    snprintf(path, sizeof(path), "%s/fly/fb.rgba", root);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = open(tmp, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return -1;
    uint32_t hdr[4] = { 0x46444246u, (uint32_t)w, (uint32_t)h, (uint32_t)(w * 4) };
    if (write(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || write(fd, rgba, need) != (ssize_t)need) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    fsync(fd);
    close(fd);
    return rename(tmp, path);
}

int fd_fb_info(const char *root, int *w, int *h, int *stride) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/fb.rgba", root);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint32_t hdr[4];
    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || hdr[0] != 0x46444246u) {
        close(fd);
        return -1;
    }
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
    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
        close(fd);
        return -1;
    }
    size_t need = (size_t)hdr[1] * hdr[2] * 4;
    if (dst_len < need) {
        close(fd);
        return -1;
    }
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

int fd_composer_serve(const char *root) {
    int w = 0, h = 0, d = 0;
    fd_display_size(root, &w, &h, &d);
    size_t bytes = (size_t)w * (size_t)h * 4;
    uint8_t *fb = calloc(1, bytes);
    if (!fb) return -1;
    for (size_t i = 0; i < bytes; i += 4) {
        fb[i] = 8;
        fb[i + 1] = 10;
        fb[i + 2] = 18;
        fb[i + 3] = 255;
    }
    fd_fb_write(root, w, h, fb, bytes);
    fprintf(stderr, "virtual composer %dx%d density %d\n", w, h, d);
    char present[1024];
    snprintf(present, sizeof(present), "%s/fly/present.rgba", root);
    for (;;) {
        int fd = open(present, O_RDONLY);
        if (fd >= 0) {
            uint32_t hdr[4];
            if (read(fd, hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) && hdr[0] == 0x46444246u
                && (int)hdr[1] == w && (int)hdr[2] == h) {
                size_t got = 0;
                while (got < bytes) {
                    ssize_t n = read(fd, fb + got, bytes - got);
                    if (n <= 0) break;
                    got += (size_t)n;
                }
                if (got == bytes) fd_fb_write(root, w, h, fb, bytes);
            }
            close(fd);
            unlink(present);
        }
        usleep(16000);
    }
}

/* Linux input_event is 24 bytes on 64-bit: timeval, type, code, value. */
static void emit_ev(int fd, uint16_t type, uint16_t code, int32_t value) {
    uint8_t ev[24];
    memset(ev, 0, sizeof(ev));
    memcpy(ev + 16, &type, 2);
    memcpy(ev + 18, &code, 2);
    memcpy(ev + 20, &value, 4);
    write(fd, ev, sizeof(ev));
}

int fd_inputd_serve(const char *root) {
    char touch[1024], outp[1024], devdir[1024];
    snprintf(touch, sizeof(touch), "%s/fly/touch", root);
    snprintf(devdir, sizeof(devdir), "%s/dev/input", root);
    mkdir(devdir, 0755);
    snprintf(outp, sizeof(outp), "%s/dev/input/event0", root);
    int out = open(outp, O_CREAT | O_APPEND | O_WRONLY, 0644);
    fprintf(stderr, "userspace input %s\n", outp);
    long off = 0;
    for (;;) {
        FILE *f = fopen(touch, "r");
        if (f) {
            if (fseek(f, off, SEEK_SET) == 0) {
                int action, x, y, id;
                while (fscanf(f, "%d %d %d %d", &action, &x, &y, &id) == 4) {
                    if (out >= 0) {
                        emit_ev(out, 3, 0x39, id);          /* ABS_MT_TRACKING_ID */
                        emit_ev(out, 3, 0x35, x);           /* ABS_MT_POSITION_X */
                        emit_ev(out, 3, 0x36, y);           /* ABS_MT_POSITION_Y */
                        emit_ev(out, 3, 0x30, action == 1 ? 0 : 40); /* ABS_MT_TOUCH_MAJOR */
                        emit_ev(out, 1, 0x14a, action == 1 ? 0 : 1); /* BTN_TOUCH */
                        emit_ev(out, 0, 0, 0);              /* SYN_REPORT */
                    }
                }
                off = ftell(f);
            }
            fclose(f);
        }
        usleep(16000);
    }
}
