// ESP32 Sentence-of-the-Day Reader — ESP-IDF port (Arduino as component)
// ----------------------------------------------------------------------
// Board: Cheap Yellow Display ESP32-2432S028R (ORIGINAL ESP32,
//   2.8" 320x240 TFT, ILI9341). Display + speaker: no keyboard, no
//   Bluetooth. Speaker is an external 8 ohm 1 W (Adafruit Mini Oval
//   3923) on the CYD P4 header; the amp is on GPIO26. The reader
//   speaks each sentence with Google Translate TTS over WiFi (see
//   speaker_tts.h); with no speaker attached the screen still works
//   fully — see USE_SPEAKER_TTS below.
//
// What it does:
//   1. On boot it connects to WiFi, gets the date from NTP, and picks
//      today's topic: topic index = day-of-year % 5, so the same
//      topic all day, a new one tomorrow.
//   2. It looks the topic up on Wikipedia:
//        GET https://<host>/api/rest_v1/page/summary/<Title>
//      (free, no API key; Wikipedia asks for a descriptive
//      User-Agent, which this code sends). The JSON "extract" is the
//      plain-text opening of the article; this code splits it into
//      its sentences (up to 6 per topic) and shows one at a time.
//      Tapping cycles to the next sentence — sentences first, topics
//      second — so a topic is never just its first sentence.
//   3. Tap the screen for the next sentence (and the next topic
//      once the current topic's sentences run out). There is no
//      on-screen age button: the age group is set only by the
//      AGE_GROUP constant below, before building — see AGE_GROUP.
//   4. If WiFi or Wikipedia fails, it shows a hardcoded fallback
//      sentence for today's topic and says so on screen. It also
//      caches the last live sentence for today in NVS and prefers
//      that cache on the next boot, so a reboot does not need WiFi.
//
// Sentence rule: a sentence ends at the first '.' that is followed
// by a space and an uppercase letter (or by end of text). That skips
// abbreviations such as "e.g." (lowercase follows) but can still cut
// early on things like "U.S. Army" — an accepted trade-off for a
// one-sentence reader. See splitSentences() below: the extract is
// split into up to 6 sentences, and tapping cycles through them.
//
// WiFi stays ON after boot (unlike the typing trainer, which turns
// WiFi off to free the radio for Classic Bluetooth — there is no
// Bluetooth here, so there is nothing to conflict with).
//
// Status: hardware-verified 2026-11-30 on a real CYD: the screen
// works, TOUCH WORKS (tap = next sentence, verified), and the
// first-boot fallback sentence shows as expected. Still untested
// on-device: WiFi connect, Wikipedia fetch, Google TTS / speaker.
// The endpoint shape was verified live from a PC on 2026-11-24:
//   - en.wikipedia.org /api/rest_v1/page/summary/Cat -> 200,
//     title "Cat", extract starting "The cat, also called domestic
//     cat and house cat, is a small domesticated carnivorous
//     mammal."
//   - Simple Wikipedia JSON fetched live via curl 2026-11-24
//     (re-verified 2026-11-25): all 5 topics on
//     simple.wikipedia.org /api/rest_v1/page/summary/<Title> -> 200
//     with an extract, e.g. Cat opens "Cats, also called domestic
//     cats, are small, carnivorous mammals, of the family Felidae."
//     The Simple endpoint is the same Wikimedia REST API on a
//     different host. On-device fetch still untested until flash.

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <vector>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

// ---- config -------------------------------------------------------
// WiFi credentials are normally entered at runtime: on first boot
// the board starts a "SentenceReader-Setup" network — join it with
// a phone and open http://192.168.4.1. To redo it, press BOOT when
// the screen prompts just after power-on (holding BOOT during
// power-on enters download mode instead). These compile-time values are only an override for
// local builds; leave them empty in anything you publish.
static const char *WIFI_SSID = "";
static const char *WIFI_PASS = "";
#define WIFI_SETUP_AP_NAME "SentenceReader-Setup"
#include "wifi_config.h"
// Speaker: 1 = speak each sentence out loud on the P4-header speaker
// (Google TTS over WiFi, see speaker_tts.h). 0 = silent mode —
// display only, no TTS download or playback. Change + reflash.
#define USE_SPEAKER_TTS 1
#if USE_SPEAKER_TTS
#include "speaker_tts.h"
#endif
// POSIX timezone with US DST rules (EST5EDT: DST from the second
// Sunday in March to the first Sunday in November). configTime()
// with fixed offsets builds a TZ string with no transition rules,
// so DST handling would be up to newlib defaults. Adjust for
// your zone.
static const char *TIME_ZONE = "EST5EDT,M3.2.0,M11.1.0";
static const char *USER_AGENT =
    "ESP32-Sentence-Reader/1.0 (hobby project)";

