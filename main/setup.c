// First start-up flow and "Mode usine" (factory mode).
//
//   Mode usine (button at the bottom of the About screen): a 5 s countdown (touch the screen to cancel), then the "setup done" flag is erased and
//   the caliper switches off (on USB, which keeps it powered, it restarts instead). The next start runs the flow below:
//   1. Logo: the LINEA wordmark appears letter by letter (one note per letter) under a growing ruler line, with the blue wave passing behind it.
//   2. Language: a curved list like the apps list, a flag and the name of each language. Pick with the finger or with the caliper (2.5 mm of
//      travel = one language, main button = choose). Only French is available for now; the others answer "Bientot disponible".
//   3. QR code (a placeholder address for now): "download the application". Main button or the button = finish, the caliper goes to its home screen.
// The flag is stored in NVS (namespace "linea", key "setup"); a brand new caliper (empty NVS) runs the flow once.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "board.h"

void cdc_log(const char *fmt, ...);
void ui_beep(unsigned hz, unsigned ms);                  // c2.c
void sleep_activity(void);                               // sleep.c
void power_off_now(void);                                // c2.c
void nav_app_open(lv_obj_t *scr);                        // main.c
void nav_app_home(void);
extern void (*volatile g_main_button_hook)(void);        // c2.c
extern volatile int g_wave_req;                          // main.c: 1 = the blue wave behind the interface
int encoder_mm100(void);                                 // encoder.c

#define BLUE     0x0A84FF
#define COL_DIM  0x8A8FA3
#define CAL_STEP 250                                     // 1/100 mm of travel per language

char g_language[8] = "fr";                               // chosen language (only "fr" works for now)

// ---------------------------------------------------------------- persistent flag
static int s_nvs_ok;

static int setup_done_flag(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("linea", NVS_READONLY, &h) != ESP_OK) return 0;
    if (nvs_get_u8(h, "setup", &v) != ESP_OK) v = 0;
    size_t n = sizeof(g_language);
    nvs_get_str(h, "lang", g_language, &n);
    nvs_close(h);
    return v;
}

static void setup_set_done(int done, const char *lang)
{
    nvs_handle_t h;
    if (nvs_open("linea", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "setup", done ? 1 : 0);
    if (lang) nvs_set_str(h, "lang", lang);
    nvs_commit(h);
    nvs_close(h);
}

// ---------------------------------------------------------------- shared helpers
static lv_obj_t *new_screen(void)
{
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s, lv_color_black(), 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, uint32_t col, const char *t)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, t);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

static lv_obj_t *rect(lv_obj_t *parent, int x, int y, int w, int h, uint32_t col, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

enum { STEP_NONE, STEP_LOGO, STEP_LANG, STEP_QR };
static int s_step;
static volatile int s_pressed;                           // main button (set by the hook, read by the timers)
static void on_main(void) { s_pressed = 1; }

// ---------------------------------------------------------------- 1. logo
static lv_obj_t *s_logo, *s_ruler, *s_letter[5], *s_sub, *s_mark[3];
static int64_t s_logo_t0;
static int s_wave_done, s_note_idx;
static lv_timer_t *s_logo_timer;
static float s_ruler_p;                                  // 0..1: how much of the ruler is drawn

static void ruler_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *o = lv_event_get_target_obj(e);
    lv_area_t c;
    lv_obj_get_coords(o, &c);
    const int cx = (c.x1 + c.x2) / 2, cy = (c.y1 + c.y2) / 2;
    const float half = 165.0f * s_ruler_p;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(BLUE);
    d.width = 3;
    d.round_start = d.round_end = 1;
    d.p1.x = cx - half; d.p1.y = cy;
    d.p2.x = cx + half; d.p2.y = cy;
    lv_draw_line(layer, &d);
    // ruler ticks every 11 px, a longer one every 5th, shown up to the reach of the line
    for (int i = -15; i <= 15; i++) {
        const float x = (float)(cx + i * 11);
        if (fabsf(x - cx) > half) continue;
        const int major = (i % 5) == 0;
        d.color = lv_color_hex(major ? 0x9AD0FF : 0x3F7FC4);
        d.width = major ? 3 : 2;
        d.p1.x = x; d.p1.y = cy - 4;
        d.p2.x = x; d.p2.y = cy - (major ? 18 : 10);
        lv_draw_line(layer, &d);
    }
}

