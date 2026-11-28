// Reusable "slide the caliper fully to the left, then press the main button to zero" prompt, with a little motion: three arrows
// run towards a stop bar at the end of a rail, in a wave. Any app can use it before it starts measuring:
//   lv_obj_t *p = ui_zero_prompt_create(screen, accent_colour);   // hidden
//   ui_zero_prompt_run(p, true / false);                          // shows + animates / hides + stops the animation
#include "lvgl.h"

#define ARROWS 3

static void arrow_x_cb(void *var, int32_t v)
{
    lv_obj_set_style_translate_x((lv_obj_t *)var, v, 0);
}

lv_obj_t *ui_zero_prompt_create(lv_obj_t *parent, uint32_t accent)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 330, 130);
    lv_obj_align(box, LV_ALIGN_CENTER, 0, -18);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *rail = lv_obj_create(box);                 // the rail of the caliper
    lv_obj_remove_style_all(rail);
    lv_obj_set_size(rail, 290, 10);
    lv_obj_set_style_radius(rail, 5, 0);
    lv_obj_set_style_bg_opa(rail, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(rail, lv_color_hex(0x2B3D3C), 0);
    lv_obj_align(rail, LV_ALIGN_LEFT_MID, 24, 0);

    lv_obj_t *stop = lv_obj_create(box);                 // the stop: the slide must touch it
    lv_obj_remove_style_all(stop);
    lv_obj_set_size(stop, 18, 104);
    lv_obj_set_style_radius(stop, 9, 0);
    lv_obj_set_style_bg_opa(stop, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(stop, lv_color_hex(accent), 0);
    lv_obj_align(stop, LV_ALIGN_LEFT_MID, 0, 0);

    for (int i = 0; i < ARROWS; i++) {
        lv_obj_t *a = lv_label_create(box);
        lv_label_set_text(a, LV_SYMBOL_LEFT);
        lv_obj_set_style_text_font(a, &lv_font_montserrat_48, 0);
        lv_obj_set_style_text_color(a, lv_color_hex(accent), 0);
        lv_obj_align(a, LV_ALIGN_LEFT_MID, 60 + i * 62, 0);
    }
    lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
    return box;
}

void ui_zero_prompt_run(lv_obj_t *box, bool run)
{
    // the arrows are the last ARROWS children of the box
    uint32_t n = lv_obj_get_child_count(box);
    for (int i = 0; i < ARROWS; i++) {
        lv_obj_t *a = lv_obj_get_child(box, (int32_t)(n - ARROWS + (uint32_t)i));
        lv_anim_delete(a, arrow_x_cb);
        lv_obj_set_style_translate_x(a, 0, 0);
        if (run) {
            lv_anim_t an;
            lv_anim_init(&an);
            lv_anim_set_var(&an, a);
            lv_anim_set_exec_cb(&an, arrow_x_cb);
            lv_anim_set_values(&an, 70, -26);               // slide towards the stop, then start again
            lv_anim_set_duration(&an, 900);
            lv_anim_set_delay(&an, (uint32_t)i * 140);       // a wave of arrows
            lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
            lv_anim_set_repeat_count(&an, LV_ANIM_REPEAT_INFINITE);
            lv_anim_set_repeat_delay(&an, 260);
            lv_anim_start(&an);
        }
    }
    if (run) lv_obj_remove_flag(box, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);
}
