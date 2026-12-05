/* Picture decoders for cover art: JPEG (baseline and progressive) and PNG (inflate, every color type, Adam7), to 8-bit RGB */
#ifndef IMAGE_H
#define IMAGE_H

#include "common.h"

uint8_t clamp8(float v);
uint8_t *jpeg_decode(const uint8_t *p, size_t len, int *out_w, int *out_h);
uint8_t *png_decode(const uint8_t *p, size_t len, int *out_w, int *out_h);

#endif
