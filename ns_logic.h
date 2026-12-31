#pragma once
// Logic of the Nightscout display: parsing, history, battery, sleep timing, display texts, drawing.
// The YAML configuration calls these functions from its lambdas.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "esp_sleep.h"
#include "driver/rtc_io.h"
#include "esphome.h"
#include "ns_state.h"

// References to ESPHome components; set from the YAML in on_boot
struct NsContext {
  esphome::i2c::I2CBus *i2c{nullptr};
  esphome::font::Font *f_value{nullptr}, *f_arrow{nullptr}, *f_delta{nullptr};
  esphome::font::Font *f_info{nullptr}, *f_setup{nullptr}, *f_small{nullptr};
  esphome::text::Text *url{nullptr}, *token{nullptr};
  esphome::text_sensor::TextSensor *ip{nullptr}, *ssid{nullptr};
  esphome::select::Select *lang{nullptr};  // options: 0 = Deutsch, 1 = English
  esphome::select::Select *tz{nullptr};    // options: names in NS_TIMEZONES
  esphome::sensor::Sensor *room_temp{nullptr}, *room_hum{nullptr};  // SHT40
  esphome::switch_::Switch *show_room{nullptr};                     // "Show temperature"
  esphome::switch_::Switch *show_ages{nullptr};                     // "Show ages (CAGE, SAGE, IAGE, BAGE)"
  esphome::font::Font *f_ages{nullptr};
  const char *ap_password{""};
};
static NsContext ns_ctx;

// ================================================================ Hardware

// Power pins after waking up: release the hold only once the pins are driven HIGH again
static inline void ns_power_pins_after_wake() {
  for (auto p : NS_POWER_PINS) {
    gpio_set_direction(p, GPIO_MODE_OUTPUT);
    gpio_set_level(p, 1);
    gpio_hold_dis(p);
  }
  gpio_deep_sleep_hold_dis();
}

// Before deep sleep: hold the power pins HIGH (as in Seeed's example) and keep the
// pull-up of the OK button (wake-up source, active LOW) during sleep
static inline void ns_power_pins_before_sleep() {
  for (auto p : NS_POWER_PINS) {
    gpio_set_level(p, 1);
    gpio_hold_en(p);
  }
  gpio_deep_sleep_hold_en();
  rtc_gpio_pullup_en(GPIO_NUM_4);
  rtc_gpio_pulldown_dis(GPIO_NUM_4);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
}

// Read a 16-bit register of the BQ27220 fuel gauge (I2C 0x55); -1 on error.
// The gauge in the Sticky counts current and capacity in units of 0.1 mA / 0.1 mAh.
static inline int ns_bq_read(uint8_t reg) {
  if (ns_ctx.i2c == nullptr) return -1;
  uint8_t raw[2] = {0, 0};
  if (ns_ctx.i2c->write_readv(0x55, &reg, 1, raw, 2) != esphome::i2c::ERROR_OK) return -1;
  return raw[0] | (raw[1] << 8);
}

// ================================================================ wake cycle

// Start of a cycle: evaluate the wake-up cause
static inline void ns_cycle_begin() {
  auto cause = esp_sleep_get_wakeup_cause();
  ns_button_wake = cause == ESP_SLEEP_WAKEUP_EXT1;
  if (ns_button_wake) ns_redraw = true;
  // Cold start (power-on, flashing, reset): show right away that it is running
  ns_booting = cause == ESP_SLEEP_WAKEUP_UNDEFINED;
}

// Nightscout address with path and token
static inline std::string ns_url_for(const char *path_and_query) {
  std::string base = ns_ctx.url ? ns_ctx.url->state : "";
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string token = ns_ctx.token ? ns_ctx.token->state : "";
  return base + path_and_query + (strchr(path_and_query, '?') ? "&token=" : "?token=") + token;
}

// New Nightscout URL or token in setup mode: discard the history
static inline void ns_settings_changed() {
  if (!ns_setup) return;  // not when the saved values are restored at boot
  ns_hist_n = 0;
  ns_ts = 0;
  ns_ever_drawn = false;
  for (int i = 0; i < NS_AGES; i++) ns_age_t[i] = 0;
  ns_ages_tried = 0;
}

