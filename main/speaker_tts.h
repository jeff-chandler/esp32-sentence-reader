// speaker_tts.h — speaker support for the ESP32 Sentence Reader (Build 8)
// ----------------------------------------------------------------------
// Hardware: Adafruit Mini Oval 3923, 8 ohm 1 W, plugged into the CYD
// P4 header. The CYD has no built-in speaker; its amp (SC8002B) is on
// GPIO26 (DAC2). This file reuses the typing trainer's proven approach
// (~/workspace/esp32-typing-trainer-idf/main/wifi_tts.h):
//   Google Translate TTS (free, no API key) -> MP3 downloaded over
//   WiFi to LittleFS -> played with ESP8266Audio AudioGeneratorMP3 +
//   AudioOutputInternalDAC.
//
// DAC pin trap (same as the trainer, read this):
//   AudioOutputInternalDAC in mono mode drives DAC CH0 = GPIO25
//   only. The CYD amp is on GPIO26 = DAC CH1. The vendored
//   ESP8266Audio in components/ESP8266Audio is already patched:
//   AudioOutputInternalDAC.h uses DAC_CHANNEL_MASK_CH1 for mono and
//   DAC_CHANNEL_MASK_ALL for stereo. The code below calls
//   SetChannels(1) (mono): the patch then drives only CH1/GPIO26,
//   leaving GPIO25 alone — GPIO25 is the touchscreen clock, and
//   stereo would claim it for DAC CH0. If you hear nothing,
//   these are the first two things to check.
//
// Chunking (why two files exist):
//   Google Translate TTS rejects long text — the trainer capped a
//   single download at 180 chars. Reader sentences run longer:
//   150 chars (Age 5-7), 200 (Age 8-10), 300 (Age 11+). So any
//   sentence over TTS_CHUNK_MAX (170) chars is split into 2 chunks
//   at a word boundary — never mid-word — downloaded as /sotd.mp3
//   + /sotd2.mp3, and played back-to-back. At the 300-char cap,
//   2 chunks of <=170 always cover the whole sentence. If a chunk
//   download fails, the stale file for that chunk is deleted so we
//   never speak yesterday's sentence for today's topic.
//
// What speech does NOT do:
//   - It does NOT use Talkie offline speech. Talkie's TI-99 vocab
//     (~360 words) cannot say arbitrary Wikipedia words, so there
//     is no offline voice. If WiFi or Google TTS fails, the reader
//     shows the sentence silently (status line says "silent").
//   - It does NOT block the display. The sentence is drawn first,
//     then spoken, then the status line is redrawn. With no speaker
//     attached the screen works fully — playback just plays into
//     an unplugged amp.
//   - Google TTS is unofficial and can break or rate-limit at any
//     time; the silent-display fallback is in the code for exactly
//     that case.
//
// Files cached in LittleFS: /sotd.mp3, /sotd2.mp3
// (each ~15-40 KB; LittleFS partition is 1 MB, see partitions.csv)

#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include "AudioFileSourceLittleFS.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutputInternalDAC.h"

// Max chars in one Google TTS request (trainer used 180; 170 leaves
// margin, and 2 x 170 = 340 covers the 300-char 11+ cap).
static const size_t TTS_CHUNK_MAX = 170;

static String ttsUrlEncode(const String &s) {
  String out;
  const char *hex = "0123456789ABCDEF";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += c;
    else if (c == ' ') out += "%20";
    else { out += '%'; out += hex[(c >> 4) & 0xF]; out += hex[c & 0xF]; }
  }
  return out;
}

// Split text into at most 2 chunks of <= TTS_CHUNK_MAX chars each,
// cutting only at spaces (never mid-word). Returns the chunk count
// (1 or 2). If the text is somehow longer than 2 chunks, the tail
// past the second chunk is dropped and a warning is logged.
static int ttsSplitChunks(const String &text, String chunks[2]) {
  chunks[0] = "";
  chunks[1] = "";
  if (text.length() == 0) return 0;
  if (text.length() <= TTS_CHUNK_MAX) {
    chunks[0] = text;
    return 1;
  }
  // First chunk: last space at or before TTS_CHUNK_MAX.
  int sp = text.lastIndexOf(' ', TTS_CHUNK_MAX);
  int cut = (sp > 20) ? sp : (int)TTS_CHUNK_MAX;
  chunks[0] = text.substring(0, cut);
  chunks[0].trim();
  // Second chunk: the rest, trimmed; if it still exceeds the cap,
  // cut it at its own last space so it stays speakable.
  String rest = text.substring(cut);
  rest.trim();
  if (rest.length() > TTS_CHUNK_MAX) {
    int sp2 = rest.lastIndexOf(' ', TTS_CHUNK_MAX);
    int cut2 = (sp2 > 20) ? sp2 : (int)TTS_CHUNK_MAX;
    Serial.println("TTS warning: sentence longer than 2 chunks — tail dropped");
    rest = rest.substring(0, cut2);
    rest.trim();
  }
  chunks[1] = rest;
  return rest.length() > 0 ? 2 : 1;
}

