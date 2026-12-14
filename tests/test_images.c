/* The cover decoders: PNGs built here in every color type, depth and filter,
 * interlaced or not; and PNG / JPEG files from tests/data of a known gradient. */
#include "test.h"
#include "gui.h"
#include "image.h"

/* ---- Building a PNG: chunks with CRCs, the image data as stored deflate blocks ---- */

typedef struct { uint8_t *b; size_t n, cap; } Bytes;

static void bput(Bytes *o, const void *p, size_t n) {
    if (o->n + n > o->cap) { o->cap = (o->n + n) * 2 + 64; o->b = (uint8_t *)realloc(o->b, o->cap); }
    memcpy(o->b + o->n, p, n);
    o->n += n;
}
static void bput32(Bytes *o, uint32_t v) { uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; bput(o, b, 4); }

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
    }
    return ~c;
}

static void chunk(Bytes *o, const char *type, const uint8_t *d, size_t n) {
    bput32(o, (uint32_t)n);
    size_t at = o->n;
    bput(o, type, 4);
    if (n) bput(o, d, n);
    bput32(o, crc32(o->b + at, n + 4));
}

/* zlib stream of stored blocks, at most 65535 bytes each */
static void zlib_stored(Bytes *o, const uint8_t *d, size_t n) {
    uint8_t hdr[2] = { 0x78, 0x01 };
    bput(o, hdr, 2);
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; i++) { a = (a + d[i]) % 65521; b = (b + a) % 65521; }
    size_t at = 0;
    do {
        size_t len = n - at > 65535 ? 65535 : n - at;
        uint8_t h[5] = { (uint8_t)(at + len == n), (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)~len, (uint8_t)(~len >> 8) };
        bput(o, h, 5);
        bput(o, d + at, len);
        at += len;
    } while (at < n);
    bput32(o, (b << 16) | a);
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (pa <= pb && pa <= pc) ? a : (pb <= pc) ? b : c;
}

/* Filter rows (row_bytes each) of one pass into out, row y with filter (y + first) % 5 */
static void filter_rows(Bytes *out, const uint8_t *rows, int row_bytes, int h, int bpp, int first) {
    uint8_t *f = (uint8_t *)malloc((size_t)row_bytes + 1);
    for (int y = 0; y < h; y++) {
        const uint8_t *cur = rows + (size_t)y * row_bytes, *up = y ? cur - row_bytes : NULL;
        int type = (y + first) % 5;
        f[0] = (uint8_t)type;
        for (int i = 0; i < row_bytes; i++) {
            int a = i >= bpp ? cur[i - bpp] : 0, b = up ? up[i] : 0, c = (up && i >= bpp) ? up[i - bpp] : 0;
            int pred = type == 1 ? a : type == 2 ? b : type == 3 ? (a + b) / 2 : type == 4 ? paeth(a, b, c) : 0;
            f[i + 1] = (uint8_t)(cur[i] - pred);
        }
        bput(out, f, (size_t)row_bytes + 1);
    }
    free(f);
}

/* Pack samples (one int per channel per pixel, each < 2^depth) into rows */
static uint8_t *pack(const int *s, int w, int h, int chans, int depth, int *row_bytes) {
    *row_bytes = (w * chans * depth + 7) / 8;
    uint8_t *r = (uint8_t *)calloc((size_t)*row_bytes * h + 1, 1);
    for (int y = 0; y < h; y++) {
        uint8_t *row = r + (size_t)y * *row_bytes;
        for (int k = 0; k < w * chans; k++) {
            int v = s[(size_t)y * w * chans + k];
            if (depth == 16) { row[k * 2] = (uint8_t)(v >> 8); row[k * 2 + 1] = (uint8_t)v; }
            else if (depth == 8) row[k] = (uint8_t)v;
            else row[k * depth / 8] |= (uint8_t)(v << (8 - depth - (k * depth) % 8));
        }
    }
    return r;
}