// ---- age group ------------------------------------------------------
// HOW TO CHANGE THE AGE GROUP:
//   Edit the AGE_GROUP number below (0, 1 or 2) BEFORE BUILDING and
//   reflash. That is the only way to change it — there is no
//   on-screen age button, and no saved on-screen choice. (A build
//   from before 2026-12-01 may have saved an age in NVS flash;
//   this build ignores that saved value, so AGE_GROUP always wins.)
//   0 = Ages 5-7:   Simple English Wikipedia, shortest sentences,
//                   largest text.
//   1 = Ages 8-10:  Simple English Wikipedia, fuller first sentence.
//                   (Default — an elementary-school boy.)
//   2 = Ages 11+:   Regular English Wikipedia, longest sentences.
static const int AGE_GROUP = 1;

struct AgeSetting {
  const char *label;       // e.g. "Age 8-10" (serial log + footer)
  const char *host;        // Wikipedia host to fetch from
  const char *sourceName;  // shown in the footer
  int maxChars;            // sentence cap for this age group
};
static const AgeSetting AGE_SETTINGS[] = {
  {"Age 5-7",  "simple.wikipedia.org", "Simple Wikipedia", 150},  // 150, not 120: verified 2026-11-24 that Basketball (122 chars) and Football (138) first sentences are cut mid-sentence at 120; both fit whole at 150 and still fit the 200-char display
  {"Age 8-10", "simple.wikipedia.org", "Simple Wikipedia", 200},
  {"Age 11+",  "en.wikipedia.org",     "Wikipedia",        300},
};
static const int AGE_COUNT = sizeof(AGE_SETTINGS) / sizeof(AGE_SETTINGS[0]);
static int ageGroup = AGE_GROUP;  // set ONLY by AGE_GROUP above

// ---- display: CYD panel (same wiring as the typing trainer) -------
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_ILI9341 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
public:
  LGFX() {
    auto cfg = _bus.config();
    cfg.spi_host = VSPI_HOST; cfg.spi_mode = 0;
    cfg.freq_write = 40000000; cfg.freq_read = 16000000;
    cfg.spi_3wire = false; cfg.use_lock = true; cfg.dma_channel = 1;
    cfg.pin_sclk = 14; cfg.pin_mosi = 13; cfg.pin_miso = 12; cfg.pin_dc = 2;
    _bus.config(cfg); _panel.setBus(&_bus);
    auto pcfg = _panel.config();
    pcfg.pin_cs = 15; pcfg.pin_rst = -1; pcfg.pin_busy = -1;
    pcfg.memory_width = 240; pcfg.memory_height = 320;
    pcfg.panel_width = 240; pcfg.panel_height = 320;
    pcfg.offset_x = 0; pcfg.offset_y = 0;
    pcfg.dummy_read_pixel = 8; pcfg.dummy_read_bits = 1;
    pcfg.readable = true; pcfg.invert = false; pcfg.rgb_order = false;
    pcfg.dlen_16bit = false; pcfg.bus_shared = true;
    _panel.config(pcfg);
    auto lcfg = _light.config();
    lcfg.pin_bl = 21; lcfg.invert = false; lcfg.freq = 44100; lcfg.pwm_channel = 7;
    _light.config(lcfg); _panel.setLight(&_light);
    // Touch: XPT2046, software SPI (spi_host -1), as in LovyanGFX's
    // own autodetect for the Sunton ESP32-2432S028 in the vendored
    // copy (LGFX_AutoDetect_ESP32_all.hpp, _detector_Sunton_ESP32_
    // 2432S028_t::setup). Pins: CS 33, CLK 25, MOSI 32, MISO 39.
    // NOTE: no interrupt pin is used (pin_int = -1) — the code polls
    // getTouch() in loop(). The XPT2046 IRQ line on the CYD is
    // GPIO36, but LovyanGFX does not need it; do not wire anything.
    // Y range is deliberately swapped (y_min 3700 > y_max 200) to
    // match the panel orientation at rotation 1.
    auto *touch = new lgfx::Touch_XPT2046();
    auto tcfg = touch->config();
    tcfg.x_min = 300; tcfg.x_max = 3900;
    tcfg.y_min = 3700; tcfg.y_max = 200;
    tcfg.pin_int = -1;
    tcfg.bus_shared = false;
    tcfg.spi_host = -1;  // -1: software SPI for the touch controller
    tcfg.pin_sclk = 25; tcfg.pin_mosi = 32;
    tcfg.pin_miso = 39; tcfg.pin_cs = 33;
    touch->config(tcfg);
    _panel.setTouch(touch);
    setPanel(&_panel);
  }
};
static LGFX tft;
static Preferences prefs;

