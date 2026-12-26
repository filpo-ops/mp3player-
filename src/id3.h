/* Writing ID3v2.4 tags, in UTF-8 (reading them is in tags.c) */
#ifndef ID3_H
#define ID3_H

#include "common.h"
#include "tags.h"

/* The whole tag with everything in m, newly allocated, and its length; NULL when m has nothing */
uint8_t *id3_build(const WriterMeta *m, size_t *len);
void id3_write(FILE *f, const WriterMeta *m);

#endif
