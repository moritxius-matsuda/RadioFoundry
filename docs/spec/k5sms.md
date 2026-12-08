<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 DF5LC (mallu) -->

# K5 SMS over DTMF and mallu FSK

Short text messages of the mallu handheld firmware, as DTMF or mallu FSK. Code: `core/aprs/k5sms.c`, test:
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
- A pause of 250 ms ends a received packet. Fewer than 12 digits are dropped. A packet whose magic or CRC is wrong is
  repaired if one digit is off: a lost digit (odd count) is tried as every value at every place, a digit counted
  twice is left out at every place, a wrong digit is tried as every other value. The first change that makes magic
  and CRC right is taken (`rx_fixed`), at most about 2300 CRCs per packet.
- The decoder takes a digit when both tones hold most of the block's energy and lie within 13 dB of each other. A
  handheld's tone generator feeds its modulator after the pre-emphasis, so the receiver's de-emphasis puts the column
  tone up to about 7 dB below the row tone; a 9 dB limit lost most digits of such a sender.

### 2.1 mallu FSK

The second form and the default, about 1.2 s per packet instead of 10 s. It is the one FSK form of every radio with
the mallu firmware: the handheld sends it from its FSK chip in raw mode (Data Mode `MALLU FSK`). Every radio receives
both forms whatever it sends.

| Part | Content |
|---|---|
| Chips | direct FSK, 1200 chips/s, +deviation = 1 |
| Preamble | `0xAA` bytes (chips 1 0 1 0 ...): 24 from us, fewer from the handheld |
| Sync | `0xA559` twice (`0xC2` Manchester coded) |
| Payload | the 72 packet bytes, each Manchester coded into a 16-bit word: bit 1 = chips 1 0, bit 0 = chips 0 1, most significant bit first |
| Tail | `0xAAAA` |

No whitening, no chip CRC: the packet's own CRC (section 1) decides. Manchester keeps the signal off the
frequencies an FM receiver's sub-audio high-pass and de-emphasis remove.

The chip puts a 16-bit word on the air in an order and polarity that are not documented. The receiver tries all
eight variants (bit 0 low byte first, bit 1 least significant bit first, bit 2 inverted) and keeps the byte and bit
order of the last good packet for sending. The polarity can't be learned from what we hear (the receive filters can
flip what it looks like): it starts normal, and a try of ours that went out as FSK and got no answer turns it over
for the next one. Until we heard a packet, every second unanswered try also moves to the next byte and bit order, so
nine tries have sent all eight variants. The first ACK to an FSK packet of ours keeps the polarity in use from then
on; a packet heard in another order starts the polarity over. Nothing of this is a setting.

Receiver: the audio's baseline is taken off with a 30 Hz low-pass, zero crossings pull four chip clocks that sample
0, 0.1, 0.2 and 0.3 chip later. A clock looks for 13 of 15 changes ahead of the sync, then the sync's 16 chip pairs
with one wrong at most. Every payload bit is "first chip higher than the second". The first clock whose packet has
magic and CRC right wins, the others drop the frame. DTMF digits coming in drop a sync found meanwhile; a frame holds
back our own sending for 1.3 s at most.

Sending: the FM carrier's offset is stepped by the deviation (2.4 kHz) for every chip, the microphone muted.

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
  K5SMS_OPT_*), data mode (mallu FSK, the default, or DTMF: settings_t.k5_dtmf, K5SMS_OPT_DTMF in the APRS
  configuration). mallu FSK is sent only by a radio whose `hal_radio_t` has `tx_fsk`; otherwise DTMF.
- Both forms are always received.
- Receiving: Settings > APRS > Receive K5 SMS. A DTMF decoder (Goertzel, 12.5 ms blocks) runs on the FM receive
  audio of the channel in use. It keeps the receiver awake (no battery saving), as APRS receive does.
- Messages appear in the APRS message list with message number `K5`. A reply goes back as a K5 SMS.
- Composing: Messages > New APRS message > Send as: APRS or K5 SMS (in the data mode set).
- PTT or a user request stops a transmission; it is tried again 2 s later.
