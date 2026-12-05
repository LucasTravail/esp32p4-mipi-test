// AS5311 magnetic linear encoder, incremental (A/B quadrature) output, decoded by the PCNT peripheral (x4, hardware, no CPU load).
// Pole pair length 2 mm, 1024 A/B periods per pole pair -> 4096 edges per 2 mm = 2048 counts per mm (0.488 um per count).
// The Index pulse is not used. On V06 the pins were GPIO37/38 = UART0's default pins: the console is disabled in sdkconfig.defaults.
#include <math.h>
#include <stdint.h>
#include "board.h"   // pin map (V06 / V07)
#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void cdc_log(const char *fmt, ...);

// Calibrated against a reference caliper with two bearings: 22.00 mm read 24.00 and 7.90 mm read 8.75 at 468.58 counts/mm -> slope 1.0816
// (a small constant +0.2 mm remains: zero taken with jaws not perfectly closed). Previous value, from 100 mm read 22.88: 468.58.
#define ENC_COUNTS_PER_MM  506.8
                                    // Theory would be 2048 (4096 edges per 2 mm pole pair): the ruler/sensor pitch is not 2 mm. Re-check at other lengths (linearity).
#define ENC_LOG            1        // log the raw counts since the last zero (4 lines/s at most, only while it changes): used for calibration
#define ENC_ENABLE         1        // 0 = firmware never touches the sensor pins (A/B test of the display glitches)
#define ENC_DIR            -1       // -1 on the V07 caliper: opening it must give a positive value (it gave negative with +1); flip if mounted the other way

static pcnt_unit_handle_t s_unit;
#if ENC_LOG
static void encoder_log_task(void *arg);
#endif
static volatile int s_zero;
#define ENC_LIMIT 30000                     // the hardware counter clears itself when it reaches +-ENC_LIMIT
static volatile int s_total;                // unwrapped count, updated by encoder_poll_task
static void encoder_poll_task(void *arg);

void encoder_init(void)
{
    if (!ENC_ENABLE) return;
    gpio_config_t in = { .pin_bit_mask = (1ULL << PIN_ENC_A) | (1ULL << PIN_ENC_B), .mode = GPIO_MODE_INPUT };   // also frees GPIO37 from UART0
    gpio_config(&in);

    // No driver accumulation (it relies on an overflow interrupt every +-10000 counts = every ~20 mm: a late or missed interrupt lost
    // exactly ~20 mm when sliding fast). Instead the hardware counter, which clears itself at the limits, is sampled by a high-priority
    // task (enc_poll) that unwraps it: it only needs one read per < ENC_LIMIT/2 counts, i.e. ~15000 counts = 30 mm of travel.
    pcnt_unit_config_t uc = { .low_limit = -ENC_LIMIT, .high_limit = ENC_LIMIT };
    if (pcnt_new_unit(&uc, &s_unit) != ESP_OK) { cdc_log("encoder: pcnt unit failed"); return; }
    pcnt_glitch_filter_config_t fc = { .max_glitch_ns = 100 };   // edges are >= ~490 ns apart at 1 m/s
    pcnt_unit_set_glitch_filter(s_unit, &fc);

    pcnt_chan_config_t ca = { .edge_gpio_num = PIN_ENC_A, .level_gpio_num = PIN_ENC_B };
    pcnt_chan_config_t cb = { .edge_gpio_num = PIN_ENC_B, .level_gpio_num = PIN_ENC_A };
    pcnt_channel_handle_t cha, chb;
    pcnt_new_channel(s_unit, &ca, &cha);
    pcnt_new_channel(s_unit, &cb, &chb);
    pcnt_channel_set_edge_action(cha, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(cha, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(chb, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(chb, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_unit_enable(s_unit);
    pcnt_unit_clear_count(s_unit);
    pcnt_unit_start(s_unit);
    xTaskCreate(encoder_poll_task, "enc_poll", 2048, NULL, configMAX_PRIORITIES - 2, NULL);
    cdc_log("encoder: AS5311 on A=GPIO%d B=GPIO%d, %.3f counts/mm", PIN_ENC_A, PIN_ENC_B, ENC_COUNTS_PER_MM);
#if ENC_LOG
    xTaskCreate(encoder_log_task, "enc_log", 3072, NULL, 1, NULL);
#endif
}

static int encoder_counts(void)
{
    return s_total;
}

static void encoder_poll_task(void *arg)    // highest priority, 1 tick period: a few LVGL / DSI / BLE ms never lose the ruler
{
    int prev = 0, total = 0;
    for (;;) {
        int c = 0;
        pcnt_unit_get_count(s_unit, &c);
        int d = c - prev;
        if (d > ENC_LIMIT / 2) d -= ENC_LIMIT;           // counted down through the limit (hardware cleared to 0)
        else if (d < -ENC_LIMIT / 2) d += ENC_LIMIT;     // counted up through the limit
        total += d;
        prev = c;
        s_total = total;
        vTaskDelay(1);
    }
}

// Position since the last zero, in 1/100 mm.
int encoder_mm100(void)
{
    return (int)lround((double)(encoder_counts() - s_zero) * ENC_DIR * 100.0 / ENC_COUNTS_PER_MM);
}

#if ENC_LOG
static void encoder_log_task(void *arg)
{
    int last = 0x7fffffff;
    for (;;) {
        int rel = (encoder_counts() - s_zero) * ENC_DIR;       // counts since the last zero, positive when opening
        if (rel != last && (rel - last > 2 || last - rel > 2 || last == 0x7fffffff)) {
            cdc_log("encoder: %d counts since zero = %.3f mm at %.3f counts/mm", rel, (double)rel / ENC_COUNTS_PER_MM, ENC_COUNTS_PER_MM);
            last = rel;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}
#endif

void encoder_zero(void)
{
    s_zero = encoder_counts();
    cdc_log("encoder: zeroed at count %d", s_zero);
}
