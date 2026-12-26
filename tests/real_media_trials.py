"""Opt-in offline checks with real SharpCap observations, NumPy and Pillow.

Run from the checkout using:
  python -B tests/real_media_trials.py --release build/bin --archive E:/SharpCap --out build/media-trials

Only reads the archive. The default discovery selects one still and one movie per
target. To replay an exact selection use --selection <run>/selection.json.
"""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

import numpy as np
from PIL import Image

from archive_regression import fits_data


def discover(archive):
    # Bound the search to known observation groups. Ignore processing caches.
    observations = {
        "木星": ("木星/2026-11-29/AS_P40", "木星/2026-12-01"),
        "土星": ("Sat/090126/AS_P20", "土星/2026-11-30"),
        "月球": ("月球/2026-11-29/AS_P40", "月球/2026-11-29"),
        "太阳": ("太阳/20260829/AS_P60", "太阳/20260829/pipp_20260920_171028"),
        "火星": ("火星/2026-11-29/AS_P25", "火星/2026-11-29"),
        "金星": ("金星/2026-11-29/AS_P25", "金星/2026-11-29"),
        "天王星": ("天王星/2026-11-28/AS_P25", "天王星/2026-11-28"),
        "海王星": ("海王星/2026-10-06/AS_P60", "海王星/2026-10-06"),
    }
    results = {}
    for target, (images, recordings) in observations.items():
        stills = sorted((archive / images).glob("*.tif"))
        videos = sorted(p for p in (archive / recordings).iterdir() if p.suffix.lower() in (".ser", ".avi"))
        if not stills or not videos:
            raise ValueError(f"找不到 {target} 样本，可使用 --selection 自定义文件清单")
        results[target] = {
            "stills": [str(p.relative_to(archive)) for p in stills[:7 if target == "木星" else 1]],
            "movie": str(min(videos, key=lambda v: v.stat().st_size).relative_to(archive)),
        }
    return results


def dump(path, data):
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")


