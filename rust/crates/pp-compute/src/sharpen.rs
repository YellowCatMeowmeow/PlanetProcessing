//! Shared sharpening program. Pass order, kernels, and border rules are the
//! same on both backends. The CPU uses f64 summation where the original does.
mod cpu;
pub(crate) mod gpu;

use crate::post::SpatialFilter;
use crate::{Backend, Compute, ComputePolicy};
use std::{
    fmt,
    panic::{AssertUnwindSafe, catch_unwind},
    sync::OnceLock,
};

#[derive(Clone, Copy)]
pub struct Shape {
    pub width: usize,
    pub height: usize,
    pub channels: usize,
}

impl Shape {
    pub(crate) fn pixels(self) -> usize {
        self.width * self.height
    }
    pub(crate) fn samples(self) -> usize {
        self.pixels() * self.channels
    }

    pub(crate) fn accepts(self, data: &[f32]) -> bool {
        self.width > 0
            && self.height > 0
            && self.width <= i32::MAX as usize / 4
            && self.height <= i32::MAX as usize / 4
            && matches!(self.channels, 1 | 3)
            && self
                .width
                .checked_mul(self.height)
                .and_then(|p| p.checked_mul(self.channels))
                == Some(data.len())
    }
}

#[derive(Clone, Copy, Debug)]
pub struct Limb {
    pub cx: f64,
    pub cy: f64,
    pub rx: f64,
    pub ry: f64,
    pub angle_rad: f64,
    pub inset: f64,
    pub feather: f64,
}

impl Limb {
    fn valid(self) -> bool {
        [
            self.cx,
            self.cy,
            self.rx,
            self.ry,
            self.angle_rad,
            self.inset,
            self.feather,
        ]
        .iter()
        .all(|v| v.is_finite())
            && self.rx > 0.
            && self.ry > 0.
            && self.feather > 0.
            && self.inset >= 0.
    }
}

#[derive(Clone, Copy)]
pub struct RwvLayer {
    pub sigma: f64,
    pub gain: f64,
    pub denoise: f64,
}

#[derive(Clone, Copy)]
pub enum Wavelet {
    Bands {
        hf_size: f64,
        hf_gain: f64,
        lf_size: f64,
        lf_gain: f64,
        noise: f64,
    },
    Layers {
        gains: [f64; 6],
        noise: f64,
    },
    Rwv {
        layers: [RwvLayer; 6],
        linked: bool,
    },
}

#[derive(Clone, Copy)]
pub struct Psf<'a> {
    pub width: usize,
    pub height: usize,
    pub values: &'a [f32],
}

#[derive(Clone, Copy)]
pub struct RichardsonLucy<'a> {
    pub sigma: f64,
    pub iterations: u32,
    pub blend: f64,
    pub dark_mask: bool,
    pub deringing: bool,
    pub psf: Option<Psf<'a>>,
}

#[derive(Clone, Copy)]
pub struct Wiener {
    pub strength: f64,
    pub psf: f64,
}

#[derive(Clone, Copy)]
pub enum Unsharp {
    Classic {
        amount: f64,
    },
    Fixed {
        sigma: f64,
        amount: f64,
    },
    Adaptive {
        sigma: f64,
        min: f64,
        max: f64,
        threshold: f64,
        width: f64,
    },
}

#[derive(Clone, Copy)]
pub enum Filter<'a> {
    Wavelet(Wavelet),
    RichardsonLucy(RichardsonLucy<'a>),
    Wiener(Wiener),
    Unsharp(Unsharp),
    Spatial(SpatialFilter),
    Blend {
        enhanced: &'a [f32],
        disk: Option<Limb>,
        mode: u32,
        opacity: f32,
        invert: bool,
    },
    Protect {
        enhanced: &'a [f32],
        limb: Limb,
    },
}

#[derive(Debug)]
pub enum SharpenError {
    InvalidInput(&'static str),
    Cancelled,
}

impl fmt::Display for SharpenError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidInput(reason) => f.write_str(reason),
            Self::Cancelled => f.write_str("preview cancelled"),
        }
    }
}
impl std::error::Error for SharpenError {}

pub struct Sharpened {
    pub pixels: Vec<f32>,
    pub backend: Backend,
    /// Recorded for a GPU request that had to execute on the CPU.
    pub fallback: Option<String>,
}

