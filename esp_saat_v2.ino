/*
  esp-saat v2
  NodeMCU (ESP8266) + HTU21D (sıcaklık/nem) + SSD1306 128x64 OLED

  - Bloklamayan döngü: ekran, sensör, hava durumu ve sunucuya gönderim ayrı zamanlayıcılarla çalışır
  - Ekranlar: saat, tarih, iç ortam, dış hava, iç–dış, sıcaklık grafiği, nem grafiği (+ geçici mesaj)
  - Kayarak geçiş animasyonları, kayan rakamlı saat, hareketli hava ikonları
  - Sabit ekran ya da otomatik döngü (telefondan seçilir), ayarlar LittleFS'te kalıcı
  - Web arayüzü ve JSON API: http://esp-saat.local
  - OLED koruması: düşük varsayılan parlaklık, piksel kaydırma, gece modu (kıs / kapat)
  - OpenWeather 15 dk'da bir, sunucuya gönderim 12 dk'da bir (ikisi de ayarlanabilir)
  - Kablosuz yükleme (ArduinoOTA)

  Gerekli kütüphaneler (Kütüphane Yöneticisi):
    Adafruit SSD1306, Adafruit GFX Library, Adafruit HTU21DF Library, ArduinoJson (v6 ya da v7)
  Kart: NodeMCU 1.0 (ESP-12E Module), Flash Size: 4MB (FS:1MB OTA:~1019KB)
*/

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_HTU21DF.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <ESP8266HTTPClient.h>
#include <ArduinoOTA.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>

#include "secrets.h"
#include "web_page.h"

// ---------------------------------------------------------------- sabitler
#define HOSTNAME        "esp-saat"
#define TZ_INFO         "<+03>-3"          // Türkiye, yaz saati yok
#define SCREEN_W        128
#define SCREEN_H        64
#define FRAME_MS        40                 // ~25 fps
#define TRANS_MS        350                // ekran geçiş süresi
#define DIGIT_ANIM_MS   300                // saat rakamı kayma süresi
#define SENSOR_MS       30000UL            // iç sensör okuma aralığı
#define HISTORY_LEN     96                 // 24 saat x 15 dk
#define HISTORY_STEP_MS (15UL * 60UL * 1000UL)
#define SHIFT_MS        (120UL * 1000UL)   // piksel kaydırma aralığı
#define WAKE_MS         (120UL * 1000UL)   // gece modunda web işleminden sonra uyanık kalma
#define POST_RETRY_MS   60000UL
#define WEATHER_RETRY_MS 60000UL

#define ALL_SCREENS ((1 << 8) - 1)

enum ScreenId : uint8_t {
  SCR_CLOCK = 0, SCR_DATE, SCR_IN_TEMP, SCR_IN_HUM, SCR_OUTDOOR, SCR_COMPARE, SCR_TEMP_GRAPH, SCR_HUM_GRAPH, SCR_COUNT
};
const char* const SCREEN_KEYS[SCR_COUNT] = {
  "clock", "date", "in_temp", "in_hum", "outdoor", "compare", "temp_graph", "hum_graph"
};

const char* const DAY_SHORT[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
const char* const DAY_LONG[7]  = {"SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"};
const char* const MONTHS[12]   = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

// ---------------------------------------------------------------- ayarlar
struct Config {
  uint8_t  mode        = 1;          // 0 = sabit ekran, 1 = otomatik döngü
  uint8_t  screen      = SCR_CLOCK;  // sabit moddaki ekran
  uint16_t screensMask = ALL_SCREENS;       // döngüye giren ekranlar (bit = ekran)
  uint8_t  rotateSec   = 10;
  uint8_t  contrast    = 255;        // 1-255; düşük değer OLED'i korur
  uint8_t  flip        = 1;          // 1 = ekranı 180° çevir
  uint8_t  nightMode   = 1;          // 0 kapalı, 1 kıs, 2 ekranı kapat
  uint8_t  nightStart  = 0;
  uint8_t  nightEnd    = 7;
  uint8_t  postMin     = 12;
  uint8_t  weatherMin  = 15;
  char     server[96]  = "http://192.168.1.26:5000/add_data";   // Pi
  char     server2[96] = "http://dell7577.home:5000/add_data"; // Dell 7577 (boşsa gönderilmez)
  char     location[32] = "Etimesgut";
} cfg;

// ---------------------------------------------------------------- donanım
Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, -1);
Adafruit_HTU21DF htu;
ESP8266WebServer server(80);

// ---------------------------------------------------------------- durum
bool  htuOk = false;
float inTemp = NAN, inHum = NAN;

float outTemp = NAN, outHum = NAN;
char  outIcon[4] = "";
char  outDesc[16] = "";
bool  weatherValid = false;
uint32_t weatherAt = 0;        // son başarılı çekim (millis)
int   lastWeatherCode = 0;

int   lastPostCode[2] = {0, 0};   // 0 = Pi, 1 = Dell

float histT[HISTORY_LEN], histH[HISTORY_LEN];
uint8_t histHead = 0, histCount = 0;

// zamanlayıcılar
uint32_t tPost[2] = {0, 0};
uint32_t postInterval[2] = {90000UL, 95000UL};  // açılıştan ~1,5 dk sonra ilk gönderim
uint32_t tSensor = 0, tWeather = 0, tHist = 0, tFrame = 0, tShift = 0, tRetryHtu = 0;
uint32_t weatherInterval = 0;
bool servicesStarted = false;

// ekran durumu
uint8_t  currentScreen = SCR_CLOCK, prevScreen = SCR_CLOCK;
uint32_t screenSince = 0, transStart = 0;
bool     inTransition = false;
int8_t   transDir = 1;

int8_t   shiftX = 0, shiftY = 0;
uint8_t  shiftStep = 0;
const int8_t SHIFT_PATTERN[][2] = {{0,0},{1,0},{2,1},{1,1},{0,1},{-1,1},{-2,0},{-1,-1},{0,-1},{1,-1}};
const uint8_t SHIFT_COUNT = sizeof(SHIFT_PATTERN) / sizeof(SHIFT_PATTERN[0]);

bool     displayOn = true;
uint8_t  appliedContrast = 0;
uint32_t lastInteraction = 0;
bool     interacted = false;

char     message[96] = "";
uint32_t msgStart = 0, msgDuration = 0;

// saat rakamı animasyonu
GFXcanvas1* digitCanvas = nullptr;
uint8_t digitW = 20;
const uint8_t DIGIT_H = 28, DIGIT_BASE = 27, COLON_W = 10;
char shownDigits[5] = "    ";
char prevDigits[5]  = "    ";
uint32_t digitChangeAt[4] = {0, 0, 0, 0};

// ================================================================ yardımcılar
bool timeValid() { return time(nullptr) > 1700000000; }

