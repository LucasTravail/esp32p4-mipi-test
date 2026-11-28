// Smartwatch-style side screens of the caliper UI: apps (swipe left), control centre (swipe up), notifications (swipe down)
// and widgets (swipe right). Mostly decorative for now. They are rendered once into PSRAM images by the swipe navigation in
// main.c, so the transitions are smooth whatever is in them; once a screen is open LVGL runs it live (taps, scrolling).
// Only plain ASCII text: the built-in Montserrat fonts have no accented letters.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "lvgl.h"

void ui_beep(unsigned hz, unsigned ms);   // c2.c: short buzzer sound, played from its own task
void encoder_zero(void);                  // encoder.c
extern volatile int g_unit_inch;          // main.c: 0 = mm, 1 = inch
extern volatile int g_sound_muted;        // c2.c: 1 = buzzer silent

#define COL_CARD      0x1F2333
#define COL_CARD_DOWN 0x343A55
#define COL_CARD_SEL  0x3A4470   // highlighted (centred) app pill
#define COL_DIM       0x8A8FA3

// Background: vertical gradient from `top` to black, pre-rendered into a 466 x 466 RGB565 image WITH ORDERED DITHERING. A plain 16-bit
// gradient of a dark colour has only a handful of levels and shows steps; the 8x8 Bayer pattern mixes the two nearest levels instead.
// One image (434 KB, in PSRAM) per screen colour, built once.
const lv_image_dsc_t *ui_bg_dithered(uint32_t top)
{
    static lv_image_dsc_t dsc[8];
    static int n;
    static const uint8_t bayer[8][8] = {
        { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26}, {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
        { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25}, {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21},
    };
    if (n >= 8) return NULL;
    const int W = 466, H = 466;
    uint16_t *buf = heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return NULL;
    const float cr = (float)((top >> 16) & 0xFF), cg = (float)((top >> 8) & 0xFF), cb = (float)(top & 0xFF);
    for (int y = 0; y < H; y++) {
        const float k = 1.0f - (float)y / (float)(H - 1);              // 1 at the top, 0 at the bottom (black)
        const float r = cr * k * 31.0f / 255.0f, g = cg * k * 63.0f / 255.0f, b = cb * k * 31.0f / 255.0f;
        for (int x = 0; x < W; x++) {
            const float t = ((float)bayer[y & 7][x & 7] + 0.5f) / 64.0f;
            int ri = (int)(r + t), gi = (int)(g + t), bi = (int)(b + t);
            if (ri > 31) ri = 31;
            if (gi > 63) gi = 63;
            if (bi > 31) bi = 31;
            buf[y * W + x] = (uint16_t)((ri << 11) | (gi << 5) | bi);
        }
    }
    lv_image_dsc_t *d = &dsc[n++];
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = W;
    d->header.h = H;
    d->header.stride = W * 2;
    d->data_size = (uint32_t)W * H * 2;
    d->data = (const uint8_t *)buf;
    return d;
}

static lv_obj_t *base_screen(uint32_t top, const char *title)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    if (top) {                                              // top = 0: plain black, like the main (gauge) screen
        const lv_image_dsc_t *bg = ui_bg_dithered(top);
        if (bg) lv_obj_set_style_bg_image_src(scr, bg, 0);
    }
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    if (title) {
        lv_obj_t *t = lv_label_create(scr);
        lv_label_set_text(t, title);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
        lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 36);
    }
    return scr;
}

static lv_obj_t *card(lv_obj_t *parent, int w, int h, uint32_t col)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, h / 2, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *round_icon(lv_obj_t *parent, int d, uint32_t col, const char *sym)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_size(c, d, d);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_all(c, 0, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);   // taps go to the parent
    lv_obj_t *l = lv_label_create(c);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_center(l);
    return c;
}

