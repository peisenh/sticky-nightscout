#pragma once
// Logik der Nightscout-Anzeige: Abruf auswerten, Verlauf, Akku, Schlafdauer, Bildaufbau.
// Die YAML-Konfiguration ruft diese Funktionen aus ihren Lambdas auf.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "esp_sleep.h"
#include "driver/rtc_io.h"
#include "esphome.h"
#include "ns_state.h"

// Verweise auf ESPHome-Komponenten; in on_boot aus der YAML gesetzt (ns_ctx_init)
struct NsContext {
  esphome::i2c::I2CBus *i2c{nullptr};
  esphome::font::Font *f_value{nullptr}, *f_arrow{nullptr}, *f_delta{nullptr};
  esphome::font::Font *f_info{nullptr}, *f_setup{nullptr}, *f_small{nullptr};
  esphome::text::Text *url{nullptr}, *token{nullptr};
  esphome::text_sensor::TextSensor *ip{nullptr}, *ssid{nullptr};
  const char *ap_password{""};
};
static NsContext ns_ctx;

// ================================================================ Hardware

// Power-Pins nach dem Aufwachen: Hold erst lösen, wenn die Pins wieder aktiv HIGH sind
static inline void ns_power_pins_after_wake() {
  for (auto p : NS_POWER_PINS) {
    gpio_set_direction(p, GPIO_MODE_OUTPUT);
    gpio_set_level(p, 1);
    gpio_hold_dis(p);
  }
  gpio_deep_sleep_hold_dis();
}

// Vor dem Deep Sleep: Power-Pins HIGH halten (wie im Seeed-Beispiel),
// Pull-up der OK-Taste (Weckquelle, aktiv LOW) im Schlaf erhalten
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

// 16-Bit-Register des Akku-Chips BQ27220 (I2C 0x55) lesen; -1 bei Fehler.
// Der Chip im Sticky zählt Strom und Kapazität in 0,1 mA / 0,1 mAh.
static inline int ns_bq_read(uint8_t reg) {
  if (ns_ctx.i2c == nullptr) return -1;
  uint8_t raw[2] = {0, 0};
  if (ns_ctx.i2c->write_readv(0x55, &reg, 1, raw, 2) != esphome::i2c::ERROR_OK) return -1;
  return raw[0] | (raw[1] << 8);
}

// ================================================================ Wachzyklus

// Anfang eines Zyklus: Weckgrund auswerten
static inline void ns_cycle_begin() {
  auto cause = esp_sleep_get_wakeup_cause();
  ns_button_wake = cause == ESP_SLEEP_WAKEUP_EXT1;
  if (ns_button_wake) ns_redraw = true;
  // Kaltstart (Einschalten, Flashen, Reset): sofort zeigen, dass er läuft
  ns_booting = cause == ESP_SLEEP_WAKEUP_UNDEFINED;
}

// Nightscout-Adresse mit Pfad und Token
static inline std::string ns_url_for(const char *path_and_query) {
  std::string base = ns_ctx.url ? ns_ctx.url->state : "";
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string token = ns_ctx.token ? ns_ctx.token->state : "";
  return base + path_and_query + "&token=" + token;
}

// Neue Nightscout-URL oder neuer Token in der Einrichtung: Verlauf verwerfen
static inline void ns_settings_changed() {
  if (!ns_setup) return;  // nicht beim Wiederherstellen der Werte beim Start
  ns_hist_n = 0;
  ns_ts = 0;
  ns_ever_drawn = false;
}

// JSON-Wert als Text kopieren; sgv kommt als String, bgdelta je nach Version als Zahl oder String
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

// Wert in mg/dL; mmol/L erkennt man an kleinen Werten
static inline float ns_to_mgdl(JsonVariant sv) {
  float v = sv.is<const char *>() ? atof(sv.as<const char *>()) : sv.as<float>();
  return (v > 0 && v < 35) ? v * 18.0182f : v;
}

// Antwort von /pebble?count=8 auswerten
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

    // Delta auf 5 min bezogen (CGM liefert evtl. jede Minute; bgdelta wäre dann
    // die 1-min-Änderung): Wert 4-8 min zurück suchen und auf 5 min umrechnen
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

    // Verlauf: neuen Wert anhängen; nach Kaltstart oder Lücke nachladen
    uint32_t ts_s = (uint32_t) (ts / 1000);
    if (ns_hist_n == 0 || ts_s - ns_hist_t[ns_hist_n - 1] > 600) ns_need_backfill = true;
    if (mgdl > 0) ns_hist_push(ts_s, mgdl);

    ns_ts = ts;
    ns_now = now;
    ns_fails = 0;
    ns_wifi_fail = false;
    ns_stale_drawn = stale;

    // fester 5-min-Takt; bei 5-min-CGM ca. 30 s nach dem erwarteten Upload,
    // bei 1-min-CGM einfach alle ~5 min
    int64_t wait = (ts + 330000LL - now) / 1000;
    if (wait < 30 || wait > 330) wait = 300;
    ns_sleep_s = (uint32_t) wait;
    ns_fetch_ms = (esphome::millis)();
    ns_ok = true;
    return true;
  });
}

