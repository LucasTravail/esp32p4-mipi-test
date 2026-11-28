// ESP8684 firmware: Bluetooth LE bridge between a phone and the ESP32-P4 caliper.
//
// BLE (NimBLE peripheral), device name "Linea mesure 150":
//   Caliper service  7f3b0001-9c2e-4a52-8f1e-5b1c0a7d11e0
//     Measure   7f3b0002-...  read + notify, 8 bytes little-endian: int32 position in 1/100 mm (since the last zero),
//                             uint8 flags (bit0 = display in inches, bit1 = charging), uint8 battery %, uint16 sequence number
//     Command   7f3b0003-...  write (with or without response): byte0 = opcode 1 zero, 2 toggle mm/inch, 3 beep
//   Battery service 0x180F, level 0x2A19: read + notify
// UART0 link to the P4 (C2 TX GPIO20 -> P4 GPIO19, C2 RX GPIO19 <- P4 GPIO20, 115200), text lines:
//   P4 -> C2   "$M <mm100> <inch> <battery %> <charging>"      latest measurement (the C2 forwards it as a Measure notification)
//   C2 -> P4   "$CMD <opcode>", "$CONN", "$DISC", "$BLE ..." (status every 3 s, for the P4 log)
// LED (GPIO18): 2 Hz blink = advertising, steady while a phone is connected. Console and logs are off: UART0 is the P4 link.
// The previous Wi-Fi access point + web page version is in git history. Flashed from the ESP32-P4 (see ../main/c2.c); built with
// c2_blink/build.ps1 -> main/c2_blink.bin (merged image at 0x0).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_system.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define PIN_LED   GPIO_NUM_18
#define DEV_NAME  "Linea mesure 150"      // product name + range: keep in sync with PRODUCT_NAME / PRODUCT_RANGE_MM in the P4 board.h

static volatile int s_ble_conn;                       // 1 while a central is connected
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static int s_ble_init = -99, s_ble_sync, s_ble_adv = -99, s_ble_addr = -99;
static uint8_t s_own_addr_type;

// latest values from the P4
static volatile int32_t s_mm100;
static volatile uint8_t s_inch, s_bat = 100, s_chg;
static volatile uint16_t s_seq;
static volatile int s_meas_valid;

// GATT handles / subscriptions
static uint16_t s_meas_handle, s_bat_handle, s_cap_handle;
static uint8_t s_cap_last[9];
static uint8_t s_cap_len;
static volatile int s_sub_meas, s_sub_bat;

// 7f3b0001-9c2e-4a52-8f1e-5b1c0a7d11e0 (little-endian bytes)
#define UUID_BYTES(n) 0xe0, 0x11, 0x7d, 0x0a, 0x1c, 0x5b, 0x1e, 0x8f, 0x52, 0x4a, 0x2e, 0x9c, (n), 0x00, 0x3b, 0x7f
static const ble_uuid128_t UUID_SVC  = BLE_UUID128_INIT(UUID_BYTES(0x01));
static const ble_uuid128_t UUID_MEAS = BLE_UUID128_INIT(UUID_BYTES(0x02));
static const ble_uuid128_t UUID_CMD  = BLE_UUID128_INIT(UUID_BYTES(0x03));
static const ble_uuid128_t UUID_CAP  = BLE_UUID128_INIT(UUID_BYTES(0x04));
static const ble_uuid128_t UUID_OTA_CTL  = BLE_UUID128_INIT(UUID_BYTES(0x05));    // protocol v3: firmware update over Bluetooth
static const ble_uuid128_t UUID_OTA_DATA = BLE_UUID128_INIT(UUID_BYTES(0x06));
static uint16_t s_ota_ctl_handle;
static char s_fw_ver[24] = "?", s_hw_ver[8] = "?";        // sent by the P4 ("$VER <fw> <hw>"), served by the Device Information service

static void p4_send(const char *line)
{
    uart_write_bytes(UART_NUM_0, line, strlen(line));
}

static void meas_pack(uint8_t *b)
{
    int32_t v = s_mm100;
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
    b[4] = (uint8_t)((s_inch ? 1 : 0) | (s_chg ? 2 : 0));
    b[5] = s_bat;
    b[6] = (uint8_t)s_seq; b[7] = (uint8_t)(s_seq >> 8);
}

static void notify(uint16_t handle, const void *data, int len)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (om) ble_gatts_notify_custom(s_conn, handle, om);
}

static int meas_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t b[8];
        meas_pack(b);
        return os_mbuf_append(ctxt->om, b, sizeof(b)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int cap_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return os_mbuf_append(ctxt->om, s_cap_last, s_cap_len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

// Command written by the phone (<= 20 bytes). Opcodes 1..3 (single byte): "$CMD <op>". Longer or >= 0x10: "$CMDX <hex bytes>" (protocol v2).
static int cmd_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t b[20] = { 0 };
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len > sizeof(b)) len = sizeof(b);
        if (len && os_mbuf_copydata(ctxt->om, 0, len, b) == 0) {
            char line[64];
            if (len == 1 && b[0] < 0x10) {
                snprintf(line, sizeof(line), "$CMD %u\n", (unsigned)b[0]);
            } else {
                int n = snprintf(line, sizeof(line), "$CMDX ");
                for (int i = 0; i < len; i++) n += snprintf(line + n, sizeof(line) - n, "%02X", b[i]);
                snprintf(line + n, sizeof(line) - n, "\n");
            }
            p4_send(line);
        }
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

// hex helpers for the P4 link
static uint16_t crc16(const uint8_t *p, int n)                // CRC-16/CCITT-FALSE: protects every OTA line of the C2 <-> P4 serial link
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}

