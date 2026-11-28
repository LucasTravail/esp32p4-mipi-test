// App-list pictograms drawn from LVGL shapes. ui_icon_entraxe() draws the Entraxe icon (two holes and their centre line) inside a round
// app-list icon of any size.
#include "lvgl.h"

static lv_obj_t *solid(lv_obj_t *parent, int x, int y, int w, int h, uint32_t col, int round)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, round ? LV_RADIUS_CIRCLE : (h > w ? w / 2 : h / 2), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    return o;
}

// Entraxe: two rings and the line between their centres, drawn in a round app-list icon of any size
void ui_icon_entraxe(lv_obj_t *circle)
{
    const int d = lv_obj_get_style_width(circle, LV_PART_MAIN), r = d / 6;    // size from the style: the layout has not run yet, lv_obj_get_width() would give 0
    const int cx = d / 2, cy = d / 2, off = d * 27 / 100; // half distance between the ring centres
    for (int s = -1; s <= 1; s += 2) {
        lv_obj_t *ring = lv_obj_create(circle);
        lv_obj_remove_style_all(ring);
        lv_obj_set_size(ring, 2 * r, 2 * r);
        lv_obj_set_pos(ring, cx + s * off - r, cy - r);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ring, 3, 0);
        lv_obj_set_style_border_color(ring, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    }
    solid(circle, cx - off, cy - 1, 2 * off, 3, 0xFFFFFF, 0);               // centre line
    solid(circle, cx - off - 2, cy - 5, 3, 11, 0xFFFFFF, 0);                // its end marks
    solid(circle, cx + off, cy - 5, 3, 11, 0xFFFFFF, 0);
}

// Vis: a bolt seen from the side (head, shaft with thread marks), drawn in a round app-list icon of any size
void ui_icon_vis(lv_obj_t *circle)
{
    const int d = lv_obj_get_style_width(circle, LV_PART_MAIN);
    const int sw = d * 22 / 100, hw = d * 46 / 100, hh = d * 13 / 100, sh = d * 40 / 100;
    const int x0 = (d - sw) / 2, top = d * 24 / 100;
    solid(circle, (d - hw) / 2, top, hw, hh, 0xFFFFFF, 0);                  // head
    solid(circle, x0, top + hh, sw, sh, 0xFFFFFF, 0);                       // shaft
    for (int y = top + hh + 3; y < top + hh + sh - 3; y += 5) solid(circle, x0, y, sw, 2, 0x8E44AD, 0);   // thread grooves
}

// Bord: the edge of a part (vertical bar), a ring and the line from the edge to its centre
void ui_icon_bord(lv_obj_t *circle)
{
    const int d = lv_obj_get_style_width(circle, LV_PART_MAIN), r = d / 6;
    const int ex = d * 22 / 100, cx = d * 62 / 100, cy = d / 2;
    solid(circle, ex - 1, d * 24 / 100, 4, d * 52 / 100, 0xFFFFFF, 0);        // the edge
    lv_obj_t *ring = lv_obj_create(circle);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 2 * r, 2 * r);
    lv_obj_set_pos(ring, cx - r, cy - r);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    lv_obj_set_style_border_color(ring, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    solid(circle, ex + 3, cy - 1, cx - ex - 3, 3, 0xFFFFFF, 0);              // edge to centre
}

// Calcul: a calculator keypad (2 x 2 rounded keys) in a round app-list icon
void ui_icon_calc(lv_obj_t *circle)
{
    const int d = lv_obj_get_style_width(circle, LV_PART_MAIN), k = d * 20 / 100, g = d * 6 / 100;
    const int x0 = (d - 2 * k - g) / 2, y0 = (d - 2 * k - g) / 2;
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 2; c++) solid(circle, x0 + c * (k + g), y0 + r * (k + g), k, k, 0xFFFFFF, 0);
}
