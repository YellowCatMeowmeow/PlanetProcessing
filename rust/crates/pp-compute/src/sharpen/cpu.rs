use super::*;
use rayon::prelude::*;
use rustfft::{FftPlanner, num_complex::Complex32};

pub(super) fn run(
    program: &Program<'_>,
    input: &[f32],
    progress: &mut Progress<'_>,
) -> Result<Vec<f32>, SharpenError> {
    let mut slots: [Vec<f32>; SLOTS] = std::array::from_fn(|_| Vec::new());
    slots[ORIGINAL] = input.to_vec();
    if let Some(extra) = program.extra {
        slots[LIGHT] = extra.to_vec();
    }
    let mut sigma = 0.;
    for step in &program.steps {
        match step {
            Step::Checkpoint { done, total } if !progress(*done, *total) => {
                return Err(SharpenError::Cancelled);
            }
            Step::Checkpoint { .. } => (),
            Step::Median { a, b } => sigma = noise_sigma(&slots[*a], &slots[*b]),
            Step::Pixel(pass) => {
                let mut output = std::mem::take(&mut slots[pass.output]);
                output.resize(program.shape.pixels() * pass.channels, 0.);
                let [a, b, c] = pass.inputs.map(|i| slots[i].as_slice());
                run_pixel(program.shape, pass, a, b, c, sigma, &mut output);
                slots[pass.output] = output;
            }
            Step::Wiener {
                input,
                output,
                response,
            } => {
                slots[*output] = wiener(program.shape, &slots[*input], response);
            }
        }
    }
    Ok(std::mem::take(&mut slots[program.output]))
}

fn fill(output: &mut [f32], compute: impl Fn(usize) -> f32 + Sync) {
    if output.len() >= 32768 {
        output
            .par_chunks_mut(4096)
            .enumerate()
            .for_each(|(chunk, values)| {
                for (i, value) in values.iter_mut().enumerate() {
                    *value = compute(chunk * 4096 + i);
                }
            });
    } else {
        for (i, value) in output.iter_mut().enumerate() {
            *value = compute(i);
        }
    }
}

