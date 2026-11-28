// ESP32 dual 4-pin PWM fan controller
//  - Hand-built captive-portal AP for Wi-Fi credentials
//  - Web UI: live RPM + speed slider per fan
//  - OTA: browser upload (/update) and ArduinoOTA (pio -e ota)
//  - USB serial commands: one line in, one JSON line out (see USB.md)

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include "esp_timer.h"
#include "web_pages.h"

#define FW_VERSION "1.2.0"

// ---------------- Hardware (see PWM Pinout.txt) ----------------
static const uint8_t NUM_FANS = 2;
#if defined(CONFIG_IDF_TARGET_ESP32C3)          // ESP32-C3 Super Mini (env: c3)
static const uint8_t PWM_PINS[NUM_FANS]  = {0, 3};
static const uint8_t TACH_PINS[NUM_FANS] = {1, 4};
static const uint8_t BOOT_BTN_PIN = 9;          // BOOT button; hold 5 s to wipe Wi-Fi settings
static const int8_t  WIFI_OFF_PIN = 10;         // switch to GND = Wi-Fi off (USB-only)
#else                                           // ESP32 dev board (env: usb)
static const uint8_t PWM_PINS[NUM_FANS]  = {33, 32};
static const uint8_t TACH_PINS[NUM_FANS] = {5, 17};
static const uint8_t BOOT_BTN_PIN = 0;          // BOOT button; hold 5 s to wipe Wi-Fi settings
static const int8_t  WIFI_OFF_PIN = -1;         // no Wi-Fi switch on this board
#endif

static const uint32_t PWM_FREQ_HZ   = 25000;    // Intel 4-pin fan spec
static const uint8_t  PWM_RES_BITS  = 10;
static const uint32_t PWM_MAX       = (1u << PWM_RES_BITS) - 1;
static const uint8_t  PULSES_PER_REV = 2;       // standard PC fans
static const uint32_t TACH_MIN_US   = 1000;     // ignore edges closer than this (noise filter, ok up to ~30k RPM)

// ---------------- Wi-Fi / portal ----------------
static const char*    AP_PASSWORD        = "";  // open AP; set 8+ chars to secure it
static const uint32_t STA_CONNECT_TIMEOUT = 20000;
static const uint32_t AP_IDLE_RETRY_MS    = 180000;  // in AP mode w/ saved creds & no clients: reboot and retry
static const byte     DNS_PORT = 53;

WebServer   server(80);
DNSServer   dns;
Preferences prefs;

bool     apMode = false;
String   hostName = "fancontroller";
String   apSsid;
uint32_t restartAt = 0;
uint32_t apIdleSince = 0;
bool     wifiEnabled = false;                   // network stack (Wi-Fi, web, mDNS, OTA) running
bool     wifiSwitchOff = false;                 // debounced: Wi-Fi-off switch is closed (pin grounded)

void pollSerial();
void updateRpm();
void saveDutyIfDirty();

bool readWifiSwitch() { return WIFI_OFF_PIN >= 0 && digitalRead(WIFI_OFF_PIN) == LOW; }

// ---------------- Fan state ----------------
volatile uint32_t tachCount[NUM_FANS] = {0};
volatile uint32_t tachLastUs[NUM_FANS] = {0};
uint8_t  fanDuty[NUM_FANS] = {50, 50};          // percent
uint32_t fanRpm[NUM_FANS]  = {0};
uint32_t dutyDirtyAt = 0;                       // debounce NVS writes

void IRAM_ATTR tachIsr(void* arg) {
  uint32_t i = (uint32_t)arg;
  uint32_t now = (uint32_t)esp_timer_get_time();
  if (now - tachLastUs[i] >= TACH_MIN_US) {
    tachLastUs[i] = now;
    tachCount[i] = tachCount[i] + 1;
  }
}

void applyDuty(uint8_t i) {
  ledcWrite(PWM_PINS[i], (uint32_t)fanDuty[i] * PWM_MAX / 100);
}

void setupFans() {
  prefs.begin("fan", false);  // read-write so the namespace is created on first boot
  for (uint8_t i = 0; i < NUM_FANS; i++) {
    char key[4] = {'d', char('0' + i), 0};
    fanDuty[i] = constrain(prefs.getUChar(key, 50), 0, 100);
  }
  prefs.end();

  for (uint8_t i = 0; i < NUM_FANS; i++) {
    ledcAttach(PWM_PINS[i], PWM_FREQ_HZ, PWM_RES_BITS);
    applyDuty(i);
    pinMode(TACH_PINS[i], INPUT_PULLUP);  // tach is open-collector; external 10k to 3.3V recommended
    attachInterruptArg(digitalPinToInterrupt(TACH_PINS[i]), tachIsr, (void*)(uint32_t)i, FALLING);
  }
}

