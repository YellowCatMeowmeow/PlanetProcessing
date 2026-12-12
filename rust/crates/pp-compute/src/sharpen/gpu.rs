use super::*;
use std::sync::{Arc, Mutex, mpsc};
use wgpu::{Buffer, BufferUsages as Usage, CommandEncoder, ComputePipeline, util::DeviceExt};

pub(super) enum RunError {
    Device(String),
    Cancelled,
}

fn device_error(message: impl ToString) -> RunError {
    RunError::Device(message.to_string())
}

pub(crate) struct Engine {
    index: usize,
    device: wgpu::Device,
    queue: wgpu::Queue,
    pixels: ComputePipeline,
    fft: ComputePipeline,
    dummy_read: Buffer,
    dummy_write_a: Buffer,
    dummy_write_b: Buffer,
    twiddles: Buffer,
    scratch: Mutex<Scratch>,
    failure: Arc<Mutex<Option<String>>>,
}

#[derive(Default)]
struct Scratch {
    slots: [Option<Buffer>; SLOTS],
    readback: Option<Buffer>,
    frequency: [Option<Buffer>; 2],
    response: Option<Buffer>,
}

fn buffer(device: &wgpu::Device, slot: &mut Option<Buffer>, bytes: u64, usage: Usage) {
    if slot.as_ref().is_none_or(|b| b.size() < bytes) {
        *slot = Some(device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("PlanetProcessing reusable sharpening buffer"),
            size: bytes,
            usage,
            mapped_at_creation: false,
        }));
    }
}

fn immutable(device: &wgpu::Device, contents: &[u8]) -> Buffer {
    device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
        label: None,
        contents,
        usage: Usage::STORAGE,
    })
}

fn push_scopes(device: &wgpu::Device) {
    for filter in [
        wgpu::ErrorFilter::OutOfMemory,
        wgpu::ErrorFilter::Internal,
        wgpu::ErrorFilter::Validation,
    ] {
        device.push_error_scope(filter);
    }
}

fn pop_scopes(device: &wgpu::Device) -> Option<String> {
    let mut result = None;
    for _ in 0..3 {
        if let Some(error) = pollster::block_on(device.pop_error_scope()) {
            result = Some(error.to_string());
        }
    }
    result
}

impl Engine {
    pub(crate) fn index(&self) -> usize {
        self.index
    }

    pub(crate) fn open(wanted: Option<usize>) -> Result<Self, String> {
        let mut candidates: Vec<_> = crate::gpu::native_adapters()
            .iter()
            .enumerate()
            .filter(|(index, adapter)| {
                wanted.is_none_or(|w| w == *index)
                    && matches!(
                        adapter.get_info().device_type,
                        wgpu::DeviceType::DiscreteGpu
                            | wgpu::DeviceType::IntegratedGpu
                            | wgpu::DeviceType::VirtualGpu
                    )
            })
            .collect();
        candidates.sort_by_key(|(_, adapter)| {
            let info = adapter.get_info();
            let rank = match info.device_type {
                wgpu::DeviceType::DiscreteGpu => 0,
                wgpu::DeviceType::IntegratedGpu => 1,
                _ => 2,
            };
            (rank, info.backend != wgpu::Backend::Vulkan)
        });
        let mut error = "no compatible hardware GPU".into();
        for (index, adapter) in candidates {
            match Self::initialize(index, adapter) {
                Ok(engine) => return Ok(engine),
                Err(reason) => error = format!("{}: {reason}", adapter.get_info().name),
            }
        }
        Err(error)
    }

