/* Writing audio files: one interface over the WAV, AIFF, FLAC and MP3 writers, and the resampler MP3 output needs */
#include "writer.h"
#include "id3.h"
#include "track.h"

/* Feed n interleaved samples (any count); emits batched frames through the MP3 encoder */
static void rs_push(Resampler *r, const float *in, int n, Mp3Enc *e) {
    float out[256 * 2];
    int off = 0;
    while (off < n) {
        int fed = rs_feed_f32(r, in + (size_t)off * (size_t)r->channels, n - off);
        if (fed <= 0) break;
        off += fed;
        int got;
        while ((got = rs_drain_f32(r, out, 256)) > 0) mp3enc_push(e, out, got);
    }
}

/* Tag text for a header of fixed size: at most 255 bytes, never half a character */
static size_t header_text(const char *s, char out[256]) {
    out[0] = '\0';
    if (s) utf8_copy((const uint8_t *)s, strlen(s), out, 256);
    return strlen(out);
}

static size_t riff_info(uint8_t *p, const WriterMeta *m) {
    size_t n = 12;
    char trk[16] = "", text[256];
    if (m->track_no > 0) snprintf(trk, sizeof(trk), "%d", m->track_no);
    const char *ids[] = { "INAM", "IART", "IPRD", "ITRK", "ICRD", "IGNR" };
    const char *texts[] = { m->title, m->artist, m->album, trk, m->year, m->genre };
    for (size_t k = 0; k < sizeof(ids) / sizeof(ids[0]); k++) {
        size_t len = header_text(texts[k], text) + 1;
        if (len == 1) continue;
        memcpy(p + n, ids[k], 4);
        put_le32(p + n + 4, (uint32_t)len);
        memcpy(p + n + 8, text, len);
        n += 8 + len;
        if (len & 1) p[n++] = 0;
    }
    if (n == 12) return 0;
    memcpy(p, "LIST", 4);
    put_le32(p + 4, (uint32_t)(n - 8));
    memcpy(p + 8, "INFO", 4);
    return n;
}

/* Header for the WAV / AIFF data written so far (rewritten at the end with the sizes) */
static void pcm_header(Writer *w) {
    uint8_t h[1700];
    size_t n = 0;
    uint32_t bytes = (uint32_t)(w->samples * w->channels * (w->bits / 8)), align = (uint32_t)w->channels * (w->bits / 8);
    if (w->format == FMT_WAV) {
        uint8_t info[1600];          /* six texts at most */
        size_t il = riff_info(info, &w->meta);
        memcpy(h, "RIFF", 4);
        put_le32(h + 4, (uint32_t)(4 + 24 + il + 8 + bytes + (bytes & 1) + w->id3_bytes));
        memcpy(h + 8, "WAVEfmt ", 8);
        put_le32(h + 16, 16);
        put_le16(h + 20, 1);
        put_le16(h + 22, (uint32_t)w->channels);
        put_le32(h + 24, (uint32_t)w->sample_rate);
        put_le32(h + 28, (uint32_t)w->sample_rate * align);
        put_le16(h + 32, align);
        put_le16(h + 34, (uint32_t)w->bits);
        memcpy(h + 36, info, il);
        n = 36 + il;
        memcpy(h + n, "data", 4);
        put_le32(h + n + 4, bytes);
        n += 8;
    } else {
        memcpy(h, "FORM", 4);
        memcpy(h + 8, "AIFFCOMM", 8);
        put_be32(h + 16, 18);
        put_be16(h + 20, (uint32_t)w->channels);
        put_be32(h + 22, (uint32_t)w->samples);
        put_be16(h + 26, (uint32_t)w->bits);
        /* sample rate as an 80-bit extended float */
        int e;
        double m = frexp((double)w->sample_rate, &e);
        uint64_t mant = (uint64_t)ldexp(m, 64);
        put_be16(h + 28, (uint32_t)(e + 16382));
        put_be32(h + 30, (uint32_t)(mant >> 32));
        put_be32(h + 34, (uint32_t)mant);
        n = 38;
        const char *ids[2] = { "NAME", "AUTH" }, *texts[2] = { w->meta.title, w->meta.artist };
        char text[256];
        for (int k = 0; k < 2; k++) {
            size_t len = header_text(texts[k], text);
            if (!len) continue;
            memcpy(h + n, ids[k], 4);
            put_be32(h + n + 4, (uint32_t)len);
            memcpy(h + n + 8, text, len);
            n += 8 + len;
            if (len & 1) h[n++] = 0;
        }
        memcpy(h + n, "SSND", 4);
        put_be32(h + n + 4, 8 + bytes);
        memset(h + n + 8, 0, 8); /* offset, block size */
        n += 16;
        put_be32(h + 4, (uint32_t)(n - 8 + bytes + (bytes & 1) + w->id3_bytes));
    }
    fwrite(h, 1, n, w->f);
}