fn run_pixel(
    shape: Shape,
    pass: &Pass,
    a: &[f32],
    b: &[f32],
    c: &[f32],
    sigma: f64,
    output: &mut [f32],
) {
    let width = shape.width;
    let channels = pass.channels;
    let neighbor = |i: usize, dx: i32, dy: i32| {
        let x = (i / channels % width) as i32;
        let y = (i / channels / width) as i32;
        let sx = (x + dx).clamp(0, width as i32 - 1) as usize;
        let sy = (y + dy).clamp(0, shape.height as i32 - 1) as usize;
        a[(sy * width + sx) * channels + i % channels]
    };
    match &pass.kernel {
        Kernel::Kernel5 { weights, offset } => fill(output, |i| {
            let mut sum = f64::from(*offset);
            for (k, &w) in weights.iter().enumerate() {
                sum +=
                    f64::from(w) * f64::from(neighbor(i, (k % 5) as i32 - 2, (k / 5) as i32 - 2));
            }
            sum.clamp(0., 1.) as f32
        }),
        Kernel::MedianFilter { radius, threshold } => fill(output, |i| {
            let mut values = [0.; 49];
            let mut n = 0;
            for y in -*radius..=*radius {
                for x in -*radius..=*radius {
                    values[n] = neighbor(i, x, y);
                    n += 1;
                }
            }
            let (_, median, _) = values[..n].select_nth_unstable_by(n / 2, f32::total_cmp);
            if threshold.is_some_and(|t| (a[i] - *median).abs() <= t) {
                a[i]
            } else {
                *median
            }
        }),
        Kernel::Bilateral {
            radius,
            range,
            spatial,
        } => fill(output, |i| {
            let (mut weighted, mut total, mut tap) = (0., 0., 0);
            for y in -*radius..=*radius {
                for x in -*radius..=*radius {
                    let pixel = neighbor(i, x, y);
                    let delta = pixel - a[i];
                    let weight = spatial[tap] * (range * delta * delta).exp();
                    weighted += weight * pixel;
                    total += weight;
                    tap += 1;
                }
            }
            weighted / total
        }),
        Kernel::ChromaExtract => fill(output, |i| if i % 3 == 1 { 0. } else { a[i] - b[i / 3] }),
        Kernel::ChromaRestore => fill(output, |i| {
            let l = b[i / 3];
            if i % 3 == 1 {
                l - (0.2126 * a[i - 1] + 0.0722 * a[i + 1]) / 0.7152
            } else {
                l + a[i]
            }
        }),
        Kernel::ColorDenoise { saturation, gain } => fill(output, |i| {
            (gain * (f64::from(b[i / 3]) + saturation * f64::from(a[i] - c[i / 3]))) as f32
        }),
        Kernel::Luminance => fill(output, |i| {
            0.2126 * a[3 * i] + 0.7152 * a[3 * i + 1] + 0.0722 * a[3 * i + 2]
        }),
        Kernel::RestoreColor { rl } => fill(output, |i| {
            let (before, after) = (b[i / 3], c[i / 3]);
            if before == after {
                return a[i];
            }
            if *rl {
                if before > 1e-8 {
                    a[i] * (after / before).clamp(0.2, 4.)
                } else {
                    a[i]
                }
            } else if before.abs() > 1e-10 {
                a[i] * (after / before)
            } else {
                after
            }
        }),
        Kernel::Spline { step, vertical } => {
            let taps = [-2., -1., 0., 1., 2.].map(|x| {
                let position = x * step;
                (position.floor() as i32, position.fract().rem_euclid(1.))
            });
            let size = if *vertical { shape.height } else { width };
            let indexing: Vec<_> = (0..size)
                .map(|x| {
                    taps.map(|(offset, _)| {
                        (
                            coordinate(x as i32 + offset, size as i32, Border::Reflect),
                            coordinate(x as i32 + offset + 1, size as i32, Border::Reflect),
                        )
                    })
                })
                .collect();
            fill(output, |i| {
                let (x, y) = (i % width, i / width);
                let (site, stride, base) = if *vertical {
                    (y, width, x)
                } else {
                    (x, 1, y * width)
                };
                let mut sum = 0.;
                for (k, (lo, hi)) in indexing[site].iter().enumerate() {
                    let f = taps[k].1;
                    sum += [0.0625, 0.25, 0.375, 0.25, 0.0625][k]
                        * (f64::from(a[base + lo * stride]) * (1. - f)
                            + f64::from(a[base + hi * stride]) * f);
                }
                sum as f32
            });
        }
        Kernel::Gaussian {
            taps,
            border,
            vertical,
            wide_sum,
        } => {
            gaussian(
                shape, channels, a, output, taps, *border, *vertical, *wide_sum,
            );
        }
        Kernel::Box { radius, vertical } => box_blur(shape, a, output, *radius as usize, *vertical),
        Kernel::Band { gain, noise } => {
            let threshold = if *gain > 0. {
                sigma * noise / 100. * 3.
            } else {
                0.
            };
            fill(output, |i| {
                let detail = f64::from(b[i] - c[i]);
                a[i] + (gain * (detail.abs() - threshold).max(0.).copysign(detail)) as f32
            });
        }
        Kernel::Add { gain } => fill(output, |i| a[i] + (gain * f64::from(b[i])) as f32),
        Kernel::Floor => fill(output, |i| a[i].max(1e-8)),
        Kernel::Unit => output.fill(1.),
        Kernel::Ratio => fill(output, |i| a[i] / b[i].max(1e-8)),
        Kernel::Correction { dering, custom } => fill(output, |i| {
            let factor = if *custom {
                if c[i] > 1e-8 { b[i] / c[i] } else { 1. }
            } else {
                b[i]
            };
            a[i] * if *dering {
                factor.clamp(0.5, 2.)
            } else {
                factor
            }
        }),
        Kernel::Psf { taps, transpose } => fill(output, |i| {
            let (x, y) = ((i % width) as i32, (i / width) as i32);
            let (w, h) = (width as i32, shape.height as i32);
            let mut sum = 0.;
            for tap in taps {
                if *transpose {
                    let indices = |site: i32, d: i32, n: i32| {
                        [
                            (site + d).rem_euclid(2 * n),
                            (2 * n - 1 - site + d).rem_euclid(2 * n),
                        ]
                    };
                    for yy in indices(y, tap.dy, h).into_iter().filter(|&p| p < h) {
                        for xx in indices(x, tap.dx, w).into_iter().filter(|&p| p < w) {
                            sum += tap.weight * f64::from(a[yy as usize * width + xx as usize]);
                        }
                    }
                } else {
                    let xx = coordinate(x - tap.dx, w, Border::Symmetric);
                    let yy = coordinate(y - tap.dy, h, Border::Symmetric);
                    sum += tap.weight * f64::from(a[yy * width + xx]);
                }
            }
            sum as f32
        }),
        Kernel::DarkMask => fill(output, |i| {
            let t = ((a[i] - 0.006) / 0.024).clamp(0., 1.);
            t * t * (3. - 2. * t)
        }),
        Kernel::Blend { blend, masked } => fill(output, |i| {
            let mask = if *masked { c[i] } else { 1. };
            a[i] + (*blend as f32) * mask * (b[i] - a[i])
        }),
        Kernel::Unsharp(Unsharp::Classic { amount }) => fill(output, |i| {
            (a[i] + (*amount as f32) * (a[i] - b[i])).max(0.)
        }),
        Kernel::Unsharp(Unsharp::Fixed { amount, .. }) => fill(output, |i| {
            a[i] + ((amount - 1.) * f64::from(a[i] - b[i])) as f32
        }),
        Kernel::Unsharp(Unsharp::Adaptive {
            min,
            max,
            threshold,
            width,
            ..
        }) => fill(output, |i| {
            let t = f64::from((0.5 + (f64::from(b[i]) - threshold) / width).clamp(0., 1.) as f32);
            let factor = (min + (max - min) * t * t * (3. - 2. * t)) - 1.;
            a[i] + (factor * f64::from(a[i] - b[i])) as f32
        }),
        Kernel::LayerBlend {
            disk,
            mode,
            opacity,
            invert,
        } => {
            let (sin, cos) = disk.map_or((0., 1.), |d| d.angle_rad.sin_cos());
            fill(output, |i| {
                let mask = disk.map_or(1., |d| {
                    let site = i / channels;
                    let x = (site % width) as f64 - d.cx;
                    let y = (site / width) as f64 - d.cy;
                    let u = (x * cos + y * sin) / d.rx;
                    let v = (x * sin - y * cos) / d.ry;
                    (0.5 + ((1. - (u * u + v * v).sqrt()) * d.rx.min(d.ry) - d.inset) / d.feather)
                        .clamp(0., 1.) as f32
                });
                let weight = opacity * if *invert { 1. - mask } else { mask };
                let lo = a[i].clamp(0., 1.);
                let hi = b[i].clamp(0., 1.);
                let mix = match mode {
                    1 => 1. - (1. - lo) * (1. - hi),
                    2 => lo * hi,
                    3 if lo < 0.5 => 2. * lo * hi,
                    3 => 1. - 2. * (1. - lo) * (1. - hi),
                    4 => (1. - 2. * hi) * lo * lo + 2. * hi * lo,
                    5 => a[i].max(b[i]),
                    6 => a[i].min(b[i]),
                    7 => a[i] + b[i],
                    8 => (a[i] - b[i]).abs(),
                    _ => b[i],
                };
                a[i] * (1. - weight) + mix * weight
            });
        }
        Kernel::Limb(disk) => {
            let (sin, cos) = disk.angle_rad.sin_cos();
            let minor = disk.rx.min(disk.ry);
            fill(output, |i| {
                let site = i / channels;
                let x = (site % width) as f64 - disk.cx;
                let y = (site / width) as f64 - disk.cy;
                let rho = ((x * cos + y * sin) / disk.rx).hypot((x * sin - y * cos) / disk.ry);
                let t = (((1. - rho) * minor - disk.inset) / disk.feather).clamp(0., 1.);
                if t == 0. {
                    a[i]
                } else if t == 1. {
                    b[i]
                } else {
                    ((1. - t * t * (3. - 2. * t)) * f64::from(a[i])
                        + t * t * (3. - 2. * t) * f64::from(b[i])) as f32
                }
            });
        }
    }
}

