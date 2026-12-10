use crate::{
    Status, compute, guard,
    sharpen::{PpComputeResult, compute_result, pixels, value},
};
use pp_compute::{
    derotate::{Canvas, Disk, Error, Projection, Stream},
    sharpen::Shape,
};

#[derive(Clone, Copy)]
#[repr(C)]
pub struct PpRotationCanvas {
    disk: Disk,
    reference: Disk,
    limb_darkening: f64,
    width: u32,
    height: u32,
    channels: u32,
}

pub struct PpRotation {
    stream: Option<Stream<'static>>,
    count: usize,
}

fn status(e: Error) -> Status {
    match e {
        Error::Input => Status::InvalidArgument,
        Error::Gpu(_) => Status::GpuError,
    }
}

/// # Safety
/// Canvas and output handle pointers must be valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_rotation_begin(
    input: *const PpRotationCanvas,
    frames: usize,
    cpu_only: u32,
    output: *mut *mut PpRotation,
) -> Status {
    guard(|| {
        if output.is_null() || !output.is_aligned() {
            return Err(Status::InvalidArgument);
        }
        let c = unsafe { value(input) }?;
        let shape = Shape {
            width: c.width as usize,
            height: c.height as usize,
            channels: c.channels as usize,
        };
        let canvas = Canvas {
            shape,
            disk: c.disk,
            reference: c.reference,
            limb_darkening: c.limb_darkening,
        };
        let stream = compute()
            .derotation(canvas, frames, cpu_only != 0)
            .map_err(status)?;
        let rotation = Box::new(PpRotation {
            stream: Some(stream),
            count: shape.width * shape.height * shape.channels,
        });
        unsafe {
            output.write(Box::into_raw(rotation));
        }
        Ok(())
    })
}

unsafe fn session<'a>(handle: *mut PpRotation) -> Result<&'a mut PpRotation, Status> {
    if handle.is_null() || !handle.is_aligned() {
        return Err(Status::InvalidArgument);
    }
    // SAFETY: Calls use a live handle without concurrent use.
    Ok(unsafe { &mut *handle })
}

/// # Safety
/// Handle, disk, and data must be valid and used according to pp_ffi.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_rotation_push(
    handle: *mut PpRotation,
    input: *const f32,
    sample_count: usize,
    width: u32,
    height: u32,
    channels: u32,
    shape_ptr: *const Disk,
    angle: f64,
    weight: f64,
) -> Status {
    guard(|| {
        let stream = unsafe { session(handle) }?
            .stream
            .as_mut()
            .ok_or(Status::InvalidArgument)?;
        let shape = Shape {
            width: width as usize,
            height: height as usize,
            channels: channels as usize,
        };
        let projection = Projection {
            disk: unsafe { value(shape_ptr) }?,
            angle,
            weight,
        };
        stream
            .push(shape, unsafe { pixels(input, sample_count) }?, projection)
            .map_err(status)
    })
}

/// # Safety
/// The handle and buffers must be valid. The optional backend pointer must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_rotation_finish(
    handle: *mut PpRotation,
    reference: *const f32,
    output: *mut f32,
    count: usize,
    actual: *mut PpComputeResult,
) -> Status {
    guard(|| {
        let handle = unsafe { session(handle) }?;
        if count != handle.count || output.is_null() || !output.is_aligned() || !actual.is_aligned()
        {
            return Err(Status::InvalidArgument);
        }
        let reference = unsafe { pixels(reference, count) }?;
        let stream = handle.stream.take().ok_or(Status::InvalidArgument)?;
        let backend = compute_result(stream.backend());
        let result = stream.finish(reference).map_err(status)?;
        unsafe {
            std::ptr::copy_nonoverlapping(result.as_ptr(), output, count);
            if !actual.is_null() {
                actual.write(backend);
            }
        }
        Ok(())
    })
}

/// # Safety
/// A non-null handle must originate from pp_rotation_begin and be freed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn pp_rotation_free(handle: *mut PpRotation) {
    if !handle.is_null() {
        drop(unsafe { Box::from_raw(handle) });
    }
}
