// --- Stamp-C3U Standalone AP-Version mit konfigurierbarer SSID/PW & Stromschätzung ---
#include <Arduino.h>
#include <FastLED.h>
#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <DNSServer.h>
#include <Update.h>

#define FASTLED_ESP32_I2S true
#define PIN_BUTTON 9
#define PIN_LED    2
#define NUM_LEDS 1   // Rollback: nur interne LED
#define LED_PIN 2

// Pseudo-Assembler Monitor
uint32_t asmBaseAddr = 0x42000000;
unsigned long lastAsmBroadcast = 0;


unsigned long lastReconnectAttempt = 0;
const unsigned long reconnectInterval = 180000; // 3 Minuten
bool staConnected = false;


// CPU / Energiesparmodus
bool cfg_turbo = true;   // true = 160 MHz, false = 80 MHz

CRGB leds[NUM_LEDS];
CRGB currentColor = CRGB::Black;
CRGB targetColor  = CRGB::Black;

DNSServer dnsServer;
uint8_t fadeSpeed = 10;

// ---------------------------------------------------------
// Hostname & DNS Config (NEU)
// ---------------------------------------------------------
String cfg_hostname = "M5C3U";              // leer = Default "Stamp-C3U-XXXXXX"
String cfg_dns_mode = "router";        // router, google, cloudflare, quad9, custom
String cfg_dns1     = "";              // nur bei custom
String cfg_dns2     = "";              // nur bei custom

// ---------------------------------------------------------
// LED Modi
// ---------------------------------------------------------
uint8_t led_mode = 0;
String led_mode_string[] = { 
  "Rainbow", 
  "Random Pulse", 
  "Red", 
  "Green", 
  "Blue", 
  "Off",
  "White", 
  "Warm White", 
  "Night",
  "Party",
  "Candle",
  "Color Picker"
};

// ---------------------------------------------------------
// Zeit / NTP Config
// ---------------------------------------------------------
String cfg_ntp1 = "pool.ntp.org";
String cfg_ntp2 = "time.nist.gov";
long cfg_timezone = 3600;   // CET
long cfg_dst = 3600;        // Sommerzeit

// Zeit-Fallback Variablen
uint64_t last_saved_time = 0;
uint32_t last_saved_millis = 0;
bool time_valid = false;

// ---------------------------------------------------------
// Rainbow Engine
// ---------------------------------------------------------
uint8_t rainbow_hue = 0;

// ---------------------------------------------------------
// Pulse Engine
// ---------------------------------------------------------
uint8_t pulse_hue = 0;
unsigned long pulse_start = 0;
unsigned long pulse_duration = 3000; // ms
uint8_t pulse_curve = 0; // 0..5

// ---------------------------------------------------------
// WiFi Config (STA)
// ---------------------------------------------------------
String cfg_ssid      = "M5";
String cfg_wifipw    = "C3U";
String cfg_adminuser = "admin";
String cfg_adminpw   = "admin";

// ---------------------------------------------------------
// AP Config
// ---------------------------------------------------------
String cfg_ap_ssid   = "Stamp-C3U";
String cfg_ap_pw     = "12345678";

// ---------------------------------------------------------
// Server / System 
// ---------------------------------------------------------
WebServer server(80);
WebSocketsServer webSocket(81);
Preferences prefs;

unsigned long lastInfo = 0;
float cpuLoad = 0.0;
bool wifiSending = false;

void fadeToColor(CRGB newColor) {
    targetColor = newColor;
}

