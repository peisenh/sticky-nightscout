#pragma once
// Zustand der Nightscout-Anzeige.
//
// RTC_DATA_ATTR: liegt im RTC-Speicher und überlebt den Deep Sleep (kein Flash-Verschleiß).
// Die Initialwerte gelten nur nach einem Kaltstart, nicht nach dem Aufwachen.
// Die übrigen Variablen liegen im normalen RAM und gelten nur für einen Wachzyklus.
#include <cstdint>
#include <cstring>
#include "esp_attr.h"
#include "driver/gpio.h"

// ---------------------------------------------------------------- RTC: letzter Wert
RTC_DATA_ATTR static char ns_sgv[12] = "---";   // Wert, wie Nightscout ihn liefert
RTC_DATA_ATTR static char ns_delta[12] = "";    // Delta über 5 min, mit Vorzeichen
RTC_DATA_ATTR static char ns_dir[16] = "";      // Trend, z. B. "FortyFiveUp"
RTC_DATA_ATTR static int64_t ns_ts = 0;         // Messzeitpunkt (ms, Unix)
RTC_DATA_ATTR static int64_t ns_now = 0;        // Serverzeit beim letzten Abruf (ms, Unix)
RTC_DATA_ATTR static bool ns_mmol = false;      // Nightscout zeigt mmol/L an

// ---------------------------------------------------------------- RTC: Status
RTC_DATA_ATTR static uint32_t ns_fails = 0;           // fehlgeschlagene Abrufe in Folge
RTC_DATA_ATTR static bool ns_wifi_fail = false;       // letzter Fehlschlag: kein WLAN
RTC_DATA_ATTR static bool ns_stale_drawn = false;     // "keine aktuellen Daten" wird angezeigt
RTC_DATA_ATTR static bool ns_batt_low_drawn = false;  // "Akku laden" wird angezeigt
RTC_DATA_ATTR static bool ns_ever_drawn = false;      // seit dem Kaltstart schon gezeichnet

// ---------------------------------------------------------------- RTC: Verlauf für die Kurve
// älteste zuerst, Werte in mg/dL, Zeit in Unix-Sekunden
#define NS_HIST 40
RTC_DATA_ATTR static uint32_t ns_hist_t[NS_HIST];
RTC_DATA_ATTR static uint16_t ns_hist_v[NS_HIST];
RTC_DATA_ATTR static uint8_t ns_hist_n = 0;

static inline void ns_hist_push(uint32_t t, uint16_t mgdl) {
  if (ns_hist_n > 0 && ns_hist_t[ns_hist_n - 1] >= t)
    return;  // schon vorhanden oder älter
  if (ns_hist_n == NS_HIST) {
    memmove(ns_hist_t, ns_hist_t + 1, (NS_HIST - 1) * sizeof(ns_hist_t[0]));
    memmove(ns_hist_v, ns_hist_v + 1, (NS_HIST - 1) * sizeof(ns_hist_v[0]));
    ns_hist_n--;
  }
  ns_hist_t[ns_hist_n] = t;
  ns_hist_v[ns_hist_n] = mgdl;
  ns_hist_n++;
}

// ---------------------------------------------------------------- RAM: aktueller Wachzyklus
static bool ns_ok = false;             // Abruf erfolgreich
static bool ns_redraw = false;         // Display neu zeichnen
static bool ns_need_backfill = false;  // Verlauf von Nightscout nachladen
static uint32_t ns_sleep_s = 300;      // Schlafdauer ab Abruf
static uint32_t ns_fetch_ms = 0;       // millis() beim Abruf
static bool ns_button_wake = false;    // per OK-Taste geweckt
static bool ns_booting = false;        // Kaltstart: "Startet"-Bild bis zum ersten Abruf
static bool ns_off = false;            // wird ausgeschaltet
static bool ns_setup = false;          // Einrichtung aktiv
static bool ns_portal = false;         // Einrichtung: Access Point für WLAN-Wechsel

// Power-Hold (GPIO45) und Power-Lock (GPIO46), beide aktiv HIGH
static const gpio_num_t NS_POWER_PINS[] = {GPIO_NUM_45, GPIO_NUM_46};
