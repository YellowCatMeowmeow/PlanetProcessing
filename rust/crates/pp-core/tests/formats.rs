use pp_core::{
    BayerPattern, Channels, Image,
    fits::{self, Bitpix, DateKey},
    raster,
    ser::{self, Color, Endian, SerReader},
    utc,
};
use std::fs::{self, OpenOptions};

fn card(text: &[u8]) -> fits::Card {
    let mut card = [b' '; 80];
    card[..text.len()].copy_from_slice(text);
    card
}

#[test]
fn fits_retains_primary_cards_and_precise_observation_times() {
    let folder = tempfile::tempdir().unwrap();
    let path = folder.path().join("精确 UTC.fits");
    let rewritten = folder.path().join("roundtrip.fits");
    let image = Image::from_pixels(2, 2, Channels::Mono, vec![-0.12, 0.5, 1.22, -0.0]).unwrap();
    let mut header = fits::Header::new(&image, Bitpix::F32).unwrap();
    header.set_text("ROWORDER", "BOTTOM-UP").unwrap();
    header.set_text("BAYERPAT", "BGGR").unwrap();
    header.set_text("OBJECT", "Jupiter / Io's shadow").unwrap();
    header.append_card(card(b"COMMENT First comment")).unwrap();
    header.append_card(card(b"COMMENT Second comment")).unwrap();
    header
        .append_card(card(b"HISTORY  Preserve trailing spaces  "))
        .unwrap();
    header
        .append_card(card(
            b"CUSTOM  = 'UTF-8 paths, ASCII FITS cards' / observer note",
        ))
        .unwrap();
    let t = utc::parse("2026-11-30T23:59:59.1234567Z").unwrap();
    for (n, key) in [DateKey::Obs, DateKey::Beg, DateKey::Avg, DateKey::End]
        .into_iter()
        .enumerate()
    {
        header.set_utc(key, t + n as u64 * 10_000_003).unwrap();
    }
    fits::write(&path, &image, &header).unwrap();
    let actual = fits::read(&path).unwrap();
    assert_eq!(actual.header.cards(), header.cards());
    assert_eq!(actual.header.cards().last().unwrap(), &card(b"END"));
    assert_eq!(actual.header.bayer_pattern(), Some(BayerPattern::Bggr));
    assert_eq!(
        actual.header.value("OBJECT").as_deref(),
        Some("Jupiter / Io's shadow")
    );
    let time = actual.header.observation();
    assert_eq!(time.date_obs, Some(t));
    assert_eq!(time.date_beg, Some(t + 10_000_003));
    assert_eq!(time.date_avg, Some(t + 20_000_006));
    assert_eq!(time.date_end, Some(t + 30_000_009));
    assert_eq!(time.midpoint, time.date_avg);
    assert_eq!(actual.image, image);
    assert_eq!(actual.image.pixels()[3].to_bits(), (-0.0f32).to_bits());
    fits::write(&rewritten, &actual.image, &actual.header).unwrap();
    assert_eq!(fs::read(&path).unwrap(), fs::read(&rewritten).unwrap());
}

#[test]
fn fits_all_bitpix_scaling_and_planar_rgb() {
    let folder = tempfile::tempdir().unwrap();
    let values = vec![0.02, 0.25, 0.375, 0.5, 0.77, 0.95];
    let rgb = Image::from_pixels(1, 2, Channels::Rgb, values).unwrap();
    for bits in [
        Bitpix::U8,
        Bitpix::I16,
        Bitpix::I32,
        Bitpix::F32,
        Bitpix::F64,
    ] {
        let path = folder.path().join(format!("{bits:?}.fits"));
        let mut header = fits::Header::new(&rgb, bits).unwrap();
        if bits == Bitpix::I16 {
            header.set_scaling(32768., 2.).unwrap();
        }
        if bits == Bitpix::I32 {
            header.set_scaling(2147483648., 2.).unwrap();
        }
        if bits == Bitpix::F64 {
            header.set_value("BSCALE", "2.0D+0").unwrap();
        }
        fits::write(&path, &rgb, &header).unwrap();
        let read = fits::read(path).unwrap();
        assert_eq!(
            (
                read.image.width(),
                read.image.height(),
                read.image.channels()
            ),
            (1, 2, Channels::Rgb)
        );
        let tolerance = match bits {
            Bitpix::U8 => 0.5 / 255. + 1e-7,
            Bitpix::I16 => 1. / 65535. + 1e-7,
            _ => 1e-7,
        };
        for (&read, &wanted) in read.image.pixels().iter().zip(rgb.pixels()) {
            assert!(
                (read - wanted).abs() <= tolerance,
                "{bits:?}: {read} vs {wanted}"
            );
        }
    }
}