struct tm nowTm() {
  time_t t = time(nullptr);
  struct tm r;
  localtime_r(&t, &r);
  return r;
}

float easeInOut(float p) {
  return p < 0.5f ? 2 * p * p : 1 - (-2 * p + 2) * (-2 * p + 2) / 2;
}

bool validNum(float v) { return !isnan(v); }

// UTF-8 karakteri ekran fontuna (CP437) çevirir. 0 dönerse karakter atlanır.
// forScreen=false: yalnızca ASCII üretir (sunucuya giden JSON için, ör. konum adı)
uint8_t mapCodepoint(uint32_t cp, bool forScreen) {
  switch (cp) {
    // Türkçe: ç ö ü Ç Ö Ü fontta var; ğ ş ı İ Ğ Ş yok, en yakın harfe
    case 0xE7:  return forScreen ? 0x87 : 'c';
    case 0xC7:  return forScreen ? 0x80 : 'C';
    case 0xF6:  return forScreen ? 0x94 : 'o';
    case 0xD6:  return forScreen ? 0x99 : 'O';
    case 0xFC:  return forScreen ? 0x81 : 'u';
    case 0xDC:  return forScreen ? 0x9A : 'U';
    case 0x11F: return 'g';  case 0x11E: return 'G';
    case 0x15F: return 's';  case 0x15E: return 'S';
    case 0x131: return 'i';  case 0x130: return 'I';
    // görünmez karakterler: varyasyon seçicileri, birleştiriciler
    case 0xFE0E: case 0xFE0F: case 0x200D: case 0x200B: return 0;
  }
  if (!forScreen) return '?';
  switch (cp) {
    case 0x2764: case 0x2665: case 0x2661: case 0x1F496: case 0x1F497:
    case 0x1F493: case 0x1F495: case 0x1F49E: case 0x1F9E1: case 0x1F49B:
    case 0x1F49A: case 0x1F499: case 0x1F49C: case 0x1F5A4: case 0x1F90D:
    case 0x2763:
      return 0x03;                                   // ♥
    case 0x263A: case 0x1F600: case 0x1F603: case 0x1F604: case 0x1F60A:
    case 0x1F642: case 0x1F601: case 0x1F606: case 0x1F60D: case 0x1F970:
    case 0x1F917:
      return 0x01;                                   // ☺
    case 0x263B: return 0x02;                        // ☻
    case 0x2666: case 0x2662: case 0x1F48E: return 0x04;  // ♦
    case 0x2663: case 0x2667: return 0x05;           // ♣
    case 0x2660: case 0x2664: return 0x06;           // ♠
    case 0x2022: case 0x25CF: return 0x07;           // •
    case 0x266A: case 0x266B: case 0x1F3B5: case 0x1F3B6:
      return 0x0E;                                   // ♫ (0x0D satır başı sayıldığı için çizilmiyor)
    case 0x263C: case 0x2600: case 0x1F31E: case 0x2B50: case 0x2728: case 0x1F31F:
      return 0x0F;                                   // ☼
    case 0x25BA: case 0x25B6: return 0x10;           // ►
    case 0x25C4: case 0x25C0: return 0x11;           // ◄
    case 0x2191: case 0x2B06: return 0x18;           // ↑
    case 0x2193: case 0x2B07: return 0x19;           // ↓
    case 0x2192: case 0x27A1: return 0x1A;           // →
    case 0x2190: case 0x2B05: return 0x1B;           // ←
    case 0x2194: return 0x1D;                        // ↔
    case 0x25B2: case 0x1F53A: return 0x1E;          // ▲
    case 0x25BC: case 0x1F53B: return 0x1F;          // ▼
    case 0x2302: case 0x1F3E0: return 0x7F;          // ⌂ (ev)
    case 0xE9: return 0x82;  case 0xE2: return 0x83;  case 0xE4: return 0x84;
    case 0xE0: return 0x85;  case 0xEA: return 0x88;  case 0xEB: return 0x89;
    case 0xE8: return 0x8A;  case 0xEF: return 0x8B;  case 0xEE: return 0x8C;
    case 0xC4: return 0x8E;  case 0xC9: return 0x90;  case 0xF4: return 0x93;
    case 0xF2: return 0x95;  case 0xFB: return 0x96;  case 0xF9: return 0x97;
    case 0xE1: return 0xA0;  case 0xED: return 0xA1;  case 0xF3: return 0xA2;
    case 0xFA: return 0xA3;  case 0xF1: return 0xA4;  case 0xD1: return 0xA5;
    case 0xBF: return 0xA8;  case 0xA1: return 0xAD;
    case 0xAB: return 0xAE;  case 0xBB: return 0xAF;
    case 0xDF: return 0xE1;  case 0xB1: return 0xF1;
    case 0xF7: return 0xF6;  case 0xB0: return 0xF8;  // °
    case 0xB2: return 0xFD;  case 0xA3: return 0x9C;  case 0xA5: return 0x9D;
    case 0x20AC: return 'E';                          // € fontta yok
    case 0x2018: case 0x2019: return '\'';
    case 0x201C: case 0x201D: return '"';
    case 0x2013: case 0x2014: return '-';
    case 0x2026: return 0xFA;                         // … yerine ·
  }
  return '?';
}

void transliterate(const String& in, char* out, size_t outLen, bool forScreen) {
  size_t o = 0;
  const uint8_t* s = (const uint8_t*)in.c_str();
  size_t n = in.length();
  for (size_t i = 0; i < n && o + 1 < outLen; ) {
    uint8_t c = s[i];
    if (c < 0x80) { out[o++] = (char)c; i++; continue; }
    uint32_t cp; size_t len;
    if ((c & 0xE0) == 0xC0)      { cp = c & 0x1F; len = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
    else { i++; continue; }                          // bozuk bayt
    if (i + len > n) break;
    for (size_t k = 1; k < len; k++) cp = (cp << 6) | (s[i + k] & 0x3F);
    i += len;
    if (cp >= 0x1F3FB && cp <= 0x1F3FF) continue;   // emoji ten rengi
    uint8_t r = mapCodepoint(cp, forScreen);
    if (r) out[o++] = (char)r;
  }
  out[o] = '\0';
}

// ---------------------------------------------------------------- ayar kaydet / yükle
void loadConfig() {
  File f = LittleFS.open("/config2.json", "r");
  if (!f) return;
  DynamicJsonDocument doc(768);
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) return;
  cfg.mode        = doc["mode"]        | cfg.mode;
  cfg.screen      = doc["screen"]      | cfg.screen;
  cfg.screensMask = doc["screens"]     | cfg.screensMask;
  cfg.rotateSec   = doc["rotate_sec"]  | cfg.rotateSec;
  cfg.contrast    = doc["contrast"]    | cfg.contrast;
  cfg.flip        = doc["flip"]        | cfg.flip;
  cfg.nightMode   = doc["night_mode"]  | cfg.nightMode;
  cfg.nightStart  = doc["night_start"] | cfg.nightStart;
  cfg.nightEnd    = doc["night_end"]   | cfg.nightEnd;
  cfg.postMin     = doc["post_min"]    | cfg.postMin;
  cfg.weatherMin  = doc["weather_min"] | cfg.weatherMin;
  const char* s = doc["server"];
  if (s) strlcpy(cfg.server, s, sizeof(cfg.server));
  const char* s2 = doc["server2"];
  if (s2) strlcpy(cfg.server2, s2, sizeof(cfg.server2));
  const char* l = doc["location"];
  if (l) strlcpy(cfg.location, l, sizeof(cfg.location));
  if (cfg.screen >= SCR_COUNT) cfg.screen = SCR_CLOCK;
}

