use crate::{
    Status, guard,
    sharpen::{PpComputeResult, PpImageBuffers, execute, pixels, value},
};
use pp_compute::{
    post::{
        self, BackgroundMode, BackgroundPlane, BackgroundSample, ChannelShift, ColorReport, Rect,
        SpatialFilter, Stretch,
    },
    sharpen::{Filter, Shape},
};
use pp_core::preview::PreviewStf;
use std::{mem::size_of, ptr, slice};

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpSpatial {
    mode: u32,
    radius: u32,
    use_detail_gain: u32,
    sigma: f32,
    range: f32,
    threshold: f32,
    offset: f32,
    weights: [f32; 25],
    detail_gain: f64,
    saturation: f64,
    gain: f64,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpStretch {
    mode: u32,
    channel: i32,
    black: f64,
    white: f64,
    midtones: f64,
    gamma: f64,
    gain: f64,
    offset: f64,
    blend: f64,
    black_percent: f64,
    white_percent: f64,
    low: f64,
    high: f64,
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_spatial_filter(
    io: *const PpImageBuffers,
    settings: *const PpSpatial,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let p = unsafe { value(settings) }?;
        let spatial = match p.mode {
            0 => SpatialFilter::Kernel {
                weights: p.weights,
                offset: p.offset,
                detail_gain: (p.use_detail_gain != 0).then_some(p.detail_gain),
            },
            1 => SpatialFilter::Gaussian { sigma: p.sigma },
            2 => SpatialFilter::Median {
                radius: p.radius,
                impulse_threshold: None,
            },
            3 => SpatialFilter::Median {
                radius: p.radius,
                impulse_threshold: Some(p.threshold),
            },
            4 => SpatialFilter::Bilateral {
                radius: p.radius,
                sigma_space: p.sigma,
                sigma_range: p.range,
            },
            5 => SpatialFilter::Chroma { sigma: p.sigma },
            6 => SpatialFilter::ColorDenoise {
                sigma: p.sigma,
                saturation: p.saturation,
                gain: p.gain,
            },
            _ => return Err(Status::InvalidArgument),
        };
        unsafe { execute(io, Filter::Spatial(spatial), ptr::null(), actual) }
    })
}

unsafe fn image(io: *const PpImageBuffers) -> Result<(PpImageBuffers, Shape), Status> {
    let io = unsafe { value(io) }?;
    let shape = Shape {
        width: io.width as usize,
        height: io.height as usize,
        channels: io.channels as usize,
    };
    if io.output.is_null()
        || !io.output.is_aligned()
        || shape.width == 0
        || shape.height == 0
        || !matches!(shape.channels, 1 | 3)
        || shape
            .width
            .checked_mul(shape.height)
            .and_then(|v| v.checked_mul(shape.channels))
            != Some(io.sample_count)
    {
        return Err(Status::InvalidArgument);
    }
    Ok((io, shape))
}

unsafe fn input<'a, T>(ptr: *const T, count: usize) -> Result<&'a [T], Status> {
    if ptr.is_null() || !ptr.is_aligned() || count > isize::MAX as usize / size_of::<T>() {
        return Err(Status::InvalidArgument);
    }
    Ok(unsafe { slice::from_raw_parts(ptr, count) })
}

