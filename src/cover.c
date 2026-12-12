/* Cover art: the picture embedded in the track or found beside it, redrawn as pixel art in the theme's palette */
#include "cover.h"
#include "gui.h"
#include "image.h"

AlbumArt g_albumart;

/* The theme's colors first; then a few neutrals and warm tones, so a cover keeps
 * its shapes and is still recognisably itself */
static const uint32_t ART_PALETTE[] = {
    C_SHADOW, C_VOID, C_PANEL, 0x101B48, C_SKY, 0x1F3676, C_BLUE_LO, C_PANEL_HI, C_RIM_LO, C_BLUE,
    C_MUTED, C_DIM, C_CYAN, C_RIM, C_ICE, C_WHITE,
    C_YELLOW_LO, C_YELLOW, C_YELLOW_HI, C_RED_LO, C_RED, C_PINK, 0xFFB6D0, C_LIME, 0x6E8E2C,
    0x241C2C, 0x4A3644, 0x7C5A5E, 0xB4887A, 0xE6C4A8, 0xC8642C, 0x38564C, 0x707C88, 0xB0B8C0
};
#define ART_COLORS ((int)(sizeof(ART_PALETTE) / sizeof(ART_PALETTE[0])))

/* The nearest palette color, weighing green most as the eye does */
static uint32_t art_nearest(int r, int g, int b) {
    long best = LONG_MAX;
    uint32_t pick = C_VOID;
    for (int i = 0; i < ART_COLORS; i++) {
        uint32_t c = ART_PALETTE[i];
        int dr = r - (int)(c >> 16 & 255), dg = g - (int)(c >> 8 & 255), db = b - (int)(c & 255);
        long d = 3L * dr * dr + 5L * dg * dg + 2L * db * db;
        if (d < best) { best = d; pick = c; }
    }
    return pick | 0xFF000000u;
}

/* Boil the middle square of the image down to n x n pixels: average, push the
 * contrast and color up so it survives the small size, then snap to the palette */
static void art_pixelate(const uint8_t *rgb, int w, int h, int n, uint32_t *out) {
    int side = (w < h) ? w : h, ox = (w - side) / 2, oy = (h - side) / 2;
    for (int y = 0; y < n; y++) {
        int y0 = oy + y * side / n, y1 = oy + (y + 1) * side / n;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < n; x++) {
            int x0 = ox + x * side / n, x1 = ox + (x + 1) * side / n;
            if (x1 <= x0) x1 = x0 + 1;
            long sum[3] = { 0, 0, 0 }, count = 0;
            for (int py = y0; py < y1; py++) {
                const uint8_t *row = rgb + ((size_t)py * w + x0) * 3;
                for (int px = x0; px < x1; px++, row += 3, count++) {
                    sum[0] += row[0];
                    sum[1] += row[1];
                    sum[2] += row[2];
                }
            }
            float r = (float)sum[0] / (float)count, g = (float)sum[1] / (float)count, b = (float)sum[2] / (float)count;
            float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            r = luma + (r - luma) * 1.25f;
            g = luma + (g - luma) * 1.25f;
            b = luma + (b - luma) * 1.25f;
            r = (r - 128.0f) * 1.1f + 128.0f;
            g = (g - 128.0f) * 1.1f + 128.0f;
            b = (b - 128.0f) * 1.1f + 128.0f;
            out[y * n + x] = art_nearest(clamp8(r), clamp8(g), clamp8(b));
        }
    }
}

/* Decode an image file's bytes (JPEG or PNG, told apart by content) for the window */
int art_set_image(const uint8_t *data, size_t len) {
    int w = 0, h = 0;
    uint8_t *rgb = jpeg_decode(data, len, &w, &h);
    if (!rgb) rgb = png_decode(data, len, &w, &h);
    if (!rgb) return 0;
    art_pixelate(rgb, w, h, ART_THUMB, g_albumart.thumb);
    art_pixelate(rgb, w, h, ART_BIG, g_albumart.big);
    free(rgb);
    return 1;
}

/* A picture beside the track when it has none of its own: read it whole, or NULL */
uint8_t *art_folder_image(const char *track_path, size_t *len, char *found, size_t found_max) {
    static const char *const NAMES[] = { "cover", "folder", "front", "album", "albumart" };
    const char *slash = strrchr(track_path, '/');
    char dir[1024];
    if (slash == track_path) snprintf(dir, sizeof(dir), "/");
    else snprintf(dir, sizeof(dir), "%.*s", slash ? (int)(slash - track_path) : 1, slash ? track_path : ".");
    DIR *d = opendir(dir);
    if (!d) return NULL;
    char best[256] = "";
    int best_rank = 99;
    struct dirent *e;
    while ((e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".png"))) continue;
        size_t stem = (size_t)(dot - e->d_name);
        for (int i = 0; i < 5 && i < best_rank; i++)
            if (strlen(NAMES[i]) == stem && !strncasecmp(e->d_name, NAMES[i], stem)) {
                best_rank = i;
                snprintf(best, sizeof(best), "%s", e->d_name);
            }
    }
    closedir(d);
    if (!best[0]) return NULL;
    int fn = (dir[0] == '/' && dir[1] == '\0') ? snprintf(found, found_max, "/%s", best)
                                               : snprintf(found, found_max, "%s/%s", dir, best);
    if (fn < 0 || (size_t)fn >= found_max) return NULL;
    int fd = open(found, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    uint8_t *data = NULL;
    size_t total = 0;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 64L * 1024 * 1024 &&
        (data = (uint8_t *)malloc((size_t)st.st_size))) {
        size_t want = (size_t)st.st_size;
        while (total < want) {
            ssize_t got = read(fd, data + total, want - total);
            if (got < 0) {
                if (errno == EINTR) continue;
                total = 0;
                break;
            }
            if (got == 0) break;
            total += (size_t)got;
        }
        if (total != want) { free(data); data = NULL; total = 0; }
    }
    close(fd);
    *len = data ? total : 0;
    return data;
}

