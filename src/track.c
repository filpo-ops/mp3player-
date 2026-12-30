/* Audio files: the WAV, AIFF, FLAC, M4A and MP3 readers, and the Track every format becomes */
#include "track.h"
#include "aac.h"
#include "alac.h"
#include "filemap.h"
#include "filterbank.h"
#include "lyrics.h"
#include "mp4.h"
#include "vorbis.h"
#include "opus.h"

/* ============================================================================
 * AUDIO FILES: WAV, AIFF & FLAC READERS, AND THE TRACK EVERY FORMAT BECOMES
 * ============================================================================ */
const char *const FMT_NAME[FMT_KINDS] = { "MP3", "WAV", "AIFF", "FLAC", "OGG", "OPUS", "M4A" };
const char *const FMT_EXT[FMT_KINDS]  = { ".mp3", ".wav", ".aiff", ".flac", ".ogg", ".opus", ".m4a" };

/* What a playable PCM stream can be: rates from 1 kHz to 768 kHz, up to 64 channels */
static int pcm_params_ok(long rate, long channels) {
    return rate >= 1000 && rate <= 768000 && channels >= 1 && channels <= 64;
}

/* An ID3 tag in a chunk of a WAV or AIFF file, which holds what their own fields
 * cannot. Read after those, it wins. */
static void chunk_id3(Track *t, const uint8_t *tag, size_t len) {
    char year[sizeof(t->tags.year)];   /* the one text the reader takes only when there is none yet */
    memcpy(year, t->tags.year, sizeof(year));
    t->tags.year[0] = '\0';
    parse_id3v2(tag, len, t->artist, sizeof(t->artist), t->song, sizeof(t->song), &t->tags);
    if (!t->tags.year[0]) memcpy(t->tags.year, year, sizeof(year));
    if (!t->probe_only) {
        free(t->lyrics);
        t->lyrics = id3_lyrics(&t->tags, t->sample_rate);
    }
}

int wav_open(Track *t) {
    const uint8_t *b = t->buf;
    if (t->size < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) return 0;
    int tag = 0;
    size_t pos = 12, data_len = 0, id3 = 0, id3_len = 0;
    while (pos + 8 <= t->size) {
        const uint8_t *c = b + pos;
        size_t body = pos + 8, len = le32(c + 4);
        if (len > t->size - body) len = t->size - body; /* streamed WAVs leave the size open */
        if (!memcmp(c, "fmt ", 4) && len >= 16) {
            tag = (int)le16(c + 8);
            t->file_channels = (int)le16(c + 10);
            t->sample_rate = (int)(le32(c + 12) & 0x7FFFFFFF);
            t->bits = (int)le16(c + 22);
            if (tag == 0xFFFE && len >= 40) tag = (int)le16(c + 32); /* WAVE_FORMAT_EXTENSIBLE sub-format */
        } else if (!memcmp(c, "data", 4)) {
            t->data_off = body;
            data_len = len;
        } else if (!memcmp(c, "id3 ", 4) || !memcmp(c, "ID3 ", 4)) {
            id3 = body;
            id3_len = len;
        } else if (!memcmp(c, "LIST", 4) && len >= 4 && !memcmp(c + 8, "INFO", 4)) {
            for (size_t p = body + 4; p + 8 <= body + len; ) {
                size_t sl = le32(b + p + 4);
                if (sl > body + len - p - 8) break;
                if (!memcmp(b + p, "INAM", 4)) {
                    text_utf8(b + p + 8, sl, t->song, sizeof(t->song));
                    utf8_copy(b + p + 8, sl, t->tags.title, sizeof(t->tags.title));
                }
                if (!memcmp(b + p, "IART", 4)) {
                    text_utf8(b + p + 8, sl, t->artist, sizeof(t->artist));
                    utf8_copy(b + p + 8, sl, t->tags.artist, sizeof(t->tags.artist));
                }
                if (!memcmp(b + p, "IPRD", 4)) utf8_copy(b + p + 8, sl, t->tags.album, sizeof(t->tags.album));
                if (!memcmp(b + p, "ICRD", 4) && !t->tags.year[0]) text_utf8(b + p + 8, sl, t->tags.year, sizeof(t->tags.year));
                if (!memcmp(b + p, "IGNR", 4)) utf8_copy(b + p + 8, sl, t->tags.genre, sizeof(t->tags.genre));
                if (!memcmp(b + p, "ITRK", 4) || !memcmp(b + p, "IPRT", 4)) {   /* ffmpeg writes IPRT */
                    char num[16];
                    text_utf8(b + p + 8, sl, num, sizeof(num));
                    tag_number(num, &t->tags.track_no, &t->tags.track_total);
                }
                p += 8 + sl + (sl & 1);
            }
        }
        pos = body + len + (len & 1);
    }
    if (id3) chunk_id3(t, b + id3, id3_len);
    int pcm_ok = (tag == 1 && (t->bits == 8 || t->bits == 16 || t->bits == 24 || t->bits == 32)) ||
                 (tag == 3 && (t->bits == 32 || t->bits == 64));
    if (!t->data_off || !pcm_ok || !pcm_params_ok(t->sample_rate, t->file_channels)) return 0;
    t->format = FMT_WAV;
    t->is_float = (tag == 3);
    t->unsigned8 = (t->bits == 8);
    t->sample_bytes = t->bits / 8;
    t->total_samples = (long)(data_len / ((size_t)t->sample_bytes * t->file_channels));
    return 1;
}

/* 80-bit IEEE extended float, the sample rate field of AIFF */
static double read_ext80(const uint8_t *p) {
    int e = ((p[0] & 0x7F) << 8) | p[1];
    uint64_t m = ((uint64_t)be32(p + 2) << 32) | be32(p + 6);
    double v = ldexp((double)m, e - 16383 - 63);
    return (p[0] & 0x80) ? -v : v;
}

int aiff_open(Track *t) {
    const uint8_t *b = t->buf;
    if (t->size < 12 || memcmp(b, "FORM", 4) || (memcmp(b + 8, "AIFF", 4) && memcmp(b + 8, "AIFC", 4))) return 0;
    int aifc = !memcmp(b + 8, "AIFC", 4), have_comm = 0;
    char comp[4] = { 'N', 'O', 'N', 'E' };
    long frames = 0;
    size_t pos = 12, data_len = 0, id3 = 0, id3_len = 0;
    while (pos + 8 <= t->size) {
        const uint8_t *c = b + pos;
        size_t body = pos + 8, len = be32(c + 4);
        if (len > t->size - body) len = t->size - body;
        if (!memcmp(c, "COMM", 4) && len >= 18) {
            t->file_channels = (int)be16(c + 8);
            frames = (long)be32(c + 10);
            t->bits = (int)be16(c + 14);
            double rate = read_ext80(c + 16);   /* checked before rounding: it can be anything, NaN too */
            t->sample_rate = (rate >= 1000.0 && rate <= 768000.0) ? (int)lround(rate) : 0;
            if (aifc && len >= 22) memcpy(comp, c + 26, 4);
            have_comm = 1;
        } else if (!memcmp(c, "SSND", 4) && len >= 8) {
            size_t skip = (size_t)8 + (size_t)be32(c + 8);
            t->data_off = body + (skip < len ? skip : len);
            data_len = len - (t->data_off - body);
        } else if (!memcmp(c, "ID3 ", 4) || !memcmp(c, "id3 ", 4)) {
            id3 = body;
            id3_len = len;
        } else if (!memcmp(c, "NAME", 4)) {
            text_utf8(c + 8, len, t->song, sizeof(t->song));
            utf8_copy(c + 8, len, t->tags.title, sizeof(t->tags.title));
        } else if (!memcmp(c, "AUTH", 4)) {
            text_utf8(c + 8, len, t->artist, sizeof(t->artist));
            utf8_copy(c + 8, len, t->tags.artist, sizeof(t->tags.artist));
        }
        pos = body + len + (len & 1);
    }
    if (id3) chunk_id3(t, b + id3, id3_len);
    if (!have_comm || !t->data_off || !pcm_params_ok(t->sample_rate, t->file_channels)) return 0;
    if (!memcmp(comp, "NONE", 4) || !memcmp(comp, "twos", 4)) t->big_endian = 1;
    else if (!memcmp(comp, "fl32", 4) || !memcmp(comp, "FL32", 4)) { t->big_endian = 1; t->is_float = 1; t->bits = 32; }
    else if (memcmp(comp, "sowt", 4)) return 0; /* sowt is little-endian PCM; others are compressed */
    if (t->bits < 1 || t->bits > 32) return 0;
    t->format = FMT_AIFF;
    t->sample_bytes = (t->bits + 7) / 8; /* samples are left-justified in whole bytes */
    t->total_samples = (long)(data_len / ((size_t)t->sample_bytes * t->file_channels));
    if (frames < t->total_samples) t->total_samples = frames;
    return 1;
}

