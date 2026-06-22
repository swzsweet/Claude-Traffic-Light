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