// ---- topics ---------------------------------------------------------
// Display label, exact Wikipedia title (underscores for spaces),
// and a hardcoded fallback first sentence, written at roughly the
// 8-10 reading level (short, plain words). The fallbacks are only
// shown when WiFi / Wikipedia is unreachable, and the screen says so.
// Every title below was verified 2026-11-24 to exist on BOTH
// simple.wikipedia.org and en.wikipedia.org.
// Two title notes: "Soccer" redirects to "Association football" on
// both Wikipedias, so that is the title used; and "Football" means
// soccer on Wikipedia, so the American-football topic uses
// "American_football" (label "Football").
// Cats live check: en first sentence is "The cat, also called
// domestic cat and house cat, is a small domesticated carnivorous
// mammal."; Simple opens "Cats, also called domestic cats, are
// small, carnivorous (meat eating) mammals, of the family Felidae."
struct Topic {
  const char *label;
  const char *wikiTitle;
  const char *fallback;
};
static const Topic TOPICS[] = {
  {"Cats", "Cat",
   "Cats are small animals that many people keep as pets."},
  {"Soccer", "Association_football",
   "Soccer is a game where two teams kick a ball and try to score goals."},
  {"Basketball", "Basketball",
   "Basketball is a game where two teams try to throw a ball into a hoop."},
  {"Football", "American_football",
   "Football is a game where two teams run and pass a ball to score touchdowns."},
  {"Music", "Music",
   "Music is art made with sounds, songs, and instruments."},
};
static const int TOPIC_COUNT = sizeof(TOPICS) / sizeof(TOPICS[0]);

// ---- state ------------------------------------------------------------
enum SentenceSource { SRC_LIVE, SRC_CACHED, SRC_FALLBACK };
static int currentTopic = 0;      // index into TOPICS
static int dailyTopic = 0;        // today's topic index (yday % 5)
static int todayYday = -1;        // day-of-year from NTP, -1 = unknown
static String todayDateStr = "";  // e.g. "Tue, Nov 24, 2026"
static String sentence = "";      // the one sentence on screen
static SentenceSource sentenceSrc = SRC_FALLBACK;
static bool wifiOk = false;
// Speech state for the status line: 0 = off / not attempted yet,
// 1 = sentence spoken, 2 = silent (no WiFi / TTS failed).
static int ttsState = 0;

// ---- text helpers ------------------------------------------------------
// The TFT's built-in font only covers plain ASCII. Map the common
// UTF-8 punctuation to ASCII and drop anything else non-ASCII.
static String sanitizeAscii(const String &in) {
  String out;
  out.reserve(in.length());
  for (size_t i = 0; i < in.length(); i++) {
    uint8_t c = (uint8_t)in[i];
    if (c < 0x80) {
      if (c >= 32 && c < 127) out += (char)c;
      else if (c == '\n' || c == '\r' || c == '\t') out += ' ';
      continue;
    }
    // Multi-byte UTF-8: check the known 3-byte punctuation first.
    if (c == 0xE2 && i + 2 < in.length() &&
        (uint8_t)in[i + 1] == 0x80) {
      uint8_t c3 = (uint8_t)in[i + 2];
      if (c3 == 0x98 || c3 == 0x99) { out += '\''; i += 2; continue; }  // ' '
      if (c3 == 0x9C || c3 == 0x9D) { out += '"'; i += 2; continue; }   // " "
      if (c3 == 0x93 || c3 == 0x94) { out += '-'; i += 2; continue; }   // – —
      if (c3 == 0xA6) { out += "..."; i += 2; continue; }               // …
    }
    if (c == 0xC2 && i + 1 < in.length() &&
        (uint8_t)in[i + 1] == 0xA0) { out += ' '; i += 1; continue; }   // nbsp
    // Unknown non-ASCII character: skip the whole sequence.
    int extra = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : 0;
    i += (size_t)extra;
  }
  // Drop parenthesized groups with no letters left in them, or that
  // contain a '/' (IPA leftovers) —
  // Wikipedia pronunciation guides like "(/.../)" lose their IPA
  // characters above and would otherwise show/speak as junk.
  String cleaned;
  cleaned.reserve(out.length());
  for (size_t i = 0; i < out.length(); i++) {
    if (out[i] == '(') {
      int close = out.indexOf(')', i);
      if (close > (int)i) {
        bool hasLetter = false, hasSlash = false;
        for (int j = i + 1; j < close; j++) {
          char c = out[j];
          if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) hasLetter = true;
          if (c == '/') hasSlash = true;
        }
        // Also drop groups containing '/': IPA like "(/kaet/)" keeps
        // its ASCII letters after non-ASCII removal ("(/kt/)").
        if (!hasLetter || hasSlash) { i = (size_t)close; continue; }
      }
    }
    cleaned += out[i];
  }
  // Collapse the double spaces a removed group can leave behind.
  String result;
  result.reserve(cleaned.length());
  bool lastSpace = false;
  for (size_t i = 0; i < cleaned.length(); i++) {
    bool space = cleaned[i] == ' ';
    if (space && lastSpace) continue;
    result += cleaned[i];
    lastSpace = space;
  }
  return result;
}

