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
$ python host/p4shot.py -p COM4 --tap 450 200 -o tap.png
p4shot: COM4 at 115200 baud
  receiving... 100%  (28922 bytes)
saved tap.png (1024x600 RGB565, 2.6 s)
```

![Screenshot of the CrowPanel example with four white squares from taps](docs/crowpanel-test-pattern.png)

*A real capture from the CrowPanel example: color bars, and a white square for
each tap the PC sent. The bottom-left square came from a tap sent while the
previous screenshot was still being transferred.*

## Contents

- [Requirements](#requirements)
- [Install](#install)
- [Firmware quick start](#firmware-quick-start)
- [Non-blocking capture](#non-blocking-capture)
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
lib_deps = https://github.com/carloselhalabi/P4Shot.git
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
  Serial.setTxBufferSize(16384);   // before begin(): lets screenshots go out in the background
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
  shot.poll();       // reads commands, sends the next piece of a screenshot
  // ... the rest of your loop: it keeps running during a screenshot ...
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

If you do that, call `shot.update()` every loop so a screenshot in progress keeps
going. Or keep `poll()` and receive the other lines with `shot.onOtherLine(fn)`.

**ESP-IDF:** pass a write function instead of a Stream, and feed it the bytes you
receive:

```cpp
static size_t usbWrite(void*, const uint8_t* d, size_t n) {
  return usb_serial_jtag_write_bytes(d, n, pdMS_TO_TICKS(20));
}

P4Shot shot;
shot.begin(cfg, usbWrite);
// in your task's loop:
uint8_t buf[64];
int n = usb_serial_jtag_read_bytes(buf, sizeof buf, 0);
if (n > 0) shot.feed(buf, n);
shot.update();   // sends the next piece of a screenshot in progress
```

## Non-blocking capture

A screenshot takes seconds to send over a serial link, so P4Shot never sends it
in one go. When the `shot` command arrives:

1. It copies the frame buffer into PSRAM (`cfg.snapshot`, on by default). This
   takes a few milliseconds and gives you one clean frame, even if the screen
   changes during the transfer. It needs `width x height x bytes per pixel` of
   free PSRAM, for example 1.2 MB for 1024x600 RGB565. If that much isn't free,
   it sends the live frame buffer instead, which can tear if the screen changes.
2. Each `poll()` (or `update()`) call then encodes and sends the next piece and
   returns. It sends only what the port can take without waiting (Arduino
   streams report this with `availableForWrite()`), and at most
   `cfg.maxBytesPerUpdate` bytes (default 1024).

So your `loop()`, LVGL and touch keep working during the transfer. Taps sent
during a screenshot take effect at once.

To get the most out of it:

- **Give the UART a big transmit buffer:** call `Serial.setTxBufferSize(16384)`
  before `Serial.begin()`. P4Shot then drops a piece into the buffer and returns
  immediately, and the driver sends it in the background. With the default tiny
  buffer it still works, but moves fewer bytes per loop, so the transfer is slower.
- **Call `poll()` often:** the transfer only moves forward when you call it. At
  115200 baud, calling it every 5 to 10 ms is plenty.
- **Don't print to the same port during a screenshot.** Anything else written
  there lands in the middle of the picture data and corrupts it. Check
  `shot.busy()` before logging, or log to another port:

  ```cpp
  if (!shot.busy()) Serial.println("status: ok");
  ```

  P4Shot's own replies (`TAP`, `info`, errors) are held back until the picture
  is finished.
- **Without a space function** (ESP-IDF with only a `WriteFn`), each `update()`
  may wait until up to `maxBytesPerUpdate` bytes are written. At 115200 baud,
  1024 bytes take about 90 ms, so lower it (for example to 128) if your loop
  must stay snappy, or pass a `WriteSpaceFn` to `begin()`.

### Option: a background task

If your loop is slow or irregular (long LVGL redraws, blocking sensor reads),
let a FreeRTOS task do the work instead:

```cpp
shot.begin(cfg, Serial);
shot.startTask(0);       // core 0; Arduino's loop() runs on core 1
// ...and don't call shot.poll() in loop() any more
```

The task reads the commands, starts screenshots and sends them, so the transfer
speed no longer depends on how often your loop runs. Things to know:

- `startTask(core, priority, stackBytes)` defaults to core 0, priority 2 and a
  4 KB stack. Pass `-1` as the core to let FreeRTOS choose.
- `onTap` and `onOtherLine` callbacks then run in the task, not in `loop()`.
  Keep them short and don't call LVGL from them (LVGL is not thread-safe).
  `tapActive()` and `p4shot::lvglTap()` are safe to call from your LVGL code.
- Without a Stream (ESP-IDF), keep calling `feed()` from your receive code; the
  task does the `update()` part. A `feed()` may then wait while the task writes
  one piece (up to `maxBytesPerUpdate` bytes) if you gave no `WriteSpaceFn`.
- The rule about not printing to the port during a screenshot still applies.

`sendScreenshot()` is still there if you want the old behavior: it sends the
whole picture before returning, and your loop and touch stop meanwhile.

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
  moves about 11.5 KB/s, so the time is roughly the encoded size divided by
  11.5 KB/s. Run-length encoding makes flat UI areas very small: the CrowPanel
  test pattern (1024x600) encodes to 29 KB and was measured at 2.6 s. Busier
  screens with gradients, photos or anti-aliased text encode larger and take
  longer, up to about 3.7 MB for 1024x600 RGB565 in the worst case (over
  5 minutes). The PC tool prints the byte count and the time of every capture.
  Faster options:
  - Raise the baud rate on both sides (`Serial.begin(460800)` and `-b 460800`,
    or `P4SHOT_BAUD=460800`). That moves bytes four times faster, so every
    capture takes about a quarter of the time. Check what your USB-serial chip
    handles reliably: the CH340 on the CrowPanel works at 460800 but drops bytes
    at 921600.
  - Use native USB (USB Serial/JTAG or USB CDC). The baud setting is ignored there
    and transfers run at USB speed.
- **The board keeps running while sending.** See
  [Non-blocking capture](#non-blocking-capture). Just keep other output off the
  port until `shot.busy()` is false.

## Protocol

Plain text commands, one per line, ending in `\n` (`\r\n` is fine too). The
board ignores lines it doesn't know, so P4Shot can share a port with your own
log output and commands.

| PC sends | Board answers |
| --- | --- |
| `shot` | `SHOT <w> <h> <format>\n`, then the pixel data, then `\nEND\n` |
| `tap <x> <y> [ms]` | `TAP <x> <y> <ms>\n`. A pretend touch is reported at x, y for ms milliseconds (default 150, max 60000). |
| `info` | `P4SHOT <version> <w> <h> <format>\n` |
| a bad request | `ERR <reason>\n`, such as `ERR no frame buffer`, or `ERR busy` for `shot` while one is being sent |

The command words `shot`, `tap` and `info` can be changed in `Config`.

Commands that arrive while a screenshot is being sent are handled at once (a tap
starts immediately), but their replies are sent after `END`, so they never mix
with the pixel data.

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
| `snapshot` | Copy the frame to PSRAM before sending, for a clean picture. Default true. |
| `maxBytesPerUpdate` | Most bytes sent per `poll()`/`update()` call. Default 1024. |
| `defaultTapMs` | Tap length when the PC gives none. Default 150. |

`P4Shot` methods:

| Method | What it does |
| --- | --- |
| `begin(cfg, stream)` | Arduino: answer on this Stream. Returns false if the size is missing. |
| `begin(cfg, writeFn, ctx, spaceFn)` | Any framework: answer through this function. `spaceFn` (optional) says how many bytes it can take without waiting. |
| `poll()` | Arduino: read and handle waiting bytes from the Stream, then `update()`. Returns quickly. Does nothing once a task runs. |
| `startTask(core, prio, stack)` | Do the work in a FreeRTOS task instead of `poll()`/`update()`. |
| `taskRunning()` | True once `startTask()` succeeded. |
| `update()` | Send the next piece of a screenshot in progress. `poll()` calls it for you. |
| `feed(data, len)`, `feed(c)` | Hand over received bytes yourself. |
| `handleLine(line)` | Handle one line. Returns true if it was a P4Shot command. |
| `startScreenshot()` | Start a screenshot from your own code (for example on a button press); `poll()`/`update()` sends it. |
| `sendScreenshot()` | Send a whole screenshot before returning. Blocks your loop: prefer `startScreenshot()`. |
| `busy()` | True while a screenshot is being sent. Don't print to the port meanwhile. |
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
| `pixel data runs past the end of the screen` | Something else printed to the port during the screenshot (your own `Serial.print`, ESP-IDF log output, another task). Guard it with `if (!shot.busy())` or log to another port. Otherwise bytes were lost on the way: try a lower baud rate or another cable. |
| The screenshot is very slow | `poll()` isn't called often enough, or the UART transmit buffer is tiny. Call `Serial.setTxBufferSize(16384)` before `Serial.begin()`. |
| `ERR busy` | A `shot` arrived while the previous one was still being sent. Wait for it to finish. |
| The picture tears even with `snapshot` on | There wasn't enough free PSRAM for the copy, so the live buffer was sent. Free some PSRAM, or accept tearing. |
| The first command right after flashing gets no answer | Opening the port can reset some boards, so they miss the first command while they boot. `p4shot` resends a command once if nothing comes back within 2 s, which covers this. |
| The board resets when `p4shot` starts | Your USB-serial adapter may pulse reset on open regardless of DTR/RTS. Some Linux drivers do this; try `stty -F /dev/ttyUSB0 -hupcl` once. |
| Colors are wrong (red and blue swapped) | Use `--swap-rb`, and check that `cfg.format` matches the panel's pixel format. |
| The picture is garbled or sheared | `width`/`height` don't match the panel, or the format is wrong (RGB565 vs RGB888). |
| The picture shows an old frame | With several DPI frame buffers, set `dpiBufferIndex` or `getFrameBuffer` to the buffer being shown. |
| Taps do nothing | Without LVGL, register `onTap()` or check `tapActive()`. With LVGL, call `p4shot::lvglTap()` first in your touch read callback. Coordinates are in screen pixels; a rotated display may need them swapped. |

## Tested boards

| Board | Chip | Panel | Format | Link | Result |
| --- | --- | --- | --- | --- | --- |
| Elecrow CrowPanel Advanced 10.1" | ESP32-P4 rev 1.3 | EK79007, 1024x600, 2-lane MIPI-DSI | RGB565 | CH340, 115200 baud | Works, in both loop and task mode: screenshots (test pattern, 29 KB, 2.6 s at full link speed), taps, and a tap during a capture (it took effect at once, the picture stayed clean, the reply followed `END`) |

Tested 2026-12-13 with Arduino-ESP32 3.x from pioarduino 55.03.35.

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