static void logo_finish(void);

static void logo_tick(lv_timer_t *t)
{
    (void)t;
    sleep_activity();
    const float ms = (float)(esp_timer_get_time() - s_logo_t0) / 1000.0f;
    // the ruler grows from the middle
    const float p = clampf((ms - 150.0f) / 1100.0f, 0.0f, 1.0f);
    const float pe = 1.0f - (1.0f - p) * (1.0f - p) * (1.0f - p);
    if (pe != s_ruler_p) { s_ruler_p = pe; lv_obj_invalidate(s_ruler); }
    // the letters come in one after the other, each rising a little while it fades in
    static const unsigned k_notes[5] = { 523, 659, 784, 988, 1319 };
    for (int i = 0; i < 3; i++) {                        // the three bars of the mark slide in from the left, one after the other
        const float q = clampf((ms - (250.0f + 110.0f * (float)i)) / 380.0f, 0.0f, 1.0f);
        const float qe = 1.0f - (1.0f - q) * (1.0f - q);
        lv_obj_set_style_opa(s_mark[i], (lv_opa_t)(255.0f * qe), 0);
        lv_obj_set_style_translate_x(s_mark[i], (int)((1.0f - qe) * -36.0f), 0);
    }
    for (int i = 0; i < 5; i++) {
        const float q = clampf((ms - (550.0f + 140.0f * (float)i)) / 380.0f, 0.0f, 1.0f);
        const float qe = 1.0f - (1.0f - q) * (1.0f - q);
        lv_obj_set_style_opa(s_letter[i], (lv_opa_t)(255.0f * qe), 0);
        lv_obj_set_style_translate_y(s_letter[i], (int)((1.0f - qe) * 16.0f), 0);
    }
    if (s_note_idx < 5 && ms >= 550.0f + 140.0f * (float)s_note_idx) { ui_beep(k_notes[s_note_idx], 90); s_note_idx++; }
    if (s_note_idx == 5 && ms >= 1450.0f) { s_note_idx = 6; ui_beep(1568, 320); }
    // the subtitle fades in, the blue wave passes behind the finished logo
    lv_obj_set_style_opa(s_sub, (lv_opa_t)(255.0f * clampf((ms - 1500.0f) / 500.0f, 0.0f, 1.0f)), 0);
    if (!s_wave_done && ms >= 1250.0f) { s_wave_done = 1; g_wave_req = 1; }
    if (ms >= 4300.0f) logo_finish();
}

static void lang_start(void);

static void logo_finish(void)
{
    cdc_log("setup: logo done, language screen");
    if (s_logo_timer) { lv_timer_delete(s_logo_timer); s_logo_timer = NULL; }
    lang_start();
}