// Antwort von /api/v1/entries/sgv.json?count=200 auswerten (neueste zuerst):
// auf >= 4,5 min Abstand ausdünnen (passt zum 5-min-Takt), höchstens 3 h zurück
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

// Akku-Warnung über die Zellspannung (Hysterese 3550/3700 mV) und Log-Zeile
static inline void ns_check_battery() {
  int mv = ns_bq_read(0x08);
  if (mv > 2500) {
    bool low = ns_batt_low_drawn ? (mv < 3700) : (mv < 3550);
    if (low != ns_batt_low_drawn) {
      ns_batt_low_drawn = low;
      ns_redraw = true;
    }
  }
  int cur = ns_bq_read(0x0C), rem = ns_bq_read(0x10);
  if (cur >= 0 && rem >= 0)
    ESP_LOGI("akku", "Spannung %d mV, Strom %.1f mA, Restkapazitaet %.1f mAh, Ladestand %d %%",
             mv, (int16_t) cur / 10.0f, rem / 10.0f, ns_bq_read(0x2C));
}

// Abruf fehlgeschlagen: zählen und ggf. auf "keine aktuellen Daten" umschalten
static inline void ns_handle_failure() {
  if (ns_ok) return;
  ns_fails++;
  ns_wifi_fail = !esphome::wifi::global_wifi_component->is_connected();
  ns_sleep_s = 300;
  ns_fetch_ms = (esphome::millis)();
  // geschätztes Alter: zuletzt bekanntes Alter + Fehlversuche * 5 min
  int64_t age_s = (ns_now - ns_ts) / 1000 + (int64_t) ns_fails * 300;
  if ((ns_ts == 0 || age_s > 15 * 60) && !ns_stale_drawn) {
    ns_stale_drawn = true;
    ns_redraw = true;
  }
  if (!ns_ever_drawn) ns_redraw = true;
}

// Schlafdauer bis zum nächsten Abruf, gerechnet ab dem letzten Abruf
static inline uint32_t ns_sleep_ms() {
  uint32_t el = ((esphome::millis)() - ns_fetch_ms) / 1000;
  uint32_t s = ns_sleep_s > el + 30 ? ns_sleep_s - el : 30;
  return s * 1000;
}

// ================================================================ Bildaufbau (800 x 480)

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

