# Project notes (V07 bring-up in progress, last update 2026-11-27) â€” read this first in a new session

ESP32-P4 (rev < v3.0), ESP-IDF 5.5.5, LVGL 9.5. Round 466x466 AMOLED (CH13613 / TT151AMC82C, 1 DSI lane @ 250 Mbps,
do not raise it), CST9217 touch. Digital-caliper UI: round gauge, +/-150 mm = one full turn. A second chip, an ESP8684
(ESP32-C2 family, "the C2"), gives Wi-Fi/BLE and is flashed *by the P4* (no USB of its own).

## Build / flash (Windows)
Env: IDF_PATH=C:\esp\v5.5.5\esp-idf, IDF_TOOLS_PATH=C:\Espressif, IDF_PYTHON_ENV_PATH=C:\Espressif\tools\python\v5.5.5\venv, then
`cmd /d /c "call C:\esp\v5.5.5\esp-idf\export.bat && idf.py -DCCACHE_ENABLE=0 build -- -j2 && python scripts\flash_via_1200.py --project-dir . --app-port COM39 --rom-port COM38"`.
COM ports change per machine: check Device Manager (app CDC port + ROM port). Delete `sdkconfig` after editing `sdkconfig.defaults`.
The 1200-bps CDC trick reboots into the ROM loader: never break it. Logs: USB CDC (app port), `cdc_log()`.
- On the 2nd PC, `export.bat` first failed (missing espidf.constraints.v5.5.txt): fixed by running `install.bat esp32p4` once.
- The Windows toolchain randomly dies with "internal compiler error ... try_forward_edges": use `-DCCACHE_ENABLE=0 ... -- -j2` and just
  rerun, the build resumes.
- If a COM port "cannot be configured / device not functioning" after a reflash: unplug/replug the USB cable.

## How the display is driven (main/main.c) â€” hard-won, do not redo
- IDF DPI video path stalls after 1 frame: not used. Pixels go by DCS RAMW 0x2C / RAMWC 0x3C in HS (`dcs_lw_tx = 0`).
- Panel needs SWIRE 0x6C=0xA5 and brightness 0x51=0xFF, else black. Windows must be even-aligned, COL_OFFSET 6.
- The IDF DBI driver enables command ACK: a bus turn-around after EVERY packet was the real speed limit (~7 MB/s).
  `cmd_mode_cfg.ack_rqst_en = 0` + own writer `dsi_pixels()` (payload first, header last; whole payload must fit the host FIFO)
  + RGB565 (COLMOD 0x3A=0x05): a full frame now takes ~24 ms.
- Swipe navigation = compositor in PSRAM (`nav_*`): the current screen is mirrored into `s_shadow` by the flush callback, menus
  are rendered once into PSRAM images, and each animation frame is streamed straight to the panel (parallax, spring on release,
  TE-synchronised). LVGL is not running during a drag. 32 MB PSRAM, ~30 MB free.
- LVGL memory pool is 64 KB (CONFIG_LV_MEM_SIZE_KILOBYTES): a big UI needs ~160 KB or it hangs at boot.
- Value font: main/value_font.ttf = Orbitron (static instance, weight 600), rendered with tiny_ttf at 68 px.

## Display glitches: it was hardware (important lesson)
Heavy screen glitches / "DSI timeout x438" + frozen log + dead touch appeared after rework. The ORIGINAL committed firmware showed the same
on this board, so not a software bug. Causes found: bad USB-C ground (fixed with a wire/soldering), weak 3V3 supply noise.
It was much better after adding ~50 uF on the 3V3 output (U9) + 10 uF on VBUS; it is still worse on USB 5 V than on battery.
Suspects left: buck-boost U9 MODE pin tied low through R19 (power-save mode, try forced PWM), output cap only 10 uF originally,
very poor ground plane, DSI traces with 2 vias each. Next PCB: 4 layers, solid ground plane, 100 ohm DSI pair matched inside the pair
(inter-lane matching is loose at 250 Mbps), no/symmetric vias, bigger and more local decoupling.

## Power circuit (read from the schematic) â€” KNOWN FLAWS, fix on the next PCB
- Latch: SW3 (battery side) -> Q9 pulls the gate of PMOS Q12 low; Q10 driven by PWR_OFF (GPIO17) HIGH also pulls it low = HOLD ON.
  GPIO17 low = power off (battery only). PWR_ON (GPIO18) = divider 100k/330k of the SW3 node, HIGH while the button is pressed.
