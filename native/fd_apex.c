/* Unpack APEX/CAPEX packages and write linker namespaces. SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "fd_apex.h"
#include "fd.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define APEX_MAX 64
#define LIB_MAX 48

typedef struct {
    char name[96];
    char module[96];
    char src[512];
    long version;
    char provide[LIB_MAX][64];
    int nprovide;
} apex_ent;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int pb_varint(const uint8_t *p, size_t n, size_t *i, uint64_t *out) {
    uint64_t v = 0;
    int s = 0;
    while (*i < n) {
        uint8_t b = p[(*i)++];
        v |= (uint64_t)(b & 0x7f) << s;
        if ((b & 0x80) == 0) {
            *out = v;
            return 0;
        }
        s += 7;
        if (s > 63) return -1;
    }
    return -1;
}

static int parse_manifest(const uint8_t *p, size_t n, apex_ent *e) {
    size_t i = 0;
    e->version = 0;
    e->nprovide = 0;
    e->module[0] = 0;
    while (i < n) {
        uint64_t key = 0;
        if (pb_varint(p, n, &i, &key)) return -1;
        int fn = (int)(key >> 3), wt = (int)(key & 7);
        if (wt == 0) {
            uint64_t v = 0;
            if (pb_varint(p, n, &i, &v)) return -1;
            if (fn == 2) e->version = (long)v;
        } else if (wt == 2) {
            uint64_t ln = 0;
            if (pb_varint(p, n, &i, &ln) || i + ln > n) return -1;
            if (fn == 1 && ln < sizeof(e->module)) {
                memcpy(e->module, p + i, (size_t)ln);
                e->module[ln] = 0;
            } else if (fn == 7 && e->nprovide < LIB_MAX && ln < 64) {
                memcpy(e->provide[e->nprovide], p + i, (size_t)ln);
                e->provide[e->nprovide][ln] = 0;
                e->nprovide++;
            }
            i += (size_t)ln;
        } else if (wt == 5) {
            i += 4;
        } else if (wt == 1) {
            i += 8;
        } else {
            return -1;
        }
    }
    return e->module[0] ? 0 : -1;
}

static int inflate_to_fd(int in, off_t off, uint32_t comp, int out) {
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return -1;
    uint8_t ibuf[32 * 1024], obuf[32 * 1024];
    uint32_t left = comp;
    int rc = -1;
    while (left) {
        uint32_t chunk = left > sizeof(ibuf) ? (uint32_t)sizeof(ibuf) : left;
        if (pread(in, ibuf, chunk, off) != (ssize_t)chunk) goto done;
        off += chunk;
        left -= chunk;
        zs.next_in = ibuf;
        zs.avail_in = chunk;
        do {
            zs.next_out = obuf;
            zs.avail_out = sizeof(obuf);
            int ir = inflate(&zs, left ? Z_NO_FLUSH : Z_FINISH);
            if (ir != Z_OK && ir != Z_STREAM_END) goto done;
            size_t got = sizeof(obuf) - zs.avail_out;
            if (got && write(out, obuf, got) != (ssize_t)got) goto done;
            if (ir == Z_STREAM_END) {
                rc = 0;
                goto done;
            }
        } while (zs.avail_out == 0);
    }
done:
    inflateEnd(&zs);
    return rc;
}

static int extract_zip_member(const char *zip, const char *want, const char *out_path, uint8_t **mem, size_t *mem_len) {
    int fd = open(zip, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return -1; }
    off_t off = 0;
    int rc = -1;
    while (off + 30 < st.st_size) {
        uint8_t lh[30];
        if (pread(fd, lh, 30, off) != 30) break;
        if (lh[0] != 'P' || lh[1] != 'K' || lh[2] != 3 || lh[3] != 4) break;
        uint16_t method = rd16(lh + 8);
        uint32_t comp = rd32(lh + 18);
        uint32_t raw = rd32(lh + 22);
        uint16_t nlen = rd16(lh + 26);
        uint16_t elen = rd16(lh + 28);
        char name[160];
        if (nlen >= sizeof(name)) break;
        if (pread(fd, name, nlen, off + 30) != nlen) break;
        name[nlen] = 0;
        off_t data = off + 30 + nlen + elen;
        if (!strcmp(name, want)) {
            if (mem) {
                uint8_t *buf = malloc(raw ? raw : 1);
                if (!buf) break;
                if (method == 0) {
                    if (pread(fd, buf, raw, data) != (ssize_t)raw) { free(buf); break; }
                } else if (method == 8) {
                    char tmp[1024];
                    snprintf(tmp, sizeof(tmp), "%s.tmp", out_path ? out_path : "/tmp/apexmem");
                    int out = open(tmp, O_CREAT | O_TRUNC | O_RDWR, 0644);
                    if (out < 0 || inflate_to_fd(fd, data, comp, out)) {
                        if (out >= 0) close(out);
                        free(buf);
                        break;
                    }
                    if (pread(out, buf, raw, 0) != (ssize_t)raw) {
                        close(out);
                        unlink(tmp);
                        free(buf);
                        break;
                    }
                    close(out);
                    unlink(tmp);
                } else {
                    free(buf);
                    break;
                }
                *mem = buf;
                if (mem_len) *mem_len = raw;
                rc = 0;
                break;
            }
            int out = fd_open_sb(out_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
            if (out < 0) break;
            if (method == 0) {
                uint8_t *buf = malloc(comp ? comp : 1);
                if (!buf || pread(fd, buf, comp, data) != (ssize_t)comp || write(out, buf, comp) != (ssize_t)comp) {
                    free(buf);
                    close(out);
                    break;
                }
                free(buf);
                rc = 0;
            } else if (method == 8) {
                rc = inflate_to_fd(fd, data, comp, out);
            }
            close(out);
            break;
        }
        off = data + comp;
    }
    close(fd);
    return rc;
}

static int apex_extracted(const char *dest) {
    char probe[1024];
    snprintf(probe, sizeof(probe), "%s/apex_manifest.pb", dest);
    if (access(probe, R_OK) == 0) return 1;
    snprintf(probe, sizeof(probe), "%s/lib64", dest);
    return access(probe, R_OK) == 0;
}

static int activate_one(const char *root, const char *pkg, const char *src_rel, apex_ent *out, char *err, size_t err_len) {
    char apex_path[1024], work[1024];
    snprintf(apex_path, sizeof(apex_path), "%s", pkg);
    size_t n = strlen(pkg);
    int is_capex = n > 6 && !strcmp(pkg + n - 6, ".capex");
    if (is_capex) {
        snprintf(work, sizeof(work), "%s/fly/original.apex", root);
        if (extract_zip_member(pkg, "original_apex", work, NULL, NULL)) {
            snprintf(err, err_len, "capex original_apex missing");
            return -1;
        }
        snprintf(apex_path, sizeof(apex_path), "%s", work);
    }
    uint8_t *man = NULL;
    size_t man_len = 0;
    apex_ent e;
    memset(&e, 0, sizeof(e));
    snprintf(e.src, sizeof(e.src), "%s", src_rel);
    if (extract_zip_member(apex_path, "apex_manifest.pb", NULL, &man, &man_len) || parse_manifest(man, man_len, &e)) {
        free(man);
        const char *base = strrchr(pkg, '/');
        base = base ? base + 1 : pkg;
        snprintf(e.module, sizeof(e.module), "%s", base);
        char *dot = strrchr(e.module, '.');
        if (dot) *dot = 0;
        e.version = 1;
    }
    free(man);
    if (e.version <= 0) e.version = 1;
    char dest[1024], alias[1024], img[1024], man_path[1024];
    snprintf(dest, sizeof(dest), "%s/apex/%s@%ld", root, e.module, e.version);
    snprintf(alias, sizeof(alias), "%s/apex/%s", root, e.module);
    snprintf(img, sizeof(img), "%s/fly/%s.img", root, e.module);
    if (!apex_extracted(dest)) {
        if (fd_mkdirs(dest, err, err_len)) return -1;
        if (extract_zip_member(apex_path, "apex_payload.img", img, NULL, NULL)) {
            snprintf(err, err_len, "apex payload missing %s", e.module);
            return -1;
        }
        uint8_t sb[1100];
        int fd = open(img, O_RDONLY);
        if (fd < 0) return -1;
        ssize_t got = pread(fd, sb, sizeof(sb), 0);
        close(fd);
        int rc;
        if (got > 1082 && sb[1080] == 0x53 && sb[1081] == 0xef) rc = fd_extract_ext4(img, dest, err, err_len);
        else rc = fd_extract_erofs(img, dest, err, err_len);
        fd_unlink_sb(img);
        if (rc) return -1;
        snprintf(man_path, sizeof(man_path), "%s/apex_manifest.pb", dest);
        extract_zip_member(apex_path, "apex_manifest.pb", man_path, NULL, NULL);
    }
    char target[160];
    snprintf(target, sizeof(target), "%s@%ld", e.module, e.version);
    if (fd_symlink_sb(target, alias, err, err_len)) return -1;
    if (is_capex) fd_unlink_sb(work);
    if (out) *out = e;
    return 0;
}

static int scan_dir(const char *root, const char *rel, apex_ent *ents, int *n, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, rel);
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t len = strlen(de->d_name);
        int apex = len > 5 && !strcmp(de->d_name + len - 5, ".apex");
        int capex = len > 6 && !strcmp(de->d_name + len - 6, ".capex");
        if (!apex && !capex) continue;
        if (*n >= APEX_MAX) break;
        char pkg[1024], src[512];
        snprintf(pkg, sizeof(pkg), "%s/%s", path, de->d_name);
        snprintf(src, sizeof(src), "/%s/%s", rel, de->d_name);
        apex_ent e;
        if (activate_one(root, pkg, src, &e, err, err_len)) {
            closedir(d);
            return -1;
        }
        int seen = 0;
        for (int i = 0; i < *n; i++) if (!strcmp(ents[i].module, e.module)) seen = 1;
        if (!seen) ents[(*n)++] = e;
    }
    closedir(d);
    return 0;
}

static void ns_name(const char *module, char *out, size_t n) {
    size_t j = 0;
    for (size_t i = 0; module[i] && j + 1 < n; i++) {
        char c = module[i];
        out[j++] = (c == '.' || c == '-') ? '_' : c;
    }
    out[j] = 0;
}

int fd_write_linker_config(const char *root, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/linkerconfig", root);
    if (fd_mkdirs(path, err, err_len)) return -1;
    snprintf(path, sizeof(path), "%s/linkerconfig/ld.config.txt", root);
    FILE *f = fopen(path, "w");
    if (!f) {
        snprintf(err, err_len, "linkerconfig write failed");
        return -1;
    }
    apex_ent ents[APEX_MAX];
    int n = 0;
    DIR *d = opendir(strcat(strcpy(path, root), "/apex"));
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) && n < APEX_MAX) {
            if (de->d_name[0] == '.' || strchr(de->d_name, '@')) continue;
            if (!strcmp(de->d_name, "apex-info-list.xml")) continue;
            apex_ent *e = &ents[n];
            memset(e, 0, sizeof(*e));
            snprintf(e->module, sizeof(e->module), "%s", de->d_name);
            char man[1024];
            snprintf(man, sizeof(man), "%s/apex/%s/apex_manifest.pb", root, e->module);
            FILE *mf = fopen(man, "rb");
            if (mf) {
                uint8_t buf[8192];
                size_t got = fread(buf, 1, sizeof(buf), mf);
                fclose(mf);
                parse_manifest(buf, got, e);
            }
            n++;
        }
        closedir(d);
    }
    fprintf(f, "# flydroid-generated\n");
    fprintf(f, "dir.system = /system/bin/\n");
    fprintf(f, "dir.system += /system_ext/bin/\n");
    fprintf(f, "dir.vendor = /vendor/bin/\n");
    fprintf(f, "dir.vendor += /odm/bin/\n");
    fprintf(f, "dir.apex = /apex/\n\n");

    const char *sections[] = { "system", "vendor", NULL };
    for (int s = 0; sections[s]; s++) {
        fprintf(f, "[%s]\n", sections[s]);
        fprintf(f, "additional.namespaces = sphal,vndk");
        for (int i = 0; i < n; i++) {
            char ns[96];
            ns_name(ents[i].module, ns, sizeof(ns));
            fprintf(f, ",%s", ns);
        }
        fprintf(f, "\nnamespace.default.isolated = false\n");
        fprintf(f, "namespace.default.search.paths = /system/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /system_ext/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /product/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /vendor/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /odm/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /apex/com.android.runtime/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /apex/com.android.runtime/${LIB}/bionic\n");
        fprintf(f, "namespace.default.search.paths += /fly/lib\n");
        for (int i = 0; i < n; i++) {
            fprintf(f, "namespace.default.search.paths += /apex/%s/${LIB}\n", ents[i].module);
        }
        fprintf(f, "namespace.default.permitted.paths = /system/${LIB}\n");
        fprintf(f, "namespace.default.permitted.paths += /system_ext/${LIB}\n");
        fprintf(f, "namespace.default.permitted.paths += /product/${LIB}\n");
        fprintf(f, "namespace.default.permitted.paths += /vendor/${LIB}\n");
        fprintf(f, "namespace.default.permitted.paths += /odm/${LIB}\n");
        fprintf(f, "namespace.default.permitted.paths += /apex\n");
        fprintf(f, "namespace.default.permitted.paths += /fly/lib\n");
        fprintf(f, "namespace.default.links = sphal,vndk");
        for (int i = 0; i < n; i++) {
            char ns[96];
            ns_name(ents[i].module, ns, sizeof(ns));
            fprintf(f, ",%s", ns);
        }
        fprintf(f, "\n");
        fprintf(f, "namespace.default.link.default.shared_libs = libc.so:libm.so:libdl.so:libdl_android.so\n");
        for (int i = 0; i < n; i++) {
            if (!ents[i].nprovide) continue;
            char ns[96];
            ns_name(ents[i].module, ns, sizeof(ns));
            fprintf(f, "namespace.default.link.%s.shared_libs = %s", ns, ents[i].provide[0]);
            for (int k = 1; k < ents[i].nprovide; k++) fprintf(f, ":%s", ents[i].provide[k]);
            fprintf(f, "\n");
        }
        fprintf(f, "namespace.sphal.isolated = true\n");
        fprintf(f, "namespace.sphal.search.paths = /vendor/${LIB}\n");
        fprintf(f, "namespace.sphal.search.paths += /odm/${LIB}\n");
        fprintf(f, "namespace.sphal.permitted.paths = /vendor/${LIB}\n");
        fprintf(f, "namespace.sphal.permitted.paths += /odm/${LIB}\n");
        fprintf(f, "namespace.sphal.links = default,vndk\n");
        fprintf(f, "namespace.vndk.isolated = true\n");
        fprintf(f, "namespace.vndk.search.paths = /vendor/${LIB}\n");
        for (int i = 0; i < n; i++) {
            if (strstr(ents[i].module, "vndk")) {
                fprintf(f, "namespace.vndk.search.paths += /apex/%s/${LIB}\n", ents[i].module);
            }
        }
        fprintf(f, "namespace.vndk.links = default\n");
        for (int i = 0; i < n; i++) {
            char ns[96];
            ns_name(ents[i].module, ns, sizeof(ns));
            fprintf(f, "namespace.%s.isolated = true\n", ns);
            fprintf(f, "namespace.%s.search.paths = /apex/%s/${LIB}\n", ns, ents[i].module);
            fprintf(f, "namespace.%s.permitted.paths = /apex/%s\n", ns, ents[i].module);
            fprintf(f, "namespace.%s.links = default\n", ns);
        }
        fprintf(f, "\n");
    }
    for (int i = 0; i < n; i++) {
        fprintf(f, "[%s]\n", ents[i].module);
        fprintf(f, "namespace.default.isolated = false\n");
        fprintf(f, "namespace.default.search.paths = /apex/%s/${LIB}\n", ents[i].module);
        fprintf(f, "namespace.default.search.paths += /system/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /apex/com.android.runtime/${LIB}\n");
        fprintf(f, "namespace.default.search.paths += /apex/com.android.runtime/${LIB}/bionic\n");
        fprintf(f, "namespace.default.search.paths += /fly/lib\n");
        fprintf(f, "namespace.default.permitted.paths = /apex/%s\n", ents[i].module);
        fprintf(f, "namespace.default.links = default\n\n");
    }
    fclose(f);
    return 0;
}

static int write_info_list(const char *root, apex_ent *ents, int n, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/apex/apex-info-list.xml", root);
    FILE *f = fopen(path, "w");
    if (!f) {
        snprintf(err, err_len, "apex-info-list write failed");
        return -1;
    }
    fprintf(f, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<apex-info-list>\n");
    for (int i = 0; i < n; i++) {
        fprintf(f,
                "  <apex-info moduleName=\"%s\" modulePath=\"/apex/%s@%ld\" preinstalledModulePath=\"%s\" "
                "versionCode=\"%ld\" versionName=\"%ld\" isFactory=\"true\" isActive=\"true\"/>\n",
                ents[i].module, ents[i].module, ents[i].version, ents[i].src,
                ents[i].version, ents[i].version);
    }
    fprintf(f, "</apex-info-list>\n");
    fclose(f);
    return 0;
}

int fd_apex_ready(const char *root) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/fly/apex.stamp", root);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[32] = {0};
    if (!fgets(line, sizeof(line), f)) { fclose(f); return 0; }
    fclose(f);
    if (strncmp(line, "apex-v2", 7)) return 0;
    snprintf(path, sizeof(path), "%s/apex/apex-info-list.xml", root);
    if (access(path, R_OK)) return 0;
    snprintf(path, sizeof(path), "%s/apex/com.android.i18n/lib64/libandroidicu.so", root);
    if (access(path, R_OK)) return 0;
    snprintf(path, sizeof(path), "%s/apex/com.android.art/lib64/libnativeloader.so", root);
    if (access(path, R_OK)) return 0;
    snprintf(path, sizeof(path), "%s/linkerconfig/ld.config.txt", root);
    return access(path, R_OK) == 0;
}

int fd_activate_apexes(const char *root, char *err, size_t err_len) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/apex", root);
    if (fd_mkdirs(path, err, err_len)) return -1;
    snprintf(path, sizeof(path), "%s/fly", root);
    if (fd_mkdirs(path, err, err_len)) return -1;
    if (fd_apex_ready(root)) return fd_write_linker_config(root, err, err_len);
    apex_ent ents[APEX_MAX];
    int n = 0;
    const char *dirs[] = { "system/apex", "system_ext/apex", "product/apex", "vendor/apex", "bootstrap-apex", NULL };
    for (int i = 0; dirs[i]; i++) {
        if (scan_dir(root, dirs[i], ents, &n, err, err_len)) return -1;
    }
    if (write_info_list(root, ents, n, err, err_len)) return -1;
    if (fd_write_linker_config(root, err, err_len)) return -1;
    snprintf(path, sizeof(path), "%s/fly/apex.stamp", root);
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) {
        write(fd, "apex-v2\n", 8);
        close(fd);
    }
    return n > 0 ? 0 : -1;
}
