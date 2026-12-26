use pp_compute::{
    Backend, Compute, ComputePolicy, adapters,
    sharpen::{
        Filter, Limb, Psf, RichardsonLucy, RwvLayer, Shape, SharpenError, Unsharp, Wavelet, Wiener,
    },
};
use pp_core::{Channels, Image, fits};
use std::{
    env,
    path::{Path, PathBuf},
    process::Command,
    time::Instant,
};

fn image(width: usize, height: usize, channels: usize) -> Vec<f32> {
    (0..width * height)
        .flat_map(|i| {
            let x = ((i % width) as f32 + 0.5) / width as f32 - 0.5;
            let y = ((i / width) as f32 + 0.5) / height as f32 - 0.5;
            let r2 = (x * x + 1.3 * y * y) / 0.40f32.powi(2);
            let noise = ((i * 7919 % 5003) as f32 / 5003. - 0.5) * 0.007;
            let stripes =
                (48. * y + (36. * x).sin()).sin() * 0.07 + (93. * x + 180. * y).sin() * 0.025;
            let value = if r2 < 1. {
                0.18 + (0.30 + stripes) * (1. - r2).sqrt()
            } else {
                0.008
            };
            (0..channels).map(move |channel| value * (1. - 0.09 * channel as f32) + noise)
        })
        .collect()
}

fn limb(shape: Shape) -> Limb {
    Limb {
        cx: shape.width as f64 / 2.,
        cy: shape.height as f64 / 2.,
        rx: shape.width as f64 * 0.4,
        ry: shape.width as f64 * 0.35,
        angle_rad: 19f64.to_radians(),
        inset: 1.,
        feather: 8.,
    }
}

fn stats(a: &[f32], b: &[f32]) -> (f64, f32) {
    assert_eq!(a.len(), b.len());
    let mut total = 0.;
    let mut max = 0f32;
    for (&a, &b) in a.iter().zip(b) {
        assert!(
            a.is_finite() && b.is_finite(),
            "non-finite output: {a}, {b}"
        );
        let d = (a - b).abs();
        total += f64::from(d);
        max = max.max(d);
    }
    (total / a.len() as f64, max)
}

struct Case<'a> {
    name: &'static str,
    filter: Filter<'a>,
    flags: &'a [&'a str],
    loose: bool,
}

const PSF: &[f32] = &[0.03, 0.08, 0., 0.14, 0.42, 0.09, 0.04, 0.15, 0.05];
const RL: RichardsonLucy<'_> = RichardsonLucy {
    sigma: 2.5,
    iterations: 10,
    blend: 0.65,
    dark_mask: true,
    deringing: true,
    psf: None,
};
const CLASSIC: Unsharp = Unsharp::Classic { amount: 0.75 };

