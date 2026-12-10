//! Display-only transforms for tightly packed RGB8 previews.
use crate::{Channels, Image, invalid, sample_count, zeroed};
use std::io;

mod auto;
pub use auto::{auto_stf, processing_stf};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PreviewStf {
    pub shadows: f64,
    pub midtones: f64,
    pub highlights: f64,
}

impl Default for PreviewStf {
    fn default() -> Self {
        Self {
            shadows: 0.,
            midtones: 0.5,
            highlights: 1.,
        }
    }
}

impl PreviewStf {
    pub fn is_valid(self) -> bool {
        self.shadows >= 0.
            && self.shadows < self.highlights
            && self.highlights <= 1.
            && self.midtones > 0.
            && self.midtones < 1.
    }

    pub fn transfer(self, value: f64) -> f64 {
        if value.is_nan() {
            return 0.;
        }
        let x = ((value - self.shadows) / (self.highlights - self.shadows)).clamp(0., 1.);
        if self.midtones == 0.5 || x == 0. || x == 1. {
            x
        } else {
            (1. - self.midtones) * x / (self.midtones + (1. - 2. * self.midtones) * x)
        }
    }

    pub fn byte(self, value: f64) -> u8 {
        (255. * self.transfer(value)).round() as u8
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct PreviewRgb {
    pub width: u32,
    pub height: u32,
    pub pixels: Vec<u8>,
}

pub fn preview_dimensions(image: &Image, native: bool) -> (u32, u32) {
    let (width, height) = (image.width(), image.height());
    if native {
        (width, height)
    } else {
        fit_box(width, height, 1400, 1000)
    }
}

fn fit_box(width: u32, height: u32, max_width: u32, max_height: u32) -> (u32, u32) {
    if width <= max_width && height <= max_height {
        return (width, height);
    }
    let scaled = |limit, input, other| u64::from(limit) * u64::from(input) / u64::from(other);
    let limited_width = scaled(max_height, width, height);
    if limited_width <= u64::from(max_width) {
        (limited_width.max(1) as u32, max_height)
    } else {
        (max_width, scaled(max_width, height, width).max(1) as u32)
    }
}

struct Span {
    first: usize,
    last: usize,
    first_weight: f64,
    last_weight: f64,
    full_weight: f64,
}

impl Span {
    fn weight(&self, index: usize) -> f64 {
        if index == self.first {
            self.first_weight
        } else if index == self.last {
            self.last_weight
        } else {
            self.full_weight
        }
    }
}

fn spans(input: u32, output: u32) -> Vec<Span> {
    let (input, output) = (u64::from(input), u64::from(output));
    (0..output)
        .map(|index| {
            let start = index * input;
            let first = start / output;
            if input <= output {
                return Span {
                    first: first as usize,
                    last: first as usize,
                    first_weight: 1.,
                    last_weight: 1.,
                    full_weight: 1.,
                };
            }
            // Coordinates in units of 1/output avoid rounding fractional pixel boundaries.
            let end = start + input;
            let last = (end - 1) / output;
            Span {
                first: first as usize,
                last: last as usize,
                first_weight: ((first + 1) * output - start) as f64 / input as f64,
                last_weight: (end - last * output) as f64 / input as f64,
                full_weight: output as f64 / input as f64,
            }
        })
        .collect()
}

/// Reduce via exact source-area overlaps, then apply display STF. On expanding
/// axes the source coordinate is floor(index * source / destination).
pub fn preview_pixels(
    image: &Image,
    width: u32,
    height: u32,
    stf: PreviewStf,
) -> io::Result<PreviewRgb> {
    if !stf.is_valid() {
        return Err(invalid("invalid display STF"));
    }
    let mut pixels = zeroed(sample_count(width, height, Channels::Rgb)?)?;
    let columns = spans(image.width(), width);
    let rows = spans(image.height(), height);
    let count = image.channels().count();
    let source_width = image.width() as usize;
    for (y, row) in rows.iter().enumerate() {
        for (x, column) in columns.iter().enumerate() {
            let mut values = [0.; 3];
            for sy in row.first..=row.last {
                for sx in column.first..=column.last {
                    let offset = (sy * source_width + sx) * count;
                    let weight = row.weight(sy) * column.weight(sx);
                    for (ch, value) in values[..count].iter_mut().enumerate() {
                        *value += weight * f64::from(image.pixels()[offset + ch]);
                    }
                }
            }
            let start = (y * width as usize + x) * 3;
            let target = &mut pixels[start..start + 3];
            if count == 1 {
                target.fill(stf.byte(values[0]));
            } else {
                target.copy_from_slice(&values.map(|v| stf.byte(v)));
            }
        }
    }
    Ok(PreviewRgb {
        width,
        height,
        pixels,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn area_average_before_stf_and_noninteger_axes() {
        let mono = Image::from_pixels(3, 2, Channels::Mono, vec![0., 1., 0., 0., 1., 0.]).unwrap();
        let result = preview_pixels(&mono, 2, 1, PreviewStf::default()).unwrap();
        assert_eq!(result.pixels, [85; 6]);
        let rgb = Image::from_pixels(
            2,
            2,
            Channels::Rgb,
            vec![1., 0., 0., 0., 1., 0., 0., 0.5, 1., 1., 0., 1.],
        )
        .unwrap();
        let actual = preview_pixels(
            &rgb,
            1,
            1,
            PreviewStf {
                midtones: 0.25,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(actual.pixels, [191, 164, 191]);
        assert_eq!(mono.pixels()[1], 1.);
        assert!(preview_pixels(&mono, 0, 1, PreviewStf::default()).is_err());
    }

    #[test]
    fn auto_stf_brightens_dark_disk_and_handles_flat_fields() {
        let mut image = Image::from_pixels(64, 64, Channels::Mono, vec![0.02; 4096]).unwrap();
        for y in 0..64 {
            for x in 0..64 {
                if (f64::from(x) - 31.5).hypot(f64::from(y) - 31.5) < 21. {
                    image.pixel_mut(x, y).unwrap()[0] = 0.11 + x as f32 * 0.001;
                }
            }
        }
        let stf = auto_stf(&image);
        assert!(stf.is_valid());
        assert!(stf.byte(0.14) > 36 && stf.byte(0.02) < 5);
        let flat = Image::from_pixels(3, 1, Channels::Mono, vec![0.1; 3]).unwrap();
        let stf = auto_stf(&flat);
        assert!(stf.is_valid() && stf.highlights == 1.);
        assert!(stf.byte(0.1) >= 60);
        assert_eq!(flat.pixels(), &[0.1; 3]);
    }
}
