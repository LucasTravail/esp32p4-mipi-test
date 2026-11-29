// Reusable "slide the caliper fully to the left, then press the main button to zero" prompt, as a clean explanatory diagram:
// a rail with its graduations, a solid stop on the left, and a block (the sliding jaw) that glides towards the stop with a trail of fine chevrons
// behind it; when it touches the stop the stop lights up and a ring spreads from the contact (that is the zero), then the block fades out and comes
// back in from the right, so the direction of the movement is always "to the left". Any app can use it before it starts measuring:
//   lv_obj_t *p = ui_zero_prompt_create(screen, accent_colour);   // hidden
//   ui_zero_prompt_run(p, true / false);                          // shows + animates / hides + stops the animation
// Drawn by a custom draw callback (lines and outlines only, light), refreshed by a 33 ms timer that only runs while the prompt is shown.
#include <math.h>
#include "lvgl.h"

#define BOX_W 330
#define BOX_H 130
#define RAIL_Y 65
#define STOP_X 10         // left edge of the stop bar
#define STOP_W 14
#define BLOCK_W 62
#define BLOCK_H 46
#define START_X 250       // left edge of the block when it starts
#define CYCLE_MS 3400

typedef struct {
    uint32_t accent;
    uint32_t t0;
    lv_timer_t *timer;
} zero_t;

static float smooth(float x)
{
    x = x < 0 ? 0 : (x > 1 ? 1 : x);
    return x * x * (3.0f - 2.0f * x);
}

static lv_opa_t opa(float v)                              // 0..1 -> opacity
{
    return (lv_opa_t)(v <= 0 ? 0 : (v >= 1 ? 255 : v * 255.0f));
}

static void seg(lv_layer_t *layer, float x1, float y1, float x2, float y2, int width, uint32_t col, float alpha)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(col);
    d.width = width;
    d.opa = opa(alpha);
    d.round_start = d.round_end = 1;
    d.p1.x = x1; d.p1.y = y1;
    d.p2.x = x2; d.p2.y = y2;
    lv_draw_line(layer, &d);
}

static void block(lv_layer_t *layer, int x, int y, int w, int h, int radius, uint32_t col, float border_alpha, float fill_alpha)
{
    lv_draw_rect_dsc_t r;
    lv_draw_rect_dsc_init(&r);
    r.bg_color = lv_color_hex(col);
    r.bg_opa = opa(fill_alpha);
    r.border_color = lv_color_hex(col);
    r.border_opa = opa(border_alpha);
    r.border_width = border_alpha > 0 ? 2 : 0;
    r.radius = radius;
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(layer, &r, &a);
}

static void chevron(lv_layer_t *layer, float cx, float cy, float half, uint32_t col, float alpha)     // a fine "<"
{
    seg(layer, cx + half * 0.45f, cy - half, cx - half * 0.45f, cy, 3, col, alpha);
    seg(layer, cx - half * 0.45f, cy, cx + half * 0.45f, cy + half, 3, col, alpha);
}

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    zero_t *z = (zero_t *)lv_obj_get_user_data(obj);
    if (!z) return;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const int ox = c.x1, oy = c.y1;
    const uint32_t col = z->accent;
    const int contact_x = STOP_X + STOP_W + 1;                // left edge of the block when it touches the stop

    // phases: travel to the stop, contact, fade out on the left, come back in from the right
    const float t = (float)((lv_tick_get() - z->t0) % CYCLE_MS);
    float bx, alpha = 1.0f, flash = 0.0f, travel = 0.0f;       // travel: 0 at the start, 1 at the stop
    if (t < 1500.0f)      { travel = smooth(t / 1500.0f); bx = START_X + (contact_x - START_X) * travel; }
    else if (t < 2400.0f) { travel = 1.0f; bx = contact_x; flash = 1.0f - (t - 1500.0f) / 900.0f; }
    else if (t < 2800.0f) { travel = 1.0f; bx = contact_x; alpha = 1.0f - smooth((t - 2400.0f) / 400.0f); }
    else                  { travel = 0.0f; bx = START_X; alpha = smooth((t - 2800.0f) / 600.0f); }

    // the rail: a thin line with a graduation every 10 px (longer every 5th), fading towards the right end
    seg(layer, ox + 6, oy + RAIL_Y, ox + 326, oy + RAIL_Y, 2, col, 0.30f);
    for (int i = 0; i < 31; i++) {
        const int x = 30 + i * 10;
        const int major = (i % 5) == 0;
        seg(layer, ox + x, oy + RAIL_Y + 8, ox + x, oy + RAIL_Y + (major ? 22 : 15), major ? 2 : 1, col, (major ? 0.45f : 0.22f) * (1.0f - (float)i / 40.0f));
    }

    // the stop: a solid bar, lit up at the moment of contact
    block(layer, ox + STOP_X, oy + 14, STOP_W, 102, 5, col, 1.0f, 0.85f);
    if (flash > 0.0f) {
        for (int k = 0; k < 3; k++) seg(layer, ox + STOP_X + STOP_W + 2, oy + 16, ox + STOP_X + STOP_W + 2, oy + 114, 4 + 5 * k, col, 0.55f * flash / (float)(k + 1));
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.color = lv_color_hex(col);
        arc.width = 3;
        arc.opa = opa(0.9f * flash);
        arc.center.x = ox + contact_x;
        arc.center.y = oy + RAIL_Y;
        arc.radius = 10 + (int)((1.0f - flash) * 44.0f);
        arc.start_angle = 0;
        arc.end_angle = 360;
        lv_draw_arc(layer, &arc);
    }

    // the sliding block with a "<" in it, and a trail of three chevrons fading out behind it (the direction of travel)
    const int by = RAIL_Y - BLOCK_H / 2;
    block(layer, ox + (int)bx, oy + by, BLOCK_W, BLOCK_H, 12, col, alpha, 0.20f * alpha);
    chevron(layer, ox + bx + BLOCK_W / 2.0f, oy + RAIL_Y, 11.0f, col, alpha);
    if (travel < 0.97f) {
        const float fade = 1.0f - travel * travel;
        for (int k = 0; k < 3; k++) {
            const float cx = bx + BLOCK_W + 22.0f + 24.0f * (float)k;
            if (cx < BOX_W - 8) chevron(layer, ox + cx, oy + RAIL_Y, 9.0f - (float)k, col, alpha * fade * (0.65f - 0.2f * (float)k));
        }
    }
}

static void tick_cb(lv_timer_t *t)
{
    lv_obj_invalidate((lv_obj_t *)lv_timer_get_user_data(t));
}

lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, BOX_W, BOX_H);
    lv_obj_align(obj, LV_ALIGN_CENTER, 0, -18);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    zero_t *z = (zero_t *)lv_malloc(sizeof(zero_t));
    if (!z) return obj;
    lv_memzero(z, sizeof(zero_t));
    z->accent = accent;
    z->timer = lv_timer_create(tick_cb, 33, obj);
    lv_timer_pause(z->timer);
    lv_obj_set_user_data(obj, z);
    lv_obj_add_event_cb(obj, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    return obj;
}

void ui_zero_prompt_run(lv_obj_t *obj, bool run)
{
    zero_t *z = (zero_t *)lv_obj_get_user_data(obj);
    if (!z) return;
    if (run) {
        z->t0 = lv_tick_get();                               // each time it appears the block starts from the right
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
        lv_timer_resume(z->timer);
        lv_obj_invalidate(obj);
    } else {
        lv_timer_pause(z->timer);
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}
