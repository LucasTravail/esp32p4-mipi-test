// "Qualite" app: quality control of parts against a reference piece.
//   0 Remise a zero : slide the caliper fully to the left, press the main button: clean zero before starting (animated prompt).
//   1 Reference     : measure a reference piece, press the main button to capture the reading.
//   2 Valeur exacte : tell the exact value of the piece (e.g. it reads 10.01 but is 10.00): slide the caliper, geared down
//                     (1 mm of travel = 0.01 mm), press the main button to confirm.
//   3 Tolerance     : set +/- tolerance the same way, main button to confirm.
//   4 Controle      : the ring shows the deviation of the measured part from the reference: green band = in tolerance,
//                     red = out; a marker moves along the ring. Main button = new reference.
// The main button is taken over through g_main_button_hook (c2.c) while the app is open; the hook only sets a flag, everything else
// runs in an LVGL timer. Positions are in 1/100 mm (encoder_mm100()). The round "home" button goes straight to the gauge screen.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

lv_font_t *ui_big_font(void);                             // ui_font.c: one shared 60 px digit font

extern const uint8_t value_font_start[] asm("_binary_value_font_ttf_start");
extern const uint8_t value_font_end[] asm("_binary_value_font_ttf_end");
extern void (*volatile g_main_button_hook)(void);        // c2.c
int encoder_mm100(void);                                 // encoder.c
void encoder_zero(void);
void ui_beep(unsigned hz, unsigned ms);                  // c2.c
void nav_app_open(lv_obj_t *scr);                        // main.c
void nav_app_home(void);
lv_obj_t *ui_home_create(lv_obj_t *parent, uint32_t col, uint32_t col_pressed, const char *sym, float half_span_deg, lv_event_cb_t cb);   // ui_home.c
const lv_image_dsc_t *ui_bg_dithered(uint32_t top);      // watch_ui.c
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);
lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent);   // ui_motion.c: two arcs that move while a value is being adjusted
void ui_motion_run(lv_obj_t *m, bool run);
void ui_motion_drive(lv_obj_t *m, float degrees);
int ui_motion_nudge(lv_obj_t *m);                   // touch arrows: net +-0.01 steps

#define QC_COL      0x00C7BE   // the app colour (teal), used by the app list too
#define GEAR        100        // 1/100 mm of caliper travel per 1/100 mm of adjustment: 1 mm of travel = 0.01 mm
#define TOL_DEFAULT 10         // 0.10 mm
#define TOL_MAX     500        // 5.00 mm
#define COL_OK      0x34C759
#define COL_BAD     0xFF453A
#define COL_MARK    0xFFD60A   // marker on the ring
#define MARK_D      28         // marker size (a bit wider than the ring, 26 px)
#define COL_BG      0x000000   // plain black, like the main screen
#define RING_D      440
#define RING_W      26
#define SPAN_DEG    150        // the ring covers +/- 2 x tolerance = +/- 150 degrees, the green band is +/- 75

enum { ST_ZERO, ST_REF, ST_ADJ, ST_TOL, ST_RUN };

static lv_obj_t *s_scr, *s_step, *s_title, *s_val, *s_sub, *s_hint, *s_dot, *s_prompt;
static lv_obj_t *s_motion;
static lv_obj_t *s_ring[3];
static lv_timer_t *s_timer;
static lv_font_t *s_big;
static int s_state, s_ref_raw, s_adj, s_tol = TOL_DEFAULT, s_anchor;
static int s_last_ok = -1;
static float s_ang_f;                // the marker's displayed angle: it glides towards the target instead of jumping
static volatile int s_pressed;

static void on_main_button(void)         // runs in the inputs task: just a flag
{
    s_pressed = 1;
}

// Two- and three-note chimes (the sound task plays them one after the other)
static void chime(unsigned a, unsigned b, unsigned c)
{
    ui_beep(a, 55);
    ui_beep(b, c ? 55 : 110);
    if (c) ui_beep(c, 120);
}

static void fmt_mm(char *b, size_t n, int v, int plus)
{
    int a = v < 0 ? -v : v;
    snprintf(b, n, "%s%d.%02d", v < 0 ? "-" : (plus ? "+" : ""), a / 100, a % 100);
}

