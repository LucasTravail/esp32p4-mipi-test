// "Bord" app: distance from the centre of a hole to the edge of the part.
//   0 Depart   : clean zero (animated prompt, same as the other apps).
//   1 Trou     : diameter of the hole (inside jaws), main button captures the reading.
//   2 Valeur   : fine adjustment of that diameter: slide the caliper, geared down (1 mm of travel = 0.01 mm), main button confirms.
//   3 Matiere  : the material between the edge and the hole (outside jaws: one jaw in the hole on its near wall, the other on the edge),
//                main button captures the reading.
//   4 Resultat : centre to edge = material + diameter / 2. Main button = measure another hole (back to the zero).
// A small diagram of the edge and the hole shows which dimension is being measured. The main button is taken over through
// g_main_button_hook (c2.c) while the app is open; the round home button (big) goes straight to the gauge. Values are in 1/100 mm.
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
void ui_home_select(lv_obj_t *o, int on);
static void home_cb(lv_event_t *e);
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);
lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent);        // ui_motion.c
void ui_motion_run(lv_obj_t *m, bool run);
void ui_motion_drive(lv_obj_t *m, float degrees);
int ui_motion_nudge(lv_obj_t *m);                   // touch arrows: net +-0.01 steps

#define BD_COL    0xFF2D55   // the app colour (pink-red), used by the app list too
#define COL_GREY  0x4A4F63
#define COL_DIM   0x8A8FA3
#define GEAR      100        // 1 mm of caliper travel = 0.01 mm of adjustment

enum { ST_ZERO, ST_D, ST_ADJ, ST_LEN, ST_RES };

static lv_obj_t *s_scr, *s_step, *s_title, *s_val, *s_sub, *s_hint, *s_prompt, *s_diag, *s_motion;
static lv_obj_t *s_edge, *s_hole, *s_ld, *s_lweb, *s_tk1, *s_tk2, *s_lcc, *s_dot;
static lv_timer_t *s_timer;
static lv_font_t *s_big;
static int s_state, s_raw, s_anchor, s_d, s_web;
static volatile int s_pressed;
static lv_obj_t *s_home_band;
static int s_res_ms;                    // time spent on the result screen: after 1.5 s the home band is selected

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

// ---- the small diagram: the edge of the part (left) and a hole, and the dimension being measured ----
static lv_obj_t *bar(lv_obj_t *parent, int x, int y, int w, int h, uint32_t col)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, h > w ? w / 2 : h / 2, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    return o;
}

static void diag_update(int st)
{
    const int d = st == ST_D || st == ST_ADJ, web = st == ST_LEN, res = st == ST_RES;
    lv_obj_set_style_border_color(s_hole, lv_color_hex(d || res ? BD_COL : COL_GREY), 0);
    lv_obj_set_style_bg_color(s_edge, lv_color_hex(web || res ? BD_COL : COL_GREY), 0);
    show(s_ld, d);
    show(s_lweb, web);
    show(s_tk1, web);
    show(s_tk2, web);
    show(s_lcc, res);
    show(s_dot, res);
    show(s_diag, st != ST_ZERO);
}