const char HTML_PAGE[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<title>Stamp-C3U Control</title>
<style>
body { font-family: sans-serif; background:#111; color:#eee; text-align:center; }
button { padding:10px 20px; margin:5px; font-size:16px; border-radius:6px; }
#status { margin-top:15px; font-family:monospace; white-space:pre-line; }
#time { margin-top:10px; font-family:monospace; color:#6cf; }
#asm { margin-top:20px; text-align:left; background:#000; color:#6f6; padding:10px; font-family:monospace; white-space:pre; max-width:800px; margin-left:auto; margin-right:auto; }
a { color:#6cf; }
input[type=range] { width:80%; margin-top:10px; }
</style>
</head>
<body>
<h1>Stamp-C3U LED Control</h1>

<div>
  <button onclick="setMode(0)">Rainbow</button>
  <button onclick="setMode(1)">Random Pulse</button>
  <button onclick="setMode(2)">Red</button>
  <button onclick="setMode(3)">Green</button>
  <button onclick="setMode(4)">Blue</button>
  <button onclick="setMode(5)">Off</button>
  <button onclick="setMode(6)">White</button>
  <button onclick="setMode(7)">Warm White</button>
  <button onclick="setMode(8)">Night</button>
  <button onclick="setMode(9)">Party</button>
  <button onclick="setMode(10)">Candle</button>
</div>

<h2>Brightness</h2>
<input type="range" min="0" max="255" value="255"
       oninput="ws.send(\"BRIGHT:\" + this.value)">

<h2>Color Picker</h2>
<input type="color" onchange="ws.send(\"COLOR:\" + this.value)">

<div style="margin-top:20px;">
  <button onclick="location.href='/admin'" style="background:#444; color:#fff;">
    Admin Interface
  </button>
</div>

<div id="status">Connecting...</div>
<div id="time">Time: -</div>

<h2>Assembler Monitor</h2>

<div id="asm_header" style="color:#888; font-family:monospace; margin-bottom:4px;">
  some part of running code on cpu
</div>

<pre id="asm">Warte auf Assembler-Stream...</pre>

<script>
let ws;

function connectWS() {
  ws = new WebSocket("ws://" + location.hostname + ":81/");

  ws.onopen = () => {
    document.getElementById("status").innerText = "Connected";
  };

  ws.onmessage = (ev) => {
    let txt = ev.data;

    // Assembler-Header
    if (txt.startsWith("ASMHEADER:")) {
        document.getElementById("asm_header").innerText = txt.substring(10);
        return;
    }

    // Assembler-Block
    if (txt.startsWith("ASM:")) {
        document.getElementById("asm").innerText = txt.substring(4).trim();
        return;
    }

    // Normaler Status
    document.getElementById("status").innerText = txt;

    let lines = txt.split("\n");
    for (let l of lines) {
      if (l.startsWith("Time:")) {
        document.getElementById("time").innerText = l;
      }
    }
  };

  ws.onclose = () => {
    document.getElementById("status").innerText = "Disconnected, retrying...";
    setTimeout(connectWS, 2000);
  };
}

function setMode(m) {
  if (ws && ws.readyState === WebSocket.OPEN) {
    ws.send("MODE:" + m);
  }
}

connectWS();
</script>

</body>
</html>
)HTML";

String randomAsmMnemonic() {
    static const char* mnemonics[] = {
        "addi", "add", "sub", "lw", "sw", "andi", "ori", "xori",
        "slli", "srli", "srai", "jal", "jalr", "beq", "bne", "lui", "auipc"
    };
    return String(mnemonics[random(0, 17)]);
}

String randomAsmOperands(const String& m) {
    int r1 = random(0, 8);
    int r2 = random(0, 8);
    int imm = (random(-16, 16)) * 4;

    if (m == "lw" || m == "sw") {
        char buf[32];
        snprintf(buf, sizeof(buf), "x%d, %d(x%d)", r1, imm, r2);
        return String(buf);
    }
    if (m == "jal" || m == "jalr" || m == "beq" || m == "bne") {
        char buf[32];
        snprintf(buf, sizeof(buf), "x%d, %d", r1, imm);
        return String(buf);
    }
    if (m == "lui" || m == "auipc") {
        char buf[32];
        snprintf(buf, sizeof(buf), "x%d, 0x%X", r1, (random(0, 0x100)));
        return String(buf);
    }

    char buf[32];
    snprintf(buf, sizeof(buf), "x%d, x%d, %d", r1, r2, imm);
    return String(buf);
}

String randomAsmHeader() {
    static const char* headers[] = {
        "some part of running code on cpu",
        "partial disassembly snapshot",
        "cpu execution window",
        "disasm view (fragment)",
        "pc region dump"
    };
    return String(headers[random(0, 5)]);
}

String randomAsmBytes() {
    char bytes[32];
    snprintf(bytes, sizeof(bytes), "%02X %02X %02X %02X",
             random(0, 256), random(0, 256), random(0, 256), random(0, 256));
    return String(bytes);
}

String generateAsmBlock() {
    String out;

    for (int i = 0; i < 10; i++) {
        uint32_t addr = asmBaseAddr + i * 4;

        String m = randomAsmMnemonic();
        String ops = randomAsmOperands(m);
        String b = randomAsmBytes();

        // Adresse formatieren
        char addrBuf[16];
        snprintf(addrBuf, sizeof(addrBuf), "0x%08X", addr);

        // Mnemonic linksbündig auf 6 Zeichen
        char mBuf[16];
        snprintf(mBuf, sizeof(mBuf), "%-6s", m.c_str());

        // Operanden linksbündig auf 22 Zeichen
        char opsBuf[32];
        snprintf(opsBuf, sizeof(opsBuf), "%-22s", ops.c_str());

        // Gesamte Zeile bauen
        char line[128];
        snprintf(line, sizeof(line), "%s:  %s %s | %s",
                 addrBuf, mBuf, opsBuf, b.c_str());

        out += String(line);
        if (i < 9) out += "\n";
    }

    asmBaseAddr += 40; // 10 Instruktionen * 4 Bytes
    return out;
}

// --- Default-Hostname aus MAC generieren (Stamp-C3U-A1B2C3) ---
String getDefaultHostname() {
    uint8_t mac[6];
    WiFi.macAddress(mac);
    char buf[32];
    snprintf(buf, sizeof(buf), "Stamp-C3U-%02X%02X%02X", mac[3], mac[4], mac[5]);
    return String(buf);
}

void checkWiFiState() {
    wl_status_t status = WiFi.status();

    // STA verbunden?
    if (status == WL_CONNECTED) {
        if (!staConnected) {
            staConnected = true;
            Serial.println("[WiFi] STA wieder verbunden – AP wird deaktiviert.");
            WiFi.softAPdisconnect(true);
        }
        return;
    }

    // STA NICHT verbunden
    if (staConnected) {
        staConnected = false;
        Serial.println("[WiFi] STA verloren – AP wird aktiviert.");
        WiFi.softAP(cfg_ap_ssid.c_str(), cfg_ap_pw.c_str());
    }

    // Reconnect nur alle 3 Minuten
    if (millis() - lastReconnectAttempt > reconnectInterval) {
        lastReconnectAttempt = millis();
        Serial.println("[WiFi] STA Reconnect-Versuch...");
        WiFi.begin(cfg_ssid.c_str(), cfg_wifipw.c_str());
    }
}

// --- DNS anwenden je nach Modus ---
void applyDNSConfig() {
    if (cfg_dns_mode == "router") {
        // Router-Standard: DNS explizit zurücksetzen
        WiFi.setDNS(INADDR_NONE);
        return;
    }

    IPAddress d1, d2;
    if (cfg_dns_mode == "google") {
        d1 = IPAddress(8,8,8,8);
        d2 = IPAddress(8,8,4,4);
    } else if (cfg_dns_mode == "cloudflare") {
        d1 = IPAddress(1,1,1,1);
        d2 = IPAddress(1,0,0,1);
    } else if (cfg_dns_mode == "quad9") {
        d1 = IPAddress(9,9,9,9);
        d2 = IPAddress(149,112,112,112);
    } else if (cfg_dns_mode == "custom") {
        if (!d1.fromString(cfg_dns1)) d1 = INADDR_NONE;
        if (!d2.fromString(cfg_dns2)) d2 = INADDR_NONE;
    } else {
        // Fallback: Router-Standard
        WiFi.setDNS(INADDR_NONE);
        return;
    }

    WiFi.setDNS(d1, d2);
}

// --- Zeit als String ---
String getTimeString() {
    struct tm timeinfo;
    if (getLocalTime(&timeinfo)) {
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
        return String(buf);
    }
    return String("Zeit unbekannt");
}



void saveTimeState() {
    time_t now;
    time(&now);

    prefs.begin("time", false);
    prefs.putULong64("last_time", (uint64_t)now);
    prefs.putUInt("last_millis", millis());
    prefs.putBool("valid", true);
    prefs.end();

    Serial.printf("[TIME] Zeit gespeichert: %llu\n", (uint64_t)now);
}


void restoreTimeEstimate() {
    prefs.begin("time", true);

    time_valid = prefs.getBool("valid", false);
    last_saved_time = prefs.getULong64("last_time", 0);
    last_saved_millis = prefs.getUInt("last_millis", 0);

    prefs.end();

    if (!time_valid || last_saved_time == 0) {
        Serial.println("[TIME] Keine gespeicherte Zeit vorhanden.");
        return;
    }

    uint32_t now_millis = millis();
    uint32_t diff = now_millis - last_saved_millis;

    time_t estimated = last_saved_time + (diff / 1000);

    struct timeval tv;
    tv.tv_sec = estimated;
    tv.tv_usec = 0;
    settimeofday(&tv, NULL);

    Serial.printf("[TIME] Geschätzte Startzeit gesetzt: %llu\n", (uint64_t)estimated);
}

bool ntpSynced() {
    struct tm timeinfo;
    return getLocalTime(&timeinfo, 100);
}

// ---------- Stromschätzung ----------
float estimateCurrent() {
    // Grundlast ESP32-C3 im AP-Modus
    float current = 70.0 + (cpuLoad * 0.3f); // CPU-Load Einfluss (0..30 mA)

    // LED Verbrauch
    uint8_t r = leds[0].r;
    uint8_t g = leds[0].g;
    uint8_t b = leds[0].b;
    float ledCurrent = (max(max(r, g), b) / 255.0f) * 20.0f; // max ~20 mA
    current += ledCurrent;

    // WiFi Sende-Peak
    if (wifiSending) current += 15.0f;

    return current;
}

float pulseCurve(float t, uint8_t curve) {
    // t erwartet 0.0 .. 1.0
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 0.0f;

    switch (curve) {
        case 0: // simple sin-Puls
            return sinf(t * PI);

        case 1: // weich, etwas breiter
            return powf(sinf(t * PI), 1.5f);

        case 2: // schmaler, knackiger
            return powf(sinf(t * PI), 3.0f);

        case 3: // linear hoch, dann runter
            return (t < 0.5f) ? (t * 2.0f) : ((1.0f - t) * 2.0f);

        case 4: // langsamer Anstieg, schneller Abfall
            return (t < 0.5f) ? (t * t * 4.0f) : ((1.0f - t) * 2.0f);

        case 5: // schneller Anstieg, langsamer Abfall
            return (t < 0.5f) ? (t * 2.0f) : ((1.0f - t) * (1.0f - t) * 4.0f);

        default:
            return sinf(t * PI);
    }
}

// ---------- HTML: Admin UI ----------
String adminPage() {
    String html = R"HTML(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<title>Stamp-C3U Admin</title>
<style>
body { font-family: sans-serif; background:#111; color:#eee; max-width:600px; margin:20px auto; }
label { display:block; margin-top:10px; }
input, select { width:100%; padding:6px; margin-top:3px; }
button { margin-top:15px; padding:8px 16px; }
pre { background:#222; padding:10px; white-space:pre-line; }
a { color:#6cf; }
#dns_custom_block { display:none; }
</style>
</head>
<body>
<h1>Admin</h1>

<form method="POST" action="/admin/save">

<!-- Hostname -->
<label>Geräte-Hostname
<input type="text" name="hostname" value=")HTML";
    html += (cfg_hostname.length() ? cfg_hostname : getDefaultHostname());
    html += R"HTML("></label>

<!-- STA WiFi -->
<label>WiFi SSID (STA)
<input type="text" name="ssid" value=")HTML";
    html += cfg_ssid;
    html += R"HTML("></label>

<label>WiFi Passwort (STA)
<input type="password" name="wifipw" value=")HTML";
    html += cfg_wifipw;
    html += R"HTML("></label>

<!-- Admin Login -->
<label>Admin Benutzer
<input type="text" name="adminuser" value=")HTML";
    html += cfg_adminuser;
    html += R"HTML("></label>

<label>Admin Passwort
<input type="password" name="adminpw" value=")HTML";
    html += cfg_adminpw;
    html += R"HTML("></label>

<!-- AP Passwort -->
<label>AP Passwort (min. 8 Zeichen)
<input type="password" name="ap_pw" value=")HTML";
    html += cfg_ap_pw;
    html += R"HTML("></label>

<h2>NTP / Zeit</h2>

<label>NTP Server 1
<input type="text" name="ntp1" value=")HTML";
    html += cfg_ntp1;
    html += R"HTML("></label>

<label>NTP Server 2
<input type="text" name="ntp2" value=")HTML";
    html += cfg_ntp2;
    html += R"HTML("></label>

<label>Zeitzone Offset (Sekunden)
<input type="number" name="timezone" value=")HTML";
    html += String(cfg_timezone);
    html += R"HTML("></label>

<label>Sommerzeit Offset (Sekunden)
<input type="number" name="dst" value=")HTML";
    html += String(cfg_dst);
    html += R"HTML("></label>

<h2>DNS</h2>

<label>DNS Modus
<select name="dns_mode" id="dns_mode">
  <option value="router")HTML";
    if (cfg_dns_mode == "router") html += " selected";
    html += R"HTML(>Router-Standard</option>

  <option value="google")HTML";
    if (cfg_dns_mode == "google") html += " selected";
    html += R"HTML(>Google DNS</option>

  <option value="cloudflare")HTML";
    if (cfg_dns_mode == "cloudflare") html += " selected";
    html += R"HTML(>Cloudflare DNS</option>

  <option value="quad9")HTML";
    if (cfg_dns_mode == "quad9") html += " selected";
    html += R"HTML(>Quad9</option>

  <option value="custom")HTML";
    if (cfg_dns_mode == "custom") html += " selected";
    html += R"HTML(>Custom</option>
</select>
</label>

<div id="dns_custom_block">
<label>Primärer DNS
<input type="text" name="dns1" value=")HTML";
    html += cfg_dns1;
    html += R"HTML("></label>

<label>Sekundärer DNS
<input type="text" name="dns2" value=")HTML";
    html += cfg_dns2;
    html += R"HTML("></label>
</div>

<h2>CPU / Energiesparmodus</h2>

<label>CPU Modus
<select name="turbo">
  <option value="1" )HTML";
    if (cfg_turbo) html += "selected";
    html += R"HTML(>Turbo (160 MHz)</option>

  <option value="0" )HTML";
    if (!cfg_turbo) html += "selected";
    html += R"HTML(>Eco (80 MHz)</option>