// Copy a JSON value as text; sgv comes as a string, bgdelta as a number or string depending on the version
static inline void ns_copy_value(char *dst, size_t n, JsonVariant v, bool sign) {
  if (v.is<const char *>()) {
    const char *s = v.as<const char *>();
    bool add_plus = sign && s[0] != '-' && s[0] != '+' && s[0] != '\0';
    snprintf(dst, n, add_plus ? "+%s" : "%s", s);
  } else if (v.is<float>()) {
    snprintf(dst, n, sign ? "%+g" : "%g", v.as<float>());
  } else {
    dst[0] = 0;
  }
}

// Value in mg/dL; mmol/L is recognised by small values
static inline float ns_to_mgdl(JsonVariant sv) {
  float v = sv.is<const char *>() ? atof(sv.as<const char *>()) : sv.as<float>();
  return (v > 0 && v < 35) ? v * 18.0182f : v;
}

// Parse the response of /pebble?count=8
static inline void ns_parse_pebble(int status, const std::string &body) {
  if (status != 200) return;
  esphome::json::parse_json(body, [](JsonObject root) -> bool {
    JsonObject b = root["bgs"][0];
    JsonObject s = root["status"][0];
    if (b.isNull() || s.isNull()) return false;
    int64_t ts = (int64_t) b["datetime"].as<double>();
    int64_t now = (int64_t) s["now"].as<double>();
    if (ts <= 0 || now <= 0) return false;

    bool stale = (now - ts) > 15 * 60 * 1000LL;
    if (ts != ns_ts || stale != ns_stale_drawn || !ns_ever_drawn) ns_redraw = true;

    ns_copy_value(ns_sgv, sizeof(ns_sgv), b["sgv"], false);
    snprintf(ns_dir, sizeof(ns_dir), "%s", (const char *) (b["direction"] | ""));

    float v = atof(ns_sgv);
    ns_mmol = strchr(ns_sgv, '.') != nullptr || (v > 0 && v < 35);
    float mg0 = ns_to_mgdl(b["sgv"]);
    uint16_t mgdl = (uint16_t) (mg0 + 0.5f);

    // Delta normalised to 5 minutes (a CGM may deliver every minute, bgdelta would then be the
    // 1-minute change): find the value 4-8 minutes back and scale to 5 minutes
    bool have_delta = false;
    JsonArray bgs = root["bgs"];
    for (size_t i = 1; i < bgs.size(); i++) {
      int64_t dt = ts - (int64_t) bgs[i]["datetime"].as<double>();
      if (dt < 240000) continue;
      if (dt > 480000) break;
      float d5 = (mg0 - ns_to_mgdl(bgs[i]["sgv"])) * 300000.0f / (float) dt;
      if (ns_mmol)
        snprintf(ns_delta, sizeof(ns_delta), "%+.1f", d5 / 18.0182f);
      else
        snprintf(ns_delta, sizeof(ns_delta), "%+d", (int) lroundf(d5));
      have_delta = true;
      break;
    }
    if (!have_delta) ns_copy_value(ns_delta, sizeof(ns_delta), b["bgdelta"], true);

    // History: append the new value; reload after a cold start or a gap
    uint32_t ts_s = (uint32_t) (ts / 1000);
    if (ns_hist_n == 0 || ts_s - ns_hist_t[ns_hist_n - 1] > 600) ns_need_backfill = true;
    if (mgdl > 0) ns_hist_push(ts_s, mgdl);

    ns_ts = ts;
    ns_now = now;
    ns_fails = 0;
    ns_wifi_fail = false;
    ns_stale_drawn = stale;

    // fixed 5-minute cycle; with a 5-minute CGM about 30 s after the expected upload,
    // with a 1-minute CGM simply every ~5 minutes
    int64_t wait = (ts + 330000LL - now) / 1000;
    if (wait < 30 || wait > 330) wait = 300;
    ns_sleep_s = (uint32_t) wait;
    ns_fetch_ms = (esphome::millis)();
    ns_ok = true;
    return true;
  });
}

