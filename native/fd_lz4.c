/* Original LZ4 block decoder for flydroid. SPDX-License-Identifier: Apache-2.0 */
#include "fd_lz4.h"
#include <string.h>

int fd_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len) {
    size_t ip = 0, op = 0;
    if (!src || !dst) return -1;
    while (op < dst_len) {
        if (ip >= src_len) return -1;
        uint8_t token = src[ip++];
        size_t lit = (size_t)(token >> 4);
        if (lit == 15) {
            for (;;) {
                if (ip >= src_len) return -1;
                uint8_t b = src[ip++];
                lit += b;
                if (b != 255) break;
            }
        }
        if (lit > src_len - ip || lit > dst_len - op) return -1;
        memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (op == dst_len) return 0;
        if (ip >= src_len) return -1;
        if (ip + 2 > src_len) return -1;
        size_t offset = (size_t)src[ip] | ((size_t)src[ip + 1] << 8);
        ip += 2;
        if (offset == 0 || offset > op) return -1;
        size_t ml = (size_t)(token & 15) + 4;
        if ((token & 15) == 15) {
            for (;;) {
                if (ip >= src_len) return -1;
                uint8_t b = src[ip++];
                ml += b;
                if (b != 255) break;
            }
        }
        if (ml > dst_len - op) ml = dst_len - op;
        for (size_t i = 0; i < ml; i++) dst[op + i] = dst[op + i - offset];
        op += ml;
    }
    return 0;
}
