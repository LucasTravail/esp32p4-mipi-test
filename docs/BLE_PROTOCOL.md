# Caliper BLE protocol (v3)  -- v2: guided measurement (commands 0x10/0x11/0x12 + Capture). v3: firmware update over Bluetooth (OTA Control / OTA Data) + Device Information. v1 and v2 clients keep working

The caliper (ESP32-P4) talks to the phone through its ESP8684 radio (NimBLE peripheral). Firmware: `c2_blink/main/blink.c` (BLE side),
`main/c2.c` (P4 side). The phone app lives in its own repository (`caliper-app`).

Device name: **Linea mesure 150** (product name + range, 150 / 200 ... by model; was "Caliper" in v1; filter on the service UUID, not on the name) (advertised, connectable). The scan response also carries the 128-bit service UUID, filter on it.
No pairing / bonding, no encryption (v1). One connection at a time. Default ATT MTU 23: every payload below is <= 20 bytes.

## Caliper service `7f3b0001-9c2e-4a52-8f1e-5b1c0a7d11e0`

| Characteristic | UUID | Properties | Payload |
|---|---|---|---|
| Measure | `7f3b0002-9c2e-4a52-8f1e-5b1c0a7d11e0` | read, notify | 8 bytes, little-endian (below) |
| Command | `7f3b0003-9c2e-4a52-8f1e-5b1c0a7d11e0` | write, write without response | byte 0 = opcode, up to 20 bytes |
| Capture (v2) | `7f3b0004-9c2e-4a52-8f1e-5b1c0a7d11e0` | read, notify | 6..9 bytes, little-endian (below) |
| OTA Control (v3) | `7f3b0005-9c2e-4a52-8f1e-5b1c0a7d11e0` | write, notify | firmware update commands and answers (below) |
| OTA Data (v3) | `7f3b0006-9c2e-4a52-8f1e-5b1c0a7d11e0` | write without response (write also accepted) | firmware image packets (below) |

### Measure (8 bytes, little-endian)

| Bytes | Type | Meaning |
|---|---|---|
| 0..3 | int32 | position in **1/100 mm** since the last zero (opening the caliper = positive) |
| 4 | uint8 | flags: bit0 = the caliper display is in inches, bit1 = the battery is charging |
| 5 | uint8 | battery percentage 0..100 (from the cell voltage: not reliable while charging) |
| 6..7 | uint16 | sequence number (wraps), increments on every update |

A notification is sent on every change of the position or of the unit, and at least once a second (heartbeat, about 10 Hz while moving).
Resolution of the sensor: about 2.1 micrometre per count (468.58 counts per mm), the value is rounded to 0.01 mm.

### Command opcodes (byte 0 of a write)

| Opcode | Action on the caliper |
|---|---|
| 1 | zero the measurement (same as the main button outside an app) |
| 2 | toggle the display unit mm / inch (same as a short press of the second button) |
| 3 | beep (short sound) |

| 0x12 | `0x12 <title ASCII 0..16 bytes>` | context title shown on the guided screens (empty = clear), send before the first request |
| 0x10 | `0x10 <flags> <step> <total> <label ASCII 1..3 bytes>` | measure dimension `<label>` (flags bit0 = zero first); `step`/`total` shown as "2 / 3" |
| 0x11 | `0x11` | end of the guided session: the caliper returns to its home screen |

Unknown opcodes are ignored (the caliper beeps).

## Standard Battery service `0x180F`, level `0x2A19` (read, notify)
Battery percentage, same value as byte 5 of Measure.

## Guided measurement (v2)
The phone asks for a named dimension, the caliper handles the zero and the capture with the **main button**, then reports the value.

1. Optional `0x12 <title>`. Then `0x10 <flags> <step> <total> <label>`.
2. flags bit0 = 1: screen "Fermez le pied / Bouton principal = zero". First press of the main button: zero (like opcode 1), short beep, Capture type 0. Then step 3.
   flags bit0 = 0: straight to step 3 (the zero is already done).
3. Screen "Mesurez <label> (step/total)" with the live value; the main button no longer zeroes, it **captures** in two steps so the user can correct the value first:
   first press = the value freezes and nothing is sent yet; screen "Ajustez <label>" with touch buttons - / + (0.01 mm per tap, repeat when held); second press = beep,
   Capture type 1 with the **corrected** value, a confirmation (about 1 s), then "En attente de l'application" until the next `0x10` or `0x11`.
4. Cancel on the caliper (round cross button): Capture type 2, the caliper goes home. A new `0x10` replaces the current request. A BLE disconnect ends the session.

### Capture notification (little-endian, 6..9 bytes)

| Bytes | Type | Meaning |
|---|---|---|
| 0 | uint8 | type: 0 = zero done, 1 = value captured, 2 = cancelled on the caliper |
| 1..4 | int32 | position in 1/100 mm sent by the second press, after the optional correction (0 for types 0 and 2), always mm even if the display is in inches |
| 5 | uint8 | label length 0..3 |
| 6.. | ASCII | label of the request |

