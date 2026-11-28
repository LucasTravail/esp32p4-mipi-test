// "Vis" app: identifies a thread from one diameter measurement, no capture button.
//   1. Vis (external thread) or Taraudage (tapped hole)
//   2. Metrique or Pouces (UNC / UNF)
//   3. live: slide the caliper on the screw (major diameter) or in the hole (minor diameter, the jaws touch the thread crests) and the nearest
//      standard thread is shown at once: "M12", its coarse pitch, the fine pitch (or the tap drill for a hole). The main button still zeroes.
// Tables: ISO metric coarse + one common fine pitch, Unified inch (UNC / UNF). Internal thread minor diameter D1 = D - 1.0825 * pitch.
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

extern void (*volatile g_main_button_hook)(void);        // c2.c
int encoder_mm100(void);                                 // encoder.c
void ui_beep(unsigned hz, unsigned ms);                  // c2.c
void nav_app_open(lv_obj_t *scr);                        // main.c
void nav_app_home(void);
void ui_pick_reset(int *pk, lv_obj_t **items, int n, int m);      // ui_pick.c: choose with the caliper
int ui_pick_update(int *pk, lv_obj_t **items, int n, int m);
lv_obj_t *ui_home_create(lv_obj_t *parent, uint32_t col, uint32_t col_pressed, const char *sym, float half_span_deg, lv_event_cb_t cb);   // ui_home.c
void encoder_zero(void);
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);

#define VIS_COL   0xAF52DE   // the app colour (purple), used by the app list too
#define COL_DIM   0x8A8FA3
#define MIN_DIA   150        // below 1.5 mm: nothing between the jaws
#define MAX_ERR   80         // beyond 0.8 mm from every standard size: not a standard thread

typedef struct { const char *name; int d100, pc100, pf100; } metric_t;     // pitches in 1/100 mm, 0 = no fine pitch
static const metric_t k_metric[] = {
    {"M2", 200, 40, 25}, {"M2.5", 250, 45, 35}, {"M3", 300, 50, 35}, {"M3.5", 350, 60, 35}, {"M4", 400, 70, 50}, {"M5", 500, 80, 50},
    {"M6", 600, 100, 75}, {"M8", 800, 125, 100}, {"M10", 1000, 150, 125}, {"M12", 1200, 175, 150}, {"M14", 1400, 200, 150},
    {"M16", 1600, 200, 150}, {"M18", 1800, 250, 150}, {"M20", 2000, 250, 150}, {"M22", 2200, 250, 150}, {"M24", 2400, 300, 200},
    {"M27", 2700, 300, 200}, {"M30", 3000, 350, 200}, {"M33", 3300, 350, 200}, {"M36", 3600, 400, 300}, {"M39", 3900, 400, 300},
    {"M42", 4200, 450, 300}, {"M48", 4800, 500, 300},
};
typedef struct { const char *name; int d100, unc, unf; } inch_t;           // d100: nominal diameter in 1/100 mm, threads per inch
static const inch_t k_inch[] = {
    {"#4", 284, 40, 48}, {"#6", 351, 32, 40}, {"#8", 417, 32, 36}, {"#10", 483, 24, 32}, {"1/4", 635, 20, 28}, {"5/16", 794, 18, 24},
    {"3/8", 953, 16, 24}, {"7/16", 1111, 14, 20}, {"1/2", 1270, 13, 20}, {"9/16", 1429, 12, 18}, {"5/8", 1588, 11, 18},
    {"3/4", 1905, 10, 16}, {"7/8", 2223, 9, 14}, {"1", 2540, 8, 12},
};
#define N_METRIC ((int)(sizeof(k_metric) / sizeof(k_metric[0])))
#define N_INCH   ((int)(sizeof(k_inch) / sizeof(k_inch[0])))

enum { ST_KIND, ST_STD, ST_ZERO, ST_MEAS };

static lv_obj_t *s_scr, *s_ctx, *s_q, *s_pill[2], *s_back, *s_prompt;
static volatile int s_pressed;
static int s_pk[2];
static lv_obj_t *s_name, *s_l1, *s_l2, *s_meas;
static lv_timer_t *s_timer;
static int s_state, s_internal, s_inch;
static int s_cur = -1, s_cur_err;             // current candidate (row * 2 + variant) and its distance, for the hysteresis

