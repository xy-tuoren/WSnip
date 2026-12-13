"""Replay local browser recordings against the portable WSnip stitching core."""
import argparse
import json
import struct
import subprocess
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

MODES = ("full", "middle", "top", "bottom")


def selection(mode, region, scale):
    start, length = region["topPx"], region["heightPx"]
    height = length if mode == "full" else min(length, 120 * scale)
    extra = length - height
    if mode == "top":
        start += min(extra, 72 * scale)
    elif mode == "bottom":
        start += max(0, extra - 8 * scale)
    else:
        start += extra // 2
    return start, start + height


def receive(pipe, count):
    fields = pipe.readline(1024).split()
    if len(fields) != count:
        raise ValueError("runner returned an incomplete result")
    return [int(x) for x in fields]


def replay(executable, path, modes, row_audit=False, image_hash=False):
    from PIL import Image

    directory = path.parent
    meta = json.loads(path.read_text(encoding="utf-8"))
    scale = meta["dpr"]
    region = meta["region"]
    viewport = meta["viewport"]
    if any(type(n) is not int for n in (scale, viewport["w"], viewport["h"], region["topPx"], region["heightPx"])):
        raise ValueError("expected integer dimensions")
    width, height = viewport["w"] * scale, viewport["h"] * scale
    frames = meta["frames"]
    if not (1 <= scale <= 8 and 32 <= width <= 32768 and 48 <= height <= 32768
            and width * height <= 8 * 1024 * 1024 and 0 < len(frames) <= 32768
            and 0 <= region["topPx"] <= height - region["heightPx"] and region["heightPx"] >= 48):
        raise ValueError("invalid recording geometry")
    if not modes or len(set(modes)) != len(modes) or any(mode not in MODES for mode in modes):
        raise ValueError("invalid selection modes")
    crops = [selection(mode, region, scale) for mode in modes]
    positions = [f["offsetPx"] for f in frames]
    if any(type(value) is not int for value in positions):
        raise ValueError("expected integer scroll offsets")
    files = []
    base = directory.resolve()
    for frame in frames:
        file = frame["file"]
        if not isinstance(file, str) or not file.endswith(".png") or any(mark in file for mark in ("/", "\\", ":")):
            raise ValueError("expected a local PNG frame name")
        image_path = (directory / file).resolve()
        if image_path.parent != base:
            raise ValueError("frame outside its recording directory")
        files.append(image_path)
    auto = meta["traj"] in ("auto", "tail")
    last_move = -5
    traces = [[] for _ in modes]
    command = [str(executable)]
    fields = 2 + int(row_audit) + int(image_hash)
    if row_audit:
        command.append("--row-audit")
    if image_hash:
        command.append("--image-hash")
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        child.stdin.write(struct.pack("<5I", width, height, 96 * scale, len(frames), len(modes)))
        for crop in crops:
            child.stdin.write(struct.pack("<2I", *crop))
        for i, image_path in enumerate(files):
            if i and positions[i] != positions[i - 1]:
                last_move = i
            active = auto or not i or i - last_move < 5
            with Image.open(image_path, formats=("PNG",)) as image:
                if image.size != (width, height):
                    raise ValueError(f"frame {i} dimensions changed")
                pixels = image.convert("RGBA").tobytes("raw", "BGRA")
            child.stdin.write(bytes([active]))
            child.stdin.write(pixels)
            child.stdin.flush()
            values = receive(child.stdout, 5 * len(modes))
            for j, trace in enumerate(traces):
                trace.append(values[5 * j:5 * j + 5])
        verify = receive(child.stdout, fields * len(modes))
        child.stdin.close()
        if child.wait() != 0:
            raise RuntimeError("stitching failed")
    result = []
    expected = [pos - positions[0] for pos in positions]
    for j, mode in enumerate(modes):
        trace = traces[j]
        actual = [row[1] for row in trace]
        moves = [i for i in range(1, len(trace)) if actual[i] != actual[i - 1]]
        wrong = [i for i in moves if abs(expected[i] - actual[i]) > 2]
        ends = [abs(min(expected) - min(actual)), abs(max(expected) - max(actual))]
        gap = any(row[3] for row in trace)
        checked, changed = verify[fields * j:fields * j + 2]
        result.append(dict(site=directory.parent.name, trajectory=directory.name, mode=mode,
                           crop=crops[j], frames=len(trace), moves=len(moves), wrong=wrong,
                           exact=sum(a == b for a, b in zip(expected, actual)),
                           mixed_frames=sum(row[0] == -2 for row in trace),
                           extent_error=ends, final_error=abs(actual[-1] - expected[-1]),
                           gap=gap, checked_rows=checked, changed_rows=changed,
                           covered=not wrong and not gap and max(ends) <= 2 and len(set(expected)) > 1,
                           expected=expected, trace=trace))
        if row_audit:
            unmatched = verify[fields * j + 2]
            result[-1]["unseen_rows"] = unmatched if unmatched >= 0 else None
        if image_hash:
            result[-1]["image_hash"] = f"{verify[fields * (j + 1) - 1]:016x}"
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runner", type=Path)
    parser.add_argument("root", type=Path, help="recording directory with site/trajectory/meta.json")
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--sites", nargs="+")
    parser.add_argument("--trajectories", nargs="+", default=["gentle", "fast", "updown"])
    parser.add_argument("--modes", nargs="+", default=MODES, choices=MODES)
    parser.add_argument("--jobs", type=int, default=1, choices=range(1, 5))
    parser.add_argument("--row-audit", action="store_true", help="check changed center rows against other aligned frames")
    parser.add_argument("--image-hash", action="store_true", help="fingerprint each complete exported raster including its edges")
    options = parser.parse_args()
    if len(set(options.modes)) != len(options.modes):
        parser.error("duplicate modes")
    paths = sorted(p for p in options.root.glob("*/*/meta.json")
                   if p.parent.name in options.trajectories and
                   (not options.sites or p.parent.parent.name in options.sites))
    if not paths:
        parser.error("no matching recordings")
    results = []
    with ThreadPoolExecutor(max_workers=options.jobs) as pool:
        queued = {pool.submit(replay, options.runner.resolve(), path, options.modes, options.row_audit,
                              options.image_hash): path for path in paths}
        for finished in as_completed(queued):
            path = queued[finished]
            results.extend(finished.result())
            print(f"Finished {path.parent.parent.name}/{path.parent.name}", flush=True)
    results.sort(key=lambda row: (row["site"], row["trajectory"], row["mode"]))
    with options.output.open("w", encoding="utf-8") as output:
        json.dump(results, output, separators=(",", ":"))
        output.write("\n")
    for mode in options.modes:
        cases = [r for r in results if r["mode"] == mode]
        print(mode, "covered", sum(r["covered"] for r in cases), "/", len(cases),
              "exact frames", sum(r["exact"] for r in cases), "/", sum(r["frames"] for r in cases),
              "off-reference moves", sum(len(r["wrong"]) for r in cases),
              "mixed frames", sum(r["mixed_frames"] for r in cases),
              "changed rows", sum(r["changed_rows"] for r in cases), "/", sum(r["checked_rows"] for r in cases))
        if options.row_audit:
            audited = [r for r in cases if r["unseen_rows"] is not None]
            print(mode, "unseen rows", sum(r["unseen_rows"] for r in audited), "/",
                  sum(r["checked_rows"] for r in audited), "audited", len(audited), "/", len(cases))


if __name__ == "__main__":
    main()
