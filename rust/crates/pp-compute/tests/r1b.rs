use pp_compute::{
    Backend, Compute, ComputePolicy, adapters,
    derotate::{Canvas, Disk, Projection},
    post::SpatialFilter,
    sharpen::{Filter, Shape, Wiener},
};
use pp_core::{Channels, Image, fits, utc};
use std::{
    env, fs,
    path::{Path, PathBuf},
    process::Command,
    time::Instant,
};

fn fixture(shape: Shape, frame: usize) -> Vec<f32> {
    let (w, h) = (shape.width, shape.height);
    (0..w * h)
        .flat_map(|i| {
            let (x, y) = ((i % w) as f32 / w as f32, (i / w) as f32 / h as f32);
            let u = (x - 0.51) * 2.8;
            let v = (y - 0.49) * 2.9;
            let depth = (1. - u * u - v * v).max(0.).sqrt();
            let edge = (x.min(1. - x) * y.min(1. - y) * 36.).min(1.);
            let detail = (u * 14. + frame as f32 * 0.11).cos() * (v * 36.).sin() * 0.05;
            let base = edge * (0.01 + 0.008 * x + 0.006 * y + (0.5 + detail) * depth);
            (0..shape.channels).map(move |c| (1. - c as f32 * 0.12) * base)
        })
        .collect()
}

fn errors(a: &[f32], b: &[f32]) -> (f64, f32) {
    assert_eq!(a.len(), b.len());
    let mut max = 0f32;
    let mut total = 0.;
    for (&x, &y) in a.iter().zip(b) {
        assert!(x.is_finite() && y.is_finite(), "non-finite pixel");
        let e = (x - y).abs();
        max = max.max(e);
        total += f64::from(e);
    }
    (total / a.len() as f64, max)
}

fn assure_gpu(backend: Backend) {
    match backend {
        Backend::Gpu(i) => eprintln!("GPU: {} ({})", adapters()[i].name, adapters()[i].backend),
        Backend::Cpu => assert_ne!(
            env::var("PP_REQUIRE_GPU").as_deref(),
            Ok("1"),
            "hardware GPU required"
        ),
    }
}

fn disk(shape: Shape, pa: f64, latitude: f64) -> Disk {
    let (sin_pa, cos_pa) = pa.sin_cos();
    let (sin_lat, cos_lat) = latitude.sin_cos();
    Disk {
        cx: shape.width as f64 * 0.51,
        cy: shape.height as f64 * 0.49,
        rx: shape.width as f64 / 2.8,
        ry: shape.height as f64 / 2.9,
        cos_pa,
        sin_pa,
        cos_lat,
        sin_lat,
    }
}

fn combine(engine: &Compute, shape: Shape, count: usize) -> (Backend, Vec<f32>) {
    let reference = fixture(shape, 0);
    let mut reference_disk = disk(shape, 0.11, -0.03);
    reference_disk.cx += 0.17;
    let canvas = Canvas {
        shape,
        disk: disk(shape, 0.02, 0.06),
        reference: reference_disk,
        limb_darkening: 0.78,
    };
    let mut stream = engine.derotation(canvas, count, false).unwrap();
    let backend = stream.backend();
    for i in 0..count {
        // Alternate crop sizes with different geometry and nonuniform contributions.
        let input_shape = if i % 2 == 0 {
            shape
        } else {
            Shape {
                width: shape.width - 7,
                height: shape.height - 3,
                ..shape
            }
        };
        let input = fixture(input_shape, i);
        let mut d = disk(input_shape, 0.11 + i as f64 * 0.004, -0.03);
        d.cx += 0.17;
        stream
            .push(
                input_shape,
                &input,
                Projection {
                    disk: d,
                    angle: (i as f64 - (count / 2) as f64) * 0.057,
                    weight: if i % 5 == 2 {
                        0.
                    } else {
                        (1. + (i % 4) as f64) / 4.
                    },
                },
            )
            .unwrap();
    }
    (backend, stream.finish(&reference).unwrap())
}