void updateRpm() {
  static uint32_t lastMs = 0;
  static uint32_t lastCount[NUM_FANS] = {0};
  uint32_t now = millis();
  uint32_t dt = now - lastMs;
  if (dt < 1000) return;
  lastMs = now;
  for (uint8_t i = 0; i < NUM_FANS; i++) {
    uint32_t c = tachCount[i];
    uint32_t pulses = c - lastCount[i];
    lastCount[i] = c;
    uint32_t rpm = (uint64_t)pulses * 60000ULL / (PULSES_PER_REV * dt);
    // light smoothing, but snap to 0 immediately when stopped
    fanRpm[i] = (rpm == 0) ? 0 : (fanRpm[i] == 0 ? rpm : (fanRpm[i] + rpm) / 2);
  }
}

void saveDutyIfDirty() {
  if (dutyDirtyAt && millis() - dutyDirtyAt > 3000) {
    dutyDirtyAt = 0;
    prefs.begin("fan", false);
    for (uint8_t i = 0; i < NUM_FANS; i++) {
      char key[4] = {'d', char('0' + i), 0};
      prefs.putUChar(key, fanDuty[i]);
    }
    prefs.end();
  }
}

// ---------------- Helpers ----------------
String jsonEscape(const String& s) {
  String o;
  o.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

String sanitizeHost(String h) {
  h.toLowerCase();
  String o;
  for (char c : h) if (isalnum((unsigned char)c) || c == '-') o += c;
  if (o.length() == 0) o = "fancontroller";
  if (o.length() > 31) o = o.substring(0, 31);
  return o;
}

void scheduleRestart(uint32_t ms) { restartAt = millis() + ms; if (!restartAt) restartAt = 1; }

void sendJson(int code, const String& body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", body);
}

// ---------------- HTTP handlers ----------------
void handleRoot() {
  if (apMode) { server.sendHeader("Location", "/wifi"); server.send(302, "text/plain", ""); return; }
  server.send_P(200, "text/html", PAGE_MAIN);
}

// Full status object (shared by GET /api/status and the USB "info" command)
String statusJson() {
  String j = "{\"fans\":[";
  for (uint8_t i = 0; i < NUM_FANS; i++) {
    if (i) j += ',';
    j += "{\"duty\":" + String(fanDuty[i]) + ",\"rpm\":" + String(fanRpm[i]) + "}";
  }
  j += "],\"version\":\"" FW_VERSION "\"";
  j += ",\"host\":\"" + jsonEscape(hostName) + "\"";
  j += ",\"ap\":" + String(apMode ? "true" : "false");
  j += ",\"ssid\":\"" + jsonEscape(apMode ? apSsid : WiFi.SSID()) + "\"";
  j += ",\"ip\":\"" + (apMode ? WiFi.softAPIP() : WiFi.localIP()).toString() + "\"";
  j += ",\"rssi\":" + String((apMode || !wifiEnabled) ? 0 : WiFi.RSSI());
  j += ",\"wifi\":" + String(wifiEnabled ? "true" : "false");
  j += ",\"wifiSwitch\":\"" + String(WIFI_OFF_PIN < 0 ? "none" : (wifiSwitchOff ? "wifi-off" : "wifi-on")) + "\"";
  j += ",\"uptime\":" + String(millis() / 1000);
  j += ",\"heap\":" + String(ESP.getFreeHeap());
  j += "}";
  return j;
}

void handleStatus() { sendJson(200, statusJson()); }

void handleSetFan() {
  if (!server.hasArg("id") || !server.hasArg("duty")) { sendJson(400, "{\"ok\":false}"); return; }
  int id = server.arg("id").toInt();
  int duty = server.arg("duty").toInt();
  if (id < 0 || id >= NUM_FANS) { sendJson(400, "{\"ok\":false}"); return; }
  fanDuty[id] = constrain(duty, 0, 100);
  applyDuty(id);
  dutyDirtyAt = millis();
  sendJson(200, "{\"ok\":true}");
}

void handleScan() {
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    WiFi.scanNetworks(true);
    sendJson(200, "{\"scanning\":true}");
    return;
  }
  if (n == WIFI_SCAN_RUNNING) { sendJson(200, "{\"scanning\":true}"); return; }

  String j = "{\"scanning\":false,\"networks\":[";
  bool first = true;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    // skip duplicates (keep strongest — results are sorted by RSSI)
    bool dup = false;
    for (int k = 0; k < i; k++) if (WiFi.SSID(k) == s) { dup = true; break; }
    if (dup) continue;
    if (!first) j += ',';
    first = false;
    j += "{\"ssid\":\"" + jsonEscape(s) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
         ",\"open\":" + String(WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
  }
  j += "]}";
  WiFi.scanDelete();
  sendJson(200, j);
}