- The USB-C VBUS pins and the drain of Q12 are the SAME net (VUSB), which also feeds the charger input and the buck-boost (U9).
  So on USB, 5 V flows back into +BATT through Q12's body diode (~4.4 V) or through Q12 itself when held on (~4.9 V; the P4 then
  reads 4.86 V on BAT_ADC). **A LiPo must not be left connected while on USB** (overcharge, charger U7 bypassed). Needs a real
  power path (USB diode/ideal diode + back-to-back PMOS).
- GPIO18 can see ~3.7 V (above the 3.6 V limit) if the button is pressed while +BATT is ~4.9 V (USB): add a clamp / change the divider.
- Charger U7: STAT (net CHRG) only drives LED D1, not wired to the P4 (and it sits at +BATT level: needs a level shifter).
  No way today to know "charging" nor a correct % while charging. Next PCB: add a fuel gauge (MAX17048 or BQ27441, I2C) and wire STAT.
- U9 (buck-boost, 0.47 uH, FB 511k/91k ~ 3.31 V): measured 3.1 V on the bench (overload suspected, measure the board current).

## Board versions: V06 -> V07 (port started 2026-11-26)
The code above was written and tested on the **V06** board; git tag `v06-final` = last commit for V06. The V07 board has different routing
(pins moved), so the port is: take the V07 netlist, diff it against the V06 pin map below, and update only the pin `#define`s.
V06 pin map as used by the code (P4 GPIO): LCD RESET 14 (main.c `PIN_LCD_RESET`), VCI_EN 15 (`PIN_LCD_ENABLE`), TE 13 (`PIN_TE`);
touch SDA 7 / SCL 5 / RST 3 / INT 12 (`PIN_TP_*`); heartbeat LED 21 (`PIN_LED`); battery ADC 23 (`PIN_BAT_ADC`);
C2: UART P4 RX 19 / TX 20, EN 32, BOOT 28 (c2.c `PIN_C2_*`); buzzer 43, PWR_OFF 17, main switch 0, PWR_ON 18 (c2.c `PIN_BUZZ`,
`PIN_PWR_OFF`, `PIN_MAIN_SW`, `PIN_PWR_ON`); AS5311 A 33 / B 37 (encoder.c `PIN_ENC_*`), Index 38 unused.
Wired in the V06 schematic but not used by the firmware: SPI to the C2 (MOSI, MISO, CLK, CS, DataReady, Handshake), USB1P1 pins.
Things that depend on the pin choice: GPIO37/38 are UART0's default pins (console is disabled for that, `sdkconfig.defaults`: re-check
if the encoder moves); GPIO0 has no external pull-up; the C2 pins (EN/BOOT/UART) must stay consistent with the c2_blink firmware (its UART0 is GPIO20/19 on the C2).

### V07 port: what changed (from the netlists, Caliper_M1_V0.6.net vs V0.7.net) and what the code does about it
Pins are now in **main/board.h** (`BOARD_V07 1` = V07, 0 = V06); main.c, c2.c and encoder.c include it. V07 P4 pins:
LCD VCI_EN 11, RESET 10, TE 9; touch SDA 14 / SCL 13 / RST 12 / INT 16; heartbeat LED 7; C2 UART P4 RX 8 / TX 54, EN 44, BOOT 50;
AS5311 A 39 / B 40 (Index 42, unused); CHRG (charger STAT) 6. Unchanged: BAT_ADC 23, buzzer 43, PWR_OFF 17, PWR_ON 18, main switch 0.
SPI to the C2 (unused): MOSI 48, MISO 46, CLK 28, CS 52, DataReady 30, Handshake 31 (swapped vs V06).
- **MIPI D-PHY power changed (critical):** VDD_MIPI_DPHY (pin 41) and VDDO_3 (pin 73 = LDO_VO3 output) are on the new net +2V5. In V06 pin 41 was
  on +3.3V. The firmware now calls `esp_ldo_acquire_channel(chan 3, 2500 mV)` before `esp_lcd_new_dsi_bus` (`BOARD_DPHY_LDO`, logged as
  "lcd: MIPI D-PHY LDO3 2.5 V -> ESP_OK"). Without it the screen would stay black on V07. NOT yet tested on the V07 board.
