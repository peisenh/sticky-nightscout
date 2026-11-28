#pragma once
// Zustand im RTC-Speicher: überlebt Deep Sleep, kein Flash-Verschleiß.
// Initialwerte gelten nur nach Kaltstart (Power-on), nicht nach dem Aufwachen.
#include <cstdint>
#include <cstring>
#include "esp_attr.h"
#include "esp_sleep.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"

// Letzter Wert (für die Anzeige, so wie Nightscout ihn liefert)
RTC_DATA_ATTR static char ns_sgv[12] = "---";
RTC_DATA_ATTR static char ns_delta[12] = "";
RTC_DATA_ATTR static char ns_dir[16] = "";
RTC_DATA_ATTR static int64_t ns_ts = 0;    // Messzeitpunkt (ms, Unix)
RTC_DATA_ATTR static int64_t ns_now = 0;   // Serverzeit beim letzten Abruf (ms, Unix)
RTC_DATA_ATTR static bool ns_mmol = false; // Nightscout zeigt mmol/L an

// Status
RTC_DATA_ATTR static uint32_t ns_fails = 0;  // fehlgeschlagene Abrufe in Folge
RTC_DATA_ATTR static bool ns_wifi_fail = false;  // letzter Fehlschlag: kein WLAN
RTC_DATA_ATTR static bool ns_stale_drawn = false;
RTC_DATA_ATTR static bool ns_batt_low_drawn = false;
RTC_DATA_ATTR static bool ns_ever_drawn = false;

// Verlauf für die Kurve: älteste zuerst, Werte in mg/dL, Zeit in Unix-Sekunden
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

// Power-Hold (GPIO45) und Power-Lock (GPIO46), beide aktiv HIGH
static const gpio_num_t NS_POWER_PINS[] = {GPIO_NUM_45, GPIO_NUM_46};
