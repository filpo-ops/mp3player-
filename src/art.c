/* Procedural pixel art in the wallpaper palette: the spinning Earth, the lunar ground and the radio dish */
#include "art.h"

/* ----------------------------------------------------------------------------
 * Procedural pixel art in the wallpaper palette: the Earth (ordered-dithered), the
 * lunar ground and a radio dish (cel-shaded). Lucy's helmet is image data in pixel_art.h.
 * ------------------------------------------------------------------------- */

#define OPAQUE(c) (0xFF000000u | (uint32_t)(c))

/* Moonlit regolith and dish metal from highlight to shadow; Earth from night side to clouds */
static const uint32_t REGOLITH[6]   = { 0xDDE8FF, 0xA9B9DE, 0x7D8FC0, 0x56679C, 0x3A4778, 0x262F55 };
const uint32_t METAL[5]      = { 0xF2F8FF, 0xC9D8F2, 0x95A9D6, 0x6177B0, 0x34427A };
static const uint32_t OCEAN_RAMP[4] = { 0x0A1230, 0x0B2995, 0x1562E9, 0x378BE4 };
static const uint32_t CLOUD_RAMP[4] = { 0x14245C, 0x5C9EE6, 0x9FD8F6, 0xE9F4FC };

uint32_t g_dish[(DISH_W + 2) * (DISH_H + 2)];
int g_dish_led_x, g_dish_led_y;   /* the dish's beacon, in sprite pixels */
uint32_t g_ground[GROUND_W * GROUND_H];

/* Quantize v in [0,1] to 0..levels-1 with 4x4 ordered dithering */
static int dither_level(float v, int x, int y, int levels) {
    float t = (BAYER4[y & 3][x & 3] + 0.5f) / 16.0f, q = v * (levels - 1);
    int i = (int)q;
    if (q - i > t) i++;
    return i < levels - 1 ? i : levels - 1;
}

/* Copy a w x h bitmap into dst, (w + 2) x (h + 2), ringed by a 1-pixel dark outline */
static void art_outline(const uint32_t *src, int w, int h, uint32_t *dst) {
    memset(dst, 0, sizeof(uint32_t) * (size_t)((w + 2) * (h + 2)));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (src[y * w + x])
                for (int i = 0; i < 9; i++) {
                    uint32_t *d = &dst[(y + i / 3) * (w + 2) + x + i % 3];
                    if (!*d) *d = OPAQUE(C_OUTLINE);
                }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (src[y * w + x]) dst[(y + 1) * (w + 2) + x + 1] = src[y * w + x];
}

static float art_hash(int x, int y, int z) {
    uint32_t h = (uint32_t)x * 0x8DA6B343u ^ (uint32_t)y * 0xD8163841u ^ (uint32_t)z * 0xCB1AB31Fu;
    h ^= h >> 15; h *= 0x2C1B3C6Du;
    h ^= h >> 12; h *= 0x297A2D39u;
    h ^= h >> 15;
    return (float)(h & 0xFFFFFF) / 16777215.0f;
}

/* Value noise on a 3D lattice, smoothly interpolated */
static float art_noise(float px, float py, float pz) {
    int ix = (int)floorf(px), iy = (int)floorf(py), iz = (int)floorf(pz);
    float f[3] = { px - ix, py - iy, pz - iz }, s[3], total = 0.0f;
    for (int i = 0; i < 3; i++) s[i] = f[i] * f[i] * (3 - 2 * f[i]);
    for (int c = 0; c < 8; c++) {
        int cx = c & 1, cy = (c >> 1) & 1, cz = c >> 2;
        total += art_hash(ix + cx, iy + cy, iz + cz) *
                 (cx ? s[0] : 1 - s[0]) * (cy ? s[1] : 1 - s[1]) * (cz ? s[2] : 1 - s[2]);
    }
    return total;
}

/* The small dithered Earth reflected in the visor. The cloud field is sampled
 * on a sphere turned by spin radians about the vertical axis, so it rotates
 * under fixed sunlight while its silhouette (the window shape) stays put. */
