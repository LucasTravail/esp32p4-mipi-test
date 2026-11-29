// The big-digit font shared by every app (60 px). Each lv_tiny_ttf font keeps its own cache of rendered glyphs in the LVGL heap (about 23 KB once all the
// digits have been shown): one font per app (7 of them) overflowed the 128 KB heap as soon as the readings changed, which froze the caliper.
#include "lvgl.h"

extern const uint8_t value_font_start[] asm("_binary_value_font_ttf_start");
extern const uint8_t value_font_end[] asm("_binary_value_font_ttf_end");

lv_font_t *ui_big_font(void)
{
    static lv_font_t *f;
    if (!f) f = lv_tiny_ttf_create_data(value_font_start, (size_t)(value_font_end - value_font_start), 60);
    return f;
}
