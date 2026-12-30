/* Isolated userspace binder for flydroid. SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_BINDER_H
#define FLYDROID_FD_BINDER_H

#include <stddef.h>

int fd_binderd_main(const char *root);
int fd_binder_open(const char *root, const char *guest_path);
int fd_binder_is_fd(int fd);
void *fd_binder_mmap(int fd, unsigned long len);
long fd_binder_ioctl(int fd, unsigned long cmd, unsigned long arg);
void fd_binder_close(int fd);

#endif