// Split a Wikipedia extract into its sentences: a sentence ends at
// the first '.' followed by a space and an uppercase letter, or at
// the end of the text. That skips abbreviations such as "e.g."
// (lowercase follows) but can still cut early on things like
// "U.S. Army" — an accepted trade-off for a one-sentence reader.
// Every sentence gets the age-group cap (cut at the last space so
// we don't end mid-word) and the same ASCII sanitizing; sentences
// under 20 chars after sanitizing (stray fragments) are skipped.
// Keeps at most 6 sentences — tapping cycles through them (see
// loadTopic / loop), so a topic is never just its first sentence.
static std::vector<String> splitSentences(const String &extract, int maxChars) {
  String s = sanitizeAscii(extract);
  s.trim();
  std::vector<String> out;
  size_t start = 0;
  for (size_t i = 0; i < s.length() && out.size() < 6; i++) {
    if (s[i] != '.') continue;
    bool end = false;
    size_t endPos = i + 1;  // exclusive end of this sentence
    if (i + 1 >= s.length()) end = true;
    else if (s[i + 1] == ' ' && i + 2 < s.length() &&
             s[i + 2] >= 'A' && s[i + 2] <= 'Z') end = true;
    if (!end) continue;
    String one = s.substring(start, endPos);
    one.trim();
    if (one.length() > (size_t)maxChars) {
      int sp = one.lastIndexOf(' ', maxChars);
      one = one.substring(0, sp > 20 ? sp : maxChars);
      one.trim();
    }
    if (one.length() >= 20) out.push_back(one);
    // Resume scanning after the boundary (period + following spaces).
    start = endPos;
    while (start < s.length() && s[start] == ' ') start++;
    if (start > i) i = start - 1;  // for-loop's i++ lands on start
  }
  // Trailing fragment with no closing period (rare): keep it if long
  // enough — the extract usually ends with a period.
  if (out.size() < 6 && start < s.length()) {
    String tail = s.substring(start);
    tail.trim();
    if (tail.length() > (size_t)maxChars) {
      int sp = tail.lastIndexOf(' ', maxChars);
      tail = tail.substring(0, sp > 20 ? sp : maxChars);
      tail.trim();
    }
    if (tail.length() >= 20) out.push_back(tail);
  }
  return out;
}

// ---- Wikipedia fetch ---------------------------------------------------
// GET /api/rest_v1/page/summary/<Title> on the age group's host ->
// JSON with "extract". Splits the whole extract into sentences
// (splitSentences, up to 6) and returns true + fills out on success.
// The caller picks which sentence to show (rotation); this function
// never discards sentences 2-6.
static bool fetchFromWikipedia(const Topic &topic, std::vector<String> &out) {
  const AgeSetting &age = AGE_SETTINGS[ageGroup];
  WiFiClientSecure client;
  client.setInsecure();  // hobby project; no cert validation
  HTTPClient http;
  String url = String("https://") + age.host +
               "/api/rest_v1/page/summary/" + topic.wikiTitle;
  http.begin(client, url);
  http.addHeader("User-Agent", USER_AGENT);
  http.setTimeout(10000);
  int code = http.GET();
  Serial.printf("Wikipedia %s %s -> HTTP %d\n", age.host, topic.wikiTitle, code);
  if (code != 200) { http.end(); return false; }
  String body = http.getString();
  http.end();
  JsonDocument doc;
  if (deserializeJson(doc, body)) {
    Serial.println("Wikipedia JSON parse failed");
    return false;
  }
  // A disambiguation page has no real first sentence — treat as a miss.
  if (doc["type"].is<const char *>() &&
      String(doc["type"].as<const char *>()) == "disambiguation") {
    Serial.println("Wikipedia page is a disambiguation page");
    return false;
  }
  if (!doc["extract"].is<const char *>()) {
    Serial.println("Wikipedia JSON has no extract");
    return false;
  }
  out = splitSentences(doc["extract"].as<String>(), age.maxChars);
  if (out.empty()) {
    Serial.println("Wikipedia extract yielded no usable sentence");
    return false;
  }
  Serial.printf("Wikipedia: %u sentence(s) for %s\n",
                (unsigned)out.size(), topic.label);
  for (size_t i = 0; i < out.size(); i++) {
    Serial.printf("  [%u] %s\n", (unsigned)i, out[i].c_str());
  }
  return true;
}