- **Charger STAT now on GPIO6** (open drain, 10k pull-up to 3V3, LED D1 moved to 3V3): low = charging; the battery icon shows the bolt (`BOARD_HAS_CHRG`).
  Percentage while charging is still not reliable (voltage-based); a fuel gauge would fix that.
- Pull-ups added on the PCB: C2 GPIO8 (R51), BOOT_ESP8684 (R55), EN_ESP8684 (R56), SPI_CS (R57), all 10k to 3V3. The C2 pins themselves are the same,
  so the c2_blink firmware needs no change, but the V07 C2 flash is blank: set `C2_PROBE 1` once to flash it (see below).
- New 3V7 rail (U11, TPS63802 from VUSB) feeds the display LED+ (U13 pin 2); more decoupling (22 uF x5 on 3V3, 3V7, VUSB).
- Power path is UNCHANGED: VUSB is still the USB-C VBUS net and the drain of Q12, so the USB -> battery back-feed flaw above is still there.
- GPIO37/38 are no longer used by the encoder; the UART console stays disabled (logs are on the USB CDC).
- First flash of a blank V07 board: the P4 shows up as the ROM bootloader (new COM port): `idf.py -p COMx flash`, not `flash_via_1200.py`.

### V07 bring-up log (what works now, what we learned)
**State on V07 (2026-11-27): the normal firmware (`BRINGUP 0`, current setting) runs on the V07 with a display connected**: LDO3 2.5 V for the MIPI D-PHY, supplies
checked with a multimeter, blue-screen test passed, TE 12 edges (60 Hz), touch CST9217 found at 0x5A on SDA 14 / SCL 13, LVGL UI drawn. PSRAM self-test (bring-up mode) PASS: 31 MB x4
passes, 0 errors, ~63 MB/s write / ~57 MB/s read (HEX 200 MHz). The display module (TT151AMC82C spec, in Downloads) takes VBAT 3.4 V+ (3V7 rail), VDD 2.7-3.6 V, VDDIO 1.65-3.6 V; the
board feeds VDD/VDDIO from 3.3 V. Without a panel connected the DSI lane hangs waiting for the bus turn-around (FIFO never drains, a frame takes ~66 s): not a fault.
Charger status: STAT (BQ25170) is on GPIO6 (`BOARD_HAS_CHRG`), low = charging, filtered over 5 samples of 200 ms, bolt on the battery icon + a log line
"battery: charger STAT low -> charging". **Not tested with a real battery, and probably not useful on this board:** with USB plugged `+BATT` is forced to ~4.4-4.9 V by the
shared VUSB net (Q12 body diode, or Q12 itself when the latch is held), above the charger's 4.2 V regulation, so it will likely never charge and the LiPo can be overcharged. Do not
connect a LiPo and USB together until the power path is fixed. Safe functional test of the icon: USB only, briefly pull the CHRG net (cathode of D1) to GND, the bolt must appear.
**Bring-up mode** (`BRINGUP 1` in main.c): P4 LED (GPIO7) blinks 2 Hz, a log line per second on the USB CDC, and one buzzer sound per
switch on each press (main switch GPIO0 = two short beeps, power switch GPIO18 = rising 3-note chirp, `bringup_buttons_task` in c2.c). No display, no power
latch, no encoder, no periodic buzzer. The normal firmware (`BRINGUP 0`: LDO3 for the MIPI D-PHY, display, UI, latch, encoder) is NOT tested on V07 yet.
Flags: `BRINGUP_BUZZER` (tune every 4 s), `BRINGUP_C2 1` = flash the ESP8684 once at boot then set back to 0.
ESP8684 (V07 chip, MAC C0:5D:89:3F:70:90): Wi-Fi only now (`C2_BLE 0`): open AP "Caliper-C2", its LED (GPIO18) blinks 2 Hz, steady while a client
is connected. BLE advertising reported OK by the chip but was never seen from a phone/PC: off for now.
**First flash of a blank V07:** the board has no BOOT/RESET buttons, only test points TP4 (BOOT = GPIO35) and TP1 (RESET = CHIP_PU), TP2/TP3 = GND.
Short TP4 to GND, touch TP1 to GND, keep TP4 grounded, `idf.py -p COMx flash` (the ROM port only exists while strapped), remove TP4. After that the
1200-bps trick works: `python scripts\flash_via_1200.py --project-dir . --app-port COM39 --rom-port COM41` (this PC), no strap needed. Chip = ESP32-P4 v1.3.
**The "board does not boot from flash" problem was a bad solder joint on the EN_DCDC path (P4 pin 79 -> U5 EN)**, fixed by resoldering. Symptoms: ROM
download mode worked (EN_DCDC is 0 there, the external VDD_HP buck is not needed) but the firmware never started (no LED, no USB, VDDO_PSRAM read ~1 V = average of a
reset loop). Lessons: ROM mode working says nothing about the VDD_HP buck; measure VDD_HP (~1.1 V) in the RUNNING state. Espressif guideline facts: VDDO_PSRAM = 1.9 V set by
software (default 0), VDD_FLASH 3.3 V default, VDDO_3/4 default 0, VDD_MIPI_DPHY 2.25-2.75 V (internal regulator recommended), strapping: GPIO35=1 SPI boot,
GPIO35=0 + GPIO36=1 download (GPIO37/38 any value), EN_DCDC = 0 in download mode / no firmware, 1 Mohm pull-down on USB DP recommended for chip v1.x.
**To fix in KiCad for the next PCB:** U5 (VDD_HP buck) lost its feedback divider in V07 (R26/R27/C54 were reused for the 3V7 rail): the V06 had 499k + 499k + 22 pF on
FB_DCDC; the guideline says they must be populated (for chip v3.0+; v1.3 worked with them on V06). Give them new references. Measured on the bench: VDD_HP 1.115 V, FB_DCDC ~0.2-0.3 V.
Logging helpers used during bring-up are in the session scratchpad only (netlist diff scripts); the netlists are Downloads/Caliper_M1_V0.6.net / V0.7.net.

