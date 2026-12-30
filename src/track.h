/* Audio files: the WAV, AIFF, FLAC, M4A and MP3 readers, and the Track every format becomes */
#ifndef TRACK_H
#define TRACK_H

#include "common.h"
#include "mp3dec.h"
#include "tags.h"

/* FMT_COUNT counts the formats the converter can write; Ogg Vorbis, Opus and M4A are read-only */
enum { FMT_MP3, FMT_WAV, FMT_AIFF, FMT_FLAC, FMT_COUNT, FMT_OGG = FMT_COUNT, FMT_OPUS, FMT_M4A, FMT_KINDS };

/* One FLAC frame in the seek index */
typedef struct { size_t offset; uint64_t first; } FlacSeek;

/* A loaded file of any format. Readers hand out 1152-sample blocks (an MP3
 * frame's worth) of 24-bit samples in int32, at most two channels. */
typedef struct {
    int format;                  /* FMT_* */
    char path[1024];
    char title[168];             /* "ARTIST - TITLE" for the header, UTF-8 */
    char artist[64], song[100];  /* tags, carried over by the converter */
    char kind[24];               /* header chip, e.g. "FLAC 16-BIT" */
    uint8_t *buf;                /* the file (mmap'd when mapped != 0, else malloc'd) */
    size_t size;
    int mapped;
    int sample_rate, channels, bits, kbps;
    long total_samples;          /* per channel */
    int total_frames;            /* 1152-sample blocks (MPEG-1: frames, MPEG-2: frame pairs) */
    /* MP3: frame index */
    size_t *offsets;
    int mp3_frames;
    Mp3FrameHeader first_hdr;
    /* WAV / AIFF: interleaved samples inside buf */
    size_t data_off;
    int file_channels, sample_bytes, big_endian, is_float, unsigned8;
    /* FLAC: frame index and the most recently decoded frame (M4A: packet) */
    int flac_bits, flac_frames, cached_frame, cached_len;
    FlacSeek *seek;
    int32_t *work;               /* every channel of one frame */
    int32_t *cache;              /* that frame, interleaved, 24-bit */
    /* MP3: samples of the encoder's delay and padding to cut, from the LAME tag */
    long skip_start;
    /* A CUE sheet's track: the file's sample where block 0 starts (for MP3 a whole
     * block, the rest of the way in skip_start), and the range kept, in CD frames */
    long base;
    int range[2];
    /* the whole file's length, before any range */
    long whole_samples, whole_skip;
    int whole_frames;
    /* buf and the indexes, when held with other tracks (a CUE sheet's), and by how many */
    int *shares;
    /* Ogg Vorbis / Opus: the decoders */
    struct VorbisDec *vorbis;
    struct OpusDec *opus;
    /* M4A: where its packets are, shared like buf; and one of the decoders */
    struct Mp4 *mp4;
    struct AlacDec *alac;
    struct AacDec *aac;
    uint8_t *art_buf;            /* a cover decoded out of an Ogg comment */
    /* the lyrics in the tags, UTF-8 (LRC when synced); shared like buf */
    char *lyrics;
    float replay_gain;
    int has_replay_gain;
    int probe_only;
    ExtraTags tags;
} Track;

extern const char *const FMT_NAME[FMT_KINDS];
extern const char *const FMT_EXT[FMT_KINDS];

int wav_open(Track *t);
int aiff_open(Track *t);
void flac_comments(Track *t, const uint8_t *d, size_t len);
void track_free(Track *t);
/* Read a file of any format into out (freeing what out held); 0 when it will not play */
int load_track(const char *path, Track *out);
int track_share(Track *src, Track *out);
/* Was the file cut short, or did it become unreadable, while t was read from it? What
 * was read of the missing part is zeros; the blocks from there on are not handed out. */
int track_cut(const Track *t);
/* The same from size bytes in buf, which must have 16 more bytes of room after
 * them; the track takes buf over (and frees it on failure). path is for the title. */
int track_from_memory(const char *path, uint8_t *buf, size_t size, Track *out);
int seek_track(Mp3Decoder *dec, const Track *trk, int target);
int track_set_range(Track *t, long first, long count);
void track_start(Mp3Decoder *dec, const Track *t);
int track_read_block(Track *t, Mp3Decoder *dec, int idx, int32_t out[1152 * 2]);
int track_play_block(Track *t, Mp3Decoder *dec, int idx, Mp3FrameHeader *hdr, int *from);

#endif
