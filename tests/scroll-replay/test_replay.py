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

    def test_image_hash_covers_outer_pixels(self):
        def verify(pixels, *options):
            data = struct.pack("<7I", WIDTH, HEIGHT, 96, 1, 1, 0, HEIGHT) + b"\x01" + pixels
            result = subprocess.run([RUNNER, *options], input=data, capture_output=True, timeout=15, check=True)
            return list(map(int, result.stdout.splitlines()[-1].split()))

        original = frame(15)
        expected = 14695981039346656037
        for word in (WIDTH, HEIGHT, *struct.unpack(f"<{WIDTH * HEIGHT}I", original)):
            expected = ((expected ^ word) * 1099511628211) & ((1 << 64) - 1)
        self.assertEqual(verify(original, "--image-hash"), [HEIGHT, 0, expected])
        both = verify(original, "--image-hash", "--row-audit")
        self.assertEqual(both, [HEIGHT, 0, 0, expected])
        for offset in (0, len(original) - 4):
            changed = bytearray(original)
            changed[offset] ^= 1
            actual = verify(changed, "--row-audit", "--image-hash")
            self.assertEqual(actual[:-1], both[:-1])
            self.assertNotEqual(actual[-1], both[-1])

    def test_row_audit_prepend(self):
        # The toolbar should appear only once at the new top. Article rows
        # replacing the earlier copies were visible at the same page offset.
        prefix = WIDTH * 4 * 32
        toolbar = frame(9200)[:prefix]
        moves = (160, 80, 0, 80)
        data = struct.pack("<7I", WIDTH, HEIGHT, 96, len(moves), 1, 0, HEIGHT)
        data += b"".join(b"\x01" + toolbar + frame(y)[prefix:] for y in moves)

        def run(*options):
            result = subprocess.run([RUNNER, *options], input=data, capture_output=True, timeout=15, check=True)
            return [list(map(int, row.split())) for row in result.stdout.splitlines()]

        baseline, audited = run(), run("--row-audit")
        self.assertEqual([r[:4] for r in baseline[:-1]], [r[:4] for r in audited[:-1]])
        self.assertEqual(baseline[-1], audited[-1][:2])
        self.assertEqual(audited[-1][0], HEIGHT + 160)
        self.assertGreater(audited[-1][1], 0)
        self.assertEqual(audited[-1][2], 0)

    def test_row_audit_sidebar_and_gap(self):
        def audit(pictures):
            data = struct.pack("<7I", WIDTH, HEIGHT, 96, len(pictures), 1, 0, HEIGHT)
            data += b"".join(b"\x01" + pixels for pixels in pictures)
            result = subprocess.run([RUNNER, "--row-audit"], input=data, capture_output=True, timeout=15, check=True)
            return [list(map(int, row.split())) for row in result.stdout.splitlines()]

        # A fixed navigation column reaches into the center third. Where
        # the compositor fills it, some output rows have no single donor.
        samples = []
        for offset in (0, 66, 138, 226, 295, 352, 422):
            pixels = bytearray(frame(offset))
            for y in range(HEIGHT):
                for x in range(70):
                    color = 0xff909077 if y % 70 < 12 and x < 66 else 0xfffefefe
                    struct.pack_into("<I", pixels, 4 * (y * WIDTH + x), color)
            samples.append(pixels)
        checked, changed, unseen = audit(samples)[-1]
        self.assertEqual(checked, HEIGHT + 422)
        self.assertGreater(unseen, 0)
        self.assertLess(unseen, changed)
        interrupted = audit([frame(y) for y in (0, 56, 140, 850, 911, 992)])
        self.assertEqual(interrupted[-2][3], 1)
        self.assertEqual(interrupted[-1], [0, 0, -1])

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

            def run(audit=False, image_hash=False):
                path.write_text(json.dumps(metadata), encoding="utf-8")
                return replay(RUNNER, path, MODES, row_audit=audit, image_hash=image_hash)

            for item in run():
                self.assertTrue(item["covered"])
                self.assertEqual(item["exact"], 3)
                self.assertEqual(item["changed_rows"], 0)
                self.assertNotIn("unseen_rows", item)
                self.assertNotIn("image_hash", item)
            for first, item in zip(run(image_hash=True), run(True, True)):
                self.assertTrue(item["covered"])
                self.assertEqual(item["unseen_rows"], 0)
                self.assertRegex(item["image_hash"], "^[0-9a-f]{16}$")
                self.assertEqual(item["image_hash"], first["image_hash"])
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
