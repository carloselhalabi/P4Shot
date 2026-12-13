// P4Shot - see P4Shot.h and README.md. Copyright (c) 2026 The P4Shot contributors. MIT License, see LICENSE.
#include "P4Shot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_heap_caps.h>
#include <esp_timer.h>

namespace p4shot {

static uint32_t nowMs() { return uint32_t(esp_timer_get_time() / 1000); }

const char* formatName(PixelFormat f) { return f == PixelFormat::RGB888 ? "RGB888" : "RGB565"; }

// If a Stream keeps saying it has no room for this many update() calls in a
// row, assume it just doesn't report its space and send a small piece anyway.
static constexpr uint8_t kZeroSpaceLimit = 20;
static constexpr size_t kBlindPiece = 64;

P4Shot::~P4Shot() {
  if (task_) vTaskDelete(task_);
  if (lock_) vSemaphoreDelete(lock_);
  if (snap_) heap_caps_free(snap_);
}

bool P4Shot::begin(const Config& cfg, WriteFn write, void* writeCtx, WriteSpaceFn space) {
  if (snap_) heap_caps_free(snap_);
  snap_ = nullptr;
  cfg_ = cfg;
  write_ = write;
  space_ = space;
  writeCtx_ = writeCtx;
  lineLen_ = 0;
  state_ = State::Idle;
  outLen_ = outPos_ = 0;
  deferredLen_ = 0;
  if (cfg_.maxBytesPerUpdate == 0) cfg_.maxBytesPerUpdate = 1;
  return write_ != nullptr && cfg_.width > 0 && cfg_.height > 0;
}

#ifdef ARDUINO
static size_t streamWrite(void* ctx, const uint8_t* data, size_t len) {
  return static_cast<Stream*>(ctx)->write(data, len);
}
static size_t streamSpace(void* ctx) {
  int n = static_cast<Stream*>(ctx)->availableForWrite();
  return n > 0 ? size_t(n) : 0;
}

bool P4Shot::begin(const Config& cfg, Stream& io) {
  stream_ = &io;
  return begin(cfg, streamWrite, &io, streamSpace);
}

void P4Shot::readStream() {
  if (!stream_) return;
  // Read at most one line's worth per call, so a flood of input can't stall the loop
  for (int i = 0; i < int(sizeof line_) && stream_->available() > 0; ++i) {
    int c = stream_->read();
    if (c < 0) break;
    feed(char(c));
  }
}

void P4Shot::poll() {
  if (task_) return;   // the task does it
  readStream();
  update();
}
#else
void P4Shot::readStream() {}
#endif

void P4Shot::update() {
  Guard g(lock_);
  if (busy()) pump(cfg_.maxBytesPerUpdate, false);
}

// ---- Task option ---------------------------------------------------------------------

bool P4Shot::startTask(int core, UBaseType_t priority, uint32_t stackBytes) {
  if (task_) return true;
  if (!lock_) lock_ = xSemaphoreCreateRecursiveMutex();
  if (!lock_) return false;
  BaseType_t ok;
  if (core < 0 || core >= portNUM_PROCESSORS)
    ok = xTaskCreate(taskMain, "p4shot", stackBytes, this, priority, &task_);
  else
    ok = xTaskCreatePinnedToCore(taskMain, "p4shot", stackBytes, this, priority, &task_, core);
  if (ok != pdPASS) task_ = nullptr;
  return task_ != nullptr;
}

void P4Shot::taskMain(void* arg) {
  P4Shot* self = static_cast<P4Shot*>(arg);
  for (;;) {
    size_t sent = 0;
    {
      Guard g(self->lock_);
      self->readStream();
      // Send what fits without waiting if the port can tell us; otherwise
      // let the write wait (that only pauses this task, not your loop).
      if (self->busy()) sent = self->pump(self->cfg_.maxBytesPerUpdate, self->space_ == nullptr);
    }
    // Idle: check for commands every 10 ms. Sending: let others run briefly.
    vTaskDelay(sent ? 1 : pdMS_TO_TICKS(10));
  }
}

void P4Shot::feed(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) feed(char(data[i]));
}

void P4Shot::feed(char c) {
  if (c != '\n' && c != '\r') {
    if (lineLen_ < sizeof line_ - 1) line_[lineLen_++] = c;
    return;
  }
  if (lineLen_ == 0) return;          // empty line, or the \n of a \r\n
  line_[lineLen_] = 0;
  lineLen_ = 0;
  Guard g(lock_);
  if (!handleLine(line_) && lineFn_) lineFn_(lineCtx_, line_);
}

