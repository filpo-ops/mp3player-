/* Fuzz the audio readers: any bytes as a file, sniffed like a real one, then
 * every block read, a few seeks, and the blocks played as the engine would */
#include "mp3dec.h"
#include "track.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static int ready;
    if (!ready) { init_dsp_tables(); ready = 1; }
    uint8_t *buf = (uint8_t *)malloc(size + 16);
    if (!buf) return 0;
    memcpy(buf, data, size);
    Track t;
    memset(&t, 0, sizeof(t));
    if (!track_from_memory("fuzz", buf, size, &t)) return 0;
    static Mp3Decoder dec;
    static int32_t blk[1152 * 2];
    memset(&dec, 0, sizeof(dec));
    int frames = t.total_frames < 4000 ? t.total_frames : 4000;
    for (int f = 0; f < frames; f++) track_read_block(&t, &dec, f, blk);
    for (int k = 0; k < 4 && t.total_frames > 0; k++) {
        int at = seek_track(&dec, &t, (int)((long)t.total_frames * k / 4));
        Mp3FrameHeader hdr;
        int from = 0;
        track_play_block(&t, &dec, at, &hdr, &from);
    }
    track_free(&t);
    return 0;
}
