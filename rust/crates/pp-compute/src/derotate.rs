//! Project and combine one exposure at a time. The caller retains responsibility
//! for frame discovery, ephemerides, file validation, and exact exposure times.
pub(crate) mod gpu;

use crate::{
    Backend, Compute, ComputePolicy,
    sampling::Raster,
    sharpen::{Shape, record_fallback},
};
use rayon::prelude::*;
use std::{
    fmt,
    panic::{AssertUnwindSafe, catch_unwind},
};

#[derive(Clone, Copy, Debug)]
#[repr(C)]
pub struct Disk {
    pub cx: f64,
    pub cy: f64,
    pub rx: f64,
    pub ry: f64,
    pub cos_pa: f64,
    pub sin_pa: f64,
    pub cos_lat: f64,
    pub sin_lat: f64,
}

impl Disk {
    fn valid(self) -> bool {
        [
            self.cx,
            self.cy,
            self.rx,
            self.ry,
            self.cos_pa,
            self.sin_pa,
            self.cos_lat,
            self.sin_lat,
        ]
        .iter()
        .all(|p| p.is_finite())
            && self.rx > 0.
            && self.ry > 0.
            && (self.cos_pa.hypot(self.sin_pa) - 1.).abs() < 1e-6
            && (self.cos_lat.hypot(self.sin_lat) - 1.).abs() < 1e-6
    }
    fn uv(self, x: usize, y: usize) -> (f64, f64) {
        let (x, y) = (x as f64 - self.cx, y as f64 - self.cy);
        (
            (x * self.cos_pa + y * self.sin_pa) / self.rx,
            (x * self.sin_pa - y * self.cos_pa) / self.ry,
        )
    }
    fn plane(self, u: f64, v: f64) -> (f64, f64) {
        let (u, v) = (u * self.rx, v * self.ry);
        (
            self.cx + u * self.cos_pa + v * self.sin_pa,
            self.cy + u * self.sin_pa - v * self.cos_pa,
        )
    }
}

#[derive(Clone, Copy)]
pub struct Projection {
    pub disk: Disk,
    pub angle: f64,
    /// Relative to the maximum positive weight in this set.
    pub weight: f64,
}

#[derive(Clone, Copy)]
pub struct Canvas {
    pub shape: Shape,
    pub disk: Disk,
    pub reference: Disk,
    pub limb_darkening: f64,
}

impl Canvas {
    fn bounds(self) -> [usize; 4] {
        let d = self.disk;
        let x = (d.rx * d.cos_pa).hypot(d.ry * d.sin_pa);
        let y = (d.rx * d.sin_pa).hypot(d.ry * d.cos_pa);
        let clip = |v: f64, max: usize| v.clamp(0., (max - 1) as f64) as usize;
        let l = clip((d.cx - x).floor(), self.shape.width);
        let t = clip((d.cy - y).floor(), self.shape.height);
        let r = clip((d.cx + x).ceil(), self.shape.width);
        let b = clip((d.cy + y).ceil(), self.shape.height);
        [l, t, r + 1 - l, b + 1 - t]
    }
}

#[derive(Debug)]
pub enum Error {
    Input,
    Gpu(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Input => f.write_str("invalid derotation image or geometry"),
            Self::Gpu(reason) => f.write_str(reason),
        }
    }
}
impl std::error::Error for Error {}

pub struct Stream<'a> {
    canvas: Canvas,
    state: State<'a>,
}

enum State<'a> {
    Cpu(Vec<[f32; 4]>),
    Gpu(Box<gpu::Accumulator<'a>>),
}

impl Compute {
    pub fn derotation(
        &self,
        canvas: Canvas,
        frame_count: usize,
        cpu_only: bool,
    ) -> Result<Stream<'_>, Error> {
        let s = canvas.shape;
        if s.width == 0
            || s.height == 0
            || s.width > i32::MAX as usize / 4
            || s.height > i32::MAX as usize / 4
            || s.width
                .checked_mul(s.height)
                .and_then(|n| n.checked_mul(16))
                .is_none_or(|n| n > isize::MAX as usize)
            || !matches!(s.channels, 1 | 3)
            || !canvas.disk.valid()
            || !canvas.reference.valid()
            || !(0.01..=1.).contains(&canvas.limb_darkening)
            || frame_count == 0
        {
            return Err(Error::Input);
        }
        let wanted = if cpu_only || (self.policy() == ComputePolicy::Auto && frame_count < 2) {
            None
        } else if self.policy() == ComputePolicy::Auto
            && let Some(use_gpu) = crate::performance::choose(
                "derotate",
                s,
                frame_count as f64 / 4.,
                self.derotation_gpu.get().is_none(),
            )
        {
            use_gpu.then_some(None)
        } else {
            self.policy()
                .bandwidth_device(s.pixels() >= 512 * 512 && frame_count > 1)
        };
        if let Some(index) = wanted {
            let result = gpu_call(|| {
                let engine = self
                    .derotation_gpu
                    .get_or_init(|| {
                        catch_unwind(|| gpu::Engine::open(index))
                            .unwrap_or_else(|_| Err("GPU driver setup panicked".into()))
                    })
                    .as_ref()
                    .map_err(Clone::clone)?;
                gpu::Accumulator::new(engine, canvas)
            });
            if let Ok(accumulator) = result {
                return Ok(Stream {
                    canvas,
                    state: State::Gpu(Box::new(accumulator)),
                });
            }
        }
        let [_, _, width, height] = canvas.bounds();
        Ok(Stream {
            canvas,
            state: State::Cpu(vec![[0.; 4]; width * height]),
        })
    }
}

