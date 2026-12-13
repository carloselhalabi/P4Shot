"""Tests for the PC side: RLE decoding, PNG writing, header parsing, settings.

Run from the repository root:   python -m unittest discover -s host -v
No board and no pyserial needed.
"""
import os
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import p4shot  # noqa: E402


def encode_rle(pixels, bpp):
    """Reference encoder, written like the firmware's: runs of up to 255."""
    out = bytearray()
    i = 0
    while i < len(pixels):
        run = 1
        while i + run < len(pixels) and run < 255 and pixels[i + run] == pixels[i]:
            run += 1
        out.append(run)
        out += pixels[i]
        i += run
    return bytes(out)


def read_png(path):
    """Minimal PNG reader for 8-bit RGB, filter type 0 (what write_png makes)."""
    with open(path, "rb") as f:
        data = f.read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w, h = 8, b"", 0, 0
    while pos < len(data):
        (n,) = struct.unpack(">I", data[pos:pos + 4])
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + n]
        (crc,) = struct.unpack(">I", data[pos + 8 + n:pos + 12 + n])
        assert crc == zlib.crc32(kind + body) & 0xFFFFFFFF, "bad CRC"
        if kind == b"IHDR":
            w, h, depth, color = struct.unpack(">IIBB", body[:10])
            assert (depth, color) == (8, 2)
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    rows = [raw[y * (w * 3 + 1):(y + 1) * (w * 3 + 1)] for y in range(h)]
    assert all(r[0] == 0 for r in rows)
    return w, h, b"".join(r[1:] for r in rows)


class Rgb565(unittest.TestCase):
    def test_primaries(self):
        self.assertEqual(p4shot.rgb565_to_rgb(0xFF, 0xFF), (255, 255, 255))
        self.assertEqual(p4shot.rgb565_to_rgb(0x00, 0x00), (0, 0, 0))
        self.assertEqual(p4shot.rgb565_to_rgb(0x00, 0xF8), (255, 0, 0))      # 0xF800
        self.assertEqual(p4shot.rgb565_to_rgb(0xE0, 0x07), (0, 255, 0))      # 0x07E0
        self.assertEqual(p4shot.rgb565_to_rgb(0x1F, 0x00), (0, 0, 255))      # 0x001F