fn cases() -> Vec<Case<'static>> {
    vec![
        Case {
            name: "wavelet",
            filter: Filter::Wavelet(Wavelet::Bands {
                hf_size: 0.65,
                hf_gain: 120.,
                lf_size: 7.3,
                lf_gain: 35.,
                noise: 30.,
            }),
            flags: &[
                "hfSize", "0.65", "hfGain", "120", "lfSize", "7.3", "lfGain", "35", "noise", "30",
            ],
            loose: false,
        },
        Case {
            name: "wavelet-layers",
            filter: Filter::Wavelet(Wavelet::Layers {
                gains: [145., -30., 28., 12., 4., 10.],
                noise: 22.,
            }),
            flags: &[
                "layer-1", "145", "layer-2", "-30", "layer-3", "28", "layer-4", "12", "layer-5",
                "4", "layer-6", "10", "noise", "22",
            ],
            loose: false,
        },
        Case {
            name: "rwv-wavelets",
            filter: Filter::Wavelet(Wavelet::Rwv {
                layers: std::array::from_fn(|i| RwvLayer {
                    sigma: (1. + i as f64 * 4.) * 0.6,
                    gain: if i < 2 {
                        1.2
                    } else if i == 4 {
                        0.22
                    } else {
                        0.
                    },
                    denoise: if i == 0 { 1.2 } else { 0. },
                }),
                linked: true,
            }),
            flags: &[
                "step",
                "3",
                "gain-1",
                "1.2",
                "gain-2",
                "1.2",
                "gain-5",
                "0.22",
                "denoise-1",
                "1.2",
            ],
            loose: false,
        },
        Case {
            name: "rl",
            filter: Filter::RichardsonLucy(RL),
            flags: &["iterations", "10", "deringing", "启用"],
            loose: true,
        },
        Case {
            name: "rl",
            filter: Filter::RichardsonLucy(RichardsonLucy {
                iterations: 5,
                dark_mask: false,
                deringing: false,
                psf: Some(Psf {
                    width: 3,
                    height: 3,
                    values: PSF,
                }),
                ..RL
            }),
            flags: &[],
            loose: true,
        },
        Case {
            name: "wiener",
            filter: Filter::Wiener(Wiener {
                strength: 2.3,
                psf: 1.8,
            }),
            flags: &["strength", "2.3", "psf", "1.8"],
            loose: true,
        },
        Case {
            name: "unsharp",
            filter: Filter::Unsharp(CLASSIC),
            flags: &["amount", "0.75"],
            loose: false,
        },
        Case {
            name: "unsharp",
            filter: Filter::Unsharp(Unsharp::Fixed {
                sigma: 2.4,
                amount: 1.35,
            }),
            flags: &["usm-mode", "fixed", "sigma", "2.4", "fixed-gain", "1.35"],
            loose: false,
        },
        Case {
            name: "unsharp",
            filter: Filter::Unsharp(Unsharp::Adaptive {
                sigma: 1.8,
                min: 0.5,
                max: 2.1,
                threshold: 0.28,
                width: 0.17,
            }),
            flags: &[
                "usm-mode",
                "adaptive",
                "sigma",
                "1.8",
                "min",
                "0.5",
                "max",
                "2.1",
                "threshold",
                "0.28",
                "width",
                "0.17",
            ],
            loose: false,
        },
    ]
}

fn require_gpu(backend: Backend, label: &str) {
    if let Backend::Gpu(index) = backend {
        eprintln!(
            "{label}: {} ({})",
            adapters()[index].name,
            adapters()[index].backend
        );
    } else {
        assert_ne!(
            env::var("PP_REQUIRE_GPU").as_deref(),
            Ok("1"),
            "{label}: hardware GPU required"
        );
        eprintln!("{label}: CPU fallback");
    }
}

#[test]
fn cpu_routing_cancellation_and_limb_endpoints() {
    let shape = Shape {
        width: 39,
        height: 29,
        channels: 1,
    };
    let source = image(shape.width, shape.height, shape.channels);
    let cpu = Compute::new(ComputePolicy::Cpu);
    let auto = Compute::new(ComputePolicy::Auto);
    let bad_gpu = Compute::new(ComputePolicy::Gpu(Some(usize::MAX)));
    for engine in [&cpu, &auto, &bad_gpu] {
        let other = vec![1.; source.len()];
        let settings = Filter::Protect {
            enhanced: &other,
            limb: Limb {
                cx: 19.,
                cy: 14.,
                rx: 13.,
                ry: 10.,
                feather: 3.,
                ..limb(shape)
            },
        };
        let output = engine
            .sharpen(shape, &source, settings, None, None, None)
            .unwrap();
        assert_eq!(output.backend, Backend::Cpu);
        assert_eq!(output.pixels[0], source[0]);
        assert_eq!(output.pixels[14 * shape.width + 19], 1.);
        assert_eq!(output.fallback.is_some(), std::ptr::eq(engine, &bad_gpu));
    }
    let mut called = Vec::new();
    let mut callback = |done, total| {
        called.push((done, total));
        done < 2
    };
    let res = cpu.sharpen(
        shape,
        &source,
        Filter::RichardsonLucy(RL),
        None,
        None,
        Some(&mut callback),
    );
    assert!(matches!(res, Err(SharpenError::Cancelled)));
    assert_eq!(called, [(0, 10), (1, 10), (2, 10)]);
}