void art_earth(float spin, uint32_t out[(EARTH_D + 2) * (EARTH_D + 2)]) {
    static const float L[3] = { -0.62f, -0.55f, 0.56f };
    uint32_t spr[EARTH_D * EARTH_D];
    float cs = cosf(spin), sn = sinf(spin), r = EARTH_D / 2.0f;
    for (int y = 0; y < EARTH_D; y++) {
        for (int x = 0; x < EARTH_D; x++) {
            float nx = (x + 0.5f - r) / r, ny = (y + 0.5f - r) / r, d2 = nx * nx + ny * ny;
            if (d2 > 1.0f) { spr[y * EARTH_D + x] = 0; continue; }
            float nz = sqrtf(1.0f - d2);
            float lit = fmaxf(0.0f, nx * L[0] + ny * L[1] + nz * L[2]);
            float rx = nx * cs + nz * sn, rz = nz * cs - nx * sn;
            float n = art_noise(rx * 3.2f + 4, ny * 3.2f + 4, rz * 3.2f + 4) * 0.65f +
                      art_noise(rx * 7.0f + 9, ny * 7.0f + 9, rz * 7.0f + 9) * 0.35f;
            const uint32_t *ramp = (n > 0.52f) ? CLOUD_RAMP : OCEAN_RAMP;
            uint32_t c = ramp[dither_level(fminf(1.0f, lit * 1.25f), x, y, 4)];
            if (d2 > 0.86f && nx + ny < -0.2f) c = C_CYAN; /* atmosphere on the sunlit rim */
            spr[y * EARTH_D + x] = OPAQUE(c);
        }
    }
    art_outline(spr, EARTH_D, EARTH_D, out);
}

/* Cel-shaded line between two points, one pixel wide */
static void art_line(uint32_t *spr, int w, int h, float x0, float y0, float x1, float y1, uint32_t c) {
    int steps = (int)(fmaxf(fabsf(x1 - x0), fabsf(y1 - y0)) * 2.0f) + 1;
    for (int i = 0; i <= steps; i++) {
        int x = (int)floorf(x0 + (x1 - x0) * i / steps), y = (int)floorf(y0 + (y1 - y0) * i / steps);
        if (x >= 0 && x < w && y >= 0 && y < h) spr[y * w + x] = OPAQUE(c);
    }
}

/* A small radio dish standing on the horizon, aimed up-left at the Earth: flat
 * metal shading, a back shell for depth, a feed arm with a beacon on its tip */
void art_dish(void) {
    static uint32_t spr[DISH_W * DISH_H];
    memset(spr, 0, sizeof(spr));
    const float fx = -0.7071f, fy = -0.7071f; /* the dish's axis, pointing at the Earth */
    const float ux = 0.7071f, uy = -0.7071f;  /* along the rim: 45 degrees steps cleanly in pixels */
    const float cx = 11.0f, cy = 8.0f, a = 8.6f, b = 3.3f;

    /* Mount: a squat base on the ground and a post up to the back of the dish */
    for (int y = DISH_H - 3; y < DISH_H; y++)
        for (int x = 8; x < 19; x++)
            spr[y * DISH_W + x] = OPAQUE(y == DISH_H - 3 ? METAL[1] : x < 10 ? METAL[2] : METAL[3]);
    for (int y = 10; y < DISH_H - 3; y++) {
        spr[y * DISH_W + 13] = OPAQUE(METAL[2]);
        spr[y * DISH_W + 14] = OPAQUE(METAL[4]);
    }
    /* Back shell, then the bowl's inside, brightest where it faces the light */
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < DISH_H; y++) {
            for (int x = 0; x < DISH_W; x++) {
                float px = x + 0.5f - cx, py = y + 0.5f - cy;
                float u = (px * ux + py * uy) / a, v = (px * fx + py * fy) / b;
                if (pass == 0) v += 0.6f;       /* the shell sits behind the rim */
                if (u * u + v * v > 1.0f) continue;
                float r = u * u + v * v;
                int c = (pass == 0) ? 4 : (r > 0.62f) ? ((u < 0.25f) ? 0 : 1) : (u + v * 0.4f < -0.2f) ? 1 : (u + v * 0.4f < 0.4f) ? 2 : 3;
                spr[y * DISH_W + x] = OPAQUE(METAL[c]);
            }
        }
    }
    /* Feed arm from the bowl's centre out along its axis, horn and beacon at the tip */
    float tx = cx + fx * 7.0f, ty = cy + fy * 7.0f;
    art_line(spr, DISH_W, DISH_H, cx, cy, tx, ty, METAL[4]);
    int hx = (int)tx, hy = (int)ty;
    spr[hy * DISH_W + hx] = OPAQUE(METAL[1]);
    spr[hy * DISH_W + hx + 1] = OPAQUE(METAL[3]);
    g_dish_led_x = hx;       /* the beacon blinks above the horn, drawn every frame */
    g_dish_led_y = hy - 1;
    spr[g_dish_led_y * DISH_W + g_dish_led_x] = OPAQUE(METAL[3]);
    art_outline(spr, DISH_W, DISH_H, g_dish);
}