class Trial:
    def __init__(self, release, result):
        self.release = release
        self.result = result
        self.rows = []
        self.folder = None

    def call(self, program, *args):
        command = [str(self.release / (program + ".exe")), *map(str, args)]
        proc = subprocess.run(command, cwd=self.folder, capture_output=True, timeout=120,
                              creationflags=subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0)
        if proc.returncode:
            msg = proc.stderr.decode("utf-8", "replace").strip().splitlines()
            raise ValueError(f"{args[0]} ({proc.returncode}) {msg[-1] if msg else ''}")
        return json.loads(proc.stdout) if proc.stdout.strip() else {}

    def image(self, *args):
        return self.call("pp_image", *args)

    def clip(self, *args):
        return self.call("sms_cli", *args)

    def check(self, name, target, func, *args):
        start = time.monotonic()
        entry = dict(name=name, target=target)
        try:
            with tempfile.TemporaryDirectory(dir=self.result, prefix="sample-") as tmp:
                self.folder = Path(tmp)
                entry["details"] = func(*args)
            entry["pass"] = True
        except Exception as exc:
            entry.update({"pass": False, "error": repr(exc)[:750]})
        entry["seconds"] = round(time.monotonic() - start, 2)
        self.rows.append(entry)
        dump(self.result / "checks.json", self.rows)
        print(entry, flush=True)

    def render(self, op, source, dest, *args):
        self.image(op, source, dest, *args)
        cards, pixels = fits_data(dest)
        assert np.ptp(pixels) > 1e-6, "图像无动态范围"
        return cards, pixels

    def still(self, source):
        view = self.folder / "preview.bmp"
        info = self.image("preview", source, view, "stats", 1)
        with Image.open(view) as image:
            image.load()
            assert max(image.size) <= max(info["width"], info["height"])
        raw = self.folder / "source.fits"
        hdr, pixels = self.render("convert", source, raw)
        c, h, w = pixels.shape
        assert (c, h, w) == (info["channels"], info["height"], info["width"])
        stats = info["statistics"]
        assert stats["samples"] == h*w
        for band, plane in zip(stats["channels"][-c:], pixels, strict=True):
            assert sum(band["bins"]) == h*w and abs(band["mean"] - plane.mean(dtype="f8")) < 1e-8
        _, rot = self.render("menu-orient", raw, self.folder / "rot.fits", "orientation", "右转 90°")
        np.testing.assert_array_equal(rot, np.rot90(pixels, -1, axes=(1, 2)))
        sharpened = self.folder / "detail.fits"
        saved, detail = self.render("wavelet", raw, sharpened, "hfSize", 1, "lfSize", 1.5,
                                    "hfGain", 150, "lfGain", 100)
        assert pixels.shape == detail.shape and np.max(np.abs(pixels-detail)) > 1e-7
        if "DATE-AVG" in hdr:
            assert saved["DATE-AVG"] == hdr["DATE-AVG"]
        return f"{w}×{h}，{c} 通道，直方图、旋转、小波通过"

    def movie(self, source):
        info = self.clip("inspect", source)
        w, h, n = (info[k] for k in ("width", "height", "frames"))
        assert n >= 3
        times = []
        for i in [0, n // 2, n - 1]:
            view = self.folder / f"view-{i}.bmp"
            data = self.image("preview", source, view, "frame", i)
            with Image.open(view) as im:
                im.load()
                assert im.width <= w and im.height <= h
            cards, pixels = self.render("extract-frame", source, self.folder / f"{i}.fits", "number", i+1)
            if cards.get("DATE-AVG"):
                times.append(cards["DATE-AVG"])
                if source.suffix.lower() == ".ser" and info["timestamps"]:
                    stamp = cards["DATE-AVG"].decode().strip("'")
                    found = self.clip("locate-time", source, stamp, "nearest")
                    assert found["frame_zero_based"] == i and found["delta_ticks"] == 0, found
            assert pixels.shape == (data["channels"], h, w)
            if source.suffix.lower() == ".ser":
                self.raw_sample(source, i, pixels)
        if info["timestamps"]:
            assert len(times) == 3 and times[0] < times[1] < times[2], times
        return f"{info['format']} {w}×{h}，{n} 帧，读首中末，UTC {len(times)}/3"

    @staticmethod
    def raw_sample(path, i, pixels):
        with path.open("rb") as f:
            color, big, w, h, bits = struct.unpack_from("<5I", f.read(178), 18)
            b = 1 if bits <= 8 else 2
            channels = 3 if color in (100, 101) else 1
            for y in (h // 2, h // 2 + 1):
                x = w // 2
                row = 178 + ((i*h + y) * w + x)*b*channels
                f.seek(row)
                samples = f.read(2*b*channels)
                for dx in (0, 1):
                    if color in (8, 9, 10, 11):
                        chan = ((0,1,1,2), (1,0,2,1), (1,2,0,1), (2,1,1,0))[color-8][2*(y%2)+(x+dx)%2]
                    elif color in (0, 100, 101):
                        chan = 2 if color == 101 else 0
                    else:
                        continue
                    p = b*channels*dx
                    code = int.from_bytes(samples[p:p+b], "big" if big else "little")
                    assert abs(float(pixels[chan,y,x+dx]) - code / (255 if bits <= 8 else (1<<bits)-1)) < 2e-6

    def derotate(self, stills):
        assert len(stills) == 7
        paths = self.folder / "待合成.smslist"
        paths.write_text("".join(str(p)+"\n" for p in stills), encoding="utf-8")
        dest = self.folder / "derotated"
        out = self.image("derotate-windows", paths, dest, "target", "Jupiter", "calibration-mode",
                         "equatorial", "window-size", 5, "output-orientation", "north")
        report = json.loads((dest / "derotation.json").read_bytes())
        assert len(report["calibrations"]) == 7 and out["frames"] == 3
        assert len({d["arcsec_per_px"] for d in report["calibrations"]}) == 1
        assert len({d["cx"] for d in report["calibrations"]}) > 1
        stamps = []
        for i, row in enumerate(report["frames"], 1):
            assert (row["first_frame"], row["reference_frame"], row["last_frame"]) == (i, i+2, i+4)
            src = dest / row["file"]
            original, image = fits_data(src)
            cards, detail = self.render("wavelet", src, self.folder / (str(i)+".fits"), "limb-protection", 8)
            assert np.max(np.abs(image-detail)) > 1e-7
            assert cards["DATE-AVG"] == original["DATE-AVG"]
            stamps.append(original["DATE-AVG"])
        assert len(set(stamps)) == 3 and stamps == sorted(stamps)
        return "7 张逐帧定圆心、统一尺度，5 帧滑窗生成 3 张，锐化后 UTC 保持"

    def series(self, movie, mode):
        sample = self.folder / "short.ser"
        self.clip("export-ser", movie, "--output", sample, "--first", 42, "--last", 65)
        info = self.clip("inspect", sample)
        assert info["frames"] == 24
        if mode == "ranking":
            folder = self.folder / "analysis"
            self.clip("analyze", sample, "--target", "planet", "--threads", 2, "--output", folder)
            ranking = folder / "analysis.pprank"
            _, header, scores = ranking.read_bytes().split(b"\n", 2)
            assert json.loads(header)["valid"] == 24
            order = list(struct.iter_unpack("<If", scores))
            assert len(order) == 24 and all(a[1] >= b[1] for a, b in zip(order, order[1:]))
            best = self.folder / "best.ser"
            out = self.image("ranked-export", sample, best, "ranking", ranking, "percent", 25)
            assert self.clip("inspect", best)["frames"] == out["frames"] == 6
            src, dst = sample.read_bytes(), best.read_bytes()
            stride = (len(src) - 178 - 24*8) // 24
            for j, i in enumerate(sorted(k for k, _ in order[:6])):
                assert src[178+i*stride:178+(i+1)*stride] == dst[178+j*stride:178+(j+1)*stride]
                assert src[-192:][8*i:8*i+8] == dst[-48:][8*j:8*j+8]
            return "按质量选取 25%，6 帧按原时间顺序导出，逐帧原始像素与时间完全一致"
        if mode in ("channels", "lrgb", "utc"):
            out = self.image("apply-frames", sample, self.folder / "色彩.smslist", "frame-operation",
                             "extract-channel", "channel", "亮度,红,绿,蓝")
            planes = [Path(r["file"]) for r in out["outputs"]]
            assert [f.stem[-2:] for f in planes] == ["_L", "_R", "_G", "_B"]
            assert all(self.clip("inspect", f)["frames"] == 24 for f in planes)
            if mode == "utc":
                for i in [0, 2, 11, 23]:
                    view = self.image("preview", planes[1], self.folder / f"utc-{i}.bmp", "frame", i)
                    assert view["has_frame_utc"] and view["utc"], view
                    direct = self.clip("locate-time", sample, view["utc"], "nearest")
                    split = self.clip("locate-time", planes[1], view["utc"], "nearest")
                    assert direct == split and split["frame_zero_based"] == i and split["delta_ticks"] == 0
                return "拆分后 FITS 序列第 1、3、12、24 帧按 UTC 查找均与原 SER 一致"
            if mode == "lrgb":
                stacks = []
                for plane in planes:
                    run = self.clip("stack", plane, "--percent", 25, "--ap-size", 48, "--target", "planet",
                                    "--threads", 2, "--output", self.folder / plane.stem, "--fits")
                    stacks.append(Path(run["outputs"][0]["file"]).with_suffix(".fits"))
                    assert fits_data(stacks[-1])[1].shape[0] == 1
                hdr, data = self.render("rgb-combine", stacks[1], self.folder / "LRGB.fits", "green", stacks[2],
                                        "blue", stacks[3], "luma", stacks[0], "registration", "平移到绿色",
                                        "luma-registration", "平移到 RGB", "blend", 0.6)
                assert data.shape == (3, info["height"], info["width"])
                assert np.max(abs(data[0]-data[1])) > 0.001
                return f"4 路单色序列分别选取 25% 叠加，再配准融合，{data.shape[2]}×{data.shape[1]} 彩色"
            rgb = self.folder / "recombined.smslist"
            self.image("apply-frames", planes[1], rgb, "frame-operation", "rgb-combine",
                       "green", planes[2], "blue", planes[3])
            for i in [1, 12, 24]:
                a, x = self.render("extract-frame", sample, self.folder / f"raw{i}.fits", "number", i)
                b, y = self.render("extract-frame", rgb, self.folder / f"rgb{i}.fits", "number", i)
                np.testing.assert_array_equal(x, y)
                assert a["DATE-AVG"] == b["DATE-AVG"]
            return "24 帧拆为 L/R/G/B，逐帧重组 RGB，第 1、12、24 帧像素及时间完全一致"
        flags = {"ap": [], "drizzle": ["--drizzle", 1.5], "cfa": ["--drizzle", 2, "--raw-cfa-drizzle"]}[mode]
        folder = self.folder / "stack"
        out = self.clip("stack", sample, "--percent", 25, "--ap-size", 48, "--target", "planet",
                        "--threads", 2, "--output", folder, "--fits", *flags)
        image = Path(out["outputs"][0]["file"])
        details = json.loads(image.with_suffix(".json").read_bytes())
        assert details["evaluated_frames"] == 24 and details["frames"] == 6
        assert details["contributing_utc_count"] == details["contributing_frames"] > 0
        assert details["alignment_points"] > 0
        factor = {"ap": 1, "drizzle": 1.5, "cfa": 2}[mode]
        assert all(details[key] == round(factor*info[key]) for key in ["width", "height"])
        path = image.with_suffix(".fits")
        hdr, pixels = fits_data(path)
        assert pixels.shape == (3, details["height"], details["width"])
        assert hdr["DATE-BEG"] <= hdr["DATE-AVG"] <= hdr["DATE-END"]
        aligned = self.folder / "aligned.fits"
        info = self.image("rgbalign", path, aligned)
        assert info["alignment"]["mode"] == "仅平移"
        saved, sharp = self.render("wavelet", aligned, self.folder / "sharp.fits")
        assert saved["DATE-AVG"] == hdr["DATE-AVG"] and np.ptp(sharp) > .01
        return f"{details['width']}×{details['height']}，{details['alignment_points']} AP，每点 6/24 帧，参与帧并集 {details['contributing_frames']}，全程 UTC"

    def report(self):
        passed = sum(r["pass"] for r in self.rows)
        content = ["# 工作台实拍处理回归", "", f"测试版本为 {self.release.name}，共 {len(self.rows)} 项，通过 {passed} 项。", "",
                   "静态图检查直方图、像素旋转、小波效果与已存在的拍摄中点。录像读取首、中、末帧，对 SER 另核对中心感光单元数值。叠加使用截取的 24 帧。这里检验处理引擎，不评价审美或界面手感。", "",
                   "|对象|流程|结果|详情|耗时（秒）|", "|---|---|---|---|---:|"]
        for row in self.rows:
            detail = str(row.get("details", row.get("error", ""))).replace("|", "／").replace("\n", " ")
            content.append(f"|{row['target']}|{row['name']}|{'通过' if row['pass'] else '失败'}|{detail}|{row['seconds']:.2f}|")
        content += ["", "完整输入路径见同目录 selection.json，逐项记录见 checks.json。", ""]
        (self.result / "实拍报告.md").write_text("\n".join(content), encoding="utf-8")
        return passed == len(self.rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release", type=Path, required=True)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--selection", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("run this test without -O")
    archive = args.archive.resolve()
    release = args.release.resolve()
    root = args.out.resolve()
    if root.is_relative_to(archive):
        parser.error("use an output directory outside the observation archive")
    os.environ.update(PATH=str(release)+os.pathsep+os.environ["PATH"], OMP_NUM_THREADS="2", RAYON_NUM_THREADS="2")
    selection = json.loads(args.selection.read_text(encoding="utf-8-sig")) if args.selection else discover(archive)
    root.mkdir(parents=True, exist_ok=True)
    target = Path(tempfile.mkdtemp(dir=root, prefix=datetime.now().strftime("%Y%m%d-%H%M%S-")))
    print(target, flush=True)
    dump(target / "selection.json", selection)
    trial = Trial(release, target)
    for name, source in selection.items():
        trial.check("静态图", name, trial.still, archive / source["stills"][0])
        trial.check("录像", name, trial.movie, archive / source["movie"])
    if "木星" in selection:
        j = selection["木星"]
        for mode, title in [("ranking", "评级择优"), ("channels", "通道拆合"), ("utc", "FITS 序列按 UTC 跳帧"),
                            ("lrgb", "分路叠加与合色"),
                            ("ap", "多点叠加"), ("drizzle", "1.5× Drizzle"), ("cfa", "2× CFA Drizzle")]:
            trial.check(title, "木星", trial.series, archive / j["movie"], mode)
        trial.check("滑窗去自转", "木星", trial.derotate, [archive / f for f in j["stills"]])
    return trial.report()


if __name__ == "__main__":
    raise SystemExit(0 if main() else 1)