    fn initialize(index: usize, adapter: &wgpu::Adapter) -> Result<Self, String> {
        let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            label: Some("PlanetProcessing sharpening"),
            memory_hints: wgpu::MemoryHints::MemoryUsage,
            ..Default::default()
        }))
        .map_err(|e| e.to_string())?;
        let failure = Arc::new(Mutex::new(None));
        let errors = Arc::clone(&failure);
        device.on_uncaptured_error(Box::new(move |e| {
            if let Ok(mut value) = errors.lock() {
                *value = Some(e.to_string());
            }
        }));
        let lost = Arc::clone(&failure);
        device.set_device_lost_callback(move |reason, description| {
            if let Ok(mut value) = lost.lock() {
                *value = Some(format!("device lost ({reason:?}): {description}"));
            }
        });
        push_scopes(&device);
        let pipeline = |label, source: &'static str| {
            let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some(label),
                source: wgpu::ShaderSource::Wgsl(source.into()),
            });
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(label),
                layout: None,
                module: &shader,
                entry_point: Some("main"),
                compilation_options: Default::default(),
                cache: None,
            })
        };
        let pixels = pipeline("Sharpening pixel passes", include_str!("pixel.wgsl"));
        let fft = pipeline("Wiener overlap-save FFT", include_str!("wiener.wgsl"));
        let twiddles: Vec<_> = (0..128)
            .map(|i| {
                let angle = -std::f64::consts::TAU * f64::from(i) / FFT_SIDE as f64;
                [angle.cos() as f32, angle.sin() as f32]
            })
            .collect();
        let twiddles = immutable(&device, bytemuck::cast_slice(&twiddles));
        let dummy_read = immutable(&device, &[0; 8]);
        let dummy_write_a = immutable(&device, &[0; 8]);
        let dummy_write_b = immutable(&device, &[0; 8]);
        if let Some(reason) = pop_scopes(&device) {
            return Err(reason);
        }
        Ok(Self {
            index,
            device,
            queue,
            pixels,
            fft,
            dummy_read,
            dummy_write_a,
            dummy_write_b,
            twiddles,
            scratch: Mutex::new(Scratch::default()),
            failure,
        })
    }

    pub(super) fn run(
        &self,
        program: &Program<'_>,
        input: &[f32],
        progress: &mut Progress<'_>,
    ) -> Result<Vec<f32>, RunError> {
        if input.iter().any(|v| !v.is_finite())
            || program
                .extra
                .is_some_and(|values| values.iter().any(|v| !v.is_finite()))
        {
            return Err(device_error("non-finite input uses CPU arithmetic"));
        }
        for step in &program.steps {
            if let Step::Pixel(Pass {
                kernel: Kernel::Kernel5 { weights, .. },
                ..
            }) = step
            {
                let sum = weights.iter().map(|w| w.abs()).sum::<f32>();
                let peak = input.iter().map(|v| v.abs()).fold(0f32, f32::max);
                if sum * peak > 4096. {
                    return Err(device_error("large kernel products require CPU precision"));
                }
            }
        }
        let mut scratch = self.scratch.lock().map_err(device_error)?;
        if let Some(reason) = &*self.failure.lock().map_err(device_error)? {
            return Err(device_error(reason));
        }
        let limit = self.device.limits().max_storage_buffer_binding_size;
        if input.len() as u64 * 4 > u64::from(limit) {
            return Err(device_error("image exceeds GPU storage binding limit"));
        }
        push_scopes(&self.device);
        let result = self.execute(program, input, &mut scratch, progress);
        let scoped = pop_scopes(&self.device);
        if matches!(result, Err(RunError::Cancelled)) {
            return result;
        }
        if let Some(reason) = scoped.or_else(|| self.failure.lock().ok().and_then(|v| v.clone())) {
            // Smaller future requests can use the same device after a transient
            // allocation failure, but any oversized allocations are released.
            *scratch = Scratch::default();
            return Err(device_error(reason));
        }
        if result
            .as_ref()
            .is_ok_and(|r| r.iter().any(|x| !x.is_finite()))
        {
            return Err(device_error("GPU produced non-finite output"));
        }
        result
    }

    fn encoder(&self) -> CommandEncoder {
        self.device.create_command_encoder(&Default::default())
    }

    fn execute(
        &self,
        program: &Program<'_>,
        input: &[f32],
        scratch: &mut Scratch,
        progress: &mut Progress<'_>,
    ) -> Result<Vec<f32>, RunError> {
        let pixels = program.shape.pixels() as u64;
        let mut sizes = [0; SLOTS];
        sizes[ORIGINAL] = input.len() as u64 * 4;
        if program.extra.is_some() {
            sizes[LIGHT] = sizes[ORIGINAL];
        }
        for step in &program.steps {
            match step {
                Step::Pixel(pass) => {
                    sizes[pass.output] = sizes[pass.output].max(4 * pixels * pass.channels as u64)
                }
                Step::Wiener { output, .. } => sizes[*output] = sizes[*output].max(4 * pixels),
                _ => (),
            }
        }
        for (slot, n) in scratch.slots.iter_mut().zip(sizes) {
            if n > 0 {
                buffer(
                    &self.device,
                    slot,
                    n,
                    Usage::STORAGE | Usage::COPY_SRC | Usage::COPY_DST,
                );
            }
        }
        let slot = |i: usize| {
            scratch.slots[i]
                .as_ref()
                .expect("allocated sharpening slot")
        };
        self.queue
            .write_buffer(slot(ORIGINAL), 0, bytemuck::cast_slice(input));
        if let Some(extra) = program.extra {
            self.queue
                .write_buffer(slot(LIGHT), 0, bytemuck::cast_slice(extra));
        }
        let mut encoder = self.encoder();
        let mut sigma = 0.;
        let mut pending = false;
        for step in &program.steps {
            match step {
                Step::Pixel(pass) => {
                    let in_buf = pass.inputs.map(slot);
                    self.pixel(
                        &mut encoder,
                        program.shape,
                        pass,
                        in_buf,
                        slot(pass.output),
                        sigma,
                    );
                    pending = true;
                }
                Step::Wiener {
                    input,
                    output,
                    response,
                } => {
                    self.wiener(
                        &mut encoder,
                        program.shape,
                        slot(*input),
                        slot(*output),
                        response,
                        &mut scratch.frequency,
                        &mut scratch.response,
                    );
                    pending = true;
                }
                Step::Median { a, b } => {
                    let bytes = pixels * 4;
                    let data = self.read(
                        &mut encoder,
                        &mut scratch.readback,
                        &[slot(*a), slot(*b)],
                        bytes,
                    )?;
                    let (a, b) = data.split_at(pixels as usize);
                    sigma = noise_sigma(a, b);
                    pending = false;
                }
                Step::Checkpoint { done, total } => {
                    if pending {
                        self.flush(&mut encoder)?;
                        pending = false;
                    }
                    if !progress(*done, *total) {
                        return Err(RunError::Cancelled);
                    }
                }
            }
        }
        self.read(
            &mut encoder,
            &mut scratch.readback,
            &[slot(program.output)],
            input.len() as u64 * 4,
        )
    }

    fn flush(&self, encoder: &mut CommandEncoder) -> Result<(), RunError> {
        let submitted = self
            .queue
            .submit([std::mem::replace(encoder, self.encoder()).finish()]);
        self.device
            .poll(wgpu::PollType::WaitForSubmissionIndex(submitted))
            .map_err(device_error)?;
        Ok(())
    }

    fn read(
        &self,
        encoder: &mut CommandEncoder,
        storage: &mut Option<Buffer>,
        input: &[&Buffer],
        bytes: u64,
    ) -> Result<Vec<f32>, RunError> {
        let size = bytes * input.len() as u64;
        buffer(
            &self.device,
            storage,
            size,
            Usage::MAP_READ | Usage::COPY_DST,
        );
        let readback = storage.as_ref().expect("allocated sharpening readback");
        for (i, input) in input.iter().enumerate() {
            encoder.copy_buffer_to_buffer(input, 0, readback, bytes * i as u64, bytes);
        }
        let submitted = self
            .queue
            .submit([std::mem::replace(encoder, self.encoder()).finish()]);
        let slice = readback.slice(..size);
        let (ready, finished) = mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |result| {
            let _ = ready.send(result);
        });
        self.device
            .poll(wgpu::PollType::WaitForSubmissionIndex(submitted))
            .map_err(device_error)?;
        finished
            .recv()
            .map_err(device_error)?
            .map_err(device_error)?;
        let mapped = slice.get_mapped_range();
        let result = bytemuck::try_cast_slice::<_, f32>(&mapped)
            .map(<[f32]>::to_vec)
            .map_err(device_error);
        drop(mapped);
        readback.unmap();
        result
    }

    fn dispatch(
        &self,
        encoder: &mut CommandEncoder,
        pipeline: &ComputePipeline,
        buffers: &[&Buffer],
        x: u32,
        y: u32,
    ) {
        let entries: Vec<_> = buffers
            .iter()
            .enumerate()
            .map(|(i, buffer)| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: buffer.as_entire_binding(),
            })
            .collect();
        let binds = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &pipeline.get_bind_group_layout(0),
            entries: &entries,
        });
        let mut pass = encoder.begin_compute_pass(&Default::default());
        pass.set_pipeline(pipeline);
        pass.set_bind_group(0, &binds, &[]);
        pass.dispatch_workgroups(x, y, 1);
    }

    fn pixel(
        &self,
        encoder: &mut CommandEncoder,
        shape: Shape,
        pass: &Pass,
        input: [&Buffer; 3],
        output: &Buffer,
        sigma: f64,
    ) {
        let groups = (shape.pixels() * pass.channels).div_ceil(128) as u32;
        let groups_x = groups.min(1024);
        let params = pixel_parameters(shape, pass, sigma, groups_x);
        let config = immutable(&self.device, bytemuck::cast_slice(&params));
        self.dispatch(
            encoder,
            &self.pixels,
            &[input[0], input[1], input[2], output, &config],
            groups_x,
            groups.div_ceil(groups_x),
        );
    }

    fn wiener(
        &self,
        encoder: &mut CommandEncoder,
        shape: Shape,
        input: &Buffer,
        output: &Buffer,
        response: &[f32],
        frequency: &mut [Option<Buffer>; 2],
        response_buffer: &mut Option<Buffer>,
    ) {
        const BATCH: usize = 24;
        let columns = shape.width.div_ceil(FFT_CORE);
        let tiles = columns * shape.height.div_ceil(FFT_CORE);
        for slot in frequency.iter_mut() {
            buffer(
                &self.device,
                slot,
                (tiles.min(BATCH) * FFT_TILE * 8) as u64,
                Usage::STORAGE,
            );
        }
        buffer(
            &self.device,
            response_buffer,
            (FFT_TILE * 4) as u64,
            Usage::STORAGE | Usage::COPY_DST,
        );
        let response_buffer = response_buffer.as_ref().expect("allocated Wiener response");
        self.queue
            .write_buffer(response_buffer, 0, bytemuck::cast_slice(response));
        let a = frequency[0].as_ref().expect("allocated FFT scratch");
        let b = frequency[1].as_ref().expect("allocated FFT scratch");
        for tile in (0..tiles).step_by(BATCH) {
            for (phase, (source, target)) in [
                (&self.dummy_read, a),
                (a, b),
                (b, a),
                (a, &self.dummy_write_a),
            ]
            .into_iter()
            .enumerate()
            {
                let params = [
                    shape.width as u32,
                    shape.height as u32,
                    columns as u32,
                    tile as u32,
                    phase as u32,
                ];
                let config = immutable(&self.device, bytemuck::cast_slice(&params));
                let dest = if phase == 3 {
                    output
                } else {
                    &self.dummy_write_b
                };
                self.dispatch(
                    encoder,
                    &self.fft,
                    &[
                        input,
                        source,
                        target,
                        dest,
                        response_buffer,
                        &config,
                        &self.twiddles,
                    ],
                    FFT_SIDE as u32,
                    (tiles - tile).min(BATCH) as u32,
                );
            }
        }
    }
}

