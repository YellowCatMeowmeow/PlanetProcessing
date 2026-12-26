use super::{PreviewStf, fit_box};
use crate::Image;

struct Plane {
    width: usize,
    height: usize,
    samples: Vec<f32>,
}

struct Disk {
    x: f64,
    y: f64,
    radius: f64,
}

fn fit(width: usize, height: usize, max: usize) -> (usize, usize) {
    let ratio = (max as f64 / width.max(height) as f64).min(1.);
    (
        (width as f64 * ratio).round().max(1.) as usize,
        (height as f64 * ratio).round().max(1.) as usize,
    )
}

fn sample_luminance(image: &Image) -> Plane {
    let (width, height) = fit_box(image.width(), image.height(), 640, 640);
    let (width, height) = (width as usize, height as usize);
    let mut samples = Vec::with_capacity(width * height);
    for y in 0..height {
        let sy = ((2 * y + 1) * image.height() as usize / (2 * height)) as u32;
        for x in 0..width {
            let sx = ((2 * x + 1) * image.width() as usize / (2 * width)) as u32;
            let p = image.pixel(sx, sy).unwrap();
            let light = if p.len() == 1 {
                p[0]
            } else {
                0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]
            };
            samples.push(if light.is_finite() { light } else { 0. });
        }
    }
    Plane {
        width,
        height,
        samples,
    }
}

fn thumbnail_of(source: &[f32], source_width: usize, source_height: usize, max: usize) -> Plane {
    let (width, height) = fit(source_width, source_height, max);
    if (width, height) == (source_width, source_height) {
        return Plane {
            width,
            height,
            samples: source.to_vec(),
        };
    }
    let mut samples = Vec::with_capacity(width * height);
    let read = |x, y| source[y * source_width + x];
    for y in 0..height {
        let sy = ((y as f64 + 0.5) * source_height as f64 / height as f64 - 0.5)
            .clamp(0., (source_height - 1) as f64);
        let iy = sy as usize;
        let jy = (iy + 1).min(source_height - 1);
        let dy = (sy - iy as f64) as f32;
        for x in 0..width {
            let sx = ((x as f64 + 0.5) * source_width as f64 / width as f64 - 0.5)
                .clamp(0., (source_width - 1) as f64);
            let ix = sx as usize;
            let jx = (ix + 1).min(source_width - 1);
            let dx = (sx - ix as f64) as f32;
            samples.push(
                (read(ix, iy) * (1. - dx) + read(jx, iy) * dx) * (1. - dy)
                    + (read(ix, jy) * (1. - dx) + read(jx, jy) * dx) * dy,
            );
        }
    }
    Plane {
        width,
        height,
        samples,
    }
}

fn blur(plane: &mut Plane) {
    const RADIUS: isize = 5; // ceil(3 * 1.5), as in the solar profile.
    let original: Vec<_> = (-RADIUS..=RADIUS)
        .map(|i| (-(i * i) as f64 / 4.5).exp())
        .collect();
    let sum: f32 = original.iter().sum::<f64>() as f32;
    let kernel: Vec<_> = original.into_iter().map(|x| x as f32 / sum).collect();
    let (width, height) = (plane.width, plane.height);
    let mut temporary = vec![0.; width * height];
    for y in 0..height {
        for x in 0..width {
            temporary[y * width + x] = (-RADIUS..=RADIUS)
                .zip(&kernel)
                .map(|(step, k)| {
                    let nx = (x as isize + step).clamp(0, width as isize - 1) as usize;
                    plane.samples[y * width + nx] * k
                })
                .sum();
        }
    }
    for y in 0..height {
        for x in 0..width {
            plane.samples[y * width + x] = (-RADIUS..=RADIUS)
                .zip(&kernel)
                .map(|(step, k)| {
                    let ny = (y as isize + step).clamp(0, height as isize - 1) as usize;
                    temporary[ny * width + x] * k
                })
                .sum();
        }
    }
}

fn percentile(values: &[f32], percent: f64) -> f64 {
    let mut values = values.to_vec();
    let index = (percent / 100. * (values.len() - 1) as f64) as usize;
    f64::from(*values.select_nth_unstable_by(index, f32::total_cmp).1)
}

fn neighbours(index: usize, width: usize, height: usize) -> [Option<usize>; 4] {
    let (x, y) = (index % width, index / width);
    [
        (x > 0).then(|| index - 1),
        (x + 1 < width).then_some(index + 1),
        (y > 0).then(|| index - width),
        (y + 1 < height).then_some(index + width),
    ]
}

