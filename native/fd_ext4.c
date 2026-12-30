/* Minimal ext4 extractor for APEX payloads. Original flydroid code.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "fd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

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

typedef struct {
    int fd;
    uint32_t block_size;
    uint32_t inodes_per_group;
    uint32_t inode_size;
    uint32_t desc_size;
    int has_64bit;
    uint64_t groups;
} ext4_fs;

static int read_inode(ext4_fs *fs, uint32_t ino, uint8_t *out) {
    if (ino == 0) return -1;
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    uint64_t gd_off = (fs->block_size == 1024 ? 2048 : fs->block_size) + (uint64_t)group * fs->desc_size;
    uint8_t gd[64];
    if (pread_all(fs->fd, gd, fs->desc_size > 64 ? 64 : fs->desc_size, gd_off)) return -1;
    uint64_t table = rd32(gd + 8);
    if (fs->has_64bit && fs->desc_size >= 64) table |= (uint64_t)rd32(gd + 40) << 32;
    uint64_t inode_off = table * fs->block_size + (uint64_t)index * fs->inode_size;
    return pread_all(fs->fd, out, fs->inode_size > 256 ? 256 : fs->inode_size, inode_off);
}

static int extent_node(ext4_fs *fs, const uint8_t *ex, uint8_t *out, uint64_t size, int depth_left) {
    if (rd16(ex) != 0xF30A) return -1;
    uint16_t entries = rd16(ex + 2);
    uint16_t depth = rd16(ex + 6);
    if (depth > 3 || depth_left < 0) return -1;
    for (uint16_t i = 0; i < entries; i++) {
        const uint8_t *e = ex + 12 + i * 12;
        if (depth == 0) {
            uint32_t logical = rd32(e);
            uint32_t len = rd16(e + 4);
            if (len > 32768) len -= 32768;
            uint64_t start = rd32(e + 8) | ((uint64_t)rd16(e + 6) << 32);
            uint64_t off = (uint64_t)logical * fs->block_size;
            if (off >= size) continue;
            uint64_t bytes = (uint64_t)len * fs->block_size;
            if (off + bytes > size) bytes = size - off;
            if (pread_all(fs->fd, out + off, (size_t)bytes, start * fs->block_size)) return -1;
        } else {
            uint64_t leaf = rd32(e + 4) | ((uint64_t)rd16(e + 8) << 32);
            uint8_t *blk = malloc(fs->block_size);
            if (!blk || pread_all(fs->fd, blk, fs->block_size, leaf * fs->block_size)) {
                free(blk);
                return -1;
            }
            int rc = extent_node(fs, blk, out, size, depth_left - 1);
            free(blk);
            if (rc) return -1;
        }
    }
    return 0;
}

static int extent_read(ext4_fs *fs, const uint8_t *inode, uint8_t *out, uint64_t size) {
    memset(out, 0, (size_t)size);
    return extent_node(fs, inode + 40, out, size, 3);
}

static int extract_ino(ext4_fs *fs, uint32_t ino, const char *path, char *err, size_t err_len);

static int place_node(const char *path, char *err, size_t err_len) {
    if (fd_mkdir_parent(path, err, err_len)) return -1;
    struct stat st;
    if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (fd_rm_rf(path)) {
            fd_set_err(err, err_len, "replace", path);
            return -1;
        }
    }
    return 0;
}

static int extract_dir(ext4_fs *fs, uint32_t ino, const char *path, char *err, size_t err_len) {
    if (fd_mkdirs(path, err, err_len)) return -1;
    uint8_t inode[256];
    if (read_inode(fs, ino, inode)) return -1;
    uint64_t size = rd32(inode + 4) | ((uint64_t)rd32(inode + 108) << 32);
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data) return -1;
    if ((rd32(inode + 32) & 0x80000) == 0 || extent_read(fs, inode, data, size)) {
        free(data);
        snprintf(err, err_len, "ext4 dir %s unreadable", path);
        return -1;
    }
    uint64_t pos = 0;
    while (pos + 8 <= size) {
        uint32_t child = rd32(data + pos);
        uint16_t rec = rd16(data + pos + 4);
        uint8_t nlen = data[pos + 6];
        if (rec < 8 || pos + rec > size) break;
        if (child && nlen && !(nlen == 1 && data[pos + 8] == '.') &&
            !(nlen == 2 && data[pos + 8] == '.' && data[pos + 9] == '.')) {
            char name[256];
            if (nlen < sizeof(name)) {
                memcpy(name, data + pos + 8, nlen);
                name[nlen] = 0;
                if (!fd_safe_name(name)) {
                    free(data);
                    snprintf(err, err_len, "unsafe path %s/%s", path, name);
                    return -1;
                }
                char child_path[4096];
                if (snprintf(child_path, sizeof(child_path), "%s/%s", path, name) >= (int)sizeof(child_path)) {
                    free(data);
                    snprintf(err, err_len, "path too long under %s", path);
                    return -1;
                }
                if (extract_ino(fs, child, child_path, err, err_len)) { free(data); return -1; }
            }
        }
        pos += rec;
    }
    free(data);
    return 0;
}

static int extract_ino(ext4_fs *fs, uint32_t ino, const char *path, char *err, size_t err_len) {
    uint8_t inode[256];
    if (read_inode(fs, ino, inode)) {
        snprintf(err, err_len, "ext4 inode %u", ino);
        return -1;
    }
    uint16_t mode = rd16(inode);
    uint64_t size = rd32(inode + 4) | ((uint64_t)rd32(inode + 108) << 32);
    if ((mode & 0170000) == 0040000) return extract_dir(fs, ino, path, err, err_len);
    if ((mode & 0170000) == 0120000) {
        char target[1024];
        if (size >= sizeof(target)) return -1;
        if (size <= 60 && (rd32(inode + 32) & 0x80000) == 0) memcpy(target, inode + 40, (size_t)size);
        else {
            uint8_t *data = malloc((size_t)size + 1);
            if (!data || extent_read(fs, inode, data, size)) { free(data); return -1; }
            memcpy(target, data, (size_t)size);
            free(data);
        }
        target[size] = 0;
        if (place_node(path, err, err_len)) return -1;
        unlink(path);
        if (symlink(target, path)) {
            fd_set_err(err, err_len, "symlink", path);
            return -1;
        }
        return 0;
    }
    if ((mode & 0170000) != 0100000) return 0;
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data) return -1;
    if (size && extent_read(fs, inode, data, size)) {
        free(data);
        snprintf(err, err_len, "ext4 file %s", path);
        return -1;
    }
    if (place_node(path, err, err_len)) { free(data); return -1; }
    unlink(path);
    int out = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (out < 0) { free(data); fd_set_err(err, err_len, "create", path); return -1; }
    size_t left = (size_t)size;
    uint8_t *p = data;
    while (left) {
        ssize_t w = write(out, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            fd_set_err(err, err_len, "write", path);
            close(out);
            free(data);
            return -1;
        }
        p += w; left -= (size_t)w;
    }
    close(out);
    free(data);
    return 0;
}

int fd_extract_ext4(const char *image_path, const char *out_dir, char *err, size_t err_len) {
    ext4_fs fs;
    memset(&fs, 0, sizeof(fs));
    fs.fd = open(image_path, O_RDONLY);
    if (fs.fd < 0) { snprintf(err, err_len, "open ext4"); return -1; }
    uint8_t sb[1024];
    if (pread_all(fs.fd, sb, 1024, 1024) || rd16(sb + 56) != 0xEF53) {
        close(fs.fd);
        snprintf(err, err_len, "not ext4");
        return -1;
    }
    fs.block_size = 1024u << rd32(sb + 24);
    uint32_t blocks = rd32(sb + 4);
    uint32_t blocks_per_group = rd32(sb + 32);
    fs.inodes_per_group = rd32(sb + 40);
    fs.inode_size = rd16(sb + 88);
    if (fs.inode_size == 0) fs.inode_size = 128;
    uint32_t incompat = rd32(sb + 96);
    fs.has_64bit = (incompat & 0x80) != 0;
    fs.desc_size = fs.has_64bit ? rd16(sb + 254) : 32;
    if (fs.desc_size < 32) fs.desc_size = 32;
    fs.groups = blocks_per_group ? (blocks + blocks_per_group - 1) / blocks_per_group : 1;
    int rc = extract_dir(&fs, 2, out_dir, err, err_len);
    close(fs.fd);
    return rc;
}
