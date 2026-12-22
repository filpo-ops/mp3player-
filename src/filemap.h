/* Files mapped into memory that may shrink, or stop being readable, while in use */
#ifndef FILEMAP_H
#define FILEMAP_H

#include "common.h"

/* Zeros that can be read past the end of a mapped file. No reader looks further
 * ahead of what it has checked than an Ogg page, 64 KB at most. */
#define FILEMAP_ROOM (128u * 1024u)

/* Map the first size bytes of fd, read-only; NULL when that cannot be done. What can
 * no longer be read later on (the file was cut short, its drive is gone) reads as
 * zeros. That works on any thread that does not block SIGBUS. */
uint8_t *filemap_open(int fd, size_t size);
/* Has a page of the mapping at p been missing when it was read? */
int filemap_cut(const uint8_t *p);
/* Unmap it; nothing may be reading it any more */
void filemap_close(uint8_t *p);

#endif
