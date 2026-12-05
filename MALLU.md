<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 DF5LC (mallu) -->

# mallu auf dem DM-1701

Der Branch `mallu` ist RadioFoundry (MIT, siehe [LICENSE](LICENSE), [AUTHORS](AUTHORS), [FORKING.md](FORKING.md))
mit den Erweiterungen der mallu-Firmware. Alle Copyright-Zeilen von RadioFoundry bleiben erhalten; unsere stehen
darunter.

## Oberfläche

Das RadioFoundry-Frontend ist im mallu-Build abgeschaltet (`CONFIG_UI_MALLU=y`, Standard auf dem DM-1701). Statt
dessen zeichnet `core/ui/ui_mallu.c` eine Oberfläche wie mallu auf dem UV-K5: grünliches Glas, dunkle Schrift,
K5-Hauptbildschirm, K5-Menü mit drei Spalten. Die Menüs sind nur Englisch, wie auf dem K5. Der Radio-Kern
(DMR, FM, APRS, Codeplug, Scan) bleibt RadioFoundry und wird über `ui_svc_*` angesprochen.

| Taste | Funktion |
|---|---|
| Ziffern | Kanal (3 Stellen), Frequenz im VFO (7 Stellen), Sprechgruppe im DMR-VFO |
| `#`, dann Ziffer | F-Funktionen: 0 Mode, 1 Leistung, 2 Bandbreite, 3 VFO/Kanal (im VFO: nächster VFO A bis D), 4 Squelch, 5 Scan, 6 Zeitschlitz, 7 Hear all, 8 Sprechgruppe, 9 Rückruf, `*` Ziel löschen |
| `#` lang | Tastensperre |
| `*` | Scan |
| `*` lang | Quad-Scan über VFO A bis D |
| Grün | Apps (SMS, Settings, Contacts, Zones, Channels, Freq, Pager, Internet, Packet), lang = Settings |
| Rot | Zurück, temporäres Sprechziel verwerfen |
| SK2 | Zeitschlitz (DMR) / Bandbreite (FM), lang = Hear all |
| SK3 | Sendeleistung |
| Funktionstaste links / rechts | VFO/Kanal / Sprechgruppen-Eingabe |

SMS: Empfänger nur Ziffern = DMR privat, `TG123` = Sprechgruppe, Rufzeichen = K5-SMS (oder APRS, wenn
*SMS > Call via* auf APRS steht). Texteingabe per Mehrfachtippen (ABC/abc/123 mit `#`).

## Was dazukommt

| Funktion | Wo |
|---|---|
| K5-SMS (DTMF oder FSK), kompatibel zur mallu-Firmware des UV-K5 | SMS > Write SMS, Empfänger = Rufzeichen |
| K5-SMS als FSK senden (1,2 s statt 10 s) | Settings > SMS > K5 mode: FSK |
| FSK-Polarität / Byte- und Bitfolge, falls nichts ankommt | Settings > SMS > FSK invert, FSK order |
| K5-SMS empfangen | Settings > SMS > K5 receive: ON |
| K5-SMS über Digipeater (VIA1/VIA2) | Text beginnt mit `[DB0ABC] ` oder `[DB0ABC,DB0XYZ] ` |
| Selbst K5-Digipeater sein | Settings > SMS > Digipeater: ON |
| Internet über ein K5-Gateway: Wetter, News, Wikipedia, Bahn, Ping, DNS, DX-Cluster, Rechner, Telegram, E-Mail u. a. | Apps > Internet; braucht einen Kanal `GW <Rufzeichen>` in der Zone, Antwort wird aus den Teilen `(1/n) ...` zusammengesetzt |
| Packet Radio (AX.25 connected, 1200 Bd), Terminal auf dem Gerät | Apps > Packet: Rufzeichen und VIA eingeben, Grün = verbinden; Zeile tippen, Grün = senden; leere Zeile, 2x Grün = trennen |
| Packet-Kanal automatisch: hin beim Öffnen des Terminals, bei einer Verbindung oder KISS-Frames vom PC, zurück 60 s nach dem Letzten | Kanal in der Zone heißt `PKT` |
| Relais-Nachrichten `>CALL text` / `<CALL text` | wie beim K5 |
| DTMF-Tempo Normal / Fast / Slow | Settings > SMS > K5 speed |
| K5-SMS an andere mitlesen | Settings > SMS > For others: ON |
| BrandMeister-SMS (DMR-Text) | Nachrichten an eine DMR-ID; BrandMeister-Dienste über ID 262993 |
| DMR-ID-Profile (6 Plätze, ID + Rufzeichen) | Settings > DMR > ID profile, Grün = verwenden |
| 4 VFOs (A-D), bleiben nach dem Ausschalten | `#` `3` im VFO-Modus schaltet weiter |
| Quad-Scan: der Pfeil bleibt auf dem VFO, auf dem zuletzt etwas zu hören war | `*` lang, beliebige Taste beendet |
| Frequenzsuche mit CTCSS-Erkennung (2 m / 70 cm) | Apps > Freq, `1`/`2` Band, Grün übernimmt Frequenz und Ton |
| POCSAG-Empfang (DAPNET, 1200 Bd), 2 RICs, letzte 6 Meldungen | Settings > Pager, Apps > Pager |
| Gateway-/Packet-Kanal: automatisch hin, senden, Antwort abwarten (GW 120 s, PKT 60 s), zurück | Kanal in der Zone heißt `GW <Rufzeichen>` bzw. `PKT` |

Pager und CTCSS-Suche hören auf das FM-Empfangsaudio, das auch APRS bekommt. Filtert der Audioweg tiefe Töne weg,
findet die Suche kein CTCSS, und ein starker Hochpass kann POCSAG stören. Senden von POCSAG geht auf dem DM-1701
nicht.

Packet: Das Terminal läuft weiter, wenn man es mit Rot verlässt; die Verbindung bleibt. Eingehende Verbindungen nimmt
das Gerät nur bei offenem Terminal an, sonst bleibt das einem KISS-Programm am PC überlassen. CTCSS wird bei Packet
nicht gesendet. Einzelheiten: [docs/spec/packet.md](docs/spec/packet.md).

## K5-SMS

- Auf dem K5: `Data Mode = DTMF ALL` (DTMF-SMS auf jedem Kanal), `DTMF` (nur Relaiskanäle) oder `FSK2`
  (FSK, schnell; braucht mallu ab dieser Version auf dem K5). Der DM-1701 empfängt beides; gesendet wird nach
  *K5 mode*.
- FSK: Kommt beim K5 nichts an, *FSK invert* umschalten, dann *FSK order* 1 bis 4 durchprobieren. Die Byte- und
  Bitfolge lernt der DM-1701 aus jedem empfangenen FSK-Paket selbst, die Polarität nicht.
- Beide Geräte auf demselben FM-Kanal. Rufzeichen = APRS-Rufzeichen ohne SSID.
- Protokoll: [docs/spec/k5sms.md](docs/spec/k5sms.md). Empfang hält den Empfänger wach (kein Stromsparen).

## Bauen

`make BOARD=dm1701` (`CONFIG_UI_MALLU=n` baut das RadioFoundry-Frontend), oder der Workflow `mallu` (GitHub Actions) mit dem Artefakt `mallu-dm1701`. Der Simulator `make -C tests/host malluSim` zeichnet alle Bildschirme als PNG.

Ungetestet auf echter Hardware.
