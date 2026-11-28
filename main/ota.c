// Firmware update over Bluetooth (BLE protocol v3, docs/BLE_PROTOCOL.md "Firmware update").
//
// Path of the bytes: phone -> ESP8684 (NimBLE, OTA Control / OTA Data characteristics) -> UART "$OTAC <hex>" / "$OTAD <hex>" lines -> c2_link_task (c2.c)
// -> ota_feed() -> a queue -> ota_task (this file), which owns the flash writing. Answers go back as "$OTAN <hex>" lines, the C2 notifies them
// on OTA Control. Nothing here runs in the LVGL or BLE tasks: a flash write can stall them for tens of milliseconds.
//
// Safety: the new image is written to the INACTIVE ota partition and only becomes the boot partition once the whole image has been received,
// its CRC-32 matches and esp_ota_end() validated it. With CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE the new firmware starts "pending verify": it
// confirms itself ~8 s after a healthy boot (ota_ui_init timer), otherwise the next reset goes back to the previous version.
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "board.h"

#define C2_UART  UART_NUM_1
#define WINDOW   8               // packets the phone may send before waiting for an acknowledgement
#define MAX_CHUNK 240
#define RX_TIMEOUT_US (5 * 1000 * 1000)
#define OTA_COL  0x0A84FF

void cdc_log(const char *fmt, ...);
void sleep_activity(void);                               // sleep.c
int guided_busy(void);                                   // app_guided.c
void nav_app_open(lv_obj_t *scr);                        // main.c
void nav_app_home(void);
extern void (*volatile g_main_button_hook)(void);        // c2.c
extern volatile int g_bat_pct, g_bat_charging;           // main.c
extern volatile float g_bat_v;
extern volatile int g_ble_event;                         // c2.c (3 = "updated" banner)
char g_toast_text[32];                                   // text of the banner for event 3

enum { OP_BEGIN = 0x20, OP_END = 0x21, OP_ABORT = 0x22 };
enum { N_BEGIN_OK = 0x90, N_ERROR = 0x91, N_END_OK = 0x92, N_ABORT_OK = 0x93, N_ACK = 0x94, N_NAK = 0x95 };
enum { E_BUSY = 1, E_TOO_BIG = 2, E_BATTERY = 3, E_WRITE = 4, E_CRC = 5, E_INVALID = 6, E_GUIDED = 7, E_TIMEOUT = 8 };
enum { PH_IDLE, PH_ACTIVE, PH_OK, PH_ERR };

typedef struct { uint8_t type; uint16_t len; uint8_t d[250]; } ota_msg_t;     // type 0 = control, 1 = data, 2 = link lost

static QueueHandle_t s_q;
static volatile int s_phase = PH_IDLE, s_err, s_pct;
static esp_ota_handle_t s_handle;
static const esp_partition_t *s_part;
static uint32_t s_size, s_crc_expected, s_crc, s_written;
static uint16_t s_chunk, s_expected, s_since;
static uint32_t s_total_pk, s_last_len, s_bad;                   // packets in the image, size of the last one, packets refused for a wrong length
static int s_nak_sent;
static uint32_t s_line_bad;                              // lines dropped because their CRC-16 did not match (corrupted on the serial link)
static int64_t s_last_rx_us;
static int s_fresh;                                      // this boot is the first one of a freshly installed image (pending verify)

static uint16_t crc16(const uint8_t *p, int n)                // CRC-16/CCITT-FALSE: protects every OTA line of the C2 <-> P4 serial link
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static void notify(const uint8_t *b, int n)
{
    static const char *h = "0123456789ABCDEF";
    char line[56];
    int k = snprintf(line, sizeof(line), "$OTAN ");
    for (int i = 0; i < n && k < (int)sizeof(line) - 8; i++) { line[k++] = h[b[i] >> 4]; line[k++] = h[b[i] & 15]; }
    const uint16_t cc = crc16(b, n);
    const uint8_t cb[2] = { (uint8_t)(cc >> 8), (uint8_t)cc };
    for (int i = 0; i < 2; i++) { line[k++] = h[cb[i] >> 4]; line[k++] = h[cb[i] & 15]; }
    line[k++] = '\n';
    uart_write_bytes(C2_UART, line, k);
}

static void notify1(uint8_t a) { notify(&a, 1); }
static void notify2(uint8_t a, uint8_t b) { const uint8_t m[2] = { a, b }; notify(m, 2); }
static void notify3(uint8_t a, uint16_t v) { const uint8_t m[3] = { a, (uint8_t)v, (uint8_t)(v >> 8) }; notify(m, 3); }