#[test]
fn fits_uses_exposure_midpoint_and_rejects_non_utc_scale() {
    let frame = Image::new(1, 1, Channels::Mono).unwrap();
    let mut head = fits::Header::new(&frame, Bitpix::F32).unwrap();
    head.set_text("DATE-OBS", "2024-02-29").unwrap();
    head.set_text("TIME-OBS", "23:59:59.1234567").unwrap();
    head.set_value("EXPTIME", "2.0").unwrap();
    assert_eq!(
        head.observation().midpoint,
        utc::parse("2024-03-01T00:00:00.1234567")
    );
    let start = utc::parse("2026-12-01T01:00:00.9876543").unwrap();
    head.set_utc(DateKey::Beg, start).unwrap();
    head.set_utc(DateKey::End, start + 21).unwrap();
    assert_eq!(head.observation().midpoint, Some(start + 10));
    head.set_text("TIMESYS", "TT").unwrap();
    assert_eq!(head.observation().midpoint, None);
}

#[test]
fn ser_rgb_orders_and_both_endians_roundtrip() {
    let folder = tempfile::tempdir().unwrap();
    let rgb =
        Image::from_pixels(2, 1, Channels::Rgb, vec![0., 0.25, 1., 0.75, 0.5, 0.125]).unwrap();
    for color in [Color::Rgb, Color::Bgr] {
        for endian in [Endian::Little, Endian::Big] {
            for bit in [8, 16] {
                let path = folder
                    .path()
                    .join(format!("{color:?}-{endian:?}-{bit}.ser"));
                let mut header = ser::Header::new(2, 1, 1, color, bit);
                header.endian = endian;
                header.lu_id = 42;
                header.observer[..3].copy_from_slice(b"PP1");
                ser::write(&path, &header, std::slice::from_ref(&rgb), None).unwrap();
                let reader = SerReader::open(&path).unwrap();
                assert_eq!(reader.header(), &header);
                assert!(!reader.has_timestamps());
                assert_eq!(reader.timestamp(0).unwrap(), None);
                let current = reader.read_frame(0).unwrap();
                for (&actual, &expected) in current.pixels().iter().zip(rgb.pixels()) {
                    assert!((actual - expected).abs() < 0.51 / ((1u32 << bit) - 1) as f32);
                }
            }
        }
    }
}

#[test]
fn ser_bayer_and_utc_release_windows_file_handle() {
    let folder = tempfile::tempdir().unwrap();
    let t = utc::parse("2026-12-08T01:23:45.1234567Z").unwrap();
    let frames = [
        Image::from_pixels(2, 2, Channels::Mono, vec![1., 0.3, 0.4, 0.1]).unwrap(),
        Image::from_pixels(2, 2, Channels::Mono, vec![0.2; 4]).unwrap(),
    ];
    for pattern in [
        BayerPattern::Rggb,
        BayerPattern::Grbg,
        BayerPattern::Gbrg,
        BayerPattern::Bggr,
    ] {
        let path = folder.path().join(format!("月面-{pattern:?}.ser"));
        let mut header = ser::Header::new(2, 2, 2, Color::Bayer(pattern), 16);
        header.start_utc_ticks = t;
        header.start_local_ticks = t + 8 * 3600 * utc::TICKS_PER_SECOND;
        ser::write(&path, &header, &frames, Some(&[t, t + 3])).unwrap();
        let reader = SerReader::open(&path).unwrap();
        assert_eq!(reader.header(), &header);
        assert_eq!(reader.timestamp(1).unwrap(), Some(t + 3));
        assert_eq!(
            reader.timestamp_filetime(1).unwrap(),
            utc::to_filetime(t + 3)
        );
        assert_eq!(reader.timestamps().unwrap(), Some(vec![t, t + 3]));
        assert!(reader.read_frame(2).is_err());
        let raw = reader.read_raw_frame(0).unwrap();
        let debayered = reader.read_frame(0).unwrap();
        assert_eq!(raw.channels(), Channels::Mono);
        assert_eq!(debayered.channels(), Channels::Rgb);
        let channel = match pattern {
            BayerPattern::Rggb => 0,
            BayerPattern::Grbg | BayerPattern::Gbrg => 1,
            BayerPattern::Bggr => 2,
        };
        assert_eq!(debayered.pixel(0, 0).unwrap()[channel], 1.);
        #[cfg(windows)]
        {
            use std::os::windows::fs::OpenOptionsExt;
            let exclusive = OpenOptions::new()
                .read(true)
                .write(true)
                .share_mode(0)
                .open(&path)
                .unwrap();
            drop(exclusive);
        }
        #[cfg(not(windows))]
        OpenOptions::new()
            .read(true)
            .write(true)
            .open(&path)
            .unwrap();
        fs::rename(&path, folder.path().join(format!("改名-{pattern:?}.ser"))).unwrap();
    }
}