## Hardware facts / pins (V06)
LCD: RESET=14, VCI_EN=15, TE=13. Touch: SDA=7 SCL=5 RST=3 INT=12 (poll every 30 ms). P4 LED (heartbeat, 2 Hz) = GPIO21.
Buzzer: PASSIVE, GPIO43 -> 1k -> 2N7002 gate, buzzer between 3V3 and drain: notes are LEDC PWM (square wave), a steady level is silent.
Main switch GPIO0 (internal pull-up, pressed = 0). Power-on switch GPIO18 (pressed = 1, board has its own pull-down, no internal pull).
PWR_OFF GPIO17 (latch, see above). Battery 1S LiPo: BAT_ADC=GPIO23 via 2x200k divider (`BAT_CAL` to calibrate with a multimeter on +BATT).
AS5311 (magnetic linear encoder, quadrature): A=GPIO33, B=GPIO37, Index=GPIO38 (unused). UART0 console is DISABLED
(`CONFIG_ESP_CONSOLE_NONE`) because its default pins GPIO37/38 are the encoder B/Index lines.
ESP8684: UART RX=19 TX=20 (P4 side UART1), EN=32, BOOT=28 (GPIO9). GPIO8 has a 10k pull-up to 3V3 (needed for download mode).
Its LED_ACT is GPIO18 (on the C2). 4 MB flash, MAC C0:5D:89:3F:70:8C, 40 MHz crystal.

## Firmware behaviour (main/main.c, main/c2.c, main/encoder.c)
- Boot: heartbeat task, `power_boot()` takes the latch at once (GPIO17 high) and plays the rising "power on" tune, `encoder_init()`,
  USB CDC, C2 task (`c2_run`: BOOT high + EN pulse, starts `c2_link_task` and `c2_inputs_task`), then LCD/LVGL.
- Power switch (GPIO18): held 3 s (after the press that switched the board on has been released) = falling "power off" tune and
  GPIO17 low (on USB the board stays alive, GPIO17 goes back high after 2 s). Short press = mm <-> inch (`g_unit_inch`, label "mm"/"in",
  inches with 3 decimals), short beep.