fn pixel_parameters(shape: Shape, pass: &Pass, sigma: f64, groups: u32) -> Vec<u32> {
    let mut p = vec![0; 16];
    p[0] = shape.width as u32;
    p[1] = shape.height as u32;
    p[2] = pass.channels as u32;
    p[7] = groups;
    let f = |v: f64| (v as f32).to_bits();
    p[4] = match &pass.kernel {
        Kernel::Luminance => 0,
        Kernel::RestoreColor { rl } => {
            p[6] = u32::from(*rl);
            1
        }
        Kernel::Spline { step, vertical } => {
            p[5] = u32::from(*vertical);
            p[8] = f(*step);
            2
        }
        Kernel::Gaussian {
            taps,
            border,
            vertical,
            ..
        } => {
            p[5] = u32::from(*vertical);
            p[6] = *border as u32;
            p[8] = (taps.len() / 2) as u32;
            p.extend(taps.iter().copied().map(f));
            3
        }
        Kernel::Box { radius, vertical } => {
            p[5] = u32::from(*vertical);
            p[8] = *radius as u32;
            4
        }
        Kernel::Band { gain, noise } => {
            p[8] = f(*gain);
            p[9] = f(if *gain > 0. {
                sigma * noise / 100. * 3.
            } else {
                0.
            });
            5
        }
        Kernel::Add { gain } => {
            p[8] = f(*gain);
            6
        }
        Kernel::Floor => 7,
        Kernel::Unit => 8,
        Kernel::Ratio => 9,
        Kernel::Correction { dering, custom } => {
            p[5] = u32::from(*dering);
            p[6] = u32::from(*custom);
            10
        }
        Kernel::Psf { taps, transpose } => {
            p[6] = u32::from(*transpose);
            p[8] = taps.len() as u32;
            for tap in taps {
                p.extend([tap.dx as u32, tap.dy as u32, f(tap.weight)]);
            }
            11
        }
        Kernel::DarkMask => 12,
        Kernel::Blend { blend, masked } => {
            p[6] = u32::from(*masked);
            p[8] = f(*blend);
            13
        }
        Kernel::Unsharp(settings) => {
            match settings {
                Unsharp::Classic { amount } => {
                    p[8] = f(*amount);
                }
                Unsharp::Fixed { amount, .. } => {
                    p[6] = 1;
                    p[8] = f(amount - 1.);
                }
                Unsharp::Adaptive {
                    min,
                    max,
                    threshold,
                    width,
                    ..
                } => {
                    p[6] = 2;
                    p[8] = f(min - 1.);
                    p[9] = f(max - 1.);
                    p[10] = f(*threshold);
                    p[11] = f(*width);
                }
            }
            14
        }
        Kernel::Kernel5 { weights, offset } => {
            p[8] = offset.to_bits();
            p.extend(weights.map(f32::to_bits));
            16
        }
        Kernel::MedianFilter { radius, threshold } => {
            p[8] = *radius as u32;
            p[6] = u32::from(threshold.is_some());
            p[9] = threshold.unwrap_or_default().to_bits();
            17
        }
        Kernel::Bilateral {
            radius,
            range,
            spatial,
        } => {
            p[8] = *radius as u32;
            p[9] = range.to_bits();
            p.extend(spatial.iter().map(|x| x.to_bits()));
            18
        }
        Kernel::ChromaExtract => 19,
        Kernel::ChromaRestore => 20,
        Kernel::ColorDenoise { saturation, gain } => {
            p[8] = f(*saturation);
            p[9] = f(*gain);
            21
        }
        Kernel::LayerBlend {
            disk,
            mode,
            opacity,
            invert,
        } => {
            p[5] = *mode;
            p[6] = u32::from(*invert) + 2 * u32::from(disk.is_some());
            p.push(opacity.to_bits());
            if let Some(d) = disk {
                let (sin, cos) = d.angle_rad.sin_cos();
                for (slot, value) in p[8..16]
                    .iter_mut()
                    .zip([d.cx, d.cy, d.rx, d.ry, sin, cos, d.inset, d.feather])
                {
                    *slot = f(value);
                }
            }
            22
        }
        Kernel::Limb(disk) => {
            let (sin, cos) = disk.angle_rad.sin_cos();
            for (slot, value) in p[8..].iter_mut().zip([
                disk.cx,
                disk.cy,
                disk.rx,
                disk.ry,
                sin,
                cos,
                disk.inset,
                disk.feather,
            ]) {
                *slot = f(value);
            }
            15
        }
    };
    p
}
