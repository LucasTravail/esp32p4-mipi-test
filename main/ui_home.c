// Shared "home" button of the apps: a curved band hugging the bottom edge of the round screen (instead of a round button), with an icon on it.
//   ui_home_create(screen, colour, pressed_colour, symbol, half_span_deg, callback)
// The band is a ring segment of the screen's own circle (outer radius 233, 60 px thick), centred on the bottom (90 degrees), half_span_deg on
// each side: about 30 for a wide band, about 17 where a ring gauge leaves a 40 degree gap at the bottom. It is drawn by a custom draw callback
// and has its own hit test, so only the band itself takes touches and everything around it keeps working.
#include <math.h>
#include "lvgl.h"
#include "src/core/lv_obj_event_private.h"      // lv_hit_test_info_t

#define HB_OUTER 233
#define HB_W     60

typedef struct {
    uint32_t col, col_pressed;
    float half;
    int sel;                              // 1 = selected: a white outline, the main button will go home
} home_t;

static void draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    home_t *h = (home_t *)lv_obj_get_user_data(obj);
    if (!h) return;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (c.x1 + c.x2) / 2;
    d.center.y = (c.y1 + c.y2) / 2;
    d.radius = HB_OUTER;
    d.width = HB_W;
    d.color = lv_color_hex(h->col);                  // no pressed effect: a tap just does its job
    d.rounded = 1;                                   // fully round ends (the cap adds half the width at each end, so the angles shrink to compensate)
    const float cap = (float)(HB_W / 2) / (float)(HB_OUTER - HB_W / 2) * 180.0f / (float)M_PI;
    d.start_angle = (lv_value_precise_t)(90.0f - h->half + cap);
    d.end_angle = (lv_value_precise_t)(90.0f + h->half - cap);
    if (h->sel) {                                    // selected: white rim, the colour inset inside it
        d.color = lv_color_white();
        lv_draw_arc(layer, &d);
        const int inset = 5;
        d.radius = HB_OUTER - inset;
        d.width = HB_W - 2 * inset;
        d.color = lv_color_hex(h->col);
    }
    lv_draw_arc(layer, &d);
}

static void hit_cb(lv_event_t *e)                    // only the band itself is "inside" the object
{
    lv_obj_t *obj = lv_event_get_target_obj(e);
    home_t *h = (home_t *)lv_obj_get_user_data(obj);
    lv_hit_test_info_t *info = (lv_hit_test_info_t *)lv_event_get_param(e);
    if (!h || !info) return;
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    const float dx = (float)info->point->x - (float)(c.x1 + c.x2) / 2.0f;
    const float dy = (float)info->point->y - (float)(c.y1 + c.y2) / 2.0f;
    const float r = sqrtf(dx * dx + dy * dy);
    const float ang = atan2f(dy, dx) * 180.0f / (float)M_PI;             // 90 = straight down
    const float slack = 6.0f;                                              // a bit of margin for the finger
    info->res = r >= HB_OUTER - HB_W - slack && r <= HB_OUTER + 20.0f && fabsf(ang - 90.0f) <= h->half + 3.0f;
}

lv_obj_t *ui_home_create(lv_obj_t *parent, uint32_t col, uint32_t col_pressed, const char *sym, float half_span_deg, lv_event_cb_t cb)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 466, 466);
    lv_obj_center(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_ADV_HITTEST);       // ADV_HITTEST: without it LVGL ignores hit_cb and the whole 466x466 object takes every touch
    home_t *h = (home_t *)lv_malloc(sizeof(home_t));
    if (!h) return o;
    h->col = lv_color_to_u32(lv_color_mix(lv_color_white(), lv_color_hex(col), 40)) & 0xFFFFFF;     // lifted towards white: a solid, less see-through band
    h->col_pressed = col_pressed;
    h->half = half_span_deg;
    h->sel = 0;
    lv_obj_set_user_data(o, h);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(o, hit_cb, LV_EVENT_HIT_TEST, NULL);
    if (cb) lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(o);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -(HB_W / 2) + 14);          // centred on the band
    return o;
}

// Marks the band as selected (white rim): a press of the main button will then go home. Used by the result screens after a short delay.
void ui_home_select(lv_obj_t *o, int on)
{
    home_t *h = (home_t *)lv_obj_get_user_data(o);
    if (!h || h->sel == on) return;
    h->sel = on;
    lv_obj_invalidate(o);
}
