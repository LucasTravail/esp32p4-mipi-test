// Sleep and auto power-off, to save the battery.
//   * no movement of the caliper (more than 0.1 mm), no touch, no button, no phone command for 30 s: the screen goes off (brightness 0);
//   * any movement over 0.1 mm, touch, button press (the second button included: it wakes at once, the press itself is then ignored, see
//     sleep_screen_off()) or phone command wakes it immediately;
//   * 5 minutes without any of that: a beep, then the power latch is released (the board switches off);
//   * when the board is plugged in (charger active, USB enumerated, or the cell voltage pushed above 4.3 V by the USB supply) none of this
//     happens: the screen stays on and the board never switches itself off.
// sleep_activity() is called from the buttons (c2.c), the touch screen (main.c) and the phone link (c2.c); the encoder is watched here.
#include <stdbool.h>
#include <stdlib.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void cdc_log(const char *fmt, ...);
int encoder_mm100(void);                // encoder.c
void display_power(int on);             // main.c: screen on / off
void power_off_now(void);               // c2.c: beep + release the latch
extern volatile int g_bat_charging;     // main.c
extern volatile float g_bat_v;          // main.c: filtered cell voltage
extern bool tud_mounted(void);          // TinyUSB: the USB host enumerated us

#define SLEEP_MS        30000           // no activity: screen off
#define OFF_MS          300000          // no activity: power off (5 min)
#define MOVE_THRESHOLD  10              // 0.10 mm
#define USB_VOLTS       4.30f           // above a full cell (4.2 V): the USB supply is pushing on the battery

static volatile int64_t s_last_us;
static volatile int s_off, s_wake_req;

void sleep_activity(void)
{
    s_last_us = esp_timer_get_time();
    if (s_off) s_wake_req = 1;           // handled by the sleep task within 20 ms
}

int sleep_screen_off(void)               // 1 while the screen is off (a press that wakes the screen must not also trigger its normal action)
{
    return s_off;
}

static bool usb_present(void)
{
    return g_bat_charging || tud_mounted() || g_bat_v > USB_VOLTS;
}

static void sleep_task(void *arg)
{
    int ref = encoder_mm100();
    s_last_us = esp_timer_get_time();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(20));
        const int64_t now = esp_timer_get_time();
        const int m = encoder_mm100();
        if (abs(m - ref) >= MOVE_THRESHOLD) {      // the reference follows only when the move is big enough: noise never counts
            ref = m;
            sleep_activity();
        }
        if (usb_present()) {                       // plugged in: never sleep, never switch off
            s_last_us = now;
            if (s_off) s_wake_req = 1;
        }
        if (s_wake_req) {
            s_wake_req = 0;
            if (s_off) {
                display_power(1);
                s_off = 0;
                cdc_log("sleep: awake");
            }
        }
        const int64_t idle_ms = (now - s_last_us) / 1000;
        if (!s_off && idle_ms >= SLEEP_MS) {
            s_off = 1;
            display_power(0);
            cdc_log("sleep: screen off after %d s without activity", SLEEP_MS / 1000);
        }
        if (idle_ms >= OFF_MS) {
            cdc_log("sleep: %d min without activity, switching off", OFF_MS / 60000);
            power_off_now();                       // returns only if the board stays powered (USB we did not detect)
            s_last_us = esp_timer_get_time();
            sleep_activity();
        }
    }
}

void sleep_start(void)
{
    xTaskCreate(sleep_task, "sleep", 3072, NULL, 2, NULL);
}