pub type Progress<'a> = dyn FnMut(u32, u32) -> bool + 'a;

impl Compute {
    /// Optionally blend the result near the disk edge, using the same execution
    /// backend as the filter. A legacy derotation mask may operate on luminance
    /// before RGB reconstruction.
    pub fn sharpen(
        &self,
        shape: Shape,
        input: &[f32],
        filter: Filter<'_>,
        limb: Option<Limb>,
        luminance_limb: Option<Limb>,
        mut progress: Option<&mut Progress<'_>>,
    ) -> Result<Sharpened, SharpenError> {
        if !shape.accepts(input)
            || limb.is_some_and(|v| !v.valid())
            || luminance_limb.is_some_and(|v| !v.valid())
        {
            return Err(SharpenError::InvalidInput("invalid image or limb geometry"));
        }
        let program = Program::build(shape, filter, limb, luminance_limb, progress.is_some())?;
        // A replay after device failure must still check cancellation. Repeated
        // progress values are harmless, while cancellation must reach every step.
        let mut notify = |done, total| progress.as_mut().is_none_or(|call| call(done, total));
        let cold = self.sharpen_gpu.get().is_none();
        let wanted = match self.policy() {
            ComputePolicy::Cpu => None,
            ComputePolicy::Gpu(index) => Some(index),
            ComputePolicy::Auto => match crate::performance::sharpening(filter, shape, cold) {
                Some(use_gpu) => use_gpu.then_some(None),
                // A cold integrated device costs more to initialize than a single
                // USM pass. A running sequence can reuse an engine opened by RL.
                None if matches!(filter, Filter::Wavelet(_) | Filter::Wiener(_))
                    || (matches!(filter, Filter::Unsharp(_)) && cold) =>
                {
                    self.policy().bandwidth_device(auto_gpu(shape, filter))
                }
                None => auto_gpu(shape, filter).then_some(None),
            },
        };
        let fallback = if let Some(index) = wanted {
            let attempt = catch_unwind(AssertUnwindSafe(|| {
                match self.sharpen_gpu.get_or_init(|| {
                    catch_unwind(|| gpu::Engine::open(index))
                        .unwrap_or_else(|_| Err("GPU driver setup panicked".into()))
                }) {
                    Ok(engine) => engine
                        .run(&program, input, &mut notify)
                        .map(|pixels| (engine.index(), pixels)),
                    Err(error) => Err(gpu::RunError::Device(error.clone())),
                }
            }))
            .unwrap_or_else(|_| Err(gpu::RunError::Device("GPU dispatch panicked".into())));
            match attempt {
                Ok((index, pixels)) => {
                    return Ok(Sharpened {
                        pixels,
                        backend: Backend::Gpu(index),
                        fallback: None,
                    });
                }
                Err(gpu::RunError::Cancelled) => return Err(SharpenError::Cancelled),
                Err(gpu::RunError::Device(reason)) => {
                    record_fallback(&reason);
                    Some(reason)
                }
            }
        } else {
            None
        };
        let pixels = cpu::run(&program, input, &mut notify)?;
        Ok(Sharpened {
            pixels,
            backend: Backend::Cpu,
            fallback,
        })
    }
}

pub(crate) fn auto_gpu(shape: Shape, filter: Filter<'_>) -> bool {
    let threshold = match filter {
        Filter::Wiener(_) => 3072 * 3072,
        // Two uploads plus readback erase the gain of a single blend near 2K.
        Filter::Blend { disk: None, .. } => return false,
        Filter::Blend { .. } => 3072 * 3072,
        Filter::RichardsonLucy(p) if p.iterations >= 10 => 256 * 256,
        _ => 512 * 512,
    };
    shape.pixels() >= threshold
}

pub(crate) fn record_fallback(reason: &str) {
    // Keep normal worker output quiet. Opt in to diagnostics on stderr.
    static LOG: OnceLock<bool> = OnceLock::new();
    if *LOG.get_or_init(|| std::env::var_os("PP_COMPUTE_LOG").is_some_and(|v| v == "1")) {
        eprintln!("pp-compute GPU fallback: {reason}");
    }
}

