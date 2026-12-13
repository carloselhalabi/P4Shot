# P4Shot

Take screenshots of an ESP32-P4 screen from your PC over USB, and send it fake taps.

P4Shot has two parts:

- **A firmware library** (`src/`) for Arduino-ESP32 3.x or ESP-IDF. It reads the
  frame buffer of a MIPI-DSI panel driven by ESP-IDF's `esp_lcd` DPI driver and
  streams it over a serial port.
- **A PC tool** (`host/p4shot.py`) that asks for a screenshot and saves it as a PNG.

It is handy for documentation, bug reports, and automated UI checks
("tap here, then check the screen"). It needs no camera, no extra wiring, and no
board-specific code: you give it the panel handle and the screen size.

```
$ python host/p4shot.py -p COM4 --tap 120 570 -o settings.png
p4shot: COM4 at 115200 baud
  receiving... 100%  (104355 bytes)
saved settings.png (1024x600 RGB565, 9.2 s)
```

## Contents

- [Requirements](#requirements)
- [Install](#install)
- [Firmware quick start](#firmware-quick-start)
- [Using it with LVGL](#using-it-with-lvgl)
- [The PC tool](#the-pc-tool)
- [Environment variables](#environment-variables)
- [USB and serial notes](#usb-and-serial-notes)
- [Protocol](#protocol)
- [Library reference](#library-reference)
- [Troubleshooting](#troubleshooting)
- [Tested boards](#tested-boards)
- [Running the tests](#running-the-tests)
- [License](#license)

## Requirements

**Board**

- An ESP32-P4 board with a MIPI-DSI screen that your firmware drives through
  ESP-IDF's `esp_lcd` DPI driver (`esp_lcd_new_panel_dpi()`). Most P4 board
  vendor examples do this, including ones that use LVGL or `esp_lvgl_port`.
- Pixel format RGB565 (16-bit) or RGB888 (24-bit).
- A serial link to the PC: a USB-serial chip (CH340, CP210x), the P4's USB
  Serial/JTAG port, or USB CDC. Anything that is an Arduino `Stream`, or anything
  you can write bytes to in ESP-IDF.
- Other frame buffers work too (for example an ESP32-S3 RGB panel): pass a
  pointer or a callback instead of a DPI panel. See [Library reference](#library-reference).

**Firmware toolchain** (one of)

- Arduino-ESP32 **3.x** (ESP-IDF 5.3 or later underneath). Use Arduino IDE 2,
  or PlatformIO with the [pioarduino](https://github.com/pioarduino/platform-espressif32)
  platform, because the stock PlatformIO `espressif32` platform does not ship
  Arduino-ESP32 3.x for the P4.
- ESP-IDF **5.3 or later**, using this folder as a component.

**PC**

- Python **3.8** or later.
- [pyserial](https://pypi.org/project/pyserial/) (`python -m pip install pyserial`).
  Nothing else: the PNG is written with Python's standard library.
- Windows, macOS or Linux.

## Install

**Arduino IDE:** download this repository as a ZIP and use
*Sketch > Include Library > Add .ZIP Library*, or copy the folder into
`Documents/Arduino/libraries/P4Shot`.

**PlatformIO:** add it to `lib_deps` in `platformio.ini`:

```ini
lib_deps = https://github.com/OWNER/p4-screenshot.git
```

**ESP-IDF:** copy or clone this folder into your project's `components/`
directory, then `#include "P4Shot.h"`.

**PC tool:** run `python host/p4shot.py` straight from the repository, or install
it to get a `p4shot` command:

```
python -m pip install .
```

## Firmware quick start

Arduino-ESP32 3.x, after your own code has created the DPI panel:

```cpp
#include <Arduino.h>
#include <P4Shot.h>

P4Shot shot;
esp_lcd_panel_handle_t panel;   // created by your screen setup code

void setup() {
  Serial.begin(115200);
  // ... start your screen here, so that `panel` is valid ...

  p4shot::Config cfg;
  cfg.width = 1024;                         // your screen size
  cfg.height = 600;
  cfg.format = p4shot::PixelFormat::RGB565; // same as dpi.pixel_format
  cfg.dpiPanel = panel;
  shot.begin(cfg, Serial);                  // any Stream works
}

void loop() {
  shot.poll();       // reads commands from Serial and answers them
  // ... the rest of your loop ...
}
```

A complete example that builds for the Elecrow CrowPanel Advanced 10.1" is in
[`examples/CrowPanel10_TestPattern`](examples/CrowPanel10_TestPattern). It draws
color bars, and draws a white square wherever you `tap`. To use it on another
board, replace `crowpanel10_display.h` with your board's screen setup.

Build it with PlatformIO from the example folder:

```
cd examples/CrowPanel10_TestPattern
pio run -t upload
```

**Already reading Serial for your own commands?** Don't call `poll()`. Give
P4Shot each complete line instead, and it tells you whether the line was its own:

```cpp
if (!shot.handleLine(line)) {
  // not a P4Shot command: handle it yourself
}
```

Or keep `poll()` and receive the other lines with `shot.onOtherLine(fn)`.

**ESP-IDF:** pass a write function instead of a Stream, and feed it the bytes you
receive:

```cpp
static size_t usbWrite(void*, const uint8_t* d, size_t n) {
  return usb_serial_jtag_write_bytes(d, n, portMAX_DELAY);
}

P4Shot shot;
shot.begin(cfg, usbWrite);
// in your receive task:
uint8_t buf[64];
int n = usb_serial_jtag_read_bytes(buf, sizeof buf, pdMS_TO_TICKS(20));
if (n > 0) shot.feed(buf, n);
```

## Using it with LVGL

P4Shot reads the panel's own frame buffer, so it captures exactly what is on the
glass, whatever draws it. Screenshots need nothing LVGL-specific.

For taps, include the helper and call it first in your touch read callback:

```cpp
#include <P4Shot_lvgl.h>

static void touchRead(lv_indev_t* indev, lv_indev_data_t* data) {
  if (p4shot::lvglTap(shot, data)) return;   // the PC is tapping
  // ... read your real touch controller ...
}
```

Without LVGL, use a callback (`shot.onTap(fn)`) or check
`shot.tapActive(x, y)` in your own touch code.

LVGL with `LV_DISPLAY_RENDER_MODE_DIRECT` or `FULL` and two DPI frame buffers
swaps buffers every frame. Set `cfg.dpiBufferIndex` to the buffer being shown,
or use `cfg.getFrameBuffer` to return the front buffer.

## The PC tool

```
python host/p4shot.py [options]
```

| Option | What it does |
| --- | --- |
| `-p`, `--port PORT` | Serial port, such as `COM4` or `/dev/ttyUSB0`. Default: `P4SHOT_PORT`, or the only port on the computer. |
| `-b`, `--baud N` | Baud rate. Must match `Serial.begin()`. Default: `P4SHOT_BAUD` or 115200. |
| `-o`, `--out FILE` | Output PNG. `{n}` in the name becomes the shot number. Default: `P4SHOT_OUT` or `shot.png`. |
| `-t`, `--timeout S` | Seconds to wait for the board to answer or keep sending. Default: `P4SHOT_TIMEOUT` or 10. |
| `--tap X Y` | Pretend to tap at X, Y before each screenshot. |
| `--tap-ms MS` | How long the tap lasts. Default: the firmware's (150 ms). |
| `--settle S` | Seconds to wait after the tap so the screen can redraw. Default 0.8. |
| `-n`, `--count N` | Take N screenshots. Files are numbered `shot_001.png`, `shot_002.png`, and so on. |
| `-i`, `--interval S` | Seconds from the start of one screenshot to the next. Default: back to back. |
| `--info` | Print the board's screen size, pixel format and P4Shot version, then exit. |
| `--swap-rb` | Swap red and blue, if colors come out wrong. |
| `--char-delay S` | Pause between command bytes. Default 0.01. Use 0 to send each command at once. |
| `-q`, `--quiet` | No progress output. |

Examples:

```
python host/p4shot.py                                   # one shot, auto port, shot.png
python host/p4shot.py -p /dev/ttyUSB0 -o home.png
python host/p4shot.py --tap 512 300 -o after_tap.png
python host/p4shot.py -n 20 -i 5 -o "run/frame_{n}.png" # 20 shots, every 5 s
python host/p4shot.py --info
```

The tool exits with code 0 on success, 1 on an error (with a one-line reason),
and 130 if you press Ctrl+C.

## Environment variables

Set these so you don't have to repeat options. Command-line options always win.

| Variable | Meaning | Default |
| --- | --- | --- |
| `P4SHOT_PORT` | Serial port | the only port found |
| `P4SHOT_BAUD` | Baud rate | `115200` |
| `P4SHOT_OUT` | Output file | `shot.png` |
| `P4SHOT_TIMEOUT` | Seconds to wait for the board | `10` |

PowerShell: `$env:P4SHOT_PORT = "COM4"`. Bash: `export P4SHOT_PORT=/dev/ttyUSB0`.

## USB and serial notes

- **Auto-reset.** On boards with a USB-serial chip, the DTR and RTS lines are
  wired to the ESP32's reset and boot pins. Many programs raise them when they
  open the port, which reboots the board. `p4shot` keeps both low, so the board
  keeps running and you capture the screen as it is.
- **Lost bytes.** On a CH340 we saw the first bytes of a command go missing when
  the whole command arrived at once. `p4shot` sends commands one byte at a time
  with a 10 ms gap (`--char-delay`). Commands are short, so this costs well under
  a tenth of a second. Try `--char-delay 0` if your link is reliable.
- **One program per port.** Close the Arduino serial monitor, `pio device monitor`
  or any other terminal before running `p4shot`.
- **Speed.** The transfer time is set by the link. At 115200 baud a serial link
  moves about 11.5 KB/s. Run-length encoding makes flat UI areas very small, so a
  typical 1024x600 UI takes about 9 s, while a photo-like screen can take much
  longer (worst case about 3.7 MB for 1024x600 RGB565, over 5 minutes). Faster
  options:
  - Raise the baud rate on both sides (`Serial.begin(460800)` and `-b 460800`).
    Check what your USB-serial chip handles reliably.
  - Use native USB (USB Serial/JTAG or USB CDC). The baud setting is ignored there
    and transfers run at USB speed.
- **The board is busy while sending.** `sendScreenshot()` blocks until the last
  byte is written, so your loop and the UI pause for the transfer. The frame
  buffer can change while it is read, so animations can tear in the picture.

## Protocol

Plain text commands, one per line, ending in `\n` (`\r\n` is fine too). The
board ignores lines it doesn't know, so P4Shot can share a port with your own
log output and commands.

| PC sends | Board answers |
| --- | --- |
| `shot` | `SHOT <w> <h> <format>\n`, then the pixel data, then `\nEND\n` |
| `tap <x> <y> [ms]` | `TAP <x> <y> <ms>\n`. A pretend touch is reported at x, y for ms milliseconds (default 150, max 60000). |
| `info` | `P4SHOT <version> <w> <h> <format>\n` |
| a bad request | `ERR <reason>\n`, such as `ERR no frame buffer` |

The command words `shot`, `tap` and `info` can be changed in `Config`.

**Pixel data.** `<format>` is `RGB565` or `RGB888`. Pixels are sent row by row
from the top left, as runs:

```
[count] [pixel bytes]   [count] [pixel bytes]   ...
```

- `count` is one byte, 1 to 255: how many pixels in a row have this value. Longer
  runs are split.
- The pixel bytes are copied straight from the frame buffer:
  - RGB565: 2 bytes, the 16-bit value little-endian (low byte first). Bits 15-11
    red, 10-5 green, 4-0 blue.
  - RGB888: 3 bytes in memory order, which is blue, green, red for ESP-IDF and
    LVGL.
- The runs add up to exactly `w * h` pixels. Then comes `\nEND\n`.

There is no checksum. A dropped byte shifts every following run, which usually
makes the counts overshoot `w * h` and the PC tool report an error.

Firmware from before this library (the CrowPanel bench firmware) sends
`SHOT <w> <h>` without a format. The PC tool treats that as RGB565.

## Library reference

`p4shot::Config` fields:

| Field | Meaning |
| --- | --- |
| `width`, `height` | Screen size in pixels. Required. |
| `format` | `PixelFormat::RGB565` (default) or `PixelFormat::RGB888`. Must match the panel. |
| `dpiPanel` | The `esp_lcd_panel_handle_t` from `esp_lcd_new_panel_dpi()`. |
| `dpiBufferIndex` | Which DPI frame buffer to read, 0 to 2. Default 0. |
| `frameBuffer` | Instead of `dpiPanel`: a fixed frame buffer address. |
| `getFrameBuffer`, `frameBufferCtx` | Instead of either: a function that returns the frame buffer to read. |
| `shotCommand`, `tapCommand`, `infoCommand` | Command words. Defaults `shot`, `tap`, `info`. |
| `defaultTapMs` | Tap length when the PC gives none. Default 150. |

`P4Shot` methods:

| Method | What it does |
| --- | --- |
| `begin(cfg, stream)` | Arduino: answer on this Stream. Returns false if the size is missing. |
| `begin(cfg, writeFn, ctx)` | Any framework: answer through this function. |
| `poll()` | Arduino: read and handle waiting bytes from the Stream. |
| `feed(data, len)`, `feed(c)` | Hand over received bytes yourself. |
| `handleLine(line)` | Handle one line. Returns true if it was a P4Shot command. |
| `sendScreenshot()` | Send a screenshot now (for example on a button press). |
| `onTap(fn, ctx)` | Called with x, y and ms when the PC taps. |
| `tapActive(x, y)` | True while a pretend tap is in progress. |
| `onOtherLine(fn, ctx)` | Receives lines that are not P4Shot commands. |

## Troubleshooting

| What you see | What to check |
| --- | --- |
| `no serial port found` | Is the board plugged in with a data cable? Is the USB-serial driver (CH340, CP210x) installed? |
| `more than one serial port` | Pick one with `-p` or `P4SHOT_PORT`. The message lists the ports. |
| `can't open COM4: ... Access is denied` | Another program has the port open. Close the serial monitor. On Linux, add yourself to the `dialout` group. |
| `no SHOT reply from the board` | The firmware doesn't call `shot.poll()` (or `handleLine`), the baud rate differs, the command words were changed, or the board is stuck. Try `--info`. Open a serial monitor and type `shot` to see what the board does. |
| `board says: ERR no frame buffer` | `dpiPanel` is not set, or the screen failed to start. |
| `the board stopped sending in the middle of the picture` | The link dropped bytes or the board rebooted. Try a lower baud rate, another cable, a longer `--timeout`. |
| `pixel data runs past the end of the screen` | Bytes were lost or corrupted on the way. Same fixes as above. Also check that nothing else prints to the same port during a screenshot (log output from another task). |
| The board resets when `p4shot` starts | Your USB-serial adapter may pulse reset on open regardless of DTR/RTS. Some Linux drivers do this; try `stty -F /dev/ttyUSB0 -hupcl` once. |
| Colors are wrong (red and blue swapped) | Use `--swap-rb`, and check that `cfg.format` matches the panel's pixel format. |
| The picture is garbled or sheared | `width`/`height` don't match the panel, or the format is wrong (RGB565 vs RGB888). |
| The picture shows an old frame | With several DPI frame buffers, set `dpiBufferIndex` or `getFrameBuffer` to the buffer being shown. |
| Taps do nothing | Without LVGL, register `onTap()` or check `tapActive()`. With LVGL, call `p4shot::lvglTap()` first in your touch read callback. Coordinates are in screen pixels; a rotated display may need them swapped. |

## Tested boards

| Board | Chip | Panel | Format | Link | Result |
| --- | --- | --- | --- | --- | --- |
| Elecrow CrowPanel Advanced 10.1" | ESP32-P4 rev 1.3 | EK79007, 1024x600, 2-lane MIPI-DSI | RGB565 | CH340, 115200 baud | Works: screenshots and taps |

RGB888 and the ESP-IDF component path build but have not been tried on hardware
yet. Reports for other boards are welcome: open an issue or a pull request that
adds a row.

## Running the tests

The PC-side tests need neither a board nor pyserial:

```
python -m unittest discover -s host -v
```

They cover RGB565/RGB888 decoding, run splitting, malformed data, the PNG writer
(read back and CRC-checked), header parsing, a full exchange with a fake board,
and the option and environment variable handling.

## License

[MIT](LICENSE). You can use P4Shot in any project, open source or commercial.
Keep the copyright and license notice with the source.
