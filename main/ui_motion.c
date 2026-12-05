// "Adjust" motion: two arcs, one on the left and one on the right of the screen, in the colour of the app. They breathe slowly on their
// own, and turn like a dial when the caliper is slid, so the operator feels that the screen is moving and that something must be done.
// Drawn by a custom draw callback, and only the small boxes around the two arcs are invalidated when they move (a normal lv_arc would
// redraw its whole 440 px square at each step).
//   lv_obj_t *m = ui_motion_create(screen, accent);      // hidden
//   ui_motion_run(m, true);                              // show + start the breathing
//   ui_motion_drive(m, degrees);                         // extra rotation, e.g. proportional to the caliper travel
//   ui_motion_run(m, false);                             // hide + stop
//   ui_motion_nudge(m);                                  // touch arrows (up/down): net number of 0.01 steps tapped since ui_motion_run(m, true)
#include <math.h>
#include "lvgl.h"

#define ARC_R      208      // radius of the arc centre line
#define ARC_W      16
#define ARC_SPAN   56       // degrees covered by each arc
#define BREATH_DEG 9.0f     // amplitude of the idle movement

typedef struct {
    uint32_t accent;
    float phase, drive, drive_f, off;     // off = displayed rotation (degrees, clockwise)
    lv_timer_t *timer;
    int active;
    int nudge;                            // net taps on the arrows (+1 = up arrow = +0.01)
} motion_t;

static float norm(float a)
{
    while (a < 0) a += 360.0f;
    while (a >= 360.0f) a -= 360.0f;
    return a;
}

// invalidate the box around one arc (centre angle in LVGL degrees: 0 = 3 o'clock, clockwise)
static void inv_arc(lv_obj_t *obj, float centre)
{
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const int cx = (c.x1 + c.x2) / 2, cy = (c.y1 + c.y2) / 2;
    int x1 = 10000, y1 = 10000, x2 = -10000, y2 = -10000;
    for (int i = 0; i <= 4; i++) {
        const float a = (centre - ARC_SPAN / 2 + (float)ARC_SPAN * (float)i / 4.0f) * (float)M_PI / 180.0f;
        const int x = cx + (int)lroundf((float)ARC_R * cosf(a)), y = cy + (int)lroundf((float)ARC_R * sinf(a));
        if (x < x1) x1 = x;
        if (x > x2) x2 = x;
        if (y < y1) y1 = y;
        if (y > y2) y2 = y;
    }
    lv_area_t r = { x1 - ARC_W, y1 - ARC_W, x2 + ARC_W, y2 + ARC_W };
    lv_obj_invalidate_area(obj, &r);
}

static void invalidate_both(lv_obj_t *obj, float off)
{
    inv_arc(obj, norm(0.0f + off));       // right arc
    inv_arc(obj, norm(180.0f + off));     // left arc
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    motion_t *m = (motion_t *)lv_obj_get_user_data(obj);
    if (!m) return;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (c.x1 + c.x2) / 2;
    d.center.y = (c.y1 + c.y2) / 2;
    d.radius = ARC_R + ARC_W / 2;
    d.width = ARC_W;
    d.color = lv_color_hex(m->accent);
    d.rounded = 1;
    for (int side = 0; side < 2; side++) {
        const float centre = norm((side ? 180.0f : 0.0f) + m->off);
        d.start_angle = (lv_value_precise_t)norm(centre - ARC_SPAN / 2);
        d.end_angle = (lv_value_precise_t)norm(centre + ARC_SPAN / 2);
        lv_draw_arc(layer, &d);
    }
}

static void tick_cb(lv_timer_t *t)
{
    lv_obj_t *obj = (lv_obj_t *)lv_timer_get_user_data(t);
    motion_t *m = (motion_t *)lv_obj_get_user_data(obj);
    m->phase += 0.20f;                                       // about one breath every 6 s
    m->drive_f += (m->drive - m->drive_f) * 0.35f;           // the dial follows the caliper smoothly
    const float target = BREATH_DEG * sinf(m->phase) + m->drive_f;
    if (fabsf(target - m->off) > 0.4f) {
        invalidate_both(obj, m->off);
        m->off = target;
        invalidate_both(obj, m->off);
    }
}