- Main switch (GPIO0): press = zero the measurement (`encoder_zero()`) + two short beeps.
- AS5311 decoded by PCNT (x4, glitch filter 100 ns, accum_count). `ENC_COUNTS_PER_MM` 2048 (2 mm pole pair, 4096 edges), `ENC_DIR` = -1 (opening the caliper gives a positive reading; +1 gave negative).
  NOT yet tested with a real magnetic ruler: check direction and scale. `CALIPER_DEMO` 0 = real reading, 1 = fake sweep. `ENC_ENABLE`.
- Battery icon is real now (`BAT_SIM 0`): % from a LiPo voltage curve, 5 steps of 20 %. Only valid on battery (USB reads ~4.9 V).
- Web button "Eteindre" (C2 page) = same as the 3 s power-off. Web button "Buzzer" and BLE connect play Ode to Joy; BLE disconnect = falling arpeggio.
- Compile-time switches: `C2_PROBE` (main.c; 1 = flash c2_blink.bin to the C2 at boot, then set back to 0), `C2_ENABLE`
  (c2.c; 0 holds the C2 in reset, no radio), `POWER_PINS` (c2.c; 0 = never touch GPIO17/18), `ENC_ENABLE`, `CALIPER_DEMO`, `BAT_SIM`.
- `reset reason: N` is logged at boot (1 power-on, 4 panic, 5/6/7 watchdog, 9 brownout).

## ESP8684 firmware (c2_blink/, ESP-IDF project, target esp32c2): Bluetooth LE bridge
BLE only now (the Wi-Fi AP + web page version is in git history, before the commit "BLE service"). NimBLE peripheral "Caliper" with a custom GATT service
(Measure notify/read, Command write) + the standard Battery service. Full protocol: **docs/BLE_PROTOCOL.md** (the phone app repo `caliper-app` uses it).
UART0 to the P4 (C2 TX GPIO20 -> P4 GPIO19, C2 RX GPIO19 <- P4 GPIO20): P4 -> C2 `$M <mm100> <inch> <battery> <charging>` (c2_stream_task, c2.c),
C2 -> P4 `$CMD <opcode>` (1 zero, 2 mm/inch, 3 beep), `$CONN`, `$DISC`, `$BLE init sync adv conn` (status every 3 s). LED GPIO18: 2 Hz = advertising, steady = connected.
Verified from the PC with `bleak` (scan, connect, notifications, battery read, command write; P4 log shows `$CONN`, `$CMD 3`, `$DISC`). RSSI only -70..-78 dBm at desk distance: check the antenna (AE1, L3).
Earlier "BLE invisible" problem: gone since Wi-Fi was removed from the C2 firmware (probable Wi-Fi/BLE coexistence issue, not proven).
`tools/caliper_ble.html` = Web Bluetooth test page.
**Reflash the C2**: `powershell c2_blinkuild.ps1` (merged image: bootloader+partition table+app, flashed at 0x0; do NOT flash
build\c2_blink.bin alone, it is the app only) copies main/c2_blink.bin; then set `C2_PROBE 1` (main.c), build/flash the P4, wait for the log line
"c2: flashed and verified", set `C2_PROBE 0`, build/flash the P4 again. LVGL is paused while flashing (`g_lvgl_pause`), otherwise the P4 panicked.
After editing C strings keep escapes like "
" intact (a past tool mangled them into real newlines).

## UI state (watch-style, all in main/)
Home = caliper gauge (full grey ring now, `CALIPER_MAX_MM` 150, real AS5311 reading, `ENC_COUNTS_PER_MM` 468.58 calibrated, `ENC_DIR` -1, unit toggle mm/in).
Swipe navigation (main.c `nav_*`, pre-rendered PSRAM images, TE-synced, spring): swipe LEFT = apps (curved snapping list, watch_ui.c), swipe RIGHT = widgets (clock,
activity rings, decorative), swipe UP = control centre (Wi-Fi decorative, Sound mute, units, Zero), swipe DOWN = notifications (decorative). Inside a menu the way back is a longer,
clearly straight swipe (40 px, 2:1). LVGL heap 128 KB (`CONFIG_LV_MEM_SIZE_KILOBYTES`), touch scroll limit 28 px / throw 35. Backgrounds: pre-dithered gradient images
(`ui_bg_dithered`, a plain 16-bit gradient shows steps); the apps list and Qualite are plain black like the home screen.
Apps (watch_ui.c `k_apps`): **Qualite** (app_qc.c, teal): 0 clean zero prompt (animated, reusable `ui_zero_prompt_*` in ui_zero.c), 1 reference piece, 2 exact value (slide the caliper, 1 mm = 0.01 mm),
3 tolerance (same), 4 control ring (green band = in tolerance, marker glides, sounds); the main button is taken over via `g_main_button_hook` (c2.c), the round home button goes to the gauge
(`nav_app_home`). Other apps (Musique, Photos, Meteo, Sante, Carte, Messages, Reglages) only play a note. New app = a screen in its own file + an `open` entry in `k_apps`.
Neon Pulse (ChatGPT-generated theme) was tried and abandoned. `UI_CALIPER` / `UI_MIRE`, `USE_LVGL` in main.c.