// ---- Apps (swipe left): a curved, snapping list of round-icon pills, each plays its own note when tapped ----
#define APP_W 350   // app pill size (a bit bigger: easier to hit)
#define APP_H 94
void qc_app_open(void);   // app_qc.c
typedef struct { const char *name; const char *sym; uint32_t col; unsigned hz; void (*open)(void); } app_t;
static const app_t k_apps[] = {
    { "Qualite",  LV_SYMBOL_OK,       0x00C7BE, 523, qc_app_open },     // quality control against a reference piece
    { "Musique",  LV_SYMBOL_AUDIO,    0xFF2D55, 587 },
    { "Photos",   LV_SYMBOL_IMAGE,    0xAF52DE, 659 },
    { "Meteo",    LV_SYMBOL_TINT,     0x32ADE6, 784 },
    { "Sante",    LV_SYMBOL_CHARGE,   0x34C759, 880 },
    { "Carte",    LV_SYMBOL_GPS,      0x30B0C7, 1047 },
    { "Messages", LV_SYMBOL_BELL,     0xFFCC00, 1175 },
    { "Reglages", LV_SYMBOL_SETTINGS, 0x8E8E93, 1319 },
};

static void app_click_cb(lv_event_t *e)
{
    const app_t *a = (const app_t *)lv_event_get_user_data(e);
    ui_beep(a->hz, 70);
    if (a->open) a->open();
}

// Curved scrolling: while the list scrolls, every pill is shifted to the right by the same amount as the round screen's left edge
// at its height, so the pills follow the curve of the display. x = R - sqrt(R^2 - d^2), d = distance from the vertical centre.
static void apps_scroll_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_target_obj(e);
    lv_area_t la;
    lv_obj_get_coords(list, &la);
    const int cy = (la.y1 + la.y2) / 2;
    const float R = 430.0f;                                 // radius of the curve: 233 would follow the screen edge exactly, bigger = gentler arc
    uint32_t n = lv_obj_get_child_count(list);
    uint32_t best = 0;
    float best_d = 1e9f;
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        lv_area_t ca;
        lv_obj_get_coords(c, &ca);
        float d = fabsf((float)((ca.y1 + ca.y2) / 2 - cy));
        if (d < best_d) { best_d = d; best = i; }
        if (d > R - 1.0f) d = R - 1.0f;
        int x = (int)(R - sqrtf(R * R - d * d) + 0.5f);
        if (lv_obj_get_style_translate_x(c, 0) != x) lv_obj_set_style_translate_x(c, x, 0);
    }
    for (uint32_t i = 0; i < n; i++) {                      // the pill nearest to the middle is highlighted: it is the one a tap will pick
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        lv_color_t want = lv_color_hex(i == best ? COL_CARD_SEL : COL_CARD);
        if (!lv_color_eq(lv_obj_get_style_bg_color(c, 0), want)) lv_obj_set_style_bg_color(c, want, 0);
    }
}

lv_obj_t *watch_screen_apps(void)
{
    lv_obj_t *scr = base_screen(0x000000, NULL);             // black: same look as the main screen
    lv_obj_t *list = lv_obj_create(scr);                    // full-screen scroller, its pills curve along the edge of the display
    lv_obj_set_size(list, 466, 466);
    lv_obj_center(list);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_style_pad_left(list, 30, 0);
    lv_obj_set_style_pad_right(list, 0, 0);
    lv_obj_set_style_pad_top(list, (466 - APP_H) / 2, 0);   // first and last pill can reach the centre
    lv_obj_set_style_pad_bottom(list, (466 - APP_H) / 2, 0);
    lv_obj_set_style_pad_row(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scroll_snap_y(list, LV_SCROLL_SNAP_CENTER);   // like a wheel: the nearest pill stops in the middle
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    for (size_t i = 0; i < sizeof(k_apps) / sizeof(k_apps[0]); i++) {
        const app_t *a = &k_apps[i];
        lv_obj_t *p = card(list, APP_W, APP_H, COL_CARD);
        lv_obj_set_style_bg_color(p, lv_color_hex(COL_CARD_DOWN), LV_STATE_PRESSED);
        lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SNAPPABLE);
        lv_obj_add_event_cb(p, app_click_cb, LV_EVENT_CLICKED, (void *)a);
        lv_obj_t *ic = round_icon(p, APP_H - 20, a->col, a->sym);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_t *n = lv_label_create(p);
        lv_label_set_text(n, a->name);
        lv_obj_set_style_text_font(n, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(n, lv_color_white(), 0);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, APP_H + 4, 0);
    }
    lv_obj_add_event_cb(list, apps_scroll_cb, LV_EVENT_SCROLL, NULL);
    lv_obj_update_layout(list);
    lv_obj_send_event(list, LV_EVENT_SCROLL, NULL);          // initial curve, before the first scroll
    return scr;
}

