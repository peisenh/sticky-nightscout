# Changelog

All notable changes to this project will be documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.2.0] - 2026-12-31

### Added

- Cannula, sensor, insulin and pump battery age (CAGE/SAGE/IAGE/BAGE) from Nightscout above the footer,
  fetched hourly, inverted from Nightscout's warning level; switchable in the web UI (default on)

## [0.1.1] - 2026-12-11

### Changed

- Battery warning by state of charge: below 15 %, cell voltage only as a safety net
  (the voltage threshold warned too early, at about 20 % charge); the warning shows the percentage

## [0.1.0] - 2026-11-30

### Added

- ESPHome firmware for the Seeed reTerminal Sticky showing Nightscout CGM data, no Home Assistant
- Large value, trend arrow and delta normalised to 5 minutes (also correct for 1-minute CGMs)
- 3-hour chart on a logarithmic 40–400 mg/dL scale with shaded target range 70–180 mg/dL and bold line; out-of-range values marked
- mg/dL and mmol/L, taken from the Nightscout display units
- Deep sleep with 5-minute wake cycle aligned to CGM uploads; history kept in RTC memory,
  backfilled from Nightscout after a cold start or a gap
- Wi-Fi switched off before the e-paper refresh; DHCP lease cache and fast connect
- Setup mode without cable: Wi-Fi via captive portal, Nightscout URL and token via web UI (digest auth)
- Stale-data warning, battery warning by cell voltage, battery percentage in the footer
- Start screen after power-on; "no Wi-Fi" hint with setup instructions when offline
- Power off by holding OK for 5 seconds
- HTTPS certificate verification enabled; optional private CA via `ca_certificate_path`
- Display rotated 180° so the buttons are at the bottom
- Display texts in English and German and the time zone, both selectable in the web UI
- Room temperature and humidity (SHT40) at the top right, switchable in the web UI

[Unreleased]: https://github.com/peisenh/sticky-nightscout/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/peisenh/sticky-nightscout/compare/v0.1.1...v0.2.0
[0.1.1]: https://github.com/peisenh/sticky-nightscout/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/peisenh/sticky-nightscout/releases/tag/v0.1.0