static void set_text(lv_obj_t *l, const char *t)    // only touches LVGL when the text changed (fewer redraws)
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void ring_show(int on)
{
    for (int i = 0; i < 3; i++) {
        if (on) lv_obj_remove_flag(s_ring[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_ring[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (on) lv_obj_remove_flag(s_dot, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);
}

static void place_dot(float ang_deg);

static void set_state(int st)
{
    s_state = st;
    s_last_ok = -1;
    s_ang_f = 0;
    static const char *k_step[] = { "", "1 / 4", "2 / 4", "3 / 4", "4 / 4" };
    static const char *k_title[] = { "Remise a zero", "Reference", "Valeur exacte", "Tolerance", "Controle" };
    static const char *k_hint[] = {
        "Poussez le coulisseau tout a gauche,\npuis appuyez sur le bouton principal",
        "Mesurez une piece de reference,\npuis appuyez sur le bouton principal",
        "Faites glisser le coulisseau pour regler\nla valeur (1 mm = 0,01 mm),\npuis bouton principal",
        "Faites glisser le coulisseau pour regler\nla tolerance (1 mm = 0,01 mm),\npuis bouton principal",
        "",
    };
    set_text(s_step, k_step[st]);
    set_text(s_title, k_title[st]);
    set_text(s_hint, k_hint[st]);
    lv_obj_set_style_text_color(s_val, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(0xBFD8D6), 0);
    ring_show(st == ST_RUN);
    if (s_motion) ui_motion_run(s_motion, st == ST_ADJ || st == ST_TOL);    // adjusting a value: two arcs move on the sides of the screen
    if (st == ST_RUN) place_dot(0);               // the marker starts at the top (the tolerance centre)
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    if (st == ST_ZERO) lv_obj_add_flag(s_val, LV_OBJ_FLAG_HIDDEN); else lv_obj_remove_flag(s_val, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 86 : 40);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 140 : 118);
}

static void place_dot(float ang_deg)     // angle from the top, clockwise
{
    const float rm = (RING_D - RING_W) / 2.0f, t = ang_deg * (float)M_PI / 180.0f;
    lv_obj_set_pos(s_dot, 233 + (int)lroundf(rm * sinf(t)) - MARK_D / 2, 233 - (int)lroundf(rm * cosf(t)) - MARK_D / 2);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    char a[24], b[48];
    int m = encoder_mm100();
    int press = s_pressed;
    s_pressed = 0;
    switch (s_state) {
    case ST_ZERO:
        fmt_mm(a, sizeof(a), m, 0);
        snprintf(b, sizeof(b), "%s mm", a);
        set_text(s_sub, b);
        if (press) { encoder_zero(); chime(880, 1175, 1568); set_state(ST_REF); }     // clean zero, then on to the reference
        break;
    case ST_REF:
        if (press) { s_ref_raw = m; s_adj = 0; s_anchor = m; set_state(ST_ADJ); chime(1175, 1568, 0); break; }
        fmt_mm(a, sizeof(a), m, 0);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        break;
    case ST_ADJ:
        s_adj = (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);                       // sliding the caliper turns the value, geared down
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));       // the arcs turn with the caliper
        fmt_mm(a, sizeof(a), s_ref_raw + s_adj, 0);
        set_text(s_val, a);
        fmt_mm(a, sizeof(a), s_ref_raw, 0);
        snprintf(b, sizeof(b), "mesure %s", a);
        set_text(s_sub, b);
        if (press) { s_anchor = m; s_tol = TOL_DEFAULT; set_state(ST_TOL); chime(1175, 1568, 0); }
        break;
    case ST_TOL:
        s_tol = TOL_DEFAULT + (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));
        if (s_tol < 1) s_tol = 1;
        if (s_tol > TOL_MAX) s_tol = TOL_MAX;
        fmt_mm(a, sizeof(a), s_tol, 0);
        snprintf(b, sizeof(b), "+/- %s", a);
        set_text(s_val, b);
        fmt_mm(a, sizeof(a), s_ref_raw + s_adj, 0);
        snprintf(b, sizeof(b), "piece %s mm", a);
        set_text(s_sub, b);
        if (press) { set_state(ST_RUN); chime(1175, 1568, 1976); }
        break;
    default: {                                               // ST_RUN
        if (press) { set_state(ST_ZERO); chime(1568, 1175, 0); break; }      // new reference: start again with a clean zero
        int dev = m - s_ref_raw;                             // a part equal to the reference reads the same
        int corrected = m + s_adj;                           // the reading corrected by the exact value of the reference
        int ok = dev <= s_tol && dev >= -s_tol;
        fmt_mm(a, sizeof(a), corrected, 0);
        set_text(s_val, a);
        fmt_mm(a, sizeof(a), dev, 1);
        snprintf(b, sizeof(b), "%s  %s", ok ? "OK" : "HORS", a);
        set_text(s_sub, b);
        if (ok != s_last_ok) {
            if (s_last_ok >= 0) ui_beep(ok ? 1320 : 330, ok ? 60 : 140);        // sound when it enters / leaves the tolerance
            s_last_ok = ok;
            lv_obj_set_style_text_color(s_val, lv_color_hex(ok ? COL_OK : COL_BAD), 0);
            lv_obj_set_style_text_color(s_sub, lv_color_hex(ok ? COL_OK : COL_BAD), 0);
        }
        float target = (float)dev * (float)SPAN_DEG / (float)(2 * s_tol);
        if (target > 160.0f) target = 160.0f;
        if (target < -160.0f) target = -160.0f;
        float diff = target - s_ang_f;
        if (fabsf(diff) > 0.05f) {                          // glide: the reading moves in 0.01 mm steps, the marker does not
            s_ang_f += diff * 0.30f;
            place_dot(s_ang_f);
        }
        break;
    }
    }
}

