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
//  Non-blocking: a "shot" request copies the frame (a few ms), then sends it a
//  small piece at a time from poll()/update(), so your loop, LVGL and touch
//  keep running during the transfer. Or call startTask() and a FreeRTOS task
//  (on the other core) does all of it. See README.md ("Non-blocking capture").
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

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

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
// Optional: how many bytes WriteFn can take right now without waiting.
using WriteSpaceFn = size_t (*)(void* ctx);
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

  // Copy the whole frame into PSRAM when a shot starts, so the picture is one
  // clean frame even though sending takes seconds. Needs width*height*bytes
  // per pixel of free PSRAM (1.2 MB for 1024x600 RGB565). If the copy can't be
  // allocated, the live frame buffer is sent instead (it may tear).
  bool snapshot = true;

  // Upper limit on bytes sent per poll()/update() call. With a Stream (or a
  // WriteSpaceFn) P4Shot also never sends more than fits without waiting, so
  // each call returns quickly. Without a space function, each call may wait
  // until this many bytes are written: keep it small on slow links.
  uint16_t maxBytesPerUpdate = 1024;

  // Command words. Change them if they clash with your own serial commands.
  const char* shotCommand = "shot";
  const char* tapCommand = "tap";
  const char* infoCommand = "info";

  uint16_t defaultTapMs = 150;  // tap length when the PC doesn't give one
};

class P4Shot {
 public:
  ~P4Shot();

  // ESP-IDF style: you supply the output function (and, optionally, a function
  // that says how much it can take without waiting).
  bool begin(const Config& cfg, WriteFn write, void* writeCtx = nullptr, WriteSpaceFn space = nullptr);

#ifdef ARDUINO
  // Arduino style: answers go to this Stream, and poll() reads commands from it.
  bool begin(const Config& cfg, Stream& io);
  // Reads waiting commands and sends the next piece of a screenshot in
  // progress. Call it often (every loop()); it returns quickly.
  void poll();
#endif

  // Sends the next piece of a screenshot in progress. poll() calls this for
  // you; call it yourself if you use feed()/handleLine() instead of poll().
  void update();

  // Option: let a FreeRTOS task do the work instead of poll()/update().
  // With a Stream it also reads the commands, so don't call poll() any more
  // (it does nothing once the task runs). Without a Stream, keep calling
  // feed() from your own code; update() is then done by the task.
  // Arduino's loop() runs on core 1, so core 0 keeps the two apart.
  // Callbacks (onTap, onOtherLine) then run in the task.
  bool startTask(int core = 0, UBaseType_t priority = 2, uint32_t stackBytes = 4096);
  bool taskRunning() const { return task_ != nullptr; }

  // Feed received bytes yourself (ESP-IDF, or if you read the port yourself).
  void feed(const uint8_t* data, size_t len);
  void feed(char c);

  // Handles one complete line (without the newline). Returns true if it was a
  // P4Shot command, false if it is yours to handle.
  bool handleLine(const char* line);

  // Starts a screenshot in the background; update()/poll() sends it.
  // Returns false if there is no frame buffer or one is already being sent.
  bool startScreenshot();
  // Sends a whole screenshot now, waiting until the last byte is written.
  // Your loop (and touch) stops meanwhile: prefer startScreenshot().
  bool sendScreenshot();
  // True while a screenshot is being sent. Don't print anything else to the
  // same port meanwhile: it would end up inside the picture data.
  bool busy() const { return state_ != State::Idle; }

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
  enum class State : uint8_t { Idle, Pixels, Done };

  // Takes the lock only once startTask() has made one
  struct Guard {
    explicit Guard(SemaphoreHandle_t m) : m_(m) { if (m_) xSemaphoreTakeRecursive(m_, portMAX_DELAY); }
    ~Guard() { if (m_) xSemaphoreGiveRecursive(m_); }
    SemaphoreHandle_t m_;
  };
  static void taskMain(void* self);
  void readStream();

  const void* frameBuffer() const;
  void reply(const char* s);     // a text line, now or after the current shot
  void queue(const char* s);
  void encodeMore();             // fills out_ with the next runs / END marker
  size_t pump(size_t budget, bool wait);
  void finishShot();
  void writeAll(const uint8_t* d, size_t n);

  Config cfg_;
  WriteFn write_ = nullptr;
  WriteSpaceFn space_ = nullptr;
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
  mutable portMUX_TYPE tapMux_ = portMUX_INITIALIZER_UNLOCKED;   // tap fields, read from the touch code
  SemaphoreHandle_t lock_ = nullptr;   // everything else, once a task runs
  TaskHandle_t task_ = nullptr;
  bool tapPending_ = false;

  char line_[64];
  size_t lineLen_ = 0;

  // Screenshot in progress
  State state_ = State::Idle;
  const uint8_t* src_ = nullptr;   // pixels being sent (snapshot or live buffer)
  uint8_t* snap_ = nullptr;        // our PSRAM copy, freed when done
  uint32_t pixel_ = 0;             // next pixel to encode
  uint8_t out_[512];
  size_t outLen_ = 0, outPos_ = 0;
  uint8_t zeroSpaceCalls_ = 0;     // see pump()

  // Replies that arrived during a shot wait here until it ends
  char deferred_[128];
  size_t deferredLen_ = 0;
};

const char* formatName(PixelFormat f);
inline uint8_t bytesPerPixel(PixelFormat f) { return f == PixelFormat::RGB888 ? 3 : 2; }

}  // namespace p4shot

using p4shot::P4Shot;
