// Pin map of the Caliper board. Select the board revision with BOARD_V07 (1 = V07, 0 = V06).
// Source: KiCad netlists Caliper_M1_V0.6.net / Caliper_M1_V0.7.net (pin -> net), see NOTES.md.
#pragma once
#include "driver/gpio.h"

#define BOARD_V07 1

// Product identity (About screen, Bluetooth name). The BLE name is built into the ESP8684 firmware (c2_blink/main/blink.c DEV_NAME): keep both in sync.
#define PRODUCT_NAME      "Linea mesure"
#define PRODUCT_RANGE_MM  150                 // 150, 200, ... depending on the model
#ifdef FW_VERSION_STR
#define FW_VERSION        FW_VERSION_STR        // from PROJECT_VER in the top CMakeLists.txt
#else
#define FW_VERSION        "0.0.0"
#endif
#if BOARD_V07
#define HW_VERSION        "V07"
#else
#define HW_VERSION        "V06"
#endif

#if BOARD_V07
// ---- V07 ----
#define PIN_LCD_ENABLE GPIO_NUM_11   // VCI_EN, active high
#define PIN_LCD_RESET  GPIO_NUM_10   // RESET_SCREEN, active low
#define PIN_TE         GPIO_NUM_9    // TE (FMARK)
#define PIN_LED        GPIO_NUM_7    // P4 activity LED
#define PIN_TP_SDA     GPIO_NUM_14   // I2C_SDA (external 10k pull-up)
#define PIN_TP_SCL     GPIO_NUM_13   // I2C_SCL (external 10k pull-up)
#define PIN_TP_RST     GPIO_NUM_12   // TP_RST, active low
#define PIN_TP_INT     GPIO_NUM_16   // TP_INT, active low
#define PIN_C2_RX      GPIO_NUM_8    // net TX_ESP8684 (C2 TXD0 -> P4)
#define PIN_C2_TX      GPIO_NUM_54   // net RX_ESP8684 (P4 -> C2 RXD0)
#define PIN_C2_EN      GPIO_NUM_44   // EN_ESP8684 (C2 CHIP_EN, external 10k pull-up)
#define PIN_C2_BOOT    GPIO_NUM_50   // BOOT_ESP8684 (C2 GPIO9, external 10k pull-up)
#define PIN_ENC_A      GPIO_NUM_39   // AS5311 A
#define PIN_ENC_B      GPIO_NUM_40   // AS5311 B (Index = GPIO42, unused)
#define BOARD_HAS_CHRG 1             // charger STAT (BQ25170) wired to the P4, open drain, external 10k pull-up to 3V3, low = charging
#define PIN_CHRG       GPIO_NUM_6
// MIPI D-PHY: VDD_MIPI_DPHY (pin 41) and VDDO_3 (pin 73, the LDO_VO3 output) are tied to the +2V5 net: the firmware must turn LDO 3 on at 2.5 V.
#define BOARD_DPHY_LDO 1
#else
// ---- V06 ----
#define PIN_LCD_ENABLE GPIO_NUM_15
#define PIN_LCD_RESET  GPIO_NUM_14
#define PIN_TE         GPIO_NUM_13
#define PIN_LED        GPIO_NUM_21
#define PIN_TP_SDA     GPIO_NUM_7
#define PIN_TP_SCL     GPIO_NUM_5
#define PIN_TP_RST     GPIO_NUM_3
#define PIN_TP_INT     GPIO_NUM_12
#define PIN_C2_RX      GPIO_NUM_19
#define PIN_C2_TX      GPIO_NUM_20
#define PIN_C2_EN      GPIO_NUM_32
#define PIN_C2_BOOT    GPIO_NUM_28
#define PIN_ENC_A      GPIO_NUM_33
#define PIN_ENC_B      GPIO_NUM_37   // GPIO37/38 are UART0's default pins: the console must stay disabled
#define BOARD_HAS_CHRG 0
#define PIN_CHRG       GPIO_NUM_NC
#define BOARD_DPHY_LDO 0             // V06: VDD_MIPI_DPHY is on +3.3V
#endif

// Unchanged between V06 and V07
#define PIN_BAT_ADC    GPIO_NUM_23   // battery through a 2x200k divider
#define PIN_BUZZ       GPIO_NUM_43   // passive buzzer: GPIO -> 1k -> 2N7002 gate
#define PIN_PWR_OFF    GPIO_NUM_17   // power latch: high = stay on, low = power off
#define PIN_PWR_ON     GPIO_NUM_18   // power button (high while pressed, board pull-down)
#define PIN_MAIN_SW    GPIO_NUM_0    // main switch (no external pull-up, pressed = 0)
