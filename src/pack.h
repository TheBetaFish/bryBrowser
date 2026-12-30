/* SPDX-License-Identifier: 0BSD */
/* Making files smaller: the other way round than inflate.c and jpeg.c */
#ifndef PACK_H
#define PACK_H

#include "base.h"

/* A zlib stream: RFC 1950 and 1951 */
void pack(const uint8_t *data, size_t n, struct buf *out);
/* A JPEG file. Pixels are 0xAARRGGBB, and the A doesn't count. Quality is up to
 * 100. */
void jpeg_write(const uint32_t *px, int w, int h, int stride, int quality,
    struct buf *out);

#endif
