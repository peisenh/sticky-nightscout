# sticky-nightscout

Nightscout CGM display for the **Seeed reTerminal Sticky** (3.97" e-paper, ESP32-S3) –
ESPHome firmware with deep sleep, **no Home Assistant, no cloud service in between**.

![Display](docs/display.png)

*Rendered preview of the 800 × 480 layout (shown with German texts).*

![sticky-nightscout on the reTerminal Sticky](docs/photo.jpg)

*The real device (German texts, firmware before the room temperature display).*

## Features

- Large glucose value readable from across the room, trend arrow and 5-minute delta
- 3-hour chart on a logarithmic 40–400 mg/dL scale: shaded target range 70–180 mg/dL and a bold
  line, readable from a distance
  (3.9 / 10.0 in mmol/L mode); values beyond the scale are marked with a triangle
- mg/dL and mmol/L (taken from the Nightscout display units)
- Reads directly from your Nightscout (`/pebble`, `/api/v1/entries`) with a read-only token
- Deep sleep between updates; wakes every 5 minutes, aligned to the CGM upload for 5-minute CGMs
- History kept in RTC memory: one small request per wake, full history only after a cold start or a gap
- Wi-Fi is switched off before the e-paper refresh to save power
- Stale-data warning ("NO CURRENT DATA") after 15 minutes without a new value,
  the measurement time is always shown so a frozen image is recognisable
- Battery warning below 15 % charge (cell voltage as a safety net), charge level in the footer
- Room temperature and humidity from the built-in SHT40 at the top right (can be switched off)
- Cannula, sensor, insulin and pump battery age (Nightscout's CAGE/SAGE/IAGE/BAGE) above the footer,
  highlighted from Nightscout's warning level (can be switched off)
- Setup without a cable: Wi-Fi via captive portal, Nightscout URL and token via a small web UI
- Power off with a long press
- Display texts in English or German and the time zone, both selectable in the web UI

## Requirements

- Seeed reTerminal Sticky
- [ESPHome](https://esphome.io) – tested with 2026.11.1
- A Nightscout site (tested with cgm-remote-monitor) and a token with the role `readable`
  (Admin Tools → Subjects → add subject → role `readable`)

## Installing ESPHome

Linux (Debian/Ubuntu) with pipx:
```bash
sudo apt install pipx
pipx ensurepath
sudo usermod -aG dialout "$USER"   # serial access for USB flashing; log out and in again
pipx install esphome
esphome version
```
Update later with `pipx upgrade esphome`. On Windows or macOS install Python 3 and run
`pip install esphome`. Alternatively use the Docker image:
```bash
docker run --rm -it -v "$PWD":/config --device=/dev/ttyACM0 ghcr.io/esphome/esphome run sticky-nightscout.yaml
```
The first build downloads the ESP-IDF toolchain (about 1 GB) and takes a while.

## Flashing

1. Copy `secrets.yaml.example` to `secrets.yaml` and fill it in. Optionally set the initial
   `timezone` and `language` (`English` or `Deutsch`) under `substitutions:` in
   `sticky-nightscout.yaml`; both can be changed later in the web UI.
2. Check the Nightscout endpoint with your token:
   ```bash
   curl -s "https://<nightscout>/pebble?count=1&token=<token>" | python3 -m json.tool
   ```
3. Connect the Sticky via USB-C (data cable) and flash:
   ```bash
   esphome run sticky-nightscout.yaml --device /dev/ttyACM0
   ```

Later updates can be flashed over Wi-Fi during the 3-minute wake window (press OK first):
```bash
esphome upload sticky-nightscout.yaml --device <ip-of-the-sticky>
```

## Buttons

| Action | Effect |
|---|---|
| Press **OK** | Wake up, refresh, stay awake for 3 minutes (OTA updates possible) |
| Press **OK** while awake | Go back to sleep immediately |
| Hold **OK** for 5 s | Power off (power on: press OK). On USB power it sleeps until OK is pressed |
| Hold **DOWN** for 3 s (within the 3 minutes) | Setup mode |
| Hold **DOWN** again for 3 s in setup | Change Wi-Fi (captive portal) |

## Setup mode

![Setup screens](docs/setup-screens.png)

- **Wi-Fi connected:** the display shows the device address. Open it in a browser (login from
  `secrets.yaml`) and enter the Nightscout URL and token.
- **No Wi-Fi, or Wi-Fi change requested:** the Sticky opens the access point `Sticky-Setup`.
  Choose the network at `http://192.168.4.1/wlan` (on most phones this page opens by itself);
  Nightscout URL and token can be set at `http://192.168.4.1` as well. This also helps when the
  target Wi-Fi isolates clients and the web UI is not reachable there.
- Display language (English/Deutsch) and time zone can be changed in the web UI at any time.
  The time zone list covers the common zones; zones with the same rules work the same
  (e.g. `Europe/Berlin` for Vienna, Paris or Rome). More can be added in `ns_logic.h`.
- "Show temperature" switches the room temperature/humidity display on or off (default on).
  Worn in a shirt pocket the sensor measures body heat rather than the room.
- "Show ages (CAGE, SAGE, IAGE, BAGE)" switches the age row on or off (default on). The ages are
  fetched hourly from `/api/v2/properties`; the Nightscout plugins `cage sage iage bage` must be in
  `ENABLE`, missing ones are left out. An entry is shown inverted from Nightscout's warning level;
  the thresholds are Nightscout settings (in hours, e.g. `SAGE_INFO`, `SAGE_WARN`, `SAGE_URGENT` –
  the sensor defaults are meant for 7-day sensors). Without any of the plugins the row stays hidden.
- Setup ends with OK, with the "Done (sleep)" button in the web UI, or after 10 minutes.

Which values apply:

- Nightscout URL and token entered in the web UI take precedence over `secrets.yaml` and survive
  firmware updates. Do not change `name` or `max_length` of the text fields, otherwise the stored
  values are lost. The same applies to language, time zone and the temperature switch.
- Wi-Fi credentials saved via the captive portal are used until a firmware with a changed
  configuration is flashed; keep `secrets.yaml` up to date.

The web UI is reachable whenever the Sticky is awake and online (a few seconds every 5 minutes),
protected by digest authentication. The connection itself is plain HTTP.

## Chart

![Chart with extreme values](docs/chart-extremes.png)

The chart covers the last 3 hours. After a cold start the history is loaded from Nightscout
(up to 200 entries, thinned to ≥ 4.5 minute spacing, so 1-minute CGMs work as well). Gaps longer
than 10 minutes are not connected. With the age row shown the chart is about a third lower.

## Power

- Wake cycle: about 8 seconds awake every 5 minutes (Wi-Fi ≈ 3.5 s, e-paper refresh ≈ 1.9 s).
- Battery life: about **15½ days** per charge, measured from full charge to shutdown (≈ 48 mAh/day,
  750 mAh cell, 1-minute CGM, 5-minute wake cycle, firmware 0.1.1 without the age row). The
  "Charge battery" warning (below 15 %) came after 13.4 days, about 2 days before shutdown; after
  0 % the cell lasted another 9 hours. Pressing OK keeps the Sticky awake for 3 minutes and costs extra.
- Age row: one extra request per hour, about +1.5 %.
- Note: the BQ27220 fuel gauge in the Sticky reports current and capacity in units of 0.1 mA / 0.1 mAh
  (750 mAh cell reads as 7500). The firmware converts this in its log output.

## Limitations

- **Not a medical device.** No alarms – keep your CGM app's alarms enabled. Do not make treatment
  decisions based on this display.
- Every update is a full e-paper refresh (black flash). Partial refresh does not survive deep sleep
  in the ESPHome driver.
- HTTPS certificates are verified against the common public CAs (e.g. Let's Encrypt). For a server
  with a private CA set `ca_certificate_path` under `http_request:` (then only that CA is trusted);
  `verify_ssl: false` works for self-signed certificates but no longer protects token and values
  against a spoofed server.
- The age row needs Nightscout's `/api/v2/properties`; not tested with Nocturne.

## Files

| File | Purpose |
|---|---|
| `sticky-nightscout.yaml` | ESPHome configuration (components, buttons, wake cycle) |
| `ns_logic.h` | C++ logic: Nightscout parsing, history, battery, sleep timing, display layout |
| `ns_state.h` | State: RTC memory (survives deep sleep) and per-wake flags |
| `secrets.yaml.example` | Template for `secrets.yaml` |

## Credits

Hardware data (pins, I²C addresses, power-hold pins) from Seeed Studio's documentation for the
reTerminal Sticky. Display driver: ESPHome `epaper_spi` (`seeed-reterminal-sticky`).

Not affiliated with Seeed Studio or the Nightscout Foundation. #WeAreNotWaiting

## License

MIT – see [LICENSE](LICENSE).

---

## Kurzfassung (Deutsch)

Nightscout-CGM-Anzeige für den Seeed reTerminal Sticky mit ESPHome: großer Wert, Trendpfeil,
5-Minuten-Delta und 3-Stunden-Kurve, direkt vom eigenen Nightscout, ohne Home Assistant und ohne
Cloud-Dienst. Deep Sleep mit Weckung alle 5 Minuten, eine Akkuladung hält etwa 15½ Tage (gemessen). Einrichtung ohne Kabel: WLAN über den
Access Point „Sticky-Setup“, Nightscout-URL und Token über die Weboberfläche (OK drücken, dann
DOWN 3 s halten). Ausschalten: OK 5 s halten. Raumtemperatur und Luftfeuchte oben rechts (abschaltbar).
Katheter-, Sensor-, Insulin- und Batteriealter (CAGE/SAGE/IAGE/BAGE) über der Fußzeile, ab der
Warnstufe von Nightscout invertiert (abschaltbar).
Anzeigesprache (Deutsch/Englisch) und Zeitzone
sind in der Weboberfläche umschaltbar (Voreinstellung über `language:` und `timezone:` in den `substitutions`). **Kein Medizinprodukt, keine Alarme.**

Installation unter Debian/Ubuntu: `sudo apt install pipx`, `pipx install esphome`, Benutzer in die
Gruppe `dialout` aufnehmen (`sudo usermod -aG dialout "$USER"`, neu anmelden), `secrets.yaml.example`
als `secrets.yaml` ausfüllen und `esphome run sticky-nightscout.yaml --device /dev/ttyACM0` ausführen.