// ---- Control centre (swipe up): four big round toggles ----
typedef struct {
    lv_obj_t *btn, *icon, *cap;
    const char *sym_on, *sym_off, *cap_on, *cap_off;
    uint32_t col_on, col_off;
    int on, kind;
} ctl_t;
enum { CTL_WIFI, CTL_SOUND, CTL_UNITS, CTL_ZERO };
static ctl_t s_ctl[4];

static void ctl_refresh(ctl_t *c)
{
    lv_obj_set_style_bg_color(c->btn, lv_color_hex(c->on ? c->col_on : c->col_off), 0);
    lv_label_set_text(c->icon, c->on ? c->sym_on : c->sym_off);
    lv_label_set_text(c->cap, c->on ? c->cap_on : c->cap_off);
}

static void ctl_sync(void)    // the real states can also change elsewhere (power button, ...)
{
    s_ctl[CTL_SOUND].on = !g_sound_muted;
    s_ctl[CTL_UNITS].on = g_unit_inch;
    ctl_refresh(&s_ctl[CTL_SOUND]);
    ctl_refresh(&s_ctl[CTL_UNITS]);
}

static void ctl_click_cb(lv_event_t *e)
{
    ctl_t *c = (ctl_t *)lv_event_get_user_data(e);
    switch (c->kind) {
    case CTL_WIFI:  c->on = !c->on; ui_beep(c->on ? 900 : 600, 60); break;               // decorative
    case CTL_SOUND: g_sound_muted = !g_sound_muted; c->on = !g_sound_muted; if (c->on) ui_beep(880, 80); break;
    case CTL_UNITS: g_unit_inch = !g_unit_inch; c->on = g_unit_inch; ui_beep(1200, 60); break;
    default:        encoder_zero(); ui_beep(1000, 70); break;                             // momentary: zero the measurement
    }
    ctl_refresh(c);
}

static void ctl_loaded_cb(lv_event_t *e)
{
    (void)e;
    ctl_sync();
}