void saveConfig() {
  DynamicJsonDocument doc(768);
  doc["mode"] = cfg.mode;
  doc["screen"] = cfg.screen;
  doc["screens"] = cfg.screensMask;
  doc["rotate_sec"] = cfg.rotateSec;
  doc["contrast"] = cfg.contrast;
  doc["flip"] = cfg.flip;
  doc["night_mode"] = cfg.nightMode;
  doc["night_start"] = cfg.nightStart;
  doc["night_end"] = cfg.nightEnd;
  doc["post_min"] = cfg.postMin;
  doc["weather_min"] = cfg.weatherMin;
  doc["server"] = cfg.server;
  doc["server2"] = cfg.server2;
  doc["location"] = cfg.location;
  File f = LittleFS.open("/config2.json", "w");
  if (!f) return;
  serializeJson(doc, f);
  f.close();
}

// ---------------------------------------------------------------- geçmiş (grafikler)
#define HIST_FILE  "/hist.bin"
#define HIST_MAGIC 0x48535432UL
#define GRAPH_MIN_POINTS 4          // döngüde grafiğin gösterilmesi için en az 1 saatlik veri
uint32_t histLastEpoch = 0;         // son noktanın zamanı (unix)
bool histReady = false;             // saat senkronlandıktan sonra geçmiş hizalandı mı

void clearHistory() {
  for (int i = 0; i < HISTORY_LEN; i++) { histT[i] = NAN; histH[i] = NAN; }
  histHead = 0; histCount = 0; histLastEpoch = 0;
}

void saveHistory() {
  File f = LittleFS.open(HIST_FILE, "w");
  if (!f) return;
  uint32_t m = HIST_MAGIC;
  f.write((const uint8_t*)&m, 4);
  f.write((const uint8_t*)&histLastEpoch, 4);
  f.write(&histHead, 1);
  f.write(&histCount, 1);
  f.write((const uint8_t*)histT, sizeof(histT));
  f.write((const uint8_t*)histH, sizeof(histH));
  f.close();
}

void loadHistory() {
  File f = LittleFS.open(HIST_FILE, "r");
  if (!f) return;
  uint32_t m = 0;
  bool ok = f.read((uint8_t*)&m, 4) == 4 && m == HIST_MAGIC &&
            f.read((uint8_t*)&histLastEpoch, 4) == 4 &&
            f.read(&histHead, 1) == 1 && f.read(&histCount, 1) == 1 &&
            f.read((uint8_t*)histT, sizeof(histT)) == sizeof(histT) &&
            f.read((uint8_t*)histH, sizeof(histH)) == sizeof(histH);
  f.close();
  if (!ok || histHead >= HISTORY_LEN || histCount > HISTORY_LEN) clearHistory();
}

int histValidCount(const float* arr) {
  int n = 0;
  for (int i = 0; i < HISTORY_LEN; i++) if (!isnan(arr[i])) n++;
  return n;
}

void pushHistory(float t, float h) {
  histT[histHead] = t;
  histH[histHead] = h;
  histHead = (histHead + 1) % HISTORY_LEN;
  if (histCount < HISTORY_LEN) histCount++;
}

float histAt(const float* arr, uint8_t i) {  // i = 0 en eski
  return arr[(histHead + HISTORY_LEN - histCount + i) % HISTORY_LEN];
}

// ================================================================ sensör, hava, sunucu
void readSensor() {
  if (!htuOk) return;
  float t = htu.readTemperature();
  float h = htu.readHumidity();
  if (!isnan(t) && t > -40 && t < 85) inTemp = t;
  if (!isnan(h) && h > 0 && h <= 100) inHum = h;
}

bool fetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClient client;
  HTTPClient http;
  http.setTimeout(5000);
  http.useHTTP10(true);
  String url = String("http://api.openweathermap.org/data/2.5/weather?lat=") + String(OWM_LAT, 4) +
               "&lon=" + String(OWM_LON, 4) + "&units=metric&appid=" + OWM_API_KEY;
  if (!http.begin(client, url)) return false;
  int code = http.GET();
  lastWeatherCode = code;
  if (code != 200) { http.end(); return false; }

  DynamicJsonDocument filter(256);
  filter["main"]["temp"] = true;
  filter["main"]["humidity"] = true;
  filter["weather"][0]["icon"] = true;
  filter["weather"][0]["main"] = true;

  DynamicJsonDocument doc(512);
  DeserializationError err = deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err || doc["main"]["temp"].isNull()) return false;

  outTemp = doc["main"]["temp"].as<float>();
  outHum  = doc["main"]["humidity"].as<float>();
  strlcpy(outIcon, doc["weather"][0]["icon"] | "", sizeof(outIcon));
  strlcpy(outDesc, doc["weather"][0]["main"] | "", sizeof(outDesc));
  weatherValid = true;
  weatherAt = millis();
  return true;
}

// Flask /add_data tarih/saati kendisi atadığı için yalnızca anlık değerleri gönderiyoruz
// (date/time alanları eski kodla uyumluluk için duruyor, ISO biçiminde).
const char* serverUrl(uint8_t i) { return i == 0 ? cfg.server : cfg.server2; }

bool postReading(uint8_t idx) {
  const char* url = serverUrl(idx);
  if (WiFi.status() != WL_CONNECTED || url[0] == '\0') return false;
  if (!validNum(inTemp) || !validNum(inHum)) return false;

  DynamicJsonDocument doc(384);
  if (timeValid()) {
    struct tm t = nowTm();
    char d[11], hm[6];
    strftime(d, sizeof(d), "%Y-%m-%d", &t);
    strftime(hm, sizeof(hm), "%H:%M", &t);
    doc["date"] = d;
    doc["time"] = hm;
  }
  doc["sensor_temp"] = serialized(String(inTemp, 1));
  doc["sensor_hum"]  = serialized(String(inHum, 1));
  // Dış hava 1 saatten eskiyse gönderme (null)
  bool wOk = weatherValid && (millis() - weatherAt < 3600000UL);
  if (wOk) {
    doc["openweather_temp"] = serialized(String(outTemp, 1));
    doc["openweather_hum"]  = serialized(String(outHum, 0));
  } else {
    doc["openweather_temp"] = nullptr;
    doc["openweather_hum"]  = nullptr;
  }
  doc["location"] = cfg.location;

  String body;
  serializeJson(doc, body);

  WiFiClient client;
  HTTPClient http;
  http.setTimeout(3000);
  if (!http.begin(client, url)) { lastPostCode[idx] = -1; return false; }
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  http.end();
  lastPostCode[idx] = code;
  bool ok = code >= 200 && code < 300;
  Serial.printf("POST[%u] %s -> %d\n", idx, url, code);
  return ok;
}