void handleWifiSave() {
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  String host = sanitizeHost(server.arg("host"));
  if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 64 ||
      (pass.length() > 0 && pass.length() < 8)) {
    sendJson(400, "{\"ok\":false,\"err\":\"Invalid SSID or password (password must be empty or 8-64 chars)\"}");
    return;
  }
  prefs.begin("wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("host", host);
  prefs.end();
  sendJson(200, "{\"ok\":true,\"host\":\"" + jsonEscape(host) + "\"}");
  scheduleRestart(1500);
}

void handleWifiReset() {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.end();
  sendJson(200, "{\"ok\":true}");
  scheduleRestart(1000);
}

void handleRestart() {
  sendJson(200, "{\"ok\":true}");
  scheduleRestart(500);
}

void handleUpdateDone() {
  bool ok = !Update.hasError();
  String body = ok ? "{\"ok\":true}" : "{\"ok\":false,\"err\":\"" + jsonEscape(Update.errorString()) + "\"}";
  server.sendHeader("Connection", "close");
  sendJson(ok ? 200 : 500, body);
  if (ok) scheduleRestart(1000);
}

void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    Serial.printf("OTA: receiving %s\n", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.isRunning() && Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) Serial.printf("OTA: success, %u bytes\n", up.totalSize);
    else Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    Serial.println("OTA: aborted");
  }
}

void handleNotFound() {
  if (apMode) {  // captive portal: send every unknown URL to the setup page
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/wifi");
    server.send(302, "text/plain", "");
    return;
  }
  server.send(404, "text/plain", "Not found");
}

void setupServer() {
  static bool routesAdded = false;  // the network can be stopped and started again by the switch
  if (routesAdded) { server.begin(); return; }
  routesAdded = true;
  server.on("/", HTTP_GET, handleRoot);
  server.on("/control", HTTP_GET, []() { server.send_P(200, "text/html", PAGE_MAIN); });
  server.on("/wifi", HTTP_GET, []() { server.send_P(200, "text/html", PAGE_WIFI); });
  server.on("/update", HTTP_GET, []() { server.send_P(200, "text/html", PAGE_UPDATE); });
  server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/fan", HTTP_POST, handleSetFan);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/wifi", HTTP_POST, handleWifiSave);
  server.on("/api/wifi/reset", HTTP_POST, handleWifiReset);
  server.on("/api/restart", HTTP_POST, handleRestart);
  // OS captive-portal probes
  for (const char* p : {"/generate_204", "/gen_204", "/hotspot-detect.html", "/connecttest.txt",
                        "/ncsi.txt", "/fwlink", "/redirect", "/canonical.html", "/success.txt"}) {
    server.on(p, []() { handleNotFound(); });
  }
  server.onNotFound(handleNotFound);
  server.begin();
}

// ---------------- Wi-Fi ----------------
void startAP() {
  apMode = true;
  uint64_t mac = ESP.getEfuseMac();  // bytes stored little-endian: byte 5 of MAC is bits 40-47
  char buf[32];
  snprintf(buf, sizeof buf, "FanController-%02X%02X", (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
  apSsid = buf;

  if (WiFi.getMode() != WIFI_OFF) WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);  // STA side needed for scanning
  WiFi.setTxPower(WIFI_POWER_15dBm);  // softer current spike on weak USB supplies
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP(apSsid.c_str(), strlen(AP_PASSWORD) ? AP_PASSWORD : nullptr);
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(DNS_PORT, "*", WiFi.softAPIP());
  WiFi.scanNetworks(true);
  apIdleSince = millis();
  Serial.printf("AP mode: join \"%s\" and open http://192.168.4.1\n", apSsid.c_str());
}

bool connectSTA(const String& ssid, const String& pass) {
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_15dBm);
  WiFi.setHostname(hostName.c_str());
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.printf("Connecting to \"%s\"", ssid.c_str());
  uint32_t t0 = millis();
  uint32_t dotAt = t0;
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < STA_CONNECT_TIMEOUT) {
    // keep USB commands and RPM working during the (up to 20 s) connect
    updateRpm();
    pollSerial();
    saveDutyIfDirty();
    delay(10);
    if (millis() - dotAt >= 250) { dotAt = millis(); Serial.print('.'); }
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) return false;
  Serial.printf("Connected, IP %s  (http://%s.local)\n", WiFi.localIP().toString().c_str(), hostName.c_str());
  return true;
}

