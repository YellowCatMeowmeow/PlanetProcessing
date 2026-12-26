"""Stratified, read-only regression on an existing observing archive (Python, NumPy, Pillow)."""
import argparse
from collections import defaultdict
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import time

import numpy as np
from PIL import Image


def run(exe, args):
    flags = subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    proc = subprocess.run([str(exe), *map(str, args)], capture_output=True, timeout=150, creationflags=flags)
    if proc.returncode:
        raise ValueError(proc.stderr.decode("utf-8", "replace")[-1200:].strip())
    return json.loads(proc.stdout) if proc.stdout.strip() else {}


def source_groups(inventory):
    groups = defaultdict(list)
    for line in inventory.read_text(encoding="utf-8-sig").splitlines():
        path = Path(line)
        ext = path.suffix.lower()
        if ext not in {".ser", ".avi", ".fits", ".fts", ".fit", ".tif", ".tiff", ".png", ".jpg", ".jpeg", ".bmp"}:
            continue
        group = path.parts[2] if len(path.parts) > 3 else "(root)"
        groups[group, ext].append(path)
    return [v for _, v in sorted(groups.items())]


def fits_data(path):
    with path.open("rb") as f:
        cards = {}
        for _ in range(100):
            block = f.read(2880)
            if len(block) != 2880:
                raise ValueError("short output header")
            for i in range(0, len(block), 80):
                card = block[i:i + 80]
                key = card[:8].decode().strip()
                if key == "END":
                    break
                if card[8:9] == b"=":
                    cards[key] = card[10:].split(b"/")[0].strip()
            else:
                continue
            break
        else:
            raise ValueError("missing output header")
        assert cards["BITPIX"] == b"-32"
        shape = (int(cards.get("NAXIS3", 1)), int(cards["NAXIS2"]), int(cards["NAXIS1"]))
        pixels = np.fromfile(f, dtype=">f4", count=int(np.prod(shape))).reshape(shape)
        assert np.isfinite(pixels).all()
        return cards, pixels[:, ::-1, :]


