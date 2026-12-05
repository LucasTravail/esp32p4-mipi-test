// "Entraxe" app: centre distance of two holes.
//   0 Depart      : clean zero (slide fully to the left, main button), same animated prompt as Qualite.
//   1 Trou 1      : diameter of hole 1 (inside jaws), main button captures the reading.
//   2 Valeur 1    : fine adjustment of that diameter: slide the caliper, geared down (1 mm of travel = 0.01 mm), main button confirms
//                   (e.g. it reads 2.01, the hole is 2.00).
//   3 Trou 2      : same for hole 2 ...
//   4 Valeur 2    : ... and its adjustment.
//   5 Choix       : two taps: "Ecart exterieur" (inside jaws: far wall of hole 1 to far wall of hole 2)
//                   or "Ecart interieur" (outside jaws: the material between the two holes).
//   6 Mesure      : the chosen span, main button captures it.
//   7 Resultat    : outer: entraxe = span - (d1 + d2) / 2     inner: entraxe = span + (d1 + d2) / 2.
//                   Main button = measure another pair (back to the clean zero).
// A small diagram of two holes shows which dimension is being measured. The main button is taken over through g_main_button_hook
// (c2.c) while the app is open; the round home button goes straight to the gauge. Values are in 1/100 mm.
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
void ui_home_select(lv_obj_t *o, int on);
static void home_cb(lv_event_t *e);
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);
lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent);   // ui_motion.c: two arcs that move while a value is being adjusted
void ui_motion_run(lv_obj_t *m, bool run);
void ui_motion_drive(lv_obj_t *m, float degrees);
int ui_motion_nudge(lv_obj_t *m);                   // touch arrows: net +-0.01 steps

#define EX_COL    0xFF9500   // the app colour (orange), used by the app list too
#define COL_GREY  0x4A4F63
#define COL_DIM   0x8A8FA3
#define GEAR      100        // 1 mm of caliper travel = 0.01 mm of adjustment

enum { ST_ZERO, ST_D1, ST_A1, ST_D2, ST_A2, ST_CHOOSE, ST_LEN, ST_RES };
enum { MODE_OUTER, MODE_INNER };

static lv_obj_t *s_scr, *s_step, *s_title, *s_val, *s_sub, *s_hint, *s_prompt, *s_diag;
static lv_obj_t *s_c1, *s_c2, *s_ld1, *s_ld2, *s_llen, *s_tk1, *s_tk2, *s_lin, *s_tk3, *s_tk4, *s_lcc, *s_dot1, *s_dot2;
static lv_obj_t *s_pill[2];
static lv_obj_t *s_motion;
static lv_timer_t *s_timer;
static lv_font_t *s_big;
static int s_state, s_mode, s_raw, s_anchor, s_d1, s_d2, s_len;
static volatile int s_pressed;
static lv_obj_t *s_home_band;
static int s_res_ms;                    // time spent on the result screen: after 1.5 s the home band is selected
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

static void set_text(lv_obj_t *l, const char *t)    // only touches LVGL when the text changed
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void show(lv_obj_t *o, int on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// ---- the small diagram: two holes, and the dimension being measured ----
static lv_obj_t *bar(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, h > w ? w / 2 : h / 2, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(EX_COL), 0);
    return o;
}

static lv_obj_t *hole(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, 52, 52);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(c, 4, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(COL_GREY), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    return c;
}

static void diag_update(int st)
{
    const int d1 = st == ST_D1 || st == ST_A1, d2 = st == ST_D2 || st == ST_A2, res = st == ST_RES;
    lv_obj_set_style_border_color(s_c1, lv_color_hex(d1 || res ? EX_COL : COL_GREY), 0);
    lv_obj_set_style_border_color(s_c2, lv_color_hex(d2 || res ? EX_COL : COL_GREY), 0);
    show(s_ld1, d1);
    show(s_ld2, d2);
    const int outer = st == ST_LEN && s_mode == MODE_OUTER, inner = st == ST_LEN && s_mode == MODE_INNER;
    show(s_llen, outer);
    show(s_tk1, outer);
    show(s_tk2, outer);
    show(s_lin, inner);
    show(s_tk3, inner);
    show(s_tk4, inner);
    show(s_lcc, res);
    show(s_dot1, res);
    show(s_dot2, res);
    show(s_diag, st != ST_ZERO);
}