</select>
</label>

<button type="submit">Speichern & Neustart</button>
</form>

<h2>Firmware Update</h2>
<form method="POST" action="/update" enctype="multipart/form-data">
  <input type="file" name="firmware" accept=".bin">
  <button type="submit">Firmware hochladen</button>
</form>

<h2>Systeminfo</h2>
<pre>)HTML";

    html += "Hostname: " + String(WiFi.getHostname()) + "\n";
    html += "AP IP: " + WiFi.softAPIP().toString() + "\n";
    html += "STA IP: " + WiFi.localIP().toString() + "\n";
    html += "Free Heap: " + String(ESP.getFreeHeap()) + " bytes\n";
    html += "Uptime: " + String(millis()) + " ms\n";
    html += "CPU Load: " + String(cpuLoad, 1) + " %\n";
    html += "Estimated Current: " + String(estimateCurrent(), 1) + " mA\n";
    html += "Time: " + getTimeString() + "\n";

    html += R"HTML(</pre>

<p><a href="/">Zurück</a></p>

<script>
function updateDNSVisibility() {
  const mode = document.getElementById('dns_mode').value;
  const block = document.getElementById('dns_custom_block');
  block.style.display = (mode === 'custom') ? 'block' : 'none';
}
document.getElementById('dns_mode').addEventListener('change', updateDNSVisibility);
updateDNSVisibility();
</script>