static int hex_encode(char *dst, const uint8_t *src, int n)
{
    static const char *h = "0123456789ABCDEF";
    for (int i = 0; i < n; i++) { dst[2 * i] = h[src[i] >> 4]; dst[2 * i + 1] = h[src[i] & 15]; }
    return 2 * n;
}

static int hex_decode(uint8_t *dst, const char *src, int max)
{
    int n = 0;
    while (src[0] && src[1] && n < max) {
        char t[3] = { src[0], src[1], 0 };
        dst[n++] = (uint8_t)strtoul(t, NULL, 16);
        src += 2;
    }
    return n;
}

// OTA Control (write + notify) and OTA Data (write without response): forwarded to the P4 as "$OTAC <hex>" and "$OTAD <hex>" lines
static int ota_forward(const char *tag, struct ble_gatt_access_ctxt *ctxt)
{
    static uint8_t buf[256];
    static char line[2 * 256 + 16];
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > sizeof(buf)) len = sizeof(buf);
    if (!len || os_mbuf_copydata(ctxt->om, 0, len, buf) != 0) return 0;
    int n = snprintf(line, sizeof(line), "%s ", tag);
    n += hex_encode(line + n, buf, len);
    const uint16_t cc = crc16(buf, len);
    const uint8_t cb[2] = { (uint8_t)(cc >> 8), (uint8_t)cc };
    n += hex_encode(line + n, cb, 2);
    line[n++] = '\n';
    uart_write_bytes(UART_NUM_0, line, n);
    return 0;
}

static int ota_ctl_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return ota_forward("$OTAC", ctxt);
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) return 0;
    return BLE_ATT_ERR_UNLIKELY;
}

static int ota_data_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return ota_forward("$OTAD", ctxt);
    return BLE_ATT_ERR_UNLIKELY;
}

// Device Information (0x180A): manufacturer, model, firmware revision (from the P4), hardware revision (from the P4)
static int dis_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;
    const char *v = (const char *)arg;
    return os_mbuf_append(ctxt->om, v, strlen(v)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int bat_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t v = s_bat;
        return os_mbuf_append(ctxt->om, &v, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def k_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &UUID_SVC.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = &UUID_MEAS.u, .access_cb = meas_access, .val_handle = &s_meas_handle, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY },
            { .uuid = &UUID_CMD.u, .access_cb = cmd_access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP },
            { .uuid = &UUID_CAP.u, .access_cb = cap_access, .val_handle = &s_cap_handle, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY },
            { .uuid = &UUID_OTA_CTL.u, .access_cb = ota_ctl_access, .val_handle = &s_ota_ctl_handle, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY },
            { .uuid = &UUID_OTA_DATA.u, .access_cb = ota_data_access, .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180F),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(0x2A19), .access_cb = bat_access, .val_handle = &s_bat_handle, .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180A),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(0x2A29), .access_cb = dis_access, .arg = (void *)"Linea", .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(0x2A24), .access_cb = dis_access, .arg = (void *)"Mesure 150", .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(0x2A26), .access_cb = dis_access, .arg = (void *)s_fw_ver, .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(0x2A27), .access_cb = dis_access, .arg = (void *)s_hw_ver, .flags = BLE_GATT_CHR_F_READ },
            { 0 },
        },
    },
    { 0 },
};

static void ble_advertise(void);

static int ble_gap_cb(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle; s_ble_conn = 1; p4_send("$CONN\n");
            struct ble_gap_upd_params up = { .itvl_min = 6, .itvl_max = 12, .latency = 0, .supervision_timeout = 400 };     // 7.5 - 15 ms: faster firmware updates
            ble_gap_update_params(ev->connect.conn_handle, &up);
        }
        else ble_advertise();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_ble_conn = 0;
        s_sub_meas = s_sub_bat = 0;
        p4_send("$DISC\n");
        ble_advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_meas_handle) s_sub_meas = ev->subscribe.cur_notify;
        if (ev->subscribe.attr_handle == s_bat_handle) s_sub_bat = ev->subscribe.cur_notify;
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        ble_advertise();
        break;
    }
    return 0;
}

static void ble_advertise(void)
{
    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.name = (const uint8_t *)DEV_NAME;
    f.name_len = strlen(DEV_NAME);
    f.name_is_complete = 1;
    ble_gap_adv_set_fields(&f);
    struct ble_hs_adv_fields rsp = { 0 };                       // scan response: the Caliper service UUID, so apps can filter on it
    rsp.uuids128 = (ble_uuid128_t *)&UUID_SVC;
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);
    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;               // 30 ms: quick to discover
    p.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;               // 60 ms
    s_ble_adv = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, ble_gap_cb, NULL);
}

