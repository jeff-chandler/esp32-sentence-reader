// wifi_config.h — runtime WiFi configuration (no credentials in code)
//
// Why: release .bin files must work as-is. Baking an SSID/password
// into the firmware means every user has to rebuild, and a password
// baked into a public release is a leaked password. So credentials
// live in NVS flash instead, entered once through a setup page:
//
//   1. No saved credentials (first boot): the board starts its own
//      WiFi network WIFI_SETUP_AP_NAME and shows instructions on
//      the TFT. Join it with a phone, open http://192.168.4.1,
//      pick your network, enter the password, save. The board
//      stores it in NVS and restarts.
//   2. Later boots use the saved credentials automatically.
//   3. To change networks: power on normally, then press BOOT when
//      the screen prompts (within a few seconds of boot). Do NOT
//      hold BOOT while powering on: GPIO0 is a strapping pin, held
//      low at reset the ESP32 enters the ROM download bootloader
//      and this firmware never runs. The setup page then runs
//      again and overwrites the saved values.
//   4. If nobody configures anything within the timeout, boot
//      continues offline — the device still works, just without
//      the WiFi fetch.
//
// Compile-time WIFI_SSID/WIFI_PASS in main.cpp still work as an
// override for local builds; leave them empty for releases.

#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

#ifndef WIFI_SETUP_AP_NAME
#define WIFI_SETUP_AP_NAME "ESP32-Setup"
#endif

static bool wifiConfigLoad(String &ssid, String &pass) {
  Preferences p;
  if (!p.begin("wifi", true)) return false;
  ssid = p.getString("ssid", "");
  pass = p.getString("pass", "");
  p.end();
  return ssid.length() > 0;
}

static void wifiConfigSave(const String &ssid, const String &pass) {
  Preferences p;
  p.begin("wifi", false);
  p.putString("ssid", ssid);
  p.putString("pass", pass);
  p.end();
}

// True if the BOOT button (GPIO0 on the CYD) is pressed within
// windowMs. This must be polled AFTER normal boot, with an on-screen
// prompt: GPIO0 low at reset selects the ROM download bootloader,
// so "hold BOOT at power-on" can never reach this code.
static bool wifiConfigBootButtonPressedWithin(unsigned long windowMs) {
  pinMode(0, INPUT_PULLUP);
  unsigned long t0 = millis();
  while (millis() - t0 < windowMs) {
    if (digitalRead(0) == LOW) {
      delay(30);  // debounce
      if (digitalRead(0) == LOW) return true;
    }
    delay(10);
  }
  return false;
}

static String wifiConfigEscape(const String &s) {
  String out;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

// Run the setup access point + web form. Returns true if new
// credentials were saved (caller should restart), false on timeout.
static bool wifiConfigRunSetup(unsigned long timeoutMs) {
  WiFi.mode(WIFI_AP_STA);
  // Scan first so the form can suggest nearby networks.
  int found = WiFi.scanNetworks();
  String options;
  for (int i = 0; i < found; i++) {
    options += "<option value=\"" + wifiConfigEscape(WiFi.SSID(i)) + "\">";
  }
  WiFi.scanDelete();

  WiFi.softAP(WIFI_SETUP_AP_NAME);
  IPAddress ip = WiFi.softAPIP();
  Serial.printf("WiFi setup: join \"%s\", open http://%s\n",
                WIFI_SETUP_AP_NAME, ip.toString().c_str());

  DNSServer dns;
  dns.start(53, "*", ip);  // captive-portal style redirect
  WebServer server(80);
  bool saved = false;

  String page =
      "<!DOCTYPE html><html><head><meta name=viewport "
      "content='width=device-width,initial-scale=1'>"
      "<title>WiFi setup</title></head><body style='font-family:sans-serif'>"
      "<h2>WiFi setup</h2>"
      "<form method=POST action=/save>"
      "<p>Network name<br><input name=ssid list=ssids required "
      "style='width:100%;font-size:1.2em'></p>"
      "<datalist id=ssids>" + options + "</datalist>"
      "<p>Password<br><input name=pass type=password "
      "style='width:100%;font-size:1.2em'></p>"
      "<p><button type=submit style='font-size:1.2em'>Save and restart</button></p>"
      "</form></body></html>";

  server.on("/", [&]() { server.send(200, "text/html", page); });
  server.on("/save", HTTP_POST, [&]() {
    String ssid = server.arg("ssid");
    String pass = server.arg("pass");
    ssid.trim();
    if (ssid.length() == 0) {
      server.send(400, "text/html", "Network name is required.");
      return;
    }
    wifiConfigSave(ssid, pass);
    saved = true;
    server.send(200, "text/html",
                "<!DOCTYPE html><html><body style='font-family:sans-serif'>"
                "<h2>Saved.</h2><p>The board is restarting and will "
                "join your network.</p></body></html>");
  });
  server.onNotFound([&]() {
    server.sendHeader("Location", "http://" + ip.toString() + "/");
    server.send(302, "text/plain", "");
  });
  server.begin();

  unsigned long t0 = millis();
  while (!saved && millis() - t0 < timeoutMs) {
    dns.processNextRequest();
    server.handleClient();
    delay(10);
  }
  server.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  if (!saved) Serial.println("WiFi setup timed out — continuing offline");
  return saved;
}

// Resolve which credentials to use. Compile-time values win (local
// builds), then NVS. If neither exists — or forceSetup is true —
// run the setup page first. Returns true if ssid/pass are usable.
static bool wifiConfigResolve(const char *compileSsid, const char *compilePass,
                              bool forceSetup, String &ssid, String &pass) {
  if (!forceSetup && compileSsid && compileSsid[0]) {
    ssid = compileSsid;
    pass = compilePass ? compilePass : "";
    return true;
  }
  if (!forceSetup && wifiConfigLoad(ssid, pass)) return true;
  if (wifiConfigRunSetup(180000)) {
    // Saved — restart so boot proceeds exactly like a normal boot.
    delay(500);
    ESP.restart();
  }
  // Timed out: fall back to whatever we had, if anything.
  if (compileSsid && compileSsid[0]) {
    ssid = compileSsid;
    pass = compilePass ? compilePass : "";
    return true;
  }
  return wifiConfigLoad(ssid, pass);
}