void setupOTA() {
  ArduinoOTA.setHostname(hostName.c_str());
  ArduinoOTA.setMdnsEnabled(false);  // we run MDNS ourselves
  ArduinoOTA.onStart([]() { Serial.println("ArduinoOTA start"); });
  ArduinoOTA.onEnd([]() { Serial.println("ArduinoOTA done"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("ArduinoOTA error %u\n", e); });
  ArduinoOTA.begin();
}

// Wi-Fi (saved network, else setup hotspot), mDNS, web server and OTA
void startNetwork() {
  prefs.begin("wifi", false);
  String ssid = prefs.isKey("ssid") ? prefs.getString("ssid") : "";
  String pass = prefs.isKey("pass") ? prefs.getString("pass") : "";
  hostName = sanitizeHost(prefs.isKey("host") ? prefs.getString("host") : "fancontroller");
  prefs.end();

  if (ssid.length() == 0 || !connectSTA(ssid, pass)) startAP();

  if (MDNS.begin(hostName.c_str())) {
    MDNS.addService("http", "tcp", 80);
    MDNS.enableArduino(3232, false);  // so `pio -e ota` / Arduino IDE can find it
  }
  setupServer();
  setupOTA();
  wifiEnabled = true;
}

// Radio fully off: no hotspot, no web UI, no OTA. Fans and USB keep running.
void stopNetwork() {
  ArduinoOTA.end();
  MDNS.end();
  server.stop();
  if (apMode) dns.stop();
  WiFi.scanDelete();
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  apMode = false;
  wifiEnabled = false;
}

// Wi-Fi-off switch, debounced. Acts live, without a reboot (a reboot would drop USB on the host).
void checkWifiSwitch() {
  if (WIFI_OFF_PIN < 0) return;
  static bool last = wifiSwitchOff;
  static uint32_t changedAt = 0;
  bool now = readWifiSwitch();
  if (now != last) { last = now; changedAt = millis(); return; }
  if (now == wifiSwitchOff || millis() - changedAt < 100) return;
  wifiSwitchOff = now;
  if (wifiSwitchOff && wifiEnabled) {
    stopNetwork();
    Serial.println("Wi-Fi switch: Wi-Fi off");
  } else if (!wifiSwitchOff && !wifiEnabled) {
    Serial.println("Wi-Fi switch: Wi-Fi on");
    startNetwork();
  }
}

void checkResetButton() {
  static uint32_t pressedAt = 0;
  if (digitalRead(BOOT_BTN_PIN) == LOW) {
    if (!pressedAt) pressedAt = millis();
    else if (millis() - pressedAt > 5000) {
      Serial.println("BOOT held 5 s: clearing Wi-Fi settings");
      prefs.begin("wifi", false);
      prefs.clear();
      prefs.end();
      delay(200);
      ESP.restart();
    }
  } else {
    pressedAt = 0;
  }
}

// ---------------- USB serial commands (see USB.md) ----------------
// One command per line (\n or \r), case-insensitive. Every command gets exactly one JSON line back
// with "ok". Anything else printed on the port (boot log, Wi-Fi messages) is never valid JSON with "ok".
uint32_t lastSerialCmdMs = 0;

void serialReply(const String& s) { Serial.print(s); Serial.print('\n'); }
void serialErr(const char* e) { serialReply(String("{\"ok\":false,\"err\":\"") + e + "\"}"); }

void serialFans() {
  String j = "{\"ok\":true,\"fans\":[";
  for (uint8_t i = 0; i < NUM_FANS; i++) {
    if (i) j += ',';
    j += "{\"fan\":" + String(i + 1) + ",\"duty\":" + String(fanDuty[i]) + ",\"rpm\":" + String(fanRpm[i]) + "}";
  }
  serialReply(j + "]}");
}

bool isNumber(const String& s) {
  if (!s.length() || s.length() > 3) return false;
  for (char c : s) if (!isdigit((unsigned char)c)) return false;
  return true;
}

void handleSerialLine(String line) {
  line.trim();
  line.toLowerCase();
  if (!line.length()) return;
  lastSerialCmdMs = millis();

  String tok[4];
  uint8_t n = 0;
  int pos = 0;
  while (pos < (int)line.length() && n < 4) {
    while (pos < (int)line.length() && line[pos] == ' ') pos++;
    int end = line.indexOf(' ', pos);
    if (end < 0) end = line.length();
    if (end > pos) tok[n++] = line.substring(pos, end);
    pos = end;
  }

  const String& cmd = tok[0];
  if (cmd == "status" || cmd == "s") {
    if (n != 1) return serialErr("usage: status");
    serialFans();
  } else if (cmd == "set") {
    if (n != 3) return serialErr("usage: set <1|2|all> <0-100>");
    if (!isNumber(tok[2]) || tok[2].toInt() > 100) return serialErr("duty must be 0-100");
    uint8_t duty = tok[2].toInt();
    if (tok[1] == "all") {
      for (uint8_t i = 0; i < NUM_FANS; i++) { fanDuty[i] = duty; applyDuty(i); }
    } else {
      if (!isNumber(tok[1]) || tok[1].toInt() < 1 || tok[1].toInt() > NUM_FANS) return serialErr("fan must be 1, 2 or all");
      uint8_t i = tok[1].toInt() - 1;
      fanDuty[i] = duty;
      applyDuty(i);
    }
    dutyDirtyAt = millis();  // saved to flash after 3 s without changes, restored at power-up
    serialFans();
  } else if (cmd == "info") {
    if (n != 1) return serialErr("usage: info");
    serialReply("{\"ok\":true," + statusJson().substring(1));
  } else if (cmd == "help" || cmd == "?") {
    serialReply("{\"ok\":true,\"commands\":[\"status\",\"set <1|2|all> <0-100>\",\"info\",\"help\"]}");
  } else {
    serialErr("unknown command (try help)");
  }
}

void pollSerial() {
  static String buf;
  static bool overflow = false;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (overflow) serialErr("line too long");
      else if (buf.length()) handleSerialLine(buf);
      buf = "";
      overflow = false;
    } else if (buf.length() < 64) {
      buf += c;
    } else {
      overflow = true;
    }
  }
}

