# Caliper BLE protocol (v1)

The caliper (ESP32-P4) talks to the phone through its ESP8684 radio (NimBLE peripheral). Firmware: `c2_blink/main/blink.c` (BLE side),
`main/c2.c` (P4 side). The phone app lives in its own repository (`caliper-app`).

Device name: **Caliper** (advertised, connectable). The scan response also carries the 128-bit service UUID, filter on it.
No pairing / bonding, no encryption (v1). One connection at a time. Default ATT MTU 23: every payload below is <= 20 bytes.

## Caliper service `7f3b0001-9c2e-4a52-8f1e-5b1c0a7d11e0`

| Characteristic | UUID | Properties | Payload |
|---|---|---|---|
| Measure | `7f3b0002-9c2e-4a52-8f1e-5b1c0a7d11e0` | read, notify | 8 bytes, little-endian (below) |
| Command | `7f3b0003-9c2e-4a52-8f1e-5b1c0a7d11e0` | write, write without response | byte 0 = opcode |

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

Opcodes 0x10 and up are reserved for the planned "guided measurement" messages (below). Unknown opcodes are ignored (the caliper beeps).

## Standard Battery service `0x180F`, level `0x2A19` (read, notify)
Battery percentage, same value as byte 5 of Measure.

## Planned: guided measurement (not implemented in the firmware yet)
Goal: the phone asks for a named dimension (A, B, C...), the user measures it and presses the main button, the value comes back.
Proposed additions (to be agreed before implementation, the firmware owner will add them):

* Command `0x10 <label ascii, max 3 bytes>`: "measure dimension <label>": the caliper shows a screen "Mesurez A" and takes over the main button.
* Command `0x11`: cancel the request.
* New characteristic **Capture** `7f3b0004-9c2e-4a52-8f1e-5b1c0a7d11e0` (notify): `int32 value in 1/100 mm`, `uint8 label_len`, `label bytes`
  sent when the user confirms with the main button.

## Link between the P4 and the radio chip (for reference, not needed by the phone app)
UART0, 115200 8N1, text lines. P4 -> C2: `$M <mm100> <inch> <battery> <charging>`. C2 -> P4: `$CMD <opcode>`, `$CONN`, `$DISC`, `$BLE ...`.

## Testing without an app
* `tools/caliper_ble.html` in the firmware repository: Web Bluetooth page (Chrome/Edge desktop or Android Chrome): live reading, zero, unit, beep.
* nRF Connect (phone): scan, connect, enable notifications on the Measure characteristic.