// Join a sentence list for the NVS cache (sentences contain no
// newlines — sanitizeAscii maps them to spaces) and split it back.
static String joinSentences(const std::vector<String> &list) {
  String out;
  for (size_t i = 0; i < list.size(); i++) {
    if (i) out += '\n';
    out += list[i];
  }
  return out;
}
static std::vector<String> splitCachedSentences(const String &joined) {
  std::vector<String> out;
  int start = 0;
  while (start < joined.length()) {
    int nl = joined.indexOf('\n', start);
    String one = (nl < 0) ? joined.substring(start)
                          : joined.substring(start, nl);
    one.trim();
    if (one.length() >= 20) out.push_back(one);
    if (nl < 0) break;
    start = nl + 1;
  }
  return out;
}

// NVS key for a topic's rotation cursor ("sent_0" .. "sent_4").
static String sentenceIndexKey(int topicIdx) {
  return String("sent_") + topicIdx;
}

// ---- loading a topic -----------------------------------------------------
// Sentence rotation: each topic keeps a list of sentences (up to 6
// from its live extract, or the single hardcoded fallback) and a
// per-topic cursor in NVS ("sent_<topic>", saved on every tap) that
// survives reboot. Loading a topic resumes it at its saved cursor
// — the cursor is NOT reset daily, so rotation continues where it
// left off instead of repeating the same 5 sentences every day.
// The cursor is per topic, not per age group: changing age re-fetches
// the same topic number from the new host, clamped to the new list.
// Daily topic: the NVS cache holds the WHOLE sentence list for
// today (joined with '\n'), so a reboot does not need WiFi. The old
// Build 7 single-sentence cache key ("cache_sentence") is ignored.
// Tapped topics are always fetched live and are NOT written over
// today's cache, so tomorrow's boot still shows the daily topic.
static std::vector<String> currentSentences;  // sentences for currentTopic
static int currentSentenceIdx = 0;            // cursor into currentSentences

static void loadTopic(int idx, bool isDailyTopic) {
  currentTopic = idx;
  const Topic &t = TOPICS[idx];
  sentence = "";
  sentenceSrc = SRC_FALLBACK;
  currentSentences.clear();
  currentSentenceIdx = 0;

  std::vector<String> list;
  SentenceSource src = SRC_FALLBACK;

  // 1. Daily NVS cache (today's whole sentence list, if we have one
  //    for this topic + age group).
  if (isDailyTopic && todayYday >= 0 &&
      prefs.getInt("cache_yday", -1) == todayYday &&
      prefs.getInt("cache_topic", -1) == idx &&
      prefs.getInt("cache_age", -1) == ageGroup) {
    list = splitCachedSentences(prefs.getString("cache_sentences", ""));
    if (!list.empty()) {
      src = SRC_CACHED;
      Serial.println("Using cached sentences for today");
    }
  }

  // 2. Live fetch.
  if (list.empty() && wifiOk) {
    if (fetchFromWikipedia(t, list)) {
      src = SRC_LIVE;
      if (isDailyTopic && todayYday >= 0) {
        prefs.putInt("cache_yday", todayYday);
        prefs.putInt("cache_topic", idx);
        prefs.putInt("cache_age", ageGroup);
        prefs.putString("cache_sentences", joinSentences(list));
      }
    } else {
      Serial.println("Wikipedia fetch failed — using fallback");
    }
  } else if (list.empty()) {
    Serial.println("No WiFi — using fallback");
  }

  // 3. Fallback: one hardcoded sentence, no rotation for fallbacks.
  if (list.empty()) {
    list.push_back(t.fallback);
    src = SRC_FALLBACK;
  }

  currentSentences = list;
  sentenceSrc = src;
  int saved = prefs.getInt(sentenceIndexKey(idx).c_str(), 0);
  // First boot of a new day: today's topic starts at sentence #1, so
  // the "sentence of the day" really is the first one. Later reboots
  // the same day resume where the child left off.
  if (isDailyTopic && todayYday >= 0 &&
      prefs.getInt("cursor_yday", -1) != todayYday) {
    saved = 0;
    prefs.putInt(sentenceIndexKey(idx).c_str(), 0);
    prefs.putInt("cursor_yday", todayYday);
  }
  if (saved < 0) saved = 0;
  if (saved >= (int)currentSentences.size()) saved = (int)currentSentences.size() - 1;
  currentSentenceIdx = saved;
  sentence = currentSentences[currentSentenceIdx];
  Serial.printf("Topic %s: %u sentence(s), showing #%d\n",
                t.label, (unsigned)currentSentences.size(), currentSentenceIdx);
}

