/* Original EROFS extractor for flydroid. Format notes from public EROFS on-disk docs.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "fd.h"
#include "fd_lz4.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define EROFS_MAGIC 0xE0F5E1E2u
#define LTYPE_PLAIN 0
#define LTYPE_HEAD1 1
#define LTYPE_NONHEAD 2
#define LTYPE_HEAD2 3

typedef struct {
    int fd;
    uint64_t size;
    uint32_t blksz;
    uint32_t meta_blk;
    uint16_t root_nid;
    uint8_t blkszbits;
} erofs_fs;

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static int pread_all(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        p += r;
        n -= (size_t)r;
        off += (uint64_t)r;
    }
    return 0;
}

static int ensure_dir(const char *path) {
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            if (unlink(path)) return -1;
        } else if (S_ISDIR(st.st_mode)) {
            return 0;
        } else {
            return -1;
        }
    }
    if (mkdir(path, 0755) && errno != EEXIST) return -1;
    return 0;
}

static int mkdirs(const char *path) {
    char tmp[4096];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return -1;
    memcpy(tmp, path, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            if (ensure_dir(tmp)) return -1;
            tmp[i] = '/';
        }
    }
    return ensure_dir(tmp);
}

typedef struct {
    uint64_t nid;
    uint16_t layout;
    uint16_t mode;
    uint64_t size;
    uint32_t iu;
    uint64_t inode_off;
    uint64_t meta_end;
    int extended;
} erofs_inode;

static int load_inode(erofs_fs *fs, uint64_t nid, erofs_inode *ino) {
    uint8_t raw[64];
    uint64_t off = (uint64_t)fs->meta_blk * fs->blksz + nid * 32u;
    if (pread_all(fs->fd, raw, 32, off)) return -1;
    uint16_t fmt = rd16(raw);
    uint16_t xa = rd16(raw + 2);
    memset(ino, 0, sizeof(*ino));
    ino->nid = nid;
    ino->extended = fmt & 1;
    ino->layout = (uint16_t)((fmt >> 1) & 7);
    ino->mode = rd16(raw + 4);
    ino->inode_off = off;
    uint32_t ib = ino->extended ? 64u : 32u;
    if (ino->extended) {
        if (pread_all(fs->fd, raw, 64, off)) return -1;
        ino->size = rd64(raw + 8);
        ino->iu = rd32(raw + 16);
    } else {
        ino->size = rd32(raw + 8);
        ino->iu = rd32(raw + 16);
    }
    uint32_t xbs = xa ? ((uint32_t)xa - 1u) * 4u + 12u : 0u;
    ino->meta_end = off + ib + xbs;
    return 0;
}

static int read_flat(erofs_fs *fs, const erofs_inode *ino, uint8_t *out) {
    if (ino->size == 0) return 0;
    if (ino->layout == 0) {
        return pread_all(fs->fd, out, (size_t)ino->size, (uint64_t)ino->iu * fs->blksz);
    }
    if (ino->layout == 2) {
        uint32_t tail = (uint32_t)(ino->size % fs->blksz);
        uint64_t nfull = ino->size / fs->blksz;
        uint64_t done = 0;
        if (tail == 0) {
            return pread_all(fs->fd, out, (size_t)ino->size, (uint64_t)ino->iu * fs->blksz);
        }
        if (nfull) {
            if (pread_all(fs->fd, out, (size_t)(nfull * fs->blksz), (uint64_t)ino->iu * fs->blksz)) return -1;
            done = nfull * fs->blksz;
        }
        return pread_all(fs->fd, out + done, tail, ino->meta_end);
    }
    return -1;
}

static uint32_t decode_compact(const uint8_t *buf, uint32_t bitpos, uint32_t lobits, uint32_t *typ) {
    uint8_t tmp[4] = {0, 0, 0, 0};
    uint32_t byte = bitpos / 8;
    for (int i = 0; i < 4; i++) {
        if (byte + (uint32_t)i < 32) tmp[i] = buf[byte + (uint32_t)i];
    }
    uint32_t v = rd32(tmp) >> (bitpos & 7);
    *typ = (v >> lobits) & 3u;
    return v & ((1u << lobits) - 1u);
}

typedef struct {
    uint32_t typ;
    uint32_t lo;
    uint32_t pblk;
    uint32_t lcn;
} lcluster;

static int load_compact_map(erofs_fs *fs, const erofs_inode *ino, lcluster **out, uint32_t *count, uint32_t *csize) {
    uint8_t hdr[8];
    uint64_t hdr_off = (ino->meta_end + 7u) & ~7ull;
    if (pread_all(fs->fd, hdr, 8, hdr_off)) return -1;
    uint16_t advise = rd16(hdr + 4);
    uint8_t cb = hdr[7];
    uint64_t ebase = hdr_off + 8;
    uint32_t lbits = (uint32_t)fs->blkszbits + (cb & 15u);
    if (lbits > 16) return -1;
    uint32_t cs = 1u << lbits;
    uint32_t total = (uint32_t)((ino->size + cs - 1) / cs);
    if (ino->size == 0) total = 0;
    uint32_t init4 = ((32u - (ebase % 32u)) / 4u) & 7u;
    uint32_t n2 = 0;
    if ((advise & 1u) && init4 < total) n2 = (total - init4) & ~15u;
    uint32_t lobits = lbits > 12u ? lbits : 12u;
    lcluster *arr = calloc(total ? total : 1, sizeof(lcluster));
    if (!arr) return -1;
    for (uint32_t lcn = 0; lcn < total; lcn++) {
        uint64_t region;
        uint32_t amort, idx;
        if (lcn < init4) {
            region = ebase; amort = 2; idx = lcn;
        } else if (lcn < init4 + n2) {
            region = ebase + init4 * 4u; amort = 1; idx = lcn - init4;
        } else {
            region = ebase + init4 * 4u + n2 * 2u; amort = 2; idx = lcn - init4 - n2;
        }
        uint32_t vcnt = amort == 2 ? 2u : 16u;
        uint32_t pack_bytes = vcnt << amort;
        uint32_t i = idx % vcnt;
        uint64_t pack_off = region + (uint64_t)(idx / vcnt) * pack_bytes;
        uint32_t encodebits = (pack_bytes - 4u) * 8u / vcnt;
        uint8_t pack[32];
        if (pack_bytes > sizeof(pack)) { free(arr); return -1; }
        if (pread_all(fs->fd, pack, pack_bytes, pack_off)) { free(arr); return -1; }
        uint32_t typ = 0;
        uint32_t lo = decode_compact(pack, encodebits * i, lobits, &typ);
        uint32_t base = rd32(pack + pack_bytes - 4u);
        uint32_t nblk = 1;
        int ii = (int)i;
        while (ii > 0) {
            ii--;
            uint32_t typ2 = 0;
            uint32_t lo2 = decode_compact(pack, encodebits * (uint32_t)ii, lobits, &typ2);
            if (typ2 == LTYPE_NONHEAD) {
                if (ii == (int)vcnt - 2) {
                    /* previous is not the pack tail; lo2 is delta0 */
                }
                if ((int)i == (int)vcnt - 1 && ii == (int)vcnt - 2 && typ2 == LTYPE_NONHEAD) {
                    /* walking back from tail: previous lo is delta0 */
                }
                ii -= (int)lo2;
            }
            if (ii >= 0) nblk++;
        }
        arr[lcn].typ = typ;
        arr[lcn].lo = lo;
        arr[lcn].pblk = base + nblk;
        arr[lcn].lcn = lcn;
        (void)advise;
    }
    *out = arr;
    *count = total;
    *csize = cs;
    return 0;
}