/* The tags in full, as an ID3 tag in a chunk at the end: the fields in the header
 * have no place for most of them. Left out when the file would pass 4 GB. */
static void pcm_id3(Writer *w, uint64_t bytes) {
    size_t len;
    uint8_t *tag = id3_build(&w->meta, &len);
    if (tag && bytes + len + 4096 <= 0xFFFFFFFFu) {
        uint8_t head[8];
        memcpy(head, w->format == FMT_WAV ? "id3 " : "ID3 ", 4);
        if (w->format == FMT_WAV) put_le32(head + 4, (uint32_t)len);
        else                      put_be32(head + 4, (uint32_t)len);
        fwrite(head, 1, sizeof(head), w->f);
        fwrite(tag, 1, len, w->f);
        if (len & 1) fputc(0, w->f);
        w->id3_bytes = (uint32_t)(sizeof(head) + len + (len & 1));
    }
    free(tag);
}

static void write_flac_meta(const Writer *w) {
    const WriterMeta *m = &w->meta;
    static const char VENDOR[] = "mp3_player";
    const char *keys[16], *vals[16];
    char trk[16], trks[16], disc[16], discs[16], tg[32], tp[32], ag[32], ap[32];
    int count = 0;
#define ADD_VC(k, v) do { const char *val_ = (v); if (val_ && val_[0]) { keys[count] = (k); vals[count] = val_; count++; } } while (0)
    ADD_VC("TITLE=", m->title);
    ADD_VC("ARTIST=", m->artist);
    ADD_VC("ALBUM=", m->album);
    ADD_VC("ALBUMARTIST=", m->album_artist);
    ADD_VC("DATE=", m->year);
    ADD_VC("GENRE=", m->genre);
    if (m->track_no > 0) { snprintf(trk, sizeof(trk), "%d", m->track_no); ADD_VC("TRACKNUMBER=", trk); }
    if (m->track_total > 0) { snprintf(trks, sizeof(trks), "%d", m->track_total); ADD_VC("TRACKTOTAL=", trks); }
    if (m->disc_no > 0)    { snprintf(disc, sizeof(disc), "%d", m->disc_no);       ADD_VC("DISCNUMBER=", disc); }
    if (m->disc_total > 0) { snprintf(discs, sizeof(discs), "%d", m->disc_total);  ADD_VC("DISCTOTAL=", discs); }
    if (m->has_replay_gain) { snprintf(tg, sizeof(tg), "%+.2f dB", m->replay_gain); ADD_VC("REPLAYGAIN_TRACK_GAIN=", tg); }
    if (m->has_replay_peak) { snprintf(tp, sizeof(tp), "%.6f", m->replay_peak);     ADD_VC("REPLAYGAIN_TRACK_PEAK=", tp); }
    if (m->has_album_gain)  { snprintf(ag, sizeof(ag), "%+.2f dB", m->album_gain);  ADD_VC("REPLAYGAIN_ALBUM_GAIN=", ag); }
    if (m->has_album_peak)  { snprintf(ap, sizeof(ap), "%.6f", m->album_peak);      ADD_VC("REPLAYGAIN_ALBUM_PEAK=", ap); }
    ADD_VC("LYRICS=", m->lyrics);
#undef ADD_VC

    size_t vc_body = 4 + (sizeof(VENDOR) - 1) + 4;
    for (int k = 0; k < count; k++) vc_body += 4 + strlen(keys[k]) + strlen(vals[k]);
    int has_vc = count > 0 && vc_body <= 0xFFFFFFu;
    int has_art = m->art && m->art_len > 2 && m->art_len <= 0xFFFFFFu - 64;
    uint8_t *vc = has_vc ? (uint8_t *)malloc(4 + vc_body) : NULL;
    if (!vc) has_vc = 0;

    uint8_t head[8 + 34];
    memcpy(head, "fLaC", 4);
    head[4] = (has_vc || has_art) ? 0x00 : 0x80; /* STREAMINFO */
    head[5] = 0; head[6] = 0; head[7] = 34;
    flac_streaminfo(w->flac, head + 8);
    fwrite(head, 1, sizeof(head), w->f);

    if (has_vc) {
        size_t n = 4;
        put_le32(vc + n, sizeof(VENDOR) - 1);
        memcpy(vc + n + 4, VENDOR, sizeof(VENDOR) - 1);
        n += 4 + sizeof(VENDOR) - 1;
        put_le32(vc + n, (uint32_t)count);
        n += 4;
        for (int k = 0; k < count; k++) {
            size_t kl = strlen(keys[k]), vl = strlen(vals[k]);
            put_le32(vc + n, (uint32_t)(kl + vl));
            memcpy(vc + n + 4, keys[k], kl);
            memcpy(vc + n + 4 + kl, vals[k], vl);
            n += 4 + kl + vl;
        }
        vc[0] = (uint8_t)((has_art ? 0x00 : 0x80) | 4); /* VORBIS_COMMENT */
        vc[1] = (uint8_t)(vc_body >> 16); vc[2] = (uint8_t)(vc_body >> 8); vc[3] = (uint8_t)vc_body;
        fwrite(vc, 1, n, w->f);
        free(vc);
    }
    if (has_art) {
        const char *mime = (m->art[0] == 0xFF && m->art[1] == 0xD8) ? "image/jpeg" : "image/png";
        size_t ml = strlen(mime), pic_body = 4 + 4 + ml + 4 + 16 + 4 + m->art_len;
        uint8_t hdr[64];
        size_t n = 4;
        put_be32(hdr + n, 3); n += 4;             /* front cover */
        put_be32(hdr + n, (uint32_t)ml); n += 4;
        memcpy(hdr + n, mime, ml); n += ml;
        put_be32(hdr + n, 0); n += 4;             /* description */
        memset(hdr + n, 0, 16); n += 16;          /* width, height, depth, colors */
        put_be32(hdr + n, (uint32_t)m->art_len); n += 4;
        hdr[0] = 0x86;                            /* PICTURE, last block */
        hdr[1] = (uint8_t)(pic_body >> 16); hdr[2] = (uint8_t)(pic_body >> 8); hdr[3] = (uint8_t)pic_body;
        fwrite(hdr, 1, n, w->f);
        fwrite(m->art, 1, m->art_len, w->f);
    }
}