unsafe fn put(io: PpImageBuffers, result: &[f32]) {
    // Result owns its samples. Callers may alias input and output.
    unsafe {
        ptr::copy_nonoverlapping(result.as_ptr(), io.output, result.len());
    }
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_curve(
    io: *const PpImageBuffers,
    knots: *const [f64; 2],
    count: usize,
    smooth: u32,
) -> Status {
    guard(|| {
        let (io, _) = unsafe { image(io) }?;
        let result = post::curve(
            unsafe { pixels(io.input, io.sample_count) }?,
            unsafe { input(knots, count) }?,
            smooth != 0,
        )
        .map_err(|_| Status::InvalidArgument)?;
        unsafe {
            put(io, &result);
        }
        Ok(())
    })
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_stretch(
    io: *const PpImageBuffers,
    settings: *const PpStretch,
) -> Status {
    guard(|| {
        let (io, shape) = unsafe { image(io) }?;
        let p = unsafe { value(settings) }?;
        let stretch = match p.mode {
            0 => Stretch::Midtones(PreviewStf {
                shadows: p.black,
                highlights: p.white,
                midtones: p.midtones,
            }),
            1 => Stretch::Auto {
                blend: p.blend,
                black_percent: p.black_percent,
                white_percent: p.white_percent,
            },
            2 => Stretch::Levels {
                black: p.black,
                white: p.white,
                gamma: p.gamma,
                channel: (p.channel >= 0).then_some(p.channel as usize),
            },
            3 => Stretch::Gamma {
                gamma: p.gamma,
                gain: p.gain,
                offset: p.offset,
            },
            4 => Stretch::Normalize {
                low: p.low,
                high: p.high,
            },
            _ => return Err(Status::InvalidArgument),
        };
        let result = post::stretch(
            shape,
            unsafe { pixels(io.input, io.sample_count) }?,
            stretch,
        )
        .map_err(|_| Status::InvalidArgument)?;
        unsafe {
            put(io, &result);
        }
        Ok(())
    })
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_rgb_shift(
    io: *const PpImageBuffers,
    shifts: *const [ChannelShift; 2],
    cubic: u32,
) -> Status {
    guard(|| {
        let (io, shape) = unsafe { image(io) }?;
        let result = post::rgb_shift(
            shape,
            unsafe { pixels(io.input, io.sample_count) }?,
            unsafe { value(shifts) }?,
            cubic != 0,
        )
        .map_err(|_| Status::InvalidArgument)?;
        unsafe {
            put(io, &result);
        }
        Ok(())
    })
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_color_calibrate(
    io: *const PpImageBuffers,
    white: *const Rect,
    background: *const Rect,
    report: *mut ColorReport,
) -> Status {
    guard(|| {
        let (io, shape) = unsafe { image(io) }?;
        if !report.is_aligned() {
            return Err(Status::InvalidArgument);
        }
        let (result, details) = post::color_calibrate(
            shape,
            unsafe { pixels(io.input, io.sample_count) }?,
            unsafe { value(white) }?,
            unsafe { value(background) }?,
        )
        .map_err(|_| Status::InvalidData)?;
        unsafe {
            put(io, &result);
            if !report.is_null() {
                report.write(details);
            }
        }
        Ok(())
    })
}

/// # Safety
/// Pointers and buffers must satisfy pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_background_plane(
    io: *const PpImageBuffers,
    samples: *const BackgroundSample,
    count: usize,
    mode: u32,
    strength: f64,
    planes: *mut [BackgroundPlane; 3],
    levels: *mut [f64; 3],
) -> Status {
    guard(|| {
        let (io, shape) = unsafe { image(io) }?;
        if !planes.is_aligned()
            || !levels.is_aligned()
            || count > isize::MAX as usize / size_of::<[f64; 3]>()
        {
            return Err(Status::InvalidArgument);
        }
        let mode = match mode {
            0 => BackgroundMode::Center,
            1 => BackgroundMode::Neutral,
            2 => BackgroundMode::Zero,
            _ => return Err(Status::InvalidArgument),
        };
        let (result, report) = post::background_plane(
            shape,
            unsafe { pixels(io.input, io.sample_count) }?,
            unsafe { input(samples, count) }?,
            mode,
            strength,
        )
        .map_err(|e| {
            if e.0 == "no finite pixels in background sample" {
                Status::InvalidData
            } else {
                Status::InvalidArgument
            }
        })?;
        unsafe {
            put(io, &result);
            if !planes.is_null() {
                planes.write(report.planes);
            }
            if !levels.is_null() {
                ptr::copy_nonoverlapping(report.levels.as_ptr(), levels, count);
            }
        }
        Ok(())
    })
}