const ORIGINAL: usize = 0;
const LIGHT: usize = 1;
const WORK: usize = 2;
const SECOND: usize = 3;
const THIRD: usize = 4;
const FOURTH: usize = 5;
const FIFTH: usize = 6;
const SIXTH: usize = 7;
const HORIZONTAL: usize = 8;
const RESULT: usize = 9;
const SLOTS: usize = 10;

#[derive(Clone, Copy, PartialEq)]
enum Border {
    Clamp = 0,
    Symmetric = 1,
    Reflect = 2,
}

#[derive(Clone, Copy)]
struct Tap {
    dx: i32,
    dy: i32,
    weight: f64,
}

#[derive(Clone)]
enum Kernel {
    LayerBlend {
        disk: Option<Limb>,
        mode: u32,
        opacity: f32,
        invert: bool,
    },
    Luminance,
    RestoreColor {
        rl: bool,
    },
    Spline {
        step: f64,
        vertical: bool,
    },
    Gaussian {
        taps: Vec<f64>,
        border: Border,
        vertical: bool,
        wide_sum: bool,
    },
    Box {
        radius: i32,
        vertical: bool,
    },
    Band {
        gain: f64,
        noise: f64,
    },
    Add {
        gain: f64,
    },
    Floor,
    Unit,
    Ratio,
    Correction {
        dering: bool,
        custom: bool,
    },
    Psf {
        taps: Vec<Tap>,
        transpose: bool,
    },
    DarkMask,
    Blend {
        blend: f64,
        masked: bool,
    },
    Unsharp(Unsharp),
    Limb(Limb),
    Kernel5 {
        weights: [f32; 25],
        offset: f32,
    },
    MedianFilter {
        radius: i32,
        threshold: Option<f32>,
    },
    Bilateral {
        radius: i32,
        range: f32,
        spatial: Vec<f32>,
    },
    ChromaExtract,
    ChromaRestore,
    ColorDenoise {
        saturation: f64,
        gain: f64,
    },
}

struct Pass {
    inputs: [usize; 3],
    output: usize,
    channels: usize,
    kernel: Kernel,
}

enum Step {
    Pixel(Pass),
    Wiener {
        input: usize,
        output: usize,
        response: Vec<f32>,
    },
    Median {
        a: usize,
        b: usize,
    },
    Checkpoint {
        done: u32,
        total: u32,
    },
}

struct Program<'a> {
    shape: Shape,
    steps: Vec<Step>,
    extra: Option<&'a [f32]>,
    output: usize,
}

fn bounded(value: f64, low: f64, high: f64) -> bool {
    value.is_finite() && (low..=high).contains(&value)
}