#define ARROW_BTN 64         // touch target
#define ARROW_X   165        // distance of the arrows from the centre, to the right
#define ARROW_Y   40

static void arrow_draw_cb(lv_event_t *e)       // triangle in the colour of the app
{
    lv_obj_t *b = lv_event_get_target_obj(e);
    motion_t *m = (motion_t *)lv_obj_get_user_data(lv_obj_get_parent(b));
    const int up = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t c;
    lv_obj_get_coords(b, &c);
    const int cx = (c.x1 + c.x2) / 2, cy = (c.y1 + c.y2) / 2;
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.color = lv_color_hex(m ? m->accent : 0xFFFFFF);
    d.opa = lv_obj_has_state(b, LV_STATE_PRESSED) ? LV_OPA_50 : LV_OPA_COVER;
    d.p[0].x = cx - 16; d.p[1].x = cx + 16; d.p[2].x = cx;
    d.p[0].y = d.p[1].y = cy + (up ? 9 : -9);
    d.p[2].y = cy + (up ? -11 : 11);
    lv_draw_triangle(lv_event_get_layer(e), &d);
}

static void arrow_cb(lv_event_t *e)            // tap or hold: +-0.01 per step
{
    lv_obj_t *b = lv_event_get_target_obj(e);
    motion_t *m = (motion_t *)lv_obj_get_user_data(lv_obj_get_parent(b));
    if (!m) return;
    m->nudge += (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_invalidate(b);
}

static void arrow_create(lv_obj_t *parent, int up)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, ARROW_BTN, ARROW_BTN);
    lv_obj_align(b, LV_ALIGN_CENTER, ARROW_X, up ? -ARROW_Y : ARROW_Y);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 6);
    lv_obj_add_event_cb(b, arrow_draw_cb, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)up);
    lv_obj_add_event_cb(b, arrow_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)(up ? 1 : -1));
    lv_obj_add_event_cb(b, arrow_cb, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)(up ? 1 : -1));
}

lv_obj_t *ui_motion_create(lv_obj_t *parent, uint32_t accent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 466, 466);
    lv_obj_center(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    motion_t *m = (motion_t *)lv_malloc(sizeof(motion_t));
    if (!m) return o;
    lv_memzero(m, sizeof(motion_t));
    m->accent = accent;
    m->timer = lv_timer_create(tick_cb, 50, o);
    lv_timer_pause(m->timer);
    lv_obj_set_user_data(o, m);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    arrow_create(o, 1);
    arrow_create(o, 0);
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    return o;
}

void ui_motion_run(lv_obj_t *o, bool run)
{
    motion_t *m = (motion_t *)lv_obj_get_user_data(o);
    if (!m) return;
    if (run) m->nudge = 0;                     // every new adjustment step starts at 0
    if (run && !m->active) {
        m->drive = m->drive_f = 0;
        m->off = BREATH_DEG * sinf(m->phase);
        m->active = 1;
        lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        lv_timer_resume(m->timer);
        lv_obj_invalidate(o);
    } else if (!run && m->active) {
        m->active = 0;
        lv_timer_pause(m->timer);
        lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_motion_drive(lv_obj_t *o, float degrees)
{
    motion_t *m = (motion_t *)lv_obj_get_user_data(o);
    if (!m) return;
    if (degrees > 70.0f) degrees = 70.0f;
    if (degrees < -70.0f) degrees = -70.0f;
    m->drive = degrees;
}

int ui_motion_nudge(lv_obj_t *o)               // net steps tapped on the arrows, in 0.01 units
{
    motion_t *m = (motion_t *)lv_obj_get_user_data(o);
    return m ? m->nudge : 0;
}