/* One stored WAV / AIFF sample as a 24-bit value */
static int32_t pcm_fetch(const Track *t, const uint8_t *p) {
    int n = t->sample_bytes;
    if (t->is_float) {
        double v;
        if (n == 4) {
            uint32_t u = t->big_endian ? be32(p) : le32(p);
            float f;
            memcpy(&f, &u, 4);
            v = f;
        } else {
            uint64_t u = 0;
            for (int k = 0; k < 8; k++) u = (u << 8) | p[t->big_endian ? k : 7 - k];
            memcpy(&v, &u, 8);
        }
        if (!isfinite(v)) return 0;
        v *= 8388608.0;
        return (int32_t)(v > 8388607.0 ? 8388607.0 : v < -8388608.0 ? -8388608.0 : v);
    }
    /* Assemble the sample left-justified in 32 bits, most significant byte first */
    uint32_t u = 0;
    for (int k = 0; k < n; k++) u |= (uint32_t)p[t->big_endian ? k : n - 1 - k] << (24 - 8 * k);
    if (t->unsigned8) u ^= 0x80000000u;
    return (int32_t)u >> 8;
}

/* ---- FLAC: a bit reader over the whole file, MSB first ---- */
typedef struct { const uint8_t *buf; size_t len, pos; } FlacBits; /* pos in bits */

static uint64_t fl_peek(const FlacBits *b) {
    size_t i = b->pos >> 3;
    uint64_t v = 0;
    for (int k = 0; k < 8; k++) v = (v << 8) | (i + k < b->len ? b->buf[i + k] : 0);
    return v << (b->pos & 7); /* at least 57 valid bits */
}

static uint32_t fl_bits(FlacBits *b, int n) {
    if (n == 0) return 0;
    uint32_t v = (uint32_t)(fl_peek(b) >> (64 - n));
    b->pos += (size_t)n;
    return v;
}

static int32_t fl_sbits(FlacBits *b, int n) {
    if (n == 0) return 0;
    int64_t v = (int64_t)fl_peek(b) >> (64 - n);
    b->pos += (size_t)n;
    return (int32_t)v;
}

/* Count zero bits up to and including the next one */
static uint32_t fl_unary(FlacBits *b) {
    uint32_t zeros = 0;
    for (;;) {
        uint64_t v = fl_peek(b);
        if (v >> 7) {
            int z = __builtin_clzll(v);
            b->pos += (size_t)z + 1;
            return zeros + (uint32_t)z;
        }
        b->pos += 57;
        zeros += 57;
        if (b->pos > b->len * 8) return zeros;
    }
}

typedef struct { int block, rate, assign, channels, bits, hdr_len, variable; uint64_t number; } FlacFrame;

/* Parse and CRC-check a frame header at p (within rem bytes) */
static int flac_header(const uint8_t *p, size_t rem, const Track *t, FlacFrame *f) {
    static const int BLOCK[16] = { 0, 192, 576, 1152, 2304, 4608, 0, 0, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768 };
    static const int RATE[12] = { 0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };
    static const int SIZE[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };
    if (rem < 6 || p[0] != 0xFF || (p[1] & 0xFE) != 0xF8) return 0;
    int bs = p[2] >> 4, sr = p[2] & 15, ch = p[3] >> 4, ss = (p[3] >> 1) & 7;
    if (bs == 0 || sr == 15 || ch > 10 || ss == 3 || (p[3] & 1)) return 0;
    /* Frame or sample number, UTF-8 style: the lead byte's 1 bits count the bytes */
    int extra = 0;
    uint64_t v = p[4];
    if (v >= 0x80) {
        while (extra < 7 && (v & (0x40u >> extra))) extra++;
        if (extra == 0 || extra == 7) return 0;
        v &= 0x3Fu >> extra;
    }
    if ((size_t)(5 + extra) >= rem) return 0;
    for (int k = 0; k < extra; k++) {
        if ((p[5 + k] & 0xC0) != 0x80) return 0;
        v = (v << 6) | (p[5 + k] & 0x3F);
    }
    int i = 5 + extra;
    size_t tail = (size_t)(bs == 6 ? 1 : bs == 7 ? 2 : 0) + (size_t)(sr == 12 ? 1 : sr > 12 ? 2 : 0) + 1;
    if ((size_t)i + tail > rem) return 0;
    f->variable = p[1] & 1;
    f->number = v;
    if (bs == 6)      f->block = p[i++] + 1;
    else if (bs == 7) { f->block = (int)be16(p + i) + 1; i += 2; }
    else              f->block = BLOCK[bs];
    if (sr == 0)       f->rate = t->sample_rate;
    else if (sr < 12)  f->rate = RATE[sr];
    else if (sr == 12) f->rate = p[i++] * 1000;
    else { f->rate = (int)be16(p + i) * (sr == 14 ? 10 : 1); i += 2; }
    f->bits = ss ? SIZE[ss] : t->flac_bits;
    f->assign = ch;
    f->channels = (ch < 8) ? ch + 1 : 2;
    uint8_t crc = 0;
    for (int k = 0; k < i; k++) crc = g_crc8[crc ^ p[k]];
    if (crc != p[i]) return 0;
    f->hdr_len = i + 1;
    return 1;
}

/* Damaged streams can push predictions past 32 bits: wrap like two's complement
 * hardware instead of overflowing a signed int, which C leaves undefined */
static int32_t wrap32(int64_t v) {
    return (int32_t)(uint32_t)(uint64_t)v;
}

/* Rice-coded residual into out[order..n), partition by partition */
static int flac_residual(FlacBits *b, int order, int n, int32_t *out) {
    int method = (int)fl_bits(b, 2);
    if (method > 1) return 0;
    int pbits = method ? 5 : 4, escape = method ? 31 : 15;
    int porder = (int)fl_bits(b, 4), parts = 1 << porder, psize = n >> porder;
    if (psize < order || (porder && (n & (parts - 1)))) return 0;
    int i = order;
    for (int p = 0; p < parts; p++) {
        int k = (int)fl_bits(b, pbits), end = (p + 1) * psize;
        if (k == escape) {
            int raw = (int)fl_bits(b, 5);
            for (; i < end; i++) out[i] = fl_sbits(b, raw);
        } else {
            for (; i < end; i++) {
                uint32_t q = fl_unary(b); /* two statements: the reads must happen in this order */
                uint32_t u = (q << k) | fl_bits(b, k);
                out[i] = (int32_t)(u >> 1) ^ -(int32_t)(u & 1);
            }
        }
    }
    return 1;
}

