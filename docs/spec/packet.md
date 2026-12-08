<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 DF5LC (mallu) -->

# Packet radio (AX.25 connected mode)

AX.25 2.0 connections at 1200 baud AFSK on the FM channel in use. Code: `core/aprs/ax25link.c` (one link, pure),
`core/aprs/packet.c` (the frames' way to the air and the front end's API). Test: `tests/host/ax25linkTest.c`. Built
with `CONFIG_PACKET` (on with `CONFIG_APRS_RX`).

## 1. Link

| Item | Value |
|---|---|
| Version | AX.25 2.0, modulo 8 |
| Frames | SABM, DISC, UA, DM, FRMR (received), I, RR, RNR, REJ |
| PACLEN | 128 bytes |
| Window | 4 I frames |
| T1 | 8 s, plus 4 s per digipeater |
| T2 | 1.5 s (an I frame is acknowledged this much later) |
| N2 | 10 tries, then the link is given up |
| Digipeaters | 2 |
| PID | 0xF0 on I frames, none on S and U frames |

- Commands carry C bits dst 1 / src 0, responses dst 0 / src 1.
- A poll (P = 1) gets an RR with F = 1. A gap in N(S) gets one REJ; REJ, T1 and an F response resend from N(R).
- A SABM while the link is free is taken (incoming connection) and answered with UA. The way back is the
  digipeater list reversed. A SABM from another station while connected gets no answer.
- A DM answer to our SABM ends the connect as busy.
- The link uses the station's callsign with SSID 0.

## 2. Channel

Packet frames go out on the channel the radio is on (its receive frequency for the channel-busy check, its transmit
frequency for keying), not on the APRS frequency. The AFSK demodulator runs on that channel while packet is in use:
the terminal is open, a link is up, frames are queued, or the last activity was less than 60 s ago.

The front end picks the channel. On the mallu front end that is the zone's channel named `PKT`:

| Event | Radio |
|---|---|
| Packet terminal opened, link up, or a connected-mode frame from the host | goes to the `PKT` channel |
| 60 s after the last packet activity, terminal closed | goes back to the channel or VFO before |
| User changes the channel while packet is in use | stays there; packet uses that channel |
| No `PKT` channel in the zone | packet uses the channel in use |

Frames wait in a queue (8 frames, 1200 bytes) until the radio is on the channel.

## 3. Host

A KISS program on the host (USB serial) sends connected-mode frames from our callsign through the same queue; they
switch the channel like the terminal does. Received non-UI frames go to the host as KISS frames. If a transmission
takes the USB port off the host, the radio restarts the port about a second after it ([gotchas.md](gotchas.md) 9.13). While the terminal
is closed, the radio takes no incoming connection, so the host program can answer it.

## 4. Internet services

The mallu front end's Internet app asks a K5 SMS gateway ([k5sms.md](k5sms.md)). The request is a K5 SMS to the
call of the zone's `GW <call>` channel: `#8 <service> <text>`, at most 49 characters. The radio goes to that channel
for it. The answer comes back as NET parts (`(i/n) text`), which the app puts together: it shows them when all are
in, or 25 s after the last part, and gives up after 90 s without one.