fn gaussian(
    shape: Shape,
    channels: usize,
    input: &[f32],
    output: &mut [f32],
    taps: &[f64],
    border: Border,
    vertical: bool,
    wide_sum: bool,
) {
    let stride = if vertical {
        shape.width * channels
    } else {
        channels
    };
    let size = if vertical { shape.height } else { shape.width };
    let radius = (taps.len() / 2) as i32;
    let coords: Vec<_> = (0..size)
        .flat_map(|site| {
            (-radius..=radius)
                .map(move |delta| coordinate(site as i32 + delta, size as i32, border) * stride)
        })
        .collect();
    let narrow_taps: Vec<_> = taps.iter().map(|&v| v as f32).collect();
    let indices = |i| {
        let site = (i / stride) % size;
        (
            i - site * stride,
            &coords[site * taps.len()..][..taps.len()],
        )
    };
    if wide_sum {
        fill(output, |i| {
            let (base, coords) = indices(i);
            let mut sum = 0.;
            for (&offset, &tap) in coords.iter().zip(taps) {
                sum += f64::from(input[base + offset]) * tap;
            }
            sum as f32
        });
    } else {
        fill(output, |i| {
            let (base, coords) = indices(i);
            let mut sum = 0.;
            for (&offset, &tap) in coords.iter().zip(&narrow_taps) {
                sum += input[base + offset] * tap;
            }
            sum
        });
    }
}