// ================================================================ çizim yardımcıları
void textAt(int x, int y, const char* s, uint8_t size) {
  display.setFont(nullptr);
  display.setTextSize(size);
  display.setCursor(x, y);
  display.print(s);
}

int textW(const char* s, uint8_t size) { return strlen(s) * 6 * size - size; }

void textCenter(int cx, int y, const char* s, uint8_t size) { textAt(cx - textW(s, size) / 2, y, s, size); }

void textRight(int rx, int y, const char* s, uint8_t size) { textAt(rx - textW(s, size), y, s, size); }

// GFX fontu ile yazı; genişliği döndürür
int fontText(const GFXfont* f, int x, int baseline, const char* s) {
  int16_t bx, by; uint16_t bw, bh;
  display.setFont(f);
  display.setTextSize(1);
  display.getTextBounds(s, 0, 0, &bx, &by, &bw, &bh);
  display.setCursor(x, baseline);
  display.print(s);
  display.setFont(nullptr);
  return bx + bw;
}

int fontTextW(const GFXfont* f, const char* s) {
  int16_t bx, by; uint16_t bw, bh;
  display.setFont(f);
  display.setTextSize(1);  // önceki büyük başlığın boyutu ölçümü 2 katına çıkarıyordu
  display.getTextBounds(s, 0, 0, &bx, &by, &bw, &bh);
  display.setFont(nullptr);
  return bx + bw;
}

void degreeC(int x, int y, uint8_t size) {  // küçük derece işareti + C
  int r = size + 1;
  display.drawCircle(x + r, y + r, r, SSD1306_WHITE);
  if (size >= 2) display.drawCircle(x + r, y + r, r - 1, SSD1306_WHITE);
  textAt(x + 2 * r + 3, y, "C", size);
}

void dottedH(int x0, int x1, int y) {
  for (int x = x0; x <= x1; x += 3) display.drawPixel(x, y, SSD1306_WHITE);
}

void dottedV(int x, int y0, int y1) {
  for (int y = y0; y <= y1; y += 3) display.drawPixel(x, y, SSD1306_WHITE);
}

// ---------------------------------------------------------------- hava ikonları (32x32 kutu)
void cloudShape(int x, int y) {
  display.fillCircle(x + 8, y + 9, 5, SSD1306_WHITE);
  display.fillCircle(x + 15, y + 6, 7, SSD1306_WHITE);
  display.fillCircle(x + 22, y + 10, 5, SSD1306_WHITE);
  display.fillRoundRect(x + 3, y + 9, 25, 7, 3, SSD1306_WHITE);
}

void sunShape(int cx, int cy, int r, uint32_t ms) {
  display.fillCircle(cx, cy, r, SSD1306_WHITE);
  float rot = (ms % 8000) / 8000.0f * (PI / 2);
  for (int k = 0; k < 8; k++) {
    float a = k * PI / 4 + rot;
    float c = cosf(a), s = sinf(a);
    display.drawLine(cx + c * (r + 3), cy + s * (r + 3), cx + c * (r + 7), cy + s * (r + 7), SSD1306_WHITE);
  }
}

void moonShape(int cx, int cy) {
  display.fillCircle(cx, cy, 9, SSD1306_WHITE);
  display.fillCircle(cx + 5, cy - 4, 8, SSD1306_BLACK);
}

void weatherIcon(int x, int y, const char* icon, uint32_t ms) {
  int code = atoi(icon);
  bool night = icon[0] && icon[2] == 'n';
  int drift = (int)roundf(sinf(ms / 900.0f) * 2);
  switch (code) {
    case 1:
      if (night) moonShape(x + 15, y + 15); else sunShape(x + 16, y + 16, 7, ms);
      break;
    case 2:
      if (night) moonShape(x + 21, y + 9); else sunShape(x + 22, y + 9, 5, ms);
      cloudShape(x + drift, y + 12);
      break;
    case 3: case 4:
      cloudShape(x + 2 + drift, y + 8);
      break;
    case 9: case 10:
      cloudShape(x + 2, y + 2);
      for (int k = 0; k < 3; k++) {
        int dy = (ms / 50 + k * 4) % 12;
        int dx = x + 8 + k * 7;
        display.drawLine(dx, y + 19 + dy, dx - 1, y + 21 + dy, SSD1306_WHITE);
      }
      break;
    case 11:
      cloudShape(x + 2, y + 2);
      if ((ms / 120) % 10 < 3) {
        display.fillTriangle(x + 16, y + 17, x + 11, y + 25, x + 16, y + 25, SSD1306_WHITE);
        display.fillTriangle(x + 14, y + 24, x + 19, y + 24, x + 12, y + 32, SSD1306_WHITE);
      }
      break;
    case 13:
      cloudShape(x + 2, y + 2);
      for (int k = 0; k < 4; k++) {
        int dy = (ms / 120 + k * 3) % 13;
        int dx = x + 7 + k * 6 + (int)roundf(sinf((ms / 300.0f) + k) * 1.5f);
        display.fillRect(dx, y + 19 + dy, 2, 2, SSD1306_WHITE);
      }
      break;
    case 50:
      for (int k = 0; k < 4; k++) {
        int off = ((ms / 150) + k * 3) % 6;
        for (int px = 2; px < 30; px += 6) {
          display.drawFastHLine(x + px + off - 3, y + 8 + k * 5, 4, SSD1306_WHITE);
        }
      }
      break;
    default:
      cloudShape(x + 2 + drift, y + 8);
  }
}

// ================================================================ ekranlar
void updateClockDigits() {
  if (!timeValid()) return;
  struct tm t = nowTm();
  char d[5];
  snprintf(d, sizeof(d), "%02d%02d", t.tm_hour, t.tm_min);
  for (int i = 0; i < 4; i++) {
    if (d[i] != shownDigits[i]) {
      prevDigits[i] = (shownDigits[i] == ' ') ? d[i] : shownDigits[i];
      digitChangeAt[i] = (shownDigits[i] == ' ') ? 0 : millis();
      shownDigits[i] = d[i];
    }
  }
}