fn disk_region(source: &Plane) -> Option<Disk> {
    disk_region_of(&source.samples, source.width, source.height)
}

fn disk_region_of(source: &[f32], width: usize, height: usize) -> Option<Disk> {
    let mut plane = thumbnail_of(source, width, height, 512);
    let size = (width, height);
    blur(&mut plane);
    let lo = percentile(&plane.samples, 0.5);
    let hi = percentile(&plane.samples, 99.5);
    if hi - lo < 1e-8 {
        return None;
    }
    let mut hist = [0u32; 256];
    for &value in &plane.samples {
        hist[(((f64::from(value) - lo) / (hi - lo) * 255.) as i32).clamp(0, 255) as usize] += 1;
    }
    let total = plane.samples.len() as f64;
    let weighted = hist
        .iter()
        .enumerate()
        .map(|(i, &h)| i as f64 * f64::from(h))
        .sum::<f64>();
    let (mut count, mut first, mut best, mut threshold) = (0., 0., -1., 24);
    for (i, &h) in hist[..255].iter().enumerate() {
        count += f64::from(h);
        first += i as f64 * f64::from(h);
        if count < 1. || total - count < 1. {
            continue;
        }
        let difference = first / count - (weighted - first) / (total - count);
        let score = count * (total - count) * difference * difference;
        if score > best {
            best = score;
            threshold = i;
        }
    }
    let cut = lo + (hi - lo) * threshold.max(12) as f64 / 255.;
    let mut mask: Vec<_> = plane
        .samples
        .iter()
        .map(|&v| u8::from(f64::from(v) > cut))
        .collect();
    let (width, height) = (plane.width, plane.height);
    let (mut component, mut largest) = (Vec::new(), Vec::new());
    for begin in 0..mask.len() {
        if mask[begin] != 1 {
            continue;
        }
        component.clear();
        component.push(begin);
        mask[begin] = 2;
        let mut cursor = 0;
        while cursor < component.len() {
            for next in neighbours(component[cursor], width, height)
                .into_iter()
                .flatten()
            {
                if mask[next] == 1 {
                    mask[next] = 2;
                    component.push(next);
                }
            }
            cursor += 1;
        }
        if component.len() > largest.len() {
            std::mem::swap(&mut largest, &mut component);
        }
    }
    if (largest.len() as f64) < 24f64.max(total * 0.03) || largest.len() as f64 > total * 0.90 {
        return None;
    }
    mask.fill(0);
    for &index in &largest {
        mask[index] = 1;
    }
    let mut edge = Vec::new();
    let mut border = 0;
    for index in largest {
        let adjacent = neighbours(index, width, height);
        if adjacent.contains(&None) {
            border += 1;
        } else if adjacent.into_iter().flatten().any(|p| mask[p] == 0) {
            edge.push(((index % width) as f64, (index / width) as f64));
        }
    }
    if edge.len() < 30 || border as f64 > edge.len() as f64 * 0.12 {
        return None;
    }
    let (cx, cy, radius) = fit_circle(&edge)?;
    if radius < 10.
        || cx
            .min(cy)
            .min((width - 1) as f64 - cx)
            .min((height - 1) as f64 - cy)
            < radius * 0.90
    {
        return None;
    }
    let (sx, sy) = (size.0 as f64 / width as f64, size.1 as f64 / height as f64);
    Some(Disk {
        x: cx * sx,
        y: cy * sy,
        radius: radius * (sx + sy) / 2.,
    })
}

fn fit_circle(edge: &[(f64, f64)]) -> Option<(f64, f64, f64)> {
    let count = edge.len() as f64;
    let mx = edge.iter().map(|p| p.0).sum::<f64>() / count;
    let my = edge.iter().map(|p| p.1).sum::<f64>() / count;
    let (mut xx, mut xy, mut yy, mut xz, mut yz, mut zz) = (0., 0., 0., 0., 0., 0.);
    for &(x, y) in edge {
        let (x, y) = (x - mx, y - my);
        let z = x * x + y * y;
        xx += x * x;
        xy += x * y;
        yy += y * y;
        xz += x * z;
        yz += y * z;
        zz += z;
    }
    let det = xx * yy - xy * xy;
    if det < 1. {
        return None;
    }
    let (a, b) = (
        (xz * yy - yz * xy) / (2. * det),
        (yz * xx - xz * xy) / (2. * det),
    );
    let (cx, cy, radius) = (mx + a, my + b, (zz / count + a * a + b * b).sqrt());
    let residual = edge
        .iter()
        .map(|&(x, y)| ((x - cx).hypot(y - cy) - radius).abs())
        .sum::<f64>()
        / count;
    (residual / radius <= 0.10).then_some((cx, cy, radius))
}

