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

TEST packets are ignored. Sending covers MSG, PATH and the answers ACK, NAK and NETACK; NET, NETB and NETBL are
only received (the gateway sends them).

### 1.1 PATH

Over one or two digipeaters. `to` is the receiver, `from` the writer, both unchanged on every hop.

| Text offset | Size | Field |
|---|---|---|
| 0 | 7 | VIA1, space padded |
| 7 | 7 | VIA2, all spaces = none |
| 14 | 1 | hop: 0 from the writer, 1 after VIA1, 2 after VIA2 |
| 15 | up to 36 | the message |

### 1.2 NET, NETB, NETBL, NETACK

An Internet answer from a gateway (a station running the K5 gateway tool). The request is a plain MSG to the
gateway's callsign, for example `WX Berlin`. Each answer part: text byte 0 = part index, byte 1 = number of parts,
then up to 49 characters. NET parts come one per key-up and each gets an ACK. NETB parts come several per key-up,
the last one as NETBL, and the whole burst gets one NETACK whose 4 text bytes are the bit mask (little endian) of all
parts of the answer received so far.

## 2. On the air

- The 70 data bytes without their trailing zero bytes, then bytes 70 and 71.
- Every byte as two DTMF digits, high nibble first: 0-9 = `0`-`9`, 10-13 = `A`-`D`, 14 = `*`, 15 = `#`.
- Sent at 70 ms tone / 60 ms pause (Normal; Fast 50 / 40 ms, Slow 100 / 100 ms), after 400 ms of carrier, with 300 ms of carrier after the last digit.
- On the user's FM channel, with its transmit CTCSS or DCS. A DMR or receive-only channel sends nothing.
- A pause of 250 ms ends a received packet. An odd digit count or fewer than 12 digits is dropped.

## 3. Exchange

- A MSG to our callsign is answered with an ACK (same id) 300 ms after it ends, also for a repeat.
- A repeat (same id and sender among the last 8) is not stored again.
- Our MSG waits 20 s for its ACK, three tries in all. A MSG to `ALL` gets no ACK.
- Our callsign is the APRS callsign without its SSID.
- A message text starting with `[VIA1] ` or `[VIA1,VIA2] ` goes out as a PATH packet. Its ACK comes from VIA1.
- A PATH packet that names us as the station to take it now: as the receiver it is answered to the station that
  sent it and shown as `[VIA1,VIA2] text` from the writer. As a digipeater (option on) it is answered, then sent on
  with the hop raised, three tries for the next station's ACK. Busy with a packet of our own: not answered.
- NET parts for us: answered (a repeat too), each new part shown once as `(i/n) text` from the gateway, at most 20
  parts. A NETB part schedules the NETACK 1.5 s after it, a NETBL part 300 ms after it.
- A MSG for us whose text starts with `<CALL ` came through a relay: shown from CALL with `[RELAY] ` in front.
- A MSG for another station is shown as `>CALL text` only with the option on, and never answered.

## 4. Radio

- Settings > APRS: K5 SMS speed (Normal, Fast, Slow), K5 SMS digipeater, K5 SMS for others (settings_t.k5_flags,
  K5SMS_OPT_*).
- Receiving: Settings > APRS > Receive K5 SMS. A DTMF decoder (Goertzel, 12.5 ms blocks) runs on the FM receive
  audio of the channel in use. It keeps the receiver awake (no battery saving), as APRS receive does.
- Messages appear in the APRS message list with message number `K5`. A reply goes back as a K5 SMS.
- Composing: Messages > New APRS message > Send as: APRS or K5 SMS (DTMF).
- PTT or a user request stops a transmission; it is tried again 2 s later.
