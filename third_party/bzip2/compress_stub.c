/* Decompress-only build: bzlib.c references the compressor, which flydroid does not use.
 * bzip2 is BSD-like; this stub is original flydroid glue. SPDX-License-Identifier: Apache-2.0
 */
#include "bzlib_private.h"

void BZ2_compressBlock(EState *s, Bool is_last_block) {
    (void)s;
    (void)is_last_block;
}