## Guided measurement (BLE protocol v2, app_guided.c)
Phone commands 0x10/0x11/0x12 -> C2 `$CMDX <hex>` -> `guided_command()` (queue) -> an LVGL timer runs the screen (blue, `ui_zero_prompt` then `ui_motion`); the main button is taken over
(`g_main_button_hook`), captures go back as `$CAP <type> <mm100> <label>` -> Capture characteristic (UUID ...0004) notify. The round cross button cancels (type 2). Disconnect ends the session.
Flashed and command path verified from a PC (bleak, scratchpad guided_test.py); the capture notifications need a real main-button press. Entraxe app (app_entraxe.c, orange) and `ui_motion.c`
(two arcs that breathe and turn with the caliper while a value is adjusted) are in too; `ui_icons.c` only holds the Entraxe list icon.

## Apps, navigation and effects added after the guided measurement
Apps (watch_ui.c `k_apps`): Qualite (teal), Usinage (indigo, app_usi.c: target + tolerance, "A ENLEVER" amber / OK green / "TROP ENLEVE" red, Exterieur / Interieur),
Entraxe (orange), Vis (purple, app_vis.c: Vis / Taraudage x Metrique / Pouces, ISO + UNC/UNF tables, tapped hole compares the minor diameter D - 1.0825 p),
Bord (pink, app_bord.c: hole centre to edge = material + d/2), Calcul (green, app_calc.c: /2 /3 /4, - mes, + mes, Trace = set the jaws on the result).
Shared UI: `ui_home.c` curved home band hugging the bottom edge (rounded ends, no pressed effect, can be "selected" with a white rim: result screens select it after 1.5 s and the main
button then goes home), `ui_pick.c` choose with the caliper (nothing highlighted at first, first 2.5 mm move highlights choice 1, further moves go on, main button confirms; the apps list
scrolls the same way, 2.5 mm per app, `CAL_STEP`), `ui_motion.c` arcs while adjusting, `ui_zero.c` zero prompt, `ui_icons.c` list icons.
Screens: swipe down = Connexion (Bluetooth state, product name, battery), swipe right = A propos (board.h: PRODUCT_NAME, PRODUCT_RANGE_MM, FW_VERSION, HW_VERSION).
BLE name is "Linea mesure 150" (blink.c DEV_NAME, keep in sync with board.h; reflash the C2 with the C2_PROBE 1 flow after changing it).
Sleep (sleep.c): screen off (brightness 0) after 30 s without activity (move > 0.1 mm, touch, button, phone command), woken by any of them (second button wakes without toggling the units),
power off after 5 min with a beep; never when plugged in (charger STAT, USB enumerated, or cell voltage above 4.3 V because the USB supply back-feeds the cell on this board).
Connection effect (wave_fx.c, main.c `wave_play`): one soft blue wave drawn live behind the interface (UI copy `s_shadow` composited under the wave), rendered on the other core, ~28 fps;
a short contracting version on disconnect; the connect sound is a low rising swell then one note (c2.c `s_snd_conn`). The LVGL task plays it (`g_wave_req`), never inside a timer callback.
Calibration: ENC_COUNTS_PER_MM 506.8 (22.00 and 7.90 mm bearings read 24.00 and 8.75 at 468.58); a ~0.2 mm constant offset may remain (zero with fully closed jaws).
Known: after a flash the USB port sometimes does not come back (replug); the C2 flash flow is C2_PROBE 1 in main.c, flash, wait "flashed and verified", C2_PROBE 0, flash.