Test without the app (nRF Connect): subscribe to Capture, write to Command `12 52 6F 75 6C 65 6D 65 6E 74`, then `10 01 01 03 64`. Main button: `00 00 00 00 00 01 64`
(zero done); main button again: `01 <int32> 01 64` (captured). Check: `tools/` scratchpad script `guided_test.py` (bleak) does the same from a PC.

## Device Information (standard service 0x180A, read only, UTF-8)
Manufacturer Name `0x2A29` = `Linea`, Model Number `0x2A24` = `Mesure 150`, Firmware Revision `0x2A26` = the firmware version (for example `1.1.1`, the `PROJECT_VER` of the
build, also shown on the About screen), Hardware Revision `0x2A27` = the board (`V07`). The firmware revision is refreshed by the caliper every 5 s.

## Firmware update over Bluetooth (v3)
The phone sends the application image (`build/esp32p4_mipi_test.bin` after `idf.py build`: the application file, **not** `bootloader.bin` nor `partition-table.bin`) to the
caliper, which writes it to the inactive application partition, checks it and restarts on it. The ESP8684 radio chip is not updated by this.
Needs ATT MTU >= 245 for the default 240-byte packets (the radio asks for 256; Android negotiates it).

**All little endian.** Commands on OTA Control (write with response):

| Bytes | Meaning |
|---|---|
| `0x20 <size u32> <crc32 u32> <chunk u16>` | BEGIN: size of the image, CRC-32 of the whole image (zlib / Ethernet), image bytes per data packet (16 .. 240) |
| `0x21` | END: everything was sent |
| `0x22` | ABORT |

Notifications on OTA Control:

| Bytes | Meaning |
|---|---|
| `0x90 0x00 <window u8>` | BEGIN accepted (the caliper has erased the partition: **about 6 s for 1.5 MB**, wait for this). `window` = 8 packets before an acknowledgement is needed |
| `0x91 <code>` | refused / failed, the update is abandoned |
| `0x92 0x00` | END accepted: image complete and valid, the caliper restarts on it about 1.5 s later |
| `0x93` | abort acknowledged |
| `0x94 <next u16>` | acknowledgement: every packet before `next` is written (sent every `window` packets in order, and after the last one) |
| `0x95 <expected u16>` | a packet was lost or damaged: resume from `expected` (sent once per gap) |

Error codes of `0x91`: 1 not ready / already running, 2 image too big for the partition, 3 battery below 30 % and not charging, 4 flash write failed, 5 CRC-32 mismatch (or
incomplete image), 6 invalid image (also a wrong chunk size), 7 guided measurement in progress, 8 nothing received for 5 s.

Data on OTA Data: `<seq u16>` then up to `chunk` image bytes. `seq` starts at 0 and increases by 1; packet `seq` holds bytes `seq * chunk ...`; all packets have exactly `chunk`
bytes except the last one. A packet with the wrong length or out of order is not written (it triggers one `0x95`).

Flow: BEGIN -> `0x90` -> packets (never more than `window` unacknowledged) -> `0x94` / `0x95` -> END -> `0x92`. A Bluetooth disconnection, an ABORT or 5 s of silence abandon the
update and the caliper stays on its current firmware (the new image is only selected once END succeeded).

Safety: the caliper keeps two application slots (`ota_0`, `ota_1`) and rolls back automatically: a freshly installed image must confirm itself 8 s after a healthy boot; if it crashes before,
the next reset returns to the previous version (tested with a deliberately crashing image). After a successful update the caliper shows a short "Mis a jour x.y.z" banner.
The very first firmware with these partitions has to be flashed once over USB (full flash, not only the application).

Measured from a PC (Windows, Python bleak): about 7 KB/s, i.e. 3.6 minutes for the 1.5 MB image (a phone with a short connection interval may do better). The radio asks for a 7.5 - 15 ms
connection interval on connect.

## Link between the P4 and the radio chip (for reference, not needed by the phone app)
UART0, 115200 8N1, text lines. UART at 921600 baud. P4 -> C2: `$M <mm100> <inch> <battery> <charging>`, `$CAP <type> <mm100> <label>`, `$VER <firmware> <hardware>`, `$OTAN <hex>` (OTA notification). C2 -> P4: `$CMD <opcode>` (single byte < 0x10), `$CMDX <hex bytes>` (v2 commands), `$OTAC <hex>` / `$OTAD <hex>` (OTA control / data), `$CONN`, `$DISC`, `$BLE ...`. Every `$OTA...` line ends with a CRC-16/CCITT-FALSE of its payload (4 hex characters): the serial link corrupted about 1 line in 1000 at 921600 baud during tests, a line with a wrong CRC is dropped and the NAK mechanism asks for it again.

## Testing without an app
* `tools/caliper_ble.html` in the firmware repository: Web Bluetooth page (Chrome/Edge desktop or Android Chrome): live reading, zero, unit, beep.
* nRF Connect (phone): scan, connect, enable notifications on the Measure characteristic.