impl<'a> Program<'a> {
    fn build(
        shape: Shape,
        filter: Filter<'a>,
        limb: Option<Limb>,
        luma_limb: Option<Limb>,
        checkpoints: bool,
    ) -> Result<Self, SharpenError> {
        let mut p = Self {
            shape,
            steps: Vec::new(),
            extra: None,
            output: ORIGINAL,
        };
        const INVALID: SharpenError = SharpenError::InvalidInput("invalid sharpening parameters");
        let luma_filter = matches!(
            filter,
            Filter::Wavelet(_) | Filter::RichardsonLucy(_) | Filter::Wiener(_)
        );
        let light = if luma_filter && shape.channels == 3 {
            p.pixel([ORIGINAL; 3], LIGHT, 1, Kernel::Luminance);
            LIGHT
        } else {
            ORIGINAL
        };
        let mut result = match filter {
            Filter::Wavelet(settings) => {
                let (base, gains, noise) = match settings {
                    Wavelet::Layers { gains, noise } => {
                        if !gains.iter().all(|&x| bounded(x, -100., 400.)) {
                            return Err(INVALID);
                        }
                        (1., gains.map(|x| x / 100.).to_vec(), noise)
                    }
                    Wavelet::Bands {
                        hf_size,
                        hf_gain,
                        lf_size,
                        lf_gain,
                        noise,
                    } => {
                        if !bounded(hf_size, 0.05, 64.)
                            || !bounded(lf_size, 0.05, 64.)
                            || !bounded(hf_gain, 0., 400.)
                            || !bounded(lf_gain, 0., 400.)
                        {
                            return Err(INVALID);
                        }
                        let base = 1f64.min(hf_size).min(lf_size);
                        let hf = (hf_size / base).log2();
                        let lf = (lf_size / base).log2();
                        let gains = (0..12)
                            .map(|i| {
                                let weight =
                                    |target: f64| (1f64 - (i as f64 - target).abs()).max(0.);
                                hf_gain / 100. * weight(hf) + lf_gain / 100. * weight(lf)
                            })
                            .collect();
                        (base, gains, noise)
                    }
                    Wavelet::Rwv { layers, linked } => {
                        if !layers.iter().all(|l| {
                            bounded(l.sigma, 0.25, 5376.)
                                && bounded(l.gain, -10., 10.)
                                && bounded(l.denoise, 0., 10.)
                        }) {
                            return Err(INVALID);
                        }
                        return Ok(p.rwv(light, layers, linked, limb, luma_limb));
                    }
                };
                if !bounded(noise, 0., 100.) {
                    return Err(INVALID);
                }
                p.wavelet(light, base, &gains, noise)
            }
            Filter::RichardsonLucy(settings) => {
                if !bounded(settings.sigma, 0.1, 10.)
                    || settings.iterations == 0
                    || settings.iterations > 60
                    || !bounded(settings.blend, 0., 1.)
                {
                    return Err(INVALID);
                }
                p.rl(light, settings, checkpoints)?
            }
            Filter::Wiener(settings) => {
                if !bounded(settings.strength, 0., 6.) || !bounded(settings.psf, 0.05, 6.) {
                    return Err(INVALID);
                }
                if settings.strength <= 0.0001 {
                    light
                } else {
                    p.steps.push(Step::Wiener {
                        input: light,
                        output: WORK,
                        response: wiener_response(settings),
                    });
                    WORK
                }
            }
            Filter::Unsharp(settings) => {
                let sigma = match settings {
                    Unsharp::Classic { amount } if bounded(amount, 0., 5.) => f64::from(1.1f32),
                    Unsharp::Fixed { sigma, amount } if bounded(amount, 0., 5.) => sigma,
                    Unsharp::Adaptive {
                        sigma,
                        min,
                        max,
                        threshold,
                        width,
                    } if bounded(min, 0., 5.)
                        && bounded(max, 0., 5.)
                        && bounded(threshold, 0., 1.)
                        && bounded(width, 0.001, 1.) =>
                    {
                        sigma
                    }
                    _ => return Err(INVALID),
                };
                if !bounded(sigma, 0.2, 8.) {
                    return Err(INVALID);
                }
                p.gaussian(
                    ORIGINAL,
                    WORK,
                    shape.channels,
                    f64::from(sigma as f32),
                    Border::Clamp,
                );
                p.pixel(
                    [ORIGINAL, WORK, ORIGINAL],
                    SECOND,
                    shape.channels,
                    Kernel::Unsharp(settings),
                );
                SECOND
            }
            Filter::Spatial(settings) => p.spatial(settings)?,
            Filter::Blend {
                enhanced,
                disk,
                mode,
                opacity,
                invert,
            } => {
                if enhanced.len() != shape.samples()
                    || mode > 8
                    || !(0.0..=1.0).contains(&opacity)
                    || disk.is_some_and(|d| !d.valid())
                {
                    return Err(INVALID);
                }
                p.extra = Some(enhanced);
                p.pixel(
                    [ORIGINAL, LIGHT, ORIGINAL],
                    RESULT,
                    shape.channels,
                    Kernel::LayerBlend {
                        disk,
                        mode,
                        opacity,
                        invert,
                    },
                );
                RESULT
            }
            Filter::Protect { enhanced, limb } => {
                if !limb.valid() || enhanced.len() != shape.samples() {
                    return Err(INVALID);
                }
                p.extra = Some(enhanced);
                p.pixel(
                    [ORIGINAL, LIGHT, ORIGINAL],
                    RESULT,
                    shape.channels,
                    Kernel::Limb(limb),
                );
                RESULT
            }
        };
        if luma_filter {
            result = p.restore(
                light,
                result,
                luma_limb,
                matches!(filter, Filter::RichardsonLucy(_)),
            );
        }
        p.finish(result, limb);
        Ok(p)
    }

