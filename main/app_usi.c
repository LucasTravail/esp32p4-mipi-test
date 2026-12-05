// "Usinage" app: machine a dimension down to a target, checking with the caliper.
//   0 Remise a zero : clean zero (animated prompt, same as the other apps).
//   1 Type          : "Exterieur" (the dimension shrinks while machining: turning a diameter, milling a face) or
//                     "Interieur" (it grows: boring, a slot, a pocket). Two taps on the screen.
//   2 Cible         : slide the caliper to the target (e.g. 25), shown rounded to 0.1 mm, main button captures it.
//   3 Valeur exacte : fine adjustment of the target, geared down (1 mm of travel = 0.01 mm), main button confirms.
//   4 Tolerance     : +/- tolerance set the same way, main button confirms.
//   5 Usinage       : measure the part between the cuts. The big value is what is left to remove (amber) until the reading is inside the
//                     tolerance (green, "OK"); if too much was removed it turns red ("TROP ENLEVE"). The ring shows the position inside the
//                     tolerance band, compressed beyond it so that a few millimetres still fit. Main button = new target.
// Values in 1/100 mm. The main button is taken over through g_main_button_hook (c2.c); the big round home button goes to the gauge.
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
void ui_pick_reset(int *pk, lv_obj_t **items, int n, int m);      // ui_pick.c: choose with the caliper
int ui_pick_update(int *pk, lv_obj_t **items, int n, int m);
lv_obj_t *ui_home_create(lv_obj_t *parent, uint32_t col, uint32_t col_pressed, const char *sym, float half_span_deg, lv_event_cb_t cb);   // ui_home.c
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);
lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent);        // ui_motion.c
void ui_motion_run(lv_obj_t *m, bool run);
void ui_motion_drive(lv_obj_t *m, float degrees);
int ui_motion_nudge(lv_obj_t *m);                   // touch arrows: net +-0.01 steps

#define US_COL      0x5E5CE6   // the app colour (indigo), used by the app list too
#define GEAR        100        // 1 mm of caliper travel = 0.01 mm of adjustment
#define TOL_DEFAULT 10         // 0.10 mm
#define TOL_MAX     500
#define COL_OK      0x34C759
#define COL_BAD     0xFF453A   // too much removed
#define COL_TODO    0xFF9F0A   // still material to remove
#define COL_MARK    0xFFD60A
#define MARK_D      28
#define RING_D      440
#define RING_W      26
#define COL_DIM     0x8A8FA3

enum { ST_ZERO, ST_TYPE, ST_TARGET, ST_ADJ, ST_TOL, ST_RUN };

static lv_obj_t *s_scr, *s_step, *s_title, *s_val, *s_sub, *s_hint, *s_dot, *s_prompt, *s_motion;
static lv_obj_t *s_ring[3], *s_pill[2];
static lv_timer_t *s_timer;
static lv_font_t *s_big;
static int s_state, s_inner, s_raw, s_target, s_tol = TOL_DEFAULT, s_anchor, s_last = -1;
static float s_ang_f;
static volatile int s_pressed;
static int s_pk[2];

static void on_main_button(void)         // runs in the inputs task: just a flag
{
    s_pressed = 1;
}

static void chime(unsigned a, unsigned b, unsigned c)
{
    ui_beep(a, 55);
    ui_beep(b, c ? 55 : 110);
    if (c) ui_beep(c, 120);
}

static void fmt_mm(char *b, size_t n, int v)
{
    int a = v < 0 ? -v : v;
    snprintf(b, n, "%s%d.%02d", v < 0 ? "-" : "", a / 100, a % 100);
}

