// Choosing with the caliper on a screen with a few touch choices (pills, keys): nothing is highlighted at first; as soon as the caliper is
// slid (2.5 mm), the first choice is highlighted; sliding on moves to the next one (towards the opening = later choices), sliding back
// returns. A white outline marks the current choice, a tick sounds at each change. The app confirms with the main button.
//   int pk[2];                                   // state: pk[0] = choice (-1 none), pk[1] = anchor position
//   ui_pick_reset(pk, items, n, encoder_mm100()); // when the choices appear
//   int sel = ui_pick_update(pk, items, n, m);   // every tick; main button -> use sel if >= 0
#include "lvgl.h"

void ui_beep(unsigned hz, unsigned ms);   // c2.c

#define PICK_STEP 250                     // 1/100 mm of travel per choice (same feel as the apps list)

static void outline(lv_obj_t *o, int on)
{
    lv_obj_set_style_outline_width(o, on ? 4 : 0, 0);
    lv_obj_set_style_outline_color(o, lv_color_white(), 0);
    lv_obj_set_style_outline_pad(o, 3, 0);
    lv_obj_set_style_outline_opa(o, LV_OPA_COVER, 0);
}

void ui_pick_reset(int *pk, lv_obj_t **items, int n, int m)
{
    pk[0] = -1;
    pk[1] = m;
    for (int i = 0; i < n; i++) outline(items[i], 0);
}

int ui_pick_update(int *pk, lv_obj_t **items, int n, int m)
{
    const int d = m - pk[1];
    const int steps = d >= 0 ? d / PICK_STEP : -((-d) / PICK_STEP);
    if (steps) {
        pk[1] += steps * PICK_STEP;
        int want = pk[0] < 0 ? 0 : pk[0] + steps;           // the first move of the caliper picks the first choice, whichever way it goes
        if (want < 0) want = 0;
        if (want >= n) want = n - 1;
        if (want != pk[0]) {
            if (pk[0] >= 0) outline(items[pk[0]], 0);
            pk[0] = want;
            outline(items[want], 1);
            ui_beep(1568, 25);
        }
    }
    return pk[0];
}