static void logo_start(void)
{
    s_step = STEP_LOGO;
    s_logo = new_screen();
    s_ruler = lv_obj_create(s_logo);
    lv_obj_remove_style_all(s_ruler);
    lv_obj_set_size(s_ruler, 380, 40);
    lv_obj_align(s_ruler, LV_ALIGN_CENTER, 0, -62);
    lv_obj_remove_flag(s_ruler, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_ruler, ruler_draw, LV_EVENT_DRAW_MAIN, NULL);
    static const char *k_l[5] = { "L", "I", "N", "E", "A" };
    static const int k_x[5] = { -73, -17, 35, 91, 147 };             // spaced out: a wide, calm wordmark, to the right of the mark
    static const int k_mx[3] = { 60, 74, 60 }, k_mw[3] = { 54, 40, 54 };   // the three bars of the mark: left edge and width (screen pixels)
    for (int i = 0; i < 3; i++) {
        s_mark[i] = rect(s_logo, k_mx[i], 209 + i * 14, k_mw[i], 8, 0xFFFFFF, 2);
        lv_obj_set_style_opa(s_mark[i], 0, 0);
    }
    for (int i = 0; i < 5; i++) {
        s_letter[i] = text(s_logo, &lv_font_montserrat_48, 0xFFFFFF, k_l[i]);
        lv_obj_align(s_letter[i], LV_ALIGN_CENTER, k_x[i], -6);
        lv_obj_set_style_opa(s_letter[i], 0, 0);
    }
    char sub[24];
    snprintf(sub, sizeof(sub), "MESURE  %d", PRODUCT_RANGE_MM);
    s_sub = text(s_logo, &lv_font_montserrat_14, 0x6FB8FF, sub);
    lv_obj_set_style_text_letter_space(s_sub, 6, 0);
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, 50);
    lv_obj_set_style_opa(s_sub, 0, 0);
    s_ruler_p = 0;
    s_wave_done = 0;
    s_note_idx = 0;
    g_main_button_hook = on_main;                        // no other use of the button during the logo
    nav_app_open(s_logo);
    s_logo_t0 = esp_timer_get_time();
    s_logo_timer = lv_timer_create(logo_tick, 33, NULL);
}

// ---------------------------------------------------------------- 2. language
typedef struct { const char *name; int flag; int ok; const char *code; } lang_t;
static const lang_t k_lang[] = {
    { "Francais", 0, 1, "fr" },  { "English", 1, 0, "en" },   { "Deutsch", 2, 0, "de" },   { "Espanol", 3, 0, "es" },   { "Italiano", 4, 0, "it" },
    { "Portugues", 5, 0, "pt" }, { "Nederlands", 6, 0, "nl" }, { "Russkiy", 11, 0, "ru" },  { "Zhongwen", 12, 0, "zh" },  { "Nihongo", 10, 0, "ja" },
    { "Hangugeo", 13, 0, "ko" }, { "Arabiya", 14, 0, "ar" },   { "Hindi", 15, 0, "hi" },    { "Turkce", 9, 0, "tr" },    { "Polski", 7, 0, "pl" },
    { "Svenska", 8, 0, "sv" },   { "Ellinika", 16, 0, "el" },  { "Cestina", 17, 0, "cs" },  { "Romana", 18, 0, "ro" },   { "Magyar", 19, 0, "hu" },
    { "Dansk", 20, 0, "da" },    { "Suomi", 21, 0, "fi" },
};
#define N_LANG ((int)(sizeof(k_lang) / sizeof(k_lang[0])))
#define L_H 84
#define L_ROW (L_H + 14)