// Parse the response of /api/v1/entries/sgv.json?count=200 (newest first):
// thin out to >= 4.5 minute spacing (matches the 5-minute cycle), at most 3 hours back
static inline void ns_parse_history(int status, const std::string &body) {
  if (status != 200) return;
  JsonDocument doc = esphome::json::parse_json(body);
  JsonArray arr = doc.as<JsonArray>();
  if (arr.isNull() || arr.size() == 0) return;
  uint8_t keep_n = 0;
  uint32_t keep_t[NS_HIST];
  uint16_t keep_v[NS_HIST];
  uint32_t newest = 0;
  for (JsonObject e : arr) {
    if (keep_n >= NS_HIST) break;
    int sgv = e["sgv"] | 0;
    double date = e["date"] | 0.0;
    if (sgv <= 0 || date <= 0) continue;
    uint32_t t = (uint32_t) (date / 1000.0);
    if (newest == 0) newest = t;
    if (newest - t > 10800 + 300) break;
    if (keep_n > 0 && keep_t[keep_n - 1] - t < 270) continue;
    keep_t[keep_n] = t;
    keep_v[keep_n] = (uint16_t) sgv;
    keep_n++;
  }
  if (keep_n == 0) return;
  ns_hist_n = 0;
  for (int i = keep_n - 1; i >= 0; i--) ns_hist_push(keep_t[i], keep_v[i]);
  ns_redraw = true;
}

// ================================================================ device ages (CAGE/SAGE/IAGE/BAGE)

// Fetch the ages hourly, after a button wake, and right after switching the display on.
// Marks the attempt, so a server without these plugins (or an error) is asked again only after an hour.
static inline bool ns_ages_due() {
  if (ns_ctx.show_ages == nullptr || !ns_ctx.show_ages->state || !ns_ok) return false;
  uint32_t now = (uint32_t) (ns_now / 1000);
  if (!ns_button_wake && ns_ages_tried != 0 && now - ns_ages_tried < 3600) return false;
  ns_ages_tried = now;
  return true;
}

// Parse the response of /api/v2/properties/cage,sage,iage,bage. cage, iage and bage hold
// found/treatmentDate/level directly; sage has "Sensor Start" and "Sensor Change", "min" names the valid one.
static inline void ns_parse_ages(int status, const std::string &body) {
  if (status != 200) return;
  JsonDocument doc = esphome::json::parse_json(body);
  JsonObject root = doc.as<JsonObject>();
  if (root.isNull()) return;
  JsonObject sage = root["sage"];
  const char *sage_key = sage["min"] | "Sensor Start";
  JsonObject items[NS_AGES] = {root["cage"], sage[sage_key], root["iage"], root["bage"]};
  for (int i = 0; i < NS_AGES; i++) {
    uint32_t t = 0;
    int8_t level = -3;
    if (!items[i].isNull() && (items[i]["found"] | false)) {
      double ms = items[i]["treatmentDate"] | 0.0;
      if (ms > 0) t = (uint32_t) (ms / 1000.0);
      level = (int8_t) (items[i]["level"] | -3);
    }
    if (t != ns_age_t[i] || level != ns_age_level[i]) ns_redraw = true;
    ns_age_t[i] = t;
    ns_age_level[i] = level;
  }
}

static inline bool ns_ages_visible() {
  if (ns_ctx.show_ages == nullptr || !ns_ctx.show_ages->state || ns_ctx.f_ages == nullptr) return false;
  for (int i = 0; i < NS_AGES; i++)
    if (ns_age_t[i] != 0) return true;
  return false;
}

// Battery warning based on the gauge's state of charge (< 15 %, cleared at >= 20 %).
// The cell voltage is only a safety net in case the gauge is wrong: it is measured right
// after the fetch, under Wi-Fi load, and sags there (an earlier voltage-only threshold of
// 3550 mV warned at about 20 % charge).
#define NS_SOC_WARN 15
#define NS_SOC_CLEAR 20
#define NS_MV_WARN 3450
#define NS_MV_CLEAR 3600
static inline void ns_check_battery() {
  int mv = ns_bq_read(0x08);
  int soc = ns_bq_read(0x2C);
  bool mv_ok = mv > 2500, soc_ok = soc >= 0 && soc <= 100;
  if (mv_ok || soc_ok) {
    // warning off: switch on below the WARN limits; warning on: stays on below the CLEAR limits
    int soc_limit = ns_batt_low_drawn ? NS_SOC_CLEAR : NS_SOC_WARN;
    int mv_limit = ns_batt_low_drawn ? NS_MV_CLEAR : NS_MV_WARN;
    bool low = (soc_ok && soc < soc_limit) || (mv_ok && mv < mv_limit);
    if (low != ns_batt_low_drawn) {
      ns_batt_low_drawn = low;
      ns_redraw = true;
    }
  }
  int cur = ns_bq_read(0x0C), rem = ns_bq_read(0x10);
  if (cur >= 0 && rem >= 0)
    ESP_LOGI("battery", "%d mV, %.1f mA, %.1f mAh remaining, %d %% charge",
             mv, (int16_t) cur / 10.0f, rem / 10.0f, soc);
}

