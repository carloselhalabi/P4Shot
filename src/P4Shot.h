// =============================================================================
//  P4Shot - screenshots and fake taps over a serial link, for ESP32-P4 boards
//  that drive a MIPI-DSI panel through ESP-IDF's esp_lcd DPI driver.
// =============================================================================
//  The firmware side of the protocol in README.md ("Protocol"):
//
//    PC sends   "shot\n"          board answers "SHOT <w> <h> <format>\n",
//                                 the pixels run-length encoded, then "\nEND\n"
//    PC sends   "tap X Y [ms]\n"  board answers "TAP X Y ms\n" and reports a
//                                 pretend touch at X, Y for ms milliseconds
//    PC sends   "info\n"          board answers "P4SHOT <ver> <w> <h> <format>\n"
//
//  Works with Arduino-ESP32 3.x (pass any Stream, such as Serial) and with
//  plain ESP-IDF (pass a write function and feed it received bytes).
//  No board pins in here: you give it the panel handle and the screen size.
//
//  Copyright (c) 2026 The P4Shot contributors. MIT License, see LICENSE.
// =============================================================================
#pragma once
#include <stddef.h>
#include <stdint.h>

#if __has_include(<esp_lcd_mipi_dsi.h>)
#include <esp_lcd_mipi_dsi.h>
#define P4SHOT_HAS_DPI 1
#endif

#ifdef ARDUINO
#include <Stream.h>
#endif

#define P4SHOT_VERSION "1.0.0"

namespace p4shot {

// How the frame buffer stores one pixel.
enum class PixelFormat : uint8_t {
  RGB565,   // 2 bytes, little-endian 16-bit value RRRRRGGG GGGBBBBB
  RGB888,   // 3 bytes, in frame buffer order (ESP-IDF / LVGL: B, G, R)
};

// Sends bytes to the PC. Return how many were written.
using WriteFn = size_t (*)(void* ctx, const uint8_t* data, size_t len);
// Returns the frame buffer to read, or nullptr if there is none yet.
using FrameBufferFn = const void* (*)(void* ctx);
// Called when the PC asks for a tap. ms = how long the finger stays down.
using TapFn = void (*)(void* ctx, uint16_t x, uint16_t y, uint16_t ms);
// Called with any line that is not one of P4Shot's commands.
using LineFn = void (*)(void* ctx, const char* line);

struct Config {
  uint16_t width = 0;                     // screen size in pixels (required)
  uint16_t height = 0;
  PixelFormat format = PixelFormat::RGB565;

  // Where the pixels come from. Set ONE of these:
#ifdef P4SHOT_HAS_DPI
  esp_lcd_panel_handle_t dpiPanel = nullptr;  // read with esp_lcd_dpi_panel_get_frame_buffer()
  uint8_t dpiBufferIndex = 0;                 // which of the panel's frame buffers (0 = first)
#endif
  const void* frameBuffer = nullptr;          // a fixed frame buffer address
  FrameBufferFn getFrameBuffer = nullptr;     // or a function that returns it
  void* frameBufferCtx = nullptr;

  // Command words. Change them if they clash with your own serial commands.
  const char* shotCommand = "shot";
  const char* tapCommand = "tap";
  const char* infoCommand = "info";

  uint16_t defaultTapMs = 150;  // tap length when the PC doesn't give one
};

class P4Shot {
 public:
  // ESP-IDF style: you supply the output function.
  bool begin(const Config& cfg, WriteFn write, void* writeCtx = nullptr);

#ifdef ARDUINO
  // Arduino style: answers go to this Stream, and poll() reads commands from it.
  bool begin(const Config& cfg, Stream& io);
  // Reads waiting bytes from the Stream given to begin(). Call it in loop().
  void poll();
#endif

  // Feed received bytes yourself (ESP-IDF, or if you read the port yourself).
  void feed(const uint8_t* data, size_t len);
  void feed(char c);

  // Handles one complete line (without the newline). Returns true if it was a
  // P4Shot command, false if it is yours to handle.
  bool handleLine(const char* line);

  // Sends a screenshot now. Returns false if there is no frame buffer.
  // Blocks until all bytes are written (see README for timing).
  bool sendScreenshot();

  // ---- Taps -------------------------------------------------------------------
  // Either register a callback, or ask tapActive() from your touch read code
  // (see P4Shot_lvgl.h for a ready-made LVGL helper).
  void onTap(TapFn fn, void* ctx = nullptr) { tapFn_ = fn; tapCtx_ = ctx; }
  // True while a pretend tap from the PC is in progress; gives its position.
  bool tapActive(uint16_t& x, uint16_t& y) const;

  // Lines that are not P4Shot commands go here (optional).
  void onOtherLine(LineFn fn, void* ctx = nullptr) { lineFn_ = fn; lineCtx_ = ctx; }

  const Config& config() const { return cfg_; }

 private:
  const void* frameBuffer() const;
  void print(const char* s);
  void flushOut();
  void put(uint8_t b);

  Config cfg_;
  WriteFn write_ = nullptr;
  void* writeCtx_ = nullptr;
#ifdef ARDUINO
  Stream* stream_ = nullptr;
#endif
  TapFn tapFn_ = nullptr;
  void* tapCtx_ = nullptr;
  LineFn lineFn_ = nullptr;
  void* lineCtx_ = nullptr;

  uint16_t tapX_ = 0, tapY_ = 0;
  uint32_t tapUntilMs_ = 0;
  bool tapPending_ = false;

  char line_[64];
  size_t lineLen_ = 0;

  uint8_t out_[512];
  size_t outLen_ = 0;
};

const char* formatName(PixelFormat f);
inline uint8_t bytesPerPixel(PixelFormat f) { return f == PixelFormat::RGB888 ? 3 : 2; }

}  // namespace p4shot

using p4shot::P4Shot;
