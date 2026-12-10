#![forbid(unsafe_code)]

pub mod fits;
pub mod preview;
pub mod raster;
pub mod ser;
pub mod utc;

use std::io::{self, ErrorKind};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
pub enum Channels {
    Mono = 1,
    Rgb = 3,
}

impl Channels {
    pub const fn count(self) -> usize {
        self as usize
    }
}

/// Tightly packed f32 samples, row-major from the top left. RGB samples are
/// interleaved as R, G, B. Bayer mosaics use the single-channel layout.
#[derive(Clone, Debug, PartialEq)]
pub struct Image {
    width: u32,
    height: u32,
    channels: Channels,
    pixels: Vec<f32>,
}

impl Image {
    pub fn new(width: u32, height: u32, channels: Channels) -> io::Result<Self> {
        let count = sample_count(width, height, channels)?;
        Ok(Self {
            width,
            height,
            channels,
            pixels: zeroed(count)?,
        })
    }

    pub fn from_pixels(
        width: u32,
        height: u32,
        channels: Channels,
        pixels: Vec<f32>,
    ) -> io::Result<Self> {
        if pixels.len() != sample_count(width, height, channels)? {
            return Err(invalid("pixel count does not match the image layout"));
        }
        Ok(Self {
            width,
            height,
            channels,
            pixels,
        })
    }

    pub fn width(&self) -> u32 {
        self.width
    }
    pub fn height(&self) -> u32 {
        self.height
    }
    pub fn channels(&self) -> Channels {
        self.channels
    }
    pub fn pixels(&self) -> &[f32] {
        &self.pixels
    }
    pub fn pixels_mut(&mut self) -> &mut [f32] {
        &mut self.pixels
    }

    pub fn pixel(&self, x: u32, y: u32) -> Option<&[f32]> {
        let index = self.pixel_index(x, y)?;
        Some(&self.pixels[index..index + self.channels.count()])
    }

    pub fn pixel_mut(&mut self, x: u32, y: u32) -> Option<&mut [f32]> {
        let index = self.pixel_index(x, y)?;
        Some(&mut self.pixels[index..index + self.channels.count()])
    }

    fn pixel_index(&self, x: u32, y: u32) -> Option<usize> {
        if x >= self.width || y >= self.height {
            return None;
        }
        Some((y as usize * self.width as usize + x as usize) * self.channels.count())
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum BayerPattern {
    Rggb,
    Grbg,
    Gbrg,
    Bggr,
}

impl BayerPattern {
    pub fn parse(name: &str) -> Option<Self> {
        match name {
            "RGGB" => Some(Self::Rggb),
            "GRBG" => Some(Self::Grbg),
            "GBRG" => Some(Self::Gbrg),
            "BGGR" => Some(Self::Bggr),
            _ => None,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Rggb => "RGGB",
            Self::Grbg => "GRBG",
            Self::Gbrg => "GBRG",
            Self::Bggr => "BGGR",
        }
    }

    pub(crate) fn channel(self, x: u32, y: u32) -> usize {
        let pattern = match self {
            Self::Rggb => [0, 1, 1, 2],
            Self::Grbg => [1, 0, 2, 1],
            Self::Gbrg => [1, 2, 0, 1],
            Self::Bggr => [2, 1, 1, 0],
        };
        pattern[((y & 1) * 2 + (x & 1)) as usize]
    }
}

pub(crate) fn sample_count(width: u32, height: u32, channels: Channels) -> io::Result<usize> {
    (width as usize)
        .checked_mul(height as usize)
        .and_then(|n| n.checked_mul(channels.count()))
        .filter(|n| (1..=2_000_000_000).contains(n))
        .ok_or_else(|| invalid("unsupported raster dimensions"))
}

pub(crate) fn zeroed<T: Default + Clone>(count: usize) -> io::Result<Vec<T>> {
    let mut buffer = Vec::new();
    buffer.try_reserve_exact(count).map_err(io::Error::other)?;
    buffer.resize(count, T::default());
    Ok(buffer)
}

pub(crate) fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(ErrorKind::InvalidData, message.into())
}

pub(crate) fn unit(value: f32) -> f32 {
    if value.is_nan() {
        0.
    } else {
        value.clamp(0., 1.)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn image_layout_and_bounds() {
        let mut image = Image::new(2, 3, Channels::Rgb).unwrap();
        image
            .pixel_mut(1, 1)
            .unwrap()
            .copy_from_slice(&[1., 2., 3.]);
        assert_eq!(&image.pixels()[9..12], &[1., 2., 3.]);
        assert!(image.pixel(2, 0).is_none());
        assert!(image.pixel(0, 3).is_none());
        assert!(Image::from_pixels(1, 1, Channels::Rgb, vec![0.]).is_err());
        assert!(Image::new(u32::MAX, u32::MAX, Channels::Rgb).is_err());
    }
}