static void reset_state(void)
{
    s_handle = 0;
    s_part = NULL;
    s_written = 0;
    s_expected = 0;
    s_since = 0;
    s_nak_sent = 0;
}

static void fail(int code)                                // answer with an error, forget the transfer, stay on the current firmware
{
    cdc_log("ota: failed, code %d", code);
    notify2(N_ERROR, (uint8_t)code);
    if (s_handle) esp_ota_abort(s_handle);
    reset_state();
    s_err = code;
    s_phase = PH_ERR;
}

static void on_begin(const uint8_t *d, int len)
{
    if (len < 11) { notify2(N_ERROR, E_INVALID); return; }
    if (s_phase == PH_ACTIVE) { notify2(N_ERROR, E_BUSY); return; }
    const uint32_t size = d[1] | (d[2] << 8) | (d[3] << 16) | ((uint32_t)d[4] << 24);
    const uint32_t crc = d[5] | (d[6] << 8) | (d[7] << 16) | ((uint32_t)d[8] << 24);
    const uint16_t chunk = (uint16_t)(d[9] | (d[10] << 8));
    s_err = 0;
    if (guided_busy()) { notify2(N_ERROR, E_GUIDED); s_err = E_GUIDED; s_phase = PH_ERR; return; }
    const int usb = g_bat_charging || g_bat_v > 4.3f;                      // plugged in (the USB supply back-feeds the cell on this board)
    if (g_bat_pct < 30 && !usb) { notify2(N_ERROR, E_BATTERY); s_err = E_BATTERY; s_phase = PH_ERR; return; }
    if (chunk < 16 || chunk > MAX_CHUNK || size == 0) { notify2(N_ERROR, E_INVALID); s_err = E_INVALID; s_phase = PH_ERR; return; }
    s_part = esp_ota_get_next_update_partition(NULL);
    if (!s_part) { notify2(N_ERROR, E_WRITE); s_err = E_WRITE; s_phase = PH_ERR; return; }
    if (size > s_part->size) { notify2(N_ERROR, E_TOO_BIG); s_err = E_TOO_BIG; s_phase = PH_ERR; s_part = NULL; return; }
    s_size = size;
    s_crc_expected = crc;
    s_chunk = chunk;
    s_crc = 0;
    s_written = 0;
    s_expected = 0;
    s_since = 0;
    s_nak_sent = 0;
    s_pct = 0;
    s_bad = 0;
    s_total_pk = (size + chunk - 1) / chunk;
    s_last_len = size - (s_total_pk - 1) * chunk;
    s_phase = PH_ACTIVE;                                                   // the screen appears while the partition is erased
    sleep_activity();
    cdc_log("ota: begin, %u bytes, chunk %u, partition %s at 0x%x", (unsigned)size, chunk, s_part->label, (unsigned)s_part->address);
    const int64_t t0 = esp_timer_get_time();
    if (esp_ota_begin(s_part, size, &s_handle) != ESP_OK) { s_handle = 0; fail(E_WRITE); return; }           // erases the partition: a few seconds
    cdc_log("ota: partition erased in %d ms", (int)((esp_timer_get_time() - t0) / 1000));
    s_last_rx_us = esp_timer_get_time();
    const uint8_t ok[3] = { N_BEGIN_OK, 0, WINDOW };
    notify(ok, 3);
}

static void on_end(void)
{
    if (s_phase != PH_ACTIVE) { notify2(N_ERROR, E_BUSY); return; }
    cdc_log("ota: end, %u bytes received, %u packets refused for a wrong length, %u serial lines dropped (CRC-16)", (unsigned)s_written, (unsigned)s_bad, (unsigned)s_line_bad);
    {   // diagnostic: CRC of what is really in the flash, compared with the running CRC of the received data
        static uint8_t rb[1024];
        uint32_t fc = 0;
        for (uint32_t off = 0; off < s_written; off += sizeof(rb)) {
            const uint32_t n = s_written - off < sizeof(rb) ? s_written - off : sizeof(rb);
            if (esp_partition_read(s_part, off, rb, n) != ESP_OK) break;
            fc = esp_rom_crc32_le(fc, rb, n);
        }
        cdc_log("ota: crc of received data %08x, of the flash %08x, expected %08x", (unsigned)s_crc, (unsigned)fc, (unsigned)s_crc_expected);
    }
    if (s_written != s_size) { fail(E_CRC); return; }                       // not everything arrived
    if (s_crc != s_crc_expected) { cdc_log("ota: CRC %08x, expected %08x", (unsigned)s_crc, (unsigned)s_crc_expected); fail(E_CRC); return; }
    if (esp_ota_end(s_handle) != ESP_OK) { s_handle = 0; fail(E_INVALID); return; }
    s_handle = 0;
    if (esp_ota_set_boot_partition(s_part) != ESP_OK) { fail(E_WRITE); return; }
    cdc_log("ota: image accepted, restarting on %s", s_part->label);
    notify2(N_END_OK, 0);
    s_phase = PH_OK;
    s_pct = 100;
    vTaskDelay(pdMS_TO_TICKS(1500));                                        // let the notification leave
    esp_restart();
}