static void set_state(int st)
{
    s_state = st;
    s_res_ms = 0;
    if (s_home_band) ui_home_select(s_home_band, 0);
    static const char *k_step[] = { "", "1 / 3", "2 / 3", "3 / 3", "RESULTAT" };
    static const char *k_hint[] = {
        "Poussez le coulisseau tout a gauche,\npuis appuyez sur le bouton principal",
        "Diametre du trou (becs interieurs),\npuis appuyez sur le bouton principal",
        "Faites glisser le coulisseau pour regler\nla valeur (1 mm = 0,01 mm),\npuis bouton principal",
        "Becs exterieurs : un dans le trou,\nl'autre sur le bord, puis bouton principal",
        "",
    };
    static const char *k_title[] = { "Remise a zero", "Trou", "Trou : valeur", "Matiere au bord", "Centre au bord" };
    set_text(s_step, k_step[st]);
    set_text(s_title, k_title[st]);
    set_text(s_hint, k_hint[st]);
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    diag_update(st);
    ui_motion_run(s_motion, st == ST_ADJ);       // adjusting a value: two arcs move on the sides of the screen
    show(s_val, st != ST_ZERO);
    lv_obj_align(s_val, LV_ALIGN_CENTER, 0, st == ST_ZERO ? -28 : -2);
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 86 : 58);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 140 : 114);
    lv_obj_set_style_text_color(s_val, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(0xD8D2C4), 0);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    char a[24], b[96], c[24];
    int m = encoder_mm100();
    int press = s_pressed;
    s_pressed = 0;
    switch (s_state) {
    case ST_ZERO:
        fmt_mm(a, sizeof(a), m);
        snprintf(b, sizeof(b), "%s mm", a);
        set_text(s_sub, b);
        if (press) { encoder_zero(); chime(880, 1175, 1568); set_state(ST_D); }
        break;
    case ST_D:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) { s_raw = m; s_anchor = m; chime(1175, 1568, 0); set_state(ST_ADJ); }   // on to the fine adjustment
        break;
    case ST_ADJ: {
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));       // the arcs turn with the caliper
        int v = s_raw + (m - s_anchor) / GEAR + ui_motion_nudge(s_motion);               // sliding the caliper turns the value, geared down
        fmt_mm(a, sizeof(a), v);
        set_text(s_val, a);
        fmt_mm(a, sizeof(a), s_raw);
        snprintf(b, sizeof(b), "mesure %s", a);
        set_text(s_sub, b);
        if (press) { s_d = v; chime(1175, 1568, 0); set_state(ST_LEN); }
        break;
    }
    case ST_LEN:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) {
            s_web = m;
            int t2 = 2 * s_web + s_d;                        // centre to edge = material + diameter / 2, rounded to 0.01 mm
            int centre = t2 >= 0 ? (t2 + 1) / 2 : -((-t2 + 1) / 2);
            set_state(ST_RES);
            fmt_mm(a, sizeof(a), centre);
            set_text(s_val, a);
            set_text(s_sub, "mm");
            fmt_mm(a, sizeof(a), s_d);
            fmt_mm(c, sizeof(c), s_web);
            snprintf(b, sizeof(b), "trou %s   matiere %s", a, c);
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

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt = ui_zero_prompt_create(s_scr, BD_COL);

    // diagram container 330 x 90: the edge of the part on the left, a hole (52 px) and the dimension lines
    s_diag = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_diag);
    lv_obj_set_size(s_diag, 330, 90);
    lv_obj_align(s_diag, LV_ALIGN_CENTER, 0, -64);
    lv_obj_remove_flag(s_diag, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_edge = bar(s_diag, 40, 0, 6, 90, COL_GREY);                  // the edge of the part
    s_hole = lv_obj_create(s_diag);
    lv_obj_remove_style_all(s_hole);
    lv_obj_set_pos(s_hole, 150, 4);
    lv_obj_set_size(s_hole, 52, 52);
    lv_obj_set_style_radius(s_hole, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_hole, 4, 0);
    lv_obj_set_style_border_color(s_hole, lv_color_hex(COL_GREY), 0);
    lv_obj_set_style_bg_opa(s_hole, LV_OPA_TRANSP, 0);
    s_ld   = bar(s_diag, 150, 28, 52, 4, BD_COL);                  // hole diameter
    s_lweb = bar(s_diag, 46, 70, 104, 4, BD_COL);                  // material: edge to the near wall of the hole
    s_tk1  = bar(s_diag, 44, 60, 4, 24, BD_COL);
    s_tk2  = bar(s_diag, 148, 60, 4, 24, BD_COL);
    s_lcc  = bar(s_diag, 46, 28, 130, 4, BD_COL);                  // centre to edge
    s_dot  = bar(s_diag, 170, 24, 12, 12, BD_COL);

    if (!s_big) s_big = ui_big_font();
    s_step  = label(s_scr, &lv_font_montserrat_14, COL_DIM, -150);
    s_title = label(s_scr, &lv_font_montserrat_28, BD_COL, -122);
    s_val   = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -2);
    s_sub   = label(s_scr, &lv_font_montserrat_28, 0xD8D2C4, 58);
    s_hint  = label(s_scr, &lv_font_montserrat_14, COL_DIM, 114);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 320);

    s_motion = ui_motion_create(s_scr, BD_COL);
    s_home_band = ui_home_create(s_scr, 0x2E1A20, 0x5E3440, LV_SYMBOL_HOME, 30, home_cb);       // curved band on the bottom edge

    s_timer = lv_timer_create(tick, 50, NULL);
    lv_timer_pause(s_timer);
}

void bord_app_open(void)
{
    if (!s_scr) build();
    s_pressed = 0;
    set_state(ST_ZERO);                         // always start with a clean zero
    g_main_button_hook = on_main_button;
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
