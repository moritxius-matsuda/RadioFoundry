<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 DF5LC (mallu) -->

# K5 SMS over DTMF

Short text messages in the DTMF form of the mallu handheld firmware. Code: `core/aprs/k5sms.c`, test:
`tests/host/k5smsTest.c`. Built with `CONFIG_APRS_RX`.

## 1. Packet

72 bytes, little endian.

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | magic `0x534D` |
| 2 | 1 | type: 1 MSG, 2 ACK, 3 NET, 4 NAK, 5 NETB, 6 NETBL, 7 NETACK, 8 PATH, 9 TEST |
| 3 | 1 | id (random per message, the same in its ack) |
| 4 | 7 | to, space padded (`ALL` = everyone) |
| 11 | 7 | from, space padded |
| 18 | 1 | text length (MSG: at most 49) |
| 19 | 51 | text |
| 70 | 2 | CRC-16/CCITT (poly 0x1021, init 0xFFFF, MSB first) over bytes 0-69 |

Only MSG, ACK and NAK are handled; the other types are ignored.

## 2. On the air

- The 70 data bytes without their trailing zero bytes, then bytes 70 and 71.
- Every byte as two DTMF digits, high nibble first: 0-9 = `0`-`9`, 10-13 = `A`-`D`, 14 = `*`, 15 = `#`.
- Sent at 70 ms tone / 60 ms pause, after 400 ms of carrier, with 300 ms of carrier after the last digit.
- On the user's FM channel, with its transmit CTCSS or DCS. A DMR or receive-only channel sends nothing.
- A pause of 250 ms ends a received packet. An odd digit count or fewer than 12 digits is dropped.

## 3. Exchange

- A MSG to our callsign is answered with an ACK (same id) 300 ms after it ends, also for a repeat.
- A repeat (same id and sender among the last 8) is not stored again.
- Our MSG waits 20 s for its ACK, three tries in all. A MSG to `ALL` gets no ACK.
- Our callsign is the APRS callsign without its SSID.

## 4. Radio

- Receiving: Settings > APRS > Receive K5 SMS. A DTMF decoder (Goertzel, 12.5 ms blocks) runs on the FM receive
  audio of the channel in use. It keeps the receiver awake (no battery saving), as APRS receive does.
- Messages appear in the APRS message list with message number `K5`. A reply goes back as a K5 SMS.
- Composing: Messages > New APRS message > Send as: APRS or K5 SMS (DTMF).
- PTT or a user request stops a transmission; it is tried again 2 s later.