static int flac_subframe(FlacBits *b, int bps, int n, int32_t *out) {
    if (fl_bits(b, 1)) return 0;
    int type = (int)fl_bits(b, 6), wasted = 0;
    if (fl_bits(b, 1)) wasted = (int)fl_unary(b) + 1;
    bps -= wasted;
    if (bps < 1 || bps > 32) return 0;
    if (type == 0) {
        int32_t v = fl_sbits(b, bps);
        for (int i = 0; i < n; i++) out[i] = v;
    } else if (type == 1) {
        for (int i = 0; i < n; i++) out[i] = fl_sbits(b, bps);
    } else if (type >= 8 && type <= 12) {
        /* Fixed polynomial predictors; the residual is restored in place */
        int order = type - 8;
        if (order > n) return 0;
        for (int i = 0; i < order; i++) out[i] = fl_sbits(b, bps);
        if (!flac_residual(b, order, n, out)) return 0;
        for (int i = order; i < n; i++) {
            switch (order) {
            case 1: out[i] = wrap32((int64_t)out[i] + out[i - 1]); break;
            case 2: out[i] = wrap32((int64_t)out[i] + 2LL * out[i - 1] - out[i - 2]); break;
            case 3: out[i] = wrap32((int64_t)out[i] + 3LL * out[i - 1] - 3LL * out[i - 2] + out[i - 3]); break;
            case 4: out[i] = wrap32((int64_t)out[i] + 4LL * out[i - 1] - 6LL * out[i - 2] + 4LL * out[i - 3] - out[i - 4]); break;
            }
        }
    } else if (type >= 32) {
        int order = type - 31;
        if (order > n) return 0;
        for (int i = 0; i < order; i++) out[i] = fl_sbits(b, bps);
        int precision = (int)fl_bits(b, 4) + 1, shift = fl_sbits(b, 5);
        if (precision == 16 || shift < 0) return 0;
        int32_t coef[32];
        for (int j = 0; j < order; j++) coef[j] = fl_sbits(b, precision);
        if (!flac_residual(b, order, n, out)) return 0;
        for (int i = order; i < n; i++) {
            int64_t sum = 0;
            for (int j = 0; j < order; j++) sum += (int64_t)coef[j] * out[i - 1 - j];
            out[i] = wrap32(out[i] + (sum >> shift));
        }
    } else {
        return 0;
    }
    if (wasted)
        for (int i = 0; i < n; i++) out[i] = (int32_t)((uint32_t)out[i] << wasted);
    return 1;
}

/* Clamp a double sample to 24-bit signed PCM */
static int32_t clamp24d(double v) {
    if (!isfinite(v)) return 0;
    if (v >= 8388607.0) return 8388607;
    if (v <= -8388608.0) return -8388608;
    return (int32_t)lrint(v);
}

/* ITU-R BS.775 stereo downmix for SMPTE channel order (FL, FR, FC, LFE, BL/SL, BR/SR, ...) */
static void downmix_smpte(const int32_t *in, int nch, int32_t out[2]) {
    double l = (double)in[0], r = (double)in[1], norm = 1.0;
    if (nch >= 3) {
        double c = (double)in[2] * 0.70710678;
        l += c; r += c; norm += 0.70710678;
    }
    if (nch >= 6) {
        l += (double)in[4] * 0.70710678;
        r += (double)in[5] * 0.70710678;
        norm += 0.70710678;
        if (nch >= 8) {
            l += (double)in[6] * 0.70710678;
            r += (double)in[7] * 0.70710678;
            norm += 0.70710678;
        }
    } else if (nch == 5) {
        l += (double)in[3] * 0.70710678;
        r += (double)in[4] * 0.70710678;
        norm += 0.70710678;
    }
    out[0] = clamp24d(l / norm);
    out[1] = clamp24d(r / norm);
}

/* Scale to 24 bits; a damaged frame can decode out of range, so clamp first */
static int32_t flac_clamp_scale(int32_t v, int32_t hi, int32_t scale) {
    return (v > hi ? hi : v < -hi - 1 ? -hi - 1 : v) * scale;
}

/* Decode index entry fi into t->cache */
static int flac_decode(Track *t, int fi) {
    if (t->cached_frame == fi) return 1;
    FlacFrame f;
    size_t off = t->seek[fi].offset;
    if (!flac_header(t->buf + off, t->size - off, t, &f) || f.channels != t->file_channels || f.bits > 24) return 0;
    int n = f.block;
    FlacBits b = { t->buf, t->size, (off + (size_t)f.hdr_len) * 8 };
    for (int c = 0; c < f.channels; c++) {
        /* The side channel of a stereo pair needs one more bit */
        int side = (f.assign == 8 && c == 1) || (f.assign == 9 && c == 0) || (f.assign == 10 && c == 1);
        if (!flac_subframe(&b, f.bits + side, n, t->work + (size_t)c * n)) return 0;
    }
    int32_t *l = t->work, *r = t->work + n;
    for (int i = 0; f.assign >= 8 && i < n; i++) {
        if (f.assign == 8)      r[i] = wrap32((int64_t)l[i] - r[i]);
        else if (f.assign == 9) l[i] = wrap32((int64_t)l[i] + r[i]);
        else {
            int64_t mid = (int64_t)l[i] * 2 + (r[i] & 1), side = r[i];
            l[i] = wrap32((mid + side) >> 1);
            r[i] = wrap32((mid - side) >> 1);
        }
    }
    int32_t scale = 1 << (24 - f.bits), hi = (1 << (f.bits - 1)) - 1;
    if (t->file_channels <= 2) {
        for (int i = 0; i < n; i++)
            for (int c = 0; c < t->channels; c++)
                t->cache[i * t->channels + c] = flac_clamp_scale(t->work[(size_t)c * n + i], hi, scale);
    } else {
        for (int i = 0; i < n; i++) {
            int32_t tmp[8];
            int mc = t->file_channels < 8 ? t->file_channels : 8;
            for (int c = 0; c < mc; c++) tmp[c] = flac_clamp_scale(t->work[(size_t)c * n + i], hi, scale);
            downmix_smpte(tmp, mc, &t->cache[i * 2]);
        }
    }
    t->cached_frame = fi;
    t->cached_len = n;
    return 1;
}

static void flac_picture(Track *t, const uint8_t *d, size_t len);

/* Base64 text into bytes (out has room for len * 3 / 4); the count, or 0 */
static size_t base64_decode(const uint8_t *in, size_t len, uint8_t *out) {
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        int c = in[i], v = (c >= 'A' && c <= 'Z') ? c - 'A' : (c >= 'a' && c <= 'z') ? c - 'a' + 26 :
                           (c >= '0' && c <= '9') ? c - '0' + 52 : (c == '+') ? 62 : (c == '/') ? 63 : -1;
        if (c == '=') break;
        if (v < 0) continue;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    return n;
}

/* If comment c is key ("NAME=") with a number, or a number and a total ("3/12"), take them */
static void comment_number(const uint8_t *c, size_t len, const char *key, int *no, int *total) {
    size_t kl = strlen(key);
    if (len <= kl || strncasecmp((const char *)c, key, kl)) return;
    char num[16];
    text_utf8(c + kl, len - kl, num, sizeof(num));
    tag_number(num, no, total);
}