static void set_state(int st)
{
    s_state = st;
    s_res_ms = 0;
    if (s_home_band) ui_home_select(s_home_band, 0);
    static const char *k_step[] = { "", "1 / 6", "2 / 6", "3 / 6", "4 / 6", "5 / 6", "6 / 6", "RESULTAT" };
    static const char *k_hint[] = {
        "Poussez le coulisseau tout a gauche,\npuis appuyez sur le bouton principal",
        "Diametre du trou 1 (becs interieurs),\npuis appuyez sur le bouton principal",
        "Faites glisser le coulisseau pour regler\nla valeur (1 mm = 0,01 mm),\npuis bouton principal",
        "Diametre du trou 2 (becs interieurs),\npuis appuyez sur le bouton principal",
        "Faites glisser le coulisseau pour regler\nla valeur (1 mm = 0,01 mm),\npuis bouton principal",
        "",
        "",
        "",
    };
    static const char *k_title[] = { "Remise a zero", "Trou 1", "Trou 1 : valeur", "Trou 2", "Trou 2 : valeur", "Quelle mesure ?", "", "Entraxe" };
    set_text(s_step, k_step[st]);
    set_text(s_title, st == ST_LEN ? (s_mode == MODE_OUTER ? "Ecart exterieur" : "Ecart interieur") : k_title[st]);
    if (st == ST_LEN) set_text(s_hint, s_mode == MODE_OUTER ? "Becs interieurs : du mur gauche du trou 1\nau mur droit du trou 2, puis bouton principal"
                                                            : "Becs exterieurs sur la matiere entre\nles deux trous, puis bouton principal");
    else set_text(s_hint, k_hint[st]);
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    diag_update(st);
    if (s_motion) ui_motion_run(s_motion, st == ST_A1 || st == ST_A2);    // adjusting a value: two arcs move on the sides of the screen
    show(s_val, st != ST_ZERO && st != ST_CHOOSE);
    show(s_sub, st != ST_CHOOSE);
    show(s_pill[0], st == ST_CHOOSE);
    show(s_pill[1], st == ST_CHOOSE);
    if (st == ST_CHOOSE) ui_pick_reset(s_pk, s_pill, 2, encoder_mm100());
    lv_obj_align(s_val, LV_ALIGN_CENTER, 0, st == ST_ZERO ? -28 : -2);
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 86 : 58);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 140 : 114);
    lv_obj_set_style_text_color(s_val, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(0xD8D2C4), 0);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    char a[24], b[96], c[24], d[24];
    int m = encoder_mm100();
    int press = s_pressed;
    s_pressed = 0;
    switch (s_state) {
    case ST_ZERO:
        fmt_mm(a, sizeof(a), m);
        snprintf(b, sizeof(b), "%s mm", a);
        set_text(s_sub, b);
        if (press) { encoder_zero(); chime(880, 1175, 1568); set_state(ST_D1); }
        break;
    case ST_D1:
    case ST_D2:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) { s_raw = m; s_anchor = m; chime(1175, 1568, 0); set_state(s_state + 1); }   // on to the fine adjustment
        break;
    case ST_A1:
    case ST_A2: {
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));       // the arcs turn with the caliper
        int v = s_raw + (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);               // sliding the caliper turns the value, geared down
        fmt_mm(a, sizeof(a), v);
        set_text(s_val, a);
        fmt_mm(a, sizeof(a), s_raw);
        snprintf(b, sizeof(b), "mesure %s", a);
        set_text(s_sub, b);
        if (press) {
            if (s_state == ST_A1) s_d1 = v; else s_d2 = v;
            chime(1175, 1568, 0);
            set_state(s_state == ST_A1 ? ST_D2 : ST_CHOOSE);
        }
        break;
    }
    case ST_CHOOSE: {                                        // two taps on the screen (pill_cb) or slide the caliper and press the main button
        const int sel = ui_pick_update(s_pk, s_pill, 2, m);
        if (press && sel >= 0) { s_mode = sel; chime(1175, 1568, 0); set_state(ST_LEN); }
        break;
    }
    case ST_LEN:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) {
            s_len = m;
            // outer span: entraxe = span - (d1 + d2) / 2     inner span: entraxe = span + (d1 + d2) / 2     (rounded to 0.01 mm)
            int t2 = s_mode == MODE_OUTER ? 2 * s_len - s_d1 - s_d2 : 2 * s_len + s_d1 + s_d2;
            int ent = t2 >= 0 ? (t2 + 1) / 2 : -((-t2 + 1) / 2);
            set_state(ST_RES);
            fmt_mm(a, sizeof(a), ent);
            set_text(s_val, a);
            set_text(s_sub, "mm");
            fmt_mm(a, sizeof(a), s_d1);
            fmt_mm(c, sizeof(c), s_d2);
            fmt_mm(d, sizeof(d), s_len);
            snprintf(b, sizeof(b), "d1 %s   d2 %s   %s %s", a, c, s_mode == MODE_OUTER ? "ext." : "int.", d);
            set_text(s_hint, b);                             // the measurements behind the result
            chime(1175, 1568, 1976);
        }
        break;
    default:                                                  // ST_RES: the result stays on screen
        if (s_res_ms < 1500) {                                // first 1.5 s: the main button is ignored (no accidental exit)
            s_res_ms += 50;
            if (s_res_ms >= 1500) { ui_home_select(s_home_band, 1); chime(1175, 1568, 0); }
        } else if (press) {
            home_cb(NULL);                                    // selected home band + main button = go home
        }
        break;
    }
}