static int decompress_pcluster(erofs_fs *fs, uint32_t pblk, uint8_t *dst, uint32_t want) {
    uint8_t *blk = malloc(fs->blksz);
    if (!blk) return -1;
    if (pread_all(fs->fd, blk, fs->blksz, (uint64_t)pblk * fs->blksz)) { free(blk); return -1; }
    uint32_t z = 0;
    while (z < fs->blksz && blk[z] == 0) z++;
    int rc = fd_lz4_decompress(blk + z, fs->blksz - z, dst, want);
    if (rc) {
        /* Some clusters are not 0-padded; retry from the start of the block. */
        rc = fd_lz4_decompress(blk, fs->blksz, dst, want);
    }
    free(blk);
    return rc;
}

static int read_compressed(erofs_fs *fs, const erofs_inode *ino, uint8_t *out) {
    if (ino->layout != 3 && ino->layout != 1) return -1;
    if (ino->layout == 1) return -1; /* full indexes are not used by this firmware sample */
    lcluster *cl = NULL;
    uint32_t n = 0, cs = 0;
    if (load_compact_map(fs, ino, &cl, &n, &cs)) return -1;
    uint32_t starts_n = 0;
    uint32_t *starts = malloc((n ? n : 1) * sizeof(uint32_t));
    if (!starts) { free(cl); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        if (cl[i].typ != LTYPE_NONHEAD) starts[starts_n++] = i;
    }
    uint8_t *tmp = malloc(cs * 4u + 64u);
    if (!tmp) { free(starts); free(cl); return -1; }
    int rc = 0;
    for (uint32_t s = 0; s < starts_n; s++) {
        lcluster *c = &cl[starts[s]];
        /* PLAIN is an uncompressed HEAD: clusterofs still marks where the extent starts. */
        uint64_t start_pos = (uint64_t)c->lcn * cs + c->lo;
        uint64_t end_pos = ino->size;
        if (s + 1 < starts_n) {
            lcluster *nx = &cl[starts[s + 1]];
            end_pos = (uint64_t)nx->lcn * cs + nx->lo;
        }
        if (start_pos >= ino->size) continue;
        if (end_pos < start_pos || end_pos > ino->size) end_pos = ino->size;
        uint32_t want = (uint32_t)(end_pos - start_pos);
        if (want == 0) continue;
        if (c->typ == LTYPE_PLAIN) {
            uint64_t left = want;
            uint64_t done = 0;
            while (left) {
                uint32_t chunk = left > fs->blksz ? fs->blksz : (uint32_t)left;
                if (pread_all(fs->fd, out + start_pos + done, chunk,
                              (uint64_t)c->pblk * fs->blksz + done)) { rc = -1; break; }
                done += chunk;
                left -= chunk;
            }
            if (rc) break;
        } else {
            if (want > cs * 4u + 64u) {
                uint8_t *bigger = realloc(tmp, want);
                if (!bigger) { rc = -1; break; }
                tmp = bigger;
            }
            if (decompress_pcluster(fs, c->pblk, tmp, want)) { rc = -1; break; }
            memcpy(out + start_pos, tmp, want);
        }
    }
    free(tmp);
    free(starts);
    free(cl);
    return rc;
}

