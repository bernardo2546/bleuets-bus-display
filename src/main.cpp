// Bleuets bus countdown for the Waveshare ESP32-S3-Touch-LCD-3.5.
// Shows minutes until the next bus at Weimershof/Bleuets quai 1 (live data from the
// mobiliteit.lu OpenData HAFAS API), whether it is late or early, and when to leave.
//
// First start: the screen asks you to join the Wi-Fi "BusDisplay-Setup" with a phone.
// A page opens where you pick the home Wi-Fi and paste the API key. Settings are kept
// in flash. Hold the BOOT button for 3 s to open that page again.

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <ArduinoJson.h>
#include <U8g2lib.h>               // must come before Arduino_GFX so u8g2 fonts are enabled
#include <Arduino_GFX_Library.h>
#include <time.h>

// ---- Board pins (from Waveshare's own examples) ---------------------------
static const int PIN_SPI_MOSI = 1, PIN_SPI_MISO = 2, PIN_SPI_SCLK = 5;
static const int PIN_LCD_DC = 3, PIN_LCD_BL = 6;
static const int PIN_I2C_SDA = 8, PIN_I2C_SCL = 7;
static const int PIN_BTN_BOOT = 0;
static const uint8_t TCA9554_ADDR = 0x20;   // IO expander, pin 1 = LCD reset

// ---- Fixed settings -------------------------------------------------------
static const char *STOP_ID = "300082001";   // Weimershof, Bleuets (HAFAS extId, both quais)
static const char *TZ_LUX  = "CET-1CEST,M3.5.0,M10.5.0/3";
static const uint32_t FETCH_EVERY_MS = 30000;
static const uint8_t BRIGHTNESS = 200;      // 0-255

// ---- Colours --------------------------------------------------------------
static const uint16_t C_BG    = RGB565(18, 16, 22);
static const uint16_t C_PANEL = RGB565(32, 29, 38);
static const uint16_t C_INK   = RGB565(244, 241, 247);
static const uint16_t C_DIM   = RGB565(150, 144, 162);
static const uint16_t C_LINE  = RGB565(226, 0, 122);    // VDL magenta
static const uint16_t C_OK    = RGB565(61, 220, 132);
static const uint16_t C_WARN  = RGB565(255, 176, 32);
static const uint16_t C_BAD   = RGB565(255, 77, 94);
static const uint16_t C_EARLY = RGB565(124, 196, 255);

// Display: ST7796 on SPI, landscape 480x320, drawn into a PSRAM framebuffer then flushed (no flicker)
Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_LCD_DC, GFX_NOT_DEFINED, PIN_SPI_SCLK, PIN_SPI_MOSI, PIN_SPI_MISO);
Arduino_GFX *panel = new Arduino_ST7796(bus, GFX_NOT_DEFINED, 1 /* landscape */, true /* IPS */, 320, 480);
Arduino_Canvas *g = new Arduino_Canvas(480, 320, panel);
static const int W = 480, H = 320;

Preferences prefs;
struct Cfg { String key; int walk; String quai; String lines; } cfg;

struct Dep { String line, dir; time_t when; int delay; bool live, cancelled; };
static Dep deps[16];
static int nDeps = 0;
static time_t lastOk = 0;
static String lastErr = "";
static uint32_t lastFetch = 0;

// ---- Small helpers --------------------------------------------------------
void tcaWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(TCA9554_ADDR); Wire.write(reg); Wire.write(val); Wire.endTransmission();
}

void lcdReset() {
  tcaWrite(0x03, 0xFD);              // config: pin 1 output, others input
  tcaWrite(0x01, 0x02); delay(10);   // reset high
  tcaWrite(0x01, 0x00); delay(10);   // low
  tcaWrite(0x01, 0x02); delay(200);  // high
}

enum Align { LEFT, CENTER, RIGHT };
// Draws text with its baseline at y. Returns the drawn width.
int text(const String &s, int x, int y, const uint8_t *font, uint16_t col, Align a = LEFT, uint8_t size = 1) {
  g->setFont(font);
  g->setTextSize(size);
  g->setTextColor(col);
  int16_t x1, y1; uint16_t w, h;
  g->getTextBounds(s.c_str(), 0, y, &x1, &y1, &w, &h);
  int sx = a == LEFT ? x : a == CENTER ? x - (int)w / 2 : x - (int)w;
  g->setCursor(sx, y);
  g->print(s);
  g->setTextSize(1);
  return w;
}