static void draw_flag(lv_obj_t *parent, int id)          // 56 x 38, built from rectangles
{
    lv_obj_t *f = lv_obj_create(parent);
    lv_obj_remove_style_all(f);
    lv_obj_set_size(f, 56, 38);
    lv_obj_set_style_radius(f, 0, 0);                    // plain rectangle: rounded clipping would need an off-screen buffer per flag
    lv_obj_set_style_bg_opa(f, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(f, 1, 0);
    lv_obj_set_style_border_color(f, lv_color_hex(0x55596B), 0);
    lv_obj_set_style_bg_color(f, lv_color_white(), 0);
    lv_obj_remove_flag(f, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    switch (id) {
    case 0: rect(f, 0, 0, 19, 38, 0x0055A4, 0); rect(f, 37, 0, 19, 38, 0xEF4135, 0); break;                                   // France
    case 1: lv_obj_set_style_bg_color(f, lv_color_hex(0x012169), 0);                                                          // United Kingdom (simplified)
            rect(f, 22, 0, 12, 38, 0xFFFFFF, 0); rect(f, 0, 13, 56, 12, 0xFFFFFF, 0); rect(f, 25, 0, 6, 38, 0xC8102E, 0); rect(f, 0, 16, 56, 6, 0xC8102E, 0); break;
    case 2: rect(f, 0, 0, 56, 13, 0x000000, 0); rect(f, 0, 13, 56, 12, 0xDD0000, 0); rect(f, 0, 25, 56, 13, 0xFFCE00, 0); break;  // Germany
    case 3: lv_obj_set_style_bg_color(f, lv_color_hex(0xAA151B), 0); rect(f, 0, 9, 56, 20, 0xF1BF00, 0); break;                // Spain
    case 4: rect(f, 0, 0, 19, 38, 0x009246, 0); rect(f, 37, 0, 19, 38, 0xCE2B37, 0); break;                                   // Italy
    case 5: lv_obj_set_style_bg_color(f, lv_color_hex(0xFF0000), 0); rect(f, 0, 0, 22, 38, 0x006600, 0); break;               // Portugal
    case 6: rect(f, 0, 0, 56, 13, 0xAE1C28, 0); rect(f, 0, 25, 56, 13, 0x21468B, 0); break;                                   // Netherlands
    case 7: rect(f, 0, 19, 56, 19, 0xDC143C, 0); break;                                                                       // Poland
    case 8: lv_obj_set_style_bg_color(f, lv_color_hex(0x006AA7), 0); rect(f, 16, 0, 9, 38, 0xFECC00, 0); rect(f, 0, 15, 56, 9, 0xFECC00, 0); break;   // Sweden
    case 9: lv_obj_set_style_bg_color(f, lv_color_hex(0xE30A17), 0);                                                          // Turkey
            rect(f, 12, 9, 20, 20, 0xFFFFFF, 10); rect(f, 17, 11, 16, 16, 0xE30A17, 8); rect(f, 36, 16, 7, 7, 0xFFFFFF, 3); break;
    case 10: rect(f, 17, 8, 22, 22, 0xBC002D, 11); break;                                                                    // Japan
    case 11: rect(f, 0, 13, 56, 12, 0x0039A6, 0); rect(f, 0, 25, 56, 13, 0xD52B1E, 0); break;                                // Russia
    case 12: lv_obj_set_style_bg_color(f, lv_color_hex(0xDE2910), 0); rect(f, 6, 5, 11, 11, 0xFFDE00, 5);                    // China (the stars as dots)
             rect(f, 20, 4, 4, 4, 0xFFDE00, 2); rect(f, 24, 9, 4, 4, 0xFFDE00, 2); rect(f, 24, 15, 4, 4, 0xFFDE00, 2); rect(f, 20, 20, 4, 4, 0xFFDE00, 2); break;
    case 13: rect(f, 17, 8, 22, 22, 0xCD2E3A, 11); rect(f, 21, 19, 14, 11, 0x0047A0, 5);                                      // South Korea (simplified)
             rect(f, 2, 3, 3, 9, 0x000000, 0); rect(f, 51, 3, 3, 9, 0x000000, 0); rect(f, 2, 26, 3, 9, 0x000000, 0); rect(f, 51, 26, 3, 9, 0x000000, 0); break;
    case 14: lv_obj_set_style_bg_color(f, lv_color_hex(0x006C35), 0); rect(f, 10, 27, 36, 3, 0xFFFFFF, 1); rect(f, 14, 12, 28, 4, 0xFFFFFF, 2); break;   // Saudi Arabia
    case 15: rect(f, 0, 0, 56, 13, 0xFF9933, 0); rect(f, 0, 25, 56, 13, 0x138808, 0); rect(f, 23, 14, 10, 10, 0x000080, 5); break;               // India
    case 16: lv_obj_set_style_bg_color(f, lv_color_hex(0x0D5EAF), 0); rect(f, 20, 4, 36, 4, 0xFFFFFF, 0); rect(f, 0, 12, 56, 4, 0xFFFFFF, 0);     // Greece
             rect(f, 20, 20, 36, 4, 0xFFFFFF, 0); rect(f, 0, 28, 56, 4, 0xFFFFFF, 0); rect(f, 0, 0, 20, 20, 0x0D5EAF, 0); rect(f, 8, 0, 4, 20, 0xFFFFFF, 0);
             rect(f, 0, 8, 20, 4, 0xFFFFFF, 0); break;
    case 17: rect(f, 0, 19, 56, 19, 0xD7141A, 0); rect(f, 0, 0, 16, 38, 0x11457E, 0); break;                                  // Czechia (the triangle as a bar)
    case 18: rect(f, 0, 0, 19, 38, 0x002B7F, 0); rect(f, 19, 0, 18, 38, 0xFCD116, 0); rect(f, 37, 0, 19, 38, 0xCE1126, 0); break;             // Romania
    case 19: rect(f, 0, 0, 56, 13, 0xCD2A3E, 0); rect(f, 0, 25, 56, 13, 0x436F4D, 0); break;                                  // Hungary
    case 20: lv_obj_set_style_bg_color(f, lv_color_hex(0xC8102E), 0); rect(f, 16, 0, 6, 38, 0xFFFFFF, 0); rect(f, 0, 16, 56, 6, 0xFFFFFF, 0); break;   // Denmark
    default: rect(f, 16, 0, 9, 38, 0x003580, 0); rect(f, 0, 15, 56, 9, 0x003580, 0); break;                                   // Finland
    }
}

static lv_obj_t *s_lang, *s_lang_list, *s_lang_note;
static lv_timer_t *s_lang_timer;
static int s_lang_sel, s_lang_anchor, s_lang_busy, s_note_ms;

static void lang_curve_cb(lv_event_t *e)                 // same curved list as the apps: pills follow the round edge, the middle one is highlighted
{
    lv_obj_t *list = lv_event_get_target_obj(e);
    lv_area_t la;
    lv_obj_get_coords(list, &la);
    const int cy = (la.y1 + la.y2) / 2;
    const float R = 430.0f;
    const uint32_t n = lv_obj_get_child_count(list);
    uint32_t best = 0;
    float best_d = 1e9f;
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        lv_area_t ca;
        lv_obj_get_coords(c, &ca);
        float d = fabsf((float)((ca.y1 + ca.y2) / 2 - cy));
        if (d < best_d) { best_d = d; best = i; }
        if (d > R - 1.0f) d = R - 1.0f;
        const int x = (int)(R - sqrtf(R * R - d * d) + 0.5f);
        if (lv_obj_get_style_translate_x(c, 0) != x) lv_obj_set_style_translate_x(c, x, 0);
    }
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(list, (int32_t)i);
        const lv_color_t want = lv_color_hex(i == best ? 0x3A4470 : 0x1F2333);
        if (!lv_color_eq(lv_obj_get_style_bg_color(c, 0), want)) lv_obj_set_style_bg_color(c, want, 0);
    }
}