// True while something is driving the fans over USB, so AP mode must not reboot to retry Wi-Fi
// (a reboot drops the USB device on the host).
bool usbInUse() {
#if ARDUINO_USB_CDC_ON_BOOT
  if (Serial) return true;  // native USB (C3): a host is attached
#endif
  return lastSerialCmdMs && millis() - lastSerialCmdMs < AP_IDLE_RETRY_MS;
}

// ---------------- Arduino ----------------
void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  // native USB (C3) re-enumerates on reset: give the PC up to 2 s to reconnect so the boot log isn't lost
  for (uint32_t t0 = millis(); !Serial && millis() - t0 < 2000;) delay(10);
#endif
  delay(100);
  Serial.printf("\nFan Controller v%s\n", FW_VERSION);
  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
  if (WIFI_OFF_PIN >= 0) {
    pinMode(WIFI_OFF_PIN, INPUT_PULLUP);
    delay(5);
    wifiSwitchOff = readWifiSwitch();
  }

  setupFans();
  delay(300);  // let supply settle (fans spinning up) before the radio starts

  if (wifiSwitchOff) {
    WiFi.mode(WIFI_OFF);
    Serial.println("Wi-Fi switch: Wi-Fi off (USB only)");
  } else {
    startNetwork();
  }
}

void loop() {
  if (wifiEnabled) {
    if (apMode) dns.processNextRequest();
    server.handleClient();
    ArduinoOTA.handle();
  }
  updateRpm();
  pollSerial();
  saveDutyIfDirty();
  checkResetButton();
  checkWifiSwitch();

  if (apMode) {
    // If creds are saved but the router was just unreachable (e.g. power outage), retry periodically.
    // Not while USB is in use: the reboot would drop the serial port on the host.
    if (WiFi.softAPgetStationNum() > 0 || usbInUse()) apIdleSince = millis();
    else if (millis() - apIdleSince > AP_IDLE_RETRY_MS) {
      prefs.begin("wifi", false);
      bool haveCreds = prefs.isKey("ssid");
      prefs.end();
      if (haveCreds) { Serial.println("AP idle, retrying saved Wi-Fi"); ESP.restart(); }
      apIdleSince = millis();
    }
  }

  if (restartAt && (int32_t)(millis() - restartAt) >= 0) {
    if (dutyDirtyAt) { dutyDirtyAt = 1; saveDutyIfDirty(); }
    delay(100);
    ESP.restart();
  }
  delay(2);
}