/// Match the preview service's percentile, disk-aware median/MAD and
/// display-slider quantization. The float image stays untouched.
pub fn auto_stf(image: &Image) -> PreviewStf {
    let plane = sample_luminance(image);
    let lo = percentile(&plane.samples, 0.25);
    let hi = percentile(&plane.samples, 99.75).max(lo + 1e-6);
    let (lo, hi) = (lo.clamp(0., 1.), hi.clamp(0., 1.));
    let (lo, hi) = if hi - lo > 0.001 { (lo, hi) } else { (0., 1.) };
    let disk = disk_region(&plane);
    let (black, mid) = measure_stf(&plane, lo, hi, disk, (1., 1.)).unwrap_or((0., 0.5));
    let shadows = ((lo + (hi - lo) * black) * 1000.).round().clamp(0., 999.);
    let highlights = (hi * 1000.).round().clamp(shadows + 1., 1000.);
    PreviewStf {
        shadows: shadows * 0.001,
        midtones: (mid * 1000.).round().clamp(1., 999.) * 0.001,
        highlights: highlights * 0.001,
    }
}

/// Measure the floating-point processing stretch from native luminance.
/// Returns the unquantized transfer and the original percentile range.
pub fn processing_stf(
    luminance: &[f32],
    width: usize,
    height: usize,
    black_percent: f64,
    white_percent: f64,
) -> Option<(PreviewStf, f64, f64)> {
    if width == 0
        || height == 0
        || width.checked_mul(height) != Some(luminance.len())
        || !(0. ..=100.).contains(&black_percent)
        || !(black_percent..=100.).contains(&white_percent)
    {
        return None;
    }
    let small = thumbnail_of(luminance, width, height, 640);
    let low = percentile(&small.samples, black_percent);
    let high = percentile(&small.samples, white_percent);
    if high <= low + 1e-6 {
        return None;
    }
    let disk = disk_region_of(luminance, width, height);
    let (black, mid) = measure_stf(
        &small,
        low,
        high,
        disk,
        (
            width as f64 / small.width as f64,
            height as f64 / small.height as f64,
        ),
    )
    .unwrap_or((0., 0.5));
    Some((
        PreviewStf {
            shadows: black,
            midtones: mid.clamp(0.0001, 0.9999),
            highlights: 1.,
        },
        low,
        high - low,
    ))
}

fn measure_stf(
    plane: &Plane,
    lo: f64,
    hi: f64,
    disk: Option<Disk>,
    scale: (f64, f64),
) -> Option<(f64, f64)> {
    let mut whole = Vec::with_capacity(plane.samples.len());
    let mut values = Vec::with_capacity(plane.samples.len());
    for (index, &sample) in plane.samples.iter().enumerate() {
        let value = ((f64::from(sample) - lo) / (hi - lo) - 0.5 + 0.5).clamp(0., 1.);
        whole.push(value);
        let (x, y) = ((index % plane.width) as f64, (index / plane.width) as f64);
        if disk
            .as_ref()
            .is_none_or(|d| (x * scale.0 - d.x).hypot(y * scale.1 - d.y) <= 0.92 * d.radius)
        {
            values.push(value);
        }
    }
    if values.is_empty() {
        return None;
    }
    let center = values.len() / 2;
    let median = *values.select_nth_unstable_by(center, f64::total_cmp).1;
    for value in &mut values {
        *value = (*value - median).abs();
    }
    let deviation = 1.4826 * *values.select_nth_unstable_by(center, f64::total_cmp).1;
    let low_percentile = whole.len() / 200;
    let sky = *whole
        .select_nth_unstable_by(low_percentile, f64::total_cmp)
        .1;
    let black = (median - 2.8 * deviation)
        .min(median - 0.0001f64.max((1. - median) * 0.001))
        .clamp(0., 0.98)
        .min(sky);
    let normalized = ((median - black) / (1. - black)).clamp(0.0001, 0.9999);
    let mid = 0.75 * normalized / (0.25 + 0.5 * normalized);
    Some((black, mid))
}
