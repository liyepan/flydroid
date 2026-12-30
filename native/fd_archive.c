/* ZIP + payload.bin + sparse/ext4 helpers. Original flydroid code.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "fd.h"

#include <bzlib.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "xz.h"
#include "xz_config.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static int pread_all(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) return -1;
        p += r; n -= (size_t)r; off += (uint64_t)r;
    }
    return 0;
}

static int pwrite_all(int fd, const void *buf, size_t n, uint64_t off) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = pwrite(fd, p, n, (off_t)off);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w; n -= (size_t)w; off += (uint64_t)w;
    }
    return 0;
}

typedef struct {
    char name[256];
    uint16_t method;
    uint64_t comp, uncomp, local_off;
} zip_ent;

static int zip_list(int fd, uint64_t file_size, zip_ent **out, int *count, char *err, size_t err_len) {
    if (file_size < 22) { snprintf(err, err_len, "zip too small"); return -1; }
    uint64_t tail_n = file_size < 65536 + 22 ? file_size : 65536 + 22;
    uint8_t *tail = malloc((size_t)tail_n);
    if (!tail) return -1;
    if (pread_all(fd, tail, (size_t)tail_n, file_size - tail_n)) { free(tail); return -1; }
    int eocd = -1;
    for (int i = (int)tail_n - 22; i >= 0; i--) {
        if (tail[i] == 'P' && tail[i+1] == 'K' && tail[i+2] == 5 && tail[i+3] == 6) { eocd = i; break; }
    }
    if (eocd < 0) { free(tail); snprintf(err, err_len, "zip EOCD missing"); return -1; }
    uint64_t cd_off = rd32(tail + eocd + 16);
    uint64_t cd_size = rd32(tail + eocd + 12);
    uint32_t nent = rd16(tail + eocd + 10);
    if (cd_off == 0xffffffffu || cd_size == 0xffffffffu || nent == 0xffff) {
        int loc = -1;
        for (int i = eocd - 20; i >= 0; i--) {
            if (tail[i]=='P' && tail[i+1]=='K' && tail[i+2]==6 && tail[i+3]==7) { loc = i; break; }
        }
        if (loc < 0) { free(tail); snprintf(err, err_len, "zip64 locator missing"); return -1; }
        uint64_t z64 = rd64(tail + loc + 8);
        uint8_t rec[56];
        if (pread_all(fd, rec, 56, z64) || rd32(rec) != 0x06064b50u) {
            free(tail); snprintf(err, err_len, "zip64 EOCD missing"); return -1;
        }
        nent = (uint32_t)rd64(rec + 32);
        cd_size = rd64(rec + 40);
        cd_off = rd64(rec + 48);
    }
    free(tail);
    uint8_t *cd = malloc((size_t)cd_size);
    if (!cd || pread_all(fd, cd, (size_t)cd_size, cd_off)) { free(cd); snprintf(err, err_len, "zip central directory unreadable"); return -1; }
    zip_ent *ents = calloc(nent ? nent : 1, sizeof(zip_ent));
    if (!ents) { free(cd); return -1; }
    uint64_t p = 0;
    int n = 0;
    while (p + 46 <= cd_size && n < (int)nent) {
        if (rd32(cd + p) != 0x02014b50u) break;
        uint16_t method = rd16(cd + p + 10);
        uint32_t comp32 = rd32(cd + p + 20);
        uint32_t uncomp32 = rd32(cd + p + 24);
        uint16_t nlen = rd16(cd + p + 28);
        uint16_t elen = rd16(cd + p + 30);
        uint16_t clen = rd16(cd + p + 32);
        uint32_t local32 = rd32(cd + p + 42);
        if (p + 46 + nlen + elen + clen > cd_size) break;
        zip_ent *e = &ents[n++];
        uint16_t copy = nlen < 255 ? nlen : 255;
        memcpy(e->name, cd + p + 46, copy);
        e->name[copy] = 0;
        e->method = method;
        e->comp = comp32;
        e->uncomp = uncomp32;
        e->local_off = local32;
        const uint8_t *extra = cd + p + 46 + nlen;
        uint16_t ep = 0;
        while (ep + 4 <= elen) {
            uint16_t id = rd16(extra + ep);
            uint16_t sz = rd16(extra + ep + 2);
            if (ep + 4 + sz > elen) break;
            if (id == 1) {
                const uint8_t *b = extra + ep + 4;
                uint16_t bp = 0;
                if (uncomp32 == 0xffffffffu && bp + 8 <= sz) { e->uncomp = rd64(b + bp); bp += 8; }
                if (comp32 == 0xffffffffu && bp + 8 <= sz) { e->comp = rd64(b + bp); bp += 8; }
                if (local32 == 0xffffffffu && bp + 8 <= sz) { e->local_off = rd64(b + bp); bp += 8; }
            }
            ep = (uint16_t)(ep + 4 + sz);
        }
        p += 46u + nlen + elen + clen;
    }
    free(cd);
    *out = ents;
    *count = n;
    return 0;
}

static int zip_data_offset(int fd, const zip_ent *e, uint64_t *data_off) {
    uint8_t lh[30];
    if (pread_all(fd, lh, 30, e->local_off) || rd32(lh) != 0x04034b50u) return -1;
    uint16_t nlen = rd16(lh + 26);
    uint16_t elen = rd16(lh + 28);
    *data_off = e->local_off + 30u + nlen + elen;
    return 0;
}

/* ---- protobuf ---- */
typedef struct { const uint8_t *p; size_t n, i; } pb;

