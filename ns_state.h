#pragma once
// State of the Nightscout display.
//
// RTC_DATA_ATTR: kept in RTC memory and survives deep sleep (no flash wear).
// Initial values only apply after a cold start, not after waking up.
// The remaining variables live in normal RAM and are valid for one wake cycle only.
#include <cstdint>
#include <cstring>
#include "esp_attr.h"
#include "driver/gpio.h"

// ---------------------------------------------------------------- RTC: last reading
RTC_DATA_ATTR static char ns_sgv[12] = "---";   // value as delivered by Nightscout
RTC_DATA_ATTR static char ns_delta[12] = "";    // delta over 5 minutes, with sign
RTC_DATA_ATTR static char ns_dir[16] = "";      // trend, e.g. "FortyFiveUp"
RTC_DATA_ATTR static int64_t ns_ts = 0;         // time of the reading (ms, Unix)
RTC_DATA_ATTR static int64_t ns_now = 0;        // server time at the last fetch (ms, Unix)
RTC_DATA_ATTR static bool ns_mmol = false;      // Nightscout displays mmol/L

// ---------------------------------------------------------------- RTC: status
RTC_DATA_ATTR static uint32_t ns_fails = 0;           // consecutive failed fetches
RTC_DATA_ATTR static bool ns_wifi_fail = false;       // last failure: no Wi-Fi
RTC_DATA_ATTR static bool ns_stale_drawn = false;     // "no current data" is shown
RTC_DATA_ATTR static bool ns_batt_low_drawn = false;  // "charge battery" is shown
RTC_DATA_ATTR static bool ns_ever_drawn = false;      // drawn at least once since the cold start

// ---------------------------------------------------------------- RTC: history for the chart
// oldest first, values in mg/dL, time in Unix seconds
#define NS_HIST 40
RTC_DATA_ATTR static uint32_t ns_hist_t[NS_HIST];
RTC_DATA_ATTR static uint16_t ns_hist_v[NS_HIST];
RTC_DATA_ATTR static uint8_t ns_hist_n = 0;

static inline void ns_hist_push(uint32_t t, uint16_t mgdl) {
  if (ns_hist_n > 0 && ns_hist_t[ns_hist_n - 1] >= t)
    return;  // already present or older
  if (ns_hist_n == NS_HIST) {
    memmove(ns_hist_t, ns_hist_t + 1, (NS_HIST - 1) * sizeof(ns_hist_t[0]));
    memmove(ns_hist_v, ns_hist_v + 1, (NS_HIST - 1) * sizeof(ns_hist_v[0]));
    ns_hist_n--;
  }
  ns_hist_t[ns_hist_n] = t;
  ns_hist_v[ns_hist_n] = mgdl;
  ns_hist_n++;
}

// ---------------------------------------------------------------- RTC: device ages
// Time of the last cannula, sensor, insulin and pump battery change from Nightscout's
// /api/v2/properties (plugins cage, sage, iage, bage), fetched hourly; the age is counted
// on the device in between.
enum { NS_AGE_CAGE, NS_AGE_SAGE, NS_AGE_IAGE, NS_AGE_BAGE, NS_AGES };
RTC_DATA_ATTR static uint32_t ns_age_t[NS_AGES];       // time of the change (Unix s), 0 = unknown
RTC_DATA_ATTR static int8_t ns_age_level[NS_AGES];     // Nightscout level at the last fetch (1 = warn, 2 = urgent)
RTC_DATA_ATTR static uint32_t ns_ages_tried = 0;       // server time of the last fetch attempt (Unix s)

// ---------------------------------------------------------------- RAM: current wake cycle
static bool ns_ok = false;             // fetch succeeded
static bool ns_redraw = false;         // redraw the display
static bool ns_need_backfill = false;  // load the history from Nightscout
static uint32_t ns_sleep_s = 300;      // sleep duration counted from the fetch
static uint32_t ns_fetch_ms = 0;       // millis() at the fetch
static bool ns_button_wake = false;    // woken by the OK button
static bool ns_booting = false;        // cold start: "starting" screen until the first fetch
static bool ns_off = false;            // powering off
static bool ns_setup = false;          // setup mode active
static bool ns_portal = false;         // setup: access point for changing Wi-Fi

// Power hold (GPIO45) and power lock (GPIO46), both active HIGH
static const gpio_num_t NS_POWER_PINS[] = {GPIO_NUM_45, GPIO_NUM_46};