    fn pixel(&mut self, inputs: [usize; 3], output: usize, channels: usize, kernel: Kernel) {
        debug_assert!(!inputs.contains(&output));
        self.steps.push(Step::Pixel(Pass {
            inputs,
            output,
            channels,
            kernel,
        }));
    }

    fn spatial(&mut self, settings: SpatialFilter) -> Result<usize, SharpenError> {
        let invalid = SharpenError::InvalidInput("invalid spatial filter parameters");
        let channels = self.shape.channels;
        let output = match settings {
            SpatialFilter::Kernel {
                weights,
                offset,
                detail_gain,
            } => {
                if !weights.iter().all(|w| w.is_finite())
                    || !offset.is_finite()
                    || detail_gain.is_some_and(|g| !bounded(g, -0.5, 10.))
                {
                    return Err(invalid);
                }
                self.pixel(
                    [ORIGINAL; 3],
                    WORK,
                    channels,
                    Kernel::Kernel5 { weights, offset },
                );
                if let Some(gain) = detail_gain {
                    self.pixel(
                        [ORIGINAL, WORK, ORIGINAL],
                        SECOND,
                        channels,
                        Kernel::Unsharp(Unsharp::Fixed {
                            amount: gain + 1.,
                            sigma: 0.,
                        }),
                    );
                    SECOND
                } else {
                    WORK
                }
            }
            SpatialFilter::Gaussian { sigma } => {
                if !(0. ..=12.).contains(&sigma) {
                    return Err(invalid);
                }
                if sigma <= 0.05 {
                    ORIGINAL
                } else {
                    self.gaussian(ORIGINAL, WORK, channels, sigma.into(), Border::Clamp);
                    WORK
                }
            }
            SpatialFilter::Median {
                radius,
                impulse_threshold,
            } => {
                if !(1..=3).contains(&radius)
                    || impulse_threshold.is_some_and(|t| !(0. ..=1.).contains(&t))
                {
                    return Err(invalid);
                }
                self.pixel(
                    [ORIGINAL; 3],
                    WORK,
                    channels,
                    Kernel::MedianFilter {
                        radius: radius as i32,
                        threshold: impulse_threshold,
                    },
                );
                WORK
            }
            SpatialFilter::Bilateral {
                radius,
                sigma_space,
                sigma_range,
            } => {
                if !(1..=12).contains(&radius)
                    || !(0.1..=16.).contains(&sigma_space)
                    || !(0.001..=4.).contains(&sigma_range)
                {
                    return Err(invalid);
                }
                let r = radius as i32;
                let scale = -0.5 / (sigma_space * sigma_space);
                let spatial = (-r..=r)
                    .flat_map(|y| (-r..=r).map(move |x| (scale * (x * x + y * y) as f32).exp()))
                    .collect();
                self.pixel(
                    [ORIGINAL; 3],
                    WORK,
                    channels,
                    Kernel::Bilateral {
                        radius: r,
                        range: -0.5 / (sigma_range * sigma_range),
                        spatial,
                    },
                );
                WORK
            }
            SpatialFilter::Chroma { sigma } => {
                if channels != 3 || !(0. ..=3.).contains(&sigma) {
                    return Err(invalid);
                }
                if sigma <= 0.05 {
                    ORIGINAL
                } else {
                    self.pixel([ORIGINAL; 3], LIGHT, 1, Kernel::Luminance);
                    self.pixel([ORIGINAL, LIGHT, ORIGINAL], WORK, 3, Kernel::ChromaExtract);
                    self.gaussian(WORK, SECOND, 3, sigma.into(), Border::Clamp);
                    self.pixel([SECOND, LIGHT, ORIGINAL], THIRD, 3, Kernel::ChromaRestore);
                    THIRD
                }
            }
            SpatialFilter::ColorDenoise {
                sigma,
                saturation,
                gain,
            } => {
                if !(0. ..=8.).contains(&sigma)
                    || !bounded(saturation, 0.8, 2.4)
                    || !bounded(gain, 0.5, 2.)
                {
                    return Err(invalid);
                }
                let blurred = if sigma > 0.05 {
                    self.gaussian(ORIGINAL, WORK, channels, sigma.into(), Border::Clamp);
                    WORK
                } else {
                    ORIGINAL
                };
                if channels == 1 {
                    self.pixel([ORIGINAL; 3], FOURTH, 1, Kernel::Add { gain: gain - 1. });
                } else {
                    self.pixel([ORIGINAL; 3], LIGHT, 1, Kernel::Luminance);
                    self.pixel([blurred; 3], SECOND, 1, Kernel::Luminance);
                    // The blurred image and its luminance are separate planes.
                    self.pixel(
                        [blurred, LIGHT, SECOND],
                        FOURTH,
                        3,
                        Kernel::ColorDenoise { saturation, gain },
                    );
                }
                FOURTH
            }
        };
        Ok(output)
    }

