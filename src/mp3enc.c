/* MPEG-1 Layer III encoder: the decoder's stages run backwards, Huffman coded with the ISO tables, with a bit reservoir */
#include "mp3enc.h"

/* Region split by the number of scalefactor bands the big values span */
static const uint8_t SUBDIVIDE[23][2] = {
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 1 }, { 1, 2 }, { 2, 2 }, { 2, 3 }, { 2, 3 },
    { 3, 4 }, { 3, 4 }, { 3, 4 }, { 4, 5 }, { 4, 5 }, { 4, 6 }, { 5, 6 }, { 5, 6 }, { 5, 7 }, { 6, 7 }, { 6, 7 }
};

static int huff_src(int t) { return (t >= 24) ? 24 : (t >= 16) ? 16 : t; }

/* Bits to code the pairs in [start, end) with big-values table t */
static int pair_bits(const int *ix, int start, int end, int t) {
    const HuffSource *h = &HUFF_SRC[huff_src(t)];
    int lb = HUFF_LINBITS[t], bits = 0;
    for (int i = start; i < end; i += 2) {
        int x = abs(ix[i]), y = abs(ix[i + 1]);
        if (lb) {
            bits += (x >= 15 ? lb : 0) + (y >= 15 ? lb : 0);
            if (x > 15) x = 15;
            if (y > 15) y = 15;
        }
        bits += h->len[x * h->dim + y] + (x != 0) + (y != 0);
    }
    return bits;
}