static void qr_start(void);

static void lang_choose(int idx)
{
    if (idx < 0 || idx >= N_LANG) return;
    if (!k_lang[idx].ok) {                               // not translated yet
        ui_beep(330, 140);
        lv_label_set_text(s_lang_note, "Bientot disponible");
        lv_obj_remove_flag(s_lang_note, LV_OBJ_FLAG_HIDDEN);
        s_note_ms = 1500;
        return;
    }
    strncpy(g_language, k_lang[idx].code, sizeof(g_language) - 1);
    ui_beep(1175, 60);
    ui_beep(1568, 120);
    if (s_lang_timer) { lv_timer_delete(s_lang_timer); s_lang_timer = NULL; }
    qr_start();
}

static void lang_click_cb(lv_event_t *e)
{
    lang_choose((int)(intptr_t)lv_event_get_user_data(e));
}

static int lang_from_scroll(void)
{
    int idx = (lv_obj_get_scroll_y(s_lang_list) + L_ROW / 2) / L_ROW;
    if (idx < 0) idx = 0;
    if (idx >= N_LANG) idx = N_LANG - 1;
    return idx;
}

static void lang_tick(lv_timer_t *t)
{
    (void)t;
    sleep_activity();
    if (s_note_ms > 0 && (s_note_ms -= 50) <= 0) lv_obj_add_flag(s_lang_note, LV_OBJ_FLAG_HIDDEN);
    if (s_lang_busy > 0) s_lang_busy -= 50;
    else s_lang_sel = lang_from_scroll();                // a finger moved the list: follow it
    if (s_pressed) {                                     // main button: choose the highlighted language
        s_pressed = 0;
        lang_choose(s_lang_sel);
        return;
    }
    const int m = encoder_mm100();
    const int d = m - s_lang_anchor;
    const int steps = d >= 0 ? d / CAL_STEP : -((-d) / CAL_STEP);
    if (steps) {                                         // slide the caliper to move through the list
        s_lang_anchor += steps * CAL_STEP;
        int want = s_lang_sel + steps;
        if (want < 0) want = 0;
        if (want >= N_LANG) want = N_LANG - 1;
        if (want != s_lang_sel) {
            s_lang_sel = want;
            s_lang_busy = 300;
            lv_obj_scroll_to_y(s_lang_list, want * L_ROW, LV_ANIM_ON);
            ui_beep(1568, 25);
        }
    }
}

