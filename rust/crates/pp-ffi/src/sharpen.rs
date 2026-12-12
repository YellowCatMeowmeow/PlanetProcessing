use crate::{Status, guard};
use pp_compute::{
    Backend,
    sharpen::{
        Filter, Limb, Psf, RichardsonLucy, RwvLayer, Shape, SharpenError, Unsharp, Wavelet, Wiener,
    },
};
use std::{ffi::c_void, slice};

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpImageBuffers {
    pub(crate) input: *const f32,
    pub(crate) output: *mut f32,
    pub(crate) sample_count: usize,
    pub(crate) width: u32,
    pub(crate) height: u32,
    pub(crate) channels: u32,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpLimb {
    cx: f64,
    cy: f64,
    rx: f64,
    ry: f64,
    angle_rad: f64,
    inset: f64,
    feather: f64,
}

impl From<PpLimb> for Limb {
    fn from(p: PpLimb) -> Self {
        Self {
            cx: p.cx,
            cy: p.cy,
            rx: p.rx,
            ry: p.ry,
            angle_rad: p.angle_rad,
            inset: p.inset,
            feather: p.feather,
        }
    }
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpSharpenOptions {
    limb: *const PpLimb,
    luminance_limb: *const PpLimb,
    progress: Option<extern "C" fn(u32, u32, *mut c_void) -> i32>,
    user: *mut c_void,
}

#[repr(C)]
pub struct PpComputeResult {
    backend: u32,
    adapter_index: u32,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpWavelet {
    mode: u32,
    linked: u32,
    hf_size: f64,
    hf_gain: f64,
    lf_size: f64,
    lf_gain: f64,
    noise: f64,
    gains: [f64; 6],
    sigma: [f64; 6],
    denoise: [f64; 6],
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpRichardsonLucy {
    sigma: f64,
    blend: f64,
    iterations: u32,
    dark_mask: u32,
    deringing: u32,
    psf_width: u32,
    psf_height: u32,
    psf: *const f32,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpWiener {
    strength: f64,
    psf: f64,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpUnsharp {
    mode: u32,
    sigma: f64,
    amount: f64,
    min_gain: f64,
    max_gain: f64,
    threshold: f64,
    width: f64,
}

pub(crate) unsafe fn value<T: Copy>(ptr: *const T) -> Result<T, Status> {
    if ptr.is_null() || !ptr.is_aligned() {
        return Err(Status::InvalidArgument);
    }
    // SAFETY: The ABI requires a valid initialized struct for this call.
    Ok(unsafe { ptr.read() })
}

unsafe fn optional_limb(ptr: *const PpLimb) -> Result<Option<Limb>, Status> {
    if ptr.is_null() {
        return Ok(None);
    }
    // SAFETY: Non-null limb pointers must meet the same contract as required pointers.
    Ok(Some(unsafe { value(ptr) }?.into()))
}

pub(crate) unsafe fn pixels<'a>(ptr: *const f32, count: usize) -> Result<&'a [f32], Status> {
    if ptr.is_null() || !ptr.is_aligned() || count > isize::MAX as usize / 4 {
        return Err(Status::InvalidArgument);
    }
    // SAFETY: The caller supplies readable storage for this many samples.
    Ok(unsafe { slice::from_raw_parts(ptr, count) })
}

pub(crate) unsafe fn execute(
    io: *const PpImageBuffers,
    filter: Filter<'_>,
    options: *const PpSharpenOptions,
    actual: *mut PpComputeResult,
) -> Result<(), Status> {
    // SAFETY: A caller supplies valid pointers and their stated sample counts.
    let io = unsafe { value(io) }?;
    let shape = Shape {
        width: io.width as usize,
        height: io.height as usize,
        channels: io.channels as usize,
    };
    if io.output.is_null()
        || !io.output.is_aligned()
        || !actual.is_aligned()
        || shape
            .width
            .checked_mul(shape.height)
            .and_then(|x| x.checked_mul(shape.channels))
            != Some(io.sample_count)
    {
        return Err(Status::InvalidArgument);
    }
    let (limb, luminance_limb, callback) = if options.is_null() {
        (None, None, None)
    } else {
        let o = unsafe { value(options) }?;
        let callback = o
            .progress
            .map(move |call| move |done, total| call(done, total, o.user) != 0);
        (
            unsafe { optional_limb(o.limb) }?,
            unsafe { optional_limb(o.luminance_limb) }?,
            callback,
        )
    };
    let mut callback = callback;
    let res = crate::compute()
        .sharpen(
            shape,
            unsafe { pixels(io.input, io.sample_count) }?,
            filter,
            limb,
            luminance_limb,
            callback
                .as_mut()
                .map(|call| call as &mut pp_compute::sharpen::Progress<'_>),
        )
        .map_err(|e| match e {
            SharpenError::InvalidInput(_) => Status::InvalidArgument,
            SharpenError::Cancelled => Status::Cancelled,
        })?;
    let backend = compute_result(res.backend);
    // SAFETY: No slice of the caller's buffer is used after compute returns.
    // The copy is from separately owned Rust storage, so in-place use is safe.
    unsafe {
        std::ptr::copy_nonoverlapping(res.pixels.as_ptr(), io.output, io.sample_count);
        if !actual.is_null() {
            actual.write(backend);
        }
    }
    Ok(())
}

/// # Safety
/// All required pointers and pixel buffers must conform to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_wavelet(
    io: *const PpImageBuffers,
    params: *const PpWavelet,
    options: *const PpSharpenOptions,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let p = unsafe { value(params) }?;
        let filter = match p.mode {
            0 => Wavelet::Bands {
                hf_size: p.hf_size,
                hf_gain: p.hf_gain,
                lf_size: p.lf_size,
                lf_gain: p.lf_gain,
                noise: p.noise,
            },
            1 => Wavelet::Layers {
                gains: p.gains,
                noise: p.noise,
            },
            2 => Wavelet::Rwv {
                layers: std::array::from_fn(|i| RwvLayer {
                    sigma: p.sigma[i],
                    gain: p.gains[i],
                    denoise: p.denoise[i],
                }),
                linked: p.linked != 0,
            },
            _ => return Err(Status::InvalidArgument),
        };
        unsafe { execute(io, Filter::Wavelet(filter), options, actual) }
    })
}

/// # Safety
/// All required pointers and pixel buffers must conform to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_richardson_lucy(
    io: *const PpImageBuffers,
    params: *const PpRichardsonLucy,
    options: *const PpSharpenOptions,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let p = unsafe { value(params) }?;
        let psf = if p.psf.is_null() {
            None
        } else {
            let (width, height) = (p.psf_width as usize, p.psf_height as usize);
            if !(1..=129).contains(&width) || !(1..=129).contains(&height) {
                return Err(Status::InvalidArgument);
            }
            Some(Psf {
                width,
                height,
                values: unsafe { pixels(p.psf, width * height) }?,
            })
        };
        let filter = RichardsonLucy {
            sigma: p.sigma,
            iterations: p.iterations,
            blend: p.blend,
            psf,
            dark_mask: p.dark_mask != 0,
            deringing: p.deringing != 0,
        };
        unsafe { execute(io, Filter::RichardsonLucy(filter), options, actual) }
    })
}

/// # Safety
/// All required pointers and pixel buffers must conform to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_wiener(
    io: *const PpImageBuffers,
    params: *const PpWiener,
    options: *const PpSharpenOptions,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let p = unsafe { value(params) }?;
        unsafe {
            execute(
                io,
                Filter::Wiener(Wiener {
                    strength: p.strength,
                    psf: p.psf,
                }),
                options,
                actual,
            )
        }
    })
}

