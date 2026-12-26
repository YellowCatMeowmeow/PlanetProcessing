//! Timings are local to a machine, driver and thread budget. Calibration runs
//! in a separate worker, never in the rendering or processing hot path.
use crate::{
    Backend, Compute, ComputePolicy, adapters,
    derotate::{Canvas, Disk, Projection},
    sharpen::{Filter, RichardsonLucy, Shape, Unsharp, Wavelet, Wiener},
};
use std::{
    env, fs,
    hash::{DefaultHasher, Hash, Hasher},
    io,
    path::PathBuf,
    sync::{
        Mutex, OnceLock,
        atomic::{AtomicUsize, Ordering},
    },
    time::{Duration, Instant},
};

static FRAMES: AtomicUsize = AtomicUsize::new(1);
pub fn set_frames(count: usize) {
    FRAMES.store(count.max(1), Ordering::Relaxed);
}

fn directory() -> Option<PathBuf> {
    env::var_os("PP_COMPUTE_CACHE")
        .map(PathBuf::from)
        .or_else(|| {
            env::var_os("LOCALAPPDATA")
                .map(|p| PathBuf::from(p).join("PlanetProcessing").join("compute"))
        })
}

fn host_key() -> &'static str {
    static KEY: OnceLock<String> = OnceLock::new();
    KEY.get_or_init(|| {
        let mut h = DefaultHasher::new();
        env::var_os("PROCESSOR_IDENTIFIER").hash(&mut h);
        env::var_os("COMPUTERNAME").hash(&mut h);
        rayon::current_num_threads().hash(&mut h);
        format!("perf-v4-{:016x}-", h.finish())
    })
}

fn identity() -> &'static str {
    static KEY: OnceLock<String> = OnceLock::new();
    KEY.get_or_init(|| {
        let mut h = DefaultHasher::new();
        format!("{:?}", adapters()).hash(&mut h);
        format!("{}{:016x}", host_key(), h.finish())
    })
}

#[derive(Debug)]
struct Timing {
    name: String,
    side: usize,
    cpu: f64,
    gpu: f64,
    startup: f64,
}
impl Timing {
    fn parse(line: &str) -> Option<Self> {
        let mut cols = line.split_whitespace();
        let name = cols.next()?.to_string();
        let side = cols.next()?.parse().ok()?;
        if !matches!(side, 512 | 2048) {
            return None;
        }
        let mut number = || {
            cols.next()?
                .parse::<f64>()
                .ok()
                .filter(|v| v.is_finite() && *v >= 0.)
        };
        let result = Self {
            name,
            side,
            cpu: number()?,
            gpu: number()?,
            startup: number()?,
        };
        (result.cpu > 0. && cols.next().is_none() && CASES.contains(&result.name.as_str()))
            .then_some(result)
    }

    fn prefer_gpu(&self, samples: usize, repetitions: f64, cold: bool) -> bool {
        let work = (samples as f64 / (self.side * self.side) as f64).clamp(0.05, 8.)
            * repetitions.max(0.05);
        let setup = if cold { self.startup } else { 0. };
        // Prefer CPU for near ties. Include GPU setup once per process, not once per frame.
        self.gpu > 0. && self.gpu * work + setup < self.cpu * work * 0.9
    }
}

fn parse_profile(text: &str, machine: &str) -> Option<Vec<Timing>> {
    let mut rows = text.lines();
    if rows.next()? != machine {
        return None;
    }
    let times: Vec<_> = rows.map(Timing::parse).collect::<Option<_>>()?;
    if times.len() != CASES.len() * 2 {
        return None;
    }
    for side in [512, 2048] {
        for name in CASES {
            if !times.iter().any(|t| t.name == name && t.side == side) {
                return None;
            }
        }
    }
    Some(times)
}

#[derive(Default)]
struct Profile {
    key: String,
    rows: Vec<Timing>,
}

fn read_profile() -> Option<Profile> {
    let path = directory()?.join("performance.tsv");
    let size = fs::metadata(&path).ok()?.len();
    if size == 0 || size > 16384 {
        return None;
    }
    let text = fs::read_to_string(path).ok()?;
    let key = text.lines().next()?;
    let suffix = key.strip_prefix(host_key())?;
    if suffix.len() != 16 || !suffix.bytes().all(|v| v.is_ascii_hexdigit()) {
        return None;
    }
    Some(Profile {
        key: key.to_owned(),
        rows: parse_profile(&text, key)?,
    })
}

fn current_profile() -> Option<Profile> {
    read_profile().filter(|p| p.key == identity())
}

pub fn is_current() -> bool {
    current_profile().is_some()
}