static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void show(lv_obj_t *o, int on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void on_main_button(void)         // inputs task: just a flag
{
    s_pressed = 1;
}

static void chime(unsigned a, unsigned b)
{
    ui_beep(a, 55);
    ui_beep(b, 100);
}

static void fmt2(char *b, size_t n, int v100)       // 1/100 -> "d.dd"
{
    int a = v100 < 0 ? -v100 : v100;
    snprintf(b, n, "%s%d.%02d", v100 < 0 ? "-" : "", a / 100, a % 100);
}

// reference diameter (1/100 mm) of candidate (row, variant): the major diameter for a screw, the minor one for a tapped hole
static int cand_ref(int row, int var)
{
    if (!s_internal) return s_inch ? k_inch[row].d100 : k_metric[row].d100;
    if (s_inch) {
        const int tpi = var ? k_inch[row].unf : k_inch[row].unc;
        return k_inch[row].d100 - (int)(2749.55f / (float)tpi + 0.5f);       // 1.0825 * 25.4 mm / tpi, in 1/100 mm
    }
    const int p = var ? k_metric[row].pf100 : k_metric[row].pc100;
    return k_metric[row].d100 - (1083 * p + 500) / 1000;                     // D - 1.0825 * p
}

static int cand_valid(int row, int var)
{
    if (!var) return 1;
    if (!s_internal) return 0;                                                // a screw shows both pitches on the same size
    return s_inch ? 1 : k_metric[row].pf100 > 0;
}

static void show_candidate(int key, int meas)
{
    const int row = key >> 1, var = key & 1;
    char a[48], b[48], c[48], m[48];
    if (s_inch) {
        const inch_t *t = &k_inch[row];
        if (!s_internal) {
            snprintf(a, sizeof(a), "%s", t->name);
            snprintf(b, sizeof(b), "%d UNC  /  %d UNF", t->unc, t->unf);
            snprintf(c, sizeof(c), "pas %d.%02d / %d.%02d mm", 2540 / t->unc / 100, (2540 / t->unc) % 100, 2540 / t->unf / 100, (2540 / t->unf) % 100);
        } else {
            const int tpi = var ? t->unf : t->unc;
            snprintf(a, sizeof(a), "%s-%d", t->name, tpi);
            snprintf(b, sizeof(b), "%s  %d filets/po", var ? "UNF" : "UNC", tpi);
            snprintf(c, sizeof(c), "pas %d.%02d mm", 2540 / tpi / 100, (2540 / tpi) % 100);
        }
        const int v = (int)((long)meas * 10000L / 2540L);
        snprintf(m, sizeof(m), "%d.%04d po", v / 10000, v % 10000);
    } else {
        const metric_t *t = &k_metric[row];
        char p1[16], p2[16];
        fmt2(p1, sizeof(p1), t->pc100);
        fmt2(p2, sizeof(p2), t->pf100);
        if (!s_internal) {
            snprintf(a, sizeof(a), "%s", t->name);
            snprintf(b, sizeof(b), "Pas %s", p1);
            if (t->pf100) snprintf(c, sizeof(c), "Fin %s", p2); else c[0] = 0;
        } else {
            const int p = var ? t->pf100 : t->pc100;
            char pp[16];
            fmt2(pp, sizeof(pp), p);
            if (var) snprintf(a, sizeof(a), "%sx%s", t->name, pp); else snprintf(a, sizeof(a), "%s", t->name);
            snprintf(b, sizeof(b), "%s %s", var ? "Pas fin" : "Pas", pp);
            const int drill = (t->d100 - p + 5) / 10;                         // tap drill = D - pitch, to 0.1 mm
            snprintf(c, sizeof(c), "Foret %d.%d", drill / 10, drill % 10);
        }
        char mv[16];
        fmt2(mv, sizeof(mv), meas);
        snprintf(m, sizeof(m), "%s mm", mv);
    }
    lv_obj_set_style_text_color(s_name, lv_color_hex(VIS_COL), 0);
    set_text(s_name, a);
    set_text(s_l1, b);
    set_text(s_l2, c);
    set_text(s_meas, m);
}

static void set_state(int st)
{
    s_state = st;
    s_cur = -1;
    s_pressed = 0;
    g_main_button_hook = (st == ST_ZERO || st == ST_KIND || st == ST_STD) ? on_main_button : NULL;    // zero step: the main button confirms the zero; afterwards it keeps its normal job
    ui_zero_prompt_run(s_prompt, st == ST_ZERO);
    if (st == ST_KIND || st == ST_STD) ui_pick_reset(s_pk, s_pill, 2, encoder_mm100());
    show(s_q, st == ST_KIND || st == ST_STD);
    show(s_pill[0], st == ST_KIND || st == ST_STD);
    show(s_pill[1], st == ST_KIND || st == ST_STD);
    show(s_back, st != ST_KIND);
    show(s_name, st == ST_MEAS);
    show(s_l1, st == ST_MEAS);
    show(s_l2, st == ST_MEAS);
    show(s_meas, st == ST_MEAS);
    char t[48];
    if (st == ST_KIND) {
        set_text(s_ctx, "");
        set_text(s_q, "Que mesurez-vous ?");
        lv_label_set_text(lv_obj_get_child(s_pill[0], 0), "Vis");
        lv_label_set_text(lv_obj_get_child(s_pill[0], 1), "filetage exterieur");
        lv_label_set_text(lv_obj_get_child(s_pill[1], 0), "Taraudage");
        lv_label_set_text(lv_obj_get_child(s_pill[1], 1), "trou taraude");
    } else if (st == ST_STD) {
        snprintf(t, sizeof(t), "%s", s_internal ? "TARAUDAGE" : "VIS");
        set_text(s_ctx, t);
        set_text(s_q, "Quel systeme ?");
        lv_label_set_text(lv_obj_get_child(s_pill[0], 0), "Metrique");
        lv_label_set_text(lv_obj_get_child(s_pill[0], 1), "M3, M5, M12 ...");
        lv_label_set_text(lv_obj_get_child(s_pill[1], 0), "Pouces");
        lv_label_set_text(lv_obj_get_child(s_pill[1], 1), "UNC / UNF");
    } else if (st == ST_ZERO) {
        snprintf(t, sizeof(t), "%s  -  %s", s_internal ? "TARAUDAGE" : "VIS", s_inch ? "POUCES" : "METRIQUE");
        set_text(s_ctx, t);
    } else {
        snprintf(t, sizeof(t), "%s  -  %s", s_internal ? "TARAUDAGE" : "VIS", s_inch ? "POUCES" : "METRIQUE");
        set_text(s_ctx, t);
    }
}

static void pill_cb(lv_event_t *e)
{
    const int which = (int)(intptr_t)lv_event_get_user_data(e);
    chime(1175, 1568);
    if (s_state == ST_KIND) { s_internal = which; set_state(ST_STD); }
    else if (s_state == ST_STD) { s_inch = which; set_state(ST_ZERO); }       // always a clean zero before measuring
}

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_beep(880, 60);
    if (s_state == ST_MEAS || s_state == ST_ZERO) set_state(ST_STD);
    else if (s_state == ST_STD) set_state(ST_KIND);
}

