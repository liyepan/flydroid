/* APEX activation and linker config. SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_APEX_H
#define FLYDROID_FD_APEX_H

#include <stddef.h>

int fd_apex_ready(const char *root);
int fd_activate_apexes(const char *root, char *err, size_t err_len);
int fd_write_linker_config(const char *root, char *err, size_t err_len);
int fd_linker_config_ok(const char *path, char *err, size_t err_len);
int fd_install_linker_config(const char *src, const char *root, char *err, size_t err_len);

#endif