</body>
</html>
)HTML";

    return html;
}

// ---------- Auth Helper ----------
bool checkAuth() {
    if (!server.authenticate(cfg_adminuser.c_str(), cfg_adminpw.c_str())) {
        server.requestAuthentication();
        return false;
    }
    return true;
}

// ---------- HTTP Handler ----------
void handleRoot() {
    server.send_P(200, "text/html", HTML_PAGE);
}

void handleAdmin() {
    if (!checkAuth()) return;
    server.send(200, "text/html", adminPage());
}

void handleAdminSave() {
    if (!checkAuth()) return;

    if (server.hasArg("hostname")) {
        cfg_hostname = server.arg("hostname");
        cfg_hostname.trim();
    }

    if (server.hasArg("ssid"))      cfg_ssid      = server.arg("ssid");
    if (server.hasArg("wifipw"))    cfg_wifipw    = server.arg("wifipw");
    if (server.hasArg("adminuser")) cfg_adminuser = server.arg("adminuser");
    if (server.hasArg("adminpw"))   cfg_adminpw   = server.arg("adminpw");

    if (server.hasArg("ap_pw"))     cfg_ap_pw     = server.arg("ap_pw");

    // NTP / Time
    if (server.hasArg("ntp1"))      cfg_ntp1      = server.arg("ntp1");
    if (server.hasArg("ntp2"))      cfg_ntp2      = server.arg("ntp2");
    if (server.hasArg("timezone"))  cfg_timezone  = server.arg("timezone").toInt();
    if (server.hasArg("dst"))       cfg_dst       = server.arg("dst").toInt();

    // DNS
    if (server.hasArg("dns_mode"))  cfg_dns_mode  = server.arg("dns_mode");
    if (server.hasArg("dns1"))      cfg_dns1      = server.arg("dns1");
    if (server.hasArg("dns2"))      cfg_dns2      = server.arg("dns2");

    //turbo mode für cpu
    if (server.hasArg("turbo")) {
        cfg_turbo = (server.arg("turbo") == "1");
    }
    prefs.putBool("turbo", cfg_turbo);

    if (cfg_ap_pw.length() < 8) {
        cfg_ap_pw = "12345678";
    }

    prefs.begin("config", false);
    prefs.putString("hostname",  cfg_hostname);
    prefs.putString("ssid",      cfg_ssid);
    prefs.putString("wifipw",    cfg_wifipw);
    prefs.putString("adminuser", cfg_adminuser);
    prefs.putString("adminpw",   cfg_adminpw);
    prefs.putString("ap_ssid",   cfg_ap_ssid);
    prefs.putString("ap_pw",     cfg_ap_pw);

    prefs.putString("ntp1",      cfg_ntp1);
    prefs.putString("ntp2",      cfg_ntp2);
    prefs.putLong("timezone",    cfg_timezone);
    prefs.putLong("dst",         cfg_dst);

    prefs.putString("dns_mode",  cfg_dns_mode);
    prefs.putString("dns1",      cfg_dns1);
    prefs.putString("dns2",      cfg_dns2);

    prefs.end();

    server.send(200, "text/plain", "Gespeichert. Neustart in 2 Sekunden...");
    delay(2000);
    saveTimeState();
    ESP.restart();
}