// ---- speaking ------------------------------------------------------------
// Speech runs in a background task (core 0) so loop() keeps polling
// the touchscreen while a sentence downloads and plays. A tap
// interrupts the current speech (ttsAbortRequested) and queues the
// new sentence; only the newest queued sentence is kept. The task
// reports back through speechFinished/speechResult and loop()
// updates just the status line — no full-screen redraw, no flicker.
// ttsState: 0 = off, 1 = spoken, 2 = silent, 3 = speaking.
#if USE_SPEAKER_TTS
static QueueHandle_t speechQueue = nullptr;  // holds String*
static volatile bool speechFinished = false;
static volatile int speechResult = 2;

static void speechTask(void *param) {
  (void)param;
  String *text = nullptr;
  for (;;) {
    if (xQueueReceive(speechQueue, &text, portMAX_DELAY) == pdTRUE) {
      ttsAbortRequested = false;
      bool ok = ttsDownloadAndPlay(*text);
      delete text;
      text = nullptr;
      // If a tap interrupted us, the newer sentence is already
      // queued and owns the status line — don't overwrite it.
      if (!ttsAbortRequested) {
        speechResult = ok ? 1 : 2;
        speechFinished = true;
      }
    }
  }
}
#endif

// Queue the sentence currently on screen for speaking. Returns
// immediately; the caller draws the screen (status shows
// "speaking...") and loop() updates the status when done.
static void speakCurrentSentence() {
#if USE_SPEAKER_TTS
  if (!wifiOk) {
    ttsState = 2;
    Serial.println("No WiFi — sentence shown silently");
    return;
  }
  if (!speechQueue) {
    speechQueue = xQueueCreate(1, sizeof(String *));
    // 16 KB stack: TLS handshake + MP3 decode in this task.
    xTaskCreatePinnedToCore(speechTask, "speech", 16384, nullptr, 1,
                            nullptr, 0);
  }
  ttsAbortRequested = true;  // interrupt whatever is playing
  String *stale = nullptr;
  if (xQueueReceive(speechQueue, &stale, 0) == pdTRUE) delete stale;
  String *text = new String(sentence);
  if (xQueueSend(speechQueue, &text, 0) != pdTRUE) delete text;
  ttsState = 3;
#else
  ttsState = 0;
#endif
}

// ---- drawing ---------------------------------------------------------------
// Word-wrap at the given text size into at most maxLines lines;
// append "..." if the sentence does not fit.
static void drawWrapped(const String &text, int x, int y, int textSize,
                        int maxCharsPerLine, int lineH, int maxLines) {
  int line = 0;
  int pos = 0;
  int len = text.length();
  tft.setTextSize(textSize);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  while (pos < len && line < maxLines) {
    int remaining = len - pos;
    int take = remaining <= maxCharsPerLine ? remaining : maxCharsPerLine;
    if (take < remaining) {
      int sp = text.lastIndexOf(' ', pos + take);
      if (sp > pos) take = sp - pos;
    }
    String chunk = text.substring(pos, pos + take);
    chunk.trim();
    tft.setCursor(x, y + line * lineH);
    tft.print(chunk);
    pos += take;
    while (pos < len && text[pos] == ' ') pos++;
    line++;
  }
  if (pos < len) {
    // Ran out of lines: mark the truncation.
    tft.setCursor(x, y + (maxLines - 1) * lineH);
    tft.print("...");
  }
}

// Text size for the sentence: the youngest group gets the biggest
// text (size 3) when the sentence is short enough to fit that way;
// longer sentences drop to size 2 so they still fit whole.
static int sentenceTextSize() {
  if (ageGroup == 0 && sentence.length() <= 80) return 3;
  return 2;
}