// Set from the main loop to interrupt speech in progress (a tap
// moved to a new sentence). Checked between chunks and during
// playback; the download itself is bounded by the HTTP timeouts.
static volatile bool ttsAbortRequested = false;

static bool ttsDownloadChunk(const String &text, const char *path) {
  if (text.length() == 0 || text.length() > 180) return false;
  WiFiClientSecure client;
  client.setInsecure();  // hobby project; no cert validation for Google TTS
  HTTPClient http;
  http.setConnectTimeout(3000);
  http.setTimeout(3000);
  String url = "https://translate.google.com/translate_tts?ie=UTF-8&tl=en&client=tw-ob&q=" + ttsUrlEncode(text);
  http.begin(client, url);
  http.addHeader("User-Agent", "Mozilla/5.0");
  int code = http.GET();
  Serial.printf("TTS '%s' (%u chars) -> HTTP %d\n", path, (unsigned)text.length(), code);
  if (code != 200) { http.end(); return false; }
  File f = LittleFS.open(path, "w");
  if (!f) { http.end(); return false; }
  // writeToStream follows Content-Length / chunked encoding, so a
  // momentarily empty socket buffer cannot cut the MP3 short.
  int written = http.writeToStream(&f);
  size_t total = written > 0 ? (size_t)written : 0;
  f.close();
  http.end();
  Serial.printf("  saved %u bytes to %s\n", (unsigned)total, path);
  return total > 1000;
}

static void ttsPlayMp3(const char *path) {
  if (!LittleFS.exists(path)) { Serial.printf("No audio file %s\n", path); return; }
  AudioFileSourceLittleFS *file = new AudioFileSourceLittleFS(path);
  AudioOutputInternalDAC *out = new AudioOutputInternalDAC();
  AudioGeneratorMP3 *mp3 = new AudioGeneratorMP3();
  // Mono on purpose: the patched driver drives only DAC CH1
  // (GPIO26, the CYD amp). Stereo would also claim GPIO25
  // (DAC CH0), which is the touchscreen clock.
  out->SetChannels(1);
  if (mp3->begin(file, out)) {
    while (mp3->isRunning()) {
      if (ttsAbortRequested) { mp3->stop(); break; }
      if (!mp3->loop()) mp3->stop();
      delay(1);
    }
  } else {
    Serial.printf("MP3 begin failed: %s\n", path);
  }
  delete mp3; delete out; delete file;
}

// Download the sentence's TTS (1 or 2 chunks) and play it
// back-to-back. Returns true if at least the first chunk was
// downloaded and played. Requires WiFi connected; returns false
// (silent) otherwise. On a chunk-download failure the stale file
// for that chunk is removed so an old sentence is never spoken.
static bool ttsDownloadAndPlay(const String &sentence) {
  if (sentence.length() < 5) return false;
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("TTS skipped — WiFi not connected");
    return false;
  }
  if (!LittleFS.begin(true)) {
    Serial.println("LittleFS mount failed — TTS skipped");
    return false;
  }
  String chunks[2];
  int n = ttsSplitChunks(sentence, chunks);
  if (n == 0) return false;
  Serial.printf("TTS: %d chunk(s) for %u-char sentence\n", n, (unsigned)sentence.length());

  bool ok1 = ttsDownloadChunk(chunks[0], "/sotd.mp3");
  if (ttsAbortRequested) return false;  // a tap moved on already
  if (!ok1) {
    LittleFS.remove("/sotd.mp3");
    LittleFS.remove("/sotd2.mp3");
    Serial.println("TTS download failed — sentence shown silently");
    return false;
  }
  bool ok2 = true;
  if (n == 2) {
    ok2 = ttsDownloadChunk(chunks[1], "/sotd2.mp3");
    if (!ok2) {
      LittleFS.remove("/sotd2.mp3");
      Serial.println("TTS chunk 2 failed — playing chunk 1 only");
    }
  } else {
    LittleFS.remove("/sotd2.mp3");  // no stale second chunk
  }

  ttsPlayMp3("/sotd.mp3");
  if (n == 2 && ok2 && !ttsAbortRequested) ttsPlayMp3("/sotd2.mp3");
  return !ttsAbortRequested;
}
