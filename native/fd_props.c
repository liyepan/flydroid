/* Load Flyme build props and serve a small property socket. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd_props.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define PROP_MAX 2048

static fd_prop g_props[PROP_MAX];
static int g_n;

static void trim(char *s) {
    char *e;
    while (*s == ' ' || *s == '\t') memmove(s, s + 1, strlen(s));
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
}

static void put(const char *name, const char *value) {
    if (!name || !name[0] || !value) return;
    for (int i = 0; i < g_n; i++) {
        if (!strcmp(g_props[i].name, name)) {
            snprintf(g_props[i].value, sizeof(g_props[i].value), "%s", value);
            return;
        }
    }
    if (g_n >= PROP_MAX) return;
    snprintf(g_props[g_n].name, sizeof(g_props[g_n].name), "%s", name);
    snprintf(g_props[g_n].value, sizeof(g_props[g_n].value), "%s", value);
    g_n++;
}

static void load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\n' || *s == 0) continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        trim(s);
        trim(eq + 1);
        put(s, eq + 1);
    }
    fclose(f);
}

int fd_props_load(const char *root) {
    g_n = 0;
    char path[1024];
    const char *files[] = {
        "/default.prop", "/system/etc/prop.default",
        "/system/build.prop", "/vendor/build.prop", "/odm/etc/build.prop",
        "/product/etc/build.prop", "/system_ext/etc/build.prop", NULL
    };
    for (int i = 0; files[i]; i++) {
        snprintf(path, sizeof(path), "%s%s", root, files[i]);
        load_file(path);
    }
    put("ro.debuggable", "1");
    put("sys.boot_completed", "0");
    put("service.bootanim.exit", "0");
    put("ro.hardware", "flydroid");
    put("ro.boot.hardware", "flydroid");
    return g_n;
}

const char *fd_props_get(const char *name) {
    const fd_prop *p = fd_props_find(name);
    return p ? p->value : NULL;
}

const fd_prop *fd_props_find(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_n; i++) if (!strcmp(g_props[i].name, name)) return &g_props[i];
    return NULL;
}

int fd_props_set(const char *name, const char *value) {
    put(name, value);
    return 0;
}

int fd_props_count(void) { return g_n; }

int fd_props_serve(const char *root) {
    fd_props_load(root);
    char path[1024];
    snprintf(path, sizeof(path), "%s/dev/socket", root);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/dev/socket/property_service", root);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) || listen(fd, 8)) {
        close(fd);
        return -1;
    }
    fprintf(stderr, "property service %d props\n", g_n);
    for (;;) {
        int c = accept(fd, NULL, NULL);
        if (c < 0) continue;
        unsigned char buf[512];
        ssize_t n = read(c, buf, sizeof(buf));
        uint32_t result = 0;
        if (n >= 8) {
            uint32_t cmd = 0;
            memcpy(&cmd, buf, 4);
            if (cmd == 1 && n > 36) {
                char name[96] = {0}, value[384] = {0};
                memcpy(name, buf + 4, 32);
                name[32] = 0;
                if (n >= 4 + 32 + 92) memcpy(value, buf + 36, 91);
                if (name[0]) fd_props_set(name, value);
            }
        }
        write(c, &result, sizeof(result));
        close(c);
    }
}