#[test]
fn sharpen_cpu_gpu_numeric_gate() {
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let shape = Shape {
        width: 263,
        height: 203,
        channels: 3,
    };
    let source = image(shape.width, shape.height, shape.channels);
    let edge = limb(shape);
    let enhanced: Vec<_> = source.iter().map(|v| v + 0.25).collect();
    for case in cases().into_iter().chain([Case {
        name: "limb",
        filter: Filter::Protect {
            enhanced: &enhanced,
            limb: edge,
        },
        flags: &[],
        loose: false,
    }]) {
        for guard in [None, Some(edge)] {
            if matches!(case.filter, Filter::Protect { .. }) && guard.is_some() {
                continue;
            }
            let expected = cpu
                .sharpen(shape, &source, case.filter, guard, None, None)
                .unwrap();
            let actual = gpu
                .sharpen(shape, &source, case.filter, guard, None, None)
                .unwrap();
            if let Some(reason) = &actual.fallback {
                eprintln!("{}: {reason}", case.name);
            }
            require_gpu(actual.backend, case.name);
            let (mae, max) = stats(&expected.pixels, &actual.pixels);
            eprintln!(
                "{} edge={} MAE={mae:e} MaxAbsErr={max:e}",
                case.name,
                guard.is_some()
            );
            if case.loose {
                assert!(mae < 5e-4);
            } else {
                assert!(mae < 1e-4 && max < 1e-3);
            }
        }
    }
    let auto_shape = Shape {
        width: 256,
        height: 256,
        channels: 1,
    };
    let auto = Compute::new(ComputePolicy::Auto);
    let input = image(256, 256, 1);
    let result = auto
        .sharpen(
            auto_shape,
            &input,
            Filter::RichardsonLucy(RL),
            None,
            None,
            None,
        )
        .unwrap();
    require_gpu(result.backend, "auto RL at 256×256 and 10 iterations");
}

fn write_fits(path: &Path, shape: Shape, input: &[f32]) {
    let channels = if shape.channels == 3 {
        Channels::Rgb
    } else {
        Channels::Mono
    };
    let image = Image::from_pixels(
        shape.width as u32,
        shape.height as u32,
        channels,
        input.to_vec(),
    )
    .unwrap();
    let header = fits::Header::new(&image, fits::Bitpix::F32).unwrap();
    fits::write(path, &image, &header).unwrap();
}

fn run_worker(
    worker: &Path,
    label: &str,
    source: &Path,
    output: &Path,
    args: &[&str],
    backend: &str,
) -> Vec<f32> {
    let result = Command::new(worker)
        .arg(label)
        .arg(source)
        .arg(output)
        .args(args)
        .env("PP_COMPUTE_BACKEND", backend)
        .env("PP_COMPUTE_LOG", "1")
        .output()
        .unwrap();
    assert!(
        result.status.success(),
        "{label} {args:?}: {}",
        String::from_utf8_lossy(&result.stderr)
    );
    if backend == "gpu" && env::var("PP_REQUIRE_GPU").as_deref() == Ok("1") {
        assert!(
            String::from_utf8_lossy(&result.stderr).contains("backend=GPU"),
            "{label}: {}",
            String::from_utf8_lossy(&result.stderr)
        );
    }
    fits::read(output).unwrap().image.pixels().to_vec()
}

