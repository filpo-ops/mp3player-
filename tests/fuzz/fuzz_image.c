/* Fuzz the cover decoders: any bytes as a PNG, as a JPEG, and as a cover */
#include "cover.h"
#include "image.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    int w, h;
    free(png_decode(data, size, &w, &h));
    free(jpeg_decode(data, size, &w, &h));
    art_set_image(data, size);
    return 0;
}
