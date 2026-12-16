//! PlanetProcessing C ABI. All caller-owned outputs are written only on success.
#![deny(unsafe_op_in_unsafe_fn)]

pub mod derotate;
pub mod post;
pub mod sharpen;

use pp_compute::{ComputePolicy, adapters};
use pp_core::ser::{Endian, SerReader};
use std::{
    ffi::{CStr, c_char},
    io,
    panic::{AssertUnwindSafe, catch_unwind},
    path::Path,
};

#[derive(Clone, Copy)]
#[repr(i32)]
pub enum Status {
    Ok = 0,
    InvalidArgument = 1,
    Io = 2,
    InvalidData = 3,
    NotFound = 4,
    NoTimestamp = 5,
    Internal = 6,
    Cancelled = 7,
    GpuError = 8,
}

fn compute() -> &'static pp_compute::Compute {
    static COMPUTE: std::sync::OnceLock<pp_compute::Compute> = std::sync::OnceLock::new();
    COMPUTE.get_or_init(pp_compute::Compute::from_env)
}

#[repr(C)]
pub struct PpGpuAdapter {
    pub vendor_id: u32,
    pub device_id: u32,
    pub name: [c_char; 128],
    pub backend: [c_char; 16],
    pub device_type: [c_char; 24],
    pub driver: [c_char; 128],
    pub driver_info: [c_char; 128],
}

#[repr(C)]
pub struct PpSerInfo {
    pub frame_count: u32,
    pub width: u32,
    pub height: u32,
    pub channels: u32,
    pub bit_depth: u32,
    pub color_id: u32,
    pub big_endian_pixels: u32,
    pub has_frame_utc: u32,
    pub start_local_ticks: u64,
    pub start_utc_ticks: u64,
    pub first_frame_utc_ticks: u64,
    pub last_frame_utc_ticks: u64,
}

fn status(result: Result<(), Status>) -> Status {
    result.err().unwrap_or(Status::Ok)
}

fn guard(operation: impl FnOnce() -> Result<(), Status>) -> Status {
    // FFI calls publish results only on success. A panicking call must not
    // unwind into the caller or leave a result marked as valid.
    catch_unwind(AssertUnwindSafe(operation))
        .map(status)
        .unwrap_or(Status::Internal)
}

fn from_io(error: io::Error) -> Status {
    match error.kind() {
        io::ErrorKind::InvalidData | io::ErrorKind::UnexpectedEof => Status::InvalidData,
        io::ErrorKind::NotFound => Status::NotFound,
        _ => Status::Io,
    }
}