#[test]
fn streaming_projection_cpu_gpu() {
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let fallback = Compute::new(ComputePolicy::Gpu(Some(usize::MAX)));
    for channels in [1, 3] {
        let shape = Shape {
            width: 401,
            height: 337,
            channels,
        };
        let (_, expected) = combine(&cpu, shape, 7);
        let (backend, actual) = combine(&gpu, shape, 7);
        assure_gpu(backend);
        let (mae, max) = errors(&expected, &actual);
        eprintln!("Streaming {channels} channel(s), MAE={mae:e}, max={max:e}");
        assert!(mae < 1e-4 && max < 1e-3);
    }
    assert_eq!(
        combine(
            &fallback,
            Shape {
                width: 55,
                height: 44,
                channels: 1
            },
            3
        )
        .0,
        Backend::Cpu
    );
}

#[test]
fn near_sensor_crop_requests_cpu_replay() {
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let shape = Shape {
        width: 64,
        height: 64,
        channels: 1,
    };
    let disk = Disk {
        cx: 32.,
        cy: 32.,
        rx: 42.,
        ry: 42.,
        cos_pa: 1.,
        sin_pa: 0.,
        cos_lat: 1.,
        sin_lat: 0.,
    };
    let canvas = Canvas {
        shape,
        disk,
        reference: disk,
        limb_darkening: 1.,
    };
    let projection = Projection {
        disk,
        weight: 1.,
        angle: 0.,
    };
    let data = vec![0.375; 64 * 64];
    let mut stream = gpu.derotation(canvas, 2, false).unwrap();
    if matches!(stream.backend(), Backend::Gpu(_)) {
        stream.push(shape, &data, projection).unwrap();
        stream.push(shape, &data, projection).unwrap();
        assert!(matches!(
            stream.finish(&data),
            Err(pp_compute::derotate::Error::Gpu(_))
        ));
    }
    let mut cpu = gpu.derotation(canvas, 2, true).unwrap();
    cpu.push(shape, &data, projection).unwrap();
    cpu.push(shape, &data, projection).unwrap();
    assert!(errors(&cpu.finish(&data).unwrap(), &data).1 < 1e-6);
}

#[test]
fn wiener_auto_threshold_and_spatial_backends() {
    let auto = Compute::new(ComputePolicy::Auto);
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let small = Shape {
        width: 161,
        height: 103,
        channels: 3,
    };
    let data = fixture(small, 0);
    assert_eq!(
        auto.sharpen(
            small,
            &data,
            Filter::Spatial(SpatialFilter::Gaussian { sigma: 1. }),
            None,
            None,
            None
        )
        .unwrap()
        .backend,
        Backend::Cpu
    );
    let large = Shape {
        width: 512,
        height: 512,
        channels: 1,
    };
    assert_eq!(
        auto.sharpen(
            large,
            &fixture(large, 0),
            Filter::Wiener(Wiener {
                strength: 2.,
                psf: 1.
            }),
            None,
            None,
            None
        )
        .unwrap()
        .backend,
        Backend::Cpu
    );
    assure_gpu(
        auto.sharpen(
            large,
            &fixture(large, 0),
            Filter::Spatial(SpatialFilter::Gaussian { sigma: 1. }),
            None,
            None,
            None,
        )
        .unwrap()
        .backend,
    );
    let mut taps = [0.; 25];
    taps[12] = 1.8;
    taps[7] = -0.2;
    taps[11] = -0.2;
    taps[13] = -0.2;
    taps[17] = -0.2;
    for op in [
        SpatialFilter::Kernel {
            weights: taps,
            offset: 0.02,
            detail_gain: None,
        },
        SpatialFilter::Kernel {
            weights: taps,
            offset: 0.02,
            detail_gain: Some(2.5),
        },
        SpatialFilter::Gaussian { sigma: 2.25 },
        SpatialFilter::Median {
            radius: 3,
            impulse_threshold: None,
        },
        SpatialFilter::Median {
            radius: 1,
            impulse_threshold: Some(0.12),
        },
        SpatialFilter::Bilateral {
            radius: 3,
            sigma_space: 1.9,
            sigma_range: 0.08,
        },
        SpatialFilter::Chroma { sigma: 1.75 },
        SpatialFilter::ColorDenoise {
            sigma: 1.7,
            saturation: 1.2,
            gain: 0.95,
        },
    ] {
        let expected = cpu
            .sharpen(small, &data, Filter::Spatial(op), None, None, None)
            .unwrap();
        let actual = gpu
            .sharpen(small, &data, Filter::Spatial(op), None, None, None)
            .unwrap();
        if let Some(reason) = &actual.fallback {
            eprintln!("spatial fallback: {reason}");
        }
        assure_gpu(actual.backend);
        let (mae, max) = errors(&expected.pixels, &actual.pixels);
        assert!(mae < 1e-4 && max < 1e-3, "spatial MAE {mae:e} max {max:e}");
    }
}

