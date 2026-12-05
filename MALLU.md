<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 DF5LC (mallu) -->

# mallu auf dem DM-1701

Der Branch `mallu` ist RadioFoundry (MIT, siehe [LICENSE](LICENSE), [AUTHORS](AUTHORS), [FORKING.md](FORKING.md))
mit den Erweiterungen der mallu-Firmware. Alle Copyright-Zeilen von RadioFoundry bleiben erhalten; unsere stehen
darunter.

## Was dazukommt

| Funktion | Wo |
|---|---|
| K5-SMS (DTMF), kompatibel zur mallu-Firmware des UV-K5 | Nachrichten > Neue APRS-Nachricht > Senden als: K5 SMS |
| K5-SMS empfangen | Einstellungen > APRS > Receive K5 SMS: On |
| K5-SMS über Digipeater (VIA1/VIA2) | Text beginnt mit `[DB0ABC] ` oder `[DB0ABC,DB0XYZ] ` |
| Selbst K5-Digipeater sein | Einstellungen > APRS > K5 SMS digipeater: On |
| Internet über ein K5-Gateway | K5-SMS an das Gateway-Rufzeichen, z. B. `WX Berlin`; Antwort kommt als `(1/n) ...` |
| Relais-Nachrichten `>CALL text` / `<CALL text` | wie beim K5 |
| DTMF-Tempo Normal / Fast / Slow | Einstellungen > APRS > K5 SMS speed |
| K5-SMS an andere mitlesen | Einstellungen > APRS > K5 SMS for others: On |
| BrandMeister-SMS (DMR-Text) | Nachrichten an eine DMR-ID; BrandMeister-Dienste über ID 262993 |
| DMR-ID-Profile (6 Plätze, ID + Rufzeichen) | Einstellungen > My radio: OK = ID verwenden, OK lang = aktuelle ID hier speichern |
| mallu-LCD-Design (grünliches Glas, dunkle Schrift) | Einstellungen > Display > Theme: mallu LCD (Standard) |

## K5-SMS

- Auf dem K5: `Data Mode = DTMF ALL` (DTMF-SMS auf jedem Kanal) oder `DTMF` (nur Relaiskanäle).
- Beide Geräte auf demselben FM-Kanal. Rufzeichen = APRS-Rufzeichen ohne SSID.
- Protokoll: [docs/spec/k5sms.md](docs/spec/k5sms.md). Empfang hält den Empfänger wach (kein Stromsparen).

## Bauen

`make BOARD=dm1701`, oder der Workflow `mallu` (GitHub Actions) mit dem Artefakt `mallu-dm1701`.

Ungetestet auf echter Hardware.