    fn restore(&mut self, light: usize, mut result: usize, limb: Option<Limb>, rl: bool) -> usize {
        if let Some(limb) = limb {
            self.pixel([light, result, light], SIXTH, 1, Kernel::Limb(limb));
            result = SIXTH;
        }
        if self.shape.channels == 3 {
            self.pixel(
                [ORIGINAL, light, result],
                RESULT,
                3,
                Kernel::RestoreColor { rl },
            );
            RESULT
        } else {
            result
        }
    }

    fn finish(&mut self, result: usize, limb: Option<Limb>) {
        self.output = if let Some(limb) = limb {
            let output = if result == RESULT { WORK } else { RESULT };
            self.pixel(
                [ORIGINAL, result, ORIGINAL],
                output,
                self.shape.channels,
                Kernel::Limb(limb),
            );
            output
        } else {
            result
        };
    }

    fn separable(
        &mut self,
        input: usize,
        output: usize,
        channels: usize,
        make: impl Fn(bool) -> Kernel,
    ) {
        self.pixel([input; 3], HORIZONTAL, channels, make(false));
        self.pixel([HORIZONTAL; 3], output, channels, make(true));
    }

    fn gaussian(
        &mut self,
        input: usize,
        output: usize,
        channels: usize,
        sigma: f64,
        border: Border,
    ) {
        let wide_sum = border == Border::Symmetric;
        let radius = if wide_sum {
            (4. * sigma + 0.5).floor()
        } else {
            f64::from((3. * sigma as f32).ceil().max(1.))
        } as i32;
        let mut taps: Vec<_> = (-radius..=radius)
            .map(|i| {
                if wide_sum {
                    (-0.5 * f64::from(i * i) / (sigma * sigma)).exp()
                } else {
                    f64::from((-0.5f32 * (i * i) as f32 / ((sigma as f32) * (sigma as f32))).exp())
                }
            })
            .collect();
        let sum: f64 = if wide_sum {
            taps.iter().sum()
        } else {
            f64::from(taps.iter().map(|v| *v as f32).sum::<f32>())
        };
        for t in &mut taps {
            *t /= sum;
            if !wide_sum {
                *t = f64::from(*t as f32);
            }
        }
        self.separable(input, output, channels, |vertical| Kernel::Gaussian {
            taps: taps.clone(),
            border,
            vertical,
            wide_sum,
        });
    }

    fn solar_blur(&mut self, input: usize, output: usize, sigma: f64, scratch: usize) {
        if sigma <= 6. {
            let radius = (3. * sigma).ceil().max(1.) as i32;
            let mut taps: Vec<_> = (-radius..=radius)
                .map(|i| f64::from(((-f64::from(i * i) / (2. * sigma * sigma)).exp()) as f32))
                .collect();
            let sum = taps.iter().sum::<f64>() as f32;
            for t in &mut taps {
                *t = f64::from(*t as f32 / sum);
            }
            self.separable(input, output, 1, |vertical| Kernel::Gaussian {
                taps: taps.clone(),
                border: Border::Clamp,
                vertical,
                wide_sum: false,
            });
            return;
        }
        let mut ideal = (4. * sigma * sigma + 1.).sqrt().floor() as i32;
        if ideal % 2 == 0 {
            ideal -= 1;
        }
        let n = f64::from(ideal);
        let count = ((12. * sigma * sigma - 3. * n * n - 12. * n - 9.) / (-4. * n - 4.))
            .round()
            .clamp(0., 3.) as i32;
        for (i, (src, dst)) in [(input, output), (output, scratch), (scratch, output)]
            .into_iter()
            .enumerate()
        {
            let radius = (ideal - 1) / 2 + i32::from(i as i32 >= count);
            self.separable(src, dst, 1, |vertical| Kernel::Box { radius, vertical });
        }
    }