// ---------- WebSocket ----------
void notifyClients() {
    wifiSending = true;

    String msg = "Mode: " + String(led_mode) + " (" + led_mode_string[led_mode] + ")";
    msg += "\nUptime: " + String(millis()) + " ms";
    msg += "\nCPU Load: " + String(cpuLoad, 1) + " %";
    msg += "\nEstimated Current: " + String(estimateCurrent(), 1) + " mA";
    msg += "\nTime: " + getTimeString();

    webSocket.broadcastTXT(msg);

    wifiSending = false;
}

void webSocketEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t length) {
    if (type == WStype_TEXT) {
        String msg = String((char*)payload).substring(0, length);
        Serial.print("[WS] RX: ");
        Serial.println(msg);

        // MODE
        if (msg.startsWith("MODE:")) {
            int m = msg.substring(5).toInt();
            if (m >= 0 && m <= 11) {
                led_mode = m;
                Serial.printf("[LED] Mode geändert → %d (%s)\n", led_mode, led_mode_string[led_mode].c_str());
                notifyClients();
            }
        }

        // BRIGHTNESS
        else if (msg.startsWith("BRIGHT:")) {
            uint8_t b = msg.substring(7).toInt();
            FastLED.setBrightness(b);
            Serial.printf("[LED] Brightness → %d\n", b);
        }

        // COLOR PICKER
        else if (msg.startsWith("COLOR:")) {
            String hex = msg.substring(6);
            hex.trim();
            if (hex.startsWith("#")) hex = hex.substring(1);

            if (hex.length() == 6) {
                long rgb = strtol(hex.c_str(), NULL, 16);
                uint8_t r = (rgb >> 16) & 0xFF;
                uint8_t g = (rgb >> 8)  & 0xFF;
                uint8_t b =  rgb        & 0xFF;

                Serial.printf("[LED] Color Picker → R:%d G:%d B:%d\n", r, g, b);

                led_mode = 11;
                fadeToColor(CRGB(r, g, b));
                notifyClients();
            } else {
                Serial.println("[LED] Ungültiger COLOR‑String");
            }
        }
    }
}