pub(crate) fn choose(name: &str, shape: Shape, work: f64, cold: bool) -> Option<bool> {
    if shape.pixels() < 256 * 256 {
        return None;
    }
    // Preview workers can be alive when calibration finishes.
    static CACHE: Mutex<Option<(Instant, Profile)>> = Mutex::new(None);
    let mut guard = CACHE.lock().ok()?;
    if guard
        .as_ref()
        .is_none_or(|(checked, _)| checked.elapsed() > Duration::from_secs(2))
    {
        let rows = std::panic::catch_unwind(read_profile)
            .ok()
            .flatten()
            .unwrap_or_default();
        *guard = Some((Instant::now(), rows));
    }
    let target = if shape.samples() < 1024 * 1024 {
        512
    } else {
        2048
    };
    let profile = &guard.as_ref()?.1;
    let row = profile
        .rows
        .iter()
        .find(|t| t.name == name && t.side == target)?;
    let frames = if name == "derotate" {
        1
    } else {
        FRAMES.load(Ordering::Relaxed)
    };
    // Full driver validation runs in the startup worker. A fresh CPU-only
    // image process shouldn't have to load Vulkan or DX12 just to say no.
    let wants_gpu = row.prefer_gpu(shape.samples(), work * frames as f64, cold);
    Some(wants_gpu && std::panic::catch_unwind(|| profile.key == identity()).unwrap_or(false))
}

pub(crate) fn sharpening(filter: Filter<'_>, shape: Shape, cold: bool) -> Option<bool> {
    let (name, work) = match filter {
        Filter::Wavelet(_) => ("wavelet", 1.),
        Filter::Wiener(_) => ("wiener", 1.),
        Filter::RichardsonLucy(p) => ("rl", f64::from(p.iterations) / 10.),
        Filter::Unsharp(_) => ("unsharp", 1.),
        _ => return None,
    };
    choose(name, shape, work, cold)
}

fn run(engine: &Compute, name: &str, shape: Shape, input: &[f32]) -> Option<(Backend, Vec<f32>)> {
    let filter = match name {
        "wavelet" => Filter::Wavelet(Wavelet::Layers {
            gains: [60., 40., 10., 0., 0., 0.],
            noise: 0.,
        }),
        "rl" => Filter::RichardsonLucy(RichardsonLucy {
            sigma: 1.2,
            iterations: 10,
            blend: 0.65,
            dark_mask: true,
            deringing: true,
            psf: None,
        }),
        "unsharp" => Filter::Unsharp(Unsharp::Classic { amount: 0.75 }),
        "wiener" => Filter::Wiener(Wiener {
            strength: 1.,
            psf: 1.,
        }),
        "derotate" => {
            let half = shape.width as f64 * 0.5;
            let disk = Disk {
                cx: half,
                cy: half,
                rx: half * 0.85,
                ry: half * 0.8,
                cos_pa: 1.,
                sin_pa: 0.,
                cos_lat: 1.,
                sin_lat: 0.,
            };
            let canvas = Canvas {
                shape,
                disk,
                reference: disk,
                limb_darkening: 0.78,
            };
            let mut acc = engine.derotation(canvas, 4, false).ok()?;
            let backend = acc.backend();
            for i in 0..4 {
                let p = Projection {
                    disk,
                    angle: (i as f64 - 1.5) * 0.03,
                    weight: 1.,
                };
                acc.push(shape, input, p).ok()?;
            }
            return Some((backend, acc.finish(input).ok()?));
        }
        _ => return None,
    };
    let out = engine
        .sharpen(shape, input, filter, None, None, None)
        .ok()?;
    Some((out.backend, out.pixels))
}

fn timed(
    engine: &Compute,
    name: &str,
    shape: Shape,
    input: &[f32],
    gpu: bool,
) -> Option<(f64, Vec<f32>)> {
    let start = Instant::now();
    let (actual, result) = run(engine, name, shape, input)?;
    let ms = start.elapsed().as_secs_f64() * 1000.;
    (matches!(actual, Backend::Gpu(_)) == gpu).then_some((ms, result))
}

const CASES: [&str; 5] = ["unsharp", "wavelet", "wiener", "rl", "derotate"];

pub fn launch_probe(kind: u32) -> bool {
    if kind as usize > CASES.len() {
        return false;
    }
    let side = if kind == 0 { 128 } else { 2048 };
    let shape = Shape {
        width: side,
        height: side,
        channels: 1,
    };
    let policy = if kind == 0 {
        ComputePolicy::Cpu
    } else {
        ComputePolicy::Gpu(None)
    };
    let engine = Compute::new(policy);
    let op = CASES[kind.saturating_sub(1) as usize];
    timed(&engine, op, shape, &vec![0.4; shape.samples()], kind != 0).is_some()
}