    fn wavelet(&mut self, light: usize, base: f64, gains: &[f64], noise: f64) -> usize {
        let Some(last) = gains.iter().rposition(|&gain| gain != 0.) else {
            return light;
        };
        let (mut current, mut next) = (light, WORK);
        let (mut result, mut target) = (light, THIRD);
        for (i, &gain) in gains[..=last].iter().enumerate() {
            let step = base * (1 << i) as f64;
            self.separable(current, next, 1, |vertical| Kernel::Spline {
                step,
                vertical,
            });
            if i == 0 && noise > 0. {
                self.steps.push(Step::Median {
                    a: current,
                    b: next,
                });
            }
            if gain != 0. {
                self.pixel(
                    [result, current, next],
                    target,
                    1,
                    Kernel::Band { gain, noise },
                );
                result = target;
                target = if target == THIRD { FOURTH } else { THIRD };
            }
            current = next;
            next = if next == WORK { SECOND } else { WORK };
        }
        result
    }

    fn rwv(
        mut self,
        light: usize,
        layers: [RwvLayer; 6],
        linked: bool,
        limb: Option<Limb>,
        luma_limb: Option<Limb>,
    ) -> Self {
        let (mut current, mut next) = (light, WORK);
        let (mut result, mut target) = (light, THIRD);
        for layer in layers {
            self.solar_blur(current, next, layer.sigma, FIFTH);
            if layer.gain != 0. {
                self.pixel(
                    [current, next, current],
                    SIXTH,
                    1,
                    Kernel::Add { gain: -1. },
                );
                let detail = if layer.denoise >= 0.1 {
                    self.solar_blur(SIXTH, FIFTH, layer.denoise, RESULT);
                    FIFTH
                } else {
                    SIXTH
                };
                self.pixel(
                    [result, detail, result],
                    target,
                    1,
                    Kernel::Add { gain: layer.gain },
                );
                result = target;
                target = if target == THIRD { FOURTH } else { THIRD };
                if linked {
                    let linked_dst = if next == WORK { SECOND } else { WORK };
                    self.pixel(
                        [next, detail, next],
                        linked_dst,
                        1,
                        Kernel::Add { gain: layer.gain },
                    );
                    current = linked_dst;
                    continue;
                }
            }
            current = next;
            next = if next == WORK { SECOND } else { WORK };
        }
        let result = self.restore(light, result, luma_limb, false);
        self.finish(result, limb);
        self
    }

    fn rl(
        &mut self,
        light: usize,
        settings: RichardsonLucy<'_>,
        checkpoints: bool,
    ) -> Result<usize, SharpenError> {
        let taps = settings.psf.map(psf_taps).transpose()?;
        let total = settings.iterations;
        let checkpoint = |program: &mut Self, done| {
            if checkpoints {
                program.steps.push(Step::Checkpoint { done, total });
            }
        };
        checkpoint(self, 0);
        self.pixel([light; 3], WORK, 1, Kernel::Floor);
        if let Some(taps) = &taps {
            self.pixel([light; 3], SECOND, 1, Kernel::Unit);
            self.pixel(
                [SECOND; 3],
                SIXTH,
                1,
                Kernel::Psf {
                    taps: taps.clone(),
                    transpose: true,
                },
            );
        }
        let (mut estimate, mut target) = (WORK, FIFTH);
        for step in 0..total {
            if let Some(taps) = &taps {
                self.pixel(
                    [estimate; 3],
                    SECOND,
                    1,
                    Kernel::Psf {
                        taps: taps.clone(),
                        transpose: false,
                    },
                );
            } else {
                self.gaussian(estimate, SECOND, 1, settings.sigma, Border::Symmetric);
            }
            // WORK is the observed plane as well as the first estimate. Later
            // estimates alternate with RESULT so observations remain intact.
            self.pixel([WORK, SECOND, WORK], THIRD, 1, Kernel::Ratio);
            if let Some(taps) = &taps {
                self.pixel(
                    [THIRD; 3],
                    FOURTH,
                    1,
                    Kernel::Psf {
                        taps: taps.clone(),
                        transpose: true,
                    },
                );
            } else {
                self.gaussian(THIRD, FOURTH, 1, settings.sigma, Border::Symmetric);
            }
            self.pixel(
                [estimate, FOURTH, if taps.is_some() { SIXTH } else { WORK }],
                target,
                1,
                Kernel::Correction {
                    dering: settings.deringing,
                    custom: taps.is_some(),
                },
            );
            estimate = target;
            target = if target == FIFTH { RESULT } else { FIFTH };
            checkpoint(self, step + 1);
        }
        if settings.dark_mask {
            self.gaussian(light, SECOND, 1, 2., Border::Symmetric);
            self.pixel([SECOND; 3], THIRD, 1, Kernel::DarkMask);
            self.gaussian(THIRD, SECOND, 1, 1., Border::Symmetric);
        }
        self.pixel(
            [
                light,
                estimate,
                if settings.dark_mask { SECOND } else { light },
            ],
            FOURTH,
            1,
            Kernel::Blend {
                blend: settings.blend,
                masked: settings.dark_mask,
            },
        );
        Ok(FOURTH)
    }
}