lv_obj_t *watch_screen_control(void)
{
    lv_obj_t *scr = base_screen(0x102A2A, "Controles");
    static const struct { const char *so, *sf, *co, *cf; uint32_t on, off; int x, y; } k[4] = {
        { LV_SYMBOL_WIFI,   LV_SYMBOL_WIFI,   "Wi-Fi",   "Wi-Fi off", 0x0A84FF, 0x2B2F3F, -86, -44 },
        { LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_MUTE, "Son",   "Muet",     0xFF9F0A, 0x2B2F3F,  86, -44 },
        { LV_SYMBOL_LOOP,   LV_SYMBOL_LOOP,   "pouces",  "mm",        0xBF5AF2, 0x2B2F3F, -86, 116 },
        { LV_SYMBOL_REFRESH, LV_SYMBOL_REFRESH, "Zero",  "Zero",      0x30D158, 0x30D158,  86, 116 },
    };
    for (int i = 0; i < 4; i++) {
        ctl_t *c = &s_ctl[i];
        c->kind = i;
        c->sym_on = k[i].so; c->sym_off = k[i].sf; c->cap_on = k[i].co; c->cap_off = k[i].cf;
        c->col_on = k[i].on; c->col_off = k[i].off;
        c->on = (i == CTL_WIFI) || (i == CTL_ZERO) || (i == CTL_SOUND && !g_sound_muted) || (i == CTL_UNITS && g_unit_inch);
        c->btn = lv_obj_create(scr);
        lv_obj_set_size(c->btn, 150, 150);
        lv_obj_set_style_radius(c->btn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(c->btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(c->btn, 0, 0);
        lv_obj_set_style_pad_all(c->btn, 0, 0);
        lv_obj_remove_flag(c->btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(c->btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(c->btn, LV_ALIGN_CENTER, k[i].x, k[i].y);
        c->icon = lv_label_create(c->btn);
        lv_obj_set_style_text_font(c->icon, &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_color(c->icon, lv_color_white(), 0);
        lv_obj_align(c->icon, LV_ALIGN_CENTER, 0, -18);
        c->cap = lv_label_create(c->btn);
        lv_obj_set_style_text_font(c->cap, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(c->cap, lv_color_white(), 0);
        lv_obj_align(c->cap, LV_ALIGN_CENTER, 0, 34);
        ctl_refresh(c);
        lv_obj_add_event_cb(c->btn, ctl_click_cb, LV_EVENT_CLICKED, c);
    }
    lv_obj_add_event_cb(scr, ctl_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
    return scr;
}

// ---- Notifications (swipe down): three decorative cards ----
lv_obj_t *watch_screen_notifs(void)
{
    lv_obj_t *scr = base_screen(0x2A1A10, "Notifications");
    static const struct { const char *sym, *title, *when; uint32_t col; } k[3] = {
        { LV_SYMBOL_OK,      "Mesure terminee", "il y a 2 min", 0x34C759 },
        { LV_SYMBOL_BATTERY_3, "Batterie 80 %", "il y a 1 h",   0xFF9500 },
        { LV_SYMBOL_DOWNLOAD, "Mise a jour",    "hier",         0x0A84FF },
    };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *c = card(scr, 340, 84, COL_CARD);
        lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 104 + i * 94);
        lv_obj_t *ic = round_icon(c, 58, k[i].col, k[i].sym);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 13, 0);
        lv_obj_t *t = lv_label_create(c);
        lv_label_set_text(t, k[i].title);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(t, lv_color_white(), 0);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 84, 12);
        lv_obj_t *w = lv_label_create(c);
        lv_label_set_text(w, k[i].when);
        lv_obj_set_style_text_font(w, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(w, lv_color_hex(COL_DIM), 0);
        lv_obj_align(w, LV_ALIGN_BOTTOM_LEFT, 84, -10);
    }
    return scr;
}

// ---- Widgets (swipe right): clock + three activity rings ----
static lv_obj_t *s_clock, *s_date;

static void clock_update(void)
{
    static int base_min = -1;
    if (base_min < 0) {                                       // "set at flash time": the clock starts at the build time
        int h = 0, m = 0;
        sscanf(__TIME__, "%d:%d", &h, &m);
        base_min = h * 60 + m;
    }
    int now = (base_min + (int)(lv_tick_get() / 60000)) % (24 * 60);
    lv_label_set_text_fmt(s_clock, "%02d:%02d", now / 60, now % 60);
}

static void clock_timer_cb(lv_timer_t *t)
{
    (void)t;
    clock_update();
}

static lv_obj_t *ring(lv_obj_t *scr, int d, uint32_t col, int pct)
{
    lv_obj_t *a = lv_arc_create(scr);
    lv_obj_set_size(a, d, d);
    lv_obj_center(a);
    lv_arc_set_rotation(a, 270);
    lv_arc_set_bg_angles(a, 0, 360);
    lv_arc_set_range(a, 0, 100);
    lv_arc_set_value(a, pct);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(a, 24, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 24, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(0x262833), LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(col), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    return a;
}

lv_obj_t *watch_screen_widgets(void)
{
    lv_obj_t *scr = base_screen(0x1B1030, NULL);
    ring(scr, 420, 0xFF375F, 78);       // move
    ring(scr, 360, 0x30D158, 62);       // exercise
    ring(scr, 300, 0x0A84FF, 41);       // stand
    s_clock = lv_label_create(scr);
    lv_obj_set_style_text_font(s_clock, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_clock, lv_color_white(), 0);
    lv_obj_align(s_clock, LV_ALIGN_CENTER, 0, -34);
    s_date = lv_label_create(scr);
    lv_label_set_text(s_date, "8 432 pas");
    lv_obj_set_style_text_font(s_date, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_date, lv_color_hex(0xFF375F), 0);
    lv_obj_align(s_date, LV_ALIGN_CENTER, 0, 18);
    lv_obj_t *hr = lv_label_create(scr);
    lv_label_set_text(hr, LV_SYMBOL_PLUS "  72 bpm");
    lv_obj_set_style_text_font(hr, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(hr, lv_color_hex(0x30D158), 0);
    lv_obj_align(hr, LV_ALIGN_CENTER, 0, 62);
    clock_update();
    lv_timer_create(clock_timer_cb, 10000, NULL);
    return scr;
}