fn calibrate_device(launch: [f64; 5]) -> String {
    let cpu = Compute::new(ComputePolicy::Cpu);
    let gpu = Compute::new(ComputePolicy::Gpu(None));
    let mut rows = format!("{}\n", identity());
    let mut startup = [0.; 5];
    let mut completed = CASES.len();
    for side in [2048, 512] {
        let shape = Shape {
            width: side,
            height: side,
            channels: 1,
        };
        let pixels: Vec<f32> = (0..shape.samples())
            .map(|i| 0.22 + ((i * 17) % 127) as f32 * 0.002)
            .collect();
        for (i, name) in CASES.into_iter().enumerate() {
            let mut a = Vec::new();
            let mut b = Vec::new();
            if launch[i] > 0. {
                for _ in 0..3 {
                    let Some((tc, reference)) = timed(&cpu, name, shape, &pixels, false) else {
                        break;
                    };
                    let Some((tg, candidate)) = timed(&gpu, name, shape, &pixels, true) else {
                        break;
                    };
                    if reference.len() != candidate.len()
                        || !reference
                            .iter()
                            .zip(&candidate)
                            .all(|(x, y)| (x - y).abs() < 0.002)
                    {
                        break;
                    }
                    a.push(tc);
                    b.push(tg);
                }
            }
            let (tc, tg) = if b.len() == 3 {
                a.sort_by(f64::total_cmp);
                b.sort_by(f64::total_cmp);
                (a[1], b[1])
            } else {
                // Never credit a CPU fallback or an inaccurate GPU result to the GPU.
                (1., 0.)
            };
            // A trivial GPU dispatch misses the per-filter pipeline and buffer
            // setup. Compare a fresh worker with the same 2048px warm kernel.
            if side == 2048 {
                startup[i] = (launch[i] - tg).max(0.);
            }
            rows.push_str(&format!(
                "{name}\t{side}\t{tc:.6}\t{tg:.6e}\t{:.6}\n",
                startup[i]
            ));
            completed += 1;
            println!("progress\t{completed}\t{}", CASES.len() * 3);
        }
    }
    rows
}

fn report(times: &[Timing], cached: bool) {
    println!(
        "profile\t{}\t{}",
        if cached { "cached" } else { "updated" },
        rayon::current_num_threads()
    );
    for adapter in adapters().iter().filter(|a| a.device_type != "Cpu") {
        println!(
            "adapter\t{}\t{}",
            adapter.name.replace(['\t', '\r', '\n'], " "),
            adapter.backend
        );
    }
    for t in times {
        let single = t.prefer_gpu(t.side * t.side, 1., true);
        let warm = t.prefer_gpu(t.side * t.side, 1., false);
        println!(
            "timing\t{}\t{}\t{:.3}\t{:.3}\t{:.3}\t{}\t{}",
            t.name,
            t.side,
            t.cpu,
            t.gpu,
            t.startup,
            if single { "GPU" } else { "CPU" },
            if warm { "GPU" } else { "CPU" }
        );
    }
}

pub fn calibrate(force: bool, launch: [f64; 5]) -> io::Result<()> {
    if !force && let Some(profile) = current_profile() {
        report(&profile.rows, true);
        return Ok(());
    }
    let dir = directory().ok_or_else(|| io::Error::other("no local compute cache"))?;
    fs::create_dir_all(&dir)?;
    let temp = dir.join(format!("performance-{}.tmp", std::process::id()));
    let result = calibrate_device(launch);
    let times = parse_profile(&result, identity())
        .ok_or_else(|| io::Error::other("incomplete calibration"))?;
    fs::write(&temp, &result)?;
    fs::rename(&temp, dir.join("performance.tsv"))?;
    report(&times, false);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn costs_account_for_cold_start_and_batch_reuse() {
        let t = Timing::parse("wavelet 2048 200 100 400").unwrap();
        assert!(!t.prefer_gpu(2048 * 2048, 1., true));
        assert!(t.prefer_gpu(2048 * 2048, 10., true));
        assert!(t.prefer_gpu(2048 * 2048, 1., false));
        let slow = Timing::parse("wavelet 2048 100 110 0").unwrap();
        assert!(!slow.prefer_gpu(2048 * 2048, 100., false));
        assert!(Timing::parse("wiener 512 NaN 5 0").is_none());
    }
    #[test]
    fn invalid_or_stale_profiles_are_rejected() {
        let mut rows = String::from("this-pc\n");
        for side in [512, 2048] {
            for name in CASES {
                rows.push_str(&format!("{name} {side} 10 0 15\n"));
            }
        }
        let valid = parse_profile(&rows, "this-pc").unwrap();
        assert!(!valid[0].prefer_gpu(512 * 512, 100., false));
        assert!(parse_profile(&rows, "another-pc").is_none());
        assert!(parse_profile(&rows.replace("wavelet", "rl"), "this-pc").is_none());
        assert!(parse_profile(&rows[..rows.len() - 4], "this-pc").is_none());
        assert!(parse_profile(&rows.replace("10 0", "10 -1"), "this-pc").is_none());
    }
}