static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void show(lv_obj_t *o, int on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void place_dot(float ang_deg)     // angle from the top, clockwise
{
    const float rm = (RING_D - RING_W) / 2.0f, t = ang_deg * (float)M_PI / 180.0f;
    lv_obj_set_pos(s_dot, 233 + (int)lroundf(rm * sinf(t)) - MARK_D / 2, 233 - (int)lroundf(rm * cosf(t)) - MARK_D / 2);
}

// the side where there is still material to remove is amber, the side where too much was removed is red
static void ring_colours(void)
{
    lv_obj_set_style_arc_color(s_ring[0], lv_color_hex(s_inner ? COL_TODO : COL_BAD), LV_PART_MAIN);     // reading below the target (left)
    lv_obj_set_style_arc_color(s_ring[2], lv_color_hex(s_inner ? COL_BAD : COL_TODO), LV_PART_MAIN);     // reading above the target (right)
}

static void set_state(int st)
{
    s_state = st;
    s_last = -1;
    s_ang_f = 0;
    s_pressed = 0;
    static const char *k_step[] = { "", "1 / 4", "2 / 4", "3 / 4", "4 / 4", "" };
    static const char *k_title[] = { "Remise a zero", "Type de cote", "Cote visee", "Valeur exacte", "Tolerance", "Usinage" };
    static const char *k_hint[] = {
        "Poussez le coulisseau tout a gauche,\npuis appuyez sur le bouton principal",
        "",
        "Placez le pied sur la cote a obtenir,\npuis appuyez sur le bouton principal",
        "Faites glisser le coulisseau pour regler\nla valeur (1 mm = 0,01 mm),\npuis bouton principal",
        "Faites glisser le coulisseau pour regler\nla tolerance (1 mm = 0,01 mm),\npuis bouton principal",
        "",
    };
    set_text(s_step, k_step[st]);
    set_text(s_title, k_title[st]);
    set_text(s_hint, k_hint[st]);
    lv_obj_set_style_text_color(s_val, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(0xC9C8E8), 0);
    for (int i = 0; i < 3; i++) show(s_ring[i], st == ST_RUN);
    show(s_dot, st == ST_RUN);
    show(s_pill[0], st == ST_TYPE);
    show(s_pill[1], st == ST_TYPE);
    show(s_val, st != ST_ZERO && st != ST_TYPE);
    show(s_sub, st != ST_TYPE);
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    ui_motion_run(s_motion, st == ST_ADJ || st == ST_TOL);
    if (st == ST_RUN) { ring_colours(); place_dot(0); }
    if (st == ST_TYPE) {
        ui_pick_reset(s_pk, s_pill, 2, encoder_mm100());
        set_text(s_hint, "Glissez le pied pour choisir,\npuis bouton principal");
    }
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 80 : 40);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 122 : 106);
}