static void on_data(const uint8_t *d, int len)
{
    if (s_phase != PH_ACTIVE || len < 3) return;
    const uint16_t seq = (uint16_t)(d[0] | (d[1] << 8));
    const int n = len - 2;
    s_last_rx_us = esp_timer_get_time();
    if (seq != s_expected) {                                                // a packet was lost: ask once for the one we expect
        s_since = 0;
        if (!s_nak_sent) { notify3(N_NAK, s_expected); s_nak_sent = 1; }
        return;
    }
    const int want = (uint32_t)seq == s_total_pk - 1 ? (int)s_last_len : (int)s_chunk;
    if (n != want) {                                                        // truncated or merged on the serial link: treat it as lost, it will be sent again
        s_bad++;
        s_since = 0;
        if (!s_nak_sent) { notify3(N_NAK, s_expected); s_nak_sent = 1; }
        return;
    }
    if (n > s_chunk || s_written + (uint32_t)n > s_size) { cdc_log("ota: bad packet seq %u len %d (chunk %u, written %u)", seq, n, s_chunk, (unsigned)s_written); fail(E_INVALID); return; }
    if (esp_ota_write(s_handle, d + 2, n) != ESP_OK) { fail(E_WRITE); return; }
    s_crc = esp_rom_crc32_le(s_crc, d + 2, n);                              // zlib-compatible CRC-32
    s_written += n;
    s_expected++;
    s_nak_sent = 0;
    s_pct = (int)((uint64_t)s_written * 100 / s_size);
    if (++s_since >= WINDOW || s_written == s_size) { notify3(N_ACK, s_expected); s_since = 0; }
}

static void ota_task(void *arg)
{
    ota_msg_t m;
    int64_t last_wake = 0;
    for (;;) {
        const TickType_t wait = s_phase == PH_ACTIVE ? pdMS_TO_TICKS(500) : portMAX_DELAY;
        if (xQueueReceive(s_q, &m, wait) == pdTRUE) {
            if (m.type == 0 && m.len >= 1) {
                sleep_activity();
                switch (m.d[0]) {
                case OP_BEGIN: on_begin(m.d, m.len); break;
                case OP_END: on_end(); break;
                case OP_ABORT:
                    if (s_handle) esp_ota_abort(s_handle);
                    reset_state();
                    s_phase = PH_IDLE;
                    cdc_log("ota: aborted by the phone");
                    notify1(N_ABORT_OK);
                    break;
                default: break;
                }
            } else if (m.type == 1) {
                on_data(m.d, m.len);
            } else if (m.type == 2 && s_phase == PH_ACTIVE) {               // Bluetooth link lost in the middle: stay on the current firmware
                if (s_handle) esp_ota_abort(s_handle);
                reset_state();
                s_phase = PH_IDLE;
                cdc_log("ota: link lost, update abandoned");
            }
        }
        if (s_phase == PH_ACTIVE) {
            const int64_t now = esp_timer_get_time();
            if (now - last_wake > 1000000) { sleep_activity(); last_wake = now; }       // no screen sleep / auto power off meanwhile
            if (now - s_last_rx_us > RX_TIMEOUT_US && s_handle) fail(E_TIMEOUT);       // nothing received for 5 s
        }
    }
}

// Called by the C2 link task with the decoded bytes of a "$OTAC" / "$OTAD" line (payload + CRC-16). type 0 = control, 1 = data, 2 = Bluetooth link lost.
void ota_feed(int type, const uint8_t *b, int len)
{
    if (!s_q) return;
    if (type != 2) {
        if (len < 3 || crc16(b, len - 2) != (uint16_t)((b[len - 2] << 8) | b[len - 1])) {       // a corrupted line is simply lost: the NAK mechanism asks for it again
            if (++s_line_bad <= 5 || s_line_bad % 50 == 0) cdc_log("ota: serial line dropped (CRC-16), %u so far", (unsigned)s_line_bad);
            return;
        }
        len -= 2;
    }
    ota_msg_t m = { .type = (uint8_t)type, .len = (uint16_t)(len > 250 ? 250 : len) };
    if (b && m.len) memcpy(m.d, b, m.len);
    xQueueSend(s_q, &m, type == 1 ? 0 : pdMS_TO_TICKS(100));                   // a dropped data packet is recovered by the NAK mechanism
}