static lv_obj_t *band(lv_obj_t *scr, int start, int end, uint32_t col)     // LVGL angles: 0 = 3 o'clock, clockwise; the top is 270
{
    lv_obj_t *a = lv_arc_create(scr);
    lv_obj_set_size(a, RING_D, RING_D);
    lv_obj_center(a);
    lv_arc_set_rotation(a, 0);
    lv_arc_set_bg_angles(a, start, end);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(a, RING_W, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(col), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(a, 0, LV_PART_INDICATOR);
    return a;
}

static void home_cb(lv_event_t *e)
{
    (void)e;
    g_main_button_hook = NULL;                  // the main button goes back to "zero"
    lv_timer_pause(s_timer);
    ui_zero_prompt_run(s_prompt, false);        // stop the animations
    ui_motion_run(s_motion, false);
    nav_app_home();                             // straight to the main (gauge) screen
}

static lv_obj_t *label(lv_obj_t *scr, const lv_font_t *f, uint32_t col, int y)
{
    lv_obj_t *l = lv_label_create(scr);
    lv_label_set_text(l, "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    return l;
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // the ring (control mode only); the 40 degree gap is at the bottom, where the home button sits
    s_ring[0] = band(s_scr, 110, 195, COL_BAD);     // below tolerance (left)
    s_ring[1] = band(s_scr, 195, 345, COL_OK);      // in tolerance: +/- 75 degrees around the top
    s_ring[2] = band(s_scr, 345, 70, COL_BAD);      // above tolerance (right)
    s_dot = lv_obj_create(s_scr);                   // marker: a small amber puck with a thin black outline, readable on green and on red
    lv_obj_set_size(s_dot, MARK_D, MARK_D);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(COL_MARK), 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dot, 3, 0);
    lv_obj_set_style_border_color(s_dot, lv_color_black(), 0);
    lv_obj_set_style_pad_all(s_dot, 0, 0);
    lv_obj_remove_flag(s_dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    s_prompt = ui_zero_prompt_create(s_scr, QC_COL);

    if (!s_big) s_big = ui_big_font();
    s_step  = label(s_scr, &lv_font_montserrat_14, 0x6F8F8D, -140);
    s_title = label(s_scr, &lv_font_montserrat_28, QC_COL, -108);
    s_val   = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -28);
    s_sub   = label(s_scr, &lv_font_montserrat_28, 0xBFD8D6, 40);
    s_hint  = label(s_scr, &lv_font_montserrat_14, 0x8FB0AE, 118);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 330);

    s_motion = ui_motion_create(s_scr, QC_COL);
    ui_home_create(s_scr, 0x1F2B2B, 0x35504F, LV_SYMBOL_HOME, 17, home_cb);       // curved band on the bottom edge, in the ring gap

    s_timer = lv_timer_create(tick, 50, NULL);
    lv_timer_pause(s_timer);
}

void qc_app_open(void)
{
    if (!s_scr) build();
    s_pressed = 0;
    set_state(ST_ZERO);                         // always start with a clean zero
    g_main_button_hook = on_main_button;        // from now on the main button belongs to the app
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
