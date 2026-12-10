use crate::{BayerPattern, Channels, Image, invalid, sample_count, utc, zeroed};
use std::fs::{File, OpenOptions};
use std::io::{self, BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::Path;

const BLOCK: usize = 2880;
const MAX_CARDS: usize = 100_000;
pub type Card = [u8; 80];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(i32)]
pub enum Bitpix {
    U8 = 8,
    I16 = 16,
    I32 = 32,
    F32 = -32,
    F64 = -64,
}

impl Bitpix {
    fn bytes(self) -> usize {
        (self as i32).unsigned_abs() as usize / 8
    }
    fn normalization(self, zero: f64) -> f64 {
        match self {
            Self::U8 => 255.,
            Self::I16 if zero == 32768. => 65535.,
            Self::I16 => 32767.,
            Self::I32 if zero == 2147483648. => 4294967295.,
            Self::I32 => 2147483647.,
            Self::F32 | Self::F64 => 1.,
        }
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Header {
    cards: Vec<Card>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum DateKey {
    Obs,
    Beg,
    End,
    Avg,
}

impl DateKey {
    fn name(self) -> &'static str {
        match self {
            Self::Obs => "DATE-OBS",
            Self::Beg => "DATE-BEG",
            Self::End => "DATE-END",
            Self::Avg => "DATE-AVG",
        }
    }
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub struct Observation {
    pub date_obs: Option<u64>,
    pub date_beg: Option<u64>,
    pub date_end: Option<u64>,
    pub date_avg: Option<u64>,
    pub midpoint: Option<u64>,
}

#[derive(Clone, Debug)]
pub struct FitsImage {
    pub header: Header,
    pub image: Image,
}

struct Layout {
    bits: Bitpix,
    dimensions: [u32; 2],
    channels: Channels,
    scale: f64,
    zero: f64,
    top_down: bool,
    sample_count: usize,
}

fn key(card: &Card) -> &str {
    std::str::from_utf8(&card[..8]).unwrap_or("").trim_end()
}

fn card(text: &str) -> io::Result<Card> {
    if text.len() > 80 || !text.bytes().all(|b| (32..=126).contains(&b)) {
        return Err(invalid("FITS card must fit in 80 printable ASCII bytes"));
    }
    let mut filled = [b' '; 80];
    filled[..text.len()].copy_from_slice(text.as_bytes());
    Ok(filled)
}

fn block_size(size: usize) -> usize {
    size.div_ceil(BLOCK) * BLOCK
}

impl Header {
    pub fn new(image: &Image, bits: Bitpix) -> io::Result<Self> {
        let rgb = image.channels() == Channels::Rgb;
        let mut header = Self {
            cards: vec![card("SIMPLE  =                    T")?, card("END")?],
        };
        for (key, value) in [
            ("BITPIX", bits as i64),
            ("NAXIS", if rgb { 3 } else { 2 }),
            ("NAXIS1", i64::from(image.width())),
            ("NAXIS2", i64::from(image.height())),
        ] {
            header.set_value(key, &format!("{value:>20}"))?;
        }
        if rgb {
            header.set_value("NAXIS3", "                   3")?;
        }
        header.set_text("ROWORDER", "TOP-DOWN")?;
        Ok(header)
    }

    /// Exact, ordered 80-byte primary cards through END. Repeated and unknown cards are preserved.
    pub fn cards(&self) -> &[Card] {
        &self.cards
    }

    /// Append a raw metadata card before END, preserving all 80 bytes.
    pub fn append_card(&mut self, raw: Card) -> io::Result<()> {
        if key(&raw) == "END" || self.cards.len() >= MAX_CARDS {
            return Err(invalid("cannot append END or exceed the FITS card limit"));
        }
        self.cards.insert(self.cards.len() - 1, raw);
        Ok(())
    }

    pub fn set_value(&mut self, keyword: &str, value: &str) -> io::Result<()> {
        if keyword.is_empty()
            || keyword.len() > 8
            || keyword == "END"
            || !keyword
                .bytes()
                .all(|b| b.is_ascii_uppercase() || b.is_ascii_digit() || matches!(b, b'-' | b'_'))
        {
            return Err(invalid("invalid FITS keyword"));
        }
        let updated = card(&format!("{keyword:<8}= {value}"))?;
        if let Some(target) = self
            .cards
            .iter_mut()
            .rev()
            .find(|entry| key(entry) == keyword)
        {
            *target = updated;
            return Ok(());
        }
        self.append_card(updated)
    }

    pub fn set_text(&mut self, keyword: &str, value: &str) -> io::Result<()> {
        self.set_value(keyword, &format!("'{}'", value.replace('\'', "''")))
    }

    pub fn set_scaling(&mut self, zero: f64, scale: f64) -> io::Result<()> {
        if !zero.is_finite() || !scale.is_finite() || scale == 0. {
            return Err(invalid("invalid FITS scaling"));
        }
        self.set_value("BZERO", &format!("{zero:>20e}"))?;
        self.set_value("BSCALE", &format!("{scale:>20e}"))
    }

    pub fn set_utc(&mut self, date: DateKey, ticks: u64) -> io::Result<()> {
        let text =
            utc::format(ticks).ok_or_else(|| invalid("FITS UTC outside the supported range"))?;
        self.set_text("TIMESYS", "UTC")?;
        self.set_text(date.name(), &text)
    }

    pub fn bayer_pattern(&self) -> Option<BayerPattern> {
        if self.integer("NAXIS3", 1).ok()? != 1 {
            return None;
        }
        BayerPattern::parse(&self.value("BAYERPAT")?.to_ascii_uppercase())
    }

    pub fn observation(&self) -> Observation {
        if self
            .value("TIMESYS")
            .is_some_and(|s| !s.is_empty() && s != "UTC")
        {
            return Observation::default();
        }
        let time = |key: DateKey| self.value(key.name()).and_then(|value| utc::parse(&value));
        let date_obs = self.value(DateKey::Obs.name()).and_then(|mut value| {
            if value.len() == 10 {
                value.push('T');
                value.push_str(&self.value("TIME-OBS")?);
            }
            utc::parse(&value)
        });
        let (date_beg, date_end, date_avg) =
            (time(DateKey::Beg), time(DateKey::End), time(DateKey::Avg));
        let midpoint = date_avg.or_else(|| {
            let begin = date_beg.or(date_obs)?;
            if let Some(end) = date_end.filter(|&end| end >= begin) {
                return Some(begin + (end - begin) / 2);
            }
            if let Ok(exposure) = self.real("EXPTIME", -1.) {
                let delta = (exposure * (utc::TICKS_PER_SECOND as f64 * 0.5)).round();
                if exposure >= 0. && delta as u64 <= utc::MAX_TICKS - begin {
                    return Some(begin + delta as u64);
                }
            }
            Some(begin)
        });
        Observation {
            date_obs,
            date_beg,
            date_end,
            date_avg,
            midpoint,
        }
    }

    pub fn value(&self, keyword: &str) -> Option<String> {
        let raw = self
            .cards
            .iter()
            .rev()
            .find(|entry| key(entry) == keyword && entry[8] == b'=')?;
        let content = std::str::from_utf8(&raw[10..]).ok()?.trim();
        let Some(quoted) = content.strip_prefix('\'') else {
            return Some(content.split('/').next()?.trim_end().to_owned());
        };
        let mut result = String::new();
        let mut chars = quoted.chars().peekable();
        while let Some(c) = chars.next() {
            if c == '\'' && chars.next_if_eq(&'\'').is_none() {
                return Some(result.trim_end().to_owned());
            }
            result.push(c);
        }
        None
    }

    fn integer(&self, keyword: &str, fallback: i64) -> io::Result<i64> {
        self.value(keyword).map_or(Ok(fallback), |s| {
            s.parse()
                .map_err(|_| invalid(format!("invalid FITS {keyword}")))
        })
    }

    fn real(&self, keyword: &str, fallback: f64) -> io::Result<f64> {
        self.value(keyword).map_or(Ok(fallback), |s| {
            s.replace(['D', 'd'], "E")
                .parse()
                .ok()
                .filter(|x: &f64| x.is_finite())
                .ok_or_else(|| invalid(format!("invalid FITS {keyword}")))
        })
    }

    fn layout(&self) -> io::Result<Layout> {
        let bits = match self.integer("BITPIX", 0)? {
            8 => Bitpix::U8,
            16 => Bitpix::I16,
            32 => Bitpix::I32,
            -32 => Bitpix::F32,
            -64 => Bitpix::F64,
            _ => return Err(invalid("unsupported FITS BITPIX")),
        };
        let axes = self.integer("NAXIS", 0)?;
        let channels = match (axes, self.integer("NAXIS3", 0)?) {
            (2, _) | (3, 1) => Channels::Mono,
            (3, 3) => Channels::Rgb,
            _ => {
                return Err(invalid(
                    "FITS primary image must have one or three channels",
                ));
            }
        };
        let dimensions = ["NAXIS1", "NAXIS2"].map(|name| {
            u32::try_from(self.integer(name, 0)?).map_err(|_| invalid("invalid FITS dimensions"))
        });
        let [width, height] = dimensions;
        let (width, height) = (width?, height?);
        Ok(Layout {
            bits,
            dimensions: [width, height],
            channels,
            scale: self.real("BSCALE", 1.)?,
            zero: self.real("BZERO", 0.)?,
            top_down: self
                .value("ROWORDER")
                .is_some_and(|s| s.eq_ignore_ascii_case("TOP-DOWN")),
            sample_count: sample_count(width, height, channels)?,
        })
    }
}

fn read_header(reader: &mut impl Read) -> io::Result<Header> {
    let mut cards = Vec::new();
    for _ in 0..MAX_CARDS {
        let mut next = [0; 80];
        reader.read_exact(&mut next)?;
        let ended = key(&next) == "END";
        cards.push(next);
        if ended {
            let header = Header { cards };
            if header.value("SIMPLE").as_deref() == Some("T") {
                return Ok(header);
            }
            break;
        }
    }
    Err(invalid("FITS primary image header is missing or invalid"))
}

pub fn read_cards(path: impl AsRef<Path>) -> io::Result<Header> {
    read_header(&mut BufReader::new(File::open(path)?))
}

pub fn read(path: impl AsRef<Path>) -> io::Result<FitsImage> {
    let file = File::open(path)?;
    let length = file.metadata()?.len();
    let mut reader = BufReader::new(file);
    let header = read_header(&mut reader)?;
    let layout = header.layout()?;
    let offset = block_size(header.cards.len() * 80) as u64;
    let depth = layout.bits.bytes();
    if length < offset + layout.sample_count as u64 * depth as u64 {
        return Err(invalid("truncated FITS pixel data"));
    }
    reader.seek(SeekFrom::Start(offset))?;
    let [width, height] = layout.dimensions;
    let mut image = Image::new(width, height, layout.channels)?;
    let mut row = zeroed::<u8>(width as usize * depth)?;
    let normalization = layout.bits.normalization(layout.zero);
    for channel in 0..layout.channels.count() {
        for y in 0..height {
            reader.read_exact(&mut row)?;
            let dst_y = if layout.top_down { y } else { height - 1 - y };
            let count = layout.channels.count();
            let start = dst_y as usize * width as usize * count;
            let target = &mut image.pixels_mut()[start..start + width as usize * count];
            for (pixel, sample) in target.chunks_exact_mut(count).zip(row.chunks_exact(depth)) {
                let raw = match layout.bits {
                    Bitpix::U8 => f64::from(sample[0]),
                    Bitpix::I16 => f64::from(i16::from_be_bytes(sample.try_into().unwrap())),
                    Bitpix::I32 => f64::from(i32::from_be_bytes(sample.try_into().unwrap())),
                    Bitpix::F32 => f64::from(f32::from_be_bytes(sample.try_into().unwrap())),
                    Bitpix::F64 => f64::from_be_bytes(sample.try_into().unwrap()),
                };
                let value = if layout.bits == Bitpix::F32 && layout.scale == 1. && layout.zero == 0.
                {
                    raw as f32
                } else {
                    ((raw * layout.scale + layout.zero) / normalization) as f32
                };
                if !value.is_finite() {
                    return Err(invalid("nonfinite FITS pixel"));
                }
                pixel[channel] = value;
            }
        }
    }
    Ok(FitsImage { header, image })
}

pub fn write(path: impl AsRef<Path>, image: &Image, header: &Header) -> io::Result<()> {
    let layout = header.layout()?;
    if layout.dimensions != [image.width(), image.height()]
        || layout.channels != image.channels()
        || layout.scale == 0.
    {
        return Err(invalid("FITS image and header layout do not match"));
    }
    let raw = |value: f32| {
        (f64::from(value) * layout.bits.normalization(layout.zero) - layout.zero) / layout.scale
    };
    let representable = |value: f64| {
        value.is_finite()
            && match layout.bits {
                Bitpix::U8 => (0. ..=255.).contains(&value.round()),
                Bitpix::I16 => (f64::from(i16::MIN)..=f64::from(i16::MAX)).contains(&value.round()),
                Bitpix::I32 => (f64::from(i32::MIN)..=f64::from(i32::MAX)).contains(&value.round()),
                Bitpix::F32 => (value as f32).is_finite(),
                Bitpix::F64 => true,
            }
    };
    if image
        .pixels()
        .iter()
        .any(|&value| !representable(raw(value)))
    {
        return Err(invalid(
            "FITS pixel cannot be represented by the selected BITPIX and scaling",
        ));
    }
    let mut writer = BufWriter::new(OpenOptions::new().write(true).create_new(true).open(path)?);
    for card in &header.cards {
        writer.write_all(card)?;
    }
    let header_size = header.cards.len() * 80;
    writer.write_all(&[b' '; BLOCK][..block_size(header_size) - header_size])?;
    let depth = layout.bits.bytes();
    let [width, height] = layout.dimensions;
    let channels = layout.channels.count();
    let mut row = zeroed::<u8>(width as usize * depth)?;
    for channel in 0..channels {
        for y in 0..height {
            let input_y = if layout.top_down { y } else { height - 1 - y };
            let offset = input_y as usize * width as usize * channels;
            let input = &image.pixels()[offset..offset + width as usize * channels];
            for (bytes, pixel) in row
                .chunks_exact_mut(depth)
                .zip(input.chunks_exact(channels))
            {
                let value = raw(pixel[channel]);
                match layout.bits {
                    Bitpix::U8 => bytes[0] = value.round() as u8,
                    Bitpix::I16 => bytes.copy_from_slice(&(value.round() as i16).to_be_bytes()),
                    Bitpix::I32 => bytes.copy_from_slice(&(value.round() as i32).to_be_bytes()),
                    Bitpix::F32 if layout.scale == 1. && layout.zero == 0. => {
                        bytes.copy_from_slice(&pixel[channel].to_be_bytes())
                    }
                    Bitpix::F32 => bytes.copy_from_slice(&(value as f32).to_be_bytes()),
                    Bitpix::F64 => bytes.copy_from_slice(&value.to_be_bytes()),
                }
            }
            writer.write_all(&row)?;
        }
    }
    let size = layout.sample_count * depth;
    writer.write_all(&[0; BLOCK][..block_size(size) - size])?;
    writer.flush()
}
