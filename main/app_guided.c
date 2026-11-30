// Guided measurement, driven by the phone app over Bluetooth (protocol v2, docs/BLE_PROTOCOL.md):
//   0x12 <title>                      context title shown on the screens
//   0x10 <flags> <step> <total> <lab> "measure dimension <lab>" (flags bit0: zero first)
//   0x11                              end of session: back to the normal screen
// The phone commands arrive from the C2 link task (c2.c) through a queue; everything on screen runs in an LVGL timer. The main button is
// taken over (g_main_button_hook): first press zeroes (if asked), the next press captures the value and sends it back (c2_send_capture).
// The round cross button cancels on the caliper (capture type 2).
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

lv_font_t *ui_big_font(void);                             // ui_font.c: one shared 60 px digit font
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

extern const uint8_t value_font_start[] asm("_binary_value_font_ttf_start");
extern const uint8_t value_font_end[] asm("_binary_value_font_ttf_end");
extern void (*volatile g_main_button_hook)(void);        // c2.c
extern volatile int g_unit_inch;                         // main.c
int encoder_mm100(void);                                 // encoder.c
void encoder_zero(void);
void ui_beep(unsigned hz, unsigned ms);
void cdc_log(const char *fmt, ...);                  // c2.c
void c2_send_capture(int type, int mm100, const char *label);
void nav_app_open(lv_obj_t *scr);                        // main.c
void nav_app_home(void);
lv_obj_t *ui_home_create(lv_obj_t *parent, uint32_t col, uint32_t col_pressed, const char *sym, float half_span_deg, lv_event_cb_t cb);   // ui_home.c
lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent);   // ui_zero.c
void ui_zero_prompt_run(lv_obj_t *box, bool run);
lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent);        // ui_motion.c
void ui_motion_run(lv_obj_t *m, bool run);
void ui_motion_drive(lv_obj_t *m, float degrees);

#define G_COL   0x0A84FF
#define COL_DIM 0x8A8FA3

enum { G_IDLE, G_ZERO, G_MEAS, G_REVIEW, G_CONFIRM, G_WAIT };
typedef struct { uint8_t len, d[20]; } gcmd_t;

static QueueHandle_t s_q;
static lv_obj_t *s_scr, *s_step, *s_title, *s_val, *s_sub, *s_hint, *s_prompt, *s_motion;
static lv_font_t *s_big;
static int s_state, s_confirm_ms, s_anchor;
static char s_ctx[20], s_lab[4];
static int s_stepno, s_total, s_zero_first;
static volatile int s_pressed;
extern volatile int g_live_override_on, g_live_override;   // c2.c: what the live stream sends to the phone
static int s_raw, s_adj_anchor;                           // adjustment: reading at the first press, and caliper position when the adjustment started
#define GEAR 100                                          // 1 mm of caliper travel = 0.01 mm of adjustment (as in the Entraxe / Bord apps)

void guided_command(const uint8_t *b, int len)           // called from the C2 link task
{
    if (!s_q || len < 1 || len > 20) return;
    gcmd_t c = { .len = (uint8_t)len };
    memcpy(c.d, b, len);
    xQueueSend(s_q, &c, 0);
}

void guided_disconnect(void)                             // BLE link lost: end the session
{
    static const uint8_t end = 0x11;
    guided_command(&end, 1);
}

static void on_main_button(void)                         // inputs task: just a flag
{
    s_pressed = 1;
}

static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t) != 0) lv_label_set_text(l, t);
}

static void fmt_val(char *b, size_t n, int mm100)
{
    if (g_unit_inch) {
        int v = (int)((mm100 * 10000L) / 2540L);         // 1/10000 inch
        int a = v < 0 ? -v : v;
        snprintf(b, n, "%s%d.%04d", v < 0 ? "-" : "", a / 10000, a % 10000);
    } else {
        int a = mm100 < 0 ? -mm100 : mm100;
        snprintf(b, n, "%s%d.%02d", mm100 < 0 ? "-" : "", a / 100, a % 100);
    }
}