static int read_inode_data(erofs_fs *fs, const erofs_inode *ino, uint8_t **out) {
    uint8_t *buf = malloc(ino->size ? (size_t)ino->size : 1);
    if (!buf) return -1;
    int rc = 0;
    if (ino->layout == 0 || ino->layout == 2) rc = read_flat(fs, ino, buf);
    else if (ino->layout == 3) rc = read_compressed(fs, ino, buf);
    else rc = -1;
    if (rc) { free(buf); return -1; }
    *out = buf;
    return 0;
}

static int extract_dir(erofs_fs *fs, uint64_t nid, const char *path, char *err, size_t err_len);

static int extract_node(erofs_fs *fs, uint64_t nid, const char *path, uint8_t ftype, char *err, size_t err_len) {
    erofs_inode ino;
    if (load_inode(fs, nid, &ino)) {
        snprintf(err, err_len, "inode %llu unreadable", (unsigned long long)nid);
        return -1;
    }
    uint16_t kind = ino.mode & 0170000;
    if (ftype == 2 || kind == 0040000) return extract_dir(fs, nid, path, err, err_len);
    if (ftype == 7 || kind == 0120000) {
        uint8_t *data = NULL;
        if (read_inode_data(fs, &ino, &data)) {
            snprintf(err, err_len, "symlink %s failed", path);
            return -1;
        }
        unlink(path);
        char *target = malloc((size_t)ino.size + 1);
        if (!target) {
            free(data);
            snprintf(err, err_len, "symlink %s: oom", path);
            return -1;
        }
        memcpy(target, data, (size_t)ino.size);
        target[ino.size] = 0;
        free(data);
        data = NULL;
        if (symlink(target, path) && errno != EEXIST) {
            snprintf(err, err_len, "symlink %s: %s", path, strerror(errno));
            free(target);
            return -1;
        }
        free(target);
        return 0;
    }
    if (ftype == 1 || kind == 0100000) {
        uint8_t *data = NULL;
        if (read_inode_data(fs, &ino, &data)) {
            snprintf(err, err_len, "file %s nid %llu layout %u failed", path, (unsigned long long)nid, ino.layout);
            return -1;
        }
        unlink(path);
        int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (fd < 0) {
            free(data);
            snprintf(err, err_len, "create %s: %s", path, strerror(errno));
            return -1;
        }
        size_t left = (size_t)ino.size;
        uint8_t *p = data;
        while (left) {
            ssize_t w = write(fd, p, left);
            if (w < 0) {
                if (errno == EINTR) continue;
                close(fd);
                free(data);
                snprintf(err, err_len, "write %s failed", path);
                return -1;
            }
            p += w;
            left -= (size_t)w;
        }
        close(fd);
        free(data);
        return 0;
    }
    return 0;
}