void drawDigit(int i, int x, int y) {
  digitCanvas->fillScreen(0);
  digitCanvas->setFont(&FreeSansBold18pt7b);
  digitCanvas->setTextColor(1);
  uint32_t el = millis() - digitChangeAt[i];
  char cur[2] = {shownDigits[i], 0};
  if (digitChangeAt[i] != 0 && el < DIGIT_ANIM_MS) {
    char old[2] = {prevDigits[i], 0};
    int off = (int)(easeInOut(el / (float)DIGIT_ANIM_MS) * DIGIT_H);
    digitCanvas->setCursor(0, DIGIT_BASE - off);
    digitCanvas->print(old);
    digitCanvas->setCursor(0, DIGIT_BASE - off + DIGIT_H);
    digitCanvas->print(cur);
  } else {
    digitCanvas->setCursor(0, DIGIT_BASE);
    digitCanvas->print(cur);
  }
  display.drawBitmap(x, y, digitCanvas->getBuffer(), digitW, DIGIT_H, SSD1306_WHITE);
}

void screenClock(int ox, int oy) {
  if (!timeValid() || shownDigits[0] == ' ') {
    textCenter(ox + 64, oy + 20, "--:--", 3);
    return;
  }
  int total = digitW * 4 + COLON_W;
  int x = ox + (SCREEN_W - total) / 2;
  int y = oy + 4;
  drawDigit(0, x, y);
  drawDigit(1, x + digitW, y);
  struct tm t = nowTm();
  if (t.tm_sec % 2 == 0) {
    int cx = x + digitW * 2 + COLON_W / 2 - 2;
    display.fillRect(cx, y + 9, 4, 4, SSD1306_WHITE);
    display.fillRect(cx, y + 20, 4, 4, SSD1306_WHITE);
  }
  drawDigit(2, x + digitW * 2 + COLON_W, y);
  drawDigit(3, x + digitW * 3 + COLON_W, y);

  char line[16];
  snprintf(line, sizeof(line), "%s %d", DAY_SHORT[t.tm_wday], t.tm_mday);
  textCenter(ox + 64, oy + 44, line, 2);
}

void screenDate(int ox, int oy) {
  if (!timeValid()) { textCenter(ox + 64, oy + 24, "NO DATE", 2); return; }
  struct tm t = nowTm();
  char buf[12];
  snprintf(buf, sizeof(buf), "%d", t.tm_mday);
  int w = fontTextW(&FreeSansBold18pt7b, buf);
  fontText(&FreeSansBold18pt7b, ox + 30 - w / 2, oy + 30, buf);
  textAt(ox + 66, oy + 2, MONTHS[t.tm_mon], 2);
  snprintf(buf, sizeof(buf), "%d", t.tm_year + 1900);
  textAt(ox + 66, oy + 20, buf, 2);
  textCenter(ox + 64, oy + 44, DAY_LONG[t.tm_wday], 2);
}

// Başlık (büyük) + tek büyük değer
void bigValue(int ox, int oy, const char* title, const char* val, bool isTemp) {
  textCenter(ox + 64, oy + 1, title, 2);
  int w = fontTextW(&FreeSansBold18pt7b, val);
  int extra = isTemp ? 22 : 0;
  int x = ox + (SCREEN_W - w - extra) / 2;
  int end = fontText(&FreeSansBold18pt7b, x, oy + 56, val);
  if (isTemp) degreeC(x + end + 2, oy + 30, 2);
}

void screenInTemp(int ox, int oy) {
  if (!validNum(inTemp)) { textCenter(ox + 64, oy + 1, "INSIDE", 2); textCenter(ox + 64, oy + 32, htuOk ? "WAIT" : "NO SENSOR", 2); return; }
  char buf[12];
  snprintf(buf, sizeof(buf), "%.1f", inTemp);
  bigValue(ox, oy, "INSIDE", buf, true);
}

void screenInHum(int ox, int oy) {
  if (!validNum(inHum)) { textCenter(ox + 64, oy + 1, "INSIDE", 2); textCenter(ox + 64, oy + 32, htuOk ? "WAIT" : "NO SENSOR", 2); return; }
  char buf[12];
  snprintf(buf, sizeof(buf), "%d%%", (int)roundf(inHum));
  bigValue(ox, oy, "INSIDE", buf, false);
}

void screenOutdoor(int ox, int oy) {
  textCenter(ox + 64, oy + 1, "OUTSIDE", 2);
  if (!weatherValid) { textCenter(ox + 64, oy + 32, "NO DATA", 2); return; }
  weatherIcon(ox + 1, oy + 22, outIcon, millis());
  char buf[12];
  snprintf(buf, sizeof(buf), "%.1f", outTemp);
  int w = fontTextW(&FreeSansBold18pt7b, buf);
  int x = ox + 36 + (SCREEN_W - 36 - w - 8) / 2;
  int end = fontText(&FreeSansBold18pt7b, x, oy + 56, buf);
  display.drawCircle(x + end + 4, oy + 33, 3, SSD1306_WHITE);  // derece işareti
  display.drawCircle(x + end + 4, oy + 33, 2, SSD1306_WHITE);
}

void screenCompare(int ox, int oy) {
  textCenter(ox + 32, oy + 1, "IN", 2);
  textCenter(ox + 96, oy + 1, "OUT", 2);
  dottedV(ox + 64, oy + 2, oy + 60);
  char buf[16];
  if (validNum(inTemp)) { snprintf(buf, sizeof(buf), "%.1f", inTemp); textCenter(ox + 32, oy + 22, buf, 2); }
  if (validNum(inHum))  { snprintf(buf, sizeof(buf), "%d%%", (int)roundf(inHum)); textCenter(ox + 32, oy + 44, buf, 2); }
  if (weatherValid) {
    snprintf(buf, sizeof(buf), "%.1f", outTemp); textCenter(ox + 96, oy + 22, buf, 2);
    snprintf(buf, sizeof(buf), "%d%%", (int)roundf(outHum)); textCenter(ox + 96, oy + 44, buf, 2);
  } else {
    textCenter(ox + 96, oy + 22, "--", 2);
  }
}