// ---- screen: a simple progress page, shown as soon as an update is accepted ----
static lv_obj_t *s_scr, *s_title, *s_pct_lbl, *s_msg, *s_bar;
static int s_shown, s_err_ms;
static int64_t s_boot_us;

static const char *err_text(int c)
{
    switch (c) {
    case E_BUSY: return "Deja en cours";
    case E_TOO_BIG: return "Fichier trop gros";
    case E_BATTERY: return "Batterie trop faible";
    case E_WRITE: return "Erreur d'ecriture";
    case E_CRC: return "Fichier incomplet";
    case E_INVALID: return "Fichier invalide";
    case E_GUIDED: return "Mesure en cours";
    case E_TIMEOUT: return "Liaison perdue";
    default: return "Echec";
    }
}

static void noop_hook(void) {}

static void ui_tick(lv_timer_t *t)
{
    (void)t;
    const int ph = s_phase;
    if (ph != PH_IDLE && !s_shown) {                                        // an update starts: take the screen, ignore the buttons
        s_shown = 1;
        s_err_ms = 0;
        g_main_button_hook = noop_hook;
        nav_app_open(s_scr);
    }
    if (s_shown) {
        char b[48];
        if (ph == PH_ACTIVE) {
            snprintf(b, sizeof(b), "%d %%", s_pct);
            lv_bar_set_value(s_bar, s_pct, LV_ANIM_OFF);
            lv_label_set_text(s_title, "Mise a jour");
            lv_label_set_text(s_msg, "Ne coupez pas l'appareil");
        } else if (ph == PH_OK) {
            snprintf(b, sizeof(b), "100 %%");
            lv_bar_set_value(s_bar, 100, LV_ANIM_OFF);
            lv_label_set_text(s_title, "Termine");
            lv_label_set_text(s_msg, "Redemarrage...");
        } else if (ph == PH_ERR) {
            snprintf(b, sizeof(b), "--");
            lv_label_set_text(s_title, "Mise a jour echouee");
            lv_label_set_text(s_msg, err_text(s_err));
            if ((s_err_ms += 50) >= 3500) { s_phase = PH_IDLE; }
        } else {                                                            // idle again: aborted by the phone or the link was lost
            g_main_button_hook = NULL;
            s_shown = 0;
            nav_app_home();
            return;
        }
        lv_label_set_text(s_pct_lbl, b);
    }
    // a freshly installed image confirms itself once it has really been running for a while (screen, encoder and C2 link are up by then)
    static int confirmed;
    if (s_fresh && !confirmed && esp_timer_get_time() - s_boot_us > 8000000) {
        confirmed = 1;
        esp_ota_mark_app_valid_cancel_rollback();
        cdc_log("ota: new firmware confirmed (rollback cancelled)");
    }
    static int announced;
    if (s_fresh && !announced && esp_timer_get_time() - s_boot_us > 1500000) {     // short message after a successful update
        announced = 1;
        snprintf(g_toast_text, sizeof(g_toast_text), "Mis a jour %s", FW_VERSION);
        g_ble_event = 3;
    }
}

void ota_ui_init(void)                                   // call once after LVGL is up
{
    s_q = xQueueCreate(24, sizeof(ota_msg_t));
    xTaskCreate(ota_task, "ota", 6144, NULL, 3, NULL);
    s_boot_us = esp_timer_get_time();
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) s_fresh = 1;
    cdc_log("ota: crc self-test of \"123456789\": %08x (zlib: cbf43926)", (unsigned)esp_rom_crc32_le(0, (const uint8_t *)"123456789", 9));
    cdc_log("firmware %s, running %s%s", FW_VERSION, run ? run->label : "?", s_fresh ? " (new image, waiting to be confirmed)" : "");

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(OTA_COL), 0);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -100);
    s_pct_lbl = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_pct_lbl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_pct_lbl, lv_color_white(), 0);
    lv_obj_align(s_pct_lbl, LV_ALIGN_CENTER, 0, -30);
    s_bar = lv_bar_create(s_scr);
    lv_obj_set_size(s_bar, 300, 18);
    lv_obj_align(s_bar, LV_ALIGN_CENTER, 0, 40);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x262833), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(OTA_COL), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar, 9, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 9, LV_PART_INDICATOR);
    s_msg = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_msg, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_msg, lv_color_hex(0x8A8FA3), 0);
    lv_obj_align(s_msg, LV_ALIGN_CENTER, 0, 90);
    lv_timer_create(ui_tick, 50, NULL);
}
