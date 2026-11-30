// ESP8684 (ESP32-C2 family) wired to the ESP32-P4 like Espressif's reference design: UART0 + EN + BOOT (GPIO9).
// The P4 can therefore flash it with esp-serial-flasher (same as the "slave OTA" of ESP-Hosted).
// Step 1 (c2_probe) is read-only: it resets the C2 into its ROM download mode, reads chip id / MAC / flash size.
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/ledc.h"
#include "board.h"   // pin map (V06 / V07)
#include "esp_loader.h"
#include "esp32_port.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

void cdc_log(const char *fmt, ...);
void encoder_zero(void);
extern volatile int g_unit_inch;

#define C2_UART      UART_NUM_1

static esp32_port_t s_port = {
    .port.ops = &esp32_uart_ops,
    .baud_rate = 115200,
    .uart_port = C2_UART,
    .uart_rx_pin = PIN_C2_RX,
    .uart_tx_pin = PIN_C2_TX,
    .reset_pin = PIN_C2_EN,
    .boot_pin = PIN_C2_BOOT,
};
static esp_loader_t s_loader;

static const char *chip_name(target_chip_t t)
{
    switch (t) {
    case ESP32C2_CHIP: return "ESP32-C2 / ESP8684";
    case ESP32C3_CHIP: return "ESP32-C3";
    case ESP32C6_CHIP: return "ESP32-C6";
    default: return "other";
    }
}

