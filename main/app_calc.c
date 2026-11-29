// "Calcul" app: a calculator fed by the caliper, e.g. to mark the middle of a batten (measure, divide by 2, set the jaws on the result).
//   0 Remise a zero : clean zero (animated prompt).
//   1 Mesure        : slide the caliper, main button captures the first value.
//   2 Menu          : the result is shown big, a small line above keeps the whole calculation ("52.40 - 12.00 / 2").
//                     Six buttons: / 2   / 3   / 4  (applied at once)   - mes.   + mes.  (the next capture is subtracted / added)   Tracer.
//                     The calculation can be chained as long as needed. The refresh button starts a new one (new first measurement).
//   3 Mesure +/-    : live reading, main button captures the second value and applies the operation.
//   4 Tracer        : the caliper itself is the target: the big value is the live reading, the line below tells how far to open (amber)
//                     or close it, and turns green "OK" within 0.05 mm of the result: the jaws are set, mark the part.
// Values in 1/100 mm. The main button is taken over through g_main_button_hook (c2.c); the big round home button goes to the gauge.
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

#define CA_COL    0x30D158   // the app colour (green), used by the app list too
#define COL_DIM   0x8A8FA3
#define COL_OK    0x34C759
#define COL_TODO  0xFF9F0A
#define TRACE_TOL 5          // 0.05 mm

enum { ST_ZERO, ST_MEAS, ST_MENU, ST_OPMEAS, ST_TRACE };
enum { B_D2, B_D3, B_D4, B_SUB, B_ADD, B_TRACE, B_COUNT };

static lv_obj_t *s_scr, *s_expr, *s_val, *s_sub, *s_hint, *s_prompt, *s_btn[B_COUNT], *s_redo;
static lv_timer_t *s_timer;
static lv_font_t *s_big;
static int s_state, s_acc, s_sign = 1, s_ok_last = -1;
static char s_expr_txt[96];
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

static void expr_add(const char *t)                  // append to the calculation line, keep the tail when it gets long
{
    size_t n = strlen(s_expr_txt);
    snprintf(s_expr_txt + n, sizeof(s_expr_txt) - n, "%s", t);
    n = strlen(s_expr_txt);
    if (n > 34) {
        memmove(s_expr_txt + 2, s_expr_txt + n - 32, 33);
        s_expr_txt[0] = '.';
        s_expr_txt[1] = '.';
    }
}

static void show_menu(void)
{
    char a[24];
    fmt_mm(a, sizeof(a), s_acc);
    set_text(s_val, a);
    set_text(s_sub, "mm");
    set_text(s_expr, s_expr_txt);
}

static void set_state(int st)
{
    s_state = st;
    s_pressed = 0;
    s_ok_last = -1;
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    for (int i = 0; i < B_COUNT; i++) show(s_btn[i], st == ST_MENU);
    if (st == ST_MENU) ui_pick_reset(s_pk, s_btn, B_COUNT, encoder_mm100());
    show(s_redo, st != ST_ZERO && st != ST_MEAS);
    show(s_val, st != ST_ZERO);
    show(s_expr, st == ST_MENU || st == ST_OPMEAS);
    lv_obj_set_style_text_color(s_val, lv_color_white(), 0);
    lv_obj_set_style_text_color(s_sub, lv_color_hex(0xC9E8D2), 0);
    switch (st) {
    case ST_ZERO:
        set_text(s_hint, "Poussez le coulisseau tout a gauche,\npuis appuyez sur le bouton principal");
        break;
    case ST_MEAS:
        set_text(s_hint, "Mesurez, puis appuyez\nsur le bouton principal");
        break;
    case ST_MENU:
        set_text(s_hint, "");
        show_menu();
        break;
    case ST_OPMEAS:
        set_text(s_hint, s_sign < 0 ? "Mesure a retrancher,\npuis bouton principal" : "Mesure a ajouter,\npuis bouton principal");
        break;
    default:
        set_text(s_hint, "Ouvrez ou fermez le pied sur le resultat,\npuis tracez. Bouton principal = retour");
        break;
    }
    lv_obj_align(s_sub, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 80 : -38);
    lv_obj_align(s_hint, LV_ALIGN_CENTER, 0, st == ST_ZERO ? 122 : (st == ST_MENU ? 106 : 70));
}

static void apply_div(int k)
{
    const int half = k / 2;
    s_acc = s_acc >= 0 ? (s_acc + half) / k : -((-s_acc + half) / k);     // rounded to 0.01 mm
    char t[16];
    snprintf(t, sizeof(t), " / %d", k);
    expr_add(t);
    chime(1175, 1568, 0);
    show_menu();
}

static void do_key(int id)
{
    switch (id) {
    case B_D2: apply_div(2); break;
    case B_D3: apply_div(3); break;
    case B_D4: apply_div(4); break;
    case B_SUB: s_sign = -1; chime(988, 1319, 0); set_state(ST_OPMEAS); break;
    case B_ADD: s_sign = 1; chime(988, 1319, 0); set_state(ST_OPMEAS); break;
    default: chime(1175, 1568, 1976); set_state(ST_TRACE); break;
    }
}

static void btn_cb(lv_event_t *e)
{
    do_key((int)(intptr_t)lv_event_get_user_data(e));
}

static void redo_cb(lv_event_t *e)                   // new calculation: new first measurement (the zero stays)
{
    (void)e;
    chime(880, 660, 0);
    set_state(ST_MEAS);
}