/* Keep a copy of the tags for as long as the file is written, all in one block */
static int writer_keep_meta(Writer *w, const WriterMeta *meta) {
    w->meta = *meta;
    const char **text[] = { &w->meta.title, &w->meta.artist, &w->meta.album,
                           &w->meta.album_artist, &w->meta.year, &w->meta.genre, &w->meta.lyrics };
    const size_t count = sizeof(text) / sizeof(text[0]);
    if (!meta->art) w->meta.art_len = 0;
    size_t size = 1 + w->meta.art_len;
    for (size_t k = 0; k < count; k++) if (*text[k]) size += strlen(*text[k]) + 1;
    uint8_t *p = w->meta_mem = (uint8_t *)malloc(size);
    if (!p) return 0;
    for (size_t k = 0; k < count; k++) {
        if (!*text[k]) continue;
        size_t len = strlen(*text[k]) + 1;
        memcpy(p, *text[k], len);
        *text[k] = (const char *)p;
        p += len;
    }
    if (w->meta.art_len) {
        memcpy(p, meta->art, w->meta.art_len);
        w->meta.art = p;
    }
    return 1;
}

static void writer_free_meta(Writer *w) {
    free(w->meta_mem);
    w->meta_mem = NULL;
    memset(&w->meta, 0, sizeof(w->meta));
}

int writer_open_meta(Writer *w, const char *path, int format, int channels, int rate, int bits,
                     int kbps, const WriterMeta *meta) {
    memset(w, 0, sizeof(*w));
    w->dither = 0x13579BDFu;
    w->format = format;
    w->channels = channels;
    w->sample_rate = rate;
    w->bits = bits;
    if (meta && !writer_keep_meta(w, meta)) return 0;
    if (format == FMT_MP3) {
        /* Resample rates MPEG-1 cannot carry to the nearest family member */
        int to = (rate == 32000 || rate == 44100 || rate == 48000) ? rate :
                 (rate % 11025 == 0) ? 44100 : (rate <= 16000 && rate % 8000 == 0) ? 32000 : 48000;
        w->mp3 = (Mp3Enc *)malloc(sizeof(Mp3Enc));
        if (!w->mp3 || !mp3enc_init(w->mp3, channels, to, kbps)) { free(w->mp3); writer_free_meta(w); return 0; }
        if (to != rate) {
            w->rs = (Resampler *)malloc(sizeof(Resampler));
            if (!w->rs) { free(w->mp3); writer_free_meta(w); return 0; }
            rs_init(w->rs, channels, rate, to);
        }
    }
    if (format == FMT_FLAC && (rate < 1 || rate > 655350)) { writer_free_meta(w); return 0; }
    w->f = fopen(path, "wb");
    if (!w->f) { free(w->mp3); free(w->rs); writer_free_meta(w); return 0; }
    if (format == FMT_MP3) mp3enc_begin(w->mp3, w->f, &w->meta);
    if (format == FMT_WAV || format == FMT_AIFF) pcm_header(w);
    if (format == FMT_FLAC) {
        w->flac = (FlacEnc *)calloc(1, sizeof(FlacEnc));
        if (!w->flac) { fclose(w->f); writer_free_meta(w); return 0; }
        w->flac->channels = channels;
        w->flac->bits = bits;
        w->flac->sample_rate = rate;
        md5_init(&w->flac->md5);
        write_flac_meta(w);
    }
    return 1;
}

