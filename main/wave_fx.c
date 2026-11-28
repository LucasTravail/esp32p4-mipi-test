// "Shockwave" effect shown when a phone connects (and a short collapsing version when it leaves). Rendered procedurally, row by row, straight
// into the display writer (main.c wave_play), so it does not go through LVGL: no layers, no invalidation, no tearing, and the frame rate is
// whatever the panel link allows (about 30 fps).
//
// Look: black background, a bright electric-blue energy core, and three shock rings leaving the centre one after the other. Each ring has
//   * a razor thin white-cyan leading edge,
//   * a long inner trail made of fine ripples that fade away (alien "interference" lines),
//   * an outline that is not a circle: the radius is bent by three rotating harmonics of the angle, strongest in the middle of the flight,
//   * a soft outer glow.
// A little animated grain shimmers over the lit areas and dithers the gradients; everything fades to black at the end.
//
// Per pixel the work is: 2 table reads (radius, angle) + 3 ring profile lookups + 1 palette lookup. The radius / angle tables (650 KB) are
// built once in PSRAM.
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "esp_heap_caps.h"

#define W 466
#define H 466
#define NRING 3
#define HW 234                       // the effect is computed on a 234 x 234 grid (every second pixel) and interpolated up to 466 x 466
#define RMAX 335.0f                   // px: a ring ends beyond the corners of the round screen

static uint16_t *s_rq;                // radius * 4 for every pixel
static uint8_t *s_ang;                // angle index 0..255 for every pixel
static uint8_t s_prof[1024];          // ring profile, index = (pixel radius - ring radius) in 1/4 px + 512
static uint16_t s_pal[2][256];        // intensity -> RGB565 (0 = connect: blue / cyan, 1 = disconnect: dim steel)
static uint8_t s_orb[256];            // core glow by radius in px

// per frame
static int16_t s_R[NRING][256];       // ring radius (1/4 px) for each of the 256 angle sectors
static int s_amp[NRING];              // ring brightness 0..256
static uint8_t s_orb_f[256];          // core glow for this frame
static int s_fade = 256, s_frame, s_pal_sel;