static void home_cb(lv_event_t *e)
{
    (void)e;
    g_main_button_hook = NULL;
    ui_zero_prompt_run(s_prompt, false);
    lv_timer_pause(s_timer);
    nav_app_home();
}

static void tick(lv_timer_t *t)
{
    (void)t;
    if (s_state == ST_KIND || s_state == ST_STD) {          // slide the caliper to choose, main button to confirm (or tap)
        const int sel = ui_pick_update(s_pk, s_pill, 2, encoder_mm100());
        if (s_pressed) {
            s_pressed = 0;
            if (sel >= 0) {
                chime(1175, 1568);
                if (s_state == ST_KIND) { s_internal = sel; set_state(ST_STD); }
                else { s_inch = sel; set_state(ST_ZERO); }
            }
        }
        return;
    }
    if (s_state == ST_ZERO && s_pressed) {
        s_pressed = 0;
        encoder_zero();
        chime(1000, 1500);
        set_state(ST_MEAS);
        return;
    }
    if (s_state != ST_MEAS) return;
    const int m = encoder_mm100();
    if (m < MIN_DIA) {                                                       // nothing between the jaws
        s_cur = -1;
        lv_obj_set_style_text_color(s_name, lv_color_hex(COL_DIM), 0);
        set_text(s_name, "--");
        set_text(s_l1, s_internal ? "Becs dans" : "Serrez la vis");
        set_text(s_l2, s_internal ? "le trou" : "entre les becs");
        set_text(s_meas, "");
        return;
    }
    const int n = s_inch ? N_INCH : N_METRIC;
    int best = -1, best_err = 1 << 30;
    for (int r = 0; r < n; r++) {
        for (int v = 0; v < 2; v++) {
            if (!cand_valid(r, v)) continue;
            const int err = m > cand_ref(r, v) ? m - cand_ref(r, v) : cand_ref(r, v) - m;
            if (err < best_err) { best_err = err; best = r * 2 + v; }
        }
    }
    if (s_cur >= 0 && best != s_cur) {                                       // hysteresis: keep the current one unless the new one is clearly closer
        const int cr = cand_ref(s_cur >> 1, s_cur & 1);
        const int cur_err = m > cr ? m - cr : cr - m;
        if (best_err > cur_err - 5) { best = s_cur; best_err = cur_err; }
    }
    if (best_err > MAX_ERR) {
        s_cur = -1;
        lv_obj_set_style_text_color(s_name, lv_color_hex(COL_DIM), 0);
        set_text(s_name, "?");
        set_text(s_l1, "Hors norme");
        set_text(s_l2, "");
        char mv[16];
        fmt2(mv, sizeof(mv), m);
        char out[24];
        snprintf(out, sizeof(out), "%s mm", mv);
        set_text(s_meas, out);
        return;
    }
    if (best != s_cur) ui_beep(1568, 25);                                    // a new size: a tick
    s_cur = best;
    s_cur_err = best_err;
    show_candidate(best, m);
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

static lv_obj_t *pill(lv_obj_t *scr, int y, int which)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_set_size(p, 300, 70);
    lv_obj_set_style_radius(p, 35, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x2A1B33), 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x5A3A6E), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 2, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(VIS_COL), 0);
    lv_obj_set_style_pad_all(p, 0, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(p, LV_ALIGN_CENTER, 0, y);
    lv_obj_t *t = lv_label_create(p);                // child 0: title
    lv_label_set_text(t, "");
    lv_obj_set_style_text_font(t, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(t, lv_color_white(), 0);
    lv_obj_align(t, LV_ALIGN_CENTER, 0, -11);
    lv_obj_t *s = lv_label_create(p);                // child 1: subtitle
    lv_label_set_text(s, "");
    lv_obj_set_style_text_font(s, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s, lv_color_hex(COL_DIM), 0);
    lv_obj_align(s, LV_ALIGN_CENTER, 0, 18);
    lv_obj_add_event_cb(p, pill_cb, LV_EVENT_CLICKED, (void *)(intptr_t)which);
    return p;
}

static lv_obj_t *round_btn(lv_obj_t *scr, int size, int x, const char *sym, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_obj_create(scr);
    lv_obj_set_size(b, size, size);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x2A1B33), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x5A3A6E), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, x, -14);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void build(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    s_prompt = ui_zero_prompt_create(s_scr, VIS_COL);
    s_ctx  = label(s_scr, &lv_font_montserrat_14, COL_DIM, -150);
    s_q    = label(s_scr, &lv_font_montserrat_28, VIS_COL, -92);
    s_pill[0] = pill(s_scr, -20, 0);
    s_pill[1] = pill(s_scr, 62, 1);
    s_name = label(s_scr, &lv_font_montserrat_48, VIS_COL, -90);
    s_l1   = label(s_scr, &lv_font_montserrat_28, 0xFFFFFF, -20);
    s_l2   = label(s_scr, &lv_font_montserrat_28, 0xD8D2C4, 28);
    s_meas = label(s_scr, &lv_font_montserrat_28, COL_DIM, 84);

    s_back = round_btn(s_scr, 50, 0, LV_SYMBOL_LEFT, back_cb);
    lv_obj_align(s_back, LV_ALIGN_TOP_LEFT, 63, 330);          // lower left, beside the home band
    ui_home_create(s_scr, 0x2A1B33, 0x5A3A6E, LV_SYMBOL_HOME, 30, home_cb);       // curved band on the bottom edge

    s_timer = lv_timer_create(tick, 100, NULL);
    lv_timer_pause(s_timer);
}

void vis_app_open(void)
{
    if (!s_scr) build();
    g_main_button_hook = NULL;                   // the main button keeps its normal job: zero
    set_state(ST_KIND);
    lv_timer_resume(s_timer);
    nav_app_open(s_scr);
}