// ---------- Config laden ----------
void loadConfig() {
    prefs.begin("config", true);

    cfg_turbo = prefs.getBool("turbo", true);
    cfg_ssid      = prefs.getString("ssid",      cfg_ssid);
    cfg_wifipw    = prefs.getString("wifipw",    cfg_wifipw);
    cfg_adminuser = prefs.getString("adminuser", cfg_adminuser);
    cfg_adminpw   = prefs.getString("adminpw",   cfg_adminpw);
    cfg_ap_ssid   = prefs.getString("ap_ssid",   cfg_ap_ssid);
    cfg_ap_pw     = prefs.getString("ap_pw",     cfg_ap_pw);

    cfg_ntp1      = prefs.getString("ntp1",      cfg_ntp1);
    cfg_ntp2      = prefs.getString("ntp2",      cfg_ntp2);
    cfg_timezone  = prefs.getLong("timezone",    cfg_timezone);
    cfg_dst       = prefs.getLong("dst",         cfg_dst);

    cfg_hostname  = prefs.getString("hostname",  cfg_hostname);
    cfg_dns_mode  = prefs.getString("dns_mode",  cfg_dns_mode);
    cfg_dns1      = prefs.getString("dns1",      cfg_dns1);
    cfg_dns2      = prefs.getString("dns2",      cfg_dns2);

    prefs.end();

    if (cfg_ap_pw.length() < 8) {
        cfg_ap_pw = "12345678";
    }
}