int writer_open(Writer *w, const char *path, int format, int channels, int rate, int bits,
                int kbps, const char *artist, const char *song) {
    WriterMeta m;
    memset(&m, 0, sizeof(m));
    m.artist = artist;
    m.title = song;
    return writer_open_meta(w, path, format, channels, rate, bits, kbps, &m);
}

int32_t to16(int32_t v) {
    v = (v + 128) >> 8;
    return (v > 32767) ? 32767 : (v < -32768) ? -32768 : v;
}

/* 24-bit -> 16-bit with TPDF dither when sub-16-bit precision is present (leaving
 * already-16-bit samples bit-exact for lossless 16->16 transcodes) */
static int32_t to16_dither(Writer *w, int32_t v) {
    if ((v & 0xFF) == 0) {
        int32_t s = v >> 8;
        return (s > 32767) ? 32767 : (s < -32768) ? -32768 : s;
    }
    w->dither = w->dither * 1664525u + 1013904223u;
    int32_t r1 = (int32_t)(w->dither >> 24);
    w->dither = w->dither * 1664525u + 1013904223u;
    int32_t r2 = (int32_t)(w->dither >> 24);
    int32_t s = (v + r1 - r2 + 128) >> 8;
    return (s > 32767) ? 32767 : (s < -32768) ? -32768 : s;
}

/* n samples per channel, interleaved, 24-bit */
void writer_push(Writer *w, const int32_t *pcm, int n) {
    int ch = w->channels;
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        uint64_t next_bytes = (uint64_t)(w->samples + n) * (uint64_t)ch * (uint64_t)(w->bits / 8);
        if (next_bytes > 0xFFFF0000ULL) { w->overflow = 1; return; }
        uint8_t out[1152 * 2 * 3];
        size_t k = 0;
        for (int i = 0; i < n * ch; i++) {
            int32_t v = (w->bits == 16) ? to16_dither(w, pcm[i]) : pcm[i];
            for (int b = 0; b < w->bits / 8; b++) {
                int shift = (w->format == FMT_WAV) ? 8 * b : w->bits - 8 - 8 * b;
                out[k++] = (uint8_t)(v >> shift);
            }
        }
        fwrite(out, 1, k, w->f);
    } else if (w->format == FMT_FLAC) {
        FlacEnc *e = w->flac;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < ch; c++) {
                int32_t v = (w->bits == 16) ? to16_dither(w, pcm[i * ch + c]) : pcm[i * ch + c];
                uint8_t le[3] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16) };
                md5_update(&e->md5, le, (size_t)w->bits / 8); /* the signature covers little-endian samples */
                e->in[c][e->fill] = v;
            }
            if (++e->fill == FLAC_BLOCK) flac_frame(e, w->f);
        }
    } else {
        float in[1152 * 2];
        for (int i = 0; i < n * ch; i++) in[i] = (float)pcm[i] / 8388608.0f;
        if (w->rs) rs_push(w->rs, in, n, w->mp3);
        else       mp3enc_push(w->mp3, in, n);
    }
    w->samples += n;
}

/* Finish the file: flush encoders and patch headers; 1 when it was all written */
int writer_close(Writer *w) {
    int seek_ok = 1;
    if (w->format == FMT_WAV || w->format == FMT_AIFF) {
        uint64_t bytes = (uint64_t)w->samples * (uint64_t)w->channels * (uint64_t)(w->bits / 8);
        if (bytes & 1) fputc(0, w->f);
        pcm_id3(w, bytes);
        if (fseek(w->f, 0, SEEK_SET) == 0) pcm_header(w);
        else seek_ok = 0;
    } else if (w->format == FMT_FLAC) {
        flac_frame(w->flac, w->f);
        uint8_t info[34];
        flac_streaminfo(w->flac, info);
        md5_final(&w->flac->md5, info + 18);
        if (fseek(w->f, 8, SEEK_SET) == 0) fwrite(info, 1, sizeof(info), w->f);
        else seek_ok = 0;
        free(w->flac->bw.buf);
        free(w->flac);
    } else {
        if (w->rs) {
            float silence[RS_MAX_TAPS * 2];
            memset(silence, 0, sizeof(silence));
            rs_push(w->rs, silence, w->rs->taps, w->mp3);
            free(w->rs);
        }
        mp3enc_finish_meta(w->mp3, w->f, &w->meta);
        free(w->mp3);
    }
    writer_free_meta(w);
    int ok = seek_ok && !w->overflow && !ferror(w->f);
    return (fclose(w->f) == 0) && ok;
}