void flac_comments(Track *t, const uint8_t *d, size_t len) {
    int unused = 0, genres = 0;
    if (len < 8) return;
    size_t p = (size_t)4 + (size_t)le32(d);
    if (p + 4 > len) return;
    uint32_t count = le32(d + p);
    p += 4;
    for (uint32_t k = 0; k < count && p + 4 <= len; k++) {
        size_t cl = le32(d + p);
        p += 4;
        if (cl > len - p) break;
        const char *c = (const char *)d + p;
        if (cl > 6 && !strncasecmp(c, "TITLE=", 6))  text_utf8(d + p + 6, cl - 6, t->song, sizeof(t->song));
        if (cl > 7 && !strncasecmp(c, "ARTIST=", 7)) text_utf8(d + p + 7, cl - 7, t->artist, sizeof(t->artist));
        if (cl > 6 && !strncasecmp(c, "TITLE=", 6))  utf8_copy(d + p + 6, cl - 6, t->tags.title, sizeof(t->tags.title));
        if (cl > 7 && !strncasecmp(c, "ARTIST=", 7)) utf8_copy(d + p + 7, cl - 7, t->tags.artist, sizeof(t->tags.artist));
        if (cl > 6 && !strncasecmp(c, "ALBUM=", 6))  utf8_copy(d + p + 6, cl - 6, t->tags.album, sizeof(t->tags.album));
        size_t aa = (cl > 12 && !strncasecmp(c, "ALBUMARTIST=", 12)) ? 12 : (cl > 13 && !strncasecmp(c, "ALBUM ARTIST=", 13)) ? 13 : 0;
        if (aa) utf8_copy(d + p + aa, cl - aa, t->tags.album_artist, sizeof(t->tags.album_artist));
        if (cl > 5 && (!strncasecmp(c, "DATE=", 5) || !strncasecmp(c, "YEAR=", 5)) && !t->tags.year[0])
            text_utf8(d + p + 5, cl - 5, t->tags.year, sizeof(t->tags.year));
        if (cl > 6 && !strncasecmp(c, "GENRE=", 6)) {
            char genre[sizeof(t->tags.genre)];
            utf8_copy(d + p + 6, cl - 6, genre, sizeof(genre));
            if (genres++ == 0) t->tags.genre[0] = '\0';   /* not added to another tag's */
            genre_add(t->tags.genre, sizeof(t->tags.genre), genre);
        }
        comment_number(d + p, cl, "TRACKNUMBER=", &t->tags.track_no, &t->tags.track_total);
        comment_number(d + p, cl, "TRACKTOTAL=", &t->tags.track_total, &unused);
        comment_number(d + p, cl, "TOTALTRACKS=", &t->tags.track_total, &unused);
        comment_number(d + p, cl, "DISCNUMBER=", &t->tags.disc_no, &t->tags.disc_total);
        comment_number(d + p, cl, "DISCTOTAL=", &t->tags.disc_total, &unused);
        comment_number(d + p, cl, "TOTALDISCS=", &t->tags.disc_total, &unused);
        if (cl > 22 && c[21] == '=') {
            char num[32];
            text_utf8(d + p + 22, cl - 22, num, sizeof(num));
            tag_replay_gain(&t->tags, c, 21, num);
        }
        /* RFC 7845 Ogg Opus ReplayGain tags: Q7.8 dB relative to -23 LUFS (+5 dB -> ReplayGain -18 LUFS) */
        if (cl > 16 && (!strncasecmp(c, "R128_TRACK_GAIN=", 16) || !strncasecmp(c, "R128_ALBUM_GAIN=", 16))) {
            char num[32], *endp = NULL;
            text_utf8(d + p + 16, cl - 16, num, sizeof(num));
            long q78 = strtol(num, &endp, 10);
            if (endp != num && q78 >= -32768 && q78 <= 32767) {
                float db = (float)q78 / 256.0f + 5.0f;
                if (!strncasecmp(c, "R128_TRACK_GAIN=", 16) && !t->tags.has_replay_gain) {
                    t->tags.replay_gain = db;
                    t->tags.has_replay_gain = 1;
                } else if (!strncasecmp(c, "R128_ALBUM_GAIN=", 16) && !t->tags.has_album_gain) {
                    t->tags.album_gain = db;
                    t->tags.has_album_gain = 1;
                }
            }
        }
        /* Lyrics, synced (LRC) or not; synced ones win */
        size_t key = (cl > 7 && !strncasecmp(c, "LYRICS=", 7)) ? 7 : (cl > 15 && !strncasecmp(c, "UNSYNCEDLYRICS=", 15)) ? 15 : 0;
        if (!t->probe_only && key && (!t->lyrics || (!lyrics_looks_synced(t->lyrics, strlen(t->lyrics)) && lyrics_looks_synced(c + key, cl - key)))) {
            char *text = (char *)malloc(cl - key + 1);
            if (text) {
                utf8_copy(d + p + key, cl - key, text, cl - key + 1);
                free(t->lyrics);
                t->lyrics = text;
            }
        }
        /* Ogg keeps its cover here: a FLAC picture block in base64.
         * Keep decoding until a front cover is found, replacing any earlier non-front picture. */
        if (!t->probe_only && cl > 23 && !strncasecmp(c, "METADATA_BLOCK_PICTURE=", 23) && !t->tags.art_front) {
            uint8_t *pic = (uint8_t *)malloc((cl - 23) * 3 / 4 + 16);
            if (pic) {
                const uint8_t *prev = t->tags.art;
                flac_picture(t, pic, base64_decode(d + p + 23, cl - 23, pic));
                if (t->tags.art != prev) { free(t->art_buf); t->art_buf = pic; }
                else free(pic);
            }
        }
        p += cl;
    }
}

/* A FLAC PICTURE block: type, MIME, description, four sizes, then the image.
 * A front cover wins over any other picture. */
static void flac_picture(Track *t, const uint8_t *d, size_t len) {
    if (len < 32) return;
    uint32_t type = be32(d);
    size_t p = 4, n = be32(d + p);
    if (n > len - p - 4) return;
    p += 4 + n;
    if (p + 4 > len) return;
    n = be32(d + p);
    if (n > len - p - 4) return;
    p += 4 + n;
    if (p + 20 > len) return;
    n = be32(d + p + 16);
    p += 20;
    if (n == 0 || n > len - p || (t->tags.art && (t->tags.art_front || type != 3))) return;
    t->tags.art = d + p;
    t->tags.art_len = n;
    t->tags.art_front = (type == 3);
}