## Firmware update over Bluetooth (OTA, BLE protocol v3, ota.c)
Partitions: nvs, otadata, phy_init, ota_0, ota_1 (3 MB each, 8 MB flash); rollback enabled (a new image confirms itself 8 s after boot). First install with this table = full USB flash.
Bytes path: phone -> C2 (OTA Control 7f3b0005 / OTA Data 7f3b0006) -> UART 921600 "$OTAC / $OTAD <hex><crc16>" -> c2_link_task -> ota_feed() queue -> ota_task (esp_ota_*). Answers "$OTAN".
The serial link corrupts about 1 line in 1000 at 921600: every OTA line carries a CRC-16, damaged / truncated lines are dropped and recovered by the NAK mechanism; `CONFIG_UART_ISR_IN_IRAM=y`.
Version: PROJECT_VER in the top CMakeLists.txt (-> FW_VERSION in board.h, About screen, Device Information 0x2A26 via "$VER"). Update file = build/esp32p4_mipi_test.bin.
Tested from a PC with bleak (scratchpad ota_test.py): normal update, abort, truncated image (code 6), link cut, deliberately crashing image (rolled back to the previous version). ~7 KB/s, 3.6 min.
The C2 is NOT updated by this (still flashed by the P4 with the C2_PROBE 1 flow).

## First start flow and Mode usine (setup.c)
About screen (swipe right) has a red "Mode usine" button: 5 s countdown (touch or main button cancels), then the NVS flag "setup" (namespace "linea") is erased and the caliper switches off
(on USB it restarts instead). A start without the flag (also a brand new board) runs: 1. LINEA logo (ruler line growing, one note per letter, the blue wave behind it, "MESURE 150"),
2. language list (curved list like the apps, flag + name, caliper 2.5 mm per language + main button, or touch; 22 languages (the best known first), only French works, the others say "Bientot disponible"),
3. QR code (real APK link https://github.com/LucasTravail/caliper-app/raw/apk/linea-measure.apk, `k_url` in setup.c) and "Commencer" (or main button). The language is stored in NVS ("lang", `g_language`).
Do not use lv_obj clip_corner / group opacity on many small objects here: the LVGL heap is 128 KB and an off-screen buffer allocation failure panicked the board (flags are plain rectangles).
Tested by simulating the main button and the factory button over Bluetooth with a temporary hook (removed). The animation itself has not been seen by Claude: only the log and the stability.

## Freeze after the zero in a guided measurement: LVGL heap exhausted by the digit fonts (fixed in 1.2.1)
Each `lv_tiny_ttf` font keeps its own cache of rendered glyphs in the LVGL heap: about 23 KB once every digit has been shown. Every app had its own copy (7 fonts), and the heap was 128 KB with
32 % used at idle, so real readings (all the digits appear while the caliper moves) ended in an allocation failure, where LVGL loops for ever (LV_ASSERT) = a frozen caliper that had to be switched off.
Fixes: one shared 60 px font (`ui_big_font()` in ui_font.c), LVGL heap 192 KB (21 % used at idle, 177 KB of internal RAM left), the LVGL task is registered with the task watchdog (8 s, panic = reboot:
`CONFIG_ESP_TASK_WDT_PANIC=y`, it was only printing before). The periodic "perf:" log line now shows the LVGL heap use and the internal RAM left: watch it when adding screens.
The first-start logo now starts from `nav_init()` (setup_boot_hook) so the home screen is never drawn first.

Zero prompt (ui_zero.c): an explanatory diagram, not a drawing of the caliper (a redrawn caliper was tried and dropped): a graduated rail, a solid stop on the left, a block that glides to the stop with
a trail of fine chevrons, a flash and a spreading ring at the contact (the zero), then it fades out and comes back from the right. Every app that asks for a zero uses it. Startup logo (setup.c): the
three-bar LINEA mark (middle bar shorter on the left, from the packaging artwork) slides in, then the wide-tracked "LINEA" wordmark and "MESURE 150".

## Next ideas
Phone app (Flutter, repo `caliper-app`): test the guided measurement on a real phone;
Test the AS5311 with a real magnetic ruler (direction, scale, noise); calibrate `BAT_CAL`; fix the power path and the charger indication
(see above, new PCB); BLE visibility; decide what the web page should show (position, battery); real menus; 60 fps (frame write ~24 ms).