// Status line only (y 206), so loop() can update spoken/silent
// when background speech finishes without a full-screen redraw.
static void drawStatusLine() {
  tft.fillRect(0, 204, 320, 12, TFT_BLACK);
  tft.setTextSize(1);
  tft.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft.setCursor(8, 206);
  if (sentenceSrc == SRC_LIVE) tft.print("Live from Wikipedia");
  else if (sentenceSrc == SRC_CACHED) tft.print("Saved from earlier today");
  else tft.print("Offline - showing saved sentence");
#if USE_SPEAKER_TTS
  if (ttsState == 1) tft.print(" - spoken");
  else if (ttsState == 2) tft.print(" - silent");
  else if (ttsState == 3) tft.print(" - speaking...");
#else
  tft.print(" - speech off");
#endif
}

static void drawScreen() {
  const Topic &t = TOPICS[currentTopic];
  const AgeSetting &age = AGE_SETTINGS[ageGroup];
  tft.fillScreen(TFT_BLACK);
  // Header bar: title + date.
  tft.fillRect(0, 0, 320, 24, TFT_DARKGREY);
  tft.setTextSize(1);
  tft.setTextColor(TFT_WHITE, TFT_DARKGREY);
  tft.setCursor(6, 8);
  tft.print("SENTENCE OF THE DAY");
  if (todayDateStr.length() > 0) {
    int w = todayDateStr.length() * 6;
    tft.setCursor(320 - 6 - w, 8);
    tft.print(todayDateStr);
  }
  // Topic label.
  tft.setTextSize(3);
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.setCursor(8, 30);
  tft.print(t.label);
  // The sentence, large and word-wrapped.
  // Size 3: 16 chars/line, 27 px/line, 5 lines (y 56..191).
  // Size 2: 25 chars/line, 18 px/line, 8 lines (y 56..200).
  int sz = sentenceTextSize();
  if (sz == 3) drawWrapped(sentence, 8, 56, 3, 16, 27, 5);
  else drawWrapped(sentence, 8, 56, 2, 25, 18, 8);
  // Status line.
  drawStatusLine();
  // Footer: source + tap hint.
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.setCursor(8, 220);
  tft.print("Source: ");
  tft.print(age.sourceName);
  tft.setCursor(8, 231);
  tft.print("Tap: next sentence");
}

static void drawMessage(const char *line1, const char *line2) {
  tft.fillScreen(TFT_BLACK);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setCursor(10, 60);
  tft.println(line1);
  if (line2) {
    tft.setCursor(10, 90);
    tft.println(line2);
  }
}