static void lang_start(void)
{
    cdc_log("setup: lang_start begin");
    s_step = STEP_LANG;
    s_lang = new_screen();
    lv_obj_t *title = text(s_lang, &lv_font_montserrat_14, COL_DIM, "LANGUE");
    lv_obj_set_style_text_letter_space(title, 4, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 36);
    s_lang_list = lv_obj_create(s_lang);
    lv_obj_set_size(s_lang_list, 466, 466);
    lv_obj_center(s_lang_list);
    lv_obj_set_style_bg_opa(s_lang_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_lang_list, 0, 0);
    lv_obj_set_style_radius(s_lang_list, 0, 0);
    lv_obj_set_style_pad_left(s_lang_list, 30, 0);
    lv_obj_set_style_pad_right(s_lang_list, 0, 0);
    lv_obj_set_style_pad_top(s_lang_list, (466 - L_H) / 2, 0);
    lv_obj_set_style_pad_bottom(s_lang_list, (466 - L_H) / 2, 0);
    lv_obj_set_style_pad_row(s_lang_list, 14, 0);
    lv_obj_set_flex_flow(s_lang_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_lang_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(s_lang_list, LV_DIR_VER);
    lv_obj_set_scroll_snap_y(s_lang_list, LV_SCROLL_SNAP_CENTER);
    lv_obj_set_scrollbar_mode(s_lang_list, LV_SCROLLBAR_MODE_OFF);
    for (int i = 0; i < N_LANG; i++) {
        lv_obj_t *p = lv_obj_create(s_lang_list);
        lv_obj_set_size(p, 360, L_H);
        lv_obj_set_style_bg_color(p, lv_color_hex(0x1F2333), 0);
        lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(p, 0, 0);
        lv_obj_set_style_pad_all(p, 0, 0);
        lv_obj_set_style_radius(p, L_H / 2, 0);
        lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SNAPPABLE);
        lv_obj_add_event_cb(p, lang_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        draw_flag(p, k_lang[i].flag);
        lv_obj_align(lv_obj_get_child(p, 0), LV_ALIGN_LEFT_MID, 26, 0);
        lv_obj_t *n = text(p, &lv_font_montserrat_28, k_lang[i].ok ? 0xFFFFFF : 0x7C8196, k_lang[i].name);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 100, 0);
    }
    lv_obj_add_event_cb(s_lang_list, lang_curve_cb, LV_EVENT_SCROLL, NULL);
    s_lang_note = text(s_lang, &lv_font_montserrat_14, 0xFF9F0A, "");
    lv_obj_align(s_lang_note, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_add_flag(s_lang_note, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(s_lang_list);
    lv_obj_send_event(s_lang_list, LV_EVENT_SCROLL, NULL);
    s_lang_sel = 0;
    s_lang_busy = 0;
    s_note_ms = 0;
    s_pressed = 0;
    s_lang_anchor = encoder_mm100();
    g_main_button_hook = on_main;
    nav_app_open(s_lang);
    s_lang_timer = lv_timer_create(lang_tick, 50, NULL);
    cdc_log("setup: lang_start end");
}

// ---------------------------------------------------------------- 3. QR code
static lv_obj_t *s_qr;
static lv_timer_t *s_qr_timer;

static void qr_done(void)
{
    if (s_qr_timer) { lv_timer_delete(s_qr_timer); s_qr_timer = NULL; }
    setup_set_done(1, g_language);
    g_main_button_hook = NULL;
    s_step = STEP_NONE;
    ui_beep(1175, 60);
    ui_beep(1568, 60);
    ui_beep(2093, 200);
    nav_app_home();
    cdc_log("setup: done, language %s", g_language);
}

static void qr_tick(lv_timer_t *t)
{
    (void)t;
    sleep_activity();
    if (s_pressed) { s_pressed = 0; qr_done(); }
}

static void qr_btn_cb(lv_event_t *e)
{
    (void)e;
    qr_done();
}

static void qr_start(void)
{
    cdc_log("setup: qr_start begin");
    s_step = STEP_QR;
    s_qr = new_screen();
    lv_obj_t *t1 = text(s_qr, &lv_font_montserrat_28, 0xFFFFFF, "Telechargez");
    lv_obj_align(t1, LV_ALIGN_CENTER, 0, -150);
    lv_obj_t *t2 = text(s_qr, &lv_font_montserrat_28, BLUE, "l'application");
    lv_obj_align(t2, LV_ALIGN_CENTER, 0, -118);
    static const char *k_url = "https://github.com/LucasTravail/caliper-app/raw/apk/linea-measure.apk";   // the real APK (decoded from the user's QR image)
    lv_obj_t *qr = lv_qrcode_create(s_qr);
    lv_qrcode_set_size(qr, 176);
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_qrcode_update(qr, k_url, strlen(k_url));
    lv_obj_set_style_border_color(qr, lv_color_white(), 0);          // the white quiet zone a scanner needs
    lv_obj_set_style_border_width(qr, 8, 0);
    lv_obj_set_style_radius(qr, 10, 0);
    lv_obj_align(qr, LV_ALIGN_CENTER, 0, -10);
    lv_obj_t *t3 = text(s_qr, &lv_font_montserrat_14, COL_DIM, "Scannez pour installer");
    lv_obj_align(t3, LV_ALIGN_CENTER, 0, 112);
    lv_obj_t *b = lv_obj_create(s_qr);                               // "Commencer" pill (also the main button)
    lv_obj_set_size(b, 220, 54);
    lv_obj_set_style_radius(b, 27, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x0A5FBF), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(b, LV_ALIGN_CENTER, 0, 168);
    lv_obj_t *bl = text(b, &lv_font_montserrat_28, 0xFFFFFF, "Commencer");
    lv_obj_center(bl);
    lv_obj_add_event_cb(b, qr_btn_cb, LV_EVENT_CLICKED, NULL);
    s_pressed = 0;
    g_main_button_hook = on_main;
    nav_app_open(s_qr);
    s_qr_timer = lv_timer_create(qr_tick, 50, NULL);
    cdc_log("setup: qr_start end");
}

// ---------------------------------------------------------------- Mode usine
static lv_obj_t *s_fac, *s_fac_num, *s_fac_arc;
static lv_timer_t *s_fac_timer;
static int s_fac_ms;

static void factory_cut_task(void *arg)                  // erase the flag, switch off (or restart when the board stays powered by USB)
{
    setup_set_done(0, NULL);
    cdc_log("factory: flag erased, switching off");
    power_off_now();                                     // returns only if the board stays powered
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

static void fac_cancel(void)
{
    if (s_fac_timer) { lv_timer_delete(s_fac_timer); s_fac_timer = NULL; }
    g_main_button_hook = NULL;
    ui_beep(880, 80);
    nav_app_home();
}

static void fac_tick(lv_timer_t *t)
{
    (void)t;
    sleep_activity();
    s_fac_ms += 50;
    if (s_pressed) { s_pressed = 0; fac_cancel(); return; }          // the main button also cancels
    const int sec = 5 - s_fac_ms / 1000;
    static int last;
    if (sec != last) {
        last = sec;
        char b[8];
        snprintf(b, sizeof(b), "%d", sec > 0 ? sec : 0);
        lv_label_set_text(s_fac_num, b);
        if (sec > 0) ui_beep(660 + (5 - sec) * 110, 90);
    }
    lv_arc_set_value(s_fac_arc, s_fac_ms > 5000 ? 5000 : s_fac_ms);
    if (s_fac_ms >= 5000) {
        lv_timer_delete(s_fac_timer);
        s_fac_timer = NULL;
        lv_label_set_text(s_fac_num, "0");
        xTaskCreate(factory_cut_task, "factory", 4096, NULL, 3, NULL);
    }
}

static void fac_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_fac_timer) fac_cancel();                       // a touch cancels the countdown
}

void factory_open(void)
{
    if (s_fac_timer) return;
    if (!s_fac) {
        s_fac = new_screen();
        lv_obj_add_flag(s_fac, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(s_fac, fac_click_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *t = text(s_fac, &lv_font_montserrat_28, 0xFF453A, "Mode usine");
        lv_obj_align(t, LV_ALIGN_CENTER, 0, -150);
        s_fac_arc = lv_arc_create(s_fac);
        lv_obj_set_size(s_fac_arc, 250, 250);
        lv_obj_center(s_fac_arc);
        lv_arc_set_rotation(s_fac_arc, 270);
        lv_arc_set_bg_angles(s_fac_arc, 0, 360);
        lv_arc_set_range(s_fac_arc, 0, 5000);
        lv_obj_remove_style(s_fac_arc, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(s_fac_arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_width(s_fac_arc, 14, LV_PART_MAIN);
        lv_obj_set_style_arc_width(s_fac_arc, 14, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_fac_arc, lv_color_hex(0x2A1A1A), LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_fac_arc, lv_color_hex(0xFF453A), LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(s_fac_arc, true, LV_PART_INDICATOR);
        s_fac_num = text(s_fac, &lv_font_montserrat_48, 0xFFFFFF, "5");
        lv_obj_center(s_fac_num);
        lv_obj_t *h = text(s_fac, &lv_font_montserrat_14, COL_DIM, "L'appareil va s'eteindre.\nToucher l'ecran pour annuler");
        lv_obj_align(h, LV_ALIGN_CENTER, 0, 150);
    }
    s_fac_ms = 0;
    s_pressed = 0;
    lv_label_set_text(s_fac_num, "5");
    lv_arc_set_value(s_fac_arc, 0);
    g_main_button_hook = on_main;
    ui_beep(660, 90);
    nav_app_open(s_fac);
    s_fac_timer = lv_timer_create(fac_tick, 50, NULL);
}

// ---------------------------------------------------------------- start at boot
static int s_need_flow;

void setup_boot_hook(void)                               // called by nav_init() right after the home screen is loaded, before the first frame is drawn
{
    if (!s_need_flow) return;
    s_need_flow = 0;
    cdc_log("setup: first start, running the logo / language / QR flow");
    logo_start();                                        // replaces the home screen at once: it is never shown
}

void setup_init(void)                                    // call once after LVGL is up
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); e = nvs_flash_init(); }
    s_nvs_ok = e == ESP_OK;
    if (!s_nvs_ok) { cdc_log("setup: NVS unavailable (%s), flow skipped", esp_err_to_name(e)); return; }
    if (setup_done_flag()) { cdc_log("setup: done, language %s", g_language); return; }
    s_need_flow = 1;
}