static int flac_open(Track *t) {
    const uint8_t *b = t->buf;
    size_t pos = 0;
    if (t->size > 10 && !memcmp(b, "ID3", 3)) pos = 10 + id3_size(b + 6, 1) + ((b[5] & 0x10) ? 10 : 0);
    if (pos + 8 > t->size || memcmp(b + pos, "fLaC", 4)) return 0;
    pos += 4;
    int have_info = 0, last = 0, min_block = 0, max_block = 0;
    while (!last && pos + 4 <= t->size) {
        const uint8_t *m = b + pos;
        size_t len = be24(m + 1);
        last = m[0] >> 7;
        if (len > t->size - pos - 4) return 0;
        if ((m[0] & 0x7F) == 0 && len >= 34) {
            const uint8_t *d = m + 4;
            min_block = (int)be16(d);
            max_block = (int)be16(d + 2);
            t->sample_rate = (int)(be24(d + 10) >> 4);
            t->file_channels = ((d[12] >> 1) & 7) + 1;
            t->flac_bits = (((d[12] & 1) << 4) | (d[13] >> 4)) + 1;
            have_info = 1;
        } else if ((m[0] & 0x7F) == 4) {
            flac_comments(t, m + 4, len);
        } else if ((m[0] & 0x7F) == 6) {
            flac_picture(t, m + 4, len);
        }
        pos += 4 + len;
    }
    if (!have_info || t->flac_bits < 4 || t->flac_bits > 24 || t->sample_rate < 1000) return 0;

    /* Seek index: scan for frame headers whose number continues the stream, so a
     * sync pattern inside compressed data cannot pass for a frame. After 1 MB with
     * no match (a damaged stream) the next header that checks out is accepted. */
    size_t cap = 1024, last_hit = pos;
    uint64_t expect = 0;
    int fixed_block = (min_block > 0 && min_block == max_block) ? min_block : 0;
    t->seek = (FlacSeek *)malloc(cap * sizeof(FlacSeek));
    if (!t->seek) return 0;
    while (pos + 6 <= t->size) {
        const uint8_t *p = memchr(b + pos, 0xFF, t->size - pos);
        if (!p) break;
        pos = (size_t)(p - b);
        FlacFrame f;
        if (!flac_header(p, t->size - pos, t, &f) || f.channels != t->file_channels) { pos++; continue; }
        int fb = fixed_block ? fixed_block : (f.block > 0 ? f.block : max_block);
        uint64_t first = f.variable ? f.number : f.number * (uint64_t)fb;
        if (first != expect && pos - last_hit < (1u << 20)) { pos++; continue; }
        if (!f.variable && !fixed_block && f.block > 0) fixed_block = f.block;
        if ((size_t)t->flac_frames == cap) {
            FlacSeek *grown = (FlacSeek *)realloc(t->seek, (cap *= 2) * sizeof(FlacSeek));
            if (!grown) return 0;
            t->seek = grown;
        }
        t->seek[t->flac_frames].offset = pos;
        t->seek[t->flac_frames++].first = first;
        if (f.block > max_block) max_block = f.block;
        expect = first + (uint64_t)f.block;
        last_hit = pos;
        pos += (size_t)f.hdr_len;
    }
    if (t->flac_frames == 0) return 0;
    t->format = FMT_FLAC;
    t->bits = t->flac_bits;
    t->total_samples = (long)expect;
    t->cached_frame = -1;
    t->work = (int32_t *)malloc(sizeof(int32_t) * 65536 * (size_t)t->file_channels);
    t->cache = (int32_t *)malloc(sizeof(int32_t) * 65536 * 2);
    return t->work && t->cache;
}

static int flac_block(Track *t, long first, int n, int32_t *out) {
    int got = 0, ch = t->channels;
    while (got < n) {
        uint64_t s = (uint64_t)(first + got);
        int lo = 0, hi = t->flac_frames - 1; /* last frame starting at or before s */
        if (t->cached_frame >= 0 && t->seek[t->cached_frame].first <= s) lo = t->cached_frame;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            if (t->seek[mid].first <= s) lo = mid; else hi = mid - 1;
        }
        if (!flac_decode(t, lo)) break;
        long off = (long)(s - t->seek[lo].first);
        if (off >= t->cached_len) break;
        int take = t->cached_len - (int)off;
        if (take > n - got) take = n - got;
        memcpy(out + (size_t)got * ch, t->cache + (size_t)off * ch, sizeof(int32_t) * (size_t)take * ch);
        got += take;
    }
    memset(out + (size_t)got * ch, 0, sizeof(int32_t) * (size_t)(n - got) * ch);
    return got;
}

/* Block idx of a WAV / AIFF / FLAC track; returns the samples per channel in it */
/* Ogg Vorbis: the decoder does the work; the comment header gives the tags */
static int ogg_open(Track *t) {
    int rate = 0, channels = 0;
    long total = 0;
    const uint8_t *comments = NULL;
    size_t comments_len = 0;
    t->vorbis = vorbis_open(t->buf, t->size, &rate, &channels, &total, &comments, &comments_len);
    if (!t->vorbis) return 0;
    t->format = FMT_OGG;
    t->sample_rate = rate;
    t->file_channels = channels;
    t->bits = 24;
    t->total_samples = total;
    if (comments) flac_comments(t, comments, comments_len);
    return 1;
}

/* Ogg Opus: always 48 kHz; OpusTags shares the Vorbis comment format */
static int opus_open_track(Track *t) {
    int rate = 0, channels = 0;
    long total = 0;
    const uint8_t *comments = NULL;
    size_t comments_len = 0;
    t->opus = opus_open(t->buf, t->size, &rate, &channels, &total, &comments, &comments_len);
    if (!t->opus) return 0;
    t->format = FMT_OPUS;
    t->sample_rate = rate;
    t->file_channels = channels;
    t->bits = 24;
    t->total_samples = total;
    if (comments) flac_comments(t, comments, comments_len);
    return 1;
}

/* ---- M4A: packets of ALAC or AAC in an MP4 file ---- */

/* What the packets are, when the file is opened */
typedef struct { int rate, channels, bits, frame, he; } M4aKind;

/* The decoder, and room for a packet: of ALAC all channels, and the two that are played */
static int m4a_decoder(Track *t, M4aKind *is) {
    const Mp4 *m = t->mp4;
    memset(is, 0, sizeof(*is));
    if (m->codec == MP4_AAC) {
        t->aac = aac_open(m->config, m->config_len, &is->rate, &is->channels, &is->he);
        if (!t->aac) return 0;
        is->bits = 24;
        is->frame = AAC_FRAME;
    } else {
        t->alac = alac_open(m->config, m->config_len);
        if (!t->alac) return 0;
        is->rate = t->alac->rate;
        is->channels = t->alac->channels;
        is->bits = t->alac->bits;
        is->frame = t->alac->frame;
        t->work = (int32_t *)malloc(sizeof(int32_t) * (size_t)is->frame * (size_t)is->channels);
        if (!t->work) return 0;
    }
    t->cached_frame = -1;
    t->cache = (int32_t *)malloc(sizeof(int32_t) * (size_t)is->frame * 2);
    return t->cache != NULL;
}

static int m4a_open(Track *t) {
    M4aKind is;
    t->mp4 = mp4_open(t->buf, t->size);
    if (!t->mp4 || !m4a_decoder(t, &is)) return 0;
    Mp4 *m = t->mp4;
    t->format = FMT_M4A;
    t->sample_rate = is.rate;
    t->file_channels = is.channels;
    t->bits = is.bits;
    if (t->alac) snprintf(t->kind, sizeof(t->kind), "ALAC %d-BIT", is.bits);
    else         snprintf(t->kind, sizeof(t->kind), is.he ? "HE-AAC (CORE)" : "AAC LC");
    mp4_in_samples(m, is.rate, is.frame);
    if (m->len == 0 || m->len > (uint64_t)INT_MAX * 1152) return 0;
    t->total_samples = (long)m->len;
    double bytes = 0.0;   /* of sound: the cover can be bigger than a short song */
    for (int i = 0; i < m->n; i++) bytes += m->packets[i].len;
    t->kbps = (int)(bytes * 8.0 * t->sample_rate / (double)m->total / 1000.0 + 0.5);
    mp4_tags(m, &t->tags, &t->lyrics);
    return 1;
}

/* Decode packet k into t->cache. A damaged one is silence as long as it was, so what
 * comes after it stays in its place. AAC's overlap: the one before has to come first. */