static void ble_on_sync(void)
{
    s_ble_sync = 1;
    s_ble_addr = ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    ble_advertise();
}

static void ble_host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void ble_start(void)
{
    s_ble_init = nimble_port_init();
    if (s_ble_init != ESP_OK) return;
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_gatts_count_cfg(k_svcs);
    ble_gatts_add_svcs(k_svcs);
    ble_svc_gap_device_name_set(DEV_NAME);
    nimble_port_freertos_init(ble_host_task);
}

// ---- P4 link: lines "$M <mm100> <inch> <battery %> <charging>" ----
static void p4_rx_task(void *arg)
{
    char line[64];
    int n = 0;
    uint8_t last_bat = 255;
    for (;;) {
        uint8_t ch;
        if (uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(200)) != 1) continue;
        if (ch == '\n') {
            line[n] = 0;
            int mm, inch, bat, chg;
            if (sscanf(line, "$M %d %d %d %d", &mm, &inch, &bat, &chg) == 4) {
                s_mm100 = mm; s_inch = (uint8_t)inch; s_chg = (uint8_t)chg;
                s_bat = (uint8_t)(bat < 0 ? 0 : bat > 100 ? 100 : bat);
                s_seq++;
                s_meas_valid = 1;
                if (s_sub_meas) { uint8_t b[8]; meas_pack(b); notify(s_meas_handle, b, sizeof(b)); }
                if (s_sub_bat && s_bat != last_bat) { uint8_t v = s_bat; notify(s_bat_handle, &v, 1); }
                last_bat = s_bat;
            } else if (strncmp(line, "$OTAN ", 6) == 0) {              // OTA notification from the P4: forward it to the phone
                uint8_t b[16];
                const int nb = hex_decode(b, line + 6, sizeof(b));
                if (nb > 2 && crc16(b, nb - 2) == (uint16_t)((b[nb - 2] << 8) | b[nb - 1])) notify(s_ota_ctl_handle, b, nb - 2);
            } else if (strncmp(line, "$VER ", 5) == 0) {               // "$VER <firmware> <hardware>": served by the Device Information service
                char fw[24] = "", hw[8] = "";
                if (sscanf(line + 5, "%23s %7s", fw, hw) >= 1) {
                    strncpy(s_fw_ver, fw, sizeof(s_fw_ver) - 1);
                    if (hw[0]) strncpy(s_hw_ver, hw, sizeof(s_hw_ver) - 1);
                }
            } else if (strncmp(line, "$CAP ", 5) == 0) {             // guided measurement: "$CAP <type> <mm100> <label>"
                int type, val, pos = 0;
                if (sscanf(line + 5, "%d %d %n", &type, &val, &pos) >= 2) {
                    const char *lab = line + 5 + pos;
                    int ll = (int)strlen(lab);
                    if (ll > 3) ll = 3;
                    uint8_t b[9];
                    b[0] = (uint8_t)type;
                    b[1] = (uint8_t)val; b[2] = (uint8_t)(val >> 8); b[3] = (uint8_t)(val >> 16); b[4] = (uint8_t)(val >> 24);
                    b[5] = (uint8_t)ll;
                    memcpy(b + 6, lab, ll);
                    memcpy(s_cap_last, b, 6 + ll);
                    s_cap_len = (uint8_t)(6 + ll);
                    notify(s_cap_handle, b, 6 + ll);
                }
            }
            n = 0;
        } else if (n < (int)sizeof(line) - 1) {
            line[n++] = (char)ch;
        }
    }
}

static void p4_link_start(void)
{
    uart_config_t uc = { .baud_rate = 921600, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                         .stop_bits = UART_STOP_BITS_1, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(UART_NUM_0, 1024, 2048, 0, NULL, 0);
    uart_param_config(UART_NUM_0, &uc);
    uart_set_pin(UART_NUM_0, GPIO_NUM_20, GPIO_NUM_19, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);   // TXD0 -> P4 GPIO19, RXD0 <- P4 GPIO20
    xTaskCreate(p4_rx_task, "p4_rx", 4096, NULL, 4, NULL);
}

void app_main(void)
{
    gpio_config_t o = { .pin_bit_mask = 1ULL << PIN_LED, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&o);
    gpio_set_level(PIN_LED, 1);
    esp_err_t e = nvs_flash_init();                               // the BLE controller keeps its calibration data in NVS
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    p4_link_start();
    ble_start();
    for (int tick = 0;; tick++) {                                 // 50 ms ticks
        if (tick % 60 == 0) {                                     // every 3 s: BLE status for the P4 log (the C2 has no console)
            char st[64];
            snprintf(st, sizeof(st), "$BLE init=%d sync=%d adv=%d conn=%d\n", s_ble_init, s_ble_sync, s_ble_adv, s_ble_conn);
            p4_send(st);
        }
        gpio_set_level(PIN_LED, s_ble_conn ? 1 : (tick / 5) & 1);   // blink = advertising, steady = connected
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