/* Cheapest table for a region; -1 when a value is too big for any table */
static int choose_table(const int *ix, int start, int end, int *bits) {
    static const int GROUP[6][3] = { { 1, 0, 0 }, { 2, 3, 0 }, { 5, 6, 0 }, { 7, 8, 9 }, { 10, 11, 12 }, { 13, 15, 0 } };
    static const int LIMIT[6] = { 1, 2, 3, 5, 7, 15 };
    int max = 0, cand[3] = { 0, 0, 0 };
    for (int i = start; i < end; i++) if (abs(ix[i]) > max) max = abs(ix[i]);
    *bits = 0;
    if (max == 0) return 0;
    if (max <= 15) {
        int g = 0;
        while (max > LIMIT[g]) g++;
        memcpy(cand, GROUP[g], sizeof(cand));
    } else {
        /* linbits tables: the smallest escape width in each family that fits */
        for (int t = 16; t < 24 && !cand[0]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[0] = t;
        for (int t = 24; t < 32 && !cand[1]; t++) if (max - 15 < (1 << HUFF_LINBITS[t])) cand[1] = t;
        if (!cand[0] && !cand[1]) return -1;
    }
    int best = -1;
    for (int c = 0; c < 3; c++) {
        if (!cand[c]) continue;
        int b = pair_bits(ix, start, end, cand[c]);
        if (best < 0 || b < *bits) { best = cand[c]; *bits = b; }
    }
    return best;
}

/* Where the all-zero tail of a granule starts */
static int rzero_start(const int ix[576]) {
    int i = 576;
    while (i > 1 && !ix[i - 1] && !ix[i - 2]) i -= 2;
    return i;
}

/* Fill the side info for a quantized long-block granule; returns part2_3 bits or -1 */
static int granule_bits(const int ix[576], int sr_index, GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int i = rzero_start(ix), a_bits = 0, b_bits = 0;
    while (i > 3 && abs(ix[i - 1]) <= 1 && abs(ix[i - 2]) <= 1 && abs(ix[i - 3]) <= 1 && abs(ix[i - 4]) <= 1) {
        int v = abs(ix[i - 4]) << 3 | abs(ix[i - 3]) << 2 | abs(ix[i - 2]) << 1 | abs(ix[i - 1]);
        int signs = abs(ix[i - 4]) + abs(ix[i - 3]) + abs(ix[i - 2]) + abs(ix[i - 1]);
        a_bits += HUFF32_LEN[v] + signs;
        b_bits += HUFF33_LEN[v] + signs;
        i -= 4;
    }
    memset(g, 0, sizeof(*g));
    g->count1table_select = (b_bits < a_bits);
    int bits = g->count1table_select ? b_bits : a_bits;
    g->big_values = i / 2;
    int bands = 0;
    while (bands < 22 && sfb[bands] < i) bands++;
    g->region0_count = SUBDIVIDE[bands][0];
    g->region1_count = SUBDIVIDE[bands][1];
    int r1 = sfb[g->region0_count + 1], r2 = sfb[g->region0_count + g->region1_count + 2];
    int bounds[4] = { 0, r1 < i ? r1 : i, r2 < i ? r2 : i, i };
    for (int r = 0; r < 3; r++) {
        int rb;
        g->table_select[r] = choose_table(ix, bounds[r], bounds[r + 1], &rb);
        if (g->table_select[r] < 0) return -1;
        bits += rb;
    }
    g->part2_3_length = bits;
    return bits;
}

static void granule_write(BitWriter *w, const int ix[576], int sr_index, const GranuleInfo *g) {
    const int *sfb = SFB_LONG[sr_index];
    int bv = g->big_values * 2, r1 = sfb[g->region0_count + 1], r2 = sfb[g->region0_count + g->region1_count + 2];
    for (int i = 0; i < bv; i += 2) {
        int t = g->table_select[(i < r1) ? 0 : (i < r2) ? 1 : 2];
        if (t == 0) continue;
        const HuffSource *h = &HUFF_SRC[huff_src(t)];
        int lb = HUFF_LINBITS[t], x = abs(ix[i]), y = abs(ix[i + 1]);
        int cx = (lb && x > 15) ? 15 : x, cy = (lb && y > 15) ? 15 : y, e = cx * h->dim + cy;
        bw_put(w, h->code[e], h->len[e]);
        if (lb && x >= 15) bw_put(w, (uint32_t)(x - 15), lb);
        if (x) bw_put(w, ix[i] < 0, 1);
        if (lb && y >= 15) bw_put(w, (uint32_t)(y - 15), lb);
        if (y) bw_put(w, ix[i + 1] < 0, 1);
    }
    const uint16_t *code = g->count1table_select ? HUFF33_CODE : HUFF32_CODE;
    const uint8_t *len = g->count1table_select ? HUFF33_LEN : HUFF32_LEN;
    for (int i = bv, end = rzero_start(ix); i < end; i += 4) {
        int v = abs(ix[i]) << 3 | abs(ix[i + 1]) << 2 | abs(ix[i + 2]) << 1 | abs(ix[i + 3]);
        bw_put(w, code[v], len[v]);
        for (int j = 0; j < 4; j++) if (ix[i + j]) bw_put(w, ix[i + j] < 0, 1);
    }
}

/* ix = nint((|xr| / step)^(3/4) - 0.0946), step = 2^((gain - 210) / 4); returns max |ix| */
static int quantize(const float *xr34, const float *xr, int gain, int ix[576]) {
    float istep = powf(2.0f, -0.1875f * (float)(gain - 210)), max = 0.0f;
    for (int i = 0; i < 576; i++) {
        float v = xr34[i] * istep;
        if (v > 8206.5f) return 100000;
        if (v > max) max = v;
        int q = (int)(v + 0.4054f);
        ix[i] = (xr[i] < 0.0f) ? -q : q;
    }
    return (int)(max + 0.4054f);
}

/* Bits for all granules of a frame at one gain; INT32_MAX when it cannot be coded */
static int frame_bits(Mp3Enc *e, float xr34[4][576], float xr[4][576], int slots, int gain) {
    int total = 0;
    for (int s = 0; s < slots; s++) {
        if (quantize(xr34[s], xr[s], gain, e->ix[s]) > 8206) return INT32_MAX;
        int b = granule_bits(e->ix[s], e->sr_index, &e->gi[s]);
        if (b < 0 || b > 4095) return INT32_MAX; /* part2_3_length is 12 bits */
        total += b;
    }
    return total;
}

static void mp3enc_frame(Mp3Enc *e) {
    int nch = e->channels, slots = 2 * nch;
    static float xr[4][576], xr34[4][576]; /* slot = granule * channels + channel */
    for (int gr = 0; gr < 2; gr++) {
        for (int ch = 0; ch < nch; ch++) {
            float *x = xr[gr * nch + ch];
            analysis_granule(&e->ana[ch], &e->in[ch][gr * 576], 1, x);
            for (int i = 0; i < 576; i++) x[i] *= e->lowpass[i];
            /* The decoder's alias-reduction butterflies, inverted */
            for (int sb = 1; sb < 32; sb++)
                for (int i = 0; i < 8; i++) {
                    float lo = x[18 * sb - 1 - i], hi = x[18 * sb + i];
                    x[18 * sb - 1 - i] = lo * g_alias_cs[i] + hi * g_alias_ca[i];
                    x[18 * sb + i]     = hi * g_alias_cs[i] - lo * g_alias_ca[i];
                }
        }
    }
    int ms = 0;
    if (nch == 2) {
        double em = 0.0, es = 0.0;
        for (int gr = 0; gr < 2; gr++)
            for (int i = 0; i < 576; i++) {
                double l = xr[gr * 2][i], r = xr[gr * 2 + 1][i];
                em += (l + r) * (l + r);
                es += (l - r) * (l - r);
            }
        ms = es < 0.5 * em;
        for (int gr = 0; ms && gr < 2; gr++)
            for (int i = 0; i < 576; i++) {
                float l = xr[gr * 2][i], r = xr[gr * 2 + 1][i];
                xr[gr * 2][i] = (l + r) * 0.70710678f;
                xr[gr * 2 + 1][i] = (l - r) * 0.70710678f;
            }
    }
    for (int s = 0; s < slots; s++)
        for (int i = 0; i < 576; i++) {
            float a = fabsf(xr[s][i]);
            xr34[s][i] = sqrtf(a * sqrtf(a));
        }

    /* Frame size with the padding byte spreading 44.1 kHz's fractional bytes */
    long num = 144L * e->kbps * 1000;
    int pad = 0;
    e->frac += (int)(num % e->sample_rate);
    if (e->frac >= e->sample_rate) { e->frac -= e->sample_rate; pad = 1; }
    int frame_size = (int)(num / e->sample_rate) + pad, side_len = (nch == 1) ? 17 : 32;
    int slot = frame_size - 4 - side_len;
    /* The data may start up to res_max bytes back, in earlier frames' unused slot space */
    long start = e->slots_end - e->res_max;
    if (start < e->data_end) start = e->data_end;
    long avail = (e->slots_end + slot - start) * 8;

    /* Finest gain that fits, then no finer than the running target so easy frames
     * bank bytes for hard ones; the target drifts to keep the reservoir half full */
    int lo = 0, hi = 255;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (frame_bits(e, xr34, xr, slots, mid) <= avail) hi = mid; else lo = mid + 1;
    }
    int gain = lo;
    if (e->res_max > 0) {
        if (e->target < 0.0f) e->target = (float)gain;
        int t = (int)lroundf(e->target);
        if (t > gain && frame_bits(e, xr34, xr, slots, t) <= avail) gain = t;
    }
    frame_bits(e, xr34, xr, slots, gain);

    BitWriter *w = &e->bw;
    w->len = 0;
    w->nacc = 0;
    for (int s = 0; s < slots; s++) {
        e->gi[s].global_gain = gain;
        granule_write(w, e->ix[s], e->sr_index, &e->gi[s]);
    }
    bw_align(w);
    size_t need = (size_t)(e->slots_end + slot) + 16;
    if (need > e->md_cap) {
        size_t cap = e->md_cap ? e->md_cap : 65536;
        while (cap < need) cap *= 2;
        uint8_t *grown = (uint8_t *)realloc(e->md, cap);
        if (!grown) return;
        memset(grown + e->md_cap, 0, cap - e->md_cap);
        e->md = grown;
        e->md_cap = cap;
    }
    memcpy(e->md + start, w->buf, w->len);
    e->data_end = start + (long)w->len;

    if (e->n_frames == e->cap_frames) {
        int cap = e->cap_frames ? e->cap_frames * 2 : 1024;
        Mp3OutFrame *grown = (Mp3OutFrame *)realloc(e->frames, sizeof(Mp3OutFrame) * (size_t)cap);
        if (!grown) return;
        e->frames = grown;
        e->cap_frames = cap;
    }
    Mp3OutFrame *f = &e->frames[e->n_frames++];
    f->head[0] = 0xFF;
    f->head[1] = 0xFB; /* MPEG-1 Layer III, no CRC */
    f->head[2] = (uint8_t)(e->br_index << 4 | e->sr_index << 2 | pad << 1);
    f->head[3] = (uint8_t)((nch == 1 ? 3 : 1) << 6 | (ms ? 2 : 0) << 4);
    f->side_len = side_len;
    f->slot = slot;
    BitWriter sw = { 0 };
    bw_put(&sw, (uint32_t)(e->slots_end - start), 9);
    bw_put(&sw, 0, (nch == 1) ? 5 : 3);
    bw_put(&sw, 0, 4 * nch); /* scfsi */
    for (int s = 0; s < slots; s++) {
        const GranuleInfo *g = &e->gi[s];
        bw_put(&sw, (uint32_t)g->part2_3_length, 12);
        bw_put(&sw, (uint32_t)g->big_values, 9);
        bw_put(&sw, (uint32_t)g->global_gain, 8);
        bw_put(&sw, 0, 4 + 1); /* scalefac_compress, window_switching */
        for (int r = 0; r < 3; r++) bw_put(&sw, (uint32_t)g->table_select[r], 5);
        bw_put(&sw, (uint32_t)g->region0_count, 4);
        bw_put(&sw, (uint32_t)g->region1_count, 3);
        bw_put(&sw, 0, 2); /* preflag, scalefac_scale */
        bw_put(&sw, (uint32_t)g->count1table_select, 1);
    }
    memcpy(f->side, sw.buf, (size_t)side_len);
    free(sw.buf);
    e->slots_end += slot;

    if (e->res_max > 0) {
        float fill = (float)(e->slots_end - e->data_end) / (float)e->res_max;
        e->target += (fill > 0.8f) ? -0.25f : (fill < 0.4f) ? 0.25f : 0.0f;
    }
}

