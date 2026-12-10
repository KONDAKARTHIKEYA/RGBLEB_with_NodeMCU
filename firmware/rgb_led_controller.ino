#define FASTLED_INTERRUPT_RETRY_COUNT 4   // FastLED re-sends a frame if Wi-Fi interrupts it

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <WiFiUdp.h>
#include <ArduinoOTA.h>
#include <FastLED.h>

// ================= LED CONFIGURATION =================
#define LED_PIN       5       // NodeMCU D1 = GPIO5
#define BUTTON_PIN    4       // NodeMCU D2 = GPIO4
#define NUM_LEDS      50
#define LED_TYPE      WS2811
#define COLOR_ORDER   RGB

CRGB leds[NUM_LEDS];
uint8_t brightness = 100;

// ================= WIFI =================
// Access point (always on, website at 192.168.4.1)
const char* apSSID = "RGB-LED-CONTROLLER";
const char* apPassword = "RGBcontrol123";

// Optional hotspot so the laptop keeps internet while syncing.
// Leave as is, or set homeSSID to "" to use the access point only.
const char* homeSSID = "YOUR_HOTSPOT_SSID";
const char* homePassword = "YOUR_HOTSPOT_PASSWORD";


ESP8266WebServer server(80);
WiFiUDP udp;
const unsigned int UDP_PORT = 4210;

// ================= MODES =================
#define MODE_OFF       0
#define MODE_FILL      1    // smooth fill: whole strip glides through all colours
#define MODE_RED       2
#define MODE_GREEN     3
#define MODE_BLUE      4
#define MODE_PURPLE    5
#define MODE_RUNNING   6
#define MODE_RAINBOW   7    // seamless rainbow rolling round the ring
#define MODE_DJ        8
#define MODE_TRAIN     9
#define MODE_CRAZY     10
#define MODE_SMOOTH    11   // slow seamless rainbow
#define MODE_CUSTOM    12   // colour from the wheel

uint8_t currentMode = MODE_RAINBOW;      // default on power-up
CRGB customColor = CRGB::White;

// Screen sync is an overlay switched on/off by the user only
bool screenSync = false;

bool needsRender = true;
bool otaBusy = false;

uint8_t hue = 0;
uint8_t runningPosition = 0;

unsigned long lastAnimation = 0;
unsigned long lastWifiCheck = 0;

// ================= BUTTON =================
bool lastButtonState = HIGH;
bool buttonState = HIGH;
unsigned long lastButtonTime = 0;
const unsigned long longPressTime = 800;   // hold = Basic <-> Screen Sync
unsigned long pressStart = 0;
bool longFired = false;

// ================= SCREEN SYNC (smooth, ~60 Hz) =================
const unsigned long UDP_TIMEOUT = 1500;    // ms without packets = no stream
const unsigned long SYNC_FRAME_MS = 16;
const float SYNC_TAU = 0.035f;             // seconds. Lower = faster, higher = smoother

float syncTarget[4]  = {0, 0, 0, 255};     // r, g, b, brightness from laptop
float syncCurrent[4] = {0, 0, 0, 255};
bool syncHaveFrame = false;
bool syncShownValid = false;
bool blinkState = false;
CRGB lastSyncShown = CRGB::Black;
unsigned long lastSyncFrame = 0;
unsigned long lastUdpPacket = 0;