class DecodeRle(unittest.TestCase):
    def test_rgb565_round_trip(self):
        w, h = 7, 5
        px = [struct.pack("<H", 0xF800 if (i // 3) % 2 else 0x001F) for i in range(w * h)]
        rgb, used = p4shot.decode_rle(encode_rle(px, 2), w, h, "RGB565")
        self.assertEqual(len(rgb), w * h * 3)
        self.assertEqual(rgb[:3], b"\x00\x00\xff")   # blue first
        self.assertEqual(rgb[9:12], b"\xff\x00\x00")  # pixel 3 is red

    def test_long_runs_split_at_255(self):
        w, h = 1024, 600
        px = [b"\xff\xff"] * (w * h)
        data = encode_rle(px, 2)
        self.assertEqual(len(data) % 3, 0)
        self.assertTrue(all(data[i] <= 255 for i in range(0, len(data), 3)))
        rgb, used = p4shot.decode_rle(data, w, h)
        self.assertEqual(rgb, b"\xff" * (w * h * 3))
        self.assertEqual(used, len(data))

    def test_rgb888_is_bgr_in_memory(self):
        px = [bytes((0x10, 0x20, 0x30))] * 4   # B, G, R
        rgb, _ = p4shot.decode_rle(encode_rle(px, 3), 2, 2, "RGB888")
        self.assertEqual(rgb[:3], bytes((0x30, 0x20, 0x10)))
        rgb, _ = p4shot.decode_rle(encode_rle(px, 3), 2, 2, "RGB888", swap_rb=True)
        self.assertEqual(rgb[:3], bytes((0x10, 0x20, 0x30)))

    def test_trailing_bytes_are_ignored(self):
        data = encode_rle([b"\x00\x00"] * 4, 2) + b"\nEND\n"
        rgb, used = p4shot.decode_rle(data, 2, 2)
        self.assertEqual(used, 3)

    def test_short_data(self):
        data = encode_rle([b"\x00\x00"] * 3, 2)
        with self.assertRaises(p4shot.P4ShotError):
            p4shot.decode_rle(data, 2, 2)

    def test_run_past_end(self):
        with self.assertRaises(p4shot.P4ShotError):
            p4shot.decode_rle(bytes((5, 0, 0)), 2, 2)

    def test_zero_run(self):
        with self.assertRaises(p4shot.P4ShotError):
            p4shot.decode_rle(bytes((0, 0, 0)) * 4, 2, 2)


class Png(unittest.TestCase):
    def test_write_and_read_back(self):
        w, h = 3, 2
        rgb = bytes(range(w * h * 3))
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "t.png")
            p4shot.write_png(path, w, h, rgb)
            self.assertEqual(read_png(path), (w, h, rgb))

    def test_size_mismatch(self):
        with self.assertRaises(ValueError):
            p4shot.write_png("unused.png", 2, 2, b"\x00" * 3)


class Header(unittest.TestCase):
    def test_with_format(self):
        self.assertEqual(p4shot.parse_shot_header(b"SHOT 1024 600 RGB888"), (1024, 600, "RGB888"))

    def test_old_firmware_without_format(self):
        self.assertEqual(p4shot.parse_shot_header(b"SHOT 1024 600"), (1024, 600, "RGB565"))

    def test_garbage(self):
        for bad in (b"SHOT", b"SHOT a b", b"HELLO 1 2", b"SHOT 0 600"):
            with self.assertRaises(p4shot.P4ShotError):
                p4shot.parse_shot_header(bad)


class Settings(unittest.TestCase):
    def setUp(self):
        self.saved = {k: os.environ.pop(k) for k in list(os.environ) if k.startswith("P4SHOT_")}

    def tearDown(self):
        for k in [k for k in os.environ if k.startswith("P4SHOT_")]:
            del os.environ[k]
        os.environ.update(self.saved)

    def resolve(self, argv):
        return p4shot.resolve(p4shot.build_parser().parse_args(argv))

    def test_defaults(self):
        cfg = self.resolve([])
        self.assertEqual(cfg, {"port": None, "baud": 115200, "out": "shot.png", "timeout": 10.0})

    def test_env(self):
        os.environ.update(P4SHOT_PORT="COM9", P4SHOT_BAUD="460800", P4SHOT_OUT="a.png", P4SHOT_TIMEOUT="3")
        self.assertEqual(self.resolve([]), {"port": "COM9", "baud": 460800, "out": "a.png", "timeout": 3.0})

    def test_options_beat_env(self):
        os.environ.update(P4SHOT_PORT="COM9", P4SHOT_BAUD="460800")
        cfg = self.resolve(["-p", "COM4", "-b", "115200"])
        self.assertEqual((cfg["port"], cfg["baud"]), ("COM4", 115200))

    def test_bad_env(self):
        os.environ["P4SHOT_BAUD"] = "fast"
        with self.assertRaises(p4shot.P4ShotError):
            self.resolve([])

    def test_numbered(self):
        self.assertEqual(p4shot.numbered("shot.png", 1, 1), "shot.png")
        self.assertEqual(p4shot.numbered("shot.png", 2, 5), "shot_002.png")
        self.assertEqual(p4shot.numbered("s{n}.png", 7, 1), "s007.png")


class FakeSerial:
    """Pretends to be a board: answers 'shot' with greetings, a header, RLE pixels and END."""
    def __init__(self, reply, chunk=7):
        self.reply, self.chunk, self.pos, self.sent = reply, chunk, 0, b""

    @property
    def in_waiting(self):
        return len(self.reply) - self.pos

    def write(self, b):
        self.sent += b

    def flush(self):
        pass

    def reset_input_buffer(self):
        pass

    def read(self, n):
        n = min(n, self.chunk)
        out = self.reply[self.pos:self.pos + n]
        self.pos += len(out)
        return out

    def readline(self):
        end = self.reply.find(b"\n", self.pos)
        end = len(self.reply) if end < 0 else end + 1
        out = self.reply[self.pos:end]
        self.pos = end
        return out


class TakeShot(unittest.TestCase):
    def test_full_exchange(self):
        w, h = 16, 4
        px = [struct.pack("<H", 0x07E0)] * 20 + [struct.pack("<H", 0xFFFF)] * (w * h - 20)
        reply = b"Hello from the board\r\nSHOT 16 4 RGB565\n" + encode_rle(px, 2) + b"\nEND\n"
        link = p4shot.Link.__new__(p4shot.Link)
        link.s, link.timeout, link.char_delay = FakeSerial(reply), 2.0, 0
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "s.png")
            got = p4shot.take_shot(link, path, show_progress=False)
            self.assertEqual(got[:3], (16, 4, "RGB565"))
            pw, ph, rgb = read_png(path)
        self.assertEqual((pw, ph), (16, 4))
        self.assertEqual(rgb[:3], b"\x00\xff\x00")
        self.assertEqual(rgb[-3:], b"\xff\xff\xff")
        self.assertEqual(link.s.sent, b"shot\n")
        self.assertEqual(link.s.pos, len(reply), "END marker should be consumed")

    def test_board_error(self):
        link = p4shot.Link.__new__(p4shot.Link)
        link.s, link.timeout, link.char_delay = FakeSerial(b"ERR no frame buffer\n"), 1.0, 0
        with self.assertRaises(p4shot.P4ShotError):
            p4shot.take_shot(link, "unused.png", show_progress=False)


if __name__ == "__main__":
    unittest.main()