/// # Safety
/// All required pointers and pixel buffers must conform to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_unsharp(
    io: *const PpImageBuffers,
    params: *const PpUnsharp,
    options: *const PpSharpenOptions,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let p = unsafe { value(params) }?;
        let filter = match p.mode {
            0 => Unsharp::Classic { amount: p.amount },
            1 => Unsharp::Fixed {
                sigma: p.sigma,
                amount: p.amount,
            },
            2 => Unsharp::Adaptive {
                sigma: p.sigma,
                min: p.min_gain,
                max: p.max_gain,
                threshold: p.threshold,
                width: p.width,
            },
            _ => return Err(Status::InvalidArgument),
        };
        unsafe { execute(io, Filter::Unsharp(filter), options, actual) }
    })
}

/// # Safety
/// All required pointers and pixel buffers must conform to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_protect_limb(
    io: *const PpImageBuffers,
    enhanced: *const f32,
    limb: *const PpLimb,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let count = unsafe { value(io) }?.sample_count;
        let filter = Filter::Protect {
            enhanced: unsafe { pixels(enhanced, count) }?,
            limb: unsafe { value(limb) }?.into(),
        };
        unsafe { execute(io, filter, std::ptr::null(), actual) }
    })
}

/// # Safety
/// Both source planes must contain sample_count floats. The output must not overlap either source.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_blend_adjustment(
    io: *const PpImageBuffers,
    enhanced: *const f32,
    disk: *const PpLimb,
    mode: u32,
    opacity: f32,
    invert: u32,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let count = unsafe { value(io) }?.sample_count;
        let filter = Filter::Blend {
            enhanced: unsafe { pixels(enhanced, count) }?,
            disk: if disk.is_null() {
                None
            } else {
                Some(unsafe { value(disk) }?.into())
            },
            mode,
            opacity,
            invert: invert != 0,
        };
        unsafe { execute(io, filter, std::ptr::null(), actual) }
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    #[test]
    fn in_place_and_cancelled_writes() {
        let mut image = [0.25; 9];
        let buffer = image.as_mut_ptr();
        let io = PpImageBuffers {
            input: buffer,
            output: buffer,
            sample_count: image.len(),
            width: 3,
            height: 3,
            channels: 1,
        };
        let disk = PpLimb {
            cx: 1.,
            cy: 1.,
            rx: 0.9,
            ry: 0.9,
            angle_rad: 0.,
            inset: 0.,
            feather: 0.25,
        };
        let enhanced = [0.75; 9];
        let mut actual = PpComputeResult {
            backend: 0,
            adapter_index: 0,
        };
        // SAFETY: These are valid, local ABI objects and their complete buffers.
        let status = unsafe { pp_protect_limb(&io, enhanced.as_ptr(), &disk, &mut actual) };
        assert_eq!(status as i32, Status::Ok as i32);
        assert!(matches!(actual.backend, 1 | 2));
        assert_eq!(image[4], 0.75);
        assert_eq!(image[1], 0.25);

        let stop = PpSharpenOptions {
            limb: ptr::null(),
            luminance_limb: ptr::null(),
            progress: Some(cancel),
            user: ptr::null_mut(),
        };
        extern "C" fn cancel(_: u32, _: u32, _: *mut c_void) -> i32 {
            0
        }
        let params = PpRichardsonLucy {
            sigma: 2.,
            blend: 0.65,
            iterations: 2,
            dark_mask: 1,
            deringing: 0,
            psf_width: 0,
            psf_height: 0,
            psf: ptr::null(),
        };
        let before = image;
        actual.backend = 42;
        // SAFETY: The callback and buffers remain alive and the callback never unwinds.
        let status = unsafe { pp_richardson_lucy(&io, &params, &stop, &mut actual) };
        assert_eq!(status as i32, Status::Cancelled as i32);
        assert_eq!(actual.backend, 42);
        assert_eq!(image, before);
    }
}

pub(crate) fn compute_result(backend: Backend) -> PpComputeResult {
    match backend {
        Backend::Cpu => PpComputeResult {
            backend: 1,
            adapter_index: u32::MAX,
        },
        Backend::Gpu(i) => PpComputeResult {
            backend: 2,
            adapter_index: i as u32,
        },
    }
}