#[test]
fn cpp_rust_cpu_gpu_parity() {
    let Some(reference) = env::var_os("PP_CPP_REFERENCE_WORKER").map(PathBuf::from) else {
        eprintln!(
            "Set PP_CPP_REFERENCE_WORKER to a pp_image built with PP_RUST_SHARPEN=OFF to compare C++."
        );
        return;
    };
    let worker = PathBuf::from(env::var_os("PP_CPP_WORKER").expect("PP_CPP_WORKER"));
    assert_ne!(
        reference.canonicalize().unwrap(),
        worker.canonicalize().unwrap()
    );
    let temp = tempfile::tempdir().unwrap();
    let src = temp.path().join("image.fits");
    let shape = Shape {
        width: 263,
        height: 251,
        channels: 3,
    };
    let source = image(shape.width, shape.height, shape.channels);
    write_fits(&src, shape, &source);
    let psf = temp.path().join("psf.fits");
    write_fits(
        &psf,
        Shape {
            width: 3,
            height: 3,
            channels: 1,
        },
        PSF,
    );
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let edge = Limb {
        ry: shape.width as f64 * 0.4 * 0.875,
        ..limb(shape)
    };
    for (i, case) in cases().into_iter().enumerate() {
        let mut flags = case.flags.to_vec();
        if matches!(case.filter, Filter::RichardsonLucy(p) if p.psf.is_some()) {
            flags.extend([
                "iterations",
                "5",
                "dark-mask",
                "关闭",
                "psf-file",
                psf.to_str().unwrap(),
            ]);
        }
        for mode in ["none", "manual", "auto"] {
            let mut args = flags.clone();
            if mode != "none" {
                args.extend([
                    "edge-rind",
                    "1",
                    "edge-pa",
                    "19",
                    "edge-ratio",
                    "0.875",
                    "edge-inset",
                    "1",
                    "edge-feather",
                    "8",
                ]);
            }
            let cx = edge.cx.to_string();
            let cy = edge.cy.to_string();
            let radius = edge.rx.to_string();
            if mode == "manual" {
                args.extend(["edge-cx", &cx, "edge-cy", &cy, "edge-radius", &radius]);
            }
            let out = |which| temp.path().join(format!("{i}-{mode}-{which}.fits"));
            let previous = run_worker(&reference, case.name, &src, &out("cpp"), &args, "cpu");
            let bridge_cpu = run_worker(&worker, case.name, &src, &out("cpu"), &args, "cpu");
            let bridge_gpu = run_worker(&worker, case.name, &src, &out("gpu"), &args, "gpu");
            let (cpu_mae, cpu_max) = stats(&previous, &bridge_cpu);
            let (gpu_mae, gpu_max) = stats(&previous, &bridge_gpu);
            eprintln!(
                "C++ vs Rust {} guard={mode} CPU MAE={cpu_mae:e} max={cpu_max:e}; GPU MAE={gpu_mae:e} max={gpu_max:e}",
                case.name
            );
            if case.loose {
                assert!(cpu_mae < 5e-4 && gpu_mae < 5e-4);
            } else {
                assert!(cpu_mae < 1e-4 && gpu_mae < 1e-4 && cpu_max < 1e-3 && gpu_max < 1e-3);
            }
            if mode != "auto" {
                let edge = (mode == "manual").then_some(edge);
                let direct_cpu = cpu
                    .sharpen(shape, &source, case.filter, edge, None, None)
                    .unwrap();
                let direct_gpu = gpu
                    .sharpen(shape, &source, case.filter, edge, None, None)
                    .unwrap();
                require_gpu(direct_gpu.backend, case.name);
                assert!(stats(&bridge_cpu, &direct_cpu.pixels).1 < 0.00001);
                assert!(stats(&bridge_gpu, &direct_gpu.pixels).1 < 0.00001);
            }
        }
    }
}

#[test]
#[ignore = "explicit 2048px performance benchmark"]
fn sharpen_benchmark() {
    let shape = Shape {
        width: 2048,
        height: 2048,
        channels: 1,
    };
    let source = image(shape.width, shape.height, shape.channels);
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let warmup = Shape {
        width: 32,
        height: 32,
        channels: 1,
    };
    gpu.sharpen(
        warmup,
        &source[..1024],
        Filter::Unsharp(CLASSIC),
        None,
        None,
        None,
    )
    .unwrap();
    cpu.sharpen(
        warmup,
        &source[..1024],
        Filter::Unsharp(CLASSIC),
        None,
        None,
        None,
    )
    .unwrap();
    for i in [1, 3, 5, 6] {
        let case = &cases()[i];
        let start = Instant::now();
        let expected = cpu
            .sharpen(shape, &source, case.filter, None, None, None)
            .unwrap();
        let cpu_time = start.elapsed().as_secs_f64() * 1000.;
        let start = Instant::now();
        let actual = gpu
            .sharpen(shape, &source, case.filter, None, None, None)
            .unwrap();
        let gpu_time = start.elapsed().as_secs_f64() * 1000.;
        require_gpu(actual.backend, case.name);
        let (mae, max) = stats(&expected.pixels, &actual.pixels);
        assert!(if case.loose {
            mae < 5e-4
        } else {
            mae < 1e-4 && max < 1e-3
        });
        eprintln!(
            "2048x2048 {} CPU={cpu_time:.2} ms GPU request={gpu_time:.2} ms MAE={mae:e} MaxAbsErr={max:e}",
            case.name
        );
    }
}

#[test]
fn reflection_at_single_column_and_first_row() {
    let shape = Shape {
        width: 1,
        height: 3,
        channels: 1,
    };
    let input = [0.1, 0.3, 0.9];
    let filter = Filter::Wavelet(Wavelet::Layers {
        gains: [100., 0., 0., 0., 0., 0.],
        noise: 0.,
    });
    for policy in [ComputePolicy::Cpu, ComputePolicy::Gpu(None)] {
        let result = Compute::new(policy)
            .sharpen(shape, &input, filter, None, None, None)
            .unwrap();
        assert!(stats(&result.pixels, &[-0.1, 0.2, 1.3]).1 < 1e-6);
    }
}
