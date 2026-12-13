// P4Shot - see P4Shot.h and README.md. Copyright (c) 2026 The P4Shot contributors. MIT License, see LICENSE.
#include "P4Shot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_timer.h>

namespace p4shot {

static uint32_t nowMs() { return uint32_t(esp_timer_get_time() / 1000); }

const char* formatName(PixelFormat f) { return f == PixelFormat::RGB888 ? "RGB888" : "RGB565"; }

bool P4Shot::begin(const Config& cfg, WriteFn write, void* writeCtx) {
  cfg_ = cfg;
  write_ = write;
  writeCtx_ = writeCtx;
  lineLen_ = 0;
  outLen_ = 0;
  return write_ != nullptr && cfg_.width > 0 && cfg_.height > 0;
}

#ifdef ARDUINO
static size_t streamWrite(void* ctx, const uint8_t* data, size_t len) {
  return static_cast<Stream*>(ctx)->write(data, len);
}

bool P4Shot::begin(const Config& cfg, Stream& io) {
  stream_ = &io;
  return begin(cfg, streamWrite, &io);
}

void P4Shot::poll() {
  if (!stream_) return;
  while (stream_->available() > 0) {
    int c = stream_->read();
    if (c < 0) break;
    feed(char(c));
  }
}
#endif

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
  while (*line == ' ') ++line;
  const char* args;
  char buf[64];

  if ((args = matchWord(line, cfg_.shotCommand)) && *args == 0) {
    sendScreenshot();
    return true;
  }
  if ((args = matchWord(line, cfg_.infoCommand)) && *args == 0) {
    snprintf(buf, sizeof buf, "P4SHOT %s %u %u %s\n", P4SHOT_VERSION, cfg_.width, cfg_.height,
             formatName(cfg_.format));
    print(buf);
    flushOut();
    return true;
  }
  if ((args = matchWord(line, cfg_.tapCommand))) {
    int x, y, ms = cfg_.defaultTapMs;
    int got = sscanf(args, "%d %d %d", &x, &y, &ms);
    if (got < 2 || x < 0 || y < 0 || x >= cfg_.width || y >= cfg_.height || ms <= 0 || ms > 60000) {
      print("ERR tap needs X Y [ms] inside the screen\n");
      flushOut();
      return true;
    }
    tapX_ = uint16_t(x);
    tapY_ = uint16_t(y);
    tapUntilMs_ = nowMs() + uint32_t(ms);
    tapPending_ = true;
    if (tapFn_) tapFn_(tapCtx_, tapX_, tapY_, uint16_t(ms));
    snprintf(buf, sizeof buf, "TAP %d %d %d\n", x, y, ms);
    print(buf);
    flushOut();
    return true;
  }
  return false;
}

bool P4Shot::tapActive(uint16_t& x, uint16_t& y) const {
  if (!tapPending_ || int32_t(nowMs() - tapUntilMs_) >= 0) return false;
  x = tapX_;
  y = tapY_;
  return true;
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

void P4Shot::put(uint8_t b) {
  out_[outLen_++] = b;
  if (outLen_ == sizeof out_) flushOut();
}

void P4Shot::flushOut() {
  size_t done = 0;
  while (done < outLen_) {
    size_t n = write_(writeCtx_, out_ + done, outLen_ - done);
    if (n == 0) break;   // the port gave up; drop the rest rather than hang
    done += n;
  }
  outLen_ = 0;
}

void P4Shot::print(const char* s) {
  while (*s) put(uint8_t(*s++));
}

bool P4Shot::sendScreenshot() {
  const uint8_t* fb = static_cast<const uint8_t*>(frameBuffer());
  if (!fb) {
    print("ERR no frame buffer\n");
    flushOut();
    return false;
  }
  char head[48];
  snprintf(head, sizeof head, "SHOT %u %u %s\n", cfg_.width, cfg_.height, formatName(cfg_.format));
  print(head);

  // Run-length encoding: [count 1..255][pixel bytes as stored in the frame buffer]
  const uint8_t bpp = bytesPerPixel(cfg_.format);
  const uint32_t total = uint32_t(cfg_.width) * cfg_.height;
  uint32_t i = 0;
  while (i < total) {
    const uint8_t* p = fb + size_t(i) * bpp;
    uint32_t run = 1;
    while (i + run < total && run < 255 && memcmp(p, p + size_t(run) * bpp, bpp) == 0) ++run;
    put(uint8_t(run));
    for (uint8_t k = 0; k < bpp; ++k) put(p[k]);
    i += run;
  }
  print("\nEND\n");
  flushOut();
  return true;
}

}  // namespace p4shot