static void tick(lv_timer_t *t)
{
    (void)t;
    char a[24], b[64];
    const int m = encoder_mm100();
    const int press = s_pressed;
    s_pressed = 0;
    switch (s_state) {
    case ST_ZERO:
        fmt_mm(a, sizeof(a), m);
        snprintf(b, sizeof(b), "%s mm", a);
        set_text(s_sub, b);
        if (press) { encoder_zero(); chime(880, 1175, 1568); set_state(ST_MEAS); }
        break;
    case ST_MEAS:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        set_text(s_sub, "mm");
        if (press) {
            s_acc = m;
            snprintf(s_expr_txt, sizeof(s_expr_txt), "%s", a);
            chime(1175, 1568, 0);
            set_state(ST_MENU);
        }
        break;
    case ST_MENU: {                                          // keys: tap, or slide the caliper to choose and press the main button
        const int sel = ui_pick_update(s_pk, s_btn, B_COUNT, m);
        if (press && sel >= 0) do_key(sel);
        break;
    }
    case ST_OPMEAS:
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        snprintf(b, sizeof(b), "%s mm", s_sign < 0 ? "-" : "+");
        set_text(s_sub, b);
        if (press) {
            s_acc += s_sign * m;
            snprintf(b, sizeof(b), " %s %s", s_sign < 0 ? "-" : "+", a);
            expr_add(b);
            chime(1175, 1568, 0);
            set_state(ST_MENU);
        }
        break;
    default: {                                               // ST_TRACE
        if (press) { chime(1568, 1175, 0); set_state(ST_MENU); break; }
        const int delta = m - s_acc;
        const int ok = delta <= TRACE_TOL && delta >= -TRACE_TOL;
        fmt_mm(a, sizeof(a), m);
        set_text(s_val, a);
        if (ok) {
            set_text(s_sub, "OK");
        } else {
            char d[24];
            fmt_mm(d, sizeof(d), delta < 0 ? -delta : delta);
            snprintf(b, sizeof(b), "%s %s", delta < 0 ? "Ouvrir" : "Fermer", d);
            set_text(s_sub, b);
        }
        fmt_mm(a, sizeof(a), s_acc);
        snprintf(b, sizeof(b), "resultat %s mm", a);
        set_text(s_expr, b);
        show(s_expr, 1);
        if (ok != s_ok_last) {
            if (s_ok_last >= 0) ui_beep(ok ? 1320 : 440, ok ? 90 : 120);
            s_ok_last = ok;
            lv_obj_set_style_text_color(s_val, lv_color_hex(ok ? COL_OK : 0xFFFFFF), 0);
            lv_obj_set_style_text_color(s_sub, lv_color_hex(ok ? COL_OK : COL_TODO), 0);
        }
        break;
    }
    }
}

static void home_cb(lv_event_t *e)
{
    (void)e;
    g_main_button_hook = NULL;
    lv_timer_pause(s_timer);
    ui_zero_prompt_run(s_prompt, false);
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

static lv_obj_t *key(lv_obj_t *scr, int x, int y, int w, const char *text, uint32_t bg, int id)
{
    lv_obj_t *b = lv_obj_create(scr);
    lv_obj_set_size(b, w, 58);
    lv_obj_set_style_radius(b, 29, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x3A5A44), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(b, LV_ALIGN_CENTER, x, y);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)id);
    lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    return b;
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt = ui_zero_prompt_create(s_scr, CA_COL);

    if (!s_big) s_big = ui_big_font();
    s_expr = label(s_scr, &lv_font_montserrat_14, 0x9BC7A8, -128);
    s_val  = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -80);
    s_sub  = label(s_scr, &lv_font_montserrat_28, 0xC9E8D2, -38);
    s_hint = label(s_scr, &lv_font_montserrat_14, COL_DIM, 106);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 330);

    // 2 rows of 3 keys: divisions on top, then "- measure", "+ measure", "trace"
    s_btn[B_D2]    = key(s_scr, -106, 22, 98, "/ 2", 0x1E3A2A, B_D2);
    s_btn[B_D3]    = key(s_scr, 0, 22, 98, "/ 3", 0x1E3A2A, B_D3);
    s_btn[B_D4]    = key(s_scr, 106, 22, 98, "/ 4", 0x1E3A2A, B_D4);
    s_btn[B_SUB]   = key(s_scr, -106, 88, 98, "- mes", 0x3A2A1E, B_SUB);
    s_btn[B_ADD]   = key(s_scr, 0, 88, 98, "+ mes", 0x3A2A1E, B_ADD);
    s_btn[B_TRACE] = key(s_scr, 106, 88, 98, "Trace", 0x1E3A55, B_TRACE);

    lv_obj_t *r = lv_obj_create(s_scr);              // new calculation
    s_redo = r;
    lv_obj_set_size(r, 50, 50);
    lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x1E3A2A), 0);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x3A5A44), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(r, LV_ALIGN_TOP_LEFT, 63, 330);                    // lower left, beside the home band
    lv_obj_t *rl = lv_label_create(r);
    lv_label_set_text(rl, LV_SYMBOL_REFRESH);
    lv_obj_set_style_text_font(rl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(rl, lv_color_white(), 0);
    lv_obj_center(rl);
    lv_obj_add_event_cb(r, redo_cb, LV_EVENT_CLICKED, NULL);

    ui_home_create(s_scr, 0x1E3A2A, 0x3A5A44, LV_SYMBOL_HOME, 30, home_cb);       // curved band on the bottom edge

    s_timer = lv_timer_create(tick, 50, NULL);
    lv_timer_pause(s_timer);
}

void calc_app_open(void)
{
    if (!s_scr) build();
    set_state(ST_ZERO);                         // always start with a clean zero
    g_main_button_hook = on_main_button;
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
