/* SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_LZ4_H
#define FLYDROID_FD_LZ4_H
#include <stddef.h>
#include <stdint.h>
int fd_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len);
#endif