int mp3enc_init(Mp3Enc *e, int channels, int sample_rate, int kbps) {
    memset(e, 0, sizeof(*e));
    e->sr_index = (sample_rate == 44100) ? 0 : (sample_rate == 48000) ? 1 : (sample_rate == 32000) ? 2 : -1;
    for (int b = 1; b < 15; b++) if (BITRATE_TAB[b] == kbps) e->br_index = b;
    if (e->sr_index < 0 || !e->br_index) return 0;
    e->channels = channels;
    e->sample_rate = sample_rate;
    e->kbps = kbps;
    e->target = -1.0f;
    /* ISO caps the decoder's input buffer at 7680 bits, frame included */
    e->res_max = (7680 - 144 * kbps * 1000 / sample_rate * 8) / 8;
    if (e->res_max > 511) e->res_max = 511;
    if (e->res_max < 0) e->res_max = 0;
    /* Lowpass by bitrate per stereo pair: the top octave costs more bits than it is worth */
    static const int KBPS[12] = { 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
    static const int CUT[12] = { 5500, 8000, 11000, 13000, 15000, 15500, 16000, 17500, 18500, 19500, 20000, 20500 };
    int pair_kbps = (channels == 1) ? kbps * 2 : kbps, k = 0;
    while (k < 11 && KBPS[k] < pair_kbps) k++;
    float line = CUT[k] * 1152.0f / sample_rate;
    e->lowpass_hz = CUT[k];
    for (int i = 0; i < 576; i++) {
        float d = (float)i - (line - 8.0f);
        e->lowpass[i] = (d <= 0.0f) ? 1.0f : (d >= 8.0f) ? 0.0f : 0.5f + 0.5f * cosf((float)M_PI * d / 8.0f);
    }
    return 1;
}

void mp3enc_push(Mp3Enc *e, const float *pcm, int n) {
    e->samples += n;
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < e->channels; c++) e->in[c][e->in_len] = pcm[i * e->channels + c];
        if (++e->in_len == 1152) {
            mp3enc_frame(e);
            e->in_len = 0;
        }
    }
}