// ================= WEB PAGE =================
const char webpage[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>RGB LED Controller</title>
<style>
body {
  background:#000; color:#fff; font-family:Arial,sans-serif;
  text-align:center; margin:0; padding:15px;
}
h2 { color:#00ffcc; }
button {
  background:#151515; color:white; border:1px solid #00ffcc;
  padding:12px; margin:5px; border-radius:8px; font-size:15px;
}
button:active { background:#00ffcc; color:#000; }
input[type=range] { width:90%; accent-color:#00ffcc; }
#colorWheel {
  width:260px; height:260px; max-width:90vw;
  touch-action:none; cursor:crosshair;
}
.label { margin-top:15px; color:#00ffcc; }
.status { color:#aaa; font-size:13px; margin-top:12px; }
.panel {
  background:#111; border:1px solid #222; border-radius:14px;
  padding:12px 16px; margin:10px auto; max-width:360px;
}
.row { display:flex; align-items:center; justify-content:space-between; }
.note { color:#aaa; font-size:13px; margin-top:6px; text-align:left; }
.now { margin:10px auto 0; font-size:15px; color:#fff; display:flex; align-items:center; justify-content:center; gap:8px; }
.dot { width:16px; height:16px; border-radius:50%; border:1px solid #666; display:inline-block; background:#444; }
.switch { position:relative; display:inline-block; width:58px; height:32px; }
.switch input { opacity:0; width:0; height:0; }
.slider { position:absolute; inset:0; background:#333; border-radius:32px; transition:.25s; cursor:pointer; }
.slider:before { content:""; position:absolute; height:24px; width:24px; left:4px; top:4px; background:#fff; border-radius:50%; transition:.25s; }
.switch input:checked + .slider { background:#00b894; }
.switch input:checked + .slider:before { transform:translateX(26px); }
</style>
</head>
<body>
<h2>RGB LED CONTROLLER</h2>

<div class="panel">
  <div class="row">
    <b>SCREEN SWITCH</b>
    <label class="switch">
      <input type="checkbox" id="sync" onchange="toggleSync(this.checked)">
      <span class="slider"></span>
    </label>
  </div>
  <div class="note" id="syncNote">Off: normal controls</div>
</div>

<canvas id="colorWheel" width="260" height="260"></canvas>
<div class="now"><span class="dot" id="nowDot"></span><span id="nowText">Now: ...</span></div>

<div class="label">Brightness</div>
<input id="brightness" type="range" min="0" max="255" value="100">
<div id="brightnessValue">100 / 255</div>

<div>
  <button onclick="sendColor(0,0,0)">OFF</button>
  <button onclick="sendColor(255,0,0)">RED</button>
  <button onclick="sendColor(0,255,0)">GREEN</button>
  <button onclick="sendColor(0,0,255)">BLUE</button>
  <button onclick="sendColor(255,255,255)">WHITE</button>
</div>

<div class="label">Lighting Modes</div>
<div>
  <button onclick="setMode(1)">Smooth Fill</button>
  <button onclick="setMode(2)">Red</button>
  <button onclick="setMode(3)">Green</button>
  <button onclick="setMode(4)">Blue</button>
  <button onclick="setMode(5)">Purple</button>
  <button onclick="setMode(6)">Running</button>
  <button onclick="setMode(7)">Rainbow</button>
  <button onclick="setMode(8)">DJ Lights</button>
  <button onclick="setMode(9)">Train Blink</button>
  <button onclick="setMode(10)">Crazy Eyes</button>
  <button onclick="setMode(11)">Smooth Rainbow</button>
</div>

<div class="status" id="status">Connecting...</div>
<div class="status">Button D2: tap = next mode, hold = screen sync on/off</div>

<script>
const ESP = "";

const canvas = document.getElementById("colorWheel");
const ctx = canvas.getContext("2d");
const size = canvas.width;
const center = size / 2;
const radius = size / 2;

function hsvToRgb(h, s, v) {
  const i = Math.floor(h * 6);
  const f = h * 6 - i;
  const p = v * (1 - s);
  const q = v * (1 - f * s);
  const t = v * (1 - (1 - f) * s);
  let r, g, b;

  switch (i % 6) {
    case 0: r=v; g=t; b=p; break;
    case 1: r=q; g=v; b=p; break;
    case 2: r=p; g=v; b=t; break;
    case 3: r=p; g=q; b=v; break;
    case 4: r=t; g=p; b=v; break;
    case 5: r=v; g=p; b=q; break;
  }
  return {
    r: Math.round(r * 255),
    g: Math.round(g * 255),
    b: Math.round(b * 255)
  };
}

function drawWheel() {
  const image = ctx.createImageData(size, size);

  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      const dx = x - center;
      const dy = y - center;
      const distance = Math.sqrt(dx * dx + dy * dy);

      if (distance <= radius) {
        const angle = Math.atan2(dy, dx);
        const hue = (angle + Math.PI) / (2 * Math.PI);
        const saturation = distance / radius;
        const rgb = hsvToRgb(hue, saturation, 1);
        const index = (y * size + x) * 4;

        image.data[index] = rgb.r;
        image.data[index + 1] = rgb.g;
        image.data[index + 2] = rgb.b;
        image.data[index + 3] = 255;
      }
    }
  }
  ctx.putImageData(image, 0, 0);
}
drawWheel();

const statusEl = document.getElementById("status");

async function sendCommand(path) {
  try {
    const response = await fetch(ESP + path, {method:"GET"});
    if (!response.ok) throw new Error("HTTP " + response.status);
    statusEl.textContent = "Connected \u2022 Command sent successfully";
    return true;
  } catch (error) {
    statusEl.textContent = "Cannot reach ESP8266. Connect to its Wi-Fi: RGB-LED-CONTROLLER";
    return false;
  }
}

function later() { setTimeout(refresh, 300); }

function sendColor(r, g, b) {
  sendCommand(`/color?r=${r}&g=${g}&b=${b}`).then(later);
}

function setMode(m) {
  sendCommand(`/mode?m=${m}`).then(later);
}

function toggleSync(on) {
  sendCommand(`/sync?on=${on ? 1 : 0}`).then(later);
}

/* brightness (throttled so the ESP is not flooded) */
const brightness = document.getElementById("brightness");
let brightTimer = null, brightDragging = false;
brightness.addEventListener("input", () => {
  brightDragging = true;
  document.getElementById("brightnessValue").textContent =
    brightness.value + " / 255";
  clearTimeout(brightTimer);
  brightTimer = setTimeout(() => {
    sendCommand(`/brightness?b=${brightness.value}`);
  }, 40);
});
brightness.addEventListener("change", () => { brightDragging = false; });

/* colour wheel: tap or drag */
let wheelDown = false, wheelTimer = null, wheelLast = 0;

function selectWheelColor(event) {
  const rect = canvas.getBoundingClientRect();
  const x = (event.clientX - rect.left) * canvas.width / rect.width;
  const y = (event.clientY - rect.top) * canvas.height / rect.height;
  const dx = x - center;
  const dy = y - center;
  const distance = Math.sqrt(dx * dx + dy * dy);

  if (distance > radius) return;

  const angle = Math.atan2(dy, dx);
  const hue = (angle + Math.PI) / (2 * Math.PI);
  const saturation = distance / radius;
  const rgb = hsvToRgb(hue, saturation, 1);

  clearTimeout(wheelTimer);
  const wait = Math.max(0, 70 - (Date.now() - wheelLast));
  wheelTimer = setTimeout(() => {
    wheelLast = Date.now();
    sendCommand(`/color?r=${rgb.r}&g=${rgb.g}&b=${rgb.b}`);
  }, wait);
}

canvas.addEventListener("pointerdown", e => {
  wheelDown = true;
  canvas.setPointerCapture(e.pointerId);
  selectWheelColor(e);
});
canvas.addEventListener("pointermove", e => { if (wheelDown) selectWheelColor(e); });
canvas.addEventListener("pointerup", () => { wheelDown = false; later(); });
canvas.addEventListener("pointercancel", () => { wheelDown = false; });

/* "now running" line under the wheel */
const NAMES = ["Off","Smooth Fill","Red","Green","Blue","Purple","Running","Rainbow","DJ Lights","Train Blink","Crazy Eyes","Smooth Rainbow","Custom colour"];
const RAINBOW = "linear-gradient(90deg,#f00,#ff0,#0f0,#0ff,#00f,#f0f)";
const SWATCH = {
  0:"#000", 1:RAINBOW, 2:"#f00", 3:"#0f0", 4:"#00f", 5:"#800080",
  6:"linear-gradient(90deg,#f00,#0f0,#00f)", 7:RAINBOW, 8:RAINBOW,
  9:"#0f0", 10:"linear-gradient(90deg,#00f,#0f0)", 11:RAINBOW
};
function showNow(s) {
  let name, bg;
  if (s.sync) {
    name = s.streaming ? "Screen sync (following laptop)" : "Screen sync (waiting for laptop)";
    bg = s.rgb || "#00f";
  } else {
    name = NAMES[s.mode] || "Unknown";
    if (s.mode === 12 && s.rgb) { name += " " + s.rgb; bg = s.rgb; }
    else bg = SWATCH[s.mode] || "#444";
  }
  document.getElementById("nowDot").style.background = bg;
  document.getElementById("nowText").textContent = "Now: " + name;
}

/* status + screen switch state */
let firstStatus = true;
async function refresh() {
  try {
    const response = await fetch(ESP + "/status");
    if (!response.ok) throw new Error("HTTP " + response.status);
    const s = await response.json();
    document.getElementById("sync").checked = s.sync;
    showNow(s);
    document.getElementById("syncNote").textContent = !s.sync
      ? "Off: normal controls"
      : (s.streaming ? "On: following laptop screen" : "On: waiting for laptop (run screen_sync.py)");
    if (firstStatus || !brightDragging) {
      brightness.value = s.brightness;
      document.getElementById("brightnessValue").textContent = s.brightness + " / 255";
    }
    firstStatus = false;
    if (statusEl.textContent.startsWith("Cannot") || statusEl.textContent === "Connecting...") {
      statusEl.textContent = "Connected \u2022 IP " + s.ip;
    }
  } catch (error) {
    statusEl.textContent = "Cannot reach ESP8266. Connect to its Wi-Fi: RGB-LED-CONTROLLER";
  }
}
refresh();
setInterval(refresh, 3000);
</script>
</body>
</html>
)rawliteral";

// ================= HELPERS =================
void applyMode(uint8_t m) {
  currentMode = m;
  needsRender = true;
  lastAnimation = 0;
  runningPosition = 0;
}

void setScreenSync(bool on) {
  if (screenSync == on) return;
  screenSync = on;

  lastUdpPacket = 0;
  blinkState = false;
  lastAnimation = 0;
  syncHaveFrame = false;
  syncShownValid = false;

  if (on) {
    FastLED.setBrightness(255);          // brightness is applied smoothly in software
    FastLED.clear();
    FastLED.show();
    lastSyncFrame = millis();
  } else {
    FastLED.setBrightness(brightness);   // back to the slider brightness
    needsRender = true;
    lastAnimation = 0;
    FastLED.clear();
    FastLED.show();
  }
}

// Any normal control (website or button) leaves screen sync
void basicTakeover() {
  setScreenSync(false);
}

// ================= WEB HANDLERS =================
void handleRoot() {
  server.send_P(200, "text/html", webpage);
}

void handleStatus() {
  String ip = WiFi.softAPIP().toString();
  if (WiFi.status() == WL_CONNECTED) ip += " / " + WiFi.localIP().toString();
  bool streaming = (lastUdpPacket > 0) && (millis() - lastUdpPacket < UDP_TIMEOUT);
  // colour shown under the wheel: custom colour, or the live laptop colour in sync
  CRGB shown = CRGB::Black;
  bool hasColor = false;
  if (screenSync) {
    if (streaming && syncShownValid) { shown = lastSyncShown; hasColor = true; }
  } else if (currentMode == MODE_CUSTOM) {
    shown = customColor;
    hasColor = true;
  }
  char hex[8] = "";
  if (hasColor) snprintf(hex, sizeof(hex), "#%02X%02X%02X", shown.r, shown.g, shown.b);

  String json = "{\"ip\":\"" + ip + "\",\"sync\":" + String(screenSync ? "true" : "false") +
                ",\"streaming\":" + String(streaming ? "true" : "false") +
                ",\"mode\":" + String(currentMode) +
                ",\"rgb\":\"" + String(hex) + "\"" +
                ",\"brightness\":" + String(brightness) + "}";
  server.send(200, "application/json", json);
}

void handleSync() {
  bool on;
  if (server.hasArg("on")) on = server.arg("on").toInt() != 0;
  else on = !screenSync;
  setScreenSync(on);
  server.send(200, "text/plain", screenSync ? "SYNC_ON" : "SYNC_OFF");
}

void handleColor() {
  if (!server.hasArg("r") || !server.hasArg("g") || !server.hasArg("b")) {
    server.send(400, "text/plain", "Missing RGB values");
    return;
  }

  int r = constrain(server.arg("r").toInt(), 0, 255);
  int g = constrain(server.arg("g").toInt(), 0, 255);
  int b = constrain(server.arg("b").toInt(), 0, 255);

  basicTakeover();

  if (r == 0 && g == 0 && b == 0) {
    applyMode(MODE_OFF);
  } else {
    customColor = CRGB(r, g, b);
    applyMode(MODE_CUSTOM);
  }

  server.send(200, "text/plain", "OK");
}

void handleMode() {
  if (!server.hasArg("m")) {
    server.send(400, "text/plain", "Missing mode");
    return;
  }

  int m = constrain(server.arg("m").toInt(), 0, MODE_SMOOTH);
  basicTakeover();
  applyMode(m);

  server.send(200, "text/plain", "OK");
}

void handleBrightness() {
  String raw = server.hasArg("b") ? server.arg("b") : server.arg("v");
  if (raw.length() == 0) {
    server.send(400, "text/plain", "Missing brightness");
    return;
  }

  brightness = constrain(raw.toInt(), 0, 255);
  if (!screenSync) {                     // during sync the laptop drives brightness
    FastLED.setBrightness(brightness);
    needsRender = true;
  }

  server.send(200, "text/plain", "OK");
}

// ================= UDP =================
// Discovery answers in any mode. Colours are used only while Screen Switch is on.
// Reads ALL queued packets and keeps the newest one.
void checkUDP() {
  for (int n = 0; n < 24 && udp.parsePacket() > 0; n++) {
    uint8_t packet[16];
    int len = udp.read(packet, sizeof(packet));

    if (len >= 8 && memcmp(packet, "DISCOVER", 8) == 0) {
      udp.beginPacket(udp.remoteIP(), udp.remotePort());
      udp.write((const uint8_t*)"RGB_OK", 6);
      udp.endPacket();
      continue;
    }

    if (screenSync && len >= 3) {
      syncTarget[0] = packet[0];
      syncTarget[1] = packet[1];
      syncTarget[2] = packet[2];
      syncTarget[3] = (len >= 4) ? packet[3] : 255;
      lastUdpPacket = millis();

      if (!syncHaveFrame) {              // first frame: jump straight to it
        for (int i = 0; i < 4; i++) syncCurrent[i] = syncTarget[i];
        syncHaveFrame = true;
        syncShownValid = false;
      }
    }
  }
}

// ================= PHYSICAL BUTTON =================
// tap  = next mode (also leaves screen sync)
// hold = Basic <-> Screen Sync
void checkButton() {
  bool reading = digitalRead(BUTTON_PIN);

  if (reading != lastButtonState) {
    lastButtonTime = millis();
  }

  if ((millis() - lastButtonTime) > 40 && reading != buttonState) {
    buttonState = reading;

    if (buttonState == LOW) {
      pressStart = millis();
      longFired = false;
    } else if (!longFired) {
      basicTakeover();
      uint8_t next = currentMode + 1;
      if (next > MODE_SMOOTH) next = MODE_FILL;
      applyMode(next);
    }
  }

  if (buttonState == LOW && !longFired && millis() - pressStart >= longPressTime) {
    longFired = true;
    setScreenSync(!screenSync);
  }

  lastButtonState = reading;
}

// ================= SCREEN SYNC OUTPUT =================
// Fixed ~60 Hz, exponential smoothing toward the newest laptop colour.
// show() is only called when the output actually changed.
void updateScreenSync() {
  unsigned long now = millis();
  bool streaming = (lastUdpPacket > 0) && (now - lastUdpPacket < UDP_TIMEOUT);

  if (!streaming) {
    syncHaveFrame = false;               // waiting for laptop: blue blink
    syncShownValid = false;
    if (now - lastAnimation >= 450) {
      lastAnimation = now;
      blinkState = !blinkState;
      fill_solid(leds, NUM_LEDS, blinkState ? CRGB(0, 0, brightness) : CRGB::Black);
      FastLED.show();
    }
    return;
  }

  unsigned long dtMs = now - lastSyncFrame;
  if (dtMs < SYNC_FRAME_MS) return;
  lastSyncFrame = now;
  if (dtMs > 100) dtMs = 100;

  float alpha = 1.0f - expf(-(dtMs / 1000.0f) / SYNC_TAU);
  for (int i = 0; i < 4; i++) {
    syncCurrent[i] += (syncTarget[i] - syncCurrent[i]) * alpha;
  }

  float scale = syncCurrent[3] / 255.0f;
  CRGB out((uint8_t)(syncCurrent[0] * scale + 0.5f),
           (uint8_t)(syncCurrent[1] * scale + 0.5f),
           (uint8_t)(syncCurrent[2] * scale + 0.5f));

  if (!syncShownValid || out != lastSyncShown) {
    fill_solid(leds, NUM_LEDS, out);
    FastLED.show();
    lastSyncShown = out;
    syncShownValid = true;
  }
}

// ================= LIGHTING MODES =================
// Static colours are drawn in a short burst (4 times, 80 ms apart) after a change.
// A single show() right after a web request can be cut short by Wi-Fi activity,
// which left only the first LED updated. Repeating it guarantees every LED gets it.
uint8_t staticShowsLeft = 0;
unsigned long staticNextShow = 0;

void showStatic(CRGB color) {
  unsigned long now = millis();

  if (needsRender) {                     // a change was just requested
    needsRender = false;
    staticShowsLeft = 4;
    staticNextShow = now + 40;           // let the HTTP reply finish first
  }

  if (staticShowsLeft > 0 && (long)(now - staticNextShow) >= 0) {
    fill_solid(leds, NUM_LEDS, color);
    FastLED.show();
    staticShowsLeft--;
    staticNextShow = now + 80;
  }
}

void rainbowRing() {
  // One full hue cycle across all LEDs: the ring has no seam, 'hue' rolls it round
  for (int i = 0; i < NUM_LEDS; i++) {
    leds[i] = CHSV((uint8_t)(hue + (i * 256) / NUM_LEDS), 255, 255);
  }
  hue++;
  FastLED.show();
}

void runMode() {
  unsigned long now = millis();

  switch (currentMode) {
    case MODE_OFF:
      showStatic(CRGB::Black);
      break;

    case MODE_FILL:
      if (now - lastAnimation >= 45) {
        lastAnimation = now;
        fill_solid(leds, NUM_LEDS, CHSV(hue++, 255, 255));
        FastLED.show();
      }
      break;

    case MODE_RED:
      showStatic(CRGB::Red);
      break;

    case MODE_GREEN:
      showStatic(CRGB::Green);
      break;

    case MODE_BLUE:
      showStatic(CRGB::Blue);
      break;

    case MODE_PURPLE:
      showStatic(CRGB::Purple);
      break;

    case MODE_RUNNING:
      if (now - lastAnimation > 80) {
        lastAnimation = now;
        fill_solid(leds, NUM_LEDS, CRGB::Black);
        leds[runningPosition] = CRGB::Red;
        leds[(runningPosition + 1) % NUM_LEDS] = CRGB::Green;
        leds[(runningPosition + 2) % NUM_LEDS] = CRGB::Blue;
        runningPosition = (runningPosition + 1) % NUM_LEDS;
        FastLED.show();
      }
      break;

    case MODE_RAINBOW:
      if (now - lastAnimation > 30) {
        lastAnimation = now;
        rainbowRing();
      }
      break;

    case MODE_DJ:
      if (now - lastAnimation > 100) {
        lastAnimation = now;
        for (int i = 0; i < NUM_LEDS; i++) {
          leds[i] = CHSV(random8(), 255, random8(100, 255));
        }
        FastLED.show();
      }
      break;

    case MODE_TRAIN:
      if (now - lastAnimation > 150) {
        lastAnimation = now;
        fill_solid(leds, NUM_LEDS, CRGB::Black);
        for (int i = 0; i < NUM_LEDS; i += 5) {
          leds[(i + runningPosition) % NUM_LEDS] = CRGB::Green;
        }
        runningPosition = (runningPosition + 1) % 5;
        FastLED.show();
      }
      break;

    case MODE_CRAZY:
      if (now - lastAnimation > 100) {
        lastAnimation = now;
        fill_solid(leds, NUM_LEDS, CRGB::Black);
        int eye1 = random(NUM_LEDS);
        int eye2 = random(NUM_LEDS);
        leds[eye1] = CRGB::Blue;
        leds[eye2] = CRGB::Green;
        FastLED.show();
      }
      break;

    case MODE_SMOOTH:
      if (now - lastAnimation > 60) {
        lastAnimation = now;
        rainbowRing();
      }
      break;

    case MODE_CUSTOM:
      showStatic(customColor);
      break;
  }
}

// ================= SETUP =================
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  FastLED.addLeds<LED_TYPE, LED_PIN, COLOR_ORDER>(leds, NUM_LEDS);
  FastLED.setDither(DISABLE_DITHER);     // no temporal dithering flicker
  FastLED.setBrightness(brightness);
  FastLED.clear(true);
  randomSeed(ESP.getChipId());

  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);    // lower latency, no packet bursts
  WiFi.softAP(apSSID, apPassword, 1, false, 4);

  if (strlen(homeSSID) > 0) {
    Serial.println();
    Serial.print("Connecting to Hotspot: ");
    Serial.println(homeSSID);
    WiFi.begin(homeSSID, homePassword);

    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 12000) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.print("Hotspot IP: ");
      Serial.println(WiFi.localIP());
      MDNS.begin("rgbled");
    }
  }

  // OTA configuration (first flash must be USB)
  ArduinoOTA.setHostname("RGB-LED-CONTROLLER");
  ArduinoOTA.setPassword(apPassword);

  ArduinoOTA.onStart([]() {
    otaBusy = true;                      // stop all LED work so the upload isn't interrupted
    FastLED.clear(true);
    Serial.println("OTA update started");
  });
  ArduinoOTA.onEnd([]() {
    otaBusy = false;
    Serial.println("\nOTA update finished");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    otaBusy = false;
    Serial.printf("OTA error[%u]\n", error);
  });

  ArduinoOTA.begin();

  Serial.println();
  Serial.println("RGB LED Controller Started");
  Serial.print("Wi-Fi AP: ");
  Serial.println(apSSID);
  Serial.print("Website: http://");
  Serial.println(WiFi.softAPIP());
  Serial.println("OTA hostname: RGB-LED-CONTROLLER");

  server.on("/", handleRoot);
  server.on("/status", handleStatus);
  server.on("/color", handleColor);
  server.on("/mode", handleMode);
  server.on("/brightness", handleBrightness);
  server.on("/sync", handleSync);
  server.begin();

  udp.begin(UDP_PORT);
}

// ================= MAIN LOOP =================
void loop() {
  ArduinoOTA.handle();
  if (otaBusy) {                         // during an upload do nothing else
    yield();
    return;
  }

  MDNS.update();
  server.handleClient();
  checkUDP();
  checkButton();

  if (screenSync) updateScreenSync();
  else            runMode();

  if (millis() - lastWifiCheck > 15000) {
    lastWifiCheck = millis();
    if (strlen(homeSSID) > 0 && WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }

  yield();
}