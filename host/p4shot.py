#!/usr/bin/env python3
"""
p4shot - save what an ESP32-P4 screen shows as a PNG, over a serial port.

The board must run firmware that uses the P4Shot library (see README.md).

    p4shot                         one screenshot, port auto-detected, shot.png
    p4shot -p COM4 -o main.png     pick the port and the file name
    p4shot --tap 120 570           pretend-tap X Y first, then take the shot
    p4shot --count 10 --interval 2 ten screenshots, two seconds apart
    p4shot --info                  print the screen size and pixel format

Defaults can come from environment variables (command-line options win):
    P4SHOT_PORT     serial port, e.g. COM4 or /dev/ttyUSB0
    P4SHOT_BAUD     baud rate (default 115200; must match Serial.begin())
    P4SHOT_OUT      output file (default shot.png)
    P4SHOT_TIMEOUT  seconds to wait for the board (default 10)

Needs Python 3.8+ and pyserial. The PNG is written with the standard library.
MIT License, see LICENSE.
"""
import argparse
import os
import struct
import sys
import time
import zlib

__version__ = "1.0.0"

DEFAULT_BAUD = 115200
DEFAULT_OUT = "shot.png"
DEFAULT_TIMEOUT = 10.0
DEFAULT_CHAR_DELAY = 0.01


class P4ShotError(Exception):
    """A problem worth a clear one-line message (no traceback)."""


# ---- Decoding --------------------------------------------------------------------

def rgb565_to_rgb(lo, hi):
    """Two frame-buffer bytes (little-endian RGB565) to an (r, g, b) tuple, 0..255."""
    v = lo | (hi << 8)
    r, g, b = (v >> 11) & 0x1F, (v >> 5) & 0x3F, v & 0x1F
    # Scale to 0..255 so full white is 255, not 248
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


def decode_rle(data, width, height, fmt="RGB565", swap_rb=False):
    """
    Decodes the run-length encoded pixels of a SHOT reply into RGB bytes
    (3 bytes per pixel, row by row).

    Each run is [count 1..255] followed by one pixel as stored in the frame
    buffer: 2 bytes for RGB565 (little-endian), 3 for RGB888 (B, G, R).
    Raises P4ShotError if the data is short, too long or malformed.
    """
    fmt = fmt.upper()
    if fmt not in ("RGB565", "RGB888"):
        raise P4ShotError(f"unknown pixel format {fmt!r}")
    bpp = 2 if fmt == "RGB565" else 3
    step = bpp + 1
    total = width * height
    out = bytearray()
    pixels = 0
    pos = 0
    n = len(data)
    while pixels < total:
        if pos + step > n:
            raise P4ShotError(f"pixel data ended early: got {pixels} of {total} pixels")
        run = data[pos]
        if run == 0:
            raise P4ShotError(f"bad run length 0 at byte {pos}")
        if fmt == "RGB565":
            r, g, b = rgb565_to_rgb(data[pos + 1], data[pos + 2])
        else:
            b, g, r = data[pos + 1], data[pos + 2], data[pos + 3]
        if swap_rb:
            r, b = b, r
        if pixels + run > total:
            raise P4ShotError(f"pixel data runs past the end of the screen ({pixels + run} > {total})")
        out += bytes((r, g, b)) * run
        pixels += run
        pos += step
    return bytes(out), pos


def write_png(path, width, height, rgb):
    """Writes 8-bit RGB pixels to a PNG file using only zlib."""
    if len(rgb) != width * height * 3:
        raise ValueError("rgb size does not match width x height")

    def chunk(kind, payload):
        c = struct.pack(">I", len(payload)) + kind + payload
        return c + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)

    stride = width * 3
    raw = b"".join(b"\x00" + rgb[y * stride:(y + 1) * stride] for y in range(height))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def parse_shot_header(line):
    """'SHOT <w> <h> [format]' -> (w, h, format). Format defaults to RGB565."""
    parts = line.decode("ascii", "replace").split()
    if len(parts) < 3 or parts[0] != "SHOT":
        raise P4ShotError(f"unexpected header: {line!r}")
    try:
        w, h = int(parts[1]), int(parts[2])
    except ValueError:
        raise P4ShotError(f"unexpected header: {line!r}")
    if not (0 < w <= 8192 and 0 < h <= 8192):
        raise P4ShotError(f"unlikely screen size {w}x{h}")
    fmt = parts[3].upper() if len(parts) >= 4 else "RGB565"
    return w, h, fmt


# ---- Serial link -----------------------------------------------------------------

def find_port():
    """Returns the only serial port on this computer, or explains why it can't."""
    from serial.tools import list_ports
    ports = [p for p in list_ports.comports() if p.device]
    # Bluetooth serial ports on Windows/macOS are never the board
    ports = [p for p in ports if "bluetooth" not in (p.description or "").lower()]
    if len(ports) == 1:
        return ports[0].device
    if not ports:
        raise P4ShotError("no serial port found. Is the board plugged in, and its USB driver installed?")
    listing = "\n".join(f"  {p.device:12} {p.description}" for p in ports)
    raise P4ShotError("more than one serial port; pick one with -p or P4SHOT_PORT:\n" + listing)


class Link:
    def __init__(self, port, baud, timeout, char_delay):
        import serial
        self.timeout = timeout
        self.char_delay = char_delay
        s = serial.Serial()
        s.port = port
        s.baudrate = baud
        s.timeout = min(timeout, 1.0)
        # Keep DTR and RTS low: on boards with an auto-reset circuit (CH340,
        # CP210x) raising them resets the ESP32 when the port opens.
        s.dtr = False
        s.rts = False
        try:
            s.open()
        except serial.SerialException as e:
            raise P4ShotError(f"can't open {port}: {e}\n"
                              "Close any serial monitor that is using it, and check the port name.")
        self.s = s
        time.sleep(0.3)
        s.reset_input_buffer()

    def close(self):
        self.s.close()

    def send(self, text):
        # One byte at a time, with a short pause: some USB-serial chips (seen
        # on a CH340) lose bytes when a whole command arrives at once.
        data = (text + "\n").encode("ascii")
        if self.char_delay <= 0:
            self.s.write(data)
        else:
            for b in data:
                self.s.write(bytes([b]))
                time.sleep(self.char_delay)
        self.s.flush()

    def request(self, command, prefixes, what):
        """Sends a command and waits for its reply line. If nothing comes back
        within 2 s, sends it once more: a board that was just reset or flashed
        (opening the port can reset some boards) misses the first command while
        it boots."""
        self.send(command)
        return self.read_line_starting(prefixes, what, resend=command)

    def read_line_starting(self, prefixes, what, resend=None):
        """Skips the board's other output until a line starts with one of prefixes."""
        start = time.monotonic()
        deadline = start + self.timeout
        retry_at = start + min(2.0, self.timeout / 2) if resend else None
        while time.monotonic() < deadline:
            if retry_at is not None and time.monotonic() >= retry_at:
                retry_at = None
                self.send(resend)
            line = self.s.readline()
            if not line:
                continue
            line = line.strip(b"\r\n")
            if line.startswith(b"ERR"):
                raise P4ShotError("board says: " + line.decode("ascii", "replace"))
            for p in prefixes:
                if line.startswith(p):
                    return line
        raise P4ShotError(f"no {what} from the board within {self.timeout:g} s. Check that the firmware "
                          "uses P4Shot, the baud rate matches, and the command words are the defaults.")

    def read_exact(self, n, total_pixels, show_progress):
        """Reads the RLE stream; stops once the runs cover the whole screen."""
        buf = bytearray()
        last = time.monotonic()
        while True:
            chunk = self.s.read(max(1, min(4096, self.s.in_waiting or 1)))
            if chunk:
                buf += chunk
                last = time.monotonic()
            elif time.monotonic() - last > self.timeout:
                raise P4ShotError(f"the board stopped sending in the middle of the picture "
                                  f"({len(buf)} bytes received)")
            # Count covered pixels cheaply by walking runs we haven't counted yet
            while n["pos"] + n["step"] <= len(buf) and n["pixels"] < total_pixels:
                n["pixels"] += buf[n["pos"]]
                n["pos"] += n["step"]
            if show_progress:
                pct = 100 * n["pixels"] // total_pixels
                sys.stderr.write(f"\r  receiving... {pct:3d}%  ({len(buf)} bytes)")
                sys.stderr.flush()
            if n["pixels"] >= total_pixels:
                if show_progress:
                    sys.stderr.write("\n")
                return bytes(buf[:n["pos"]]), bytes(buf[n["pos"]:])


def take_shot(link, out_path, swap_rb=False, show_progress=True):
    link.s.reset_input_buffer()
    t0 = time.monotonic()
    header = link.request("shot", [b"SHOT"], "SHOT reply")
    w, h, fmt = parse_shot_header(header)
    step = 3 if fmt == "RGB565" else 4
    state = {"pos": 0, "pixels": 0, "step": step}
    data, rest = link.read_exact(state, w * h, show_progress)
    rgb, _ = decode_rle(data, w, h, fmt, swap_rb)
    # Swallow the END marker so the next command starts clean. It usually
    # arrived together with the last pixels; only wait for it if it didn't.
    if b"END" not in rest:
        saved = link.timeout
        link.timeout = min(saved, 2.0)
        try:
            link.read_line_starting([b"END"], "END marker")
        except P4ShotError:
            pass
        finally:
            link.timeout = saved
    write_png(out_path, w, h, rgb)
    return w, h, fmt, time.monotonic() - t0