void handleLedModes() {
    switch (led_mode) {

        case 0: // Rainbow
            fadeToColor(CHSV(rainbow_hue++, 255, 255));
            break;

        case 1: { // Random Pulse
            unsigned long now = millis();
            float t = (float)(now - pulse_start) / pulse_duration;

            if (t >= 1.0f) {
                pulse_start   = now;
                pulse_duration = random(1000, 10000);
                pulse_curve    = random(0, 6);
                pulse_hue      = random8();
                t = 0.0f;
            }

            float v = pulseCurve(t, pulse_curve);
            uint8_t brightness = (uint8_t)(v * 255.0f);

            fadeToColor(CHSV(pulse_hue, 255, brightness));
            break;
        }

        case 2: fadeToColor(CRGB::Red); break;
        case 3: fadeToColor(CRGB::Green); break;
        case 4: fadeToColor(CRGB::Blue); break;

        case 5: // Off
            targetColor  = CRGB::Black;
            currentColor = CRGB::Black;
            leds[0] = CRGB::Black;
            FastLED.show();
            return; // Wichtig: FadeEngine überspringen

        case 6: fadeToColor(CRGB::White); break;
        case 7: fadeToColor(CRGB(255,180,100)); break;
        case 8: fadeToColor(CRGB(2,2,10)); break;

        case 9: fadeToColor(CHSV(random8(), 255, 255)); break;

        case 10: { // Candle
            uint8_t flicker = random(180, 255);
            fadeToColor(CRGB(flicker, (uint8_t)(flicker * 0.7), 10));
            break;
        }

        case 11: // Color Picker Mode
            break;

        default:
            fadeToColor(CRGB::Black);
            break;
    }

    // FadeEngine
    currentColor.r += (targetColor.r - currentColor.r) / fadeSpeed;
    currentColor.g += (targetColor.g - currentColor.g) / fadeSpeed;
    currentColor.b += (targetColor.b - currentColor.b) / fadeSpeed;

    leds[0] = currentColor;
    FastLED.show();
}


void handleFirmwareUpload() {
    HTTPUpload& upload = server.upload();

    if (upload.status == UPLOAD_FILE_START) {
        Serial.printf("[FW] Upload Start: %s\n", upload.filename.c_str());
        if (!Update.begin()) { // Größe automatisch
            Update.printError(Serial);
        }
    } 
    else if (upload.status == UPLOAD_FILE_WRITE) {
        if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            Update.printError(Serial);
        }
    } 
    else if (upload.status == UPLOAD_FILE_END) {
        if (Update.end(true)) { // true = reboot
            Serial.printf("[FW] Upload Success: %u bytes\n", upload.totalSize);
        } else {
            Update.printError(Serial);
        }
    }
}


// ---------- Setup ----------
void setup() {
    randomSeed(esp_random());

    Serial.begin(115200);

    restoreTimeEstimate();

    pinMode(PIN_BUTTON, INPUT_PULLUP);
    FastLED.addLeds<WS2812B, LED_PIN, GRB>(leds, NUM_LEDS);
    FastLED.setBrightness(80);
    leds[0] = CRGB::Black;
    FastLED.show();

    loadConfig();

    // CPU Mode
    if (cfg_turbo) setCpuFrequencyMhz(160);
    else setCpuFrequencyMhz(80);

    WiFi.setSleep(true);

    if (cfg_hostname.length() == 0) {
        cfg_hostname = getDefaultHostname();
    }

    WiFi.mode(WIFI_AP_STA);

    WiFi.setHostname(cfg_hostname.c_str());
    WiFi.softAPsetHostname(cfg_hostname.c_str());

    cfg_ap_ssid = cfg_hostname;

    // AP immer starten (wird später evtl. deaktiviert)
    WiFi.softAP(cfg_ap_ssid.c_str(), cfg_ap_pw.c_str());
    dnsServer.start(53, "*", WiFi.softAPIP());

    // STA verbinden
    WiFi.begin(cfg_ssid.c_str(), cfg_wifipw.c_str());

    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 8000) {
        delay(100);
    }

    applyDNSConfig();

    if (WiFi.status() == WL_CONNECTED) {
        staConnected = true;
        WiFi.softAPdisconnect(true);
        Serial.println("[WiFi] STA verbunden – AP deaktiviert.");
    } else {
        staConnected = false;
        Serial.println("[WiFi] STA nicht verbunden – AP bleibt aktiv.");
    }

    configTime(cfg_timezone, cfg_dst, cfg_ntp1.c_str(), cfg_ntp2.c_str());

    struct tm ti;
    for (int i = 0; i < 20; i++) {
        if (getLocalTime(&ti)) break;
        delay(200);
    }

    server.on("/", handleRoot);
    server.on("/admin", handleAdmin);
    server.on("/admin/save", HTTP_POST, handleAdminSave);
    server.on("/update", HTTP_POST, [](){ server.send(200); }, handleFirmwareUpload);
    server.begin();

    webSocket.begin();
    webSocket.onEvent(webSocketEvent);

    ArduinoOTA.begin();

    Serial.println("[SYSTEM] Setup abgeschlossen.");
}