// "word" alone, or "word " followed by arguments. Returns the arguments or nullptr.
static const char* matchWord(const char* line, const char* word) {
  if (!word || !*word) return nullptr;
  size_t n = strlen(word);
  if (strncmp(line, word, n) != 0) return nullptr;
  if (line[n] == 0) return line + n;
  if (line[n] == ' ') return line + n + 1;
  return nullptr;
}

bool P4Shot::handleLine(const char* line) {
  Guard g(lock_);
  while (*line == ' ') ++line;
  const char* args;
  char buf[64];

  if ((args = matchWord(line, cfg_.shotCommand)) && *args == 0) {
    if (busy()) queue("ERR busy\n");
    else startScreenshot();
    return true;
  }
  if ((args = matchWord(line, cfg_.infoCommand)) && *args == 0) {
    snprintf(buf, sizeof buf, "P4SHOT %s %u %u %s\n", P4SHOT_VERSION, cfg_.width, cfg_.height,
             formatName(cfg_.format));
    reply(buf);
    return true;
  }
  if ((args = matchWord(line, cfg_.tapCommand))) {
    int x, y, ms = cfg_.defaultTapMs;
    int got = sscanf(args, "%d %d %d", &x, &y, &ms);
    if (got < 2 || x < 0 || y < 0 || x >= cfg_.width || y >= cfg_.height || ms <= 0 || ms > 60000) {
      reply("ERR tap needs X Y [ms] inside the screen\n");
      return true;
    }
    // The tap takes effect at once, even during a screenshot; only the
    // "TAP" reply waits until the picture has been sent.
    portENTER_CRITICAL(&tapMux_);
    tapX_ = uint16_t(x);
    tapY_ = uint16_t(y);
    tapUntilMs_ = nowMs() + uint32_t(ms);
    tapPending_ = true;
    portEXIT_CRITICAL(&tapMux_);
    if (tapFn_) tapFn_(tapCtx_, tapX_, tapY_, uint16_t(ms));
    snprintf(buf, sizeof buf, "TAP %d %d %d\n", x, y, ms);
    reply(buf);
    return true;
  }
  return false;
}

bool P4Shot::tapActive(uint16_t& x, uint16_t& y) const {
  const uint32_t now = nowMs();
  portENTER_CRITICAL(&tapMux_);
  bool on = tapPending_ && int32_t(now - tapUntilMs_) < 0;
  if (on) {
    x = tapX_;
    y = tapY_;
  }
  portEXIT_CRITICAL(&tapMux_);
  return on;
}

const void* P4Shot::frameBuffer() const {
#ifdef P4SHOT_HAS_DPI
  if (cfg_.dpiPanel) {
    // The call returns up to 3 buffers; ask for enough to reach the index.
    void* fbs[3] = {nullptr, nullptr, nullptr};
    uint8_t idx = cfg_.dpiBufferIndex > 2 ? 2 : cfg_.dpiBufferIndex;
    esp_err_t err = ESP_FAIL;
    switch (idx) {
      case 0: err = esp_lcd_dpi_panel_get_frame_buffer(cfg_.dpiPanel, 1, &fbs[0]); break;
      case 1: err = esp_lcd_dpi_panel_get_frame_buffer(cfg_.dpiPanel, 2, &fbs[0], &fbs[1]); break;
      default: err = esp_lcd_dpi_panel_get_frame_buffer(cfg_.dpiPanel, 3, &fbs[0], &fbs[1], &fbs[2]); break;
    }
    return err == ESP_OK ? fbs[idx] : nullptr;
  }
#endif
  if (cfg_.getFrameBuffer) return cfg_.getFrameBuffer(cfg_.frameBufferCtx);
  return cfg_.frameBuffer;
}

// ---- Output ------------------------------------------------------------------------

void P4Shot::writeAll(const uint8_t* d, size_t n) {
  size_t done = 0;
  while (done < n) {
    size_t w = write_(writeCtx_, d + done, n - done);
    if (w == 0) break;   // the port gave up; drop the rest rather than hang
    done += w;
  }
}