void pill(const String &s, int x, int y, uint16_t col) {   // y = top
  g->setFont(u8g2_font_helvB18_tf);
  int16_t x1, y1; uint16_t w, h;
  g->getTextBounds(s.c_str(), 0, 0, &x1, &y1, &w, &h);
  g->fillRoundRect(x, y, w + 28, 38, 19, C_PANEL);
  text(s, x + 14, y + 27, u8g2_font_helvB18_tf, col);
}

void message(const String &l1, const String &l2 = "", const String &l3 = "") {
  g->fillScreen(C_BG);
  text(l1, 30, 110, u8g2_font_helvB24_tf, C_INK);
  text(l2, 30, 170, u8g2_font_helvR18_tf, C_DIM);
  text(l3, 30, 205, u8g2_font_helvR18_tf, C_DIM);
  g->flush();
}

// ---- Settings + Wi-Fi -----------------------------------------------------
void loadCfg() {
  prefs.begin("bus", true);
  cfg.key = prefs.getString("key", ""); cfg.walk = prefs.getInt("walk", 2);
  cfg.quai = prefs.getString("quai", "1"); cfg.lines = prefs.getString("lines", "");
  prefs.end();
}
void saveCfg() {
  prefs.begin("bus", false);
  prefs.putString("key", cfg.key); prefs.putInt("walk", cfg.walk);
  prefs.putString("quai", cfg.quai); prefs.putString("lines", cfg.lines);
  prefs.end();
}

void runPortal(bool force) {
  WiFiManager wm;
  char walkBuf[4]; snprintf(walkBuf, sizeof walkBuf, "%d", cfg.walk);
  WiFiManagerParameter pKey("key", "mobiliteit.lu API key", cfg.key.c_str(), 64);
  WiFiManagerParameter pWalk("walk", "Walk to the stop (minutes)", walkBuf, 3);
  WiFiManagerParameter pQuai("quai", "Quai (1, 2, or empty for both)", cfg.quai.c_str(), 2);
  WiFiManagerParameter pLines("lines", "Only these lines, comma separated (empty = all)", cfg.lines.c_str(), 32);
  wm.addParameter(&pKey); wm.addParameter(&pWalk); wm.addParameter(&pQuai); wm.addParameter(&pLines);
  bool changed = false;
  wm.setSaveParamsCallback([&]() { changed = true; });
  wm.setSaveConfigCallback([&]() { changed = true; });
  wm.setConfigPortalTimeout(force ? 600 : 0);
  wm.setConnectTimeout(20);
  message("Wi-Fi setup", "On a phone, join the Wi-Fi", "BusDisplay-Setup  and follow the page");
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

// ---- Data -----------------------------------------------------------------
bool lineAllowed(const String &line) {
  if (cfg.lines.length() == 0) return true;
  String list = "," + cfg.lines + ","; list.replace(" ", "");
  return list.indexOf("," + line + ",") >= 0;
}

time_t parseLocal(const char *date, const char *tm_) {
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
  client.setInsecure();  // public timetable data
  HTTPClient http;
  http.useHTTP10(true);  // no chunked encoding, so the JSON can be stream-parsed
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
  if (err) { lastErr = String("Data error: ") + err.c_str(); return; }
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
    x.line = line; x.dir = d["direction"] | "";
    x.when = rt; x.live = live;
    x.delay = live ? (int)lround((double)(rt - plan) / 60.0) : 0;
    x.cancelled = (d["cancelled"] | false) || !(d["reachable"] | true);
  }
  nDeps = n;
  lastOk = time(nullptr);
  lastErr = "";
}

String shortDir(String s) {           // "Kirchberg, Chambre des Métiers" -> "Kirchberg"
  int c = s.indexOf(',');
  return c > 0 ? s.substring(0, c) : s;
}