/* Height of the horizon line at x, in art pixels from the strip's top */
static int ground_top(int x) {
    return (int)lroundf(4.2f + 1.3f * sinf(x * 0.027f + 1.3f) + 1.0f * sinf(x * 0.071f + 4.1f) + 0.6f * sinf(x * 0.163f + 0.7f));
}

/* The lunar horizon along the bottom of the panel: a rim-lit skyline over flat
 * shading bands, craters seen at a grazing angle, scattered pebbles */
void art_ground(void) {
    memset(g_ground, 0, sizeof(g_ground));
    for (int x = 0; x < GROUND_W; x++) {
        int top = ground_top(x), falls = ground_top(x + 1) > ground_top(x - 1);
        for (int y = top; y < GROUND_H; y++) {
            int d = y - top;
            int c = (d == 0) ? (falls ? 1 : 0) : (d == 1) ? 1 : (d <= 3) ? 2 : (d <= 6) ? 3 : 4;
            if ((d == 2 || d == 4 || d == 7) && ((x + y) & 1)) c--; /* one checkered row per band edge */
            g_ground[y * GROUND_W + x] = OPAQUE(REGOLITH[c]);
        }
    }
    /* Craters: a dark bowl shaded under its far wall, the near lip bright */
    static const int CRATERS[6][2] = { { 28, 6 }, { 86, 3 }, { 140, 8 }, { 197, 4 }, { 252, 6 }, { 318, 3 } };
    for (int k = 0; k < 6; k++) {
        int cx = CRATERS[k][0], rx = CRATERS[k][1], ry = (rx > 4) ? 2 : 1;
        int cy = ground_top(cx) + 4 + rx / 3;
        for (int y = cy - ry - 1; y <= cy + ry + 1; y++) {
            for (int x = cx - rx - 2; x <= cx + rx + 2; x++) {
                if (x < 0 || x >= GROUND_W || y < 0 || y >= GROUND_H || y < ground_top(x) + 1) continue;
                float dx = x + 0.5f - cx, dy = y + 0.5f - cy, e = dx * dx / (rx * rx) + dy * dy / (ry * ry);
                int c = -1;
                if (e <= 1.0f) c = (dy < 0.0f) ? 5 : (dx > rx * 0.3f) ? 3 : 4;   /* shadow under the far wall */
                else if (e <= 2.2f && dy > 0.0f) c = (dx < rx * 0.6f) ? 0 : 1;  /* the near lip catches the light */
                if (c >= 0) g_ground[y * GROUND_W + x] = OPAQUE(REGOLITH[c]);
            }
        }
    }
    /* Pebbles: a lit pixel, a shaded one, and the shadow they cast */
    uint32_t seed = 5;
    for (int i = 0; i < GROUND_W / 14; i++) {
        seed = seed * 1664525u + 1013904223u;
        int px = 2 + (int)((seed >> 8) % (GROUND_W - 6));
        seed = seed * 1664525u + 1013904223u;
        int py = ground_top(px) + 3 + (int)((seed >> 8) % 6);
        if (py + 1 >= GROUND_H || g_ground[py * GROUND_W + px] != OPAQUE(REGOLITH[py - ground_top(px) <= 3 ? 2 : py - ground_top(px) <= 6 ? 3 : 4])) continue;
        g_ground[py * GROUND_W + px] = OPAQUE(REGOLITH[0]);
        g_ground[py * GROUND_W + px + 1] = OPAQUE(REGOLITH[3]);
        g_ground[(py + 1) * GROUND_W + px + 1] = OPAQUE(REGOLITH[5]);
    }
}
