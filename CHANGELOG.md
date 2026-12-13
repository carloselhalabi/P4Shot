# Changelog

All notable changes to this project are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/).

## [1.0.0] - 2026-12-13

### Added
- `P4Shot` firmware library for Arduino-ESP32 3.x (Arduino IDE and PlatformIO)
  and ESP-IDF (as a component).
- Screenshots of the esp_lcd DPI frame buffer, RGB565 and RGB888, run-length
  encoded. A frame buffer pointer or callback can be used instead of a DPI panel.
- Non-blocking capture: the frame is copied to PSRAM, then sent a piece at a
  time from `poll()`/`update()`, so the loop, LVGL and touch keep running.
  Replies that arrive meanwhile are held until the picture ends.
  `sendScreenshot()` keeps the blocking behavior for those who want it.
- Optional FreeRTOS task (`startTask()`) that reads commands and sends
  screenshots on its own core, so the transfer doesn't depend on loop timing.
- Pretend taps from the PC (`tap X Y [ms]`), with a plain callback or the
  `P4Shot_lvgl.h` helper for LVGL 8/9.
- `info` command and configurable command words.
- `p4shot` PC tool (Python 3.8+, pyserial): port auto-detection, environment
  variable defaults, `--tap`, `--count`/`--interval`, PNG output with no extra
  libraries.
- The PC tool resends a command once if the board doesn't answer within 2 s
  (a board that was just reset or flashed misses the first command).
- Example for the Elecrow CrowPanel Advanced 10.1" (ESP32-P4).
- Unit tests for the decoder, PNG writer and settings.