static int extract_dir(erofs_fs *fs, uint64_t nid, const char *path, char *err, size_t err_len) {
    if (mkdirs(path)) {
        snprintf(err, err_len, "mkdir %s failed", path);
        return -1;
    }
    erofs_inode ino;
    if (load_inode(fs, nid, &ino)) return -1;
    uint8_t *data = NULL;
    if (read_inode_data(fs, &ino, &data)) {
        snprintf(err, err_len, "dir %s unreadable", path);
        return -1;
    }
    uint64_t pos = 0;
    while (pos < ino.size) {
        uint32_t blk_len = fs->blksz;
        if (pos + blk_len > ino.size) blk_len = (uint32_t)(ino.size - pos);
        const uint8_t *blk = data + pos;
        if (blk_len < 12) break;
        uint16_t nameoff0 = rd16(blk + 8);
        if (nameoff0 < 12 || nameoff0 > blk_len) break;
        uint32_t count = nameoff0 / 12u;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *de = blk + i * 12u;
            uint64_t cnid = rd64(de);
            uint16_t nameoff = rd16(de + 8);
            uint8_t ftype = de[10];
            uint32_t namelen;
            if (i + 1 < count) namelen = rd16(blk + (i + 1) * 12u + 8) - nameoff;
            else {
                namelen = 0;
                while (nameoff + namelen < blk_len && blk[nameoff + namelen]) namelen++;
            }
            if (nameoff + namelen > blk_len || namelen == 0 || namelen > 255) continue;
            char name[256];
            memcpy(name, blk + nameoff, namelen);
            name[namelen] = 0;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            char child[4096];
            if (snprintf(child, sizeof(child), "%s/%s", path, name) >= (int)sizeof(child)) {
                free(data);
                snprintf(err, err_len, "path too long");
                return -1;
            }
            if (extract_node(fs, cnid, child, ftype, err, err_len)) {
                free(data);
                return -1;
            }
        }
        pos += fs->blksz;
    }
    free(data);
    return 0;
}

int fd_extract_erofs(const char *image_path, const char *out_dir, char *err, size_t err_len) {
    erofs_fs fs;
    memset(&fs, 0, sizeof(fs));
    fs.fd = open(image_path, O_RDONLY);
    if (fs.fd < 0) {
        snprintf(err, err_len, "open %s: %s", image_path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fs.fd, &st)) { close(fs.fd); return -1; }
    fs.size = (uint64_t)st.st_size;
    uint8_t sb[128];
    if (pread_all(fs.fd, sb, 128, 1024)) {
        snprintf(err, err_len, "short erofs superblock");
        close(fs.fd);
        return -1;
    }
    if (rd32(sb) != EROFS_MAGIC) {
        snprintf(err, err_len, "not an erofs image");
        close(fs.fd);
        return -1;
    }
    fs.blkszbits = sb[12];
    fs.blksz = 1u << fs.blkszbits;
    fs.root_nid = rd16(sb + 14);
    fs.meta_blk = rd32(sb + 40);
    int rc = extract_dir(&fs, fs.root_nid, out_dir, err, err_len);
    close(fs.fd);
    return rc;
}
