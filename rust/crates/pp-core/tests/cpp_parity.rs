use pp_core::{BayerPattern, Channels, Image, fits, preview, raster, ser, utc};
use serde_json::Value;
use std::{
    env,
    ffi::OsStr,
    path::{Path, PathBuf},
    process::Command,
};

fn worker() -> Option<PathBuf> {
    if let Some(path) = env::var_os("PP_CPP_WORKER") {
        let path = PathBuf::from(path);
        assert!(
            path.is_file(),
            "PP_CPP_WORKER is missing: {}",
            path.display()
        );
        return Some(path);
    }
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../build/bin/pp_image.exe");
    if path.is_file() {
        Some(path)
    } else {
        eprintln!("C++ parity not run. Set PP_CPP_WORKER or build the existing C++ worker.");
        None
    }
}

fn run(worker: &Path, operation: &str, source: &Path, dest: &Path, flags: &[&str]) -> Vec<u8> {
    let mut command = Command::new(worker);
    command
        .arg(operation)
        .arg(source)
        .arg(dest)
        .args(flags.iter().map(OsStr::new));
    // Also support independently running the tests against the usual local CMake SDK.
    if let Some(qt) = env::var_os("Qt6_ROOT") {
        let path = env::var_os("PATH").unwrap_or_default();
        let paths = std::iter::once(PathBuf::from(qt).join("bin")).chain(env::split_paths(&path));
        command.env("PATH", env::join_paths(paths).unwrap());
    }
    let output = command.output().unwrap();
    assert!(
        output.status.success(),
        "{operation}: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    output.stdout
}

fn compare(label: &str, rust: &Image, cpp: &Image) {
    assert_eq!(
        (rust.width(), rust.height(), rust.channels()),
        (cpp.width(), cpp.height(), cpp.channels()),
        "{label} dimensions"
    );
    let max_error = rust
        .pixels()
        .iter()
        .zip(cpp.pixels())
        .map(|(&a, &b)| (a - b).abs())
        .fold(0f32, f32::max);
    eprintln!(
        "{label}: {}x{}x{}, MaxAbsErr={max_error:e}",
        rust.width(),
        rust.height(),
        rust.channels().count()
    );
    assert!(max_error <= 1e-7, "{label} pixels");
}

fn preview_parity(worker: &Path, source: &Path, dest: &Path, already_decoded: &Image) {
    let response = run(
        worker,
        "preview",
        source,
        dest,
        &["native", "1", "stf_auto", "1"],
    );
    let meta: Value = serde_json::from_slice(&response).unwrap();
    let rust = preview::auto_stf(already_decoded);
    for (key, ours) in [
        ("stf_shadows", rust.shadows),
        ("stf_midtones", rust.midtones),
        ("stf_highlights", rust.highlights),
    ] {
        let cpp = meta[key].as_f64().unwrap();
        assert!(
            (cpp - ours).abs() < 1e-9,
            "{key} via C++={cpp}, Rust={ours}"
        );
    }
    let rgba = image::open(dest).unwrap().into_rgb8().into_raw();
    let preview = preview::preview_pixels(
        already_decoded,
        already_decoded.width(),
        already_decoded.height(),
        rust,
    )
    .unwrap();
    assert_eq!(rgba, preview.pixels, "preview RGB parity");
    eprintln!(
        "Auto-STF and RGB8 preview match C++ at {}x{}: {rust:?}",
        preview.width, preview.height
    );
}

#[test]
fn jupiter_tiff_and_synthetic_fits_match_cpp() {
    let Some(worker) = worker() else {
        return;
    };
    let folder = tempfile::tempdir().unwrap();
    let tiff =
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../examples/木星实拍/木星_170帧.tif");
    let actual = raster::read(&tiff).unwrap();
    let from_cpp = folder.path().join("cpp-jupiter.fits");
    run(&worker, "convert", &tiff, &from_cpp, &[]);
    compare(
        "木星_170帧.tif",
        &actual,
        &fits::read(&from_cpp).unwrap().image,
    );
    preview_parity(
        &worker,
        &tiff,
        &folder.path().join("cpp-jupiter.bmp"),
        &actual,
    );

    let synth = folder.path().join("RGB-float.fits");
    let cpp = folder.path().join("cpp-RGB.fits");
    let image = Image::from_pixels(
        2,
        2,
        Channels::Rgb,
        vec![
            -0.25, 0.1, 1.28, 0.4, 0.15, 0.8, 0.02, 0.3, 0.4, 0.1, 0.4, 0.7,
        ],
    )
    .unwrap();
    let mut header = fits::Header::new(&image, fits::Bitpix::F64).unwrap();
    header.set_scaling(0.12, 2.).unwrap();
    header.set_text("ROWORDER", "BOTTOM-UP").unwrap();
    let ticks = utc::parse("2026-12-08T01:00:31.1234567Z").unwrap();
    header.set_utc(fits::DateKey::Avg, ticks).unwrap();
    fits::write(&synth, &image, &header).unwrap();
    run(&worker, "convert", &synth, &cpp, &[]);
    let cpp = fits::read(cpp).unwrap();
    compare(
        "synthetic FITS",
        &fits::read(&synth).unwrap().image,
        &cpp.image,
    );
    assert_eq!(cpp.header.observation().midpoint, Some(ticks));
    preview_parity(
        &worker,
        &synth,
        &folder.path().join("cpp-synthetic.bmp"),
        &image,
    );
}

#[test]
fn synthetic_ser_matches_cpp_pixels_and_utc() {
    let Some(worker) = worker() else {
        return;
    };
    let folder = tempfile::tempdir().unwrap();
    let ticks = utc::parse("2026-12-08T01:02:03.0123456Z").unwrap();
    for (colour, depths) in [
        (ser::Color::Mono, 8),
        (ser::Color::Bgr, 16),
        (ser::Color::Bayer(BayerPattern::Gbrg), 16),
    ] {
        let path = folder.path().join(format!("原始-{colour:?}.ser"));
        let output = folder.path().join(format!("{colour:?}.fits"));
        let header = ser::Header::new(5, 4, 2, colour, depths);
        let samples: Vec<_> = (0..20 * colour.channels().count())
            .map(|x| ((x * 47 + 3) % 251) as f32 / 255.)
            .collect();
        let image = Image::from_pixels(5, 4, colour.channels(), samples).unwrap();
        ser::write(
            &path,
            &header,
            &[image.clone(), image],
            Some(&[ticks, ticks + 10]),
        )
        .unwrap();
        let reader = ser::SerReader::open(&path).unwrap();
        let rust = reader.read_frame(1).unwrap();
        run(&worker, "extract-frame", &path, &output, &["number", "2"]);
        let cpp = fits::read(output).unwrap();
        compare(&format!("synthetic SER {colour:?}"), &rust, &cpp.image);
        assert_eq!(
            cpp.header.observation().midpoint,
            reader.timestamp(1).unwrap()
        );
    }
}