static uint16_t rgb565(int r, int g, int b)
{
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void build_palettes(void)
{
    // anchors: intensity, r, g, b
    static const int a0[][4] = { {0, 0, 0, 0}, {30, 0, 4, 40}, {80, 0, 28, 140}, {130, 0, 80, 255}, {185, 0, 190, 255}, {230, 140, 235, 255}, {255, 255, 255, 255} };
    static const int a1[][4] = { {0, 0, 0, 0}, {40, 6, 10, 24}, {100, 28, 50, 90}, {160, 70, 110, 170}, {220, 170, 200, 230}, {255, 255, 255, 255} };
    for (int p = 0; p < 2; p++) {
        const int (*a)[4] = p ? a1 : a0;
        const int n = p ? 6 : 7;
        for (int i = 0; i < 256; i++) {
            int k = 0;
            while (k < n - 2 && i > a[k + 1][0]) k++;
            const float t = (float)(i - a[k][0]) / (float)(a[k + 1][0] - a[k][0]);
            const float tt = t < 0 ? 0 : (t > 1 ? 1 : t);
            s_pal[p][i] = rgb565((int)(a[k][1] + (a[k + 1][1] - a[k][1]) * tt), (int)(a[k][2] + (a[k + 1][2] - a[k][2]) * tt),
                                 (int)(a[k][3] + (a[k + 1][3] - a[k][3]) * tt));
        }
    }
}

static void build_profile(void)
{
    for (int i = 0; i < 1024; i++) {
        const float u = (float)(i - 512) / 4.0f;           // px: negative = inside the wave (behind its crest), positive = ahead of it
        float v = expf(-(u / 7.0f) * (u / 7.0f));          // a soft, wide crest
        if (u > 0) {
            const float g = 0.35f * expf(-u / 16.0f);       // faint swell ahead of the crest
            if (g > v) v = g;
        } else {
            const float au = -u;
            const float ripple = 0.70f + 0.30f * cosf(au * 6.2831853f / 15.0f);       // a few fine ripples behind the crest
            const float tr = 0.50f * expf(-au / 55.0f) * ripple;
            if (tr > v) v = tr;
        }
        s_prof[i] = (uint8_t)(v * 255.0f + 0.5f);
    }
}

void wave_init(void)
{
    if (s_rq) return;
    s_rq = heap_caps_malloc((size_t)HW * HW * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ang = heap_caps_malloc((size_t)HW * HW, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rq || !s_ang) { s_rq = NULL; return; }
    for (int j = 0; j < HW; j++) {
        for (int i = 0; i < HW; i++) {
            const float dx = (float)(2 * i) - (W - 1) / 2.0f, dy = (float)(2 * j) - (H - 1) / 2.0f;     // grid point (i, j) sits on pixel (2i, 2j)
            s_rq[j * HW + i] = (uint16_t)(sqrtf(dx * dx + dy * dy) * 4.0f + 0.5f);
            int a = (int)((atan2f(dy, dx) + 3.14159265f) * (256.0f / 6.2831853f));
            s_ang[j * HW + i] = (uint8_t)(a & 255);
        }
    }
    build_profile();
    build_palettes();
    for (int r = 0; r < 256; r++) {
        const float u = (float)r / 15.0f;
        s_orb[r] = (uint8_t)(255.0f * expf(-u * u) * 0.95f);       // tight bright core
    }
}

float wave_duration(int mode)
{
    return mode ? 1.1f : 1.7f;
}

// mode 0: connect (rings leave the centre), 1: disconnect (rings come back to it, dimmer, shorter)
int wave_begin_frame(float t, int mode)
{
    if (!s_rq) return 0;
    const float dur = wave_duration(mode);
    const float life = mode ? 0.85f : 1.45f;
    const float start[NRING] = { 0.0f, 99.0f, 99.0f };           // one wave only
    s_pal_sel = mode;
    for (int k = 0; k < NRING; k++) {
        const float tk = t - start[k] * (mode ? 0.6f : 1.0f);
        if (tk < 0 || tk > life) { s_amp[k] = 0; continue; }
        const float p = tk / life;
        const float ease = 1.0f - (1.0f - p) * (1.0f - p) * (1.0f - p);           // fast start, gentle arrival
        const float rb = mode ? (1.0f - ease) * RMAX : ease * RMAX;
        const float bend = (mode ? 6.0f : 14.0f) * powf(sinf(3.14159265f * p), 0.8f);     // the outline is deformed most in the middle of the flight
        for (int a = 0; a < 256; a++) {
            const float th = (float)a * (6.2831853f / 256.0f);
            const float shape = 0.55f * sinf(3.0f * th + 2.1f * t + (float)k * 1.7f) + 0.30f * sinf(5.0f * th - 3.0f * t + (float)k)
                              + 0.15f * sinf(8.0f * th + 4.3f * t);
            s_R[k][a] = (int16_t)((rb + bend * shape) * 4.0f);
        }
        float amp = (1.0f - powf(p, 1.8f)) * (p < 0.06f ? p / 0.06f : 1.0f);
        if (mode) amp *= 0.7f;
        s_amp[k] = (int)(amp * 256.0f);
    }
    // the core: swells, breathes, then goes out
    float cs = 0.0f;                                  // no central glow: the measurement must stay clean
    const float tail = dur - t;
    s_fade = (tail < 0.30f ? (int)(200.0f * (tail < 0 ? 0 : tail / 0.30f)) : 200);        // 200/256: the crest never burns out to white
    for (int r = 0; r < 256; r++) s_orb_f[r] = (uint8_t)(s_orb[r] * cs);
    s_frame++;
    return 1;
}

// one grid row (HW samples)
static void grid_row(uint16_t *out, int j)
{
    const uint16_t *rq = s_rq + j * HW;
    const uint8_t *an = s_ang + j * HW;
    const uint16_t *pal = s_pal[s_pal_sel];
    static const int8_t bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    const int fy = (j + s_frame) & 3, fshift = s_frame * 3;
    const int a0 = s_amp[0], a1 = s_amp[1], a2 = s_amp[2];
    const int16_t *R0 = s_R[0], *R1 = s_R[1], *R2 = s_R[2];
    for (int x = 0; x < HW; x++) {
        const int r = rq[x], a = an[x];
        int I = 0;
        if (a0) { const int d = r - R0[a] + 512; if ((unsigned)d < 1024u) I += (s_prof[d] * a0) >> 8; }
        if (a1) { const int d = r - R1[a] + 512; if ((unsigned)d < 1024u) I += (s_prof[d] * a1) >> 8; }
        if (a2) { const int d = r - R2[a] + 512; if ((unsigned)d < 1024u) I += (s_prof[d] * a2) >> 8; }
        const int ro = r >> 2;
        if (ro < 256) I += s_orb_f[ro];
        if (I) {
            const int n = bayer[fy * 4 + ((x + fshift) & 3)] - 7;        // animated grain: shimmers over what is lit, dithers the gradients
            I += ((n * I) >> 6) + (n >> 3);
            I = (I * s_fade) >> 8;
            if (I > 255) I = 255;
            if (I < 0) I = 0;
        }
        out[x] = pal[I];
    }
}

#define AVG565(a, b) ((uint16_t)((((a) & 0xF7DE) >> 1) + (((b) & 0xF7DE) >> 1)))

// grid row -> full width row: every second pixel is a sample, the ones between are the average of their neighbours
static void widen(uint16_t *full, const uint16_t *g)
{
    for (int i = 0; i < HW - 1; i++) {
        full[2 * i] = g[i];
        full[2 * i + 1] = AVG565(g[i], g[i + 1]);
    }
    full[2 * (HW - 1)] = g[HW - 1];                      // x = 466 does not exist: the last pixel is 465
}

// Rows must be requested in order, y = 0 .. 465. Even rows come straight from the grid, odd rows are the average of the rows around them.
void wave_row(uint16_t *out, int y)
{
    static uint16_t g[HW], cur[HW * 2], nxt[HW * 2];
    static uint16_t *pc = cur, *pn = nxt;
    if (!s_rq) { memset(out, 0, W * 2); return; }
    if (y == 0) { pc = cur; pn = nxt; grid_row(g, 0); widen(pc, g); }
    if ((y & 1) == 0) {
        if (y > 0) { uint16_t *t = pc; pc = pn; pn = t; }       // the row computed for the odd line becomes the current one
        memcpy(out, pc, W * 2);
    } else {
        grid_row(g, (y + 1) / 2);
        widen(pn, g);
        for (int x = 0; x < W; x++) out[x] = AVG565(pc[x], pn[x]);
    }
}

// Whole frame at once (used by the render task, which prepares the next frame on the other core while the current one is being sent)
void wave_render_frame(uint16_t *buf, float t, int mode)
{
    if (!wave_begin_frame(t, mode)) { memset(buf, 0, (size_t)W * H * 2); return; }
    for (int y = 0; y < H; y++) wave_row(buf + y * W, y);
}

// Whole frame with the wave BEHIND the interface: ui is the live copy of the screen (RGB565). Where the interface is dark the wave shows
// through; the brighter the interface pixel (digits, gauge), the less of the wave is added, so nothing that matters is covered.
static inline uint16_t over(uint16_t ui, uint16_t wv)
{
    if (!wv) return ui;
    const int r5 = ui >> 11, g6 = (ui >> 5) & 63, b5 = ui & 31;
    int lum = g6;
    if (r5 * 2 > lum) lum = r5 * 2;
    if (b5 * 2 > lum) lum = b5 * 2;
    const int m = 63 - lum;                                   // 0..63: how much of the wave may show here
    int r = r5 + (((wv >> 11) * m) >> 6);
    int g = g6 + ((((wv >> 5) & 63) * m) >> 6);
    int b = b5 + (((wv & 31) * m) >> 6);
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void wave_render_over(uint16_t *buf, const uint16_t *ui, float t, int mode)
{
    static uint16_t row[W];
    if (!wave_begin_frame(t, mode)) { memcpy(buf, ui, (size_t)W * H * 2); return; }
    for (int y = 0; y < H; y++) {
        wave_row(row, y);
        const uint16_t *u = ui + y * W;
        uint16_t *o = buf + y * W;
        for (int x = 0; x < W; x++) o[x] = over(u[x], row[x]);
    }
}