fn fixed<const N: usize>(source: &str) -> [c_char; N] {
    let mut output = [0; N];
    let before_nul = source.split('\0').next().unwrap_or_default();
    let mut count = before_nul.len().min(N - 1);
    while !before_nul.is_char_boundary(count) {
        count -= 1;
    }
    for (dst, &src) in output.iter_mut().zip(&before_nul.as_bytes()[..count]) {
        *dst = src as c_char;
    }
    output
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_ffi_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr().cast()
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_compute_profile_current() -> u32 {
    u32::from(catch_unwind(pp_compute::performance::is_current).unwrap_or(false))
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_compute_launch_probe(kind: u32) -> Status {
    guard(|| pp_compute::performance::launch_probe(kind).then_some(()).ok_or(Status::GpuError))
}

#[repr(C)]
pub struct PpLaunchTimes {
    pub ms: [f64; 5],
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_calibrate_compute(force: u32, launch: PpLaunchTimes) -> Status {
    guard(|| {
        if launch.ms.iter().any(|v| !v.is_finite() || *v < 0.) {
            return Err(Status::InvalidArgument);
        }
        pp_compute::performance::calibrate(force != 0, launch.ms).map_err(|_| Status::Io)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_set_sequence_length(count: usize) {
    pp_compute::performance::set_frames(count);
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_compute_policy_from_env() -> u32 {
    match ComputePolicy::from_env() {
        ComputePolicy::Auto => 0,
        ComputePolicy::Cpu => 1,
        ComputePolicy::Gpu(_) => 2,
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn pp_gpu_adapter_count() -> usize {
    catch_unwind(|| adapters().len()).unwrap_or(0)
}

/// # Safety
/// Non-null output must point to writable, aligned PpGpuAdapter storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_gpu_adapter_info(index: usize, output: *mut PpGpuAdapter) -> Status {
    guard(|| {
        if output.is_null() || !output.is_aligned() {
            return Err(Status::InvalidArgument);
        }
        let adapter = adapters().get(index).ok_or(Status::NotFound)?;
        let value = PpGpuAdapter {
            vendor_id: adapter.vendor_id,
            device_id: adapter.device_id,
            name: fixed(&adapter.name),
            backend: fixed(&adapter.backend),
            device_type: fixed(&adapter.device_type),
            driver: fixed(&adapter.driver),
            driver_info: fixed(&adapter.driver_info),
        };
        // SAFETY: The caller owns the storage as required by the ABI contract.
        unsafe {
            output.write(value);
        }
        Ok(())
    })
}

unsafe fn ser_open(path: *const c_char) -> Result<SerReader, Status> {
    if path.is_null() {
        return Err(Status::InvalidArgument);
    }
    // SAFETY: The public ABI requires a valid NUL-terminated path.
    let path = unsafe { CStr::from_ptr(path) }
        .to_str()
        .map_err(|_| Status::InvalidArgument)?;
    if path.is_empty() {
        return Err(Status::InvalidArgument);
    }
    SerReader::open(Path::new(path)).map_err(from_io)
}

/// # Safety
/// path is a NUL-terminated UTF-8 string. Non-null output must point to writable,
/// aligned PpSerInfo storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_ser_info(path: *const c_char, output: *mut PpSerInfo) -> Status {
    guard(|| {
        if output.is_null() || !output.is_aligned() {
            return Err(Status::InvalidArgument);
        }
        // SAFETY: The caller provides a valid C string for this call.
        let reader = unsafe { ser_open(path) }?;
        let h = reader.header();
        let read = |index| {
            reader
                .timestamp(index)
                .map(|t| t.unwrap_or(0))
                .map_err(from_io)
        };
        let value = PpSerInfo {
            frame_count: h.frames,
            width: h.width,
            height: h.height,
            channels: h.color.channels().count() as u32,
            bit_depth: h.bit_depth,
            color_id: h.color.id(),
            big_endian_pixels: u32::from(h.endian == Endian::Big),
            has_frame_utc: u32::from(reader.has_timestamps()),
            start_local_ticks: h.start_local_ticks,
            start_utc_ticks: h.start_utc_ticks,
            first_frame_utc_ticks: read(0)?,
            last_frame_utc_ticks: read(h.frames - 1)?,
        };
        // SAFETY: The caller owns the storage as required by the ABI contract.
        unsafe {
            output.write(value);
        }
        Ok(())
    })
}

/// # Safety
/// path is a NUL-terminated UTF-8 string. Non-null output must point to writable,
/// aligned uint64_t storage.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_ser_frame_utc(
    path: *const c_char,
    index: u32,
    output: *mut u64,
) -> Status {
    guard(|| {
        if output.is_null() || !output.is_aligned() {
            return Err(Status::InvalidArgument);
        }
        // SAFETY: The caller provides a valid C string for this call.
        let reader = unsafe { ser_open(path) }?;
        if index >= reader.header().frames {
            return Err(Status::InvalidArgument);
        }
        let ticks = reader
            .timestamp(index)
            .map_err(from_io)?
            .filter(|&t| t > 0)
            .ok_or(Status::NoTimestamp)?;
        // SAFETY: The caller owns the storage as required by the ABI contract.
        unsafe {
            output.write(ticks);
        }
        Ok(())
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use pp_core::{Channels, Image, ser};
    use std::{ffi::CString, mem::MaybeUninit, ptr};

    #[test]
    fn abi_reports_ser_info_and_validates_arguments() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("月面.ser");
        let image = Image::new(8, 6, Channels::Mono).unwrap();
        let header = ser::Header::new(8, 6, 1, ser::Color::Mono, 16);
        ser::write(&path, &header, &[image], Some(&[638950000000000001])).unwrap();
        let path = CString::new(path.to_str().unwrap()).unwrap();
        let mut info = MaybeUninit::<PpSerInfo>::uninit();
        let mut ticks = 0;
        // SAFETY: The test owns both the terminated UTF-8 path and the output storage.
        unsafe {
            assert_eq!(pp_ser_info(path.as_ptr(), info.as_mut_ptr()) as i32, 0);
            let info = info.assume_init();
            assert_eq!(
                (
                    info.width,
                    info.height,
                    info.frame_count,
                    info.has_frame_utc
                ),
                (8, 6, 1, 1)
            );
            assert_eq!(pp_ser_frame_utc(path.as_ptr(), 0, &mut ticks) as i32, 0);
            assert_eq!(ticks, info.first_frame_utc_ticks);
            assert_eq!(
                pp_ser_frame_utc(path.as_ptr(), 1, &mut ticks) as i32,
                Status::InvalidArgument as i32
            );
            assert_eq!(
                pp_ser_info(ptr::null(), ptr::null_mut()) as i32,
                Status::InvalidArgument as i32
            );
        }
        assert!(!pp_ffi_version().is_null());
    }
}
