/* flydroid — original code. SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_H
#define FLYDROID_FD_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*fd_progress_fn)(const char *stage, int percent, const char *detail, void *user);

int fd_unpack_update_zip(const char *zip_path, const char *out_dir, fd_progress_fn cb, void *user, char *err, size_t err_len);

int fd_extract_erofs(const char *image_path, const char *out_dir, char *err, size_t err_len);
int fd_extract_ext4(const char *image_path, const char *out_dir, char *err, size_t err_len);
int fd_unsparse(const char *sparse_path, const char *raw_path, char *err, size_t err_len);

void fd_set_err(char *err, size_t err_len, const char *op, const char *path);
int fd_safe_name(const char *name);
int fd_rm_rf(const char *path);
int fd_mkdirs(const char *path, char *err, size_t err_len);
int fd_mkdir_parent(const char *path, char *err, size_t err_len);
int fd_sandbox_begin(const char *files_dir, char *err, size_t err_len);
void fd_sandbox_end(void);
int fd_sandbox_active(void);
int fd_lstat_sb(const char *path, struct stat *st);
int fd_unlink_sb(const char *path);
int fd_symlink_sb(const char *target, const char *linkpath, char *err, size_t err_len);
int fd_open_sb(const char *path, int flags, int mode);

int fd_activate_apexes(const char *root, char *err, size_t err_len);
int fd_write_linker_config(const char *root, char *err, size_t err_len);
int fd_prepare_guest(const char *root, char *err, size_t err_len);
int fd_boot_guest(const char *root, const char *runtime_path, const char *allow, char *err, size_t err_len);
int fd_boot_status(const char *root, char *buf, size_t buf_len);
void fd_boot_stop(const char *root);

int fd_set_display(const char *root, int w, int h, int density);
int fd_fb_info(const char *root, int *w, int *h, int *stride);
int fd_fb_copy(const char *root, void *dst, size_t dst_len);
int fd_fb_write(const char *root, int w, int h, const void *rgba, size_t len);
int fd_touch(const char *root, int action, int x, int y, int id);

#ifdef __cplusplus
}
#endif

#endif
