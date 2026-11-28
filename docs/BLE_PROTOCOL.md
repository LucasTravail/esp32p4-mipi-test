# Caliper BLE protocol (v2)  -- v2 adds the guided measurement (commands 0x10/0x11/0x12 + Capture characteristic); v1 clients keep working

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
3. Screen "Mesurez <label> (step/total)" with the live value; the main button no longer zeroes, it **captures**. On press: beep, Capture type 1 with the value, a confirmation
   (about 1 s), then "En attente de l'application" until the next `0x10` or `0x11`.
4. Cancel on the caliper (round cross button): Capture type 2, the caliper goes home. A new `0x10` replaces the current request. A BLE disconnect ends the session.

### Capture notification (little-endian, 6..9 bytes)

| Bytes | Type | Meaning |
|---|---|---|
| 0 | uint8 | type: 0 = zero done, 1 = value captured, 2 = cancelled on the caliper |
| 1..4 | int32 | position in 1/100 mm at the press (0 for types 0 and 2), always mm even if the display is in inches |
| 5 | uint8 | label length 0..3 |
| 6.. | ASCII | label of the request |

Test without the app (nRF Connect): subscribe to Capture, write to Command `12 52 6F 75 6C 65 6D 65 6E 74`, then `10 01 01 03 64`. Main button: `00 00 00 00 00 01 64`
(zero done); main button again: `01 <int32> 01 64` (captured). Check: `tools/` scratchpad script `guided_test.py` (bleak) does the same from a PC.

## Link between the P4 and the radio chip (for reference, not needed by the phone app)
UART0, 115200 8N1, text lines. P4 -> C2: `$M <mm100> <inch> <battery> <charging>`, `$CAP <type> <mm100> <label>`. C2 -> P4: `$CMD <opcode>` (single byte < 0x10), `$CMDX <hex bytes>` (v2 commands), `$CONN`, `$DISC`, `$BLE ...`.

## Testing without an app
* `tools/caliper_ble.html` in the firmware repository: Web Bluetooth page (Chrome/Edge desktop or Android Chrome): live reading, zero, unit, beep.
* nRF Connect (phone): scan, connect, enable notifications on the Measure characteristic.
