"""Generate synthetic inputs without reading any local screen recording."""
import importlib.util
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from replay import MODES, replay, selection

RUNNER = Path(sys.argv.pop(1)).resolve()
WIDTH, HEIGHT = 172, 360
REGION = {"topPx": 0, "heightPx": HEIGHT}


def frame(offset):
    return b"".join(struct.pack("<I", 0xff000000 | ((y * 45779 + x * 53731) & 0xffffff))
                    for y in range(offset, offset + HEIGHT) for x in range(WIDTH))


class ReplayTest(unittest.TestCase):
    def test_invalid(self):
        def header(*values):
            return struct.pack(f"<{len(values)}I", *values)

        valid = header(WIDTH, HEIGHT, 96, 1, 1, 0, HEIGHT)
        for data in (b"", valid[:5], valid, valid + b"\x03", valid + b"\x01\x00",
                     header(32769), header(0, HEIGHT, 96, 2, 1), header(WIDTH, HEIGHT, 0, 2, 1),
                     header(32768, 32768, 96, 1, 1), header(WIDTH, HEIGHT, 96, 0, 1),
                     header(WIDTH, HEIGHT, 96, 1, 5), header(WIDTH, HEIGHT, 96, 1, 1, 80, 68),
                     header(WIDTH, HEIGHT, 96, 1, 1, 20, HEIGHT + 1)):
            test = subprocess.run([RUNNER], input=data, capture_output=True, timeout=10)
            self.assertEqual(test.returncode, 1)
            self.assertTrue(test.stderr)

    def test_split_repaint(self):
        # Two different moving positions appear together during one scan.
        # Only the next coherent frame may contribute pixels or advance.
        cut = WIDTH * 4 * (HEIGHT // 2)
        split = frame(112)[:cut] + frame(124)[cut:]
        frames = (frame(30), frame(90), split, frame(124))
        data = struct.pack("<7I", WIDTH, HEIGHT, 96, len(frames), 1, 0, HEIGHT)
        data += b"".join(b"\x01" + pixels for pixels in frames)
        result = subprocess.run([RUNNER], input=data, capture_output=True, timeout=15, check=True)
        rows = [list(map(int, row.split())) for row in result.stdout.splitlines()]
        self.assertEqual(rows[2][:4], [-2, 60, HEIGHT + 60, 0])
        self.assertEqual(rows[3][:4], [3, 94, HEIGHT + 94, 0])
        self.assertEqual(rows[-1], [HEIGHT + 94, 0])

    def test_bidirectional(self):
        moves = (65, 135, 65, 0, 65)
        data = struct.pack("<5I", WIDTH, HEIGHT, 96, len(moves), len(MODES))
        for mode in MODES:
            data += struct.pack("<2I", *selection(mode, REGION, 1))
        data += b"".join(b"\x01" + frame(y) for y in moves)
        result = subprocess.run([RUNNER], input=data, capture_output=True, timeout=15, check=True)
        values = [list(map(int, row.split())) for row in result.stdout.splitlines()]
        self.assertEqual(len(values), len(moves) + 1)
        for i, mode in enumerate(MODES):
            height = HEIGHT if mode == "full" else 120
            for j, offset in enumerate(moves):
                step, pos, length, gap, micros = values[j][5 * i:5 * i + 5]
                self.assertIn(step, (1, 2, 3))
                self.assertEqual(pos, offset - moves[0])
                self.assertEqual(length, height + max(moves[:j + 1]) - min(moves[:j + 1]))
                self.assertFalse(gap)
                self.assertGreaterEqual(micros, 0)
            self.assertEqual(values[-1][i * 2:i * 2 + 2], [height + 135, 0])

    @unittest.skipUnless(importlib.util.find_spec("PIL"), "PNG input requires Pillow")
    def test_png_and_oracle(self):
        from PIL import Image

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "article" / "auto" / "meta.json"
            path.parent.mkdir(parents=True)
            pictures = []
            for i, offset in enumerate((0, 55, 131)):
                image = Image.frombytes("RGBA", (WIDTH, HEIGHT), frame(offset), "raw", "BGRA")
                name = f"{i}.png"
                image.save(path.parent / name)
                pictures.append(dict(file=name, offsetPx=offset))
            metadata = dict(viewport=dict(w=WIDTH, h=HEIGHT), dpr=1, region=REGION, traj="auto", frames=pictures)

            def run():
                path.write_text(json.dumps(metadata), encoding="utf-8")
                return replay(RUNNER, path, MODES)

            for item in run():
                self.assertTrue(item["covered"])
                self.assertEqual(item["exact"], 3)
                self.assertEqual(item["changed_rows"], 0)
            # The reported reference cannot steer the measured displacement.
            pictures[-1]["offsetPx"] += 20
            for item in run():
                self.assertEqual(item["trace"][-1][1], 131)
                self.assertFalse(item["covered"])
                self.assertEqual(item["wrong"], [2])
            pictures[0]["file"] = "../private.png"
            with self.assertRaises(ValueError):
                run()
            metadata["dpr"] = 0.5
            with self.assertRaises(ValueError):
                run()


if __name__ == "__main__":
    unittest.main()