// Kurve der letzten 3 h, 40-400 mg/dL logarithmisch (wie die Log-Skala in Nightscout:
// tiefe Werte gespreizt, hohe gestaucht), Zielbereich gerastert, Verlauf als dicke Linie;
// Werte außerhalb liegen am Rand und bekommen ein Dreieck
static inline void ns_draw_chart(esphome::display::Display &it, esphome::Color ink) {
  using esphome::display::TextAlign;
  const int X0 = 64, X1 = 780, Y0 = 255, Y1 = 412;
  const float LN_MIN = logf(40.0f), LN_SPAN = logf(400.0f) - logf(40.0f);
  auto ym = [&](float mg) -> int {
    if (mg < 40) mg = 40;
    if (mg > 400) mg = 400;
    return Y1 - (int) ((logf(mg) - LN_MIN) * (Y1 - Y0) / LN_SPAN);
  };

  uint32_t t_end = (uint32_t) (ns_now / 1000);
  uint32_t t_start = t_end > 10800 ? t_end - 10800 : 0;
  auto xm = [&](uint32_t t) -> int { return X0 + (int) ((uint64_t) (t - t_start) * (X1 - X0) / 10800); };

  // Zielbereich 70-180 mg/dL als 25-%-Raster (wirkt auf Abstand hellgrau; das Display ist
  // schwarzweiß). Ob die Linie im Band, darüber oder darunter liegt, ist so sofort zu sehen.
  const int y_hi = ym(180.0f), y_lo = ym(70.0f);
  for (int y = y_hi; y <= y_lo; y += 2)
    for (int x = X0; x < X1; x += 2) it.draw_pixel_at(x, y, ink);
  it.print(20, y_hi, ns_ctx.f_small, ink, TextAlign::CENTER_LEFT, ns_mmol ? "10.0" : "180");
  it.print(20, y_lo, ns_ctx.f_small, ink, TextAlign::CENTER_LEFT, ns_mmol ? "3.9" : "70");

  // Verlauf als dicke Linie (ca. 6 px)
  int px = -1, py = -1;
  uint32_t pt = 0;
  for (uint8_t i = 0; i < ns_hist_n; i++) {
    uint32_t t = ns_hist_t[i];
    if (t < t_start || t > t_end) continue;
    uint16_t mg = ns_hist_v[i];
    int x = xm(t);
    int y = ym(mg);
    if (px >= 0 && t - pt <= 600) {  // Lücken > 10 min nicht verbinden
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

static inline void ns_draw_setup(esphome::display::Display &it, esphome::Color ink) {
  using esphome::display::TextAlign;
  bool connected = esphome::wifi::global_wifi_component->is_connected();
  if (connected && !ns_portal) {
    it.print(400, 15, ns_ctx.f_info, ink, TextAlign::TOP_CENTER, "Einrichtung");
    it.printf(30, 95, ns_ctx.f_setup, ink, "1. Handy ins WLAN \"%s\"", ns_ctx.ssid ? ns_ctx.ssid->state.c_str() : "");
    it.print(30, 145, ns_ctx.f_setup, ink, "2. Im Browser öffnen:");
    it.printf(60, 190, ns_ctx.f_info, ink, "http://%s", ns_ctx.ip ? ns_ctx.ip->state.c_str() : "");
    it.print(30, 255, ns_ctx.f_setup, ink, "3. Nightscout-URL und Token eintragen");
    it.print(30, 330, ns_ctx.f_setup, ink, "WLAN ändern: DOWN 3 s halten");
    it.print(30, 375, ns_ctx.f_setup, ink, "Fertig: OK drücken (sonst nach 10 min)");
  } else {
    // Im Access Point: "/" ist die Weboberfläche (Nightscout), jede andere Adresse
    // die WLAN-Seite des Captive Portals
    it.print(400, 15, ns_ctx.f_info, ink, TextAlign::TOP_CENTER, "WLAN einrichten");
    it.print(30, 90, ns_ctx.f_setup, ink, "1. Mit WLAN \"Sticky-Setup\" verbinden");
    it.printf(30, 132, ns_ctx.f_setup, ink, "   Passwort: %s", ns_ctx.ap_password);
    it.print(30, 185, ns_ctx.f_setup, ink, "2. WLAN wählen (öffnet sich oft von selbst):");
    it.print(60, 225, ns_ctx.f_info, ink, "http://192.168.4.1/wlan");
    it.print(30, 300, ns_ctx.f_setup, ink, "3. Nightscout-URL und Token (optional):");
    it.print(60, 340, ns_ctx.f_info, ink, "http://192.168.4.1");
  }
}

static inline void ns_draw(esphome::display::Display &it) {
  using esphome::display::TextAlign;
  const esphome::Color ink = esphome::display::COLOR_OFF;

  if (ns_booting) {
    it.print(400, 170, ns_ctx.f_info, ink, TextAlign::CENTER, "Startet ...");
    it.print(400, 250, ns_ctx.f_setup, ink, TextAlign::CENTER, "Verbinde mit WLAN und Nightscout");
    return;
  }
  if (ns_off) {
    it.print(400, 170, ns_ctx.f_info, ink, TextAlign::CENTER, "Ausgeschaltet");
    it.print(400, 260, ns_ctx.f_setup, ink, TextAlign::CENTER, "Einschalten: OK drücken");
    return;
  }
  if (ns_setup) {
    ns_draw_setup(it, ink);
    return;
  }

  // Wert, Trend, Delta
  if (ns_stale_drawn || ns_ts == 0) {
    it.print(400, ns_wifi_fail ? 95 : 130, ns_ctx.f_info, ink, TextAlign::CENTER, "KEINE AKTUELLEN DATEN");
    if (ns_wifi_fail) {
      it.print(400, 160, ns_ctx.f_setup, ink, TextAlign::CENTER, "Kein WLAN erreichbar");
      it.print(400, 205, ns_ctx.f_setup, ink, TextAlign::CENTER, "Einrichtung: OK, dann DOWN 3 s halten");
    }
  } else {
    it.print(270, 130, ns_ctx.f_value, ink, TextAlign::CENTER, ns_sgv);
    it.print(655, 100, ns_ctx.f_arrow, ink, TextAlign::CENTER, ns_trend_arrow(ns_dir));
    it.print(655, 215, ns_ctx.f_delta, ink, TextAlign::CENTER, ns_delta);
  }

  ns_draw_chart(it, ink);

  // Fußzeile: Messzeit links; rechts Akku-Warnung, Fehler oder Ladestand
  if (ns_ts > 0) {
    auto m = esphome::ESPTime::from_epoch_local((time_t) (ns_ts / 1000));
    it.printf(20, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_LEFT, "Messung %s", m.strftime("%H:%M").c_str());
  }
  if (ns_batt_low_drawn) {
    it.print(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, "Akku laden");
  } else if (ns_fails > 0) {
    it.print(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, ns_wifi_fail ? "Kein WLAN" : "Abruf gestört");
  } else {
    int soc = ns_bq_read(0x2C);
    if (soc >= 0) it.printf(780, 460, ns_ctx.f_info, ink, TextAlign::BOTTOM_RIGHT, "Akku %d%%", soc);
  }
}