static int pb_varint(pb *b, uint64_t *v) {
    uint64_t x = 0; int s = 0;
    while (b->i < b->n) {
        uint8_t c = b->p[b->i++];
        x |= (uint64_t)(c & 0x7f) << s;
        if (c < 0x80) { *v = x; return 0; }
        s += 7;
        if (s > 63) return -1;
    }
    return -1;
}

static int pb_next(pb *b, uint32_t *fn, uint32_t *wt, uint64_t *num, const uint8_t **bytes, size_t *blen) {
    if (b->i >= b->n) return 0;
    uint64_t key;
    if (pb_varint(b, &key)) return -1;
    *fn = (uint32_t)(key >> 3);
    *wt = (uint32_t)(key & 7);
    *num = 0; *bytes = NULL; *blen = 0;
    if (*wt == 0) return pb_varint(b, num) ? -1 : 1;
    if (*wt == 1) {
        if (b->i + 8 > b->n) return -1;
        *num = rd64(b->p + b->i); b->i += 8; return 1;
    }
    if (*wt == 5) {
        if (b->i + 4 > b->n) return -1;
        *num = rd32(b->p + b->i); b->i += 4; return 1;
    }
    if (*wt == 2) {
        uint64_t ln;
        if (pb_varint(b, &ln) || b->i + ln > b->n) return -1;
        *bytes = b->p + b->i; *blen = (size_t)ln; b->i += (size_t)ln; return 1;
    }
    return -1;
}

static int bz_decode(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_len) {
    bz_stream s;
    memset(&s, 0, sizeof(s));
    if (BZ2_bzDecompressInit(&s, 0, 0) != BZ_OK) return -1;
    s.next_in = (char *)in;
    s.avail_in = (unsigned)in_len;
    s.next_out = (char *)out;
    s.avail_out = (unsigned)out_len;
    int rc = BZ2_bzDecompress(&s);
    BZ2_bzDecompressEnd(&s);
    return (rc == BZ_STREAM_END && s.avail_out == 0) ? 0 : -1;
}

static int xz_decode_mem(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len) {
    xz_crc32_init();
    struct xz_dec *dec = xz_dec_init(XZ_DYNALLOC, 64u << 20);
    if (!dec) return -1;
    size_t cap = in_len * 4 + 4096;
    uint8_t *buf = malloc(cap);
    if (!buf) { xz_dec_end(dec); return -1; }
    struct xz_buf b;
    memset(&b, 0, sizeof(b));
    b.in = in; b.in_size = in_len;
    b.out = buf; b.out_size = cap;
    for (;;) {
        enum xz_ret ret = xz_dec_run(dec, &b);
        if (ret == XZ_STREAM_END) break;
        if (ret == XZ_OK || ret == XZ_UNSUPPORTED_CHECK) {
            if (b.out_pos == b.out_size) {
                size_t ncap = cap * 2;
                uint8_t *nb = realloc(buf, ncap);
                if (!nb) { free(buf); xz_dec_end(dec); return -1; }
                buf = nb; cap = ncap;
                b.out = buf; b.out_size = cap;
            }
            if (b.in_pos == b.in_size && ret == XZ_OK) { free(buf); xz_dec_end(dec); return -1; }
            continue;
        }
        free(buf); xz_dec_end(dec); return -1;
    }
    xz_dec_end(dec);
    *out = buf;
    *out_len = b.out_pos;
    return 0;
}

