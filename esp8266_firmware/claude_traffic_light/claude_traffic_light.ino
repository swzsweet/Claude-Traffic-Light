/*
 * Claude Traffic Light - ESP8266 firmware (pixel-art, horizontal layout)
 * -----------------------------------------------------------------------------
 * Hardware : ESP8266 (NodeMCU / Wemos D1 mini) + 1.54" IPS LCD 240x240 (ST7789)
 * Transport: UDP on port 8266. Packet format (plain text, '|' delimited):
 *              STATE | MODEL | VERSION
 *            e.g.  TASK_COMPLETE|Opus 4.8|Claude Code v2.1.168
 *            A bare STATE (no pipes) is also accepted; model/version are kept.
 *
 * Layout (240x240):
 *   - three lamps in a horizontal row inside a rounded dark housing (top)
 *   - a status label box (middle)
 *   - bottom row: MODEL (left) + Claude Code VERSION (right)
 *
 * States and visuals (all timing handled on-device):
 *   THINKING      -> yellow lamp, blinking
 *   WAITING_USER  -> red lamp, solid
 *   TOOL_ERROR    -> red lamp, blinking
 *   TASK_COMPLETE -> green lamp, solid; auto-releases to IDLE after 60 s
 *   IDLE          -> green lamp, blinking (boot / timeout default)
 *
 * Required libraries:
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
const uint16_t UDP_PORT   = 8266;

#define TFT_CS   -1     // set to 15 (D8) only if your panel exposes CS
#define TFT_DC    4     // D2 / GPIO4
#define TFT_RST   5     // D1 / GPIO5

const unsigned long TASK_COMPLETE_HOLD_MS = 60000UL;
const unsigned long BLINK_INTERVAL_MS     = 450UL;

// Shown until the first packet carries live model/version values.
String gModel   = "Opus 4.8";
String gVersion = "Claude Code v2.x";
// ----------------------------------------------------------------------------

Adafruit_ST7789 tft = Adafruit_ST7789(TFT_CS, TFT_DC, TFT_RST);
WiFiUDP udp;

const int16_t SCREEN_W = 240;
const int16_t SCREEN_H = 240;

// Colors (RGB565).
#define COL_BG       0x0000   // black
#define COL_HOUSING  0x2945   // dark gray housing
#define COL_HOUSE_HI 0x4208   // housing highlight edge
#define COL_OFF      0x2104   // unlit lamp body
#define COL_RED      0xF800
#define COL_RED_HI   0xFB8E   // red glossy highlight
#define COL_YELLOW   0xFE60
#define COL_YEL_HI   0xFFF2
#define COL_GREEN    0x2624
#define COL_GREEN_LT 0x07E6
#define COL_GRN_HI   0xAFF5
#define COL_TEXT     0xFFE8   // warm off-white (pixel font)
#define COL_TEXT_DIM 0x7BCF
#define COL_LABELBG  0x0841

enum Lamp { LAMP_NONE, LAMP_RED, LAMP_YELLOW, LAMP_GREEN };

enum State {
  ST_IDLE,
  ST_THINKING,
  ST_WAITING_USER,
  ST_TOOL_ERROR,
  ST_TASK_COMPLETE
};

State currentState = ST_IDLE;
unsigned long stateEnteredAt = 0;
unsigned long lastBlinkToggle = 0;
bool blinkOn = true;
bool needsFullRedraw = true;
int  lastDrawnLamp = -1;
bool lastDrawnOn = false;

// ---- Horizontal layout geometry --------------------------------------------
// Housing band near the top; three lamps centered in a row.
const int16_t HOUSE_X = 14,  HOUSE_Y = 26,  HOUSE_W = 212, HOUSE_H = 96;
const int16_t LAMP_R  = 30;
const int16_t LAMP_CY = HOUSE_Y + HOUSE_H / 2;
const int16_t LAMP_RED_CX    = 60;
const int16_t LAMP_YELLOW_CX = 120;
const int16_t LAMP_GREEN_CX  = 180;

// Label box (status text) below the housing.
const int16_t LABEL_X = 18, LABEL_Y = 150, LABEL_W = 204, LABEL_H = 42;
// Bottom info row (model + version).
const int16_t INFO_Y = 214;

// ---- State descriptors ------------------------------------------------------
struct StateInfo {
  Lamp lamp;
  bool blinking;
  const char* label;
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

bool parseState(const String& s, State& out) {
  if (s.indexOf("TASK_COMPLETE") >= 0) { out = ST_TASK_COMPLETE; return true; }
  if (s.indexOf("WAITING_USER")  >= 0) { out = ST_WAITING_USER;  return true; }
  if (s.indexOf("TOOL_ERROR")    >= 0) { out = ST_TOOL_ERROR;    return true; }
  if (s.indexOf("THINKING")      >= 0) { out = ST_THINKING;      return true; }
  if (s.indexOf("IDLE")          >= 0) { out = ST_IDLE;          return true; }
  return false;
}

// ---- Pixel-art drawing ------------------------------------------------------
// A chunky "pixel" block: fillRect at the device scale gives a retro look when
// combined with the blocky default GFX font scaled up.

// Draw one lamp as a pixel-style glossy bulb. When unlit, render a dim body.
void drawLamp(int16_t cx, uint16_t baseColor, uint16_t hiColor, bool lit) {
  if (!lit) {
    // Unlit: dim recessed body with a darker pixel rim.
    tft.fillCircle(cx, LAMP_CY, LAMP_R, COL_OFF);
    tft.drawCircle(cx, LAMP_CY, LAMP_R, COL_HOUSE_HI);
    tft.drawCircle(cx, LAMP_CY, LAMP_R - 1, COL_HOUSE_HI);
    return;
  }
  // Lit body.
  tft.fillCircle(cx, LAMP_CY, LAMP_R, baseColor);
  // Blocky inner shading ring (slightly inset) for a glossy pixel feel.
  tft.drawCircle(cx, LAMP_CY, LAMP_R, hiColor);
  // Pixel highlight: a small offset block near upper-left, like the reference.
  int16_t hx = cx - 12, hy = LAMP_CY - 12;
  tft.fillRect(hx, hy, 8, 8, hiColor);
  tft.fillRect(hx + 8, hy, 4, 4, hiColor);
  tft.fillRect(hx, hy + 8, 4, 4, hiColor);
}

void drawHousing() {
  // Pixel-style housing: filled rounded rect with a 1px lighter top/left edge.
  tft.fillRoundRect(HOUSE_X, HOUSE_Y, HOUSE_W, HOUSE_H, 16, COL_HOUSING);
  tft.drawRoundRect(HOUSE_X, HOUSE_Y, HOUSE_W, HOUSE_H, 16, COL_HOUSE_HI);
  tft.drawRoundRect(HOUSE_X + 1, HOUSE_Y + 1, HOUSE_W - 2, HOUSE_H - 2, 15, COL_HOUSE_HI);
}

uint16_t lampBase(Lamp l) {
  if (l == LAMP_RED) return COL_RED;
  if (l == LAMP_YELLOW) return COL_YELLOW;
  return COL_GREEN_LT;
}
uint16_t lampHi(Lamp l) {
  if (l == LAMP_RED) return COL_RED_HI;
  if (l == LAMP_YELLOW) return COL_YEL_HI;
  return COL_GRN_HI;
}
int16_t lampCx(Lamp l) {
  if (l == LAMP_RED) return LAMP_RED_CX;
  if (l == LAMP_YELLOW) return LAMP_YELLOW_CX;
  return LAMP_GREEN_CX;
}

// Center pixel-font text within [x, x+w); size 2 -> ~12px wide glyphs.
void drawCenteredText(const char* text, int16_t x, int16_t y, int16_t w,
                      uint8_t size, uint16_t color) {
  tft.setTextSize(size);
  tft.setTextColor(color);
  int16_t bx, by; uint16_t bw, bh;
  tft.getTextBounds(text, 0, 0, &bx, &by, &bw, &bh);
  int16_t tx = x + (w - (int16_t)bw) / 2;
  if (tx < x) tx = x;
  tft.setCursor(tx, y);
  tft.print(text);
}

// ---- Label box + bottom info row -------------------------------------------
void drawLabelBox(const char* text) {
  // Pixel "LCD" label panel with a thin border.
  tft.fillRoundRect(LABEL_X, LABEL_Y, LABEL_W, LABEL_H, 6, COL_LABELBG);
  tft.drawRoundRect(LABEL_X, LABEL_Y, LABEL_W, LABEL_H, 6, COL_TEXT_DIM);
  drawCenteredText(text, LABEL_X, LABEL_Y + 14, LABEL_W, 2, COL_TEXT);
}

void drawInfoRow() {
  // Clear the strip, then model on the left, Claude Code version on the right.
  tft.fillRect(0, INFO_Y - 2, SCREEN_W, 24, COL_BG);
  tft.setTextSize(1);

  tft.setTextColor(COL_TEXT_DIM);
  tft.setCursor(10, INFO_Y);
  tft.print(gModel);

  int16_t bx, by; uint16_t bw, bh;
  tft.getTextBounds(gVersion.c_str(), 0, 0, &bx, &by, &bw, &bh);
  int16_t vx = SCREEN_W - 10 - (int16_t)bw;
  if (vx < 0) vx = 0;
  tft.setCursor(vx, INFO_Y);
  tft.print(gVersion);
}

// ---- Render -----------------------------------------------------------------
void renderState(bool fullRedraw) {
  StateInfo info = infoFor(currentState);
  bool lampLit = info.blinking ? blinkOn : true;
  int activeLamp = (int)info.lamp;

  if (fullRedraw) {
    tft.fillScreen(COL_BG);
    drawHousing();
    // Paint inactive lamps once (always dim).
    if (info.lamp != LAMP_RED)    drawLamp(LAMP_RED_CX,    COL_RED,    COL_RED_HI, false);
    if (info.lamp != LAMP_YELLOW) drawLamp(LAMP_YELLOW_CX, COL_YELLOW, COL_YEL_HI, false);
    if (info.lamp != LAMP_GREEN)  drawLamp(LAMP_GREEN_CX,  COL_GREEN_LT, COL_GRN_HI, false);
    drawLabelBox(info.label);
    drawInfoRow();
    lastDrawnLamp = -1;
  }

  // Repaint only the active lamp when its lit-state changes.
  if (activeLamp != lastDrawnLamp || lampLit != lastDrawnOn) {
    drawLamp(lampCx(info.lamp), lampBase(info.lamp), lampHi(info.lamp), lampLit);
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
  drawCenteredText(line1, 0, 96, SCREEN_W, 2, COL_TEXT);
  if (line2) drawCenteredText(line2, 0, 124, SCREEN_W, 2, COL_TEXT_DIM);
}

void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  showBootScreen("CONNECTING", "WIFI...");

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000UL) {
    delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    showBootScreen("READY", WiFi.localIP().toString().c_str());
    delay(1500);
  } else {
    showBootScreen("WIFI FAILED", "CHECK CREDS");
    delay(2000);
  }
}

// Parse "STATE|MODEL|VERSION"; updates gModel/gVersion when present.
bool parsePacket(const String& raw, State& out) {
  String s = raw; s.trim();
  int p1 = s.indexOf('|');
  String statePart = (p1 < 0) ? s : s.substring(0, p1);
  statePart.trim(); statePart.toUpperCase();

  if (p1 >= 0) {
    int p2 = s.indexOf('|', p1 + 1);
    String model = (p2 < 0) ? s.substring(p1 + 1) : s.substring(p1 + 1, p2);
    model.trim();
    if (model.length()) gModel = model;
    if (p2 >= 0) {
      String ver = s.substring(p2 + 1); ver.trim();
      if (ver.length()) gVersion = ver;
    }
  }
  return parseState(statePart, out);
}

void setup() {
  Serial.begin(115200);
  delay(100);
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
  char buf[160];
  int len = udp.read(buf, sizeof(buf) - 1);
  if (len <= 0) return;
  buf[len] = '\0';

  State next;
  bool hadInfoBefore = true;  // force info-row refresh if model/version changed
  String before = gModel + "|" + gVersion;
  if (parsePacket(String(buf), next)) {
    enterState(next);
    Serial.print("state -> "); Serial.println(buf);
  } else {
    // State unparseable but model/version may have updated; refresh info row.
    if (before != (gModel + "|" + gVersion)) drawInfoRow();
    Serial.print("ignored (no state): "); Serial.println(buf);
  }
  (void)hadInfoBefore;
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.reconnect();
    delay(200);
  }
  handleUdp();

  unsigned long now = millis();
  if (currentState == ST_TASK_COMPLETE &&
      now - stateEnteredAt >= TASK_COMPLETE_HOLD_MS) {
    enterState(ST_IDLE);
  }

  StateInfo info = infoFor(currentState);
  if (info.blinking && now - lastBlinkToggle >= BLINK_INTERVAL_MS) {
    blinkOn = !blinkOn;
    lastBlinkToggle = now;
  }

  renderState(needsFullRedraw);
  needsFullRedraw = false;
  delay(10);
}