static void pill_cb(lv_event_t *e)
{
    s_mode = (int)(intptr_t)lv_event_get_user_data(e);
    chime(1175, 1568, 0);
    set_state(ST_LEN);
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

static lv_obj_t *choice_pill(lv_obj_t *scr, const char *title, const char *sub, int y, int mode)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_set_size(p, 300, 70);
    lv_obj_set_style_radius(p, 35, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x2A241B), 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x5A4A32), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(EX_COL), 0);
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
    lv_obj_add_event_cb(p, pill_cb, LV_EVENT_CLICKED, (void *)(intptr_t)mode);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt = ui_zero_prompt_create(s_scr, EX_COL);

    // diagram container 330 x 90: two holes (52 px) and the dimension lines
    s_diag = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_diag);
    lv_obj_set_size(s_diag, 330, 90);
    lv_obj_align(s_diag, LV_ALIGN_CENTER, 0, -64);
    lv_obj_remove_flag(s_diag, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_c1 = hole(s_diag, 64, 4);
    s_c2 = hole(s_diag, 214, 4);
    s_ld1 = bar(s_diag, 64, 28, 52, 4);              // hole 1 diameter
    s_ld2 = bar(s_diag, 214, 28, 52, 4);             // hole 2 diameter
    s_llen = bar(s_diag, 64, 70, 202, 4);            // outer span (far walls)
    s_tk1 = bar(s_diag, 62, 60, 4, 24);
    s_tk2 = bar(s_diag, 264, 60, 4, 24);
    s_lin = bar(s_diag, 116, 28, 98, 4);             // inner span (the material between the holes)
    s_tk3 = bar(s_diag, 114, 16, 4, 28);
    s_tk4 = bar(s_diag, 212, 16, 4, 28);
    s_lcc = bar(s_diag, 90, 28, 150, 4);             // centre distance
    s_dot1 = bar(s_diag, 84, 24, 12, 12);
    s_dot2 = bar(s_diag, 234, 24, 12, 12);

    if (!s_big) s_big = ui_big_font();
    s_step  = label(s_scr, &lv_font_montserrat_14, COL_DIM, -150);
    s_title = label(s_scr, &lv_font_montserrat_28, EX_COL, -122);
    s_val   = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -2);
    s_sub   = label(s_scr, &lv_font_montserrat_28, 0xD8D2C4, 58);
    s_hint  = label(s_scr, &lv_font_montserrat_14, COL_DIM, 114);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 320);

    s_pill[0] = choice_pill(s_scr, "Ecart exterieur", "becs interieurs", 28, MODE_OUTER);
    s_pill[1] = choice_pill(s_scr, "Ecart interieur", "becs exterieurs", 108, MODE_INNER);

    s_motion = ui_motion_create(s_scr, EX_COL);
    s_home_band = ui_home_create(s_scr, 0x2A241B, 0x5A4A32, LV_SYMBOL_HOME, 30, home_cb);       // curved band on the bottom edge

    s_timer = lv_timer_create(tick, 50, NULL);
    lv_timer_pause(s_timer);
}

void entraxe_app_open(void)
{
    if (!s_scr) build();
    s_pressed = 0;
    s_mode = MODE_OUTER;
    set_state(ST_ZERO);                         // always start with a clean zero
    g_main_button_hook = on_main_button;
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