/* ID3v2.3 tag with title and artist */
static void write_id3(FILE *f, const char *artist, const char *song) {
    uint8_t tag[320];
    size_t n = 10;
    const char *ids[2] = { "TIT2", "TPE1" }, *texts[2] = { song, artist };
    for (int k = 0; k < 2; k++) {
        size_t len = strlen(texts[k]);
        if (!len) continue;
        memcpy(tag + n, ids[k], 4);
        put_be32(tag + n + 4, (uint32_t)len + 1);
        tag[n + 8] = tag[n + 9] = 0;
        tag[n + 10] = 0; /* ISO-8859-1 */
        memcpy(tag + n + 11, texts[k], len);
        n += 11 + len;
    }
    if (n == 10) return;
    size_t body = n - 10;
    memcpy(tag, "ID3\x03\x00\x00", 6);
    for (int k = 0; k < 4; k++) tag[6 + k] = (uint8_t)((body >> (7 * (3 - k))) & 0x7F);
    fwrite(tag, 1, n, f);
}

/* Samples between an input sample going in and coming out of a decoder, less the
 * decoder's own 529: what the analysis filterbank and MDCT hold back */
#define MP3ENC_DELAY 528

/* CRC-16 with the polynomial 0x8005, bits reflected (CRC-16/ARC), as LAME's tag uses */
static uint16_t crc16_arc(uint16_t crc, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
    }
    return crc;
}