def numbered(path, i, count):
    """shot.png -> shot_001.png when taking several. '{n}' in the name is replaced instead."""
    if "{n}" in path:
        return path.replace("{n}", f"{i:03d}")
    if count == 1:
        return path
    base, ext = os.path.splitext(path)
    return f"{base}_{i:03d}{ext or '.png'}"


# ---- Command line ----------------------------------------------------------------

def env_number(name, kind, default):
    raw = os.environ.get(name)
    if raw is None or raw == "":
        return default
    try:
        return kind(raw)
    except ValueError:
        raise P4ShotError(f"environment variable {name}={raw!r} is not a valid number")


def build_parser():
    p = argparse.ArgumentParser(
        prog="p4shot",
        description="Save what an ESP32-P4 screen running P4Shot firmware shows as a PNG.",
        epilog="Environment: P4SHOT_PORT, P4SHOT_BAUD, P4SHOT_OUT, P4SHOT_TIMEOUT set the defaults.",
    )
    p.add_argument("-p", "--port", help="serial port (default: $P4SHOT_PORT, or the only port found)")
    p.add_argument("-b", "--baud", type=int, help=f"baud rate (default: $P4SHOT_BAUD or {DEFAULT_BAUD})")
    p.add_argument("-o", "--out", help=f"output PNG (default: $P4SHOT_OUT or {DEFAULT_OUT}); "
                                      "{n} in the name is replaced by the shot number")
    p.add_argument("-t", "--timeout", type=float,
                   help=f"seconds to wait for the board (default: $P4SHOT_TIMEOUT or {DEFAULT_TIMEOUT:g})")
    p.add_argument("--tap", nargs=2, type=int, metavar=("X", "Y"), help="pretend-tap X Y before the shot")
    p.add_argument("--tap-ms", type=int, help="how long the tap lasts in ms (default: the firmware's, 150)")
    p.add_argument("--settle", type=float, default=0.8,
                   help="seconds to wait after a tap so the screen can redraw (default 0.8)")
    p.add_argument("-n", "--count", type=int, default=1, help="number of screenshots (default 1)")
    p.add_argument("-i", "--interval", type=float, default=0.0,
                   help="seconds between the start of each screenshot (default: back to back)")
    p.add_argument("--info", action="store_true", help="print the board's screen size and format, then exit")
    p.add_argument("--swap-rb", action="store_true", help="swap red and blue (if colors come out wrong)")
    p.add_argument("--char-delay", type=float, default=DEFAULT_CHAR_DELAY,
                   help="seconds between command bytes (default 0.01; 0 sends each command at once)")
    p.add_argument("-q", "--quiet", action="store_true", help="no progress output")
    p.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    return p


def resolve(args):
    """Fills in defaults from the environment. Returns a dict of settings."""
    cfg = {
        "port": args.port or os.environ.get("P4SHOT_PORT") or None,
        "baud": args.baud if args.baud is not None else env_number("P4SHOT_BAUD", int, DEFAULT_BAUD),
        "out": args.out or os.environ.get("P4SHOT_OUT") or DEFAULT_OUT,
        "timeout": args.timeout if args.timeout is not None
        else env_number("P4SHOT_TIMEOUT", float, DEFAULT_TIMEOUT),
    }
    if cfg["baud"] <= 0:
        raise P4ShotError("baud rate must be positive")
    if cfg["timeout"] <= 0:
        raise P4ShotError("timeout must be positive")
    if args.count < 1:
        raise P4ShotError("--count must be 1 or more")
    if args.interval < 0:
        raise P4ShotError("--interval can't be negative")
    return cfg


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        cfg = resolve(args)
        try:
            import serial  # noqa: F401
        except ImportError:
            raise P4ShotError("pyserial is not installed. Run:  python -m pip install pyserial")
        port = cfg["port"] or find_port()
        log = (lambda *a: None) if args.quiet else (lambda *a: print(*a, file=sys.stderr))
        log(f"p4shot: {port} at {cfg['baud']} baud")
        link = Link(port, cfg["baud"], cfg["timeout"], args.char_delay)
        try:
            if args.info:
                print(link.request("info", [b"P4SHOT"], "info reply").decode("ascii", "replace"))
                return 0
            for i in range(1, args.count + 1):
                start = time.monotonic()
                if args.tap:
                    x, y = args.tap
                    link.request(f"tap {x} {y}" + (f" {args.tap_ms}" if args.tap_ms else ""),
                                 [b"TAP"], "tap reply")
                    time.sleep(args.settle)
                path = numbered(cfg["out"], i, args.count)
                w, h, fmt, secs = take_shot(link, path, args.swap_rb, not args.quiet)
                print(f"saved {path} ({w}x{h} {fmt}, {secs:.1f} s)")
                if i < args.count and args.interval > 0:
                    time.sleep(max(0.0, args.interval - (time.monotonic() - start)))
        finally:
            link.close()
        return 0
    except P4ShotError as e:
        print(f"p4shot: error: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("p4shot: stopped", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
