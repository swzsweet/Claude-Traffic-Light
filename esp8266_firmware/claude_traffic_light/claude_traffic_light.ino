/*
 * Claude Traffic Light - ESP8266 firmware
 * -----------------------------------------------------------------------------
 * Hardware : ESP8266 (NodeMCU / Wemos D1 mini) + 1.54" IPS LCD 240x240 (ST7789)
 * Transport: UDP, listens on port 8266 for a plain-text state string
 *            (also accepts a JSON object {"state":"..."}).
 *
 * States and their visuals (all timing handled on-device):
 *   THINKING      -> yellow lamp, blinking
 *   WAITING_USER  -> red lamp, solid
 *   TOOL_ERROR    -> red lamp, blinking
 *   TASK_COMPLETE -> green lamp, solid; auto-releases to IDLE after 60 s
 *   IDLE          -> green lamp, blinking (boot / timeout default)
 *
 * Required libraries (Library Manager):
 *   - Adafruit ST7735 and ST7789 Library
 *   - Adafruit GFX Library
 * -----------------------------------------------------------------------------
 */

#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>

// ----------------------------- USER CONFIG ----------------------------------
const char* WIFI_SSID     = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
const uint16_t UDP_PORT    = 8266;

// SPI pins for the ST7789 (NodeMCU labels). The panel has no CS on many 1.54"
// boards; set TFT_CS to -1 in that case.
#define TFT_CS   -1     // D8 / GPIO15 if your board exposes CS, else -1
#define TFT_DC    4     // D2 / GPIO4
#define TFT_RST   5     // D1 / GPIO5
// SCLK -> D5 / GPIO14, MOSI(SDA) -> D7 / GPIO13 (hardware SPI, fixed)

// Auto-release: TASK_COMPLETE returns to IDLE after this many milliseconds.
const unsigned long TASK_COMPLETE_HOLD_MS = 60000UL;
// Blink half-period (on/off duration).
const unsigned long BLINK_INTERVAL_MS = 450UL;
// ----------------------------------------------------------------------------

Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);
WiFiUDP udp;

// Display geometry (240x240).
const int16_t SCREEN_W = 240;
const int16_t SCREEN_H = 240;

// Colors.
#define COL_BG      0x0000   // black
#define COL_HOUSING 0x2104   // dark gray housing
#define COL_OFF     0x18C3   // dim lamp (off)
#define COL_RED     0xF800
#define COL_YELLOW  0xFFE0
#define COL_GREEN   0x07E0
#define COL_TEXT    0xFFFF

// Lamp identifiers.
enum Lamp { LAMP_NONE, LAMP_RED, LAMP_YELLOW, LAMP_GREEN };

// Traffic-light states.
enum State {
  ST_IDLE,
  ST_THINKING,
  ST_WAITING_USER,
  ST_TOOL_ERROR,
  ST_TASK_COMPLETE
};

State currentState = ST_IDLE;
unsigned long stateEnteredAt = 0;   // millis when current state began
unsigned long lastBlinkToggle = 0;
bool blinkOn = true;
bool needsFullRedraw = true;
int lastDrawnLamp = -1;             // tracks what we last painted to avoid flicker
bool lastDrawnOn = false;

// Lamp center coordinates (vertical stack).
const int16_t LAMP_CX = SCREEN_W / 2;
const int16_t LAMP_R  = 30;
const int16_t LAMP_RED_CY    = 56;
const int16_t LAMP_YELLOW_CY = 120;
const int16_t LAMP_GREEN_CY  = 184;

// ---- Per-state behavior descriptors -----------------------------------------
struct StateInfo {
  Lamp lamp;          // which lamp lights up
  bool blinking;      // true = blink, false = solid
  const char* label;  // text shown at the bottom
};

StateInfo infoFor(State s) {
  switch (s) {
    case ST_THINKING:      return {LAMP_YELLOW, true,  "THINKING"};
    case ST_WAITING_USER:  return {LAMP_RED,    false, "WAITING USER"};
    case ST_TOOL_ERROR:    return {LAMP_RED,    true,  "TOOL ERROR"};
    case ST_TASK_COMPLETE: return {LAMP_GREEN,  false, "TASK COMPLETE"};
    case ST_IDLE:
    default:               return {LAMP_GREEN,  true,  "IDLE"};
  }
}

bool parseState(const String& raw, State& out) {
  String s = raw;
  s.trim();
  s.toUpperCase();
  // Tolerate a JSON wrapper like {"state":"THINKING"} by scanning for keywords.
  if (s.indexOf("TASK_COMPLETE") >= 0)      { out = ST_TASK_COMPLETE; return true; }
  if (s.indexOf("WAITING_USER") >= 0)       { out = ST_WAITING_USER;  return true; }
  if (s.indexOf("TOOL_ERROR") >= 0)         { out = ST_TOOL_ERROR;    return true; }
  if (s.indexOf("THINKING") >= 0)           { out = ST_THINKING;      return true; }
  if (s.indexOf("IDLE") >= 0)               { out = ST_IDLE;          return true; }
  return false;
}