/* The first frame holds no sound, but an Info tag in the layout LAME made common:
 * the frame and byte counts, a seek table, and the samples the encoder added at
 * the start (its delay) and at the end (its padding), so a decoder can cut them
 * and tracks join without a gap. At bitrates whose frames are too small for the
 * tag, this one frame uses a bigger bitrate; decoders skip it either way. */
static void write_info_frame(Mp3Enc *e, FILE *f, long samples) {
    int nch = e->channels, side_len = (nch == 1) ? 17 : 32, need = 4 + side_len + 120 + 36;
    int br = e->br_index, size = 0;
    for (; br < 15; br++)
        if ((size = 144 * BITRATE_TAB[br] * 1000 / e->sample_rate) >= need) break;
    if (br == 15) return;
    uint8_t fr[1500];
    memset(fr, 0, (size_t)size);
    fr[0] = 0xFF;
    fr[1] = 0xFB;
    fr[2] = (uint8_t)(br << 4 | e->sr_index << 2);
    fr[3] = (uint8_t)((nch == 1 ? 3 : 1) << 6);
    /* the side info stays zero: no main data */
    uint16_t music_crc = 0;
    long bytes = size, pos = 0;
    for (int i = 0; i < e->n_frames; i++) {
        const Mp3OutFrame *o = &e->frames[i];
        music_crc = crc16_arc(music_crc, o->head, 4);
        music_crc = crc16_arc(music_crc, o->side, (size_t)o->side_len);
        music_crc = crc16_arc(music_crc, e->md + pos, (size_t)o->slot);
        pos += o->slot;
        bytes += 4 + o->side_len + o->slot;
    }
    long padding = (long)e->n_frames * 1152 - MP3ENC_DELAY - samples;
    uint8_t *p = fr + 4 + side_len, *l = p + 120;
    memcpy(p, "Info", 4);                 /* "Xing" would say the bitrate varies */
    put_be32(p + 4, 0x0F);                /* frames, bytes, seek table, quality */
    put_be32(p + 8, (uint32_t)e->n_frames);
    put_be32(p + 12, (uint32_t)bytes);
    for (int i = 0; i < 100; i++) p[16 + i] = (uint8_t)(i * 256 / 100); /* constant bitrate: a straight line */
    put_be32(p + 116, 0);
    memcpy(l, "MP3Player", 9);           /* the encoder */
    l[9] = 0x01;                          /* tag revision 0, constant bitrate */
    l[10] = (uint8_t)(e->lowpass_hz / 100 > 255 ? 255 : e->lowpass_hz / 100);
    l[20] = (uint8_t)(e->kbps > 255 ? 255 : e->kbps);
    l[21] = (uint8_t)(MP3ENC_DELAY >> 4);
    l[22] = (uint8_t)((MP3ENC_DELAY & 15) << 4 | (padding >> 8 & 15));
    l[23] = (uint8_t)(padding & 0xFF);
    put_be32(l + 28, (uint32_t)bytes);
    put_be16(l + 32, music_crc);
    put_be16(l + 34, crc16_arc(0, fr, (size_t)(l + 34 - fr)));   /* all of the frame before it */
    fwrite(fr, 1, (size_t)size, f);
}

/* Drain the encoder (padding with silence past the filterbank delay) and write the file */
void mp3enc_finish(Mp3Enc *e, FILE *f, const char *artist, const char *song) {
    float silence[1152 * 2];
    memset(silence, 0, sizeof(silence));
    long samples = e->samples;
    mp3enc_push(e, silence, 1152 - e->in_len);
    mp3enc_push(e, silence, 1152);
    write_id3(f, artist, song);
    write_info_frame(e, f, samples);
    long pos = 0;
    for (int i = 0; i < e->n_frames; i++) {
        const Mp3OutFrame *fr = &e->frames[i];
        fwrite(fr->head, 1, 4, f);
        fwrite(fr->side, 1, (size_t)fr->side_len, f);
        fwrite(e->md + pos, 1, (size_t)fr->slot, f);
        pos += fr->slot;
    }
    free(e->frames);
    free(e->md);
    free(e->bw.buf);
}

