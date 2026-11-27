# Changelog

All notable changes to this project are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added
- ESPHome firmware for the Seeed reTerminal Sticky showing Nightscout CGM data
- Large value, trend arrow, 5-minute delta, 3-hour logarithmic chart (40–400 mg/dL)
- Deep sleep with 5-minute wake cycle aligned to CGM uploads; history kept in RTC memory
- Setup mode: Wi-Fi via captive portal, Nightscout URL and token via web UI
- Stale-data and battery warnings, power off by long press
