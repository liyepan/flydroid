/* Shared software display for flydroid. SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_DISPLAY_H
#define FLYDROID_FD_DISPLAY_H

#include <stddef.h>

int fd_set_display(const char *root, int w, int h, int density);
int fd_display_size(const char *root, int *w, int *h, int *density);
int fd_fb_info(const char *root, int *w, int *h, int *stride);
int fd_fb_copy(const char *root, void *dst, size_t dst_len);
int fd_fb_write(const char *root, int w, int h, const void *rgba, size_t len);
int fd_touch(const char *root, int action, int x, int y, int id);
int fd_composer_serve(const char *root);
int fd_inputd_serve(const char *root);

#endif