fn paths() -> Option<(PathBuf, PathBuf)> {
    let Some(reference) = env::var_os("PP_CPP_REFERENCE_WORKER") else {
        eprintln!("Set PP_CPP_REFERENCE_WORKER to the worker built with PP_RUST_SHARPEN=OFF.");
        return None;
    };
    let rust = env::var_os("PP_CPP_WORKER").expect("PP_CPP_WORKER");
    Some((reference.into(), rust.into()))
}

fn run(worker: &Path, operation: &str, source: &Path, dest: &Path, params: &[&str], policy: &str) {
    let output = Command::new(worker)
        .arg(operation)
        .arg(source)
        .arg(dest)
        .args(params)
        .env("PP_COMPUTE_BACKEND", policy)
        .env("PP_COMPUTE_LOG", "1")
        .output()
        .unwrap();
    assert!(
        output.status.success(),
        "{operation} {params:?}: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    if policy == "gpu" && env::var("PP_REQUIRE_GPU").as_deref() == Ok("1") {
        assert!(
            String::from_utf8_lossy(&output.stderr).contains("backend=GPU"),
            "{operation}: {}",
            String::from_utf8_lossy(&output.stderr)
        );
    }
}

fn write_fixture(path: &Path, s: Shape, pixels: Vec<f32>, ticks: Option<u64>) {
    let format = if s.channels == 3 {
        Channels::Rgb
    } else {
        Channels::Mono
    };
    let image = Image::from_pixels(s.width as u32, s.height as u32, format, pixels).unwrap();
    let mut header = fits::Header::new(&image, fits::Bitpix::F32).unwrap();
    if let Some(t) = ticks {
        header.set_text("OBJECT", "Jupiter").unwrap();
        for (key, delta) in [
            (fits::DateKey::Beg, 0),
            (fits::DateKey::Avg, 31),
            (fits::DateKey::End, 73),
        ] {
            header.set_utc(key, t + delta).unwrap();
        }
    }
    fits::write(path, &image, &header).unwrap();
}