void P4Shot::queue(const char* s) {
  size_t n = strlen(s);
  if (deferredLen_ + n <= sizeof deferred_) {
    memcpy(deferred_ + deferredLen_, s, n);
    deferredLen_ += n;
  }
}

void P4Shot::reply(const char* s) {
  if (busy()) queue(s);   // text in the middle of the pixels would corrupt them
  else writeAll(reinterpret_cast<const uint8_t*>(s), strlen(s));
}

// ---- Screenshots ---------------------------------------------------------------------

bool P4Shot::startScreenshot() {
  Guard g(lock_);
  if (busy()) return false;
  const uint8_t* fb = static_cast<const uint8_t*>(frameBuffer());
  if (!fb) {
    reply("ERR no frame buffer\n");
    return false;
  }
  const size_t bytes = size_t(cfg_.width) * cfg_.height * bytesPerPixel(cfg_.format);
  src_ = fb;
  if (cfg_.snapshot) {
    snap_ = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (snap_) {
      memcpy(snap_, fb, bytes);   // one clean frame; a few ms for 1024x600
      src_ = snap_;
    }
  }
  int n = snprintf(reinterpret_cast<char*>(out_), sizeof out_, "SHOT %u %u %s\n", cfg_.width,
                   cfg_.height, formatName(cfg_.format));
  outLen_ = size_t(n);
  outPos_ = 0;
  pixel_ = 0;
  state_ = State::Pixels;
  return true;
}

bool P4Shot::sendScreenshot() {
  Guard g(lock_);
  if (!busy() && !startScreenshot()) return false;
  pump(SIZE_MAX, true);
  return true;
}

// Run-length encoding: [count 1..255][pixel bytes as stored in the frame buffer]
void P4Shot::encodeMore() {
  outLen_ = outPos_ = 0;
  if (state_ != State::Pixels) return;
  const uint8_t bpp = bytesPerPixel(cfg_.format);
  const uint32_t total = uint32_t(cfg_.width) * cfg_.height;
  while (pixel_ < total && outLen_ + 1 + bpp <= sizeof out_) {
    const uint8_t* p = src_ + size_t(pixel_) * bpp;
    uint32_t run = 1;
    while (pixel_ + run < total && run < 255 && memcmp(p, p + size_t(run) * bpp, bpp) == 0) ++run;
    out_[outLen_++] = uint8_t(run);
    for (uint8_t k = 0; k < bpp; ++k) out_[outLen_++] = p[k];
    pixel_ += run;
  }
  static const char kEnd[] = "\nEND\n";
  if (pixel_ >= total && outLen_ + sizeof kEnd - 1 <= sizeof out_) {
    memcpy(out_ + outLen_, kEnd, sizeof kEnd - 1);
    outLen_ += sizeof kEnd - 1;
    state_ = State::Done;
  }
}

void P4Shot::finishShot() {
  if (snap_) heap_caps_free(snap_);
  snap_ = nullptr;
  src_ = nullptr;
  outLen_ = outPos_ = 0;
  state_ = State::Idle;
  if (deferredLen_) {
    size_t n = deferredLen_;
    deferredLen_ = 0;
    writeAll(reinterpret_cast<const uint8_t*>(deferred_), n);
  }
}

// Sends up to `budget` bytes. With wait=false it only sends what the port can
// take right now (if it can tell us), so it returns quickly.
size_t P4Shot::pump(size_t budget, bool wait) {
  size_t sent = 0;
  while (busy() && sent < budget) {
    if (outPos_ == outLen_) {
      if (state_ == State::Done) {
        finishShot();
        break;
      }
      encodeMore();
      continue;
    }
    size_t n = outLen_ - outPos_;
    if (n > budget - sent) n = budget - sent;
    if (!wait && space_) {
      size_t room = space_(writeCtx_);
      if (room == 0) {
        if (++zeroSpaceCalls_ < kZeroSpaceLimit) break;
        room = kBlindPiece;   // the port may not report its space at all
      }
      zeroSpaceCalls_ = 0;
      if (n > room) n = room;
    }
    size_t w = write_(writeCtx_, out_ + outPos_, n);
    if (w == 0) {
      if (wait) finishShot();   // the port gave up: abandon rather than hang
      break;
    }
    outPos_ += w;
    sent += w;
    if (!wait && space_ && w < n) break;   // port is full for now
  }
  return sent;
}

}  // namespace p4shot