/* A whole PNG of w x h samples, Adam7 interlaced when asked */
static Bytes make_png(const int *s, int w, int h, int ctype, int depth, int interlace,
                      const uint8_t *plte, int n_plte, const uint8_t *trns, int n_trns) {
    static const int PX[7] = { 0, 4, 0, 2, 0, 1, 0 }, PY[7] = { 0, 0, 4, 0, 2, 0, 1 };
    static const int DX[7] = { 8, 8, 4, 4, 2, 2, 1 }, DY[7] = { 8, 8, 8, 4, 4, 2, 2 };
    int chans = (ctype == 0 || ctype == 3) ? 1 : ctype == 2 ? 3 : ctype == 4 ? 2 : 4;
    int bpp = (chans * depth + 7) / 8;
    Bytes png = { 0 }, raw = { 0 };
    static const uint8_t SIG[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    bput(&png, SIG, 8);
    uint8_t ihdr[13] = { 0, 0, 0, 0, 0, 0, 0, 0, (uint8_t)depth, (uint8_t)ctype, 0, 0, (uint8_t)interlace };
    put_be32(ihdr, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    chunk(&png, "IHDR", ihdr, 13);
    if (plte) chunk(&png, "PLTE", plte, (size_t)n_plte * 3);
    if (trns) chunk(&png, "tRNS", trns, (size_t)n_trns);
    for (int ps = 0; ps < (interlace ? 7 : 1); ps++) {
        int x0 = interlace ? PX[ps] : 0, y0 = interlace ? PY[ps] : 0, dx = interlace ? DX[ps] : 1, dy = interlace ? DY[ps] : 1;
        int pw = (w - x0 + dx - 1) / dx, ph = (h - y0 + dy - 1) / dy;
        if (pw <= 0 || ph <= 0) continue;
        int *sub = (int *)malloc(sizeof(int) * (size_t)pw * ph * chans);
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++)
                for (int c = 0; c < chans; c++)
                    sub[((size_t)y * pw + x) * chans + c] = s[((size_t)(y0 + y * dy) * w + (x0 + x * dx)) * chans + c];
        int row_bytes;
        uint8_t *rows = pack(sub, pw, ph, chans, depth, &row_bytes);
        filter_rows(&raw, rows, row_bytes, ph, bpp, ps);
        free(rows);
        free(sub);
    }
    Bytes z = { 0 };
    zlib_stored(&z, raw.b, raw.n);
    /* Two IDAT chunks: the decoder must join them */
    chunk(&png, "IDAT", z.b, z.n / 2);
    chunk(&png, "IDAT", z.b + z.n / 2, z.n - z.n / 2);
    chunk(&png, "IEND", NULL, 0);
    free(raw.b);
    free(z.b);
    return png;
}

/* The decoded picture against the expected 8-bit RGB, within tol */
static void expect(const char *name, const uint8_t *got, int gw, int gh, const uint8_t *want, int w, int h, int tol, double mean_tol) {
    CHECK(got != NULL, "%s: not decoded", name);
    if (!got) return;
    CHECK(gw == w && gh == h, "%s: %dx%d, not %dx%d", name, gw, gh, w, h);
    if (gw != w || gh != h) return;
    int worst = 0, wi = 0;
    double sum = 0;
    for (int i = 0; i < w * h * 3; i++) {
        int d = abs((int)got[i] - (int)want[i]);
        sum += d;
        if (d > worst) { worst = d; wi = i; }
    }
    CHECK(worst <= tol && sum / (w * h * 3) <= mean_tol, "%s: off by up to %d (pixel %d,%d: %d, not %d), %.2f on average",
          name, worst, (wi / 3) % w, (wi / 3) / w, got[wi], want[wi], sum / (w * h * 3));
}

static void png_kinds(void) {
    const int w = 13, h = 11;   /* odd sizes: partial bytes and short Adam7 passes */
    const int BG[3] = { (int)((C_SCREEN >> 16) & 255), (int)((C_SCREEN >> 8) & 255), (int)(C_SCREEN & 255) };
    int *s = (int *)malloc(sizeof(int) * w * h * 4);
    uint8_t *want = (uint8_t *)malloc((size_t)w * h * 3);
    char name[64];
    for (int interlace = 0; interlace <= 1; interlace++) {
        /* Gray in every depth */
        static const int DEPTHS[5] = { 1, 2, 4, 8, 16 };
        for (int di = 0; di < 5; di++) {
            int depth = DEPTHS[di], top = (1 << depth) - 1;
            for (int i = 0; i < w * h; i++) {
                s[i] = (i * 7 + i / w) % (top + 1);
                want[i * 3] = want[i * 3 + 1] = want[i * 3 + 2] = (uint8_t)(depth == 16 ? s[i] >> 8 : s[i] * 255 / top);
            }
            Bytes png = make_png(s, w, h, 0, depth, interlace, NULL, 0, NULL, 0);
            int gw = 0, gh = 0;
            uint8_t *got = png_decode(png.b, png.n, &gw, &gh);
            snprintf(name, sizeof(name), "gray %d-bit%s", depth, interlace ? " Adam7" : "");
            expect(name, got, gw, gh, want, w, h, 0, 0);
            free(got);
            free(png.b);
        }
        /* RGB at 8 and 16 bits */
        for (int depth = 8; depth <= 16; depth += 8) {
            for (int i = 0; i < w * h; i++)
                for (int c = 0; c < 3; c++) {
                    int v = (i * (c + 3) * 5 + c * 40) % 256;
                    s[i * 3 + c] = depth == 16 ? v * 257 : v;
                    want[i * 3 + c] = (uint8_t)v;
                }
            Bytes png = make_png(s, w, h, 2, depth, interlace, NULL, 0, NULL, 0);
            int gw = 0, gh = 0;
            uint8_t *got = png_decode(png.b, png.n, &gw, &gh);
            snprintf(name, sizeof(name), "RGB %d-bit%s", depth, interlace ? " Adam7" : "");
            expect(name, got, gw, gh, want, w, h, 0, 0);
            free(got);
            free(png.b);
        }
        /* RGBA and gray + alpha: blended onto the screen color */
        for (int ctype = 4; ctype <= 6; ctype += 2) {
            int chans = ctype == 4 ? 2 : 4;
            for (int i = 0; i < w * h; i++) {
                int a = (i % 3 == 0) ? 255 : (i % 3 == 1) ? 0 : 128;
                int v[3] = { (i * 11) % 256, (i * 13) % 256, (i * 17) % 256 };
                if (ctype == 4) v[1] = v[2] = v[0];
                for (int c = 0; c < chans - 1; c++) s[i * chans + c] = v[c];
                s[i * chans + chans - 1] = a;
                for (int c = 0; c < 3; c++) want[i * 3 + c] = (uint8_t)((v[c] * a + BG[c] * (255 - a)) / 255);
            }
            Bytes png = make_png(s, w, h, ctype, 8, interlace, NULL, 0, NULL, 0);
            int gw = 0, gh = 0;
            uint8_t *got = png_decode(png.b, png.n, &gw, &gh);
            snprintf(name, sizeof(name), "%s%s", ctype == 4 ? "gray + alpha" : "RGBA", interlace ? " Adam7" : "");
            expect(name, got, gw, gh, want, w, h, 0, 0);
            free(got);
            free(png.b);
        }
        /* A palette of 16 at 4 bits, with transparency for the first entry */
        uint8_t plte[16 * 3], trns[1] = { 0 };
        for (int i = 0; i < 16; i++) { plte[i * 3] = (uint8_t)(i * 16); plte[i * 3 + 1] = (uint8_t)(255 - i * 16); plte[i * 3 + 2] = (uint8_t)(i * 5); }
        for (int i = 0; i < w * h; i++) {
            s[i] = (i * 5) % 16;
            for (int c = 0; c < 3; c++) want[i * 3 + c] = s[i] ? plte[s[i] * 3 + c] : (uint8_t)BG[c];
        }
        Bytes png = make_png(s, w, h, 3, 4, interlace, plte, 16, trns, 1);
        int gw = 0, gh = 0;
        uint8_t *got = png_decode(png.b, png.n, &gw, &gh);
        snprintf(name, sizeof(name), "palette 4-bit%s", interlace ? " Adam7" : "");
        expect(name, got, gw, gh, want, w, h, 0, 0);
        free(got);
        free(png.b);
    }
    free(s);
    free(want);

    /* Noise, 64 x 64: every filter meets ties and wrap-arounds, Paeth's included */
    const int nw = 64, nh = 64;
    int *ns = (int *)malloc(sizeof(int) * nw * nh * 3);
    uint8_t *nwant = (uint8_t *)malloc((size_t)nw * nh * 3);
    uint32_t seed = 99;
    for (int i = 0; i < nw * nh * 3; i++) {
        seed = seed * 1664525u + 1013904223u;
        ns[i] = (int)((seed >> 24) & 0xF0) | (int)(seed >> 30);   /* few distinct values: many ties */
        nwant[i] = (uint8_t)ns[i];
    }
    Bytes png = make_png(ns, nw, nh, 2, 8, 0, NULL, 0, NULL, 0);
    int gw = 0, gh = 0;
    uint8_t *got = png_decode(png.b, png.n, &gw, &gh);
    expect("RGB noise", got, gw, gh, nwant, nw, nh, 0, 0);
    free(got);
    free(png.b);
    free(ns);
    free(nwant);
}

/* A file from tests/data, which make test runs beside */
static uint8_t *load(const char *name, size_t *len) {
    char path[256];
    snprintf(path, sizeof(path), "tests/data/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) { CHECK(0, "cannot open %s", path); return NULL; }
    uint8_t *d = (uint8_t *)malloc(1 << 20);
    *len = fread(d, 1, 1 << 20, f);
    fclose(f);
    return d;
}

/* The gradient the files were made from: 40 x 24, r = 6x, g = 10y, b = 4(x + y) */
static void gradient_files(void) {
    const int w = 40, h = 24;
    uint8_t want[40 * 24 * 3], gray[40 * 24 * 3];
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *o = want + (y * w + x) * 3, *g = gray + (y * w + x) * 3;
            o[0] = (uint8_t)(x * 6); o[1] = (uint8_t)(y * 10); o[2] = (uint8_t)((x + y) * 4);
            g[0] = g[1] = g[2] = (uint8_t)lround(0.2126 * o[0] + 0.7152 * o[1] + 0.0722 * o[2]);
        }
    static const struct { const char *file; int tol; double mean; int gray, ref_tol; double ref_mean; } F[4] = {
        { "grad.png", 0, 0, 0, 0, 0 },                 /* deflate with Huffman codes, lossless */
        { "grad_base444.jpg", 10, 2.0, 0, 2, 0.5 },    /* baseline JPEG, full color resolution */
        { "grad_prog420.jpg", 24, 4.0, 0, 24, 3.0 },   /* progressive, color at half resolution */
        { "grad_gray.jpg", 6, 1.5, 1, 2, 0.5 },        /* one component */
    };
    for (int i = 0; i < 4; i++) {
        size_t len = 0;
        uint8_t *d = load(F[i].file, &len);
        if (!d) continue;
        int gw = 0, gh = 0;
        int is_png = len > 4 && d[0] == 0x89;
        uint8_t *got = is_png ? png_decode(d, len, &gw, &gh) : jpeg_decode(d, len, &gw, &gh);
        expect(F[i].file, got, gw, gh, F[i].gray ? gray : want, w, h, F[i].tol, F[i].mean);
        /* ... and, closer, against libjpeg's decode of the same file (made with ImageMagick) */
        if (!is_png) {
            char ref_name[64];
            snprintf(ref_name, sizeof(ref_name), "%.*s.rgb", (int)strlen(F[i].file) - 4, F[i].file);
            size_t ref_len = 0;
            uint8_t *ref = load(ref_name, &ref_len);
            CHECK(ref_len == (size_t)w * h * 3, "%s: %zu bytes", ref_name, ref_len);
            if (ref && ref_len == (size_t)w * h * 3) expect(ref_name, got, gw, gh, ref, w, h, F[i].ref_tol, F[i].ref_mean);
            free(ref);
        }
        /* Cut short or damaged, a file must fail cleanly or decode, never crash */
        for (size_t cut = 8; cut < len; cut += len / 7 + 1) {
            int cw, chh;
            free(is_png ? png_decode(d, cut, &cw, &chh) : jpeg_decode(d, cut, &cw, &chh));
        }
        free(got);
        free(d);
    }
}

int main(void) {
    png_kinds();
    gradient_files();
    int w, h;
    CHECK(png_decode((const uint8_t *)"not a picture at all, not at all", 32, &w, &h) == NULL, "garbage is not a PNG");
    CHECK(jpeg_decode((const uint8_t *)"not a picture at all, not at all", 32, &w, &h) == NULL, "garbage is not a JPEG");
    return test_done("images");
}