static void m4a_decode(Track *t, int k) {
    if (t->cached_frame == k) return;
    const Mp4 *m = t->mp4;
    const Mp4Packet *p = &m->packets[k];
    int nch = t->file_channels, lasts = (int)((k + 1 < m->n ? p[1].first : m->total) - p->first), n;
    if (t->aac) {   /* straight into the cache: it mixes down by itself */
        if (k == 0 || t->cached_frame != k - 1) aac_reset(t->aac);
        if (k > 0 && t->cached_frame != k - 1) aac_decode(t->aac, t->buf + p[-1].offset, p[-1].len, t->cache);
        n = aac_decode(t->aac, t->buf + p->offset, p->len, t->cache);
        if (n > lasts) n = lasts;
    } else {
        n = alac_decode(t->alac, t->buf + p->offset, p->len, t->work);
        if (n > lasts) n = lasts;
        if (nch <= 2) memcpy(t->cache, t->work, sizeof(int32_t) * (size_t)n * (size_t)nch);
        for (int i = 0; i < n && nch > 2; i++) downmix_smpte(t->work + (size_t)i * nch, nch, t->cache + (size_t)i * 2);
    }
    memset(t->cache + (size_t)n * t->channels, 0, sizeof(int32_t) * (size_t)(lasts - n) * t->channels);
    t->cached_frame = k;
    t->cached_len = lasts;
}

static int m4a_block(Track *t, long first, int n, int32_t *out) {
    int got = 0, ch = t->channels;
    while (got < n) {
        uint64_t at = t->mp4->start + (uint64_t)(first + got);
        int k = mp4_find(t->mp4, at, t->cached_frame);
        m4a_decode(t, k);
        int off = (int)(at - t->mp4->packets[k].first), take = t->cached_len - off;
        if (take <= 0) break;
        if (take > n - got) take = n - got;
        memcpy(out + (size_t)got * ch, t->cache + (size_t)off * ch, sizeof(int32_t) * (size_t)take * ch);
        got += take;
    }
    return got;
}

static int pcm_block(Track *t, int idx, int32_t out[1152 * 2]) {
    long left = t->total_samples - (long)idx * 1152, first = t->base + (long)idx * 1152;
    if (left <= 0) return 0;
    int n = (left > 1152) ? 1152 : (int)left;
    if (t->format == FMT_FLAC) return flac_block(t, first, n, out);
    if (t->format == FMT_OGG) return vorbis_read(t->vorbis, first, n, out);
    if (t->format == FMT_OPUS) return opus_read(t->opus, first, n, out);
    if (t->format == FMT_M4A) return m4a_block(t, first, n, out);
    size_t stride = (size_t)t->sample_bytes * t->file_channels;
    const uint8_t *p = t->buf + t->data_off + (size_t)first * stride;
    if (t->file_channels <= 2) {
        for (int i = 0; i < n; i++, p += stride)
            for (int c = 0; c < t->channels; c++) out[i * t->channels + c] = pcm_fetch(t, p + (size_t)c * t->sample_bytes);
    } else {
        int mc = t->file_channels < 8 ? t->file_channels : 8;
        for (int i = 0; i < n; i++, p += stride) {
            int32_t tmp[8];
            for (int c = 0; c < mc; c++) tmp[c] = pcm_fetch(t, p + (size_t)c * t->sample_bytes);
            downmix_smpte(tmp, mc, &out[i * 2]);
        }
    }
    return n;
}

/* Every decoder of this kind lags its encoder by this many samples */
#define MP3_DECODER_DELAY 529

/* A Xing/Info/VBRI frame carries encoder metadata, not audio. When it also holds
 * a LAME tag, *delay and *padding get the samples the encoder added at each end
 * (otherwise they are left alone). */
static int is_info_frame(const uint8_t *frame, const Mp3FrameHeader *hdr, int *delay, int *padding) {
    if (hdr->frame_size < 4 + hdr->side_info_size + 8) return 0;
    /* Encoders disagree on whether the tag sits after the CRC word, so try both */
    for (int crc = 0; crc <= hdr->crc_protected * 2; crc += 2) {
        size_t tag_off = 4 + (size_t)crc + (size_t)hdr->side_info_size;
        if (tag_off + 8 > (size_t)hdr->frame_size) continue;
        const uint8_t *p = frame + tag_off;
        if (!memcmp(p, "Xing", 4) || !memcmp(p, "Info", 4)) {
            uint32_t flags = be32(p + 4);
            size_t off = 8 + ((flags & 1) ? 4 : 0) + ((flags & 2) ? 4 : 0) + ((flags & 4) ? 100 : 0) + ((flags & 8) ? 4 : 0);
            const uint8_t *e = p + off, *end = frame + hdr->frame_size;
            if (e + 24 <= end && (!memcmp(e, "LAME", 4) || !memcmp(e, "Lavf", 4) || !memcmp(e, "Lavc", 4) || !memcmp(e, "L3.9", 4) ||
                                   !memcmp(e, "MP3Player", 9))) {   /* this player's own encoder */
                *delay = (e[21] << 4) | (e[22] >> 4);
                *padding = ((e[22] & 0x0F) << 8) | e[23];
            }
            return 1;
        }
    }
    return hdr->frame_size >= 40 && !memcmp(frame + 36, "VBRI", 4);
}

/* Index all MPEG-1 Layer III frames */
static int mp3_open(Track *t) {
    const uint8_t *buf = t->buf;
    size_t file_size = t->size;
    if (file_size < 128) return 0;
    size_t offset = parse_id3v2(buf, file_size, t->artist, sizeof(t->artist), t->song, sizeof(t->song), &t->tags);
    if (parse_id3v1(buf, file_size, t->artist, sizeof(t->artist), t->song, sizeof(t->song), &t->tags)) file_size -= 128;
    size_t cap = file_size / 96 + 16;
    size_t *offs = (size_t *)malloc(sizeof(size_t) * cap);
    if (!offs) return 0;
    int count = 0, in_sync = 0, delay = -1, padding = -1;
    double audio_bytes = 0.0;
    Mp3FrameHeader first = { 0 };
    while (offset + 4 <= file_size) {
        Mp3FrameHeader hdr, next;
        if (!parse_frame_header(&buf[offset], &hdr) || offset + hdr.frame_size > file_size ||
            (count > 0 && (hdr.sample_rate != first.sample_rate || hdr.channels != first.channels || hdr.lsf != first.lsf))) {
            offset++;
            in_sync = 0;
            continue;
        }
        /* While searching for sync, demand that the following frame lines up too */
        size_t next_off = offset + (size_t)hdr.frame_size;
        if (!in_sync && next_off + 4 <= file_size &&
            (!parse_frame_header(&buf[next_off], &next) || next.sample_rate != hdr.sample_rate)) {
            offset++;
            continue;
        }
        in_sync = 1;
        if (count == 0 && is_info_frame(&buf[offset], &hdr, &delay, &padding)) {
            offset = next_off;
            continue;
        }
        if (count == 0) first = hdr;
        if ((size_t)count == cap) {
            size_t new_cap = cap * 2;
            size_t *grown = (size_t *)realloc(offs, sizeof(size_t) * new_cap);
            if (!grown) { free(offs); return 0; }
            offs = grown;
            cap = new_cap;
        }
        audio_bytes += hdr.frame_size;
        offs[count++] = offset;
        offset = next_off;
    }
    if (count == 0) { free(offs); return 0; }
    free(t->lyrics);   /* from a reader that gave up on the file */
    t->lyrics = id3_lyrics(&t->tags, first.sample_rate);
    /* MPEG-2 frames hold half as many samples: a block is two of them */
    int per_frame = first.lsf ? 576 : 1152;
    t->format = FMT_MP3;
    t->offsets = offs;
    t->mp3_frames = count;
    t->total_frames = first.lsf ? (count + 1) / 2 : count;
    t->first_hdr = first;
    t->sample_rate = first.sample_rate;
    t->file_channels = first.channels;
    t->bits = 16;
    /* The average, so a variable bitrate file is not described by its first frame */
    t->kbps = (int)(audio_bytes * 8.0 * first.sample_rate / ((double)count * per_frame) / 1000.0 + 0.5);
    t->total_samples = (long)count * per_frame;
    /* Cut what the encoder added, so tracks join without a gap. Padding shorter
     * than the decoder's delay leaves that much at the end uncut. */
    if (delay >= 0) {
        long start = (long)delay + MP3_DECODER_DELAY;
        long end = (padding > MP3_DECODER_DELAY) ? (long)padding - MP3_DECODER_DELAY : 0;
        if (start + end < t->total_samples) {
            t->skip_start = start;
            t->total_samples -= start + end;
        }
    }
    return 1;
}