// Diagnostic: reset the C2 normally / into download mode and print what it says on its UART (ROM boot log).
static void c2_listen(int boot_low, int swap)
{
    gpio_config_t o = { .pin_bit_mask = (1ULL << PIN_C2_EN) | (1ULL << PIN_C2_BOOT), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    uart_config_t uc = { .baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                         .stop_bits = UART_STOP_BITS_1, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(C2_UART, 512, 0, 0, NULL, 0);
    uart_param_config(C2_UART, &uc);
    uart_set_pin(C2_UART, swap ? PIN_C2_RX : PIN_C2_TX, swap ? PIN_C2_TX : PIN_C2_RX, -1, -1);
    gpio_set_level(PIN_C2_BOOT, boot_low ? 0 : 1);
    gpio_set_level(PIN_C2_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    uart_flush_input(C2_UART);
    gpio_set_level(PIN_C2_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    uint8_t b[160];
    int n = uart_read_bytes(C2_UART, b, sizeof(b) - 1, pdMS_TO_TICKS(800));
    if (n < 0) n = 0;
    for (int i = 0; i < n; i++) if (b[i] < 32 || b[i] > 126) b[i] = '.';
    b[n] = 0;
    cdc_log("c2 listen (boot %s, %s): %d bytes: %s", boot_low ? "LOW" : "high", swap ? "swapped pins" : "normal pins", n, (char *)b);
    uart_driver_delete(C2_UART);
}

// Diagnostic: hand-made SLIP "sync" request, to see whether the C2 answers (tests the P4 -> C2 wire too).
static void c2_sync(int baud, int boot_low)
{
    gpio_config_t o = { .pin_bit_mask = (1ULL << PIN_C2_EN) | (1ULL << PIN_C2_BOOT), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    uart_config_t uc = { .baud_rate = baud, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                         .stop_bits = UART_STOP_BITS_1, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(C2_UART, 512, 512, 0, NULL, 0);
    uart_param_config(C2_UART, &uc);
    uart_set_pin(C2_UART, PIN_C2_TX, PIN_C2_RX, -1, -1);
    gpio_set_level(PIN_C2_BOOT, boot_low ? 0 : 1);
    gpio_set_level(PIN_C2_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(PIN_C2_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(300));
    uart_flush_input(C2_UART);
    uint8_t req[8 + 36 + 2] = { 0xC0, 0x00, 0x08, 0x24, 0, 0, 0, 0, 0, 0x07, 0x07, 0x12, 0x20 };
    for (int i = 13; i < 45; i++) req[i] = 0x55;
    req[45] = 0xC0;
    int total = 0;
    uint8_t b[64];
    char hex[3 * 24 + 1] = "";
    for (int t = 0; t < 5; t++) {
        uart_write_bytes(C2_UART, req, 46);
        int n = uart_read_bytes(C2_UART, b, sizeof(b), pdMS_TO_TICKS(100));
        if (n > 0) {
            total += n;
            for (int i = 0; i < n && i < 24; i++) sprintf(hex + 3 * i, "%02X ", b[i]);
            break;
        }
    }
    cdc_log("c2 sync @%d boot %s: %d bytes %s", baud, boot_low ? "LOW" : "high", total, hex);
    uart_driver_delete(C2_UART);
}

#define PWR_HOLD     1
#define C2_ENABLE    1             // 0 = keep the ESP8684 in reset (no Wi-Fi / BLE radio): test whether the radio bursts disturb the display
#define POWER_PINS   1             // 0 = firmware never touches PWR_OFF (GPIO17) / PWR_ON (GPIO18): battery test, the board does nothing with them

// Passive buzzer (GPIO43 -> 1k -> 2N7002 gate, buzzer between 3.3 V and the drain): it only sounds when driven with a
// square wave, so notes are LEDC PWM at the note frequency, 50 % duty.
typedef struct { uint16_t hz; uint16_t ms; } note_t;   // hz 0 = rest

static SemaphoreHandle_t s_buzz_mtx;   // one tune at a time (melody from the link task, switch sounds from the inputs task)

static void buzzer_init(void)
{
    static int done;
    if (done) return;   // called both from power_boot() (early) and c2_run()
    done = 1;
    s_buzz_mtx = xSemaphoreCreateMutex();
    ledc_timer_config_t t = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT, .timer_num = LEDC_TIMER_0,
                              .freq_hz = 2000, .clk_cfg = LEDC_AUTO_CLK };
    ledc_timer_config(&t);
    ledc_channel_config_t c = { .gpio_num = PIN_BUZZ, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                                .timer_sel = LEDC_TIMER_0, .duty = 0, .hpoint = 0 };
    ledc_channel_config(&c);
}

void (*volatile g_main_button_hook)(void);   // set by an app (app_qc.c) to receive the main button presses instead of "zero"
volatile int g_sound_muted;   // 1 = the buzzer stays silent (control centre switch); timing is kept

static void buzzer_tone(unsigned hz, unsigned ms)
{
    if (hz && !g_sound_muted) {
        ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, hz);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 512);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    }
    vTaskDelay(pdMS_TO_TICKS(ms));
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    vTaskDelay(pdMS_TO_TICKS(30));   // short gap so repeated notes are distinct
}

static void buzzer_play(const note_t *m, int n)
{
    xSemaphoreTake(s_buzz_mtx, portMAX_DELAY);
    for (int i = 0; i < n; i++) buzzer_tone(m[i].hz, m[i].ms);
    xSemaphoreGive(s_buzz_mtx);
}

enum { C5 = 523, D5 = 587, E5 = 659, F5 = 698, G5 = 784 };

// Ode to Joy (first phrase), played on each press of the web page button.
__attribute__((unused)) static const note_t s_bye[] = { {G5,120},{E5,120},{C5,240} };   // BLE disconnect: short falling arpeggio
// Themed tunes: power-on rises, power-off falls.
static const note_t s_snd_on[]     = { {C5,90},{E5,90},{G5,90},{1047,260} };
static const note_t s_snd_off[]    = { {1047,90},{G5,90},{E5,90},{C5,320} };
__attribute__((unused)) static const note_t s_melody[] = {
    {E5,250},{E5,250},{F5,250},{G5,250},{G5,250},{F5,250},{E5,250},{D5,250},
    {C5,250},{C5,250},{D5,250},{E5,250},{E5,375},{D5,125},{D5,500},
};

// Short UI sounds (taps in the watch screens): queued and played by a small task, so the LVGL task never waits for a beep.
typedef struct { uint16_t hz, ms; } ui_beep_t;
static QueueHandle_t s_beep_q;

static void ui_beep_task(void *arg)
{
    ui_beep_t b;
    for (;;) {
        if (xQueueReceive(s_beep_q, &b, portMAX_DELAY) == pdTRUE) {
            note_t n = { b.hz, b.ms };
            buzzer_play(&n, 1);
        }
    }
}

void ui_beep(unsigned hz, unsigned ms)        // called from the LVGL task only (the queue is created on first use)
{
    if (!s_beep_q) {
        s_beep_q = xQueueCreate(6, sizeof(ui_beep_t));
        if (!s_beep_q) return;
        xTaskCreate(ui_beep_task, "ui_beep", 3072, NULL, 2, NULL);
    }
    ui_beep_t b = { (uint16_t)hz, (uint16_t)ms };
    xQueueSend(s_beep_q, &b, 0);
}

// Bring-up helper (main.c, BRINGUP 1): plays the rising "power on" tune on the buzzer.
void buzzer_test(void)
{
    buzzer_init();
    buzzer_play(s_snd_on, sizeof(s_snd_on) / sizeof(s_snd_on[0]));
}

// Lines sent by the C2 firmware on its UART0 (115200): "$BUZZ" = a press on the web page button. Anything else (ROM boot log) is ignored.
extern volatile int g_unit_inch;                   // main.c
extern volatile int g_bat_pct, g_bat_charging;     // main.c: battery state, sent to the phone
int encoder_mm100(void);                           // encoder.c
volatile int g_live_override_on, g_live_override;   // app_guided.c: value shown on the caliper while the user fine-tunes it

static const note_t s_snd_conn[] = { {520,30},{563,30},{609,30},{660,30},{715,30},{774,30},{839,30},{908,30},{984,30},{1065,30},{1154,30},{1250,30}, {0,40}, {880,220} };   // phone connected: a low rising swell then one mid note (matches the wave)
static const note_t s_snd_disc[] = { {1568,60},{1175,110} };    // ... disconnected: falling chime
static const note_t s_snd_cmd[]  = { {1568,50} };               // a command from the phone

// Streams the position to the C2, which forwards it to the phone over BLE: "$M <mm100> <inch> <battery %> <charging>"
// on every change and at least once a second.
static void c2_stream_task(void *arg)
{
    int last = 0x7fffffff, last_unit = -1, idle = 0, ver_ticks = 0;
    for (;;) {
        int m = encoder_mm100(), u = g_unit_inch;
        if (g_live_override_on) m = g_live_override;       // guided adjustment: the phone shows the value the caliper screen shows
        if (m != last || u != last_unit || ++idle >= 10) {
            char b[48];
            int n = snprintf(b, sizeof(b), "$M %d %d %d %d\n", m, u, g_bat_pct, g_bat_charging);
            uart_write_bytes(C2_UART, b, n);
            last = m; last_unit = u; idle = 0;
        }
        if (ver_ticks++ % 50 == 0) {                             // every 5 s: the C2 serves it as Firmware / Hardware Revision (Device Information)
            char v[48];
            const int vn = snprintf(v, sizeof(v), "$VER %s %s\n", FW_VERSION, HW_VERSION);
            uart_write_bytes(C2_UART, v, vn);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

// Guided measurement (app_guided.c): the phone commands arrive as "$CMDX <hex>", the captures go back as "$CAP <type> <mm100> <label>"
void guided_command(const uint8_t *b, int len);
void guided_disconnect(void);
volatile int g_ble_event;          // 1 = a phone just connected, 2 = just disconnected: the UI shows a short banner, then clears it
volatile int g_ble_connected;      // 1 while a phone is connected (shown on the Connexion screen)
void c2_send_capture(int type, int mm100, const char *label)
{
    char b[40];
    int n = snprintf(b, sizeof(b), "$CAP %d %d %s\n", type, mm100, label ? label : "");
    uart_write_bytes(C2_UART, b, n);
}

void ota_feed(int type, const uint8_t *b, int len);   // ota.c: firmware update over Bluetooth
void sleep_activity(void);              // sleep.c
int sleep_screen_off(void);

// Auto power-off (sleep.c): the "switching off" melody, then the latch is released. Returns only if the board stays powered (USB).
void power_off_now(void)
{
    buzzer_play(s_snd_off, sizeof(s_snd_off) / sizeof(s_snd_off[0]));
    vTaskDelay(pdMS_TO_TICKS(800));                     // let the melody finish before the supply drops
    if (POWER_PINS) {
        gpio_set_level(PIN_PWR_OFF, !PWR_HOLD);
        vTaskDelay(pdMS_TO_TICKS(2000));
        gpio_set_level(PIN_PWR_OFF, PWR_HOLD);
    }
}

static void c2_link_task(void *arg)
{
    static char line[560];                  // an OTA data line is 6 + 2 x 242 characters
    char last_ble[96] = "";
    int n = 0;
    uart_flush_input(C2_UART);
    for (;;) {
        uint8_t blk[128];
        const int got = uart_read_bytes(C2_UART, blk, sizeof(blk), pdMS_TO_TICKS(100));
        if (got <= 0) continue;
        for (int bi = 0; bi < got; bi++) {
        const uint8_t ch = blk[bi];
        if (ch == '\n') {
            line[n] = 0;
            for (int i = 0; i < n; i++) if (line[i] < 32 || line[i] > 126) line[i] = '.';
            if (n && strncmp(line, "$OTA", 4) != 0 && (strncmp(line, "$BLE", 4) != 0 || strcmp(line, last_ble) != 0)) cdc_log("c2 rx: %s", line);   // the 3 s status line only when it changes
            if (strncmp(line, "$BLE", 4) == 0) { const char *cp = strstr(line, "conn="); if (cp) g_ble_connected = atoi(cp + 5) != 0; }   // status line every 3 s keeps the state right
            if (strncmp(line, "$BLE", 4) == 0) { strncpy(last_ble, line, sizeof(last_ble) - 1); last_ble[sizeof(last_ble) - 1] = 0; }
            if (strncmp(line, "$CMD", 4) == 0 || strncmp(line, "$OTAC", 5) == 0 || strstr(line, "$CONN") || strstr(line, "$DISC")) sleep_activity();   // the phone is talking: wake / restart the idle timers
            if (strncmp(line, "$OTAC ", 6) == 0 || strncmp(line, "$OTAD ", 6) == 0) {      // firmware update: control / data from the phone
                static uint8_t ob[252];
                int on = 0;
                for (const char *h = line + 6; h[0] && h[1] && on < (int)sizeof(ob); h += 2) {
                    char t[3] = { h[0], h[1], 0 };
                    ob[on++] = (uint8_t)strtoul(t, NULL, 16);
                }
                ota_feed(line[4] == 'C' ? 0 : 1, ob, on);
            } else if (strncmp(line, "$CMDX ", 6) == 0) {                      // protocol v2 commands (guided measurement)
                uint8_t cb[20];
                int cn = 0;
                for (const char *h = line + 6; h[0] && h[1] && cn < 20; h += 2) {
                    char t[3] = { h[0], h[1], 0 };
                    cb[cn++] = (uint8_t)strtoul(t, NULL, 16);
                }
                if (cn) guided_command(cb, cn);
            } else if (strncmp(line, "$CMD", 4) == 0) {                        // a command written by the phone: 1 zero, 2 mm/inch, 3 beep
                int op = atoi(line + 4);
                if (op == 1) encoder_zero();
                else if (op == 2) g_unit_inch = !g_unit_inch;
                cdc_log("c2: BLE command %d", op);
                buzzer_play(s_snd_cmd, sizeof(s_snd_cmd) / sizeof(s_snd_cmd[0]));
            } else if (strstr(line, "$OFF")) {
                cdc_log("c2: power off requested (PWR_OFF GPIO%d low)", PIN_PWR_OFF);
                buzzer_play(s_snd_off, sizeof(s_snd_off) / sizeof(s_snd_off[0]));
                if (POWER_PINS) {
                    gpio_set_level(PIN_PWR_OFF, !PWR_HOLD);     // release the latch
                    vTaskDelay(pdMS_TO_TICKS(2000));            // on battery the board is dead by now; on USB it stays alive
                    gpio_set_level(PIN_PWR_OFF, PWR_HOLD);      // still alive (USB): hold the latch again
                }
                uart_flush_input(C2_UART);
            } else if (strstr(line, "$DISC")) {
                cdc_log("c2: BLE disconnected");
                g_ble_connected = 0;
                ota_feed(2, NULL, 0);
                g_ble_event = 2;
                guided_disconnect();
                buzzer_play(s_snd_disc, sizeof(s_snd_disc) / sizeof(s_snd_disc[0]));
                uart_flush_input(C2_UART);
            } else if (strstr(line, "$CONN")) {
                cdc_log("c2: BLE connected");
                g_ble_connected = 1;
                g_ble_event = 1;
                buzzer_play(s_snd_conn, sizeof(s_snd_conn) / sizeof(s_snd_conn[0]));
            }
            n = 0;
        } else if (n < (int)sizeof(line) - 1) {
            line[n++] = (char)ch;
        }
        }
    }
}


// Main switch: a sound on each press (not on release). Power switch: no sound on press; held 3 s = power off (see below).
static const note_t s_snd_unit[] = { {1200,60} };                        // short press of the power switch: mm <-> inch
static const note_t s_snd_main[] = { {1000,70},{1000,70} };           // main switch: two short beeps

// Main switch (GPIO0): idle high through the internal pull-up, pressed = low. Power-on switch (GPIO18): idle low, pressed = high.
// Both are debounced over two 20 ms samples; the first stable reading after boot is not treated as a press.
static void c2_inputs_task(void *arg)
{
    gpio_config_t in_m = { .pin_bit_mask = 1ULL << PIN_MAIN_SW, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config_t in_p = { .pin_bit_mask = 1ULL << PIN_PWR_ON, .mode = GPIO_MODE_INPUT };   // no internal pull: the board already has its own pull-down
    gpio_config(&in_m);
    if (POWER_PINS) gpio_config(&in_p);
    int prev_m = -1, prev_p = -1, raw_m = -1, raw_p = -1, armed = 0, held_ms = 0, press_ok = 0, swallow = 0;
    for (;;) {
        int m = gpio_get_level(PIN_MAIN_SW) == 0;   // 1 = pressed
        int p = POWER_PINS ? gpio_get_level(PIN_PWR_ON) == 1 : 0;    // 1 = pressed
        if (m == raw_m && m != prev_m) {
            if (prev_m >= 0) cdc_log("inputs: main switch (GPIO0) %s", m ? "pressed" : "released");
            if (prev_m >= 0 && m) {
                void (*hook)(void) = g_main_button_hook;      // an open app (Qualite) takes the button over
                const int was_off = sleep_screen_off();       // a press that wakes the screen only wakes it
                sleep_activity();
                if (was_off) { /* wake only */ }
                else if (hook) hook();
                else {
                    encoder_zero();                           // main switch press: zero the measurement
                    buzzer_play(s_snd_main, sizeof(s_snd_main) / sizeof(s_snd_main[0]));
                }
            }
            prev_m = m;
        }
        if (p == raw_p && p != prev_p) {
            if (prev_p >= 0) cdc_log("inputs: power-on switch (GPIO18) %s", p ? "pressed" : "released");
            if (p) {
                swallow = sleep_screen_off();       // the second button wakes the screen at once; that press does not toggle the units
                sleep_activity();
                press_ok = armed;       // the press that switched the board on means nothing
            } else {
                if (POWER_PINS && press_ok && !swallow && held_ms < 3000) {        // short press: millimetres <-> inches
                    g_unit_inch = !g_unit_inch;
                    cdc_log("units: %s", g_unit_inch ? "inch" : "mm");
                    buzzer_play(s_snd_unit, sizeof(s_snd_unit) / sizeof(s_snd_unit[0]));
                }
                armed = 1;              // the press that switched the board on must be released first
            }
            prev_p = p;
            held_ms = 0;
        }
        if (POWER_PINS && armed && p && raw_p) {
            held_ms += 20;
            if (held_ms >= 3000) {      // held 3 s: switch the board off
                cdc_log("power: power button held 3 s -> switching off (GPIO%d low)", PIN_PWR_OFF);
                buzzer_play(s_snd_off, sizeof(s_snd_off) / sizeof(s_snd_off[0]));
                gpio_set_level(PIN_PWR_OFF, !PWR_HOLD);
                vTaskDelay(pdMS_TO_TICKS(2000));            // on battery the board is dead by now; on USB it stays alive
                gpio_set_level(PIN_PWR_OFF, PWR_HOLD);      // still alive (USB): hold the latch again
                armed = 0;              // needs a release before the next power-off
                press_ok = 0;           // and this press must not toggle the units when released
                held_ms = 0;
            }
        }
        raw_m = m; raw_p = p;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// Bring-up (main.c, BRINGUP 1): one buzzer sound per switch, played on each press.
// Main switch (GPIO0, internal pull-up, pressed = low): two short beeps. Power-on switch (GPIO18, pressed = high): rising chirp.
void bringup_buttons_task(void *arg)
{
    static const note_t snd_pwr[] = { {600,80},{900,80},{1300,120} };
    buzzer_init();
    gpio_config_t in_m = { .pin_bit_mask = 1ULL << PIN_MAIN_SW, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config_t in_p = { .pin_bit_mask = 1ULL << PIN_PWR_ON, .mode = GPIO_MODE_INPUT };   // the board has its own pull-down
    gpio_config(&in_m);
    gpio_config(&in_p);
    int prev_m = 0, prev_p = 0, raw_m = 0, raw_p = 0;
    for (;;) {
        int m = gpio_get_level(PIN_MAIN_SW) == 0;
        int p = gpio_get_level(PIN_PWR_ON) == 1;
        if (m == raw_m && m != prev_m) {            // two equal 20 ms samples = debounced
            prev_m = m;
            cdc_log("buttons: main switch (GPIO%d) %s", (int)PIN_MAIN_SW, m ? "pressed" : "released");
            if (m) buzzer_play(s_snd_main, sizeof(s_snd_main) / sizeof(s_snd_main[0]));
        }
        if (p == raw_p && p != prev_p) {
            prev_p = p;
            cdc_log("buttons: power-on switch (GPIO%d) %s", (int)PIN_PWR_ON, p ? "pressed" : "released");
            if (p) buzzer_play(snd_pwr, sizeof(snd_pwr) / sizeof(snd_pwr[0]));
        }
        raw_m = m; raw_p = p;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

// Power-on sequence, called first thing in app_main. On battery the board is powered by the "power on" button (GPIO18, high when pressed)
// only while it is held: we take the latch (PWR_OFF GPIO17 high) immediately so the board stays on after the release, and play the
// power-on tune. On USB it does the same. Power-off is handled by c2_inputs_task (power button held for 3 s).
void power_boot(void)
{
    if (!POWER_PINS) return;
    buzzer_init();
    gpio_set_level(PIN_PWR_OFF, PWR_HOLD);
    gpio_config_t po = { .pin_bit_mask = 1ULL << PIN_PWR_OFF, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&po);
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_PWR_ON, .mode = GPIO_MODE_INPUT };   // the board has its own pull-down
    gpio_config(&in);
    cdc_log("power: latch taken (GPIO%d high)", PIN_PWR_OFF);
    buzzer_play(s_snd_on, sizeof(s_snd_on) / sizeof(s_snd_on[0]));
}

// Normal boot of the C2 from its flash: BOOT (GPIO9) held high, then a reset pulse on EN. Without this the pins float
// after the P4 restarts and the C2 may stay in download mode / reset. Then listens to the C2 (buzzer requests from its web page).
void c2_run(void)
{
    gpio_config_t o = { .pin_bit_mask = (1ULL << PIN_C2_EN) | (1ULL << PIN_C2_BOOT), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    buzzer_init();
    uart_config_t uc = { .baud_rate = 921600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,      // fast link: firmware updates pass through it
                         .stop_bits = UART_STOP_BITS_1, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(C2_UART, 8192, 2048, 0, NULL, 0);
    uart_param_config(C2_UART, &uc);
    uart_set_pin(C2_UART, PIN_C2_TX, PIN_C2_RX, -1, -1);
    gpio_set_level(PIN_C2_BOOT, 1);
    gpio_set_level(PIN_C2_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    if (C2_ENABLE) {
        gpio_set_level(PIN_C2_EN, 1);
        xTaskCreate(c2_link_task, "c2_link", 6144, NULL, 3, NULL);
        xTaskCreate(c2_stream_task, "c2_stream", 3072, NULL, 3, NULL);
    }   // else: EN stays low, the C2 is held in reset
    xTaskCreate(c2_inputs_task, "c2_inputs", 3072, NULL, 3, NULL);
}

// Blinky for the C2 (c2_blink/, LED on GPIO18): merged image, flashed at 0x0 (bootloader + partition table + app).
extern const uint8_t c2_blink_start[] asm("_binary_c2_blink_bin_start");
extern const uint8_t c2_blink_end[] asm("_binary_c2_blink_bin_end");

extern volatile int g_lvgl_pause;

static void c2_flash_blink_inner(void);

static void c2_flash_blink(void)
{
    g_lvgl_pause = 1;
    c2_flash_blink_inner();
    g_lvgl_pause = 0;
}

static void c2_flash_blink_inner(void)
{
    uint32_t size = c2_blink_end - c2_blink_start;
    esp_loader_flash_cfg_t cfg = { .offset = 0, .image_size = (size + 3) & ~3u, .block_size = 1024 };
    if (esp_loader_change_transmission_rate(&s_loader, 460800) != ESP_LOADER_SUCCESS) cdc_log("c2: staying at 115200");
    cdc_log("c2: flashing %u bytes at 0x0 ...", (unsigned)size);
    esp_loader_error_t e = esp_loader_flash_start(&s_loader, &cfg);
    if (e != ESP_LOADER_SUCCESS) { cdc_log("c2: flash_start failed (%d)", e); return; }
    for (uint32_t off = 0; off < size; off += cfg.block_size) {
        uint32_t n = size - off < cfg.block_size ? size - off : cfg.block_size;
        e = esp_loader_flash_write(&s_loader, &cfg, c2_blink_start + off, n);
        if (e != ESP_LOADER_SUCCESS) { cdc_log("c2: flash_write failed at 0x%x (%d)", (unsigned)off, e); return; }
    }
    e = esp_loader_flash_finish(&s_loader, &cfg);   // MD5 check
    if (e != ESP_LOADER_SUCCESS) { cdc_log("c2: flash_finish / MD5 check failed (%d)", e); return; }
    cdc_log("c2: flashed and verified, resetting the C2 into the blinky");
    esp_loader_reset_target(&s_loader);
}

void c2_probe(int flash)
{
    c2_listen(0, 0);
    c2_sync(115200, 1);
    c2_sync(115200, 0);
    cdc_log("c2: connecting to the ESP8684 (UART%d, RX=%d TX=%d EN=%d BOOT=%d)", C2_UART, PIN_C2_RX, PIN_C2_TX, PIN_C2_EN, PIN_C2_BOOT);
    esp_loader_error_t e = esp_loader_init_serial(&s_loader, &s_port.port);
    if (e != ESP_LOADER_SUCCESS) { cdc_log("c2: init failed (%d)", e); return; }
    esp_loader_connect_args_t args = ESP_LOADER_CONNECT_DEFAULT();
    e = esp_loader_connect(&s_loader, &args);
    if (e != ESP_LOADER_SUCCESS) {
        cdc_log("c2: no answer from the ROM bootloader (error %d)", e);
        esp_loader_deinit(&s_loader);
        return;
    }
    target_chip_t t = esp_loader_get_target(&s_loader);
    uint16_t rev = 0;
    uint8_t mac[6] = {0};
    uint32_t fsz = 0;
    esp_loader_get_chip_revision(&s_loader, &rev);
    esp_loader_read_mac(&s_loader, mac);
    esp_loader_flash_detect_size(&s_loader, &fsz);
    cdc_log("c2: CONNECTED: %s rev %d, MAC %02X:%02X:%02X:%02X:%02X:%02X, flash %u KB", chip_name(t), rev,
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], (unsigned)(fsz / 1024));
    if (flash) c2_flash_blink();
    esp_loader_deinit(&s_loader);       // releases the UART; without a flash the C2 stays in download mode until it is reset
}
