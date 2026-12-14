// Bleuets bus countdown for the LilyGO T-Display S3.
// Shows minutes until the next bus at Weimershof/Bleuets quai 1 (live data from the
// mobiliteit.lu OpenData HAFAS API), whether it is late or early, and when to leave.
//
// First start: the screen asks you to join the Wi-Fi "BusDisplay-Setup" with a phone.
// A page opens where you pick the home Wi-Fi and paste the API key. Settings are kept
// in flash. Hold the right-hand button (GPIO14) for 3 s to open that page again.

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <TFT_eSPI.h>
#include <time.h>

// ---- Fixed settings -------------------------------------------------------
static const char *STOP_ID   = "300082001";   // Weimershof, Bleuets (HAFAS extId, both quais)
static const char *TZ_LUX    = "CET-1CEST,M3.5.0,M10.5.0/3";
static const uint32_t FETCH_EVERY_MS = 30000;
static const int PIN_POWER_ON = 15;           // must be HIGH for the LCD on battery
static const int PIN_BL       = 38;
static const int PIN_BTN_R    = 14;

// ---- Colours (RGB565) -----------------------------------------------------
static const uint16_t C_BG    = 0x10A2;  // near black
static const uint16_t C_PANEL = 0x18E4;
static const uint16_t C_INK   = 0xF79E;
static const uint16_t C_DIM   = 0x94B2;
static const uint16_t C_LINE  = 0xE00F;  // VDL magenta #E2007A
static const uint16_t C_OK    = 0x3EF0;  // green
static const uint16_t C_WARN  = 0xFD84;  // amber
static const uint16_t C_BAD   = 0xFA6B;  // red
static const uint16_t C_EARLY = 0x7E3F;  // light blue

TFT_eSPI tft;
TFT_eSprite spr(&tft);
Preferences prefs;

struct Cfg { String key; int walk; String quai; String lines; } cfg;

struct Dep {
  String line, dir;
  time_t when;     // live time if known, else planned
  int delay;       // minutes, + late, - early
  bool live, cancelled;
};
static Dep deps[16];
static int nDeps = 0;
static time_t lastOk = 0;
static String lastErr = "";
static uint32_t lastFetch = 0;

// ---------------------------------------------------------------------------
void loadCfg() {
  prefs.begin("bus", true);
  cfg.key   = prefs.getString("key", "");
  cfg.walk  = prefs.getInt("walk", 2);
  cfg.quai  = prefs.getString("quai", "1");
  cfg.lines = prefs.getString("lines", "");
  prefs.end();
}

void saveCfg() {
  prefs.begin("bus", false);
  prefs.putString("key", cfg.key);
  prefs.putInt("walk", cfg.walk);
  prefs.putString("quai", cfg.quai);
  prefs.putString("lines", cfg.lines);
  prefs.end();
}

void message(const char *l1, const char *l2 = "", const char *l3 = "") {
  spr.fillSprite(C_BG);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(C_INK, C_BG);
  spr.drawString(l1, 10, 20, 4);
  spr.setTextColor(C_DIM, C_BG);
  spr.drawString(l2, 10, 70, 2);
  spr.drawString(l3, 10, 95, 2);
  spr.pushSprite(0, 0);
}

void runPortal(bool force) {
  WiFiManager wm;
  char walkBuf[4]; snprintf(walkBuf, sizeof walkBuf, "%d", cfg.walk);
  WiFiManagerParameter pKey("key", "mobiliteit.lu API key", cfg.key.c_str(), 64);
  WiFiManagerParameter pWalk("walk", "Walk to stop (minutes)", walkBuf, 3);
  WiFiManagerParameter pQuai("quai", "Quai (1, 2, or empty for both)", cfg.quai.c_str(), 2);
  WiFiManagerParameter pLines("lines", "Only lines, comma separated (empty = all)", cfg.lines.c_str(), 32);
  wm.addParameter(&pKey); wm.addParameter(&pWalk); wm.addParameter(&pQuai); wm.addParameter(&pLines);
  bool changed = false;
  wm.setSaveParamsCallback([&]() { changed = true; });
  wm.setSaveConfigCallback([&]() { changed = true; });
  wm.setConfigPortalTimeout(force ? 600 : 0);
  wm.setConnectTimeout(20);
  message("Wi-Fi setup", "On a phone, join Wi-Fi:", "BusDisplay-Setup  (then follow the page)");
  bool ok = force ? wm.startConfigPortal("BusDisplay-Setup") : wm.autoConnect("BusDisplay-Setup");
  if (changed) {
    cfg.key = String(pKey.getValue()); cfg.key.trim();
    cfg.walk = constrain(atoi(pWalk.getValue()), 0, 30);
    cfg.quai = String(pQuai.getValue()); cfg.quai.trim();
    cfg.lines = String(pLines.getValue()); cfg.lines.trim();
    saveCfg();
  }
  if (!ok) ESP.restart();
}