void track_free(Track *t) {
    vorbis_close(t->vorbis);
    opus_close(t->opus);
    alac_close(t->alac);
    aac_close(t->aac);
    free(t->work);
    free(t->cache);
    if (!t->shares || --*t->shares == 0) {
        tags_free(&t->tags);
        free(t->art_buf);
        free(t->lyrics);
        if (t->mapped) filemap_close(t->buf);
        else           free(t->buf);
        free(t->offsets);
        free(t->seek);
        mp4_close(t->mp4);
        free(t->shares);
    }
    memset(t, 0, sizeof(*t));
}

int track_cut(const Track *t) {
    return t->mapped && filemap_cut(t->buf);
}

/* out becomes the same file as src, whole, without reading it again: the file and
 * its indexes are shared (and freed with the last track holding them), only what
 * decoding changes is out's own. For a CUE sheet's next track, from the one that
 * plays. Not to be called while src is being decoded on another thread. */
int track_share(Track *src, Track *out) {
    if (!src->buf) return 0;
    if (!src->shares) {
        src->shares = (int *)malloc(sizeof(int));
        if (!src->shares) return 0;
        *src->shares = 1;
    }
    Track t = *src;
    t.work = t.cache = NULL;
    t.vorbis = NULL;
    t.opus = NULL;
    t.alac = NULL;
    t.aac = NULL;
    t.cached_frame = -1;
    t.cached_len = 0;
    if (t.format == FMT_FLAC) {
        t.work = (int32_t *)malloc(sizeof(int32_t) * 65536 * (size_t)t.file_channels);
        t.cache = (int32_t *)malloc(sizeof(int32_t) * 65536 * 2);
        if (!t.work || !t.cache) { free(t.work); free(t.cache); return 0; }
    } else if (t.format == FMT_OGG) {
        int rate, channels;
        long total;
        const uint8_t *comments;
        size_t comments_len;
        t.vorbis = vorbis_open(t.buf, t.size, &rate, &channels, &total, &comments, &comments_len);
        if (!t.vorbis) return 0;
    } else if (t.format == FMT_OPUS) {
        int rate, channels;
        long total;
        const uint8_t *comments;
        size_t comments_len;
        t.opus = opus_open(t.buf, t.size, &rate, &channels, &total, &comments, &comments_len);
        if (!t.opus) return 0;
    } else if (t.format == FMT_M4A) {
        M4aKind is;
        if (!m4a_decoder(&t, &is)) { alac_close(t.alac); aac_close(t.aac); free(t.work); free(t.cache); return 0; }
    }
    (*src->shares)++;
    t.base = 0;
    t.skip_start = t.whole_skip;
    t.total_samples = t.whole_samples;
    t.total_frames = t.whole_frames;
    t.range[0] = t.range[1] = 0;
    track_free(out);
    *out = t;
    return 1;
}

static int track_init(const char *path, uint8_t *buf, size_t size, int mapped, Track *out) {
    if (size < 16) {
        if (mapped) filemap_close(buf);
        else        free(buf);
        return 0;
    }
    Track t;
    memset(&t, 0, sizeof(t));
    t.size = size;
    t.buf = buf;
    t.mapped = mapped;
    snprintf(t.path, sizeof(t.path), "%s", path);

    /* An MP4 that does not play is not for the others to try: the MP3 reader would find
     * something like frames in it, and play noise */
    int ok = mp4_is(buf, size) ? m4a_open(&t) :
             wav_open(&t) || aiff_open(&t) || flac_open(&t) || ogg_open(&t) || opus_open_track(&t) || mp3_open(&t);
    if (!ok || t.total_samples <= 0 || track_cut(&t)) {
        track_free(&t);
        return 0;
    }
    /* More than two channels: keep the front left / right pair */
    t.channels = (t.file_channels > 1) ? 2 : 1;
    if (t.format != FMT_MP3) {
        t.total_frames = (int)((t.total_samples + 1151) / 1152);
        if (t.format == FMT_FLAC || t.format == FMT_OGG || t.format == FMT_OPUS)
            t.kbps = (int)(t.size * 8.0 * t.sample_rate / t.total_samples / 1000.0);
        else if (t.format != FMT_M4A)
            t.kbps = t.sample_rate * t.file_channels * t.bits / 1000;
        /* The stream description the GUI shows until the first block plays */
        t.first_hdr.valid = 1;
        t.first_hdr.sample_rate = t.sample_rate;
        t.first_hdr.channels = t.channels;
        t.first_hdr.channel_mode = (t.channels == 1) ? 3 : 0;
        t.first_hdr.bitrate = t.kbps * 1000;
        if (t.format == FMT_OGG) snprintf(t.kind, sizeof(t.kind), "OGG VORBIS");
        else if (t.format == FMT_OPUS) snprintf(t.kind, sizeof(t.kind), "OPUS");
        else if (t.format == FMT_M4A) { }   /* m4a_open() knows */
        else if (t.is_float) snprintf(t.kind, sizeof(t.kind), "%s FLOAT", FMT_NAME[t.format]);
        else            snprintf(t.kind, sizeof(t.kind), "%s %d-BIT", FMT_NAME[t.format], t.bits);
    } else {
        snprintf(t.kind, sizeof(t.kind), "%s L3", !t.first_hdr.lsf ? "MPEG-1" : t.first_hdr.version == 2 ? "MPEG-2" : "MPEG-2.5");
    }

    /* Header text, in UTF-8: the tags, or the file name without its extension */
    const char *song = t.tags.title[0] ? t.tags.title : t.song, *artist = t.tags.artist[0] ? t.tags.artist : t.artist;
    if (song[0]) {
        char both[sizeof(t.tags.title) + sizeof(t.tags.artist) + 4];
        snprintf(both, sizeof(both), "%s%s%s", artist, artist[0] ? " - " : "", song);
        utf8_line((const uint8_t *)both, strlen(both), t.title, sizeof(t.title));
    } else {
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        const char *dot = strrchr(name, '.');
        size_t len = strlen(name);
        if (dot && dot != name && strlen(dot) <= 5) len = (size_t)(dot - name);
        utf8_line((const uint8_t *)name, len, t.title, sizeof(t.title));
    }
    if (t.tags.has_replay_gain) {
        t.replay_gain = t.tags.replay_gain;
        t.has_replay_gain = 1;
    }
    t.whole_samples = t.total_samples;
    t.whole_skip = t.skip_start;
    t.whole_frames = t.total_frames;
    track_free(out);
    *out = t;
    return 1;
}