fn box_blur(shape: Shape, source: &[f32], output: &mut [f32], r: usize, vertical: bool) {
    let (length, stride) = if vertical {
        (shape.height, shape.width)
    } else {
        (shape.width, 1)
    };
    let div = f64::from(1. / (2 * r + 1) as f32);
    let line = |(index, out): (usize, &mut [f32])| {
        let start = if vertical { index } else { index * length };
        let value = |i: usize| source[start + i.min(length - 1) * stride];
        let mut sum = f64::from(value(0)) * r as f64;
        for i in 0..=r {
            sum += f64::from(value(i));
        }
        for (i, out) in out.iter_mut().enumerate() {
            *out = (sum * div) as f32;
            sum += f64::from(value(i + r + 1) - value(i.saturating_sub(r)));
        }
    };
    if vertical {
        let mut transposed = vec![0.; output.len()];
        transposed.par_chunks_mut(length).enumerate().for_each(line);
        fill(output, |i| {
            transposed[i % shape.width * length + i / shape.width]
        });
    } else {
        output.par_chunks_mut(length).enumerate().for_each(line);
    }
}

fn wiener(shape: Shape, input: &[f32], response: &[f32]) -> Vec<f32> {
    let mut planner = FftPlanner::new();
    let forward = planner.plan_fft_forward(FFT_SIDE);
    let inverse = planner.plan_fft_inverse(FFT_SIDE);
    let mut output = vec![0.; input.len()];
    output
        .par_chunks_mut(shape.width * FFT_CORE)
        .enumerate()
        .for_each(|(row, band)| {
            let mut tile = vec![Complex32::default(); FFT_TILE];
            let mut line = vec![Complex32::default(); FFT_SIDE];
            let mut scratch = vec![
                Complex32::default();
                forward
                    .get_inplace_scratch_len()
                    .max(inverse.get_inplace_scratch_len())
            ];
            for col in 0..shape.width.div_ceil(FFT_CORE) {
                let left = col * FFT_CORE;
                let top = row * FFT_CORE;
                let reflect = |offset: usize, start: usize, size: usize| {
                    coordinate(
                        (start + offset) as i32 - FFT_BORDER as i32,
                        size as i32,
                        Border::Reflect,
                    )
                };
                let xs = std::array::from_fn::<_, FFT_SIDE, _>(|x| reflect(x, left, shape.width));
                for (y, row) in tile.chunks_exact_mut(FFT_SIDE).enumerate() {
                    let src = reflect(y, top, shape.height) * shape.width;
                    for (x, pixel) in row.iter_mut().enumerate() {
                        *pixel = Complex32::new(input[src + xs[x]], 0.);
                    }
                    forward.process_with_scratch(row, &mut scratch);
                }
                for x in 0..FFT_SIDE {
                    for y in 0..FFT_SIDE {
                        line[y] = tile[y * FFT_SIDE + x];
                    }
                    forward.process_with_scratch(&mut line, &mut scratch);
                    for y in 0..FFT_SIDE {
                        line[y] *= response[y * FFT_SIDE + x];
                    }
                    inverse.process_with_scratch(&mut line, &mut scratch);
                    for y in 0..FFT_SIDE {
                        tile[y * FFT_SIDE + x] = line[y];
                    }
                }
                for (y, row) in band.chunks_exact_mut(shape.width).enumerate() {
                    let line = &mut tile[(y + FFT_BORDER) * FFT_SIDE..][..FFT_SIDE];
                    inverse.process_with_scratch(line, &mut scratch);
                    for x in 0..FFT_CORE.min(shape.width - left) {
                        row[left + x] = line[x + FFT_BORDER].re / FFT_TILE as f32;
                    }
                }
            }
        });
    output
}