void screenGraph(int ox, int oy, bool isTemp) {
  const float* arr = isTemp ? histT : histH;
  textAt(ox + 2, oy + 1, isTemp ? "TEMP" : "HUM", 2);
  char buf[12];
  float now = isTemp ? inTemp : inHum;
  if (validNum(now)) {
    if (isTemp) snprintf(buf, sizeof(buf), "%.1f", now); else snprintf(buf, sizeof(buf), "%d%%", (int)roundf(now));
    textRight(ox + 126, oy + 1, buf, 2);
  }

  int n = 0;
  float mn = 1e9, mx = -1e9;
  for (int i = 0; i < histCount; i++) {
    float v = histAt(arr, i);
    if (isnan(v)) continue;
    n++;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  if (n < 2) {
    uint32_t el = millis() - tHist;
    int mins = histReady && el < HISTORY_STEP_MS ? (int)((HISTORY_STEP_MS - el + 59999UL) / 60000UL) : 15;
    if (n == 0) mins += 15;
    char w[16];
    snprintf(w, sizeof(w), "~%d MIN", mins);
    textCenter(ox + 64, oy + 34, w, 2);
    return;
  }
  float minRange = isTemp ? 2.0f : 6.0f;
  if (mx - mn < minRange) { float mid = (mx + mn) / 2; mn = mid - minRange / 2; mx = mid + minRange / 2; }

  // çizim alanı: tüm genişlik, başlığın altı (24 saat = 96 nokta)
  const int px0 = ox + 3, pw = 121, py0 = oy + 20, ph = 41;
  const int py1 = py0 + ph;
  dottedH(px0, px0 + pw, py0);
  dottedH(px0, px0 + pw, py1);

  uint8_t myId = isTemp ? SCR_TEMP_GRAPH : SCR_HUM_GRAPH;
  float reveal = (myId == currentScreen) ? (millis() - screenSince) / 700.0f : 1.0f;
  if (reveal > 1) reveal = 1;
  int startIdx = HISTORY_LEN - histCount;
  int visibleUntil = (int)(HISTORY_LEN * reveal);
  int lastX = -1, lastY = -1;
  for (int i = 0; i < histCount; i++) {
    int xi = startIdx + i;
    if (xi > visibleUntil) break;
    float v = histAt(arr, i);
    if (isnan(v)) { lastX = -1; continue; }
    int x = px0 + xi * pw / (HISTORY_LEN - 1);
    int y = py1 - (int)roundf((v - mn) / (mx - mn) * ph);
    if (lastX >= 0) {
      display.drawLine(lastX, lastY, x, y, SSD1306_WHITE);
      display.drawLine(lastX, lastY + 1, x, y + 1, SSD1306_WHITE);  // kalın çizgi
    } else {
      display.drawPixel(x, y, SSD1306_WHITE);
    }
    lastX = x; lastY = y;
  }
  if (reveal >= 1 && lastX >= 0 && (millis() / 500) % 2 == 0) display.fillCircle(lastX, lastY, 3, SSD1306_WHITE);
}

void screenMessage(int ox, int oy) {
  int w = textW(message, 3);
  if (w <= SCREEN_W - 4) {
    textCenter(ox + 64, oy + 21, message, 3);
  } else {
    int span = w + SCREEN_W;
    int pos = ((millis() - msgStart) / 20) % span;  // 50 px/sn
    textAt(ox + SCREEN_W - pos, oy + 21, message, 3);
  }
}

void drawScreen(uint8_t id, int ox, int oy) {
  switch (id) {
    case SCR_CLOCK:      screenClock(ox, oy); break;
    case SCR_DATE:       screenDate(ox, oy); break;
    case SCR_IN_TEMP:    screenInTemp(ox, oy); break;
    case SCR_IN_HUM:     screenInHum(ox, oy); break;
    case SCR_OUTDOOR:    screenOutdoor(ox, oy); break;
    case SCR_COMPARE:    screenCompare(ox, oy); break;
    case SCR_TEMP_GRAPH: screenGraph(ox, oy, true); break;
    case SCR_HUM_GRAPH:  screenGraph(ox, oy, false); break;
  }
}

void showStatus(const char* l1, const char* l2) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  textCenter(64, 16, l1, 2);
  textCenter(64, 44, l2, 1);
  display.display();
}

// ================================================================ ekran yönetimi
bool messageActive() { return message[0] && (millis() - msgStart < msgDuration); }

void goToScreen(uint8_t s, int8_t dir) {
  if (s >= SCR_COUNT || s == currentScreen) return;
  prevScreen = currentScreen;
  currentScreen = s;
  transDir = dir;
  transStart = millis();
  inTransition = true;
  screenSince = millis();
}

// Döngüde gösterilecek kadar verisi var mı?
bool screenHasData(uint8_t s) {
  switch (s) {
    case SCR_OUTDOOR:    return weatherValid;
    case SCR_TEMP_GRAPH: return histValidCount(histT) >= GRAPH_MIN_POINTS;
    case SCR_HUM_GRAPH:  return histValidCount(histH) >= GRAPH_MIN_POINTS;
    default:             return true;
  }
}

uint8_t nextScreen(uint8_t from, int8_t dir, bool onlyEnabled) {
  for (int i = 1; i <= SCR_COUNT; i++) {
    uint8_t s = (uint8_t)(((int)from + dir * i + SCR_COUNT * 2) % SCR_COUNT);
    if (!onlyEnabled) return s;
    if ((cfg.screensMask & (1 << s)) && screenHasData(s)) return s;
  }
  return from;
}

void updateRotation() {
  if (cfg.mode == 0) {
    if (currentScreen != cfg.screen) goToScreen(cfg.screen, 1);
    return;
  }
  if (!(cfg.screensMask & ALL_SCREENS)) return;
  if (!(cfg.screensMask & (1 << currentScreen)) || !screenHasData(currentScreen)) { goToScreen(nextScreen(currentScreen, 1, true), 1); return; }
  uint32_t dur = (uint32_t)cfg.rotateSec * 1000UL * (currentScreen == SCR_CLOCK ? 2 : 1);
  if (millis() - screenSince >= dur) {
    uint8_t n = nextScreen(currentScreen, 1, true);
    if (n == currentScreen) screenSince = millis(); else goToScreen(n, 1);
  }
}

bool isNightNow() {
  if (cfg.nightMode == 0 || !timeValid() || cfg.nightStart == cfg.nightEnd) return false;
  int h = nowTm().tm_hour;
  if (cfg.nightStart < cfg.nightEnd) return h >= cfg.nightStart && h < cfg.nightEnd;
  return h >= cfg.nightStart || h < cfg.nightEnd;
}

void setContrast(uint8_t c) {
  if (c == appliedContrast) return;
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(c);
  appliedContrast = c;
}

void updatePower() {
  bool awake = interacted && (millis() - lastInteraction < WAKE_MS);
  bool night = isNightNow() && !awake && !messageActive();
  bool wantOn = !(night && cfg.nightMode == 2);
  if (wantOn != displayOn) {
    display.ssd1306_command(wantOn ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);
    displayOn = wantOn;
  }
  setContrast(night && cfg.nightMode == 1 ? 1 : cfg.contrast);
}

void renderFrame() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  int sx = shiftX, sy = shiftY;
  if (messageActive()) {
    screenMessage(sx, sy);
  } else if (inTransition) {
    float p = (millis() - transStart) / (float)TRANS_MS;
    if (p >= 1) {
      inTransition = false;
      drawScreen(currentScreen, sx, sy);
    } else {
      int d = (int)(easeInOut(p) * SCREEN_W);
      drawScreen(prevScreen, sx - transDir * d, sy);
      drawScreen(currentScreen, sx + transDir * (SCREEN_W - d), sy);
    }
  } else {
    drawScreen(currentScreen, sx, sy);
  }
  display.display();
}