// ---- Screen ---------------------------------------------------------------
//  (12) Kirchberg                                 17:42
//
//   7 min                         Leave in 5 min
//                                 [ 2 min late ]
//
//  Next   27 min   47 min
void render() {
  time_t now = time(nullptr);
  struct tm lt; localtime_r(&now, &lt);
  char clk[6]; strftime(clk, sizeof clk, "%H:%M", &lt);
  bool stale = lastOk == 0 || now - lastOk > 120;

  g->fillScreen(C_BG);
  text(clk, W - 24, 46, u8g2_font_helvB24_tf, C_DIM, RIGHT);

  if (lastOk == 0) {
    text(lastErr.length() ? "Can't load buses" : "Loading buses...", 30, 150, u8g2_font_helvB24_tf, C_INK);
    text(lastErr, 30, 195, u8g2_font_helvR18_tf, C_DIM);
    g->flush();
    return;
  }

  // The next bus she can still catch, and an earlier one that's too close to catch.
  int idx = -1, missed = -1;
  for (int i = 0; i < nDeps; i++) {
    if (deps[i].cancelled) continue;
    long secs = (long)(deps[i].when - now);
    if (secs < -30) continue;
    if (secs < cfg.walk * 60L) { if (missed < 0) missed = i; continue; }
    idx = i; break;
  }
  if (idx < 0) {
    text("No bus in the next 2 hours", 30, 170, u8g2_font_helvB24_tf, C_INK);
    g->flush();
    return;
  }
  const Dep &d = deps[idx];
  int mins = max(0L, (long)(d.when - now) / 60);
  int leave = mins - cfg.walk;
  uint16_t col = leave <= 0 ? C_BAD : leave <= 3 ? C_WARN : C_OK;

  // header: line badge + direction
  g->fillCircle(46, 36, 24, C_LINE);
  text(d.line, 46, 46, u8g2_font_helvB24_tf, C_INK, CENTER);
  text(shortDir(d.dir), 84, 46, u8g2_font_helvB24_tf, C_INK);

  // big countdown (92 px digits, doubled)
  String num = String(min(mins, 99));
  int w = text(num, 24, 252, u8g2_font_logisoso92_tn, col, LEFT, 2);
  text("min", 24 + w + 10, 252, u8g2_font_helvB24_tf, C_DIM);

  // right column: when to leave + punctuality
  int x = 312;
  if (leave <= 0) {
    text("Leave", x, 150, u8g2_font_helvB24_tf, col);
    text("now", x, 186, u8g2_font_helvB24_tf, col);
  } else {
    text("Leave in", x, 150, u8g2_font_helvB24_tf, col);
    text(String(leave) + " min", x, 186, u8g2_font_helvB24_tf, col);
  }
  String tag; uint16_t tcol;
  if (!d.live) { tag = "timetable"; tcol = C_DIM; }
  else if (d.delay > 0) { tag = String(d.delay) + " min late"; tcol = C_WARN; }
  else if (d.delay < 0) { tag = String(-d.delay) + " min early"; tcol = C_EARLY; }
  else { tag = "on time"; tcol = C_OK; }
  pill(tag, x, 210, tcol);

  // footer: the following buses, or a warning when the data is old
  g->drawFastHLine(24, 272, W - 48, C_PANEL);
  if (stale) {
    text("No fresh data for " + String((now - lastOk) / 60) + " min", 24, 305, u8g2_font_helvR18_tf, C_BAD);
  } else {
    String foot = missed >= 0 ? "Too late for the one in " + String(max(0L, (long)(deps[missed].when - now) / 60)) + " min.   Then " : "Then ";
    int shown = 0;
    for (int i = idx + 1; i < nDeps && shown < 3; i++) {
      if (deps[i].cancelled) continue;
      foot += (shown ? "  ·  " : "") + String((long)(deps[i].when - now) / 60) + " min";
      shown++;
    }
    if (!shown) foot = missed >= 0 ? "Too late for the one in " + String(max(0L, (long)(deps[missed].when - now) / 60)) + " min" : "";
    text(foot, 24, 305, u8g2_font_helvR18_tf, C_DIM);
  }
  g->flush();
}

// ---------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  pinMode(PIN_BTN_BOOT, INPUT_PULLUP);
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  lcdReset();

  if (!g->begin()) Serial.println("Display init failed");
  g->setUTF8Print(true);
  g->setTextWrap(false);
  g->fillScreen(C_BG);
  g->flush();
  pinMode(PIN_LCD_BL, OUTPUT);
  analogWrite(PIN_LCD_BL, BRIGHTNESS);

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
  if (digitalRead(PIN_BTN_BOOT) == LOW) {
    if (!pressedAt) pressedAt = millis();
    else if (millis() - pressedAt > 3000) { runPortal(true); pressedAt = 0; fetchDeps(); }
  } else pressedAt = 0;

  if (millis() - lastFetch > FETCH_EVERY_MS) { lastFetch = millis(); fetchDeps(); }
  if (millis() - lastDraw > 1000) { lastDraw = millis(); render(); }
  delay(20);
}