static void pill_cb(lv_event_t *e)
{
    s_inner = (int)(intptr_t)lv_event_get_user_data(e);
    chime(1175, 1568, 0);
    set_state(ST_TARGET);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    char a[24], b[128], c[24];
    const int m = encoder_mm100();
    const int press = s_pressed;
    s_pressed = 0;
    switch (s_state) {
    case ST_ZERO:
        fmt_mm(a, sizeof(a), m);
        snprintf(b, sizeof(b), "%s mm", a);
        set_text(s_sub, b);
        if (press) { encoder_zero(); chime(880, 1175, 1568); set_state(ST_TYPE); }
        break;
    case ST_TYPE: {                                          // two taps on the screen (pill_cb) or slide the caliper and press the main button
        const int sel = ui_pick_update(s_pk, s_pill, 2, m);
        if (press && sel >= 0) { s_inner = sel; chime(1175, 1568, 0); set_state(ST_TARGET); }
        break;
    }
    case ST_TARGET: {
        const int snapped = (m >= 0 ? (m + 5) / 10 : -((-m + 5) / 10)) * 10;      // shown rounded to 0.1 mm: easy to hit by hand
        fmt_mm(a, sizeof(a), snapped);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) { s_raw = snapped; s_anchor = m; chime(1175, 1568, 0); set_state(ST_ADJ); }
        break;
    }
    case ST_ADJ: {
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));
        s_target = s_raw + (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);
        fmt_mm(a, sizeof(a), s_target);
        set_text(s_val, a);
        set_text(s_sub, "cote visee");
        if (press) { s_anchor = m; s_tol = TOL_DEFAULT; chime(1175, 1568, 0); set_state(ST_TOL); }
        break;
    }
    case ST_TOL:
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));
        s_tol = TOL_DEFAULT + (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);
        if (s_tol < 1) s_tol = 1;
        if (s_tol > TOL_MAX) s_tol = TOL_MAX;
        fmt_mm(a, sizeof(a), s_tol);
        snprintf(b, sizeof(b), "+/- %s", a);
        set_text(s_val, b);
        fmt_mm(a, sizeof(a), s_target);
        snprintf(b, sizeof(b), "cote %s mm", a);
        set_text(s_sub, b);
        if (press) { chime(1175, 1568, 1976); set_state(ST_RUN); }
        break;
    default: {                                               // ST_RUN
        if (press) { chime(1568, 1175, 0); set_state(ST_ZERO); break; }       // new target: start again with a clean zero
        const int dev = m - s_target;                        // reading minus target (positive: above)
        const int todo = s_inner ? -dev : dev;               // > 0: material still to remove, < 0: too much removed
        const int ok = todo <= s_tol && todo >= -s_tol;
        const int state = ok ? 1 : (todo > 0 ? 0 : 2);       // 0 = to remove, 1 = ok, 2 = too much
        if (ok) {
            fmt_mm(a, sizeof(a), m);
            set_text(s_val, a);
            set_text(s_sub, "OK");
        } else {
            fmt_mm(a, sizeof(a), todo > 0 ? todo : -todo);
            set_text(s_val, a);
            set_text(s_sub, todo > 0 ? "A ENLEVER" : "TROP ENLEVE");
        }
        if (state != s_last) {
            if (s_last >= 0) ui_beep(state == 1 ? 1320 : (state == 2 ? 330 : 660), state == 1 ? 90 : 140);   // sound when the zone changes
            s_last = state;
            const uint32_t col = state == 1 ? COL_OK : (state == 0 ? COL_TODO : COL_BAD);
            lv_obj_set_style_text_color(s_val, lv_color_hex(col), 0);
            lv_obj_set_style_text_color(s_sub, lv_color_hex(col), 0);
        }
        fmt_mm(a, sizeof(a), m);
        fmt_mm(c, sizeof(c), s_target);
        char tl[24];
        fmt_mm(tl, sizeof(tl), s_tol);
        snprintf(b, sizeof(b), "mesure %s   cible %s +/- %s", a, c, tl);
        set_text(s_hint, b);
        // ring: inside the tolerance +/- 75 degrees (linear), beyond it compressed towards +/- 150 degrees
        const float av = (float)(dev < 0 ? -dev : dev), tl_f = (float)s_tol;
        float ang;
        if (av <= tl_f) {
            ang = 75.0f * av / tl_f;
        } else {
            const float scale = tl_f * 4.0f > 50.0f ? tl_f * 4.0f : 50.0f;
            ang = 75.0f + 75.0f * (1.0f - 1.0f / (1.0f + (av - tl_f) / scale));
        }
        const float target = dev < 0 ? -ang : ang;
        const float diff = target - s_ang_f;
        if (fabsf(diff) > 0.05f) {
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
    ui_zero_prompt_run(s_prompt, false);
    ui_motion_run(s_motion, false);
    nav_app_home();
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

static lv_obj_t *pill(lv_obj_t *scr, const char *title, const char *sub, int y, int which)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_set_size(p, 320, 70);
    lv_obj_set_style_radius(p, 35, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x1E1E3A), 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x3E3E7A), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(US_COL), 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(p, LV_ALIGN_CENTER, 0, y);
    lv_obj_t *t = lv_label_create(p);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_white(), 0);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -11);
    lv_obj_t *s = lv_label_create(p);
    lv_label_set_text(s, sub);
    lv_obj_set_style_text_font(s, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s, lv_color_hex(COL_DIM), 0);
    lv_obj_align(s, LV_ALIGN_CENTER, 0, 18);
    lv_obj_add_event_cb(p, pill_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // the ring (machining mode only); the 40 degree gap is at the bottom, where the home button sits
    s_ring[0] = band(s_scr, 110, 195, COL_BAD);
    s_ring[1] = band(s_scr, 195, 345, COL_OK);
    s_ring[2] = band(s_scr, 345, 70, COL_TODO);
    s_dot = lv_obj_create(s_scr);
    lv_obj_set_size(s_dot, MARK_D, MARK_D);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(COL_MARK), 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_dot, 3, 0);
    lv_obj_set_style_border_color(s_dot, lv_color_black(), 0);
    lv_obj_set_style_pad_all(s_dot, 0, 0);
    lv_obj_remove_flag(s_dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    s_prompt = ui_zero_prompt_create(s_scr, US_COL);

    if (!s_big) s_big = ui_big_font();
    s_step  = label(s_scr, &lv_font_montserrat_14, COL_DIM, -140);
    s_title = label(s_scr, &lv_font_montserrat_28, US_COL, -108);
    s_val   = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -28);
    s_sub   = label(s_scr, &lv_font_montserrat_28, 0xC9C8E8, 40);
    s_hint  = label(s_scr, &lv_font_montserrat_14, COL_DIM, 106);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 330);

    s_pill[0] = pill(s_scr, "Exterieur", "la cote diminue en usinant", -30, 0);
    s_pill[1] = pill(s_scr, "Interieur", "la cote augmente (alesage, rainure)", 54, 1);

    s_motion = ui_motion_create(s_scr, US_COL);
    ui_home_create(s_scr, 0x1E1E3A, 0x3E3E7A, LV_SYMBOL_HOME, 17, home_cb);       // curved band in the ring gap

    s_timer = lv_timer_create(tick, 50, NULL);
    lv_timer_pause(s_timer);
}

void usi_app_open(void)
{
    if (!s_scr) build();
    set_state(ST_ZERO);                         // always start with a clean zero
    g_main_button_hook = on_main_button;
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
