"""Exercise the image and stack modes through the shipped workbench workers."""
import argparse
import json
from pathlib import Path
import subprocess
import uuid

import numpy as np
from archive_regression import fits_data


def main(args):
    job = args.out.resolve() / uuid.uuid4().hex
    job.mkdir(parents=True)
    print(job, flush=True)
    rows = []
    sat = next((args.archive / "Sat/090126/AS_P20").glob("*.tif"))
    moon = next((args.archive / "Moon/010426/AS_P50").glob("*.tif"))
    jup = next((args.archive / "Jup/181126/pipp_20261119_053101").glob("*.ser"))
    session = next(jup.parent.glob("AS_P20/*.as3"))

    def run(exe, *command, reject=False):
        timeout=330 if exe=="sms_cli" else 240
        result = subprocess.run([args.release.resolve() / (exe + ".exe"), *map(str, command)],
                                capture_output=True, timeout=timeout)
        err = result.stderr.decode("utf8", "replace")
        if reject:
            assert result.returncode and err.strip(), command
            return
        if result.returncode:
            raise RuntimeError(err[-1800:])
        if exe != "sms_cli":
            return json.loads(result.stdout)

    def render(op, source, *fields):
        dest = job / (uuid.uuid4().hex + ".fits")
        run("pp_image", op, source, dest, *fields)
        return fits_data(dest)[1]

    def stack(source, *fields):
        dest = job / ("stack-" + uuid.uuid4().hex[:8])
        run("sms_cli", "stack", source, "--as3", session, "--output", dest,
            "--fits", "--no-tiff", "--no-png", "--sharpen", 0, "--percent", 25, *fields)
        report = json.loads((dest / "analysis.json").read_text(encoding="utf8"))
        assert len(report["frames"]) == 24 and report["alignment_points"]
        paths = sorted(p for p in dest.rglob("*.fits") if not p.stem.endswith("_conv"))
        assert len(paths)==1, paths
        return report, fits_data(paths[0])[1]

    def check(op, source, fn):
        try:
            details = fn()
            row = dict(tool=op, source=str(source), passed=True, details=details)
        except Exception as err:
            row = dict(tool=op, source=str(source), passed=False, error=repr(err))
        rows.append(row)
        print(row, flush=True)
        (job / "checks.json").write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf8")

    def close(a, b, tol=.00005):
        np.testing.assert_allclose(a, b, atol=tol, rtol=.000001)

    def difference(a, b, minimum=.0001):
        delta = float(np.max(np.abs(a-b)))
        assert delta > minimum, (delta, minimum)
        return delta

    base = render("convert", sat)
    assert base.shape[0] == 3
    if not args.only or args.only == "native":
        def levels():
            image = render("panel-levels", sat, "black", .02, "white", .72, "gamma", 2, "channel", "G")
            close(image[1], np.sqrt(np.clip((base[1]-.02)/.7, 0, 1)))
            np.testing.assert_array_equal(image[[0, 2]], base[[0, 2]])
            run("pp_image", "panel-levels", sat, job/"invalid.fits", "black", .6, "white", .3, reject=True)
            return {"changed_green": difference(image[1], base[1]), "unchanged": ["R", "B"]}
        check("panel-levels", sat, levels)

        def dimensions():
            _, h, w = base.shape
            doubled = render("panel-dimensions", sat, "width", 2*w, "kernel", "最近邻（复制像素）")
            np.testing.assert_array_equal(doubled, np.repeat(np.repeat(base, 2, 1), 2, 2))
            kernels = {}
            for k in ("Mitchell", "Lanczos 3", "B-Spline", "Bell"):
                im = render("panel-dimensions", sat, "width", 91, "height", 52, "aspect", "指定宽高", "kernel", k)
                assert im.shape == (3, 52, 91) and np.ptp(im) > .1
                kernels[k] = float(im.max())
            return {"replicated_pixels": int(doubled.size), "kernel_peaks": kernels}
        check("panel-dimensions", sat, dimensions)

        def swap():
            for order in ("RGB","RBG","GRB","GBR","BRG","BGR"):
                np.testing.assert_array_equal(render("panel-swap",sat,"order",order),base[["RGB".index(ch) for ch in order]])
            return {"exact_permutations":6}
        check("panel-swap",sat,swap)

        def clone():
            _,h,w=base.shape
            sx,sy=w//2,h//2
            # Overlap source and destination to detect feedback. Then repeat at the image border.
            for dx,dy,hard in [(sx+4,sy-2,False),(0,3,True)]:
                yy,xx=np.indices((h,w));radius=np.hypot(xx-dx,yy-dy)
                fromx=xx-dx+sx;fromy=yy-dy+sy
                patch=base[:,np.clip(fromy,0,h-1),np.clip(fromx,0,w-1)]
                valid=(fromx>=0)&(fromx<w)&(fromy>=0)&(fromy<h)&(radius<=13)
                alpha=.8*valid*(1 if hard else np.clip((13-radius)/6.5,0,1))
                out=render("panel-clone",sat,"x1",sx,"y1",sy,"x2",dx,"y2",dy,"radius",13,"feather",0 if hard else 50,"opacity",80)
                close(out,base+(patch-base)*alpha,1e-7)
                assert difference(out,base)>.001
            hard=render("panel-clone",sat,"x1",sx,"y1",sy,"x2",0,"y2",0,"radius",5,"feather",0)
            np.testing.assert_array_equal(hard[:,:3,:3],base[:,sy:sy+3,sx:sx+3])
            return {"overlap":True,"edge":True,"soft_radius":13,"opacity":.8}
        check("panel-clone",sat,clone)

        def profile():
            _,h,w=base.shape
            start=(int(w*.33),int(h*.42));end=(int(w*.72),int(h*.61))
            dest=job/"profile.fits"
            info=run("pp_image","intensity-profile",sat,dest,"x1",start[0],"y1",start[1],"x2",end[0],"y2",end[1],"samples",63)["profile"]
            np.testing.assert_array_equal(base,fits_data(dest)[1])
            assert info==json.loads(Path(str(dest)+".profile.json").read_text(encoding="utf8")) and info["planes"]==3
            values=[]
            for i,row in enumerate(info["rows"]):
                t=i/62;x,y=(a+(b-a)*t for a,b in zip(start,end))
                close([row["x"],row["y"]],[x,y],1e-9)
                u,v=int(x),int(y);fx=x-u;fy=y-v
                value=(base[:,v,u]*(1-fx)+base[:,v,u+1]*fx)*(1-fy)+(base[:,v+1,u]*(1-fx)+base[:,v+1,u+1]*fx)*fy
                close([row[c] for c in "rgb"],value,2e-6)
                values.append(row["distance"])
            close(values,np.linspace(0,np.hypot(end[0]-start[0],end[1]-start[1]),63),1e-8)
            return {"channels":3,"samples":63,"distance_px":values[-1]}
        check("intensity-profile",sat,profile)
        def canvas():
            fields=("left",3,"right",7,"top",2,"bottom",6)
            fixed=render("panel-canvas",sat,*fields,"adu",1701)
            edge=render("panel-canvas",sat,*fields,"fill","复制边缘")
            np.testing.assert_array_equal(edge,np.pad(base,((0,0),(2,6),(3,7)),mode="edge"))
            close(fixed,np.pad(base,((0,0),(2,6),(3,7)),constant_values=1701/65535),1e-7)
            return {"shape":list(edge.shape),"fill_adu":1701}
        check("panel-canvas",sat,canvas)

        def arithmetic():
            mono=job/"denominator.fits"
            run("pp_image","extract-channel",sat,mono,"channel","绿")
            data=fits_data(mono)[1]
            for name,ref in [("加",base+data),("减",base-data),("绝对差",abs(base-data)),("乘",base*data),
                             ("除",np.divide(base,data,out=np.zeros_like(base),where=data!=0))]:
                close(render("panel-arithmetic",sat,"operation",name,"operand","图像文件","operand-file",mono),ref,2e-6)
            signed=render("panel-arithmetic",sat,"operation","减","value",.5,"factor",2)
            close(signed,(base-.5)*2,1e-6)
            flat=render("panel-arithmetic",sat,"operation","除","operand","图像文件","operand-file",mono,"flat","乘以除数通道均值")
            close(flat,np.divide(base,data,out=np.zeros_like(base),where=data!=0)*np.mean(data,dtype=np.float64),2e-6)
            return {"operations":5,"signed_min":float(signed.min()),"flat_peak":float(flat.max())}
        check("panel-arithmetic",sat,arithmetic)

        def rate():
            common=("latitude",42,"reference-hours",10,"equator-km",70000,"polar-ratio",.93)
            def measure(unit,value,direction="逆自转（木星西经）"):
                dest=job/(uuid.uuid4().hex+".fits")
                info=run("pp_image","longitude-rate",sat,dest,*common,"direction",direction,"unit",unit,"value",value)["coordinates"]
                np.testing.assert_array_equal(fits_data(dest)[1],base)
                assert json.loads(Path(str(dest)+".coordinates.json").read_text(encoding="utf8"))==info
                return info
            ref=measure("经度漂移（°/日）",5)
            phi=np.deg2rad(42)
            radius=70000000*np.cos(phi)/np.sqrt(1-(1-.93**2)*np.sin(phi)**2)
            close(ref["prograde_m_s"],-radius*np.deg2rad(5)/86400,1e-9)
            close(ref["sidereal_hours"],8640/(864-5),1e-9)
            for u,v in [("相对风速（m/s，顺自转为正）",ref["prograde_m_s"]),("特征恒星周期（小时）",ref["sidereal_hours"])]:
                close(measure(u,v)["degrees_per_day"],5,1e-9)
            close(measure("经度漂移（°/日）",-5,"顺自转")["sidereal_hours"],ref["sidereal_hours"],1e-9)
            run("pp_image","longitude-rate",sat,job/"pole.fits","latitude",90,reject=True)
            return {"reference_hours":10,"latitude_deg":42,"degrees_per_day":5,"prograde_m_s":ref["prograde_m_s"],"sidereal_hours":ref["sidereal_hours"]}
        check("longitude-rate",sat,rate)

        def polar():
            # Fixed camera, measured input texture. The six analyzer responses have known ground truth.
            disk = render("crop", moon, "crop-x", 520, "crop-y", 1900, "crop-width", 160, "crop-height", 96)[0]
            disk[:3, :] = 0
            degree = np.linspace(.02, .52, disk.shape[1])[None, :]
            angle = np.linspace(6, 171, disk.shape[0])[:, None]
            fields = []
            for i, theta in enumerate([3, 29, 58, 94, 121, 163], 1):
                samples = disk*.5*(1+degree*np.cos(np.deg2rad(2*(theta-angle))))
                path = job/f"analyzer-{i}.fits"
                cards = [("SIMPLE", "T"), ("BITPIX", -32), ("NAXIS", 2), ("NAXIS1", disk.shape[1]), ("NAXIS2", disk.shape[0])]
                header = "".join(f"{k:8}= {v:>20}".ljust(80) for k,v in cards)+"END".ljust(80)
                pixels = samples[::-1].astype(">f4").tobytes()
                path.write_bytes(header.ljust(2880).encode("ascii") + pixels + bytes(-len(pixels)%2880))
                if i > 1:
                    fields += [f"plane{i}", path]
                fields += [f"angle{i}", theta]
            first = job/"analyzer-1.fits"
            mask = disk*.5 > .001
            assert mask.sum() > 1000
            errors = {}
            for mode, expected in [("线偏振度（比例）", degree), ("偏振角（半周归一化）", angle/180),
                                   ("总强度 I", disk), ("拟合残差 RMS", 0.)]:
                out = render("panel-polarization", first, *fields, "map", mode)[0]
                want = np.where(mask, expected, 0)
                close(out, want, .000002)
                errors[mode] = float(np.max(abs(out-want)))
            run("pp_image", "panel-polarization", first, job/"singular.fits", *fields,
                *(x for i in range(1,7) for x in (f"angle{i}", 0)), reject=True)
            return {"kind": "known analyzer modulation on real lunar intensity", "max_errors": errors}
        check("panel-polarization", moon, polar)

    if not args.only or args.only == "image":
        def multiply():
            out = render("imppg-exposure", sat, "factor", .65)
            close(out, .65*base)
            return {"factor": .65, "max_error": float(abs(out-.65*base).max())}
        check("imppg-exposure", sat, multiply)

        def split():
            errors = []
            for i,c in enumerate("RGB"):
                out = render("imppg-channel", sat, "channel", c)
                assert out.shape == base[i:i+1].shape
                close(out[0], base[i])
                errors.append(float(abs(out[0]-base[i]).max()))
            return {"max_errors_rgb": errors}
        check("imppg-channel", sat, split)

        def presets():
            xml=job/"红色通道.xml"
            xml.write_text('<imppg><lucy-richardson sigma="1.5" iterations="0" deringing="false"/>'
                           '<unsharp_mask_list><unsharp_mask adaptive="false" sigma="1" amount_min="1" amount_max="1" amount_threshold=".25" amount_width=".25"/></unsharp_mask_list>'
                           '<tone_curve smooth="false" is_gamma="false">0;0.12;1;0.92;</tone_curve>'
                           '<normalization enabled="false" min="0" max="1"/></imppg>',encoding="utf8")
            out=render("imppg-channel-settings", sat, "r", xml)
            close(out[0], .12+.8*base[0], .0002)
            close(out[1:], base[1:])
            return {"red_difference": difference(out[0],base[0]), "untouched_channels": ["G","B"]}
        check("imppg-channel-settings", sat, presets)
        for op, neutral, changed in [
            ("astro-equalize", ("strength",0), ("strength",17)),
            ("astro-hsl", ("hue",0,"sat",0,"light",0), ("hue",70,"sat",22,"light",9))]:
            def astro():
                ref = render(op, sat, *neutral)
                out = render(op, sat, *changed)
                close(ref, base, .005)
                return {"max_change": difference(ref,out,.005), "parameters": list(changed)}
            check(op,sat,astro)

    if not args.only or args.only == "sequence":
        series = job/"jupiter.ser"
        run("sms_cli","export-ser",jup,"--output",series,"--first",2,"--last",25)

        def pipp(op,*fields):
            dest=job/(uuid.uuid4().hex+".ser")
            r=run("pp_image",op,series,dest,*fields)
            assert r["frames"]==24
            return render("extract-frame",dest,"number",7)

        def exposure():
            ref = pipp("pipp-exposure","gain",1,"gamma",1)
            adjusted = pipp("pipp-exposure","gain",1.8,"gamma",1)
            curve = pipp("pipp-exposure","gain",1,"gamma",1.7)
            mask = (ref>.03)&(ref<.35)
            ratio = float(np.median(adjusted[mask]/ref[mask]))
            assert abs(ratio-1.8)<.04, ratio
            return {"gain_ratio":ratio,"gamma_delta":difference(ref,curve,.01),"frames":24}
        check("pipp-exposure",jup,exposure)

        def resize():
            a=pipp("pipp-resize","width",128)
            b=pipp("pipp-resize","width",128,"height",88,"aspect","指定宽高")
            assert a.shape[1:]==(128,128) and b.shape[1:]==(88,128) and np.ptp(b)>.05
            return {"dimensions":[list(a.shape),list(b.shape)],"frames":24}
        check("pipp-resize",jup,resize)

        def hist():
            a=pipp("pipp-histogram","white",45)
            scaled=pipp("pipp-histogram","white",80)
            b=pipp("pipp-histogram","white",80,"black","启用","rgb","独立拉伸")
            bypass=pipp("pipp-histogram","white-on","关闭","black","关闭")
            unity=pipp("pipp-exposure","gain",1,"gamma",1)
            close(bypass,unity)
            mask=(a>.04)&(a<.4)
            ratio=float(np.median(scaled[mask]/a[mask]))
            assert abs(ratio-80/45)<.005,ratio
            # PIPP's white point is a per-frame histogram stretch target.
            # An RGB-channel maximum may exceed it, especially with independent stretching.
            assert difference(scaled,b)>.003
            return {"observed_white_gain":ratio,"target_gain":80/45,"channel_peaks":[float(a.max()),float(b.max())],"frames":24}
        check("pipp-histogram",jup,hist)

        def still_and_list():
            still=render("pipp-resize",sat,"width",80,"height",64,"aspect","指定宽高")
            assert still.shape==(3,64,80) and np.ptp(still)>.1
            listfile=job/"重复拍摄顺序.smslist"
            other=job/"brighter.fits"
            run("pp_image","panel-arithmetic",sat,other,"operation","加","value",.1)
            listfile.write_text(f"{sat.resolve()}\n{other.resolve()}\n{sat.resolve()}\n",encoding="utf8")
            dest=job/"ordered.ser"
            assert run("pp_image","pipp-exposure",listfile,dest)["frames"]==3
            planes=[render("extract-frame",dest,"number",n) for n in (1,2,3)]
            close(planes[0],planes[2])
            close(float(np.median(planes[1]-planes[0])),.1,.0001)
            return {"static_fit":list(still.shape),"ordered_sequence_frames":3}
        check("pipp-still-and-ordered-sequence",sat,still_and_list)

        def drizzle():
            _, base_stack=stack(series,"--drizzle",1)
            shapes={}
            for mode,scale in [("Drizzle 1.5x",1.5),("Drizzle 3.0x",3)]:
                _,out=stack(series,"--drizzle",scale,"--drizzle-kernel","auto-gaussian")
                assert max(abs(np.array(out.shape[1:])-np.array(base_stack.shape[1:])*scale))<=3,(out.shape,base_stack.shape)
                assert np.ptp(out)>.03
                shapes[mode]=list(out.shape)
            mono=job/"mono-jupiter.ser"
            run("pp_image","pipp-mono",series,mono,"channels","G")
            _,one=stack(mono,"--drizzle",1)
            _,two=stack(mono,"--drizzle",1,"--resample-2x")
            assert np.max(abs(np.array(two.shape[1:])-np.array(one.shape[1:])*2))<=2,(one.shape,two.shape)
            shapes["Resample 2.0x (mono)"]=list(two.shape)
            return {"native": list(base_stack.shape),"outputs":shapes}
        check("as4-drizzle",jup,drizzle)

        def quality():
            outputs=[]
            used=[]
            for noise,local in [(2,"局部"),(8,"全局")]:
                report,out=stack(series,"--noise",noise,"--local-quality" if local=="局部" else "--global-quality")
                assert report["options"]["noise_robust"] == report["as4_workflow"]["noise_used"] == noise
                assert report["options"]["local_quality"] == (local=="局部")
                used.append([noise,local])
                assert np.ptp(out)>.05
                outputs.append(out)
            return {"max_change":difference(*outputs),"frames":24,"settings":used}
        check("as4-quality",jup,quality)

        def reference():
            _,auto=stack(series,"--reference-auto","--single-reference")
            report,manual=stack(series,"--reference",10,"--reference-center",75,"--double-reference")
            assert report["as4_workflow"]["reference_frames_used"]==10
            assert report["as4_workflow"]["reference_center_percent"]==75
            assert report["geometry"]["double_reference"]
            assert auto.shape==manual.shape
            return {"manual_frames":10,"central_portion":75,"double_reference":True,"max_change":difference(auto,manual)}
        check("as4-reference",jup,reference)
    return all(row["passed"] for row in rows)


if __name__ == "__main__":
    p=argparse.ArgumentParser()
    p.add_argument("--archive",type=Path,default=Path("E:/SharpCap"))
    p.add_argument("--release",type=Path,required=True)
    p.add_argument("--out",type=Path,required=True)
    p.add_argument("--only",choices=("native","image","sequence"))
    raise SystemExit(0 if main(p.parse_args()) else 1)
