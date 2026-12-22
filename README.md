# Sentence of the Day — ESP32 Reader

A small display + speaker project for a young reader: every day a
[Cheap Yellow Display](https://github.com/witnessmenow/ESP32-Cheap-Yellow-Display)
(ESP32-2432S028R) picks a topic, fetches a factual sentence about it
from Wikipedia, shows it big on its 320×240 screen, and **says it out
loud** on a speaker. Tap the screen for another sentence.

No keyboard, no Bluetooth, no apps — just one sentence at a time.

![ESP32](https://img.shields.io/badge/ESP32-ESP--IDF%205.4.4-blue)
![Arduino](https://img.shields.io/badge/Arduino-3.3.13-green)
![License](https://img.shields.io/badge/license-GPL--3.0-blue)

## What it does

1. **On boot** it connects to WiFi, gets the date from NTP, and picks
   today's topic: **topic index = day-of-year % 5**, so the same topic
   all day, a new one tomorrow.
2. It fetches the topic from Wikipedia's free REST API (no key):
   `GET https://<host>/api/rest_v1/page/summary/<Title>`. The JSON
   `extract` is the plain-text opening of the article, split into its
   sentences (up to 6 per topic).
3. It shows one sentence large on the screen, with the topic label,
   the date, and a footer (`Source: Simple Wikipedia` / `Source:
   Wikipedia`, `Tap: next sentence`) — then **speaks it** through the
   speaker.
4. **Tap the screen** for the next sentence. Sentences come first,
   topics second: when one topic's sentences run out, the next tap
   moves to the next topic. Every tap is a new sentence, and the
   position is saved in flash, so it continues where it left off
   after a reboot instead of repeating the same five sentences.
5. **If WiFi or Wikipedia fails**, it shows a built-in fallback
   sentence for the topic and says so on screen. It also caches the
   last live sentence for today, so a reboot doesn't need WiFi.

## Hardware

| Part | Details |
|------|---------|
| Cheap Yellow Display ESP32-2432S028R | Original ESP32, 2.8" 320×240 TFT (ILI9341), resistive touch (XPT2046) |
| Speaker | 8 Ω, 1 W, e.g. Adafruit Mini Oval 3923 (30×20×5 mm), plugged into the CYD **P4 header** |
| USB cable | For flashing (micro-USB) |

The CYD has no built-in speaker; its amp (SC8002B) is on **GPIO26**,
so nothing else needs wiring. With no speaker attached the screen
still works fully — the status line just reports the speech result.

## Topics

| Label | Wikipedia title |
|-------|-----------------|
| Cats | `Cat` |
| Soccer | `Association_football` |
| Basketball | `Basketball` |
| Football | `American_football` |
| Music | `Music` |

Topics are easy to change: edit the `TOPICS` table in `main/main.cpp`
(Wikipedia title + a one-sentence fallback shown when offline).

## Age groups

One setting, `AGE_GROUP`, at the top of `main/main.cpp` (0, 1 or 2).
Set it **before building** — there is no on-screen control.

| `AGE_GROUP` | Ages | Source | Sentence cap | Text size |
|-------------|------|--------|--------------|-----------|
| 0 | 5–7 | Simple English Wikipedia | ~150 chars | Large (size 3 when it fits, else size 2) |
| 1 | 8–10 (default) | Simple English Wikipedia | ~200 chars | size 2 |
| 2 | 11+ | English Wikipedia | ~300 chars | size 2 |

Younger readers get Simple English Wikipedia, whose sentences are
shorter and plainer; 11+ gets the full English Wikipedia.

## Configuration

WiFi credentials are **not** compiled in. On first boot the board
starts its own WiFi network, `SentenceReader-Setup`, and shows
instructions on the screen: join it with your phone, open
http://192.168.4.1, pick your home network, enter its password,
save. The board stores the credentials in flash (NVS), restarts,
and joins your network on every boot after that. To change
networks, power on normally and press the **BOOT** button when
the screen prompts, within 3 seconds of boot, then repeat. (Do
not hold BOOT while powering on — that puts the ESP32 in
download mode and the firmware never starts.)
If nobody configures anything within 3 minutes, it continues
offline with the fallback sentence. So a release `.bin` works
as-is — no local rebuild with your password.

Other settings live at the top of `main/main.cpp`:

```cpp
#define USE_SPEAKER_TTS 1           // 1 = speak sentences, 0 = silent
static const int AGE_GROUP = 1;     // 0 = 5-7, 1 = 8-10, 2 = 11+
```

- `TIME_ZONE` in the same block sets the timezone as a POSIX TZ
  string with DST rules (default `EST5EDT,M3.2.0,M11.1.0`,
  US Eastern); adjust for yours.
- The `WIFI_SSID` / `WIFI_PASS` constants remain only as an override
  for local builds; leave them empty in anything you publish.

## How speech works

After a sentence is shown, the reader speaks it using Google
Translate TTS (free, no API key): it downloads an MP3 over WiFi to
LittleFS (`/sotd.mp3`, plus `/sotd2.mp3` for long sentences) and
plays it with [ESP8266Audio](https://github.com/earlephilhower/ESP8266Audio)
(`AudioGeneratorMP3` + `AudioOutputInternalDAC`, stereo so the CYD
amp on GPIO26 gets audio).

- Sentences over 170 chars are split into 2 chunks at a word
  boundary — never mid-word — and played back-to-back. Two chunks
  cover the 300-char 11+ cap.
- The status line shows the result: `spoken`, `silent` (no WiFi, or
  the TTS download failed), or `speech off` (`USE_SPEAKER_TTS` = 0).
- The sentence is always drawn first, then spoken — the display
  never waits for audio.
- Google TTS is unofficial and can break or rate-limit; if it does,
  the reader just falls back to silent display. There is no offline
  voice: the Talkie vocabulary (~360 words) can't say arbitrary
  Wikipedia words.

## Building and flashing

Requires [ESP-IDF v5.4.4](https://docs.espressif.com/projects/esp-idf/en/v5.4.4/esp32/get-started/)
with the Arduino component `espressif/arduino-esp32 == 3.3.13`
(pulled automatically from `main/idf_component.yml` on first build).

```sh
. $HOME/esp-idf/export.sh
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 flash
```

Or flash a prebuilt bundle with esptool (see `FLASH.txt` in the
release zip for the exact command):

```sh
esptool --chip esp32 --port /dev/ttyUSB0 --baud 460800 write-flash \
  --flash-mode dio --flash-size 4MB --flash-freq 40m \
  0x1000 bootloader.bin 0x8000 partition-table.bin \
  0x10000 esp32-sentence-reader-v1.0.0.bin
```

To watch the serial log (it prints the date, topic, sentence count
and position, and the TTS result):

```sh
idf.py -p /dev/ttyUSB0 monitor
# or: picocom -b 115200 /dev/ttyUSB0
```

### Project layout

```
.
├── main/
│   ├── main.cpp          # topics, age groups, WiFi, display, touch
│   └── speaker_tts.h     # Google TTS download + MP3 playback
├── components/
│   ├── LovyanGFX/         # vendored, with a display-init fix (see below)
│   ├── ESP8266Audio/      # vendored, DAC patch: mono -> DAC CH1 (GPIO26)
│   └── ArduinoJson/
├── partitions.csv          # 1 MB LittleFS partition for cached MP3s
├── sdkconfig.defaults      # incl. the mbedTLS PSK fix (see below)
└── README.md               # this file
```

`build/` and `managed_components/` are generated by the build and
are not committed.

## Notes for builders

- **mbedTLS PSK:** Arduino's `NetworkClientSecure` only compiles its
  `ssl_*` functions when a PSK key exchange is enabled, otherwise
  the link fails with undefined references to `ssl_init`. Fixed in
  `sdkconfig.defaults` (`CONFIG_MBEDTLS_PSK_MODES=y`,
  `CONFIG_MBEDTLS_KEY_EXCHANGE_PSK=y`). If you edit
  `sdkconfig.defaults` after the first build, re-run
  `idf.py set-target esp32` to regenerate `sdkconfig`, or the change
  silently does nothing.
- **Display fix:** the vendored LovyanGFX has a one-line fix in
  `components/LovyanGFX/src/lgfx/v1/platforms/esp32/common.cpp`
  (`buscfg.data_io_default_level = 0;` after the `memset`) — without
  it the screen stays dark on this board.
- **Sentence rule:** a sentence ends at the first `.` followed by a
  space and an uppercase letter (or end of text). That skips
  abbreviations like "e.g." but can cut early on things like
  "U.S. Army" — an accepted trade-off for a one-sentence reader.
  Sentences are sanitized to plain ASCII because the TFT's built-in
  font only covers ASCII.
- **Display capacity:** at text size 2, about 200 characters fit on
  screen (8 lines × 25 chars), so an 11+ sentence capped at 300
  chars is extracted in full but display-truncated with "…" (the
  full sentence is printed to the serial log).

## Status

- Screen and touch verified on real hardware: tap = next sentence.
- First-boot offline fallback verified.
- Speaker / TTS and live Wikipedia fetch on-device are implemented
  but not yet verified on hardware.

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE).

This project vendors and links ESP8266Audio, which is GPLv3, so
the project as a whole is distributed under GPL-3.0. Vendored
components under `components/` retain their own license notices
in their source files.
