//! Single-image processing outside deconvolution.
use crate::{sampling::Raster, sharpen::Shape};
use pp_core::preview::{PreviewStf, processing_stf};
use rayon::prelude::*;
use std::fmt;

#[derive(Clone, Copy)]
pub enum SpatialFilter {
    Kernel {
        weights: [f32; 25],
        offset: f32,
        detail_gain: Option<f64>,
    },
    Gaussian {
        sigma: f32,
    },
    Median {
        radius: u32,
        impulse_threshold: Option<f32>,
    },
    Bilateral {
        radius: u32,
        sigma_space: f32,
        sigma_range: f32,
    },
    Chroma {
        sigma: f32,
    },
    ColorDenoise {
        sigma: f32,
        saturation: f64,
        gain: f64,
    },
}

#[derive(Debug)]
pub struct PostError(pub &'static str);
impl fmt::Display for PostError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.0)
    }
}
impl std::error::Error for PostError {}

fn checked(shape: Shape, input: &[f32]) -> Result<(), PostError> {
    if shape.accepts(input) {
        Ok(())
    } else {
        Err(PostError("invalid image dimensions"))
    }
}

fn map(input: &[f32], apply: impl Fn(usize, f32) -> f32 + Sync) -> Vec<f32> {
    if input.len() >= 32768 {
        input
            .par_iter()
            .with_min_len(4096)
            .enumerate()
            .map(|(i, &v)| apply(i, v))
            .collect()
    } else {
        input
            .iter()
            .enumerate()
            .map(|(i, &v)| apply(i, v))
            .collect()
    }
}

pub fn curve(input: &[f32], knots: &[[f64; 2]], smooth: bool) -> Result<Vec<f32>, PostError> {
    if knots.len() < 2
        || !knots.iter().flatten().all(|x| (0. ..=1.).contains(x))
        || !knots.windows(2).all(|p| p[0][0] < p[1][0])
    {
        return Err(PostError(
            "curve requires two or more ordered points in [0,1]",
        ));
    }
    let mut slopes = Vec::new();
    if smooth {
        let steps: Vec<_> = knots
            .windows(2)
            .map(|v| (v[1][1] - v[0][1]) / (v[1][0] - v[0][0]))
            .collect();
        slopes.push(steps[0]);
        slopes.extend(steps.windows(2).map(|p| {
            if p[0] * p[1] > 0. {
                2. * p[0] * p[1] / (p[0] + p[1])
            } else {
                0.
            }
        }));
        slopes.push(steps[steps.len() - 1]);
    }
    Ok(map(input, |_, v| {
        let i = knots.partition_point(|k| !(f64::from(v) < k[0]));
        if i == 0 {
            return knots[0][1] as f32;
        }
        if i == knots.len() {
            return knots[i - 1][1] as f32;
        }
        let ([a, x], [b, y]) = (knots[i - 1], knots[i]);
        let w = b - a;
        let t = (f64::from(v) - a) / w;
        let z = if smooth {
            (1. + 2. * t) * (1. - t) * (1. - t) * x
                + t * (1. - t) * (1. - t) * w * slopes[i - 1]
                + t * t * (3. - 2. * t) * y
                + t * t * (t - 1.) * w * slopes[i]
        } else {
            x + (y - x) * t
        };
        z as f32
    }))
}

#[derive(Clone, Copy)]
pub enum Stretch {
    Midtones(PreviewStf),
    Auto {
        blend: f64,
        black_percent: f64,
        white_percent: f64,
    },
    Levels {
        black: f64,
        white: f64,
        gamma: f64,
        channel: Option<usize>,
    },
    Gamma {
        gamma: f64,
        gain: f64,
        offset: f64,
    },
    Normalize {
        low: f64,
        high: f64,
    },
}

fn light(rgb: &[f32]) -> f32 {
    0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]
}

