// =============================================================================
//  P4Shot example: test pattern on the Elecrow CrowPanel Advanced 10.1"
// =============================================================================
//  Draws color bars, then waits for commands on the USB serial port (115200):
//    shot        -> screenshot (save it with:  python host/p4shot.py -o shot.png)
//    tap X Y     -> draws a white square where the "finger" touched
//    info        -> prints the screen size and pixel format
//
//  No LVGL needed. For an LVGL project see README.md ("Using it with LVGL").
//  For another board, replace crowpanel10_display.h with your own screen setup.
// =============================================================================
#include <Arduino.h>
#include <P4Shot.h>
#include "crowpanel10_display.h"

using namespace crowpanel10;

P4Shot shot;

// false: loop() calls shot.poll(), which sends a screenshot a piece at a time.
// true:  a FreeRTOS task on core 0 does everything; loop() doesn't call poll().
constexpr bool USE_TASK = false;

// Fills a rectangle with one RGB565 color, one line at a time.
static void fillRect(int x, int y, int w, int h, uint16_t color) {
  static uint16_t line[WIDTH];
  for (int i = 0; i < w; ++i) line[i] = color;
  for (int row = y; row < y + h; ++row)
    esp_lcd_panel_draw_bitmap(panel, x, row, x + w, row + 1, line);
}

static void drawTestPattern() {
  // White, yellow, cyan, green, magenta, red, blue, black
  const uint16_t bars[] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000};
  const int barW = WIDTH / 8;
  for (int i = 0; i < 8; ++i) fillRect(i * barW, 0, barW, HEIGHT * 2 / 3, bars[i]);
  // Bottom third: a grey ramp, 32 steps
  for (int i = 0; i < 32; ++i) {
    uint16_t g5 = i, g6 = i * 2;
    fillRect(i * WIDTH / 32, HEIGHT * 2 / 3, WIDTH / 32, HEIGHT / 3, (g5 << 11) | (g6 << 5) | g5);
  }
}

// Called by P4Shot when the PC sends "tap X Y"
static void onTap(void*, uint16_t x, uint16_t y, uint16_t) {
  const int s = 20;
  int x0 = x < s / 2 ? 0 : x - s / 2;
  int y0 = y < s / 2 ? 0 : y - s / 2;
  if (x0 + s > WIDTH) x0 = WIDTH - s;
  if (y0 + s > HEIGHT) y0 = HEIGHT - s;
  fillRect(x0, y0, s, s, 0xFFFF);
}

void setup() {
  // A big transmit buffer lets P4Shot hand over a screenshot in pieces
  // without waiting, while the UART sends it in the background.
  // (Must be called before Serial.begin().)
  Serial.setTxBufferSize(16384);
  Serial.begin(115200);
  delay(200);
  Serial.println("P4Shot test pattern (CrowPanel Advanced 10.1\")");

  if (!crowpanel10::begin()) {
    Serial.println("Screen failed to start");
    return;
  }
  drawTestPattern();

  p4shot::Config cfg;
  cfg.width = WIDTH;
  cfg.height = HEIGHT;
  cfg.format = p4shot::PixelFormat::RGB565;
  cfg.dpiPanel = panel;
  shot.begin(cfg, Serial);
  shot.onTap(onTap);
  if (USE_TASK && !shot.startTask(0)) Serial.println("P4Shot task failed to start");
  Serial.println("Ready: send shot, tap X Y or info");
}

void loop() {
  if (!USE_TASK) shot.poll();   // reads commands, sends the next piece of a screenshot
  // ... your own work (LVGL, touch, sensors) keeps running during a screenshot ...
  delay(5);
}
