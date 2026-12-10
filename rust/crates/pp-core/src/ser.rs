use crate::{BayerPattern, Channels, Image, invalid, unit, utc, zeroed};
use std::fs::{File, OpenOptions};
use std::io::{self, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

const HEADER_SIZE: usize = 178;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Color {
    Mono,
    Bayer(BayerPattern),
    Rgb,
    Bgr,
}

impl Color {
    pub fn id(self) -> u32 {
        match self {
            Self::Mono => 0,
            Self::Bayer(BayerPattern::Rggb) => 8,
            Self::Bayer(BayerPattern::Grbg) => 9,
            Self::Bayer(BayerPattern::Gbrg) => 10,
            Self::Bayer(BayerPattern::Bggr) => 11,
            Self::Rgb => 100,
            Self::Bgr => 101,
        }
    }

    fn from_id(id: u32) -> io::Result<Self> {
        Ok(match id {
            0 => Self::Mono,
            8 => Self::Bayer(BayerPattern::Rggb),
            9 => Self::Bayer(BayerPattern::Grbg),
            10 => Self::Bayer(BayerPattern::Gbrg),
            11 => Self::Bayer(BayerPattern::Bggr),
            100 => Self::Rgb,
            101 => Self::Bgr,
            _ => return Err(invalid(format!("unsupported SER ColorID {id}"))),
        })
    }

    pub fn channels(self) -> Channels {
        match self {
            Self::Rgb | Self::Bgr => Channels::Rgb,
            Self::Mono | Self::Bayer(_) => Channels::Mono,
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Endian {
    Little,
    Big,
}

/// Pixel-order flag conventions in existing SER files. Header integers and
/// timestamps are always little-endian under either convention.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum EndianFlag {
    #[default]
    PlanetProcessing,
    SpecificationV3,
}

impl EndianFlag {
    fn encode(self, endian: Endian) -> u32 {
        u32::from((endian == Endian::Big) ^ (self == Self::SpecificationV3))
    }

    fn decode(self, value: u32) -> io::Result<Endian> {
        if value > 1 {
            return Err(invalid("invalid SER endian flag"));
        }
        Ok(if self.encode(Endian::Big) == value {
            Endian::Big
        } else {
            Endian::Little
        })
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Header {
    pub lu_id: u32,
    pub color: Color,
    pub endian: Endian,
    pub width: u32,
    pub height: u32,
    pub bit_depth: u32,
    pub frames: u32,
    pub observer: [u8; 40],
    pub instrument: [u8; 40],
    pub telescope: [u8; 40],
    pub start_local_ticks: u64,
    pub start_utc_ticks: u64,
}

impl Header {
    pub fn new(width: u32, height: u32, frames: u32, color: Color, bit_depth: u32) -> Self {
        Self {
            lu_id: 0,
            color,
            endian: Endian::Little,
            width,
            height,
            bit_depth,
            frames,
            observer: [0; 40],
            instrument: [0; 40],
            telescope: [0; 40],
            start_local_ticks: 0,
            start_utc_ticks: 0,
        }
    }

    fn frame_bytes(&self) -> io::Result<u64> {
        if !(1..=65_536).contains(&self.width)
            || !(1..=65_536).contains(&self.height)
            || !(1..=16).contains(&self.bit_depth)
            || self.frames == 0
        {
            return Err(invalid("invalid SER dimensions, bit depth or frame count"));
        }
        Ok(u64::from(self.width)
            * u64::from(self.height)
            * self.color.channels().count() as u64
            * if self.bit_depth <= 8 { 1 } else { 2 })
    }

    fn sample_max(&self) -> u16 {
        if self.bit_depth <= 8 {
            255
        } else {
            ((1u32 << self.bit_depth) - 1) as u16
        }
    }

    fn decode(data: [u8; HEADER_SIZE], flag: EndianFlag) -> io::Result<Self> {
        if &data[..14] != b"LUCAM-RECORDER" {
            return Err(invalid("invalid SER signature"));
        }
        let u32_at = |index| u32::from_le_bytes(data[index..index + 4].try_into().unwrap());
        let u64_at = |index| u64::from_le_bytes(data[index..index + 8].try_into().unwrap());
        let endian = flag.decode(u32_at(22))?;
        Ok(Self {
            lu_id: u32_at(14),
            color: Color::from_id(u32_at(18))?,
            endian,
            width: u32_at(26),
            height: u32_at(30),
            bit_depth: u32_at(34),
            frames: u32_at(38),
            observer: data[42..82].try_into().unwrap(),
            instrument: data[82..122].try_into().unwrap(),
            telescope: data[122..162].try_into().unwrap(),
            start_local_ticks: u64_at(162),
            start_utc_ticks: u64_at(170),
        })
    }

    fn encode(&self, flag: EndianFlag) -> [u8; HEADER_SIZE] {
        let mut data = [0; HEADER_SIZE];
        data[..14].copy_from_slice(b"LUCAM-RECORDER");
        for (offset, value) in [
            (14, self.lu_id),
            (18, self.color.id()),
            (22, flag.encode(self.endian)),
            (26, self.width),
            (30, self.height),
            (34, self.bit_depth),
            (38, self.frames),
        ] {
            data[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        data[42..82].copy_from_slice(&self.observer);
        data[82..122].copy_from_slice(&self.instrument);
        data[122..162].copy_from_slice(&self.telescope);
        data[162..170].copy_from_slice(&self.start_local_ticks.to_le_bytes());
        data[170..178].copy_from_slice(&self.start_utc_ticks.to_le_bytes());
        data
    }
}

/// Stores metadata and a path. Each read owns a short-lived file handle.
pub struct SerReader {
    path: PathBuf,
    header: Header,
    frame_bytes: u64,
    trailer: Option<u64>,
}

impl SerReader {
    pub fn open(path: impl AsRef<Path>) -> io::Result<Self> {
        Self::open_with_endian_flag(path, EndianFlag::default())
    }

    pub fn open_with_endian_flag(path: impl AsRef<Path>, flag: EndianFlag) -> io::Result<Self> {
        let path = path.as_ref().to_owned();
        let mut file = File::open(&path)?;
        let mut bytes = [0; HEADER_SIZE];
        file.read_exact(&mut bytes)?;
        let header = Header::decode(bytes, flag)?;
        let frame_bytes = header.frame_bytes()?;
        let data_end = frame_bytes
            .checked_mul(u64::from(header.frames))
            .and_then(|n| n.checked_add(HEADER_SIZE as u64))
            .ok_or_else(|| invalid("SER data size overflow"))?;
        let remaining = file
            .metadata()?
            .len()
            .checked_sub(data_end)
            .ok_or_else(|| invalid("truncated SER frame data"))?;
        let trailer = (remaining >= u64::from(header.frames) * 8).then_some(data_end);
        drop(file);
        Ok(Self {
            path,
            header,
            frame_bytes,
            trailer,
        })
    }

    pub fn header(&self) -> &Header {
        &self.header
    }
    pub fn has_timestamps(&self) -> bool {
        self.trailer.is_some()
    }

    /// Raw UTC ticks stored in the trailer. Zero is preserved for unknown times.
    pub fn timestamp(&self, index: u32) -> io::Result<Option<u64>> {
        self.check_frame(index)?;
        let Some(trailer) = self.trailer else {
            return Ok(None);
        };
        let mut file = File::open(&self.path)?;
        file.seek(SeekFrom::Start(trailer + u64::from(index) * 8))?;
        let mut bytes = [0; 8];
        file.read_exact(&mut bytes)?;
        Ok(Some(u64::from_le_bytes(bytes)))
    }

    pub fn timestamp_filetime(&self, index: u32) -> io::Result<Option<u64>> {
        Ok(self.timestamp(index)?.and_then(utc::to_filetime))
    }

    pub fn timestamps(&self) -> io::Result<Option<Vec<u64>>> {
        let Some(trailer) = self.trailer else {
            return Ok(None);
        };
        let mut file = io::BufReader::new(File::open(&self.path)?);
        file.seek(SeekFrom::Start(trailer))?;
        let mut ticks = zeroed(self.header.frames as usize)?;
        let mut bytes = [0; 8];
        for value in &mut ticks {
            file.read_exact(&mut bytes)?;
            *value = u64::from_le_bytes(bytes);
        }
        Ok(Some(ticks))
    }

    /// Read RGB in RGB order, or a single plane for mono and raw Bayer.
    pub fn read_raw_frame(&self, index: u32) -> io::Result<Image> {
        self.check_frame(index)?;
        let h = &self.header;
        let mut image = Image::new(h.width, h.height, h.color.channels())?;
        let mut file = File::open(&self.path)?;
        file.seek(SeekFrom::Start(
            HEADER_SIZE as u64 + u64::from(index) * self.frame_bytes,
        ))?;
        let samples = h.width as usize * h.color.channels().count();
        let depth = if h.bit_depth <= 8 { 1 } else { 2 };
        let mut row = zeroed::<u8>(samples * depth)?;
        let scale = 1. / f32::from(h.sample_max());
        for output in image.pixels_mut().chunks_exact_mut(samples) {
            file.read_exact(&mut row)?;
            for (dst, source) in output.iter_mut().zip(row.chunks_exact(depth)) {
                let sample = if depth == 1 {
                    u16::from(source[0])
                } else {
                    let bytes = [source[0], source[1]];
                    match h.endian {
                        Endian::Little => u16::from_le_bytes(bytes),
                        Endian::Big => u16::from_be_bytes(bytes),
                    }
                };
                *dst = f32::from(sample) * scale;
            }
            if h.color == Color::Bgr {
                for pixel in output.chunks_exact_mut(3) {
                    pixel.swap(0, 2);
                }
            }
        }
        Ok(image)
    }

    pub fn read_frame(&self, index: u32) -> io::Result<Image> {
        let image = self.read_raw_frame(index)?;
        match self.header.color {
            Color::Bayer(pattern) => demosaic(&image, pattern),
            _ => Ok(image),
        }
    }

    fn check_frame(&self, index: u32) -> io::Result<()> {
        if index >= self.header.frames {
            return Err(invalid("SER frame index out of range"));
        }
        Ok(())
    }
}

pub fn write(
    path: impl AsRef<Path>,
    header: &Header,
    frames: &[Image],
    timestamps: Option<&[u64]>,
) -> io::Result<()> {
    write_with_endian_flag(path, header, frames, timestamps, EndianFlag::default())
}

pub fn write_with_endian_flag(
    path: impl AsRef<Path>,
    header: &Header,
    frames: &[Image],
    timestamps: Option<&[u64]>,
    flag: EndianFlag,
) -> io::Result<()> {
    header.frame_bytes()?;
    if frames.len() != header.frames as usize || timestamps.is_some_and(|t| t.len() != frames.len())
    {
        return Err(invalid("SER frame or timestamp count mismatch"));
    }
    if frames.iter().any(|frame| {
        frame.width() != header.width
            || frame.height() != header.height
            || frame.channels() != header.color.channels()
    }) {
        return Err(invalid("SER frame layout mismatch"));
    }
    let mut file = BufWriter::new(OpenOptions::new().write(true).create_new(true).open(path)?);
    file.write_all(&header.encode(flag))?;
    let cap = f32::from(header.sample_max());
    let depth = if header.bit_depth <= 8 { 1 } else { 2 };
    let channels = header.color.channels().count();
    let mut row = zeroed::<u8>(header.width as usize * channels * depth)?;
    for frame in frames {
        for samples in frame
            .pixels()
            .chunks_exact(header.width as usize * channels)
        {
            for (index, out) in row.chunks_exact_mut(depth).enumerate() {
                let mut source = index;
                if header.color == Color::Bgr {
                    source = index / 3 * 3 + 2 - index % 3;
                }
                let sample = (unit(samples[source]) * cap).round() as u16;
                if depth == 1 {
                    out[0] = sample as u8;
                } else {
                    out.copy_from_slice(&match header.endian {
                        Endian::Little => sample.to_le_bytes(),
                        Endian::Big => sample.to_be_bytes(),
                    });
                }
            }
            file.write_all(&row)?;
        }
    }
    if let Some(timestamps) = timestamps {
        for ticks in timestamps {
            file.write_all(&ticks.to_le_bytes())?;
        }
    }
    file.flush()
}

pub fn demosaic(image: &Image, pattern: BayerPattern) -> io::Result<Image> {
    if image.channels() != Channels::Mono {
        return Err(invalid("Bayer mosaic must have one channel"));
    }
    let mut rgb = Image::new(image.width(), image.height(), Channels::Rgb)?;
    let at = |x, y| image.pixel(x, y).map(|p| p[0]);
    for y in 0..image.height() {
        for x in 0..image.width() {
            let present = pattern.channel(x, y);
            let horizontal = pattern.channel(x ^ 1, y);
            let value = at(x, y).unwrap();
            let average = |offsets: &[(i32, i32)], weight: f32| {
                let (mut sum, mut weights) = (0., 0.);
                for &(dx, dy) in offsets {
                    if let Some(sample) = x
                        .checked_add_signed(dx)
                        .zip(y.checked_add_signed(dy))
                        .and_then(|(x, y)| at(x, y))
                    {
                        sum += sample * weight;
                        weights += weight;
                    }
                }
                if weights == 0. { value } else { sum / weights }
            };
            let pixel = rgb.pixel_mut(x, y).unwrap();
            pixel[present] = value;
            if present == 1 {
                pixel[horizontal] = average(&[(-1, 0), (1, 0)], 1.);
                pixel[2 - horizontal] = average(&[(0, -1), (0, 1)], 1.);
            } else {
                pixel[1] = average(&[(0, -1), (-1, 0), (1, 0), (0, 1)], 1.);
                pixel[2 - present] = average(
                    &[(-1, -1), (1, -1), (-1, 1), (1, 1)],
                    std::f32::consts::FRAC_1_SQRT_2,
                );
            }
        }
    }
    Ok(rgb)
}