static void show(lv_obj_t *o, int on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void set_state(int st)
{
    char t[40];
    cdc_log("guided: state %d -> %d", s_state, st);
    s_state = st;
    s_pressed = 0;
    if (st != G_REVIEW) g_live_override_on = 0;
    set_text(s_title, s_ctx);
    if (s_total > 0) snprintf(t, sizeof(t), "%d / %d", s_stepno, s_total); else t[0] = 0;
    set_text(s_step, t);
    ui_zero_prompt_run(s_prompt, st == G_ZERO);
    ui_motion_run(s_motion, st == G_MEAS);
    show(s_val, st == G_MEAS || st == G_REVIEW || st == G_CONFIRM);
    switch (st) {
    case G_ZERO:
        set_text(s_sub, "Fermez le pied");
        set_text(s_hint, "Bouton principal = zero");
        break;
    case G_MEAS:
        snprintf(t, sizeof(t), "Mesurez %s", s_lab);
        set_text(s_sub, t);
        set_text(s_hint, "Bouton principal = valider");
        s_anchor = encoder_mm100();
        break;
    case G_WAIT:
        set_text(s_sub, "En attente");
        set_text(s_hint, "de l'application");
        break;
    default:
        break;
    }
}

static void end_session(void)
{
    if (s_state == G_IDLE) return;
    cdc_log("guided: session ended in state %d", s_state);
    s_state = G_IDLE;
    g_live_override_on = 0;
    g_main_button_hook = NULL;                           // the main button goes back to "zero"
    ui_zero_prompt_run(s_prompt, false);
    ui_motion_run(s_motion, false);
    nav_app_home();
}

static void home_cb(lv_event_t *e)                       // cancelled on the caliper
{
    (void)e;
    cdc_log("guided: cancel button (home band) clicked, state %d", s_state);
    if (s_state == G_IDLE) return;
    c2_send_capture(2, 0, s_lab);
    end_session();
}

static void handle(const gcmd_t *c)
{
    if (c->d[0] == 0x12) {                               // context title
        int n = c->len - 1;
        if (n > (int)sizeof(s_ctx) - 1) n = sizeof(s_ctx) - 1;
        memcpy(s_ctx, c->d + 1, n);
        s_ctx[n] = 0;
        if (s_state != G_IDLE) set_text(s_title, s_ctx);
    } else if (c->d[0] == 0x10 && c->len >= 5) {         // measure request
        s_zero_first = c->d[1] & 1;
        s_stepno = c->d[2];
        s_total = c->d[3];
        int n = c->len - 4;
        if (n > 3) n = 3;
        memcpy(s_lab, c->d + 4, n);
        s_lab[n] = 0;
        const int was_idle = (s_state == G_IDLE);
        g_main_button_hook = on_main_button;
        set_state(s_zero_first ? G_ZERO : G_MEAS);
        if (was_idle) nav_app_open(s_scr);
        ui_beep(1568, 50);
    } else if (c->d[0] == 0x11) {                        // end of session
        end_session();
    }
}

static void tick(lv_timer_t *t)
{
    (void)t;
    gcmd_t c;
    while (s_q && xQueueReceive(s_q, &c, 0) == pdTRUE) handle(&c);
    char b[24];
    switch (s_state) {
    case G_ZERO:
        if (s_pressed) {
            s_pressed = 0;
            encoder_zero();
            c2_send_capture(0, 0, s_lab);
            ui_beep(1000, 70);
            set_state(G_MEAS);
        }
        break;
    case G_MEAS: {
        const int m = encoder_mm100();
        fmt_val(b, sizeof(b), m);
        set_text(s_val, b);
        ui_motion_drive(s_motion, 0.03f * (float)(m - s_anchor));
        if (s_pressed) {                                 // first press: freeze the value, it can be corrected before it is sent
            s_pressed = 0;
            const int fz = m;
            set_state(G_REVIEW);
            s_raw = fz;
            cdc_log("guided: first press at %d", fz);
            s_adj_anchor = fz;                           // from here the caliper only fine-tunes the value, geared down
            fmt_val(b, sizeof(b), s_raw);
            set_text(s_val, b);
            snprintf(b, sizeof(b), "Ajustez %s", s_lab);
            set_text(s_sub, b);
            set_text(s_hint, "Glissez le pied pour affiner, bouton = envoyer");
            ui_beep(1319, 60);
        }
        break;
    }
    case G_REVIEW: {
        const int adj = s_raw + (encoder_mm100() - s_adj_anchor) / GEAR;     // sliding the caliper turns the value, geared down
        fmt_val(b, sizeof(b), adj);
        set_text(s_val, b);
        g_live_override = adj;                           // the phone's live number follows the caliper screen, not the raw jaw position
        g_live_override_on = 1;
        if (s_pressed) {
            s_pressed = 0;
            const int m = adj;
            cdc_log("guided: capture sent %d (caliper now %d, first press %d)", m, encoder_mm100(), s_raw);
            c2_send_capture(1, m, s_lab);
            ui_beep(1319, 60);
            ui_beep(1760, 110);
            char v[24];
            fmt_val(v, sizeof(v), m);
            set_state(G_CONFIRM);
            show(s_val, 1);
            set_text(s_val, v);
            snprintf(b, sizeof(b), "%s = %s", s_lab, g_unit_inch ? "in" : "mm");
            set_text(s_sub, b);
            set_text(s_hint, "");
            s_confirm_ms = 0;
        }
        break;
    }
    case G_CONFIRM:
        s_confirm_ms += 50;
        if (s_confirm_ms >= 1000) set_state(G_WAIT);
        break;
    case G_WAIT:
        s_pressed = 0;
        break;
    default:
        break;
    }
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

void guided_init(void)                                   // call once after LVGL is up
{
    s_q = xQueueCreate(6, sizeof(gcmd_t));
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    s_prompt = ui_zero_prompt_create(s_scr, G_COL);
    if (!s_big) s_big = ui_big_font();
    s_step  = label(s_scr, &lv_font_montserrat_14, COL_DIM, -150);
    s_title = label(s_scr, &lv_font_montserrat_28, G_COL, -122);
    s_val   = label(s_scr, s_big ? s_big : &lv_font_montserrat_48, 0xFFFFFF, -2);
    s_sub   = label(s_scr, &lv_font_montserrat_28, 0xD8D2C4, 58);
    s_hint  = label(s_scr, &lv_font_montserrat_14, COL_DIM, 114);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_hint, 320);
    s_motion = ui_motion_create(s_scr, G_COL);
    ui_home_create(s_scr, 0x1B2433, 0x32465A, LV_SYMBOL_CLOSE, 30, home_cb);      // cancel: curved band on the bottom edge
    lv_timer_create(tick, 50, NULL);
}

int guided_busy(void)                                    // a guided measurement is running: no firmware update then
{
    return s_state != G_IDLE;
}