#[test]
fn ser_supports_the_specification_endian_flag_on_request() {
    let folder = tempfile::tempdir().unwrap();
    let path = folder.path().join("v3.ser");
    let header = ser::Header::new(1, 1, 1, Color::Mono, 16);
    let image = Image::from_pixels(1, 1, Channels::Mono, vec![0x1280 as f32 / 65535.]).unwrap();
    let flag = ser::EndianFlag::SpecificationV3;
    ser::write_with_endian_flag(&path, &header, &[image], None, flag).unwrap();
    let bytes = fs::read(&path).unwrap();
    assert_eq!(&bytes[22..26], &1u32.to_le_bytes());
    assert_eq!(&bytes[178..180], &[0x80, 0x12]);
    let reader = SerReader::open_with_endian_flag(&path, flag).unwrap();
    assert_eq!(reader.header().endian, Endian::Little);
    assert!((reader.read_frame(0).unwrap().pixels()[0] - 0x1280 as f32 / 65535.).abs() < 1e-7);
    assert_eq!(SerReader::open(path).unwrap().header().endian, Endian::Big);
}

#[test]
fn tiff_and_png_export_16_bit_and_clamp() {
    let folder = tempfile::tempdir().unwrap();
    let image = Image::from_pixels(3, 1, Channels::Mono, vec![-0.5, 12345. / 65535., 1.7]).unwrap();
    for ext in ["tif", "png"] {
        let path = folder.path().join(format!("linear.{ext}"));
        raster::write(&path, &image, raster::Depth::Sixteen).unwrap();
        let read = raster::read(&path).unwrap();
        assert_eq!(read.channels(), Channels::Mono);
        assert_eq!(read.pixels(), &[0., 12345. / 65535., 1.]);
    }
    let rgb = Image::from_pixels(32, 32, Channels::Rgb, [0.25, 0.5, 1.].repeat(1024)).unwrap();
    for ext in ["bmp", "jpg", "png", "tif"] {
        let path = folder.path().join(format!("rgb.{ext}"));
        raster::write(&path, &rgb, raster::Depth::Eight).unwrap();
        let read = raster::read(&path).unwrap();
        assert_eq!(
            (read.width(), read.height(), read.channels()),
            (32, 32, Channels::Rgb)
        );
        for (&actual, &expected) in read
            .pixel(12, 12)
            .unwrap()
            .iter()
            .zip(rgb.pixel(12, 12).unwrap())
        {
            assert!((expected - actual).abs() < 0.02);
        }
    }
    assert!(raster::write(folder.path().join("bad.jpg"), &rgb, raster::Depth::Sixteen).is_err());
}

#[test]
fn rejects_truncated_container_data() {
    let folder = tempfile::tempdir().unwrap();
    let fits_path = folder.path().join("broken.fits");
    let ser_path = folder.path().join("broken.ser");
    let image = Image::new(10, 5, Channels::Mono).unwrap();
    fits::write(
        &fits_path,
        &image,
        &fits::Header::new(&image, Bitpix::F32).unwrap(),
    )
    .unwrap();
    ser::write(
        &ser_path,
        &ser::Header::new(10, 5, 1, Color::Mono, 16),
        &[image],
        None,
    )
    .unwrap();
    OpenOptions::new()
        .write(true)
        .open(&fits_path)
        .unwrap()
        .set_len(2881)
        .unwrap();
    OpenOptions::new()
        .write(true)
        .open(&ser_path)
        .unwrap()
        .set_len(179)
        .unwrap();
    assert!(fits::read_cards(&fits_path).is_ok());
    assert!(fits::read(fits_path).is_err());
    assert!(SerReader::open(ser_path).is_err());
}