// ---- WiFi + date -------------------------------------------------------------
static bool wifiConnect() {
  String ssid, pass;
  bool hasSaved = wifiConfigLoad(ssid, pass);
  bool forceSetup = false;
  if (WIFI_SSID[0] || hasSaved) {
    // Only prompt when setup would otherwise be skipped.
    // BOOT is GPIO0: it must be pressed after normal boot,
    // never held during power-on (download mode).
    tft.fillScreen(TFT_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setCursor(10, 80);  tft.println("Press BOOT now");
    tft.setCursor(10, 110); tft.println("to change WiFi");
    tft.setTextSize(1);
    tft.setCursor(10, 150); tft.println("(3 seconds, then");
    tft.setCursor(10, 165); tft.println(" normal start)");
    forceSetup = wifiConfigBootButtonPressedWithin(3000);
  }
  if (forceSetup || (!WIFI_SSID[0] && !hasSaved)) {
    tft.fillScreen(TFT_BLACK);
    tft.setTextSize(2);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setCursor(10, 40);  tft.println("WiFi setup");
    tft.setTextSize(1);
    tft.setCursor(10, 80);  tft.println("Join WiFi network:");
    tft.setCursor(10, 95);  tft.println("  SentenceReader-Setup");
    tft.setCursor(10, 115); tft.println("Then open:");
    tft.setCursor(10, 130); tft.println("  http://192.168.4.1");
    tft.setCursor(10, 155); tft.println("Enter your home WiFi");
    tft.setCursor(10, 170); tft.println("name and password.");
    tft.setCursor(10, 195); tft.println("(waits 3 min, then");
    tft.setCursor(10, 210); tft.println(" continues offline)");
  }
  if (!wifiConfigResolve(WIFI_SSID, WIFI_PASS, forceSetup, ssid, pass)) {
    Serial.println("No WiFi configured — offline mode");
    return false;
  }
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.print("WiFi connecting");
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi failed — offline mode");
    WiFi.mode(WIFI_OFF);
    return false;
  }
  Serial.print("WiFi OK, IP ");
  Serial.println(WiFi.localIP());
  return true;
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nESP32 Sentence-of-the-Day Reader (ESP-IDF)");

  prefs.begin("reader", false);
  // Age group comes only from the AGE_GROUP constant above (set
  // before building). Any age saved by an older build's on-screen
  // button is ignored, so AGE_GROUP always wins.
  if (ageGroup < 0 || ageGroup >= AGE_COUNT) ageGroup = 1;
  Serial.printf("Age group: %s\n", AGE_SETTINGS[ageGroup].label);

  tft.init();
  tft.setRotation(1);
  tft.setBrightness(255);
  tft.fillScreen(TFT_BLACK);
  drawMessage("Sentence of", "the Day...");

  wifiOk = wifiConnect();

  // True calendar date for the daily topic (day-of-year % 5).
  if (wifiOk) {
    configTzTime(TIME_ZONE, "pool.ntp.org");
    struct tm tm;
    if (getLocalTime(&tm, 5000)) {
      todayYday = tm.tm_yday;
      char buf[32];
      strftime(buf, sizeof(buf), "%a, %b %d, %Y", &tm);
      todayDateStr = buf;
      prefs.putInt("last_yday", todayYday);
      prefs.putString("last_datestr", todayDateStr);
      Serial.printf("Date: %s (yday %d)\n", buf, todayYday);
    } else {
      Serial.println("NTP failed — using last known date");
    }
  }
  if (todayYday < 0) {
    // No NTP this boot: reuse the last known day so the topic does
    // not jump around, and show the last known date if we have it.
    todayYday = prefs.getInt("last_yday", 0);
    todayDateStr = prefs.getString("last_datestr", "");
    Serial.printf("No date from NTP, using stored yday %d\n", todayYday);
  }

  dailyTopic = todayYday % TOPIC_COUNT;
  loadTopic(dailyTopic, true);
  Serial.printf("Showing topic %d (%s), source %d\n",
                dailyTopic, TOPICS[dailyTopic].label, (int)sentenceSrc);
  // Queue the daily sentence for background speech; loop() updates
  // the status line when it finishes.
  speakCurrentSentence();
  drawScreen();
}

void loop() {
  // Tap = next sentence (sentences first, topics second). There is
  // no age button any more — the age group is fixed by AGE_GROUP.
  // Poll the XPT2046; debounce 300 ms so one press is one action
  // even while the finger is still down. Speech runs in its own
  // task, so taps register (and interrupt speech) at any time.
  static unsigned long lastTapMs = 0;
  static bool wasTouching = false;
#if USE_SPEAKER_TTS
  if (speechFinished) {
    speechFinished = false;
    if (ttsState == 3) {
      ttsState = speechResult;
      drawStatusLine();
    }
  }
#endif
  int16_t x = 0, y = 0;
  uint_fast8_t n = tft.getTouch(&x, &y);
  bool touching = (n > 0);
  if (touching && !wasTouching && millis() - lastTapMs > 300) {
    lastTapMs = millis();
    // Tap = next SENTENCE, not next topic: sentences first, topics
    // second — every tap is a new sentence. If the current topic
    // has another sentence, advance its NVS cursor and show it;
    // otherwise move to the next topic and show its saved sentence.
    // (Fallback topics have only 1 sentence, so a tap on one
    // moves straight to the next topic.)
    if (currentSentenceIdx + 1 < (int)currentSentences.size()) {
      currentSentenceIdx++;
      prefs.putInt(sentenceIndexKey(currentTopic).c_str(), currentSentenceIdx);
      sentence = currentSentences[currentSentenceIdx];
      Serial.printf("Tap at %d,%d — %s sentence #%d\n",
                    x, y, TOPICS[currentTopic].label, currentSentenceIdx);
      speakCurrentSentence();
      drawScreen();
    } else {
      // Topic exhausted: wrap its saved cursor back to 0 so the
      // next visit starts at sentence #1 instead of parking on
      // the last sentence.
      prefs.putInt(sentenceIndexKey(currentTopic).c_str(), 0);
      int next = (currentTopic + 1) % TOPIC_COUNT;
      Serial.printf("Tap at %d,%d — %s exhausted, next topic %d (%s)\n",
                    x, y, TOPICS[currentTopic].label, next, TOPICS[next].label);
      drawMessage("Looking up", TOPICS[next].label);
      loadTopic(next, false);
      speakCurrentSentence();
      drawScreen();
    }
  }
  wasTouching = touching;
  delay(50);
}