def test_case(path, folder, candidate, reference, rng, compare, iteration, record, detailed,
              mislabeled_ser=frozenset()):
    t0 = time.perf_counter()
    worker = candidate / "pp_image.exe"
    frame = 0
    record["stage"] = "inspect"
    if path.suffix.lower() in {".ser", ".avi"}:
        info = run(candidate / "sms_cli.exe", ["inspect", path])
        if path.suffix.lower() == ".ser":
            # The expected byte order comes from the independently checked
            # input list, never from the reader that is under test.
            record["mislabeled_ser"] = path.resolve() in mislabeled_ser
            assert bool(info.get("endian_corrected")) == record["mislabeled_ser"], "unexpected SER byte order correction"
        frame = rng.randrange(info["frames"])
    record.update(frame_zero_based=frame, stage="candidate preview")
    opts = ["preview", path, folder / "view.bmp", "frame", frame]
    check_stats = detailed and iteration % 15 == 0
    if check_stats:
        opts += ["stats", "1"]
    info = run(worker, opts)
    with Image.open(opts[2]) as image:
        image.load()
        assert image.width <= info["width"] and image.height <= info["height"]
        if compare:
            record.update(stage="reference comparison", reference=reference.name)
            run(reference / worker.name, [*opts[:2], folder / "reference.bmp", *opts[3:]])
            with Image.open(folder / "reference.bmp") as other:
                assert np.array_equal(np.asarray(image.convert("RGB")), np.asarray(other.convert("RGB"))), "display pixels differ"
    if iteration % 3 == 0:
        record["stage"] = "full-resolution verification"
        output = folder / "linear.fits"
        if path.suffix.lower() in {".ser", ".avi"}:
            run(worker, ["extract-frame", path, output, "number", frame + 1])
        else:
            run(worker, ["convert", path, output])
        cards, pixels = fits_data(output)
        assert pixels.shape == (info["channels"], info["height"], info["width"])
        if check_stats:
            stats=info["statistics"]
            band=stats["channels"][1 if pixels.shape[0]==3 else 0]
            plane=pixels[0]
            assert stats["samples"]==plane.size and sum(band["bins"])==plane.size
            assert band["min"]==float(plane.min()) and band["max"]==float(plane.max())
            assert abs(band["mean"]-plane.mean(dtype="f8")) < max(1e-9,abs(band["mean"])*1e-11)
            assert band["black"]==np.count_nonzero(plane<=0) and band["white"]==np.count_nonzero(plane>=1)
            record["linear_statistics_checked"]=True
        if path.suffix.lower() == ".ser":
            with path.open("rb") as f:
                hdr = f.read(178)
                color, big, w, h, bits, n = struct.unpack_from("<6I", hdr, 18)
                if record["mislabeled_ser"]:
                    assert big == 1 and bits == 16, "unexpected reference SER header"
                    big = 0
                c = 3 if color in (100, 101) else 1
                stride = c * (1 if bits <= 8 else 2)
                x, y = rng.randrange(w), rng.randrange(h)
                f.seek(178 + ((frame * h + y) * w + x) * stride)
                val = int.from_bytes(f.read(stride // c), "big" if big else "little")
                if color in (0, 100, 101, 8, 9, 10, 11):
                    chan = ((0,1,1,2),(1,0,2,1),(1,2,0,1),(2,1,1,0))[color-8][2*(y%2)+x%2] if 8<=color<=11 else (2 if color==101 else 0)
                    divisor = 255 if bits<=8 else (1<<bits)-1
                    assert abs(float(pixels[chan,y,x])-val/divisor)<2e-6, "raw photosite differs"
        if iteration % 6 == 0:
            mono = folder / "channel.fits"
            run(worker, ["extract-channel", output, mono, "channel", "绿" if pixels.shape[0] == 3 else "亮度"])
            _, plane = fits_data(mono)
            assert np.array_equal(plane[0], pixels[1 if pixels.shape[0] == 3 else 0]), "channel mismatch"
    return dict(frame_zero_based=frame, size=[info["width"], info["height"]], channels=info["channels"],
                reference_compared=compare, seconds=round(time.perf_counter()-t0, 3))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--inventory", type=Path, required=True)
    ap.add_argument("--candidate-file", type=Path, required=True, help="Text file containing the tested release directory")
    ap.add_argument("--reference", type=Path, required=True)
    ap.add_argument("--avi-reference", type=Path, help="Validated OpenDML reference for multi-RIFF recordings")
    ap.add_argument("--statistics", action="store_true", help="Cross-check linear statistics against full-resolution FITS")
    ap.add_argument("--mislabeled-ser", type=Path, action="append", default=[],
                    help="Known little-endian SER whose header incorrectly declares big endian. Repeat per file.")
    ap.add_argument("--output", type=Path, required=True)
    ap.add_argument("--until", type=float, required=True, help="Unix UTC deadline")
    ap.add_argument("--seed", type=int, default=71029)
    args = ap.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    groups = source_groups(args.inventory)
    mislabeled_ser = {path.resolve() for path in args.mislabeled_ser}
    if not groups:
        raise ValueError("Empty inventory")
    rng = random.Random(args.seed)
    for group in groups:
        rng.shuffle(group)
    positions = [0] * len(groups)
    iteration = 0
    with (args.output / "observations.jsonl").open("x", encoding="utf-8", buffering=1) as log:
        while time.time() < args.until:
            if (args.output / "pause").exists():
                time.sleep(1)
                continue
            g = iteration % len(groups)
            path = groups[g][positions[g] % len(groups[g])]
            positions[g] += 1
            candidate = Path(args.candidate_file.read_text(encoding="utf-8-sig").strip()).resolve()
            row = dict(iteration=iteration, utc=datetime.now(timezone.utc).isoformat(), release=candidate.name, path=str(path))
            with tempfile.TemporaryDirectory(dir=args.output) as tmp:
                try:
                    reference=args.avi_reference if args.avi_reference and path.suffix.lower()==".avi" else args.reference
                    row.update(test_case(path, Path(tmp), candidate, reference, rng, iteration%11==0, iteration,
                                         row, args.statistics, mislabeled_ser))
                    row.pop("stage",None)
                    row["status"] = "pass"
                except Exception as exc:
                    row.update(status="failed", error=str(exc)[:1200])
            log.write(json.dumps(row, ensure_ascii=False)+"\n")
            iteration += 1
    print(f"Completed {iteration} archive cases", flush=True)


if __name__ == "__main__":
    main()