bool lineAllowed(const String &line) {
  if (cfg.lines.length() == 0) return true;
  String list = "," + cfg.lines + ",";
  list.replace(" ", "");
  return list.indexOf("," + line + ",") >= 0;
}

time_t parseLocal(const char *date, const char *tm_) {
  // date "YYYY-MM-DD", time "HH:MM:SS", both Luxembourg local time
  struct tm t = {};
  if (sscanf(date, "%d-%d-%d", &t.tm_year, &t.tm_mon, &t.tm_mday) != 3) return 0;
  if (sscanf(tm_, "%d:%d:%d", &t.tm_hour, &t.tm_min, &t.tm_sec) < 2) return 0;
  t.tm_year -= 1900; t.tm_mon -= 1; t.tm_isdst = -1;
  return mktime(&t);
}

void fetchDeps() {
  if (cfg.key.length() == 0) { lastErr = "No API key"; return; }
  if (WiFi.status() != WL_CONNECTED) { lastErr = "No Wi-Fi"; WiFi.reconnect(); return; }

  WiFiClientSecure client;
  client.setInsecure();  // public timetable data; no secrets in the response
  HTTPClient http;
  http.useHTTP10(true);  // no chunked encoding, so we can stream-parse
  http.setTimeout(10000);
  String url = String("https://cdt.hafas.de/opendata/apiserver/departureBoard?format=json&duration=120&maxJourneys=30&id=")
             + STOP_ID + "&accessId=" + cfg.key;
  if (!http.begin(client, url)) { lastErr = "Connect failed"; return; }
  int code = http.GET();
  if (code != 200) { lastErr = "HTTP " + String(code); http.end(); return; }

  JsonDocument filter;
  JsonObject f = filter["Departure"][0].to<JsonObject>();
  for (const char *k : {"date", "time", "rtDate", "rtTime", "direction", "track", "rtTrack", "cancelled", "reachable"})
    f[k] = true;
  f["ProductAtStop"]["displayNumber"] = true;
  filter["errorCode"] = true;
  filter["errorText"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err) { lastErr = String("JSON ") + err.c_str(); return; }
  if (doc["errorCode"].is<const char *>()) { lastErr = doc["errorText"] | "API error"; return; }

  int n = 0;
  for (JsonObject d : doc["Departure"].as<JsonArray>()) {
    if (n >= 16) break;
    String track = d["rtTrack"] | (d["track"] | "");
    if (cfg.quai.length() && track != cfg.quai) continue;
    String line = d["ProductAtStop"]["displayNumber"] | "?";
    if (!lineAllowed(line)) continue;
    time_t plan = parseLocal(d["date"] | "", d["time"] | "");
    bool live = d["rtTime"].is<const char *>();
    time_t rt = live ? parseLocal(d["rtDate"] | (d["date"] | ""), d["rtTime"] | "") : plan;
    Dep &x = deps[n++];
    x.line = line;
    x.dir = d["direction"] | "";
    x.when = rt;
    x.live = live;
    x.delay = live ? (int)lround((double)(rt - plan) / 60.0) : 0;
    x.cancelled = (d["cancelled"] | false) || !(d["reachable"] | true);
  }
  nDeps = n;
  lastOk = time(nullptr);
  lastErr = "";
}

String shortDir(String s) {
  int c = s.indexOf(',');
  if (c > 0) s = s.substring(0, c);          // "Kirchberg, Chambre des Métiers" -> "Kirchberg"
  s.replace("\xC3\xA9", "e"); s.replace("\xC3\xA8", "e"); s.replace("\xC3\xA4", "a");  // built-in fonts are ASCII
  return s;
}

void drawBadge(int cx, int cy, int r, const String &line, int font) {
  spr.fillSmoothCircle(cx, cy, r, C_LINE, C_BG);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TFT_WHITE, C_LINE);
  spr.drawString(line, cx, cy + 1, font);
}

