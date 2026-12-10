use crate::{Channels, Image, invalid, unit};
use image::{ColorType, DynamicImage, ImageFormat, ImageReader};
use std::io;
use std::path::Path;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Depth {
    Eight,
    Sixteen,
}

pub fn read(path: impl AsRef<Path>) -> io::Result<Image> {
    let raster = ImageReader::open(path)?
        .with_guessed_format()?
        .decode()
        .map_err(io::Error::other)?;
    let (width, height) = (raster.width(), raster.height());
    let (channels, samples) = match raster {
        DynamicImage::ImageLuma8(data) => (Channels::Mono, u8_samples(data.into_raw())),
        DynamicImage::ImageLuma16(data) => (Channels::Mono, u16_samples(data.into_raw())),
        DynamicImage::ImageRgb8(data) => (Channels::Rgb, u8_samples(data.into_raw())),
        DynamicImage::ImageRgb16(data) => (Channels::Rgb, u16_samples(data.into_raw())),
        DynamicImage::ImageLumaA8(data) => (
            Channels::Mono,
            data.into_raw()
                .into_iter()
                .step_by(2)
                .map(|s| f32::from(s) / 255.)
                .collect(),
        ),
        DynamicImage::ImageLumaA16(data) => (
            Channels::Mono,
            data.into_raw()
                .into_iter()
                .step_by(2)
                .map(|s| f32::from(s) / 65535.)
                .collect(),
        ),
        DynamicImage::ImageRgba8(data) => (
            Channels::Rgb,
            u8_samples(
                data.into_raw()
                    .into_iter()
                    .enumerate()
                    .filter_map(|(i, p)| (i % 4 != 3).then_some(p))
                    .collect(),
            ),
        ),
        DynamicImage::ImageRgba16(data) => (
            Channels::Rgb,
            u16_samples(
                data.into_raw()
                    .into_iter()
                    .enumerate()
                    .filter_map(|(i, p)| (i % 4 != 3).then_some(p))
                    .collect(),
            ),
        ),
        DynamicImage::ImageRgb32F(data) => (Channels::Rgb, data.into_raw()),
        DynamicImage::ImageRgba32F(data) => (
            Channels::Rgb,
            data.into_raw()
                .into_iter()
                .enumerate()
                .filter_map(|(i, p)| (i % 4 != 3).then_some(p))
                .collect(),
        ),
        _ => return Err(invalid("unsupported raster pixel format")),
    };
    if samples.iter().any(|sample| !sample.is_finite()) {
        return Err(invalid("nonfinite raster pixel"));
    }
    Image::from_pixels(width, height, channels, samples)
}

fn u8_samples(data: Vec<u8>) -> Vec<f32> {
    data.into_iter()
        .map(|sample| f32::from(sample) / 255.)
        .collect()
}
fn u16_samples(data: Vec<u16>) -> Vec<f32> {
    data.into_iter()
        .map(|sample| f32::from(sample) / 65535.)
        .collect()
}

/// PNG/TIFF accept 8 or 16 bits per channel. Standard BMP/JPEG export is 8-bit.
pub fn write(path: impl AsRef<Path>, image: &Image, depth: Depth) -> io::Result<()> {
    let path = path.as_ref();
    let format = ImageFormat::from_path(path).map_err(io::Error::other)?;
    if !matches!(
        format,
        ImageFormat::Tiff | ImageFormat::Png | ImageFormat::Bmp | ImageFormat::Jpeg
    ) || (depth == Depth::Sixteen && matches!(format, ImageFormat::Bmp | ImageFormat::Jpeg))
    {
        return Err(invalid("unsupported raster format and export depth"));
    }
    let (bytes, color): (Vec<u8>, _) = match (image.channels(), depth) {
        (channels, Depth::Eight) => (
            image
                .pixels()
                .iter()
                .map(|&sample| (unit(sample) * 255.).round() as u8)
                .collect(),
            if channels == Channels::Mono {
                ColorType::L8
            } else {
                ColorType::Rgb8
            },
        ),
        (channels, Depth::Sixteen) => (
            image
                .pixels()
                .iter()
                .flat_map(|&sample| ((unit(sample) * 65535.).round() as u16).to_ne_bytes())
                .collect(),
            if channels == Channels::Mono {
                ColorType::L16
            } else {
                ColorType::Rgb16
            },
        ),
    };
    image::save_buffer_with_format(path, &bytes, image.width(), image.height(), color, format)
        .map_err(io::Error::other)
}