// Fetch failed: count it and switch to "no current data" if needed
static inline void ns_handle_failure() {
  if (ns_ok) return;
  ns_fails++;
  ns_wifi_fail = !esphome::wifi::global_wifi_component->is_connected();
  ns_sleep_s = 300;
  ns_fetch_ms = (esphome::millis)();
  // estimated age: last known age + failed attempts * 5 minutes
  int64_t age_s = (ns_now - ns_ts) / 1000 + (int64_t) ns_fails * 300;
  if ((ns_ts == 0 || age_s > 15 * 60) && !ns_stale_drawn) {
    ns_stale_drawn = true;
    ns_redraw = true;
  }
  if (!ns_ever_drawn) ns_redraw = true;
}

// Sleep duration until the next fetch, counted from the last fetch
static inline uint32_t ns_sleep_ms() {
  uint32_t el = ((esphome::millis)() - ns_fetch_ms) / 1000;
  uint32_t s = ns_sleep_s > el + 30 ? ns_sleep_s - el : 30;
  return s * 1000;
}

// ================================================================ time zone

// Time zones offered in the web UI, pre-parsed like ESPHome does at compile time (ESPHome has no
// POSIX TZ parser on the device). Generated from tzdata; the POSIX string is shown as a comment.
// To add a zone: add a line here and the same name to the options of the "Time zone" select.
struct NsTimezone {
  const char *name;
  esphome::time::ParsedTimezone tz;
};
using NsRule = esphome::time::DSTRuleType;
static const NsTimezone NS_TIMEZONES[] = {
    {"UTC", {0, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // UTC0
    {"Europe/London", {0, -3600, {3600, 0, NsRule::MONTH_WEEK_DAY, 3, 5, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 10, 5, 0}}},  // GMT0BST,M3.5.0/1,M10.5.0
    {"Europe/Berlin", {-3600, -7200, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 5, 0}, {10800, 0, NsRule::MONTH_WEEK_DAY, 10, 5, 0}}},  // CET-1CEST,M3.5.0,M10.5.0/3
    {"Europe/Helsinki", {-7200, -10800, {10800, 0, NsRule::MONTH_WEEK_DAY, 3, 5, 0}, {14400, 0, NsRule::MONTH_WEEK_DAY, 10, 5, 0}}},  // EET-2EEST,M3.5.0/3,M10.5.0/4
    {"Europe/Istanbul", {-10800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // <+03>-3
    {"Europe/Moscow", {-10800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // MSK-3
    {"Asia/Dubai", {-14400, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // <+04>-4
    {"Asia/Kolkata", {-19800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // IST-5:30
    {"Asia/Bangkok", {-25200, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // <+07>-7
    {"Asia/Shanghai", {-28800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // CST-8
    {"Asia/Tokyo", {-32400, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // JST-9
    {"Australia/Perth", {-28800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // AWST-8
    {"Australia/Adelaide", {-34200, -37800, {7200, 0, NsRule::MONTH_WEEK_DAY, 10, 1, 0}, {10800, 0, NsRule::MONTH_WEEK_DAY, 4, 1, 0}}},  // ACST-9:30ACDT,M10.1.0,M4.1.0/3
    {"Australia/Brisbane", {-36000, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // AEST-10
    {"Australia/Sydney", {-36000, -39600, {7200, 0, NsRule::MONTH_WEEK_DAY, 10, 1, 0}, {10800, 0, NsRule::MONTH_WEEK_DAY, 4, 1, 0}}},  // AEST-10AEDT,M10.1.0,M4.1.0/3
    {"Pacific/Auckland", {-43200, -46800, {7200, 0, NsRule::MONTH_WEEK_DAY, 9, 5, 0}, {10800, 0, NsRule::MONTH_WEEK_DAY, 4, 1, 0}}},  // NZST-12NZDT,M9.5.0,M4.1.0/3
    {"Africa/Johannesburg", {-7200, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // SAST-2
    {"America/Sao_Paulo", {10800, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // <-03>3
    {"America/Halifax", {14400, 10800, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // AST4ADT,M3.2.0,M11.1.0
    {"America/New_York", {18000, 14400, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // EST5EDT,M3.2.0,M11.1.0
    {"America/Chicago", {21600, 18000, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // CST6CDT,M3.2.0,M11.1.0
    {"America/Denver", {25200, 21600, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // MST7MDT,M3.2.0,M11.1.0
    {"America/Phoenix", {25200, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // MST7
    {"America/Los_Angeles", {28800, 25200, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // PST8PDT,M3.2.0,M11.1.0
    {"America/Anchorage", {32400, 28800, {7200, 0, NsRule::MONTH_WEEK_DAY, 3, 2, 0}, {7200, 0, NsRule::MONTH_WEEK_DAY, 11, 1, 0}}},  // AKST9AKDT,M3.2.0,M11.1.0
    {"Pacific/Honolulu", {36000, 0, {0, 0, NsRule::NONE, 0, 0, 0}, {0, 0, NsRule::NONE, 0, 0, 0}}},  // HST10
};

// Apply the time zone selected in the web UI; unknown names keep the compiled-in zone
static inline void ns_apply_timezone() {
  if (ns_ctx.tz == nullptr) return;
  auto cur = ns_ctx.tz->current_option();
  for (const auto &z : NS_TIMEZONES) {
    if (cur == z.name) {
      esphome::time::set_global_tz(z.tz);
      return;
    }
  }
}

// ================================================================ display texts

// All texts shown on the display. To add a language: add an instance here, add the option
// to the "Language" select in the YAML (same order) and add its special characters to the
// glyph lists of font_info and font_setup.
struct NsTexts {
  const char *starting, *connecting;
  const char *off, *power_on_hint;
  const char *no_data, *no_wifi_reachable, *setup_hint;
  const char *reading_fmt, *battery_fmt, *battery_low, *battery_low_fmt, *no_wifi, *fetch_failed;
  const char *setup_title, *setup_join_fmt, *setup_open, *setup_enter, *setup_change_wifi, *setup_done;
  const char *wifi_title, *wifi_connect, *wifi_password_fmt, *wifi_choose, *wifi_nightscout;
  const char *age_label[NS_AGES];  // cannula, sensor, insulin, pump battery
  const char *age_day;             // unit for days
};

static const NsTexts NS_TEXTS_DE = {
    "Startet ...", "Verbinde mit WLAN und Nightscout",
    "Ausgeschaltet", "Einschalten: OK drücken",
    "KEINE AKTUELLEN DATEN", "Kein WLAN erreichbar", "Einrichtung: OK, dann DOWN 3 s halten",
    "Messung %s", "Akku %d%%", "Akku laden", "Akku laden %d%%", "Kein WLAN", "Abruf gestört",
    "Einrichtung", "1. Handy ins WLAN \"%s\"", "2. Im Browser öffnen:", "3. Nightscout-URL und Token eintragen",
    "WLAN ändern: DOWN 3 s halten", "Fertig: OK drücken (sonst nach 10 min)",
    "WLAN einrichten", "1. Mit WLAN \"Sticky-Setup\" verbinden", "   Passwort: %s",
    "2. WLAN wählen (öffnet sich oft von selbst):", "3. Nightscout-URL und Token (optional):",
    {"Katheter", "Sensor", "Insulin", "Batt."}, "T",
};

static const NsTexts NS_TEXTS_EN = {
    "Starting ...", "Connecting to Wi-Fi and Nightscout",
    "Switched off", "Switch on: press OK",
    "NO CURRENT DATA", "No Wi-Fi reachable", "Setup: press OK, then hold DOWN 3 s",
    "Reading %s", "Battery %d%%", "Charge battery", "Charge battery %d%%", "No Wi-Fi", "Fetch failed",
    "Setup", "1. Join Wi-Fi \"%s\" with your phone", "2. Open in a browser:", "3. Enter Nightscout URL and token",
    "Change Wi-Fi: hold DOWN 3 s", "Done: press OK (or wait 10 min)",
    "Wi-Fi setup", "1. Connect to Wi-Fi \"Sticky-Setup\"", "   Password: %s",
    "2. Choose Wi-Fi (often opens by itself):", "3. Nightscout URL and token (optional):",
    {"Cannula", "Sensor", "Insulin", "Battery"}, "d",
};

// Texts for the language selected in the web UI (default German if not set)
static inline const NsTexts &ns_texts() {
  if (ns_ctx.lang != nullptr) {
    auto idx = ns_ctx.lang->active_index();
    if (idx.has_value() && *idx == 1) return NS_TEXTS_EN;
  }
  return NS_TEXTS_DE;
}

// ================================================================ drawing (800 x 480)

static inline const char *ns_trend_arrow(const char *dir) {
  if (!strcmp(dir, "DoubleUp")) return "↑↑";
  if (!strcmp(dir, "SingleUp")) return "↑";
  if (!strcmp(dir, "FortyFiveUp")) return "↗";
  if (!strcmp(dir, "Flat")) return "→";
  if (!strcmp(dir, "FortyFiveDown")) return "↘";
  if (!strcmp(dir, "SingleDown")) return "↓";
  if (!strcmp(dir, "DoubleDown")) return "↓↓";
  return "?";
}

// Chart of the last 3 hours, 40-400 mg/dL logarithmic (like Nightscout's log scale: low values
// spread, high values compressed), dithered target range, bold line; values outside the scale
// sit at the edge and get a triangle
static inline void ns_draw_chart(esphome::display::Display &it, esphome::Color ink, int Y1) {
  using esphome::display::TextAlign;
  const int X0 = 64, X1 = 780, Y0 = 255;
  const float LN_MIN = logf(40.0f), LN_SPAN = logf(400.0f) - logf(40.0f);
  auto ym = [&](float mg) -> int {
    if (mg < 40) mg = 40;
    if (mg > 400) mg = 400;
    return Y1 - (int) ((logf(mg) - LN_MIN) * (Y1 - Y0) / LN_SPAN);
  };

  uint32_t t_end = (uint32_t) (ns_now / 1000);
  uint32_t t_start = t_end > 10800 ? t_end - 10800 : 0;
  auto xm = [&](uint32_t t) -> int { return X0 + (int) ((uint64_t) (t - t_start) * (X1 - X0) / 10800); };

  // Target range 70-180 mg/dL as a 25 % dither (looks light grey from a distance; the display is
  // black and white). Whether the line is inside, above or below the band is visible at a glance.
  const int y_hi = ym(180.0f), y_lo = ym(70.0f);
  for (int y = y_hi; y <= y_lo; y += 2)
    for (int x = X0; x < X1; x += 2) it.draw_pixel_at(x, y, ink);
  it.print(20, y_hi, ns_ctx.f_small, ink, TextAlign::CENTER_LEFT, ns_mmol ? "10.0" : "180");
  it.print(20, y_lo, ns_ctx.f_small, ink, TextAlign::CENTER_LEFT, ns_mmol ? "3.9" : "70");

  // History as a bold line (about 6 px)
  int px = -1, py = -1;
  uint32_t pt = 0;
  for (uint8_t i = 0; i < ns_hist_n; i++) {
    uint32_t t = ns_hist_t[i];
    if (t < t_start || t > t_end) continue;
    uint16_t mg = ns_hist_v[i];
    int x = xm(t);
    int y = ym(mg);
    if (px >= 0 && t - pt <= 600) {  // do not connect gaps > 10 minutes
      for (int dx = -1; dx <= 1; dx++)
        for (int dy = -2; dy <= 3; dy++) it.line(px + dx, py + dy, x + dx, y + dy, ink);
    } else {
      it.filled_circle(x, y, 3, ink);
    }
    if (mg > 400) it.filled_triangle(x - 6, Y0 + 10, x + 6, Y0 + 10, x, Y0 - 2, ink);
    if (mg < 40) it.filled_triangle(x - 6, Y1 - 10, x + 6, Y1 - 10, x, Y1 + 2, ink);
    px = x;
    py = y;
    pt = t;
  }
}

// Row with the device ages between chart and footer, e.g. "Katheter 2T 4h  Sensor 8T  ...":
// hours only below 3 days, items spread over the full width, inverted from Nightscout's warn level
static inline void ns_draw_ages(esphome::display::Display &it, esphome::Color ink) {
  using esphome::display::TextAlign;
  const NsTexts &T = ns_texts();
  const int BASE = 396, LEFT = 20, RIGHT = 780, PAD = 6;
  uint32_t now = (uint32_t) (ns_now / 1000);
  char txt[NS_AGES][32];
  int w[NS_AGES], idx[NS_AGES], n = 0, total = 0;
  for (int i = 0; i < NS_AGES; i++) {
    if (ns_age_t[i] == 0) continue;
    uint32_t hours = now > ns_age_t[i] ? (now - ns_age_t[i]) / 3600 : 0;
    uint32_t days = hours / 24, h = hours % 24;
    if (days == 0)
      snprintf(txt[n], sizeof(txt[n]), "%s %uh", T.age_label[i], (unsigned) h);
    else if (days < 3 && h > 0)
      snprintf(txt[n], sizeof(txt[n]), "%s %u%s %uh", T.age_label[i], (unsigned) days, T.age_day, (unsigned) h);
    else
      snprintf(txt[n], sizeof(txt[n]), "%s %u%s", T.age_label[i], (unsigned) days, T.age_day);
    int x1, y1, ww, hh;
    it.get_text_bounds(0, BASE, txt[n], ns_ctx.f_ages, TextAlign::BASELINE_LEFT, &x1, &y1, &ww, &hh);
    w[n] = ww;
    idx[n] = i;
    total += ww + 2 * PAD;
    n++;
  }
  if (n == 0) return;
  int gap = n > 1 ? (RIGHT - LEFT - total) / (n - 1) : 0;
  if (gap < 0) gap = 0;
  int x = LEFT + PAD;
  for (int k = 0; k < n; k++) {
    bool warn = ns_age_level[idx[k]] >= 1;
    if (warn) {
      int x1, y1, ww, hh;
      it.get_text_bounds(x, BASE, txt[k], ns_ctx.f_ages, TextAlign::BASELINE_LEFT, &x1, &y1, &ww, &hh);
      it.filled_rectangle(x - PAD, y1, w[k] + 2 * PAD, hh, ink);
    }
    it.print(x, BASE, ns_ctx.f_ages, warn ? esphome::display::COLOR_ON : ink, TextAlign::BASELINE_LEFT, txt[k]);
    x += w[k] + 2 * PAD + gap;
  }
}

// Room temperature and humidity (SHT40) at the top right, if enabled in the web UI.
// y = 0: TOP aligns to the font's ascender, the digits start about 13 px lower.
static inline void ns_draw_room(esphome::display::Display &it, esphome::Color ink) {
  using esphome::display::TextAlign;
  if (ns_ctx.show_room == nullptr || !ns_ctx.show_room->state || ns_ctx.room_temp == nullptr) return;
  float t = ns_ctx.room_temp->state;
  if (std::isnan(t)) return;
  float h = ns_ctx.room_hum ? ns_ctx.room_hum->state : NAN;
  if (std::isnan(h))
    it.printf(780, 0, ns_ctx.f_setup, ink, TextAlign::TOP_RIGHT, "%.1f°", t);
  else
    it.printf(780, 0, ns_ctx.f_setup, ink, TextAlign::TOP_RIGHT, "%.1f°  %.0f%%", t, h);
}

static inline void ns_draw_setup(esphome::display::Display &it, esphome::Color ink) {
  using esphome::display::TextAlign;
  const NsTexts &T = ns_texts();
  bool connected = esphome::wifi::global_wifi_component->is_connected();
  if (connected && !ns_portal) {
    it.print(400, 15, ns_ctx.f_info, ink, TextAlign::TOP_CENTER, T.setup_title);
    it.printf(30, 95, ns_ctx.f_setup, ink, T.setup_join_fmt, ns_ctx.ssid ? ns_ctx.ssid->state.c_str() : "");
    it.print(30, 145, ns_ctx.f_setup, ink, T.setup_open);
    it.printf(60, 190, ns_ctx.f_info, ink, "http://%s", ns_ctx.ip ? ns_ctx.ip->state.c_str() : "");
    it.print(30, 255, ns_ctx.f_setup, ink, T.setup_enter);
    it.print(30, 330, ns_ctx.f_setup, ink, T.setup_change_wifi);
    it.print(30, 375, ns_ctx.f_setup, ink, T.setup_done);
  } else {
    // In the access point: "/" is the web UI (Nightscout), any other path is the
    // Wi-Fi page of the captive portal
    it.print(400, 15, ns_ctx.f_info, ink, TextAlign::TOP_CENTER, T.wifi_title);
    it.print(30, 90, ns_ctx.f_setup, ink, T.wifi_connect);
    it.printf(30, 132, ns_ctx.f_setup, ink, T.wifi_password_fmt, ns_ctx.ap_password);
    it.print(30, 185, ns_ctx.f_setup, ink, T.wifi_choose);
    it.print(60, 225, ns_ctx.f_info, ink, "http://192.168.4.1/wlan");
    it.print(30, 300, ns_ctx.f_setup, ink, T.wifi_nightscout);
    it.print(60, 340, ns_ctx.f_info, ink, "http://192.168.4.1");
  }
}

static inline void ns_draw(esphome::display::Display &it) {
  using esphome::display::TextAlign;
  const esphome::Color ink = esphome::display::COLOR_OFF;
  const NsTexts &T = ns_texts();

  if (ns_booting) {
    it.print(400, 170, ns_ctx.f_info, ink, TextAlign::CENTER, T.starting);
    it.print(400, 250, ns_ctx.f_setup, ink, TextAlign::CENTER, T.connecting);
    return;
  }
  if (ns_off) {
    it.print(400, 170, ns_ctx.f_info, ink, TextAlign::CENTER, T.off);
    it.print(400, 260, ns_ctx.f_setup, ink, TextAlign::CENTER, T.power_on_hint);
    return;
  }
  if (ns_setup) {
    ns_draw_setup(it, ink);
    return;
  }

  // value, trend, delta
  if (ns_stale_drawn || ns_ts == 0) {
    it.print(400, ns_wifi_fail ? 95 : 130, ns_ctx.f_info, ink, TextAlign::CENTER, T.no_data);
    if (ns_wifi_fail) {
      it.print(400, 160, ns_ctx.f_setup, ink, TextAlign::CENTER, T.no_wifi_reachable);
      it.print(400, 205, ns_ctx.f_setup, ink, TextAlign::CENTER, T.setup_hint);
    }
  } else {
    it.print(270, 130, ns_ctx.f_value, ink, TextAlign::CENTER, ns_sgv);
    it.print(655, 108, ns_ctx.f_arrow, ink, TextAlign::CENTER, ns_trend_arrow(ns_dir));
    it.print(655, 215, ns_ctx.f_delta, ink, TextAlign::CENTER, ns_delta);
  }

  ns_draw_room(it, ink);
  bool ages = ns_ages_visible();
  ns_draw_chart(it, ink, ages ? 360 : 412);   // the chart gives way to the ages row
  if (ages) ns_draw_ages(it, ink);

  // footer: reading time on the left; battery warning, error or charge level on the right
  if (ns_ts > 0) {
    auto m = esphome::ESPTime::from_epoch_local((time_t) (ns_ts / 1000));
    it.printf(20, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_LEFT, T.reading_fmt, m.strftime("%H:%M").c_str());
  }
  if (ns_batt_low_drawn) {
    int soc = ns_bq_read(0x2C);
    if (soc >= 0 && soc <= 100)
      it.printf(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, T.battery_low_fmt, soc);
    else
      it.print(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, T.battery_low);
  } else if (ns_fails > 0) {
    it.print(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, ns_wifi_fail ? T.no_wifi : T.fetch_failed);
  } else {
    int soc = ns_bq_read(0x2C);
    if (soc >= 0) it.printf(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, T.battery_fmt, soc);
  }
}
