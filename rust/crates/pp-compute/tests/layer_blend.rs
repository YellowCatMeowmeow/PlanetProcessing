use pp_compute::{
    Backend, Compute, ComputePolicy,
    sharpen::{Filter, Limb, Shape},
};
#[test]
fn disk_blends() {
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let size = Shape {
        width: 257,
        height: 255,
        channels: 3,
    };
    let n = size.width * size.height * size.channels;
    let a = (0..n)
        .map(|i| (i % 256) as f32 / 180. - 0.2)
        .collect::<Vec<_>>();
    let b = a.iter().rev().copied().collect::<Vec<_>>();
    let disk = Some(Limb {
        cx: 124.7,
        cy: 134.1,
        rx: 94.,
        ry: 86.,
        angle_rad: 0.7,
        inset: 3.,
        feather: 1.,
    });
    for mode in 0..=8 {
        let filter = Filter::Blend {
            enhanced: &b,
            mode,
            opacity: 0.73,
            disk,
            invert: mode % 2 == 1,
        };
        let run = |c: &Compute| c.sharpen(size, &a, filter, None, None, None).unwrap();
        let reference = run(&cpu);
        let test = run(&gpu);
        let mut peak = 0.0f32;
        let mut sum = 0.;
        for (x, y) in reference.pixels.iter().zip(test.pixels) {
            let d = (x - y).abs();
            assert!(d.is_finite());
            peak = peak.max(d);
            sum += d;
        }
        let mae = sum / n as f32;
        println!(
            "blend {mode} via {:?}, fallback {:?}, peak={peak} mae={mae}",
            test.backend, test.fallback
        );
        assert!(peak < 1e-3 && mae < 1e-4);
    }
    let fallback = Compute::new(ComputePolicy::Gpu(Some(usize::MAX)));
    let filter = Filter::Blend {
        enhanced: &b,
        mode: 0,
        opacity: 0.5,
        disk: None,
        invert: false,
    };
    let result = fallback
        .sharpen(size, &a, filter, None, None, None)
        .unwrap();
    assert_eq!(result.backend, Backend::Cpu);
    assert!(result.fallback.is_some());
    if std::env::var_os("PP_BENCH_BLEND").is_some() {
        for width in [2024, 3072] {
            let shape = Shape {
                width,
                height: width,
                channels: 1,
            };
            let a = vec![0.3; shape.width * shape.height];
            let b = vec![0.85; a.len()];
            let mut mask = disk.unwrap();
            mask.rx = 800.;
            mask.ry = 800.;
            mask.cx = 1000.;
            mask.cy = 1000.;
            mask.feather = 10.;
            let f = Filter::Blend {
                enhanced: &b,
                mode: 1,
                opacity: 0.8,
                disk: Some(mask),
                invert: false,
            };
            for c in [&cpu, &gpu] {
                let mut ms = vec![];
                for _ in 0..9 {
                    let t = std::time::Instant::now();
                    std::hint::black_box(c.sharpen(shape, &a, f, None, None, None).unwrap());
                    ms.push(t.elapsed().as_secs_f32() * 1000.);
                }
                ms.sort_by(f32::total_cmp);
                println!("{width}x{width} {:?} median {:.3} ms", c.policy(), ms[4]);
            }
        }
    }
}