fn gpu_call<T>(operation: impl FnOnce() -> Result<T, String>) -> Result<T, Error> {
    catch_unwind(AssertUnwindSafe(operation))
        .unwrap_or_else(|_| Err("GPU projection panicked".into()))
        .map_err(|reason| {
            record_fallback(&reason);
            Error::Gpu(reason)
        })
}

impl Stream<'_> {
    pub fn backend(&self) -> Backend {
        match &self.state {
            State::Cpu(_) => Backend::Cpu,
            State::Gpu(g) => Backend::Gpu(g.index()),
        }
    }

    /// A failed GPU pass invalidates the accumulator. Restart on the CPU and
    /// replay the source frames in their original order.
    pub fn push(
        &mut self,
        shape: Shape,
        data: &[f32],
        projection: Projection,
    ) -> Result<(), Error> {
        if !shape.accepts(data)
            || shape.channels != self.canvas.shape.channels
            || !projection.disk.valid()
            || !projection.angle.is_finite()
            || !(0. ..=1.).contains(&projection.weight)
        {
            return Err(Error::Input);
        }
        if projection.weight == 0. {
            return Ok(());
        }
        let source = Raster {
            shape,
            pixels: data,
        };
        match &mut self.state {
            State::Cpu(sums) => {
                accumulate(sums, self.canvas, source, projection);
                Ok(())
            }
            State::Gpu(gpu) => gpu_call(|| gpu.push(source, projection)),
        }
    }

    pub fn finish(self, reference: &[f32]) -> Result<Vec<f32>, Error> {
        if !self.canvas.shape.accepts(reference) {
            return Err(Error::Input);
        }
        let source = Raster {
            shape: self.canvas.shape,
            pixels: reference,
        };
        match self.state {
            State::Cpu(sums) => Ok(normalize(sums, self.canvas, source)),
            State::Gpu(mut gpu) => gpu_call(|| gpu.finish(source)),
        }
    }
}

fn accumulate(sums: &mut [[f32; 4]], canvas: Canvas, source: Raster<'_>, frame: Projection) {
    let [left, top, width, height] = canvas.bounds();
    let s = canvas.shape;
    let (sin, cos) = frame.angle.sin_cos();
    let d = canvas.disk;
    let f = frame.disk;
    let ld = canvas.limb_darkening;
    let add_row = |(j, row): (usize, &mut [[f32; 4]])| {
        for (i, sum) in row.iter_mut().enumerate() {
            let (u, v) = d.uv(left + i, top + j);
            let zz = 1. - u * u - v * v;
            if zz < 0. {
                continue;
            }
            let depth = zz.sqrt();
            let (y, z) = (
                v * d.cos_lat + depth * d.sin_lat,
                depth * d.cos_lat - v * d.sin_lat,
            );
            let (x, z) = (u * cos - z * sin, u * sin + z * cos);
            let visible = y * f.sin_lat + z * f.cos_lat;
            if visible <= 0. {
                continue;
            }
            let (sx, sy) = f.plane(x, y * f.cos_lat - z * f.sin_lat);
            if !source.contains(sx, sy) {
                continue;
            }
            let pixel = source.sample(sx as f32, sy as f32, true);
            let w = (frame.weight * visible * visible) as f32;
            let level = ld + (1. - ld) * depth;
            let correction = (level / (ld + (1. - ld) * visible.min(1.))) as f32;
            for c in 0..s.channels {
                sum[c] += w * pixel[c] * correction;
            }
            sum[3] += w;
        }
    };
    if width * height >= 32768 {
        sums.par_chunks_exact_mut(width)
            .enumerate()
            .for_each(add_row);
    } else {
        sums.chunks_exact_mut(width).enumerate().for_each(add_row);
    }
}

fn normalize(sums: Vec<[f32; 4]>, canvas: Canvas, reference: Raster<'_>) -> Vec<f32> {
    let s = canvas.shape;
    let [left, top, width, height] = canvas.bounds();
    let mut output = vec![0.; s.samples()];
    let row = |(y, out): (usize, &mut [f32])| {
        for (x, out) in out.chunks_exact_mut(s.channels).enumerate() {
            let (u, v) = canvas.disk.uv(x, y);
            let (sx, sy) = canvas.reference.plane(u, v);
            let background = if reference.contains(sx, sy) {
                reference.sample(sx as f32, sy as f32, true)
            } else {
                [0.; 3]
            };
            let sum = if (left..left + width).contains(&x) && (top..top + height).contains(&y) {
                sums[(y - top) * width + x - left]
            } else {
                [0.; 4]
            };
            if sum[3] > 0. {
                let t = ((1. - u.hypot(v)) * canvas.disk.rx / 4.).clamp(0., 1.);
                for c in 0..s.channels {
                    out[c] = ((1. - t) * f64::from(background[c])
                        + t * f64::from(sum[c]) / f64::from(sum[3]))
                        as f32;
                }
            } else {
                out.copy_from_slice(&background[..s.channels]);
            }
        }
    };
    if s.pixels() >= 32768 {
        output
            .par_chunks_exact_mut(s.width * s.channels)
            .enumerate()
            .for_each(row);
    } else {
        output
            .chunks_exact_mut(s.width * s.channels)
            .enumerate()
            .for_each(row);
    }
    output
}