/* Load any supported file via read-only mmap (falling back to heap read); out is replaced only on success */
int load_track(const char *path, Track *out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 16) { close(fd); return 0; }
    size_t fsize = (size_t)st.st_size;
    if (S_ISREG(st.st_mode)) {
        uint8_t *map = filemap_open(fd, fsize);
        if (map) {
            close(fd);
            madvise(map, fsize, MADV_SEQUENTIAL);
            return track_init(path, map, fsize, 1, out);
        }
    }
    uint8_t *buf = (uint8_t *)malloc(fsize + 16);
    if (!buf) { close(fd); return 0; }
    size_t got = 0;
    while (got < fsize) {
        ssize_t r = read(fd, buf + got, fsize - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); free(buf); return 0; }
        got += (size_t)r;
    }
    close(fd);
    memset(buf + fsize, 0, 16);
    return track_init(path, buf, fsize, 0, out);
}

int track_from_memory(const char *path, uint8_t *buf, size_t size, Track *out) {
    if (size < 16) { free(buf); return 0; }
    memset(buf + size, 0, 16);
    return track_init(path, buf, size, 0, out);
}

static int decode_track_frame(Mp3Decoder *dec, const Track *trk, int idx, Mp3FrameHeader *hdr) {
    idx += (int)(trk->base / 1152);
    if (idx < 0) return 0;
    if (!trk->first_hdr.lsf) {
        if (idx >= trk->mp3_frames) return 0;
        const uint8_t *frame = &trk->buf[trk->offsets[idx]];
        if (!parse_frame_header(frame, hdr)) return 0;
        return decode_mp3_frame(dec, frame, hdr, 0);
    }
    /* MPEG-2: the block's two frames, one granule each; past the last, silence */
    int ok = 0;
    for (int k = 0; k < 2; k++) {
        int f = idx * 2 + k;
        Mp3FrameHeader h;
        const uint8_t *frame = (f < trk->mp3_frames) ? &trk->buf[trk->offsets[f]] : NULL;
        if (frame && parse_frame_header(frame, &h) && h.lsf) {
            ok |= decode_mp3_frame(dec, frame, &h, k);
            *hdr = h;
        } else {
            memset(&dec->pcm_out[k * 576 * trk->channels], 0, sizeof(int16_t) * 576 * (size_t)trk->channels);
            memset(&dec->pcm24[k * 576 * trk->channels], 0, sizeof(int32_t) * 576 * (size_t)trk->channels);
        }
    }
    return ok;
}

/* Jump to a block. MP3s pre-decode the frames before it to prime the bit reservoir. */
int seek_track(Mp3Decoder *dec, const Track *trk, int target) {
    if (target < 0) target = 0;
    if (target >= trk->total_frames) target = trk->total_frames - 1;
    if (trk->format != FMT_MP3) return target;
    memset(dec, 0, sizeof(*dec));
    long before = target + trk->base / 1152;   /* blocks of the file before the target */
    int prime = before < 10 ? (int)before : 10;
    for (int f = target - prime; f < target; f++) {
        Mp3FrameHeader hdr;
        decode_track_frame(dec, trk, f, &hdr);
    }
    return target;
}

/* Keep only count samples of the file from sample first on (count 0: to the end), as
 * for a CUE sheet's track inside an album's one file. Returns 0 when nothing is left. */
int track_set_range(Track *t, long first, long count) {
    t->base = 0;
    t->skip_start = t->whole_skip;
    t->total_samples = t->whole_samples;
    t->total_frames = t->whole_frames;
    if (first < 0) first = 0;
    if (first >= t->total_samples) return 0;
    if (count <= 0 || count > t->total_samples - first) count = t->total_samples - first;
    if (t->format == FMT_MP3) {
        long at = t->base + t->skip_start + first;   /* in the decoded stream */
        t->base = at / 1152 * 1152;
        t->skip_start = at - t->base;
        t->total_frames = (int)((t->skip_start + count + 1151) / 1152);
    } else {
        t->base += first;
        t->total_frames = (int)((count + 1151) / 1152);
    }
    t->total_samples = count;
    return 1;
}

/* A decoder made ready for the start of t: emptied, and for an MP3 that starts
 * inside its file, fed the frames before, which its first frame may draw on (the
 * bit reservoir, the overlap of the transforms), so a CUE track carries on from
 * the one before it without a seam */
void track_start(Mp3Decoder *dec, const Track *t) {
    memset(dec, 0, sizeof(*dec));
    if (t->format != FMT_MP3 || t->base <= 0) return;
    long before = t->base / 1152;
    Mp3FrameHeader hdr;
    for (int f = -(before < 10 ? (int)before : 10); f < 0; f++) decode_track_frame(dec, t, f, &hdr);
}

/* The part of block idx that belongs to the track: *from is its first sample in
 * the block, and the count is returned. Only the ends of a track are ever cut: the
 * encoder's additions in an MP3, and the unfilled rest of any format's last block. */
static int track_block_span(const Track *t, int idx, int *from) {
    long start = (long)idx * 1152, end = start + 1152;
    long first = t->skip_start, last = t->skip_start + t->total_samples;
    if (start < first) start = first;
    if (end > last) end = last;
    *from = (int)(start - (long)idx * 1152);
    return (end > start) ? (int)(end - start) : 0;
}

/* Block idx of any track as 24-bit samples; returns the samples per channel, which
 * can be 0 at the ends of a track, or -1 past them and where the file was cut short */
int track_read_block(Track *t, Mp3Decoder *dec, int idx, int32_t out[1152 * 2]) {
    if (idx < 0 || idx >= t->total_frames) return -1;
    if (t->format != FMT_MP3) {
        int got = pcm_block(t, idx, out);
        return track_cut(t) ? -1 : got;
    }
    Mp3FrameHeader hdr;
    decode_track_frame(dec, t, idx, &hdr);
    if (track_cut(t)) return -1;
    int from, n = track_block_span(t, idx, &from);
    for (int i = 0; i < n; i++)
        for (int c = 0; c < t->channels; c++) out[i * t->channels + c] = dec->pcm24[(from + i) * t->channels + c];
    return n;
}

/* Block idx for playback: 24-bit PCM in dec->pcm24 and 16-bit in dec->pcm_out, the spectrum in
 * dec->subband_energy, and a header describing the stream for the GUI. Returns
 * how many samples to play, starting at sample *from of the block, or -1 when the
 * file was cut short before the end of it. */
int track_play_block(Track *t, Mp3Decoder *dec, int idx, Mp3FrameHeader *hdr, int *from) {
    if (t->format == FMT_MP3) {
        decode_track_frame(dec, t, idx, hdr);
        return track_cut(t) ? -1 : track_block_span(t, idx, from);
    }
    static Analysis vis;
    static int32_t blk[1152 * 2];
    static float mono[1152];
    int ch = t->channels, n = pcm_block(t, idx, blk);
    if (track_cut(t)) return -1;
    for (int i = 0; i < 1152; i++) {
        for (int c = 0; c < ch; c++) {
            int32_t raw = (i < n) ? blk[i * ch + c] : 0, s = (raw + 128) >> 8;
            dec->pcm24[i * ch + c] = raw;
            dec->pcm_out[i * ch + c] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        if (i < n) {
            mono[i] = (ch == 2)
                ? ((float)blk[i * 2] + (float)blk[i * 2 + 1]) * (0.5f / 8388608.0f)
                : (float)blk[i * ch] / 8388608.0f;
        } else {
            mono[i] = 0.0f;
        }
    }
    for (int gr = 0; gr < 2; gr++) {
        float xr[576];
        analysis_granule(&vis, &mono[gr * 576], 1, xr);
        subband_meter(dec, xr);
    }
    memset(hdr, 0, sizeof(*hdr));
    hdr->valid = 1;
    hdr->sample_rate = t->sample_rate;
    hdr->channels = ch;
    hdr->channel_mode = (ch == 1) ? 3 : 0;
    hdr->bitrate = t->kbps * 1000;
    return track_block_span(t, idx, from);
}