fn psf_taps(psf: Psf<'_>) -> Result<Vec<Tap>, SharpenError> {
    let invalid = SharpenError::InvalidInput(
        "PSF must be an odd-sized positive mono kernel (up to 129 by 129)",
    );
    if psf.width % 2 == 0
        || psf.height % 2 == 0
        || psf.width > 129
        || psf.height > 129
        || psf.width * psf.height != psf.values.len()
        || psf.values.iter().any(|v| !v.is_finite() || *v < 0.)
    {
        return Err(invalid);
    }
    let total = psf.values.iter().map(|&v| f64::from(v)).sum::<f64>();
    if total <= 0. {
        return Err(invalid);
    }
    Ok(psf
        .values
        .iter()
        .enumerate()
        .filter(|&(_, &v)| v > 0.)
        .map(|(i, &v)| Tap {
            dx: (i % psf.width) as i32 - psf.width as i32 / 2,
            dy: (i / psf.width) as i32 - psf.height as i32 / 2,
            weight: f64::from(v) / total,
        })
        .collect())
}

const FFT_SIDE: usize = 256;
const FFT_BORDER: usize = 32;
const FFT_CORE: usize = FFT_SIDE - 2 * FFT_BORDER;
const FFT_TILE: usize = FFT_SIDE * FFT_SIDE;

fn wiener_response(p: Wiener) -> Vec<f32> {
    let k = 0.08 / (1. + p.strength * p.strength);
    let blend = p.strength.min(1.);
    let frequency = |x: usize| x.min(FFT_SIDE - x) as f64 / FFT_SIDE as f64;
    (0..FFT_TILE)
        .map(|i| {
            let (fx, fy) = (frequency(i % FFT_SIDE), frequency(i / FFT_SIDE));
            let h =
                (-2. * std::f64::consts::PI.powi(2) * p.psf.powi(2) * (fx * fx + fy * fy)).exp();
            (1. - blend + blend * h * (1. + k) / (h * h + k)) as f32
        })
        .collect()
}

fn noise_sigma(a: &[f32], b: &[f32]) -> f64 {
    let stride = (a.len() / 65536).max(1);
    let mut details: Vec<_> = a
        .iter()
        .zip(b)
        .step_by(stride)
        .map(|(&a, &b)| (a - b).abs())
        .collect();
    let half = details.len() / 2;
    let (_, median, _) = details.select_nth_unstable_by(half, f32::total_cmp);
    f64::from(*median) / 0.67448975
}

fn coordinate(x: i32, size: i32, border: Border) -> usize {
    match border {
        Border::Clamp => x.clamp(0, size - 1) as usize,
        Border::Symmetric => {
            let p = x.rem_euclid(2 * size);
            p.min(2 * size - 1 - p) as usize
        }
        Border::Reflect if size == 1 => 0,
        Border::Reflect => {
            let period = 2 * (size - 1);
            let p = x.rem_euclid(period);
            p.min(period - p) as usize
        }
    }
}