#[test]
fn worker_post_processing_matches_cpp() {
    let Some((cpp, rust)) = paths() else { return };
    let tmp = tempfile::tempdir().unwrap();
    let file = |name: &str| tmp.path().join(name);
    let source = file("synthetic.fits");
    let shape = Shape {
        width: 683,
        height: 507,
        channels: 3,
    };
    write_fixture(&source, shape, fixture(shape, 0), None);
    let samples = file("samples.csv");
    fs::write(&samples, "35,39,22\n648,42,24\n37,468,21\n647,470,28\n").unwrap();
    let cases: &[(&str, &[&str], bool)] = &[
        (
            "panel-kernel",
            &[
                "k22", "6", "k21", "-1", "k23", "-1", "k12", "-1", "k32", "-1", "divisor", "3",
                "offset", "0.07",
            ],
            true,
        ),
        ("registax-filter", &["gain-1", "3.2"], true),
        ("menu-gaussian", &["sigma", "2.2"], true),
        ("menu-median", &["radius", "2"], true),
        ("menu-impulse", &["radius", "1", "threshold", "0.035"], true),
        ("denoise", &["radius", "1"], true),
        (
            "bilateral",
            &["radius", "2", "sigma", "1.8", "range", "0.075"],
            true,
        ),
        ("chroma", &["sigma", "1.65"], true),
        (
            "astro-noise",
            &["radius", "1.65", "sat", "18", "gain", "110"],
            true,
        ),
        (
            "curve",
            &[
                "curve-points",
                "[[0,0.02],[0.18,0.31],[0.59,0.48],[0.8,0.92],[1,1]]",
                "smooth",
                "1",
            ],
            false,
        ),
        ("imppg-curve", &["x", "0.37", "y", "0.61"], false),
        (
            "stretch",
            &["black", "0.015", "white", "0.87", "mid", "0.4"],
            false,
        ),
        (
            "stretch",
            &[
                "stretch-mode",
                "auto",
                "blend",
                "0.71",
                "black-percent",
                "0.6",
                "white-percent",
                "98",
            ],
            false,
        ),
        ("auto-stretch", &[], false),
        (
            "stretch",
            &[
                "stretch-mode",
                "levels",
                "channel",
                "B",
                "black",
                "0.1",
                "white",
                "0.89",
                "gamma",
                "1.7",
            ],
            false,
        ),
        (
            "stretch",
            &[
                "stretch-mode",
                "gamma",
                "gain",
                "1.28",
                "offset",
                "-0.02",
                "gamma",
                "2.2",
            ],
            false,
        ),
        (
            "stretch",
            &["stretch-mode", "normalize", "low", "0.04", "high", "0.92"],
            false,
        ),
        (
            "rgb-shift",
            &[
                "red-x",
                "-1.24",
                "red-y",
                ".38",
                "red-scale",
                "1.003",
                "blue-x",
                "0.67",
                "blue-scale",
                ".993",
            ],
            false,
        ),
        (
            "rgb-shift",
            &["resampling", "双线性", "red-x", "1.21", "blue-y", "-0.62"],
            false,
        ),
        (
            "color-calibrate",
            &[
                "white-x",
                "328",
                "white-y",
                "244",
                "white-width",
                "28",
                "white-height",
                "20",
                "background-x",
                "15",
                "background-y",
                "12",
                "background-width",
                "24",
                "background-height",
                "27",
            ],
            false,
        ),
        (
            "background-plane",
            &[
                "samples",
                samples.to_str().unwrap(),
                "strength",
                "0.74",
                "background-mode",
                "中和背景颜色",
            ],
            false,
        ),
    ];
    for (i, (op, params, gpu)) in cases.iter().enumerate() {
        let cpp_output = file(&format!("{i}-cpp.fits"));
        let cpu_output = file(&format!("{i}-cpu.fits"));
        run(&cpp, op, &source, &cpp_output, params, "cpu");
        run(&rust, op, &source, &cpu_output, params, "cpu");
        let a = fits::read(cpp_output).unwrap().image;
        let b = fits::read(cpu_output).unwrap().image;
        let (mae, max) = errors(a.pixels(), b.pixels());
        eprintln!("{op} CPU vs C++ MAE={mae:e}, max={max:e}");
        assert!(max < 1e-5, "{op} {params:?}: MAE={mae:e} max={max:e}");
        if *gpu {
            let gpu_output = file(&format!("{i}-gpu.fits"));
            run(&rust, op, &source, &gpu_output, params, "gpu");
            let c = fits::read(gpu_output).unwrap().image;
            let (mae, max) = errors(a.pixels(), c.pixels());
            eprintln!("{op} GPU vs C++ MAE={mae:e}, max={max:e}");
            assert!(max < 1e-3, "{op} {params:?}: MAE={mae:e} max={max:e}");
        }
    }
}

