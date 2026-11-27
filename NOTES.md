# Project notes (V07 bring-up in progress, last update 2026-11-27) — read this first in a new session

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

## How the display is driven (main/main.c) — hard-won, do not redo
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

## Power circuit (read from the schematic) — KNOWN FLAWS, fix on the next PCB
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

## ESP8684 firmware (c2_blink/, ESP-IDF project, target esp32c2)
Open Wi-Fi AP "Caliper-C2" (channel 6, no password) + web page http://192.168.4.1/ (Buzzer, Eteindre) + BLE "Caliper-C2" (NimBLE, connectable).
UART0 to the P4 (C2 TX GPIO20 -> P4 GPIO19, C2 RX GPIO19 <- P4 GPIO20), console and logs off. Lines C2 -> P4: `$BUZZ`, `$OFF`, `$CONN`,
`$DISC`, `$BLE init=.. sync=.. addr=.. adv=..` (status every 3 s; adv=0 means advertising started). P4 -> C2: `$IN ...` is no longer sent.
Its LED (GPIO18): 2 Hz blink = AP up, steady with a client, off briefly on a web press.
BLE advertising reported OK by the C2, but "Caliper-C2" was NOT seen from the phone/PC scanner when tested: unresolved.
**Reflash the C2**: `powershell c2_blink\build.ps1` (merged image: bootloader+partition table+app, flashed at 0x0; do NOT flash
build\c2_blink.bin alone, it is the app only) copies main/c2_blink.bin; then set `C2_PROBE 1`, build/flash the P4, wait for the log line
"c2: flashed and verified", set `C2_PROBE 0`, build/flash the P4 again. LVGL is paused while flashing (`g_lvgl_pause`), otherwise the P4 panicked.
After editing blink.c keep escapes like "\n" in C strings intact (a past tool mangled them into real newlines).

## UI state
Caliper gauge (dark -> light gradient by position, round caps, filled over +/-150 mm), real battery icon, 4-way swipe to
placeholder menus. Neon Pulse (ChatGPT-generated theme) was tried and abandoned. `UI_CALIPER` / `UI_MIRE`, `USE_LVGL` in main.c.

## Next ideas
Test the AS5311 with a real magnetic ruler (direction, scale, noise); calibrate `BAT_CAL`; fix the power path and the charger indication
(see above, new PCB); BLE visibility; decide what the web page should show (position, battery); real menus; 60 fps (frame write ~24 ms).