void handleButton() {
    if (!digitalRead(PIN_BUTTON)) {
        delay(5);
        if (!digitalRead(PIN_BUTTON)) {

            // Modus weiterschalten
            led_mode++;
            if (led_mode > 11) led_mode = 0;

            // Sofortige LED-Reaktion (ohne Fade-Verzögerung)
            switch (led_mode) {
                case 0:  currentColor = CHSV(rainbow_hue, 255, 255); break;
                case 1:  currentColor = CHSV(random8(), 255, 255); break;
                case 2:  currentColor = CRGB::Red; break;
                case 3:  currentColor = CRGB::Green; break;
                case 4:  currentColor = CRGB::Blue; break;
                case 5:  currentColor = CRGB::Black; break;
                case 6:  currentColor = CRGB::White; break;
                case 7:  currentColor = CRGB(255,180,100); break;
                case 8:  currentColor = CRGB(2,2,10); break;
                case 9:  currentColor = CHSV(random8(),255,255); break;
                case 10: currentColor = CRGB(255,200,20); break;
                case 11: break; // Color Picker Mode
            }

            targetColor = currentColor;
            leds[0] = currentColor;
            FastLED.show();

            // Button loslassen
            while (!digitalRead(PIN_BUTTON));

            Serial.printf("[BUTTON] Mode → %d (%s)\n", led_mode, led_mode_string[led_mode].c_str());
            notifyClients();
        }
    }
}


// --- LED-Modi ---
void loop() {
    // AP-Auto-Off + STA-Reconnect
    checkWiFiState();

    dnsServer.processNextRequest();

    unsigned long loopStart = micros();

    handleLedModes();
    handleButton();

    server.handleClient();
    webSocket.loop();
    // --- Pseudo-Assembler Monitor alle 1.5 Sekunden ---
    if (millis() - lastAsmBroadcast > 1500) {
        lastAsmBroadcast = millis();
        webSocket.broadcastTXT("ASMHEADER:" + randomAsmHeader());
        webSocket.broadcastTXT("ASM:\n" + generateAsmBlock());
    }

    ArduinoOTA.handle();

    unsigned long loopEnd = micros();
    float used = min((float)(loopEnd - loopStart), 10000.0f);
    cpuLoad = (used / 10000.0f) * 100.0f;

    if (millis() - lastInfo > 5000) {
        lastInfo = millis();

        struct tm timeinfo;
        bool ok = getLocalTime(&timeinfo);

        Serial.println("---- SYSTEM INFO ----");
        Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());
        Serial.print("STA IP: "); Serial.println(WiFi.localIP());
        Serial.print("Hostname: "); Serial.println(cfg_hostname);
        Serial.print("Free Heap: "); Serial.println(ESP.getFreeHeap());
        Serial.print("CPU Load: "); Serial.print(cpuLoad, 1); Serial.println(" %");
        Serial.print("Estimated Current: "); Serial.print(estimateCurrent(), 1); Serial.println(" mA");

        if (ok) {
            char buf[64];
            strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &timeinfo);
            Serial.print("Local Time: "); Serial.println(buf);
        } else {
            Serial.println("Local Time: NTP nicht synchronisiert (Fallback aktiv)");
        }

        Serial.println("----------------------");
    }

    static unsigned long lastSave = 0;
    if (millis() - lastSave > 600000) {
        lastSave = millis();
        saveTimeState();
    }
}