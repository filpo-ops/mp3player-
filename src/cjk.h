/* The font for Japanese, Chinese and Korean text: 12 x 12 pixels to a character */
#ifndef CJK_H
#define CJK_H

#include "common.h"

#define CJK_SIZE 12

/* The rows of code point cp from the top, bit 11 the leftmost pixel; 0 when the font
 * has no such character */
int cjk_glyph(uint32_t cp, uint16_t rows[CJK_SIZE]);
/* How far the next character is, in pixels: 12, or 6 for the half-width forms; 0 when
 * the font has no such character */
int cjk_width(uint32_t cp);

#endif