static int wanted_partition(const char *name) {
    return !strcmp(name, "system") || !strcmp(name, "system_ext") || !strcmp(name, "product")
        || !strcmp(name, "vendor") || !strcmp(name, "odm");
}

static int extract_payload(int zfd, uint64_t payload_off, uint64_t payload_size, const char *img_dir,
                           fd_progress_fn cb, void *user, char *err, size_t err_len) {
    uint8_t hdr[24];
    if (payload_size < 24 || pread_all(zfd, hdr, 24, payload_off) || memcmp(hdr, "CrAU", 4)) {
        snprintf(err, err_len, "payload.bin header missing");
        return -1;
    }
    uint64_t version = ((uint64_t)hdr[4] << 56) | ((uint64_t)hdr[5] << 48) | ((uint64_t)hdr[6] << 40) | ((uint64_t)hdr[7] << 32)
        | ((uint64_t)hdr[8] << 24) | ((uint64_t)hdr[9] << 16) | ((uint64_t)hdr[10] << 8) | hdr[11];
    uint64_t man_size = ((uint64_t)hdr[12] << 56) | ((uint64_t)hdr[13] << 48) | ((uint64_t)hdr[14] << 40) | ((uint64_t)hdr[15] << 32)
        | ((uint64_t)hdr[16] << 24) | ((uint64_t)hdr[17] << 16) | ((uint64_t)hdr[18] << 8) | hdr[19];
    uint32_t meta_sig = 0;
    uint64_t man_off = 20;
    if (version >= 2) {
        meta_sig = ((uint32_t)hdr[20] << 24) | ((uint32_t)hdr[21] << 16) | ((uint32_t)hdr[22] << 8) | hdr[23];
        man_off = 24;
    }
    if (man_size > 64u * 1024u * 1024u) { snprintf(err, err_len, "payload manifest too large"); return -1; }
    uint8_t *man = malloc((size_t)man_size);
    if (!man || pread_all(zfd, man, (size_t)man_size, payload_off + man_off)) {
        free(man); snprintf(err, err_len, "payload manifest unreadable"); return -1;
    }
    uint64_t data_base = payload_off + man_off + man_size + meta_sig;
    uint32_t block_size = 4096;
    pb top = { man, (size_t)man_size, 0 };
    /* first pass: block size */
    for (;;) {
        uint32_t fn, wt; uint64_t num; const uint8_t *bytes; size_t blen;
        int st = pb_next(&top, &fn, &wt, &num, &bytes, &blen);
        if (st <= 0) break;
        if (fn == 3 && wt == 0) block_size = (uint32_t)num;
    }
    top.i = 0;
    int part_index = 0;
    int part_total = 0;
    pb scan = top;
    for (;;) {
        uint32_t fn, wt; uint64_t num; const uint8_t *bytes; size_t blen;
        int st = pb_next(&scan, &fn, &wt, &num, &bytes, &blen);
        if (st <= 0) break;
        if (fn == 13 && wt == 2) {
            pb pf = { bytes, blen, 0 };
            char name[64] = {0};
            for (;;) {
                uint32_t f2, w2; uint64_t n2; const uint8_t *b2; size_t l2;
                int s2 = pb_next(&pf, &f2, &w2, &n2, &b2, &l2);
                if (s2 <= 0) break;
                if (f2 == 1 && w2 == 2 && l2 < sizeof(name)) { memcpy(name, b2, l2); name[l2] = 0; }
            }
            if (wanted_partition(name)) part_total++;
        }
    }

    for (;;) {
        uint32_t fn, wt; uint64_t num; const uint8_t *bytes; size_t blen;
        int st = pb_next(&top, &fn, &wt, &num, &bytes, &blen);
        if (st < 0) { free(man); snprintf(err, err_len, "payload manifest corrupt"); return -1; }
        if (st == 0) break;
        if (fn != 13 || wt != 2) continue;
        pb pf = { bytes, blen, 0 };
        char name[64] = {0};
        uint64_t part_size = 0;
        /* collect ops in memory: each op is small */
        typedef struct { uint32_t type; uint64_t data_off, data_len; uint64_t dst_block, dst_blocks; } op_t;
        op_t *ops = NULL; int nops = 0, cap = 0;
        for (;;) {
            uint32_t f2, w2; uint64_t n2; const uint8_t *b2; size_t l2;
            int s2 = pb_next(&pf, &f2, &w2, &n2, &b2, &l2);
            if (s2 < 0) { free(ops); free(man); return -1; }
            if (s2 == 0) break;
            if (f2 == 1 && w2 == 2 && l2 < sizeof(name)) { memcpy(name, b2, l2); name[l2] = 0; }
            if (f2 == 7 && w2 == 2) {
                pb info = { b2, l2, 0 };
                for (;;) {
                    uint32_t f3, w3; uint64_t n3; const uint8_t *b3; size_t l3;
                    int s3 = pb_next(&info, &f3, &w3, &n3, &b3, &l3);
                    if (s3 <= 0) break;
                    if (f3 == 1 && w3 == 0) part_size = n3;
                }
            }
            if (f2 == 8 && w2 == 2) {
                if (nops == cap) {
                    cap = cap ? cap * 2 : 64;
                    op_t *nb = realloc(ops, (size_t)cap * sizeof(op_t));
                    if (!nb) { free(ops); free(man); return -1; }
                    ops = nb;
                }
                op_t *op = &ops[nops++];
                memset(op, 0, sizeof(*op));
                pb of = { b2, l2, 0 };
                for (;;) {
                    uint32_t f3, w3; uint64_t n3; const uint8_t *b3; size_t l3;
                    int s3 = pb_next(&of, &f3, &w3, &n3, &b3, &l3);
                    if (s3 <= 0) break;
                    if (f3 == 1 && w3 == 0) op->type = (uint32_t)n3;
                    if (f3 == 2 && w3 == 0) op->data_off = n3;
                    if (f3 == 3 && w3 == 0) op->data_len = n3;
                    if (f3 == 6 && w3 == 2) {
                        pb ef = { b3, l3, 0 };
                        for (;;) {
                            uint32_t f4, w4; uint64_t n4; const uint8_t *b4; size_t l4;
                            int s4 = pb_next(&ef, &f4, &w4, &n4, &b4, &l4);
                            if (s4 <= 0) break;
                            if (f4 == 1 && w4 == 0) op->dst_block = n4;
                            if (f4 == 2 && w4 == 0) op->dst_blocks = n4;
                        }
                    }
                }
            }
        }
        if (!wanted_partition(name)) { free(ops); continue; }
        part_index++;
        if (cb) {
            char detail[128];
            snprintf(detail, sizeof(detail), "写出分区 %s", name);
            cb("payload", 10 + part_index * 40 / (part_total ? part_total : 1), detail, user);
        }
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s.img", img_dir, name);
        char done[4096];
        snprintf(done, sizeof(done), "%s.ok", path);
        struct stat have, done_st;
        if (fd_lstat_sb(path, &have) == 0 && (uint64_t)have.st_size == part_size && fd_lstat_sb(done, &done_st) == 0) {
            free(ops);
            continue;
        }
        fd_unlink_sb(done);
        if (fd_mkdir_parent(path, err, err_len)) {
            free(ops); free(man);
            return -1;
        }
        int out = fd_open_sb(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
        if (out < 0 || ftruncate(out, (off_t)part_size)) {
            if (out >= 0) close(out);
            free(ops); free(man);
            fd_set_err(err, err_len, "create", path);
            return -1;
        }
        for (int i = 0; i < nops; i++) {
            op_t *op = &ops[i];
            uint64_t dst = op->dst_block * block_size;
            uint64_t dst_len = op->dst_blocks * block_size;
            if (op->type == 6) { /* ZERO */
                continue;
            }
            if (op->data_len == 0) continue;
            uint8_t *blob = malloc((size_t)op->data_len);
            if (!blob || pread_all(zfd, blob, (size_t)op->data_len, data_base + op->data_off)) {
                free(blob); free(ops); free(man); close(out);
                snprintf(err, err_len, "payload read failed for %s", name);
                return -1;
            }
            uint8_t *raw = NULL; size_t raw_len = 0;
            if (op->type == 0) {
                raw = blob; raw_len = (size_t)op->data_len; blob = NULL;
            } else if (op->type == 1) {
                raw = malloc((size_t)dst_len);
                if (!raw || bz_decode(blob, (size_t)op->data_len, raw, (size_t)dst_len)) {
                    free(raw); free(blob); free(ops); free(man); close(out);
                    snprintf(err, err_len, "bzip2 failed in %s", name);
                    return -1;
                }
                raw_len = (size_t)dst_len;
            } else if (op->type == 8) {
                if (xz_decode_mem(blob, (size_t)op->data_len, &raw, &raw_len)) {
                    free(blob); free(ops); free(man); close(out);
                    snprintf(err, err_len, "xz failed in %s", name);
                    return -1;
                }
            } else {
                free(blob); free(ops); free(man); close(out);
                snprintf(err, err_len, "unsupported payload op %u in %s", op->type, name);
                return -1;
            }
            free(blob);
            size_t wr = raw_len < dst_len ? raw_len : (size_t)dst_len;
            if (pwrite_all(out, raw, wr, dst)) {
                free(raw); free(ops); free(man); close(out);
                fd_set_err(err, err_len, "write", path);
                return -1;
            }
            free(raw);
        }
        close(out);
        int mark = fd_open_sb(done, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (mark >= 0) close(mark);
        free(ops);
    }
    free(man);
    return 0;
}

int fd_unsparse(const char *sparse_path, const char *raw_path, char *err, size_t err_len) {
    int in = open(sparse_path, O_RDONLY);
    if (in < 0) { snprintf(err, err_len, "open sparse failed"); return -1; }
    uint8_t hdr[28];
    if (pread_all(in, hdr, 28, 0) || rd32(hdr) != 0xed26ff3au) {
        close(in); snprintf(err, err_len, "not sparse"); return -1;
    }
    uint16_t hdr_sz = rd16(hdr + 8);
    uint16_t chunk_sz = rd16(hdr + 10);
    uint32_t blk = rd32(hdr + 12);
    uint32_t chunks = rd32(hdr + 20);
    uint64_t out_blocks = rd32(hdr + 16);
    int out = fd_open_sb(raw_path, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (out < 0 || ftruncate(out, (off_t)(out_blocks * blk))) {
        close(in); close(out); snprintf(err, err_len, "sparse output failed"); return -1;
    }
    uint64_t off = hdr_sz;
    uint64_t out_off = 0;
    uint8_t ch[12];
    for (uint32_t i = 0; i < chunks; i++) {
        if (pread_all(in, ch, chunk_sz < 12 ? chunk_sz : 12, off)) { close(in); close(out); return -1; }
        uint16_t type = rd16(ch);
        uint32_t cblocks = rd32(ch + 4);
        uint32_t total = rd32(ch + 8);
        uint64_t data_len = total - chunk_sz;
        off += chunk_sz;
        if (type == 0xcac1) {
            uint8_t *buf = malloc((size_t)data_len);
            if (!buf || pread_all(in, buf, (size_t)data_len, off) || pwrite_all(out, buf, (size_t)data_len, out_off)) {
                free(buf); close(in); close(out); return -1;
            }
            free(buf);
        } else if (type == 0xcac2) {
            uint8_t fill[4];
            if (pread_all(in, fill, 4, off)) { close(in); close(out); return -1; }
            uint8_t *block = malloc(blk);
            for (uint32_t b = 0; b < blk; b += 4) memcpy(block + b, fill, 4);
            for (uint32_t b = 0; b < cblocks; b++) {
                if (pwrite_all(out, block, blk, out_off + (uint64_t)b * blk)) { free(block); close(in); close(out); return -1; }
            }
            free(block);
        } else if (type == 0xcac3) {
            /* already zero */
        } else {
            close(in); close(out); snprintf(err, err_len, "unknown sparse chunk"); return -1;
        }
        off += data_len;
        out_off += (uint64_t)cblocks * blk;
    }
    close(in); close(out);
    return 0;
}

static int image_kind(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t b[2048];
    ssize_t n = pread(fd, b, sizeof(b), 0);
    close(fd);
    if (n < 1082) return -1;
    if (rd32(b) == 0xed26ff3au) return 1; /* sparse */
    if (rd32(b + 1024) == 0xE0F5E1E2u) return 2; /* erofs */
    if (b[1080] == 0x53 && b[1081] == 0xef) return 3; /* ext */
    return 0;
}

static int extract_image(const char *img, const char *dest, char *err, size_t err_len) {
    char raw[4096];
    const char *use = img;
    int kind = image_kind(img);
    if (kind == 1) {
        snprintf(raw, sizeof(raw), "%s.raw", img);
        if (fd_unsparse(img, raw, err, err_len)) return -1;
        use = raw;
        kind = image_kind(use);
    }
    if (kind == 2) return fd_extract_erofs(use, dest, err, err_len);
    if (kind == 3) return fd_extract_ext4(use, dest, err, err_len);
    snprintf(err, err_len, "unknown filesystem in %s", img);
    return -1;
}

int fd_unpack_update_zip(const char *zip_path, const char *out_dir, fd_progress_fn cb, void *user, char *err, size_t err_len) {
    int fd = open(zip_path, O_RDONLY);
    if (fd < 0) { snprintf(err, err_len, "open zip: %s", strerror(errno)); return -1; }
    struct stat st;
    if (fstat(fd, &st)) { close(fd); return -1; }
    zip_ent *ents = NULL; int n = 0;
    if (zip_list(fd, (uint64_t)st.st_size, &ents, &n, err, err_len)) { close(fd); return -1; }
    zip_ent *payload = NULL;
    for (int i = 0; i < n; i++) if (!strcmp(ents[i].name, "payload.bin")) payload = &ents[i];
    if (!payload || payload->method != 0) {
        free(ents); close(fd);
        snprintf(err, err_len, "update.zip has no stored payload.bin");
        return -1;
    }
    uint64_t data_off = 0;
    if (zip_data_offset(fd, payload, &data_off)) {
        free(ents); close(fd); snprintf(err, err_len, "payload local header bad"); return -1;
    }
    char img_dir[4096], root[4096], files_dir[4096];
    snprintf(img_dir, sizeof(img_dir), "%s/images", out_dir);
    snprintf(root, sizeof(root), "%s/root", out_dir);
    snprintf(files_dir, sizeof(files_dir), "%s", out_dir);
    char *slash = strrchr(files_dir, '/');
    if (!slash || slash == files_dir) {
        free(ents);
        close(fd);
        snprintf(err, err_len, "output directory has no parent");
        return -1;
    }
    *slash = 0;
    /* files_dir is the app files directory. Open it once; never walk above it. */
    if (fd_sandbox_begin(files_dir, err, err_len)) {
        free(ents);
        close(fd);
        return -1;
    }
    if (fd_mkdirs(out_dir, err, err_len) || fd_mkdirs(img_dir, err, err_len) || fd_mkdirs(root, err, err_len)) {
        fd_sandbox_end();
        free(ents);
        close(fd);
        return -1;
    }
    if (cb) cb("payload", 5, "解析 payload.bin", user);
    if (extract_payload(fd, data_off, payload->uncomp, img_dir, cb, user, err, err_len)) {
        free(ents); close(fd); fd_sandbox_end(); return -1;
    }
    free(ents);
    close(fd);
    const char *parts[] = {"system", "system_ext", "product", "vendor", "odm"};
    for (int i = 0; i < 5; i++) {
        char img[4096], dest[4096];
        snprintf(img, sizeof(img), "%s/%s.img", img_dir, parts[i]);
        /* Flyme system is system-as-root: the image root is the guest /. */
        if (!strcmp(parts[i], "system")) snprintf(dest, sizeof(dest), "%s", root);
        else snprintf(dest, sizeof(dest), "%s/%s", root, parts[i]);
        struct stat img_st;
        if (fd_lstat_sb(img, &img_st)) continue;
        if (fd_mkdirs(dest, err, err_len)) { fd_sandbox_end(); return -1; }
        if (cb) {
            char detail[128];
            snprintf(detail, sizeof(detail), "展开 %s", parts[i]);
            cb("extract", 55 + i * 8, detail, user);
        }
        if (extract_image(img, dest, err, err_len)) { fd_sandbox_end(); return -1; }
    }
    fd_sandbox_end();
    if (cb) cb("extract", 100, "分区已展开", user);
    return 0;
}