// ---- Drawing ----------------------------------------------------------------
void drawHousing() {
  tft.fillScreen(COL_BG);
  // Rounded housing behind the three lamps.
  int16_t hx = LAMP_CX - (LAMP_R + 14);
  int16_t hw = 2 * (LAMP_R + 14);
  int16_t hy = LAMP_RED_CY - (LAMP_R + 14);
  int16_t hh = (LAMP_GREEN_CY + LAMP_R + 14) - hy;
  tft.fillRoundRect(hx, hy, hw, hh, 18, COL_HOUSING);
}

void drawLamp(int16_t cy, uint16_t color) {
  tft.fillCircle(LAMP_CX, cy, LAMP_R, color);
}

uint16_t colorForLamp(Lamp lamp) {
  switch (lamp) {
    case LAMP_RED:    return COL_RED;
    case LAMP_YELLOW: return COL_YELLOW;
    case LAMP_GREEN:  return COL_GREEN;
    default:          return COL_OFF;
  }
}

void drawLabel(const char* text) {
  // Clear the label strip and center the text near the bottom.
  tft.fillRect(0, 222, SCREEN_W, 18, COL_BG);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT);
  int16_t x1, y1; uint16_t w, h;
  tft.getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  int16_t x = (SCREEN_W - (int16_t)w) / 2;
  if (x < 0) x = 0;
  tft.setCursor(x, 224);
  tft.print(text);
}

void renderState(bool fullRedraw) {
  StateInfo info = infoFor(currentState);
  bool lampLit = info.blinking ? blinkOn : true;
  int activeLamp = (int)info.lamp;

  if (fullRedraw) {
    drawHousing();
    // Paint the two inactive lamps dim once.
    if (info.lamp != LAMP_RED)    drawLamp(LAMP_RED_CY, COL_OFF);
    if (info.lamp != LAMP_YELLOW) drawLamp(LAMP_YELLOW_CY, COL_OFF);
    if (info.lamp != LAMP_GREEN)  drawLamp(LAMP_GREEN_CY, COL_OFF);
    drawLabel(info.label);
    lastDrawnLamp = -1;  // force the active lamp to repaint below
  }

  // Only repaint the active lamp when its lit-state changed (reduces flicker).
  if (activeLamp != lastDrawnLamp || lampLit != lastDrawnOn) {
    int16_t cy = LAMP_RED_CY;
    if (info.lamp == LAMP_YELLOW) cy = LAMP_YELLOW_CY;
    else if (info.lamp == LAMP_GREEN) cy = LAMP_GREEN_CY;
    drawLamp(cy, lampLit ? colorForLamp(info.lamp) : COL_OFF);
    lastDrawnLamp = activeLamp;
    lastDrawnOn = lampLit;
  }
}

// ---- State machine ----------------------------------------------------------
void enterState(State s) {
  currentState = s;
  stateEnteredAt = millis();
  blinkOn = true;
  lastBlinkToggle = millis();
  needsFullRedraw = true;
}

void showBootScreen(const char* line1, const char* line2) {
  tft.fillScreen(COL_BG);
  tft.setTextSize(2);
  tft.setTextColor(COL_TEXT);
  tft.setCursor(8, 90);
  tft.print(line1);
  if (line2) {
    tft.setCursor(8, 120);
    tft.print(line2);
  }
}

void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  showBootScreen("Connecting", "WiFi...");

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000UL) {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED) {
    String ip = WiFi.localIP().toString();
    showBootScreen("Ready", ip.c_str());
    delay(1500);
  } else {
    showBootScreen("WiFi FAILED", "check creds");
    delay(2000);
  }
}

void setup() {
  Serial.begin(115200);
  delay(100);

  // ST7789 240x240 init.
  tft.init(240, 240, SPI_MODE2);
  tft.setRotation(2);
  tft.fillScreen(COL_BG);

  connectWiFi();
  udp.begin(UDP_PORT);

  enterState(ST_IDLE);
}

void handleUdp() {
  int packetSize = udp.parsePacket();
  if (packetSize <= 0) return;

  char buf[128];
  int len = udp.read(buf, sizeof(buf) - 1);
  if (len <= 0) return;
  buf[len] = '\0';

  State next;
  if (parseState(String(buf), next)) {
    enterState(next);
    Serial.print("state -> ");
    Serial.println(buf);
  } else {
    Serial.print("ignored packet: ");
    Serial.println(buf);
  }
}

void loop() {
  // Reconnect Wi-Fi in the background if it drops.
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.reconnect();
    delay(200);
  }

  handleUdp();

  unsigned long now = millis();

  // Auto-release TASK_COMPLETE -> IDLE after the hold window.
  if (currentState == ST_TASK_COMPLETE &&
      now - stateEnteredAt >= TASK_COMPLETE_HOLD_MS) {
    enterState(ST_IDLE);
  }

  // Blink timing for states that blink.
  StateInfo info = infoFor(currentState);
  if (info.blinking && now - lastBlinkToggle >= BLINK_INTERVAL_MS) {
    blinkOn = !blinkOn;
    lastBlinkToggle = now;
  }

  renderState(needsFullRedraw);
  needsFullRedraw = false;

  delay(10);
}