pub fn stretch(shape: Shape, input: &[f32], operation: Stretch) -> Result<Vec<f32>, PostError> {
    checked(shape, input)?;
    let error = PostError("invalid stretch parameters");
    let channels = shape.channels;
    let in_unit = |x: f64| (0. ..=1.).contains(&x);
    let gamma_valid = |x: f64| (0.05..=10.).contains(&x);
    if let Stretch::Levels {
        black,
        white,
        gamma,
        channel,
    } = operation
    {
        if !in_unit(black)
            || !in_unit(white)
            || white <= black
            || !gamma_valid(gamma)
            || channel.is_some_and(|c| channels != 3 || c >= 3)
        {
            return Err(error);
        }
        return Ok(map(input, |i, v| {
            if channel.is_none_or(|c| i % channels == c) {
                ((f64::from(v) - black) / (white - black))
                    .clamp(0., 1.)
                    .powf(1. / gamma) as f32
            } else {
                v
            }
        }));
    }
    if let Stretch::Gamma {
        gamma,
        gain,
        offset,
    } = operation
    {
        if !gamma_valid(gamma) || !(0. ..=16.).contains(&gain) || !(-1. ..=1.).contains(&offset) {
            return Err(error);
        }
        return Ok(map(input, |_, v| {
            (gain * f64::from(v).abs().powf(1. / gamma).copysign(v.into()) + offset) as f32
        }));
    }
    if let Stretch::Normalize { low, high } = operation {
        if !in_unit(low) || !in_unit(high) || high <= low {
            return Err(error);
        }
        let (min, max) = input
            .par_iter()
            .fold(
                || (f32::INFINITY, f32::NEG_INFINITY),
                |(a, b), &x| (a.min(x), b.max(x)),
            )
            .reduce(
                || (f32::INFINITY, f32::NEG_INFINITY),
                |(a, b), (c, d)| (a.min(c), b.max(d)),
            );
        if max <= min {
            return Ok(input.to_vec());
        }
        return Ok(map(input, |_, x| {
            (low + (f64::from(x) - f64::from(min)) * (high - low)
                / (f64::from(max) - f64::from(min))) as f32
        }));
    }
    let mono: Vec<f32>;
    let luma = if channels == 1 {
        input
    } else {
        mono = input
            .par_chunks_exact(3)
            .with_min_len(4096)
            .map(light)
            .collect();
        &mono
    };
    let (stf, low, span, mix) = match operation {
        Stretch::Midtones(stf) if stf.is_valid() => (
            PreviewStf {
                highlights: stf.highlights.max(stf.shadows + 0.000001),
                ..stf
            },
            0.,
            1.,
            1.,
        ),
        Stretch::Auto {
            blend,
            black_percent,
            white_percent,
        } if in_unit(blend)
            && (0. ..=10.).contains(&black_percent)
            && (90. ..=100.).contains(&white_percent) =>
        {
            if blend == 0. {
                return Ok(input.to_vec());
            }
            let Some((stf, low, span)) = processing_stf(
                luma,
                shape.width,
                shape.height,
                black_percent,
                white_percent,
            ) else {
                return Ok(input.to_vec());
            };
            (stf, low, span, blend)
        }
        _ => return Err(error),
    };
    let automatic = matches!(operation, Stretch::Auto { .. });
    let enhanced = map(luma, |_, v| {
        let before = f64::from(v);
        let after = stf.transfer((before - low) / span);
        if automatic {
            (before + mix * (after - before)) as f32
        } else {
            after as f32
        }
    });
    if channels == 1 {
        return Ok(enhanced);
    }
    Ok(map(input, |i, v| {
        let (before, after) = (luma[i / 3], enhanced[i / 3]);
        if before == after {
            v
        } else if before.abs() > 1e-10 {
            v * (after / before)
        } else {
            after
        }
    }))
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct ChannelShift {
    pub dx: f32,
    pub dy: f32,
    pub scale: f32,
}

pub fn rgb_shift(
    shape: Shape,
    input: &[f32],
    shift: [ChannelShift; 2],
    cubic: bool,
) -> Result<Vec<f32>, PostError> {
    checked(shape, input)?;
    if shape.channels != 3
        || !shift.iter().all(|s| {
            (-64. ..=64.).contains(&s.dx)
                && (-64. ..=64.).contains(&s.dy)
                && (0.9..=1.1).contains(&s.scale)
        })
    {
        return Err(PostError("invalid RGB shift"));
    }
    let source = Raster {
        shape,
        pixels: input,
    };
    let mut result = input.to_vec();
    let center_x = (shape.width - 1) as f32 * 0.5;
    let center_y = (shape.height - 1) as f32 * 0.5;
    let warp = |(i, dst): (usize, &mut [f32])| {
        let (x, y) = ((i % shape.width) as f32, (i / shape.width) as f32);
        for (c, transform) in [0, 2].into_iter().zip(shift) {
            if transform.dx == 0. && transform.dy == 0. && transform.scale == 1. {
                continue;
            }
            let (sx, sy) = if !cubic && transform.scale == 1. {
                (x - transform.dx, y - transform.dy)
            } else {
                (
                    center_x + transform.scale * (x - center_x) - transform.dx,
                    center_y + transform.scale * (y - center_y) - transform.dy,
                )
            };
            dst[c] = if source.contains(sx.into(), sy.into()) {
                source.sample(sx, sy, cubic)[c]
            } else {
                0.
            };
        }
    };
    if shape.pixels() >= 32768 {
        result
            .par_chunks_exact_mut(3)
            .with_min_len(2048)
            .enumerate()
            .for_each(warp);
    } else {
        result.chunks_exact_mut(3).enumerate().for_each(warp);
    }
    Ok(result)
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct Rect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub struct ColorReport {
    pub white: [f64; 3],
    pub background: [f64; 3],
    pub gain: [f64; 3],
    pub offset: [f64; 3],
}

pub fn color_calibrate(
    shape: Shape,
    input: &[f32],
    white: Rect,
    background: Rect,
) -> Result<(Vec<f32>, ColorReport), PostError> {
    checked(shape, input)?;
    if shape.channels != 3 || white.width == 0 && background.width == 0 {
        return Err(PostError("invalid color sample regions"));
    }
    let means = |r: Rect| -> Result<[f64; 3], PostError> {
        let (x, y, w, h) = (
            r.x as usize,
            r.y as usize,
            r.width as usize,
            r.height as usize,
        );
        if (w == 0) != (h == 0) || x + w > shape.width || y + h > shape.height {
            return Err(PostError("invalid color sample regions"));
        }
        let mut values = [0.; 3];
        if w > 0 {
            for row in (y..y + h).map(|j| &input[(j * shape.width + x) * 3..][..w * 3]) {
                for pixel in row.chunks_exact(3) {
                    for (total, &v) in values.iter_mut().zip(pixel) {
                        *total += f64::from(v);
                    }
                }
            }
            for v in &mut values {
                *v /= (w * h) as f64;
            }
        }
        Ok(values)
    };
    let mut report = ColorReport {
        white: means(white)?,
        background: means(background)?,
        gain: [1.; 3],
        offset: [0.; 3],
    };
    let luma = |v: [f64; 3]| 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
    let common = luma(report.background);
    let signal = luma(report.white) - common;
    for c in 0..3 {
        if white.width > 0 {
            let value = report.white[c] - report.background[c];
            if value <= 1e-8 {
                return Err(PostError(
                    "white level must exceed background in all channels",
                ));
            }
            report.gain[c] = signal / value;
        }
        report.offset[c] = common - report.gain[c] * report.background[c];
    }
    Ok((
        map(input, |i, v| {
            (report.gain[i % 3] * f64::from(v) + report.offset[i % 3]) as f32
        }),
        report,
    ))
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct BackgroundSample {
    pub x: u32,
    pub y: u32,
    pub size: u32,
}

#[derive(Clone, Copy)]
pub enum BackgroundMode {
    Center,
    Neutral,
    Zero,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct BackgroundPlane {
    pub center: f64,
    pub x: f64,
    pub y: f64,
    pub rms: f64,
    pub target: f64,
}

pub struct BackgroundReport {
    pub planes: [BackgroundPlane; 3],
    pub levels: Vec<[f64; 3]>,
}

pub fn background_plane(
    shape: Shape,
    input: &[f32],
    samples: &[BackgroundSample],
    mode: BackgroundMode,
    strength: f64,
) -> Result<(Vec<f32>, BackgroundReport), PostError> {
    checked(shape, input)?;
    if samples.len() < 3 || !(0. ..=1.).contains(&strength) {
        return Err(PostError("at least three background samples are required"));
    }
    let (width, height, n) = (shape.width, shape.height, shape.channels);
    let (cx, cy) = ((width - 1) as f64 * 0.5, (height - 1) as f64 * 0.5);
    let mut positions = Vec::with_capacity(samples.len());
    let mut levels = Vec::with_capacity(samples.len());
    let mut pixels = Vec::new();
    for s in samples {
        let (x, y, len) = (s.x as usize, s.y as usize, s.size as usize);
        let (left, top) = (x.checked_sub(len / 2), y.checked_sub(len / 2));
        let (Some(left), Some(top)) = (left, top) else {
            return Err(PostError("background sample out of bounds"));
        };
        if !(8..=1024).contains(&len) || left + len > width || top + len > height {
            return Err(PostError("background sample out of bounds"));
        }
        positions.push([
            left as f64 + (len - 1) as f64 * 0.5 - cx,
            top as f64 + (len - 1) as f64 * 0.5 - cy,
        ]);
        let mut values = [0.; 3];
        for (c, value) in values.iter_mut().enumerate().take(n) {
            pixels.clear();
            for row in (top..top + len).map(|j| &input[(j * width + left) * n..][..len * n]) {
                pixels.extend(
                    row[c..]
                        .iter()
                        .step_by(n)
                        .copied()
                        .filter(|v| v.is_finite()),
                );
            }
            if pixels.is_empty() {
                return Err(PostError("no finite pixels in background sample"));
            }
            let mid = pixels.len() / 2;
            let even = pixels.len() % 2 == 0;
            let (lower, middle, _) = pixels.select_nth_unstable_by(mid, f32::total_cmp);
            *value = if even {
                (f64::from(*middle)
                    + f64::from(*lower.iter().max_by(|a, b| a.total_cmp(b)).unwrap()))
                    / 2.
            } else {
                f64::from(*middle)
            };
        }
        levels.push(values);
    }
    let count = positions.len() as f64;
    let mx = positions.iter().map(|p| p[0]).sum::<f64>() / count;
    let my = positions.iter().map(|p| p[1]).sum::<f64>() / count;
    let (mut xx, mut xy, mut yy) = (0., 0., 0.);
    for &[x, y] in &positions {
        let (dx, dy) = (x - mx, y - my);
        xx += dx * dx;
        xy += dx * dy;
        yy += dy * dy;
    }
    let determinant = xx * yy - xy * xy;
    if determinant <= 1e-10 * (xx + yy) * (xx + yy) {
        return Err(PostError("background samples are collinear"));
    }
    let mut planes = [BackgroundPlane::default(); 3];
    for (c, p) in planes.iter_mut().enumerate().take(n) {
        let mz = levels.iter().map(|v| v[c]).sum::<f64>() / count;
        let (mut xz, mut yz) = (0., 0.);
        for (&[x, y], level) in positions.iter().zip(&levels) {
            xz += (x - mx) * (level[c] - mz);
            yz += (y - my) * (level[c] - mz);
        }
        p.x = (yy * xz - xy * yz) / determinant;
        p.y = (xx * yz - xy * xz) / determinant;
        p.center = mz - p.x * mx - p.y * my;
        p.rms = (positions
            .iter()
            .zip(&levels)
            .map(|(&[x, y], v)| {
                let r = v[c] - (p.center + p.x * x + p.y * y);
                r * r
            })
            .sum::<f64>()
            / count)
            .sqrt();
    }
    let neutral = if n == 1 {
        planes[0].center
    } else {
        0.2126 * planes[0].center + 0.7152 * planes[1].center + 0.0722 * planes[2].center
    };
    for p in planes.iter_mut().take(n) {
        p.target = match mode {
            BackgroundMode::Center => p.center,
            BackgroundMode::Neutral => neutral,
            BackgroundMode::Zero => 0.,
        };
    }
    let corrected = if strength == 0. {
        input.to_vec()
    } else {
        map(input, |i, v| {
            let (x, y) = ((i / n % width) as f64 - cx, (i / n / width) as f64 - cy);
            let p = planes[i % n];
            v - (strength * (p.center - p.target + p.x * x + p.y * y)) as f32
        })
    };
    Ok((corrected, BackgroundReport { planes, levels }))
}
