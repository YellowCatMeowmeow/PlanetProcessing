"""Verify frame decisions, selection masks and optional installed planetary programs."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import uuid

import numpy as np
from PIL import Image

from archive_regression import fits_data


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--release", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--ser", type=Path)
    parser.add_argument("--as3", type=Path)
    parser.add_argument("--rwv", type=Path)
    parser.add_argument("--originals", action="store_true")
    args = parser.parse_args()
    release = args.release.resolve()
    root = args.out.resolve() / uuid.uuid4().hex
    root.mkdir(parents=True)
    observed = next((Path(__file__).resolve().parents[1] / "examples").rglob("*170*.tif"))

    def run(program, *cmd, ok=True):
        result = subprocess.run([release / (program + ".exe"), *map(str, cmd)],
                                capture_output=True, timeout=240)
        assert (result.returncode == 0) == ok, (cmd, result.returncode, result.stderr.decode("utf8", "replace"))
        return json.loads(result.stdout) if ok else None

    def pixels(path, name):
        out = root / (name + ".fits")
        run("pp_image", "convert", path, out)
        return fits_data(out)[1]

    yy, xx = np.mgrid[:80, :90]
    frames = []
    for x in [43, 1, 45, 42, 43]:
        disk = (xx - x) ** 2 + (yy - 39) ** 2 < 19 ** 2
        frames.append(np.where(disk, 31000 + xx % 9 * 250, 400).astype("<u2"))
    frames[2][36:40, 41:46] = 65535
    frames[3][:] = 400
    ticks = [638900000000000000 + i * 130000 for i in range(len(frames))]
    ser = root / "test.ser"
    header = b"LUCAM-RECORDER" + struct.pack("<7I", 0, 0, 0, 90, 80, 16, len(frames)) + bytes(136)
    ser.write_bytes(header + b"".join(f.tobytes() for f in frames) + struct.pack("<5Q", *ticks))
    screened = root / "accepted.ser"
    summary = run("pp_image", "planet-screen", ser, screened, "max-saturated", 5)
    assert [summary[k] for k in ("missing_or_small", "edge", "overexposed")] == [1, 1, 1]
    none = root / "none.ser"
    reason = subprocess.run([release / "pp_image.exe", "planet-screen", ser, none, "saturation", ".4",
                             "max-saturated", "0"], capture_output=True, timeout=120)
    assert reason.returncode and not none.exists()
    message = reason.stderr.decode("utf-8", "replace")
    assert "全部 5 帧" in message and "过曝 3 帧" in message and "上限 0" in message
    decisions = [json.loads(line) for line in Path(str(screened) + ".frames.jsonl").read_bytes().splitlines()]
    assert [r["reason"] for r in decisions] == ["", "edge", "overexposed", "missing-or-small", ""]
    assert screened.read_bytes()[178:] == frames[0].tobytes() + frames[4].tobytes() + struct.pack("<2Q", ticks[0], ticks[4])

    base = pixels(observed, "observed")
    mask = root / "region.fits"
    run("pp_image", "local-enhance", observed, mask, "crop-x", 70, "crop-y", 72, "crop-width", 80,
        "crop-height", 70, "shape", "椭圆", "feather", 4)
    changed = np.any(base != fits_data(mask)[1], axis=0)
    y, x = np.indices(changed.shape)
    inside = ((2 * (x - 70) + 1 - 80) / 80) ** 2 + ((2 * (y - 72) + 1 - 70) / 70) ** 2 < 1
    assert changed.any() and not changed[~inside].any()
    if args.rwv:
        result = root / "preset.fits"
        run("pp_image", "rwv-wavelets", observed, result, "rwv", args.rwv.resolve())
        assert np.isfinite(fits_data(result)[1]).all() and np.any(base != fits_data(result)[1])
    for state in ["联动", "独立"]:
        run("pp_image", "rwv-wavelets", observed, root / (state + ".fits"), "gain-2", 1.1, "link", state)
    assert not np.array_equal(fits_data(root / "联动.fits")[1], fits_data(root / "独立.fits")[1])

    sequence = root / "disks"
    sequence.mkdir()
    for i, dx in enumerate([0, 3, -2]):
        Image.fromarray(np.roll(frames[0], dx, axis=1)).save(sequence / f"{i}.tif")
    series = root / "aligned"
    run("pp_image", "limb-stabilize", sequence, series)
    shifts = [json.loads(line)["shift_x"] for line in (series / "alignment.jsonl").read_bytes().splitlines()]
    assert np.allclose(shifts, [0, -3, 2], atol=.25)
    assert all(np.allclose(fits_data(f)[1][0, 15:60, 19:65], frames[0][15:60, 19:65] / 65535, atol=.003)
               for f in series.glob("*.fits"))
    Image.fromarray(frames[3]).save(sequence / "3.tif")
    run("pp_image", "limb-stabilize", sequence, root / "bad", ok=False)
    assert not (root / "bad").exists()
    assert run("pp_image", "limb-stabilize", sequence, root / "skipped", "missing", "跳过无效帧")["frames"] == 3
    (sequence / "3.tif").unlink()

    if args.originals:
        output = root / "pipp.ser"
        pipp = run("pp_image", "pipp-original", ser, output, "minsize", 10, "overexposed", 5)
        assert 0 < pipp["frames"] < len(frames)
        if args.ser and args.as3:
            record = run("pp_original", "as4-original", args.ser.resolve(), root / "original-as",
                         "session", args.as3.resolve(), "variants", "含原版锐化副本")
            assert record["products"] and all(Path(f).stat().st_size > 0 for f in record["products"])
            assert "Processing completed" in (root / "original-as/as4.log").read_text(errors="replace")
        lua = root / "identity.lua"
        lua.write_text("return imppg.load_image(PP_INPUT)\n", encoding="utf8")
        record = run("pp_original", "imppg-original", observed, root / "lua", "preset", lua)
        actual = pixels(record["products"][0], "original-lua")
        assert actual.shape == base.shape and np.max(np.abs(actual-base)) <= 2/65535
        xml = root / "linear.xml"
        xml.write_text("""<imppg>
<lucy-richardson sigma="1.5" iterations="0" deringing="false"/>
<unsharp_mask_list><unsharp_mask adaptive="false" sigma="1" amount_min="1" amount_max="1" amount_threshold=".25" amount_width=".25"/></unsharp_mask_list>
<tone_curve smooth="false" is_gamma="false">0;0;1;1;</tone_curve>
<normalization enabled="false" min="0" max="1"/>
</imppg>""", encoding="utf8")
        record = run("pp_original", "imppg-original", observed, root / "xml", "preset", xml)
        assert np.allclose(pixels(record["products"][0], "original-xml"), base, atol=2/65535)
        lua.write_text("error('test invalid processing parameters')\n", encoding="utf8")
        run("pp_original", "imppg-original", observed, root / "failed", "preset", lua, ok=False)
        assert not (root / "failed" / "original-result.json").exists()
        record = run("pp_original", "imppg-limb", sequence, root / "imppg-limb")
        files = sorted(Path(record["products"][0]).glob("*.tif"))
        assert len(files) == 3
        planes = [np.asarray(Image.open(f)) for f in files]
        for plane in planes[1:]:
            p0, p1 = [np.mean(np.argwhere(p > 15000), axis=0) for p in (planes[0], plane)]
            assert np.max(np.abs(p0-p1)) < .4
    print("Verified compatibility workflows in", root)


if __name__ == "__main__":
    main()