// ================================================================ web / API
void markInteraction() { lastInteraction = millis(); interacted = true; }

void sendState() {
  DynamicJsonDocument doc(1024);
  doc["mode"] = cfg.mode ? "rotate" : "fixed";
  doc["screen"] = cfg.screen;
  doc["current"] = currentScreen;
  doc["current_key"] = SCREEN_KEYS[currentScreen];
  doc["screens"] = cfg.screensMask;
  doc["rotate_sec"] = cfg.rotateSec;
  doc["contrast"] = cfg.contrast;
  doc["flip"] = cfg.flip;
  doc["night_mode"] = cfg.nightMode;
  doc["night_start"] = cfg.nightStart;
  doc["night_end"] = cfg.nightEnd;
  doc["night_now"] = isNightNow();
  doc["post_min"] = cfg.postMin;
  doc["weather_min"] = cfg.weatherMin;
  doc["server"] = cfg.server;
  doc["server2"] = cfg.server2;
  doc["location"] = cfg.location;
  if (validNum(inTemp)) doc["in_temp"] = inTemp; else doc["in_temp"] = nullptr;
  if (validNum(inHum))  doc["in_hum"]  = inHum;  else doc["in_hum"]  = nullptr;
  if (weatherValid) { doc["out_temp"] = outTemp; doc["out_hum"] = outHum; }
  else { doc["out_temp"] = nullptr; doc["out_hum"] = nullptr; }
  doc["out_icon"] = outIcon;
  doc["out_desc"] = outDesc;
  doc["weather_age_s"] = weatherValid ? (long)((millis() - weatherAt) / 1000) : -1;
  doc["weather_code"] = lastWeatherCode;
  doc["last_post_code"] = lastPostCode[0];
  doc["last_post_code2"] = lastPostCode[1];
  doc["message_active"] = messageActive();  // metin ekran koduna çevrildiği için geri gönderilmiyor
  if (timeValid()) {
    struct tm t = nowTm();
    char b[20];
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M", &t);
    doc["time"] = b;
  } else {
    doc["time"] = "saat yok";
  }
  doc["ip"] = WiFi.localIP().toString();
  doc["rssi"] = WiFi.RSSI();
  doc["uptime_s"] = millis() / 1000;
  doc["heap"] = ESP.getFreeHeap();
  doc["history_points"] = histCount;
  String out;
  serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, "application/json", out);
}

int argInt(const char* name, int lo, int hi, int def) {
  long v = server.arg(name).toInt();
  if (v < lo || v > hi) return def;
  return (int)v;
}

void handleSet() {
  markInteraction();
  bool changed = false;

  if (server.hasArg("mode")) {
    String v = server.arg("mode");
    cfg.mode = (v == "rotate" || v == "1") ? 1 : 0;
    if (cfg.mode == 0) cfg.screen = currentScreen;  // döngüyü kapatınca ekranda kalan sabitlenir
    screenSince = millis();
    changed = true;
  }
  if (server.hasArg("screen")) {
    String v = server.arg("screen");
    int s = -1; int8_t dir = 1;
    if (v == "next") s = nextScreen(currentScreen, 1, false);
    else if (v == "prev") { s = nextScreen(currentScreen, -1, false); dir = -1; }
    else {
      for (int i = 0; i < SCR_COUNT; i++) if (v == SCREEN_KEYS[i]) s = i;
      if (s < 0 && v.length() && isDigit(v[0])) s = v.toInt();
    }
    if (s >= 0 && s < SCR_COUNT) {
      if (s < currentScreen && v != "next") dir = -1;
      cfg.mode = 0;              // ekran seçmek = o ekranda sabitle
      cfg.screen = s;
      goToScreen(s, dir);
      changed = true;
    }
  }
  if (server.hasArg("screens"))     { cfg.screensMask = argInt("screens", 0, ALL_SCREENS, cfg.screensMask); changed = true; }
  if (server.hasArg("rotate_sec"))  { cfg.rotateSec   = argInt("rotate_sec", 3, 120, cfg.rotateSec); changed = true; }
  if (server.hasArg("contrast"))    { cfg.contrast    = argInt("contrast", 1, 255, cfg.contrast); changed = true; }
  if (server.hasArg("flip")) {
    cfg.flip = argInt("flip", 0, 1, cfg.flip);
    display.setRotation(cfg.flip ? 2 : 0);
    changed = true;
  }
  if (server.hasArg("night_mode"))  { cfg.nightMode   = argInt("night_mode", 0, 2, cfg.nightMode); changed = true; }
  if (server.hasArg("night_start")) { cfg.nightStart  = argInt("night_start", 0, 23, cfg.nightStart); changed = true; }
  if (server.hasArg("night_end"))   { cfg.nightEnd    = argInt("night_end", 0, 23, cfg.nightEnd); changed = true; }
  if (server.hasArg("post_min"))    { cfg.postMin     = argInt("post_min", 1, 120, cfg.postMin); changed = true; }
  if (server.hasArg("weather_min")) {
    cfg.weatherMin = argInt("weather_min", 10, 120, cfg.weatherMin);
    if (weatherValid) weatherInterval = cfg.weatherMin * 60000UL;
    changed = true;
  }
  if (server.hasArg("server")) {
    String v = server.arg("server"); v.trim();
    if (v.length() == 0 || (v.startsWith("http://") && v.length() < sizeof(cfg.server))) {
      strlcpy(cfg.server, v.c_str(), sizeof(cfg.server)); changed = true;
    }
  }
  if (server.hasArg("server2")) {
    String v = server.arg("server2"); v.trim();
    if (v.length() == 0 || (v.startsWith("http://") && v.length() < sizeof(cfg.server2))) {
      strlcpy(cfg.server2, v.c_str(), sizeof(cfg.server2)); changed = true;
    }
  }
  if (server.hasArg("location")) {
    String v = server.arg("location"); v.trim();
    if (v.length() > 0) { transliterate(v, cfg.location, sizeof(cfg.location), false); changed = true; }
  }
  if (server.hasArg("post_min")) { postInterval[0] = postInterval[1] = cfg.postMin * 60000UL; }
  if (changed) saveConfig();
  sendState();
}

void handleMessage() {
  markInteraction();
  String text = server.arg("text");
  int sec = argInt("sec", 0, 3600, 60);
  if (text.length() == 0 || sec == 0) {
    message[0] = '\0';
  } else {
    transliterate(text, message, sizeof(message), true);
    msgStart = millis();
    msgDuration = (uint32_t)sec * 1000UL;
  }
  sendState();
}

void handleRefresh() {
  markInteraction();
  tWeather = millis();
  weatherInterval = 0;  // bir sonraki döngüde çek
  sendState();
}