void render() {
  time_t now = time(nullptr);
  struct tm lt; localtime_r(&now, &lt);
  char clk[6]; strftime(clk, sizeof clk, "%H:%M", &lt);

  spr.fillSprite(C_BG);
  // header: clock + stale/error indicator
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(C_DIM, C_BG);
  spr.drawString(clk, 312, 6, 4);
  bool stale = lastOk == 0 || now - lastOk > 120;
  spr.fillCircle(220, 17, 5, stale || lastErr.length() ? C_BAD : C_OK);

  if (lastOk == 0) {
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_INK, C_BG);
    spr.drawString(lastErr.length() ? "Can't load buses" : "Loading buses...", 10, 60, 4);
    spr.setTextColor(C_DIM, C_BG);
    spr.drawString(lastErr, 10, 100, 2);
    spr.pushSprite(0, 0);
    return;
  }

  // Next bus she can still catch, and an earlier one she'd miss.
  int idx = -1, missed = -1;
  for (int i = 0; i < nDeps; i++) {
    if (deps[i].cancelled) continue;
    long secs = (long)(deps[i].when - now);
    if (secs < -30) continue;
    if (secs < cfg.walk * 60L) { if (missed < 0) missed = i; continue; }
    idx = i; break;
  }
  if (idx < 0) {
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_INK, C_BG);
    spr.drawString("No bus in the", 10, 50, 4);
    spr.drawString("next 2 hours", 10, 80, 4);
    spr.pushSprite(0, 0);
    return;
  }
  const Dep &d = deps[idx];
  int mins = max(0L, (long)(d.when - now) / 60);
  int leave = mins - cfg.walk;
  uint16_t col = leave <= 0 ? C_BAD : leave <= 3 ? C_WARN : C_OK;

  drawBadge(20, 18, 15, d.line, 4);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(C_INK, C_BG);
  spr.drawString(shortDir(d.dir), 42, 18, 4);

  // big minutes (7-segment font, doubled)
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(col, C_BG);
  spr.setTextSize(2);
  char num[4]; snprintf(num, sizeof num, "%d", min(mins, 99));
  int w = spr.textWidth(num, 7);
  spr.drawString(num, 8, 40, 7);
  spr.setTextSize(1);
  spr.setTextColor(C_INK, C_BG);
  spr.drawString("min", 14 + w, 112, 4);

  // right column: leave time + punctuality
  int x = max(14 + w + 4, 190);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(col, C_BG);
  if (leave <= 0) spr.drawString("Leave now", x, 48, 4);
  else { spr.drawString("Leave in", x, 44, 4); spr.drawString(String(leave) + " min", x, 72, 4); }

  String tag; uint16_t tcol;
  if (!d.live) { tag = "timetable"; tcol = C_DIM; }
  else if (d.delay > 0) { tag = String(d.delay) + " min late"; tcol = C_WARN; }
  else if (d.delay < 0) { tag = String(-d.delay) + " min early"; tcol = C_EARLY; }
  else { tag = "on time"; tcol = C_OK; }
  spr.setTextColor(tcol, C_BG);
  spr.drawString(tag, x, 108, 2);

  // footer: following buses
  spr.fillRect(0, 142, 320, 28, C_PANEL);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(C_DIM, C_PANEL);
  String foot = "";
  if (missed >= 0) foot += "Too late for " + String(max(0L, (long)(deps[missed].when - now) / 60)) + " min.  ";
  foot += "Then:";
  int shown = 0;
  for (int i = idx + 1; i < nDeps && shown < 3; i++) {
    if (deps[i].cancelled) continue;
    foot += "  " + String((long)(deps[i].when - now) / 60) + "'";
    if (deps[i].live && deps[i].delay) foot += (deps[i].delay > 0 ? "+" : "") + String(deps[i].delay);
    shown++;
  }
  if (stale) foot = "No fresh data - last update " + String((now - lastOk) / 60) + " min ago";
  spr.drawString(foot, 8, 156, 2);

  spr.pushSprite(0, 0);
}

// ---------------------------------------------------------------------------
void setup() {
  pinMode(PIN_POWER_ON, OUTPUT); digitalWrite(PIN_POWER_ON, HIGH);
  pinMode(PIN_BTN_R, INPUT_PULLUP);
  Serial.begin(115200);

  tft.init();
  tft.setRotation(1);           // landscape, USB-C on the left (use 3 to flip)
  tft.fillScreen(C_BG);
  pinMode(PIN_BL, OUTPUT); digitalWrite(PIN_BL, HIGH);
  spr.setColorDepth(16);
  spr.createSprite(320, 170);

  loadCfg();
  WiFi.mode(WIFI_STA);
  runPortal(cfg.key.length() == 0);   // force the setup page until a key is saved

  message("Connecting...", "Getting the time");
  configTzTime(TZ_LUX, "pool.ntp.org", "time.google.com");
  struct tm t; for (int i = 0; i < 20 && !getLocalTime(&t, 500); i++) {}
  fetchDeps();
  lastFetch = millis();
}

void loop() {
  static uint32_t lastDraw = 0, pressedAt = 0;
  if (digitalRead(PIN_BTN_R) == LOW) {
    if (!pressedAt) pressedAt = millis();
    else if (millis() - pressedAt > 3000) { runPortal(true); pressedAt = 0; fetchDeps(); }
  } else pressedAt = 0;

  if (millis() - lastFetch > FETCH_EVERY_MS) { lastFetch = millis(); fetchDeps(); }
  if (millis() - lastDraw > 1000) { lastDraw = millis(); render(); }
  delay(20);
}