#[test]
fn worker_derotation_matches_cpp_and_preserves_fits_times() {
    let Some((cpp, rust)) = paths() else { return };
    let tmp = tempfile::tempdir().unwrap();
    let frames = tmp.path().join("frames");
    fs::create_dir(&frames).unwrap();
    let shape = Shape {
        width: 531,
        height: 489,
        channels: 3,
    };
    let t = utc::parse("2026-11-30T23:40:49.1234567Z").unwrap();
    for i in 0..4 {
        write_fixture(
            &frames.join(format!("Jupiter-{i}.fits")),
            shape,
            fixture(shape, i).into_iter().map(|v| v + 0.05).collect(),
            Some(t + i as u64 * 1_031_234_567),
        );
    }
    let cal = tmp.path().join("calibration.json");
    run(
        &cpp,
        "derotation-calibrate",
        &frames,
        &cal,
        &[
            "target",
            "Jupiter",
            "geometry-mode",
            "manual",
            "cx",
            "270.81",
            "cy",
            "239.61",
            "radius",
            "191",
            "pa",
            "18",
        ],
        "cpu",
    );
    let mut options = [
        "calibrations",
        cal.to_str().unwrap(),
        "weights",
        "1,0.25,0,1.75",
        "limb-darkening",
        "0.78",
        "output-orientation",
        "north",
    ];
    let output = |key: &str| {
        let path = tmp.path().join(key);
        fs::create_dir(&path).unwrap();
        path.join("master.fits")
    };
    for orientation in ["north", "reference"] {
        options[7] = orientation;
        let a = output(&format!("{orientation}-cpp"));
        let b = output(&format!("{orientation}-cpu"));
        let c = output(&format!("{orientation}-gpu"));
        run(&cpp, "derotate-combine", &frames, &a, &options, "cpu");
        run(&rust, "derotate-combine", &frames, &b, &options, "cpu");
        run(&rust, "derotate-combine", &frames, &c, &options, "gpu");
        let (a, b, c) = (
            fits::read(a).unwrap(),
            fits::read(b).unwrap(),
            fits::read(c).unwrap(),
        );
        assert_eq!(a.header.observation(), b.header.observation());
        assert_eq!(a.header.observation(), c.header.observation());
        let obs = a.header.observation();
        assert_eq!(obs.date_beg, Some(t));
        assert_eq!(obs.date_end, Some(t + 3 * 1_031_234_567 + 73));
        assert!(obs.date_avg.is_some());
        let (mae, max) = errors(a.image.pixels(), b.image.pixels());
        eprintln!("C++ vs Rust CPU derotation ({orientation}) MAE={mae:e}, max={max:e}; {obs:?}");
        assert!(max < 1e-5);
        let (mae, max) = errors(a.image.pixels(), c.image.pixels());
        eprintln!("C++ vs Rust GPU derotation ({orientation}) MAE={mae:e}, max={max:e}");
        assert!(mae < 1e-4 && max < 1e-3);
    }
}

#[test]
#[ignore = "explicit multi-frame projection benchmark"]
fn derotation_benchmark() {
    let shape = Shape {
        width: 2048,
        height: 2048,
        channels: 1,
    };
    let (cpu, gpu) = (
        Compute::new(ComputePolicy::Cpu),
        Compute::new(ComputePolicy::Gpu(None)),
    );
    let warm_shape = Shape {
        width: 96,
        height: 96,
        channels: 1,
    };
    combine(&cpu, warm_shape, 2);
    assure_gpu(combine(&gpu, warm_shape, 2).0);
    let samples: Vec<_> = (0..12).map(|n| fixture(shape, n)).collect();
    let run = |engine: &Compute| {
        let start = Instant::now();
        let canvas = Canvas {
            shape,
            disk: disk(shape, 0., 0.02),
            reference: disk(shape, 0.15, -0.02),
            limb_darkening: 0.78,
        };
        let mut job = engine.derotation(canvas, samples.len(), false).unwrap();
        let backend = job.backend();
        for (i, frame) in samples.iter().enumerate() {
            job.push(
                shape,
                frame,
                Projection {
                    disk: canvas.reference,
                    angle: (i as f64 - 6.) * 0.045,
                    weight: (4 + i % 3) as f64 / 6.,
                },
            )
            .unwrap();
        }
        let pixels = job.finish(&samples[6]).unwrap();
        (backend, pixels, start.elapsed().as_secs_f64() * 1000.)
    };
    let (_, a, cpu_ms) = run(&cpu);
    let (backend, b, gpu_ms) = run(&gpu);
    assure_gpu(backend);
    let (mae, max) = errors(&a, &b);
    assert!(mae < 1e-4 && max < 1e-3);
    eprintln!(
        "12 × 2048×2048 mono; CPU={cpu_ms:.2} ms; GPU={gpu_ms:.2} ms; MAE={mae:e}; MaxAbsErr={max:e}"
    );
}