void startServices() {
  ArduinoOTA.setHostname(HOSTNAME);
  if (strlen(OTA_PASSWORD) > 0) ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([]() {
    display.ssd1306_command(SSD1306_DISPLAYON);
    setContrast(cfg.contrast);
    showStatus("UPDATE", "do not unplug");
  });
  ArduinoOTA.onProgress([](unsigned int p, unsigned int total) {
    static uint8_t lastPct = 255;
    uint8_t pct = (uint8_t)(p * 100UL / total);
    if (pct == lastPct) return;
    lastPct = pct;
    display.fillRect(10, 54, 108, 6, SSD1306_BLACK);
    display.drawRect(10, 54, 108, 6, SSD1306_WHITE);
    display.fillRect(12, 56, 104 * pct / 100, 2, SSD1306_WHITE);
    display.display();
  });
  ArduinoOTA.onEnd([]() { showStatus("DONE", "restarting"); });
  ArduinoOTA.begin();                    // mDNS'i (esp-saat.local) de başlatır
  MDNS.addService("http", "tcp", 80);

  server.on("/", []() { server.send_P(200, "text/html", INDEX_HTML); });
  server.on("/api/state", []() { sendState(); });
  server.on("/api/set", handleSet);
  server.on("/api/message", handleMessage);
  server.on("/api/refresh", handleRefresh);
  server.onNotFound([]() { server.send(404, "text/plain", "not found"); });
  server.begin();
  servicesStarted = true;
  Serial.printf("Hazir: http://%s.local  (%s)\n", HOSTNAME, WiFi.localIP().toString().c_str());
}

// ================================================================ setup / loop
void setup() {
  Serial.begin(115200);
  Serial.println();

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println(F("SSD1306 bulunamadi"));
    for (;;) delay(1000);
  }
  display.setTextWrap(false);
  display.setRotation(2);  // ayar okununca aşağıda yeniden uygulanır
  display.cp437(true);

  for (int i = 0; i < HISTORY_LEN; i++) { histT[i] = NAN; histH[i] = NAN; }

  LittleFS.begin();
  loadConfig();
  loadHistory();
  setContrast(cfg.contrast);
  display.setRotation(cfg.flip ? 2 : 0);
  currentScreen = (cfg.mode == 0) ? cfg.screen : SCR_CLOCK;
  screenSince = millis();

  // saat rakamı tuvali: rakam genişliğini fonttan al
  {
    const GFXfont* f = &FreeSansBold18pt7b;
    uint8_t first = pgm_read_byte(&f->first);
    GFXglyph* glyphs = (GFXglyph*)pgm_read_ptr(&f->glyph);
    digitW = pgm_read_byte(&glyphs['0' - first].xAdvance);
    digitCanvas = new GFXcanvas1(digitW, DIGIT_H);
  }

  htuOk = htu.begin();
  if (!htuOk) Serial.println(F("HTU21D bulunamadi"));
  readSensor();

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(HOSTNAME);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  configTime(TZ_INFO, "pool.ntp.org", "time.google.com");

  // En fazla 15 sn bekle; bağlanamazsa saat yine çalışmaya başlar, bağlantı arkada denenir
  uint32_t t0 = millis();
  uint8_t dots = 0;
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    char l2[8] = "";
    for (uint8_t i = 0; i < dots % 4; i++) strcat(l2, ".");
    showStatus("WIFI", l2[0] ? l2 : " ");
    dots++;
    delay(300);
  }
  if (WiFi.status() == WL_CONNECTED) {
    startServices();
    showStatus(HOSTNAME, WiFi.localIP().toString().c_str());
    delay(2000);
  }
  tSensor = tShift = tPost[0] = tPost[1] = millis();
  tWeather = millis();
}

void loop() {
  uint32_t now = millis();

  if (!servicesStarted && WiFi.status() == WL_CONNECTED) startServices();
  if (servicesStarted) {
    ArduinoOTA.handle();
    server.handleClient();
    MDNS.update();
  }

  // iç sensör
  if (now - tSensor >= SENSOR_MS) {
    tSensor = now;
    if (!htuOk && now - tRetryHtu > 60000UL) { tRetryHtu = now; htuOk = htu.begin(); }
    readSensor();
  }

  // grafik geçmişi
  if (!histReady && timeValid()) {
    // Kayıtlı geçmişi şimdiki zamana hizala: aradaki boşluk kadar boş nokta ekle
    histReady = true;
    uint32_t nowE = (uint32_t)time(nullptr);
    uint32_t stepS = HISTORY_STEP_MS / 1000UL;
    if (histLastEpoch == 0 || nowE < histLastEpoch || (nowE - histLastEpoch) / stepS >= HISTORY_LEN) {
      clearHistory();
      tHist = now - HISTORY_STEP_MS;               // hemen ilk noktayı al
    } else {
      uint32_t gap = nowE - histLastEpoch;
      uint32_t steps = gap / stepS;
      if (steps == 0) {
        tHist = now - gap * 1000UL;                // son noktadan 15 dk sonra
      } else {
        for (uint32_t i = 1; i < steps; i++) pushHistory(NAN, NAN);
        tHist = now - HISTORY_STEP_MS;
      }
    }
  }
  if (histReady && validNum(inTemp) && now - tHist >= HISTORY_STEP_MS) {
    tHist = now;
    pushHistory(inTemp, inHum);
    histLastEpoch = (uint32_t)time(nullptr);
    saveHistory();
  }

  // hava durumu
  if (now - tWeather >= weatherInterval) {
    tWeather = now;
    if (WiFi.status() == WL_CONNECTED && timeValid()) {
      bool ok = fetchWeather();
      weatherInterval = ok ? cfg.weatherMin * 60000UL : WEATHER_RETRY_MS;
    } else {
      weatherInterval = 10000UL;
    }
  }

  // sunuculara gönderim (her birinin kendi zamanlayıcısı var; biri düşerse diğeri etkilenmez)
  for (uint8_t i = 0; i < 2; i++) {
    if (serverUrl(i)[0] == '\0') continue;
    if (now - tPost[i] >= postInterval[i]) {
      tPost[i] = now;
      bool ok = postReading(i);
      postInterval[i] = ok ? cfg.postMin * 60000UL : POST_RETRY_MS;
    }
  }

  // piksel kaydırma
  if (now - tShift >= SHIFT_MS) {
    tShift = now;
    shiftStep = (shiftStep + 1) % SHIFT_COUNT;
    shiftX = SHIFT_PATTERN[shiftStep][0];
    shiftY = SHIFT_PATTERN[shiftStep][1];
  }

  updatePower();
  updateRotation();
  updateClockDigits();

  if (displayOn && now - tFrame >= FRAME_MS) {
    tFrame = now;
    renderFrame();
  }
  delay(1);
}
