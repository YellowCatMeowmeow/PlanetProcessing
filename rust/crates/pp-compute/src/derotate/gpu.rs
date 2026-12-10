use super::*;
use std::sync::{Arc, Mutex, mpsc};
use wgpu::{Buffer, BufferUsages as Usage, util::DeviceExt};

pub(crate) struct Engine {
    index: usize,
    device: wgpu::Device,
    queue: wgpu::Queue,
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    serial: Mutex<()>,
    failure: Arc<Mutex<Option<String>>>,
}

impl Engine {
    pub(crate) fn open(wanted: Option<usize>) -> Result<Self, String> {
        let mut error = "no compatible derotation GPU".into();
        for (index, adapter) in crate::gpu::hardware_candidates(wanted) {
            match Self::initialize(index, adapter) {
                Ok(engine) => return Ok(engine),
                Err(reason) => error = format!("{}: {reason}", adapter.get_info().name),
            }
        }
        Err(error)
    }

    fn initialize(index: usize, adapter: &wgpu::Adapter) -> Result<Self, String> {
        let limits = wgpu::Limits {
            max_storage_buffer_binding_size: adapter
                .limits()
                .max_storage_buffer_binding_size
                .min(512 * 1024 * 1024),
            max_buffer_size: adapter.limits().max_buffer_size.min(512 * 1024 * 1024),
            ..wgpu::Limits::default()
        };
        let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
            required_limits: limits,
            ..Default::default()
        }))
        .map_err(|e| e.to_string())?;
        let failure = Arc::new(Mutex::new(None));
        let uncaptured = Arc::clone(&failure);
        device.on_uncaptured_error(Box::new(move |e| {
            if let Ok(mut reason) = uncaptured.lock() {
                *reason = Some(e.to_string());
            }
        }));
        let lost = Arc::clone(&failure);
        device.set_device_lost_callback(move |reason, desc| {
            if let Ok(mut error) = lost.lock() {
                *error = Some(format!("device lost ({reason:?}): {desc}"));
            }
        });
        let pipeline = scoped(&device, || {
            let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("PlanetProcessing spherical derotation"),
                source: wgpu::ShaderSource::Wgsl(include_str!("projection.wgsl").into()),
            });
            Ok(
                device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                    label: Some("PlanetProcessing spherical derotation"),
                    module: &shader,
                    entry_point: Some("main"),
                    layout: None,
                    compilation_options: Default::default(),
                    cache: None,
                }),
            )
        })?;
        let layout = pipeline.get_bind_group_layout(0);
        Ok(Self {
            index,
            device,
            queue,
            pipeline,
            layout,
            serial: Mutex::new(()),
            failure,
        })
    }

    fn check(&self, bytes: u64) -> Result<(), String> {
        if let Some(reason) = &*self.failure.lock().map_err(|e| e.to_string())? {
            return Err(reason.clone());
        }
        if bytes > u64::from(self.device.limits().max_storage_buffer_binding_size) {
            return Err("derotation image exceeds GPU storage binding limit".into());
        }
        Ok(())
    }

    fn buffer(&self, name: &'static str, size: u64, usage: Usage) -> Buffer {
        self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(name),
            size,
            usage,
            mapped_at_creation: false,
        })
    }
}

fn scoped<T>(
    device: &wgpu::Device,
    operation: impl FnOnce() -> Result<T, String>,
) -> Result<T, String> {
    for filter in [
        wgpu::ErrorFilter::OutOfMemory,
        wgpu::ErrorFilter::Internal,
        wgpu::ErrorFilter::Validation,
    ] {
        device.push_error_scope(filter);
    }
    let mut result = operation();
    for _ in 0..3 {
        if let Some(error) = pollster::block_on(device.pop_error_scope()) {
            result = Err(error.to_string());
        }
    }
    result
}

pub(super) struct Accumulator<'a> {
    engine: &'a Engine,
    canvas: Canvas,
    sums: Buffer,
    source: Buffer,
    dummy: Buffer,
    empty_edges: Buffer,
    ambiguity: Buffer,
}

impl<'a> Accumulator<'a> {
    pub(super) fn index(&self) -> usize {
        self.engine.index
    }

    pub(super) fn new(engine: &'a Engine, canvas: Canvas) -> Result<Self, String> {
        let _lock = engine.serial.lock().map_err(|e| e.to_string())?;
        let [_, _, w, h] = canvas.bounds();
        let bytes = (w * h) as u64 * 16;
        engine.check(bytes)?;
        engine.check(canvas.shape.samples() as u64 * 4)?;
        scoped(&engine.device, || {
            let sums = engine.buffer("Derotation weighted sums", bytes, Usage::STORAGE);
            let source = engine.buffer(
                "Current exposure",
                canvas.shape.samples() as u64 * 4,
                Usage::STORAGE | Usage::COPY_DST,
            );
            let dummy = engine.buffer("Unused projection data", 16, Usage::STORAGE);
            let empty_edges = engine.buffer("Unused reference edge samples", 16, Usage::STORAGE);
            let ambiguity = engine.buffer(
                "Uncertain projection boundary",
                4,
                Usage::STORAGE | Usage::COPY_SRC,
            );
            Ok(Self {
                engine,
                canvas,
                sums,
                source,
                dummy,
                empty_edges,
                ambiguity,
            })
        })
    }

    pub(super) fn push(
        &mut self,
        source: Raster<'_>,
        projection: Projection,
    ) -> Result<(), String> {
        let e = self.engine;
        let _lock = e.serial.lock().map_err(|e| e.to_string())?;
        let bytes = source.pixels.len() as u64 * 4;
        e.check(bytes)?;
        scoped(&e.device, || {
            if bytes > self.source.size() {
                self.source = e.buffer("Current exposure", bytes, Usage::STORAGE | Usage::COPY_DST);
            }
            let mut encoder = e.device.create_command_encoder(&Default::default());
            self.encode(&mut encoder, source, projection, &self.dummy, None);
            let index = e.queue.submit([encoder.finish()]);
            // Bound the number of pending upload buffers even on very long input sets.
            e.device
                .poll(wgpu::PollType::WaitForSubmissionIndex(index))
                .map_err(|e| e.to_string())?;
            Ok(())
        })
    }

    pub(super) fn finish(&mut self, source: Raster<'_>) -> Result<Vec<f32>, String> {
        let e = self.engine;
        let _lock = e.serial.lock().map_err(|e| e.to_string())?;
        let bytes = source.pixels.len() as u64 * 4;
        e.check(bytes)?;
        scoped(&e.device, || {
            let mut encoder = e.device.create_command_encoder(&Default::default());
            let output = e.buffer(
                "Normalized master image",
                bytes,
                Usage::STORAGE | Usage::COPY_SRC,
            );
            let staging = e.buffer(
                "Master image readback",
                bytes + 4,
                Usage::MAP_READ | Usage::COPY_DST,
            );
            let projection = Projection {
                disk: self.canvas.reference,
                angle: 0.,
                weight: 0.,
            };
            let margin = edge_margin(self.canvas, projection.disk, source.shape);
            let edges = reference_edges(self.canvas, source, margin);
            let edge_binding = if edges.is_empty() {
                None
            } else {
                Some(
                    e.device
                        .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                            label: Some("Exact reference sky samples on the clipping boundary"),
                            contents: bytemuck::cast_slice(&edges),
                            usage: Usage::STORAGE,
                        }),
                )
            };
            self.encode(
                &mut encoder,
                source,
                projection,
                &output,
                Some((edge_binding.as_ref(), edges.len())),
            );
            encoder.copy_buffer_to_buffer(&output, 0, &staging, 0, bytes);
            encoder.copy_buffer_to_buffer(&self.ambiguity, 0, &staging, bytes, 4);
            let index = e.queue.submit([encoder.finish()]);
            let (tx, rx) = mpsc::channel();
            let slice = staging.slice(..);
            slice.map_async(wgpu::MapMode::Read, move |value| {
                let _ = tx.send(value);
            });
            e.device
                .poll(wgpu::PollType::WaitForSubmissionIndex(index))
                .map_err(|e| e.to_string())?;
            rx.recv()
                .map_err(|e| e.to_string())?
                .map_err(|e| e.to_string())?;
            let data = slice.get_mapped_range();
            let (pixels, flag) = data.split_at(bytes as usize);
            let ambiguous = flag.iter().any(|&v| v != 0);
            let output = if ambiguous {
                Vec::new()
            } else {
                bytemuck::try_cast_slice::<_, f32>(pixels)
                    .map_err(|e| e.to_string())?
                    .to_vec()
            };
            drop(data);
            staging.unmap();
            if ambiguous {
                return Err(
                    "a projected exposure crosses a sensor boundary within GPU rounding precision"
                        .into(),
                );
            }
            if output.iter().any(|v| !v.is_finite()) {
                return Err("GPU derotation produced non-finite pixels".into());
            }
            Ok(output)
        })
    }

    fn encode(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        source: Raster<'_>,
        frame: Projection,
        output: &Buffer,
        edges: Option<(Option<&Buffer>, usize)>,
    ) {
        let e = self.engine;
        let canvas = self.canvas;
        let finish = edges.is_some();
        let (edge_binding, edge_count) = edges.unwrap_or((None, 0));
        let [x, y, w, h] = canvas.bounds();
        let (dispatch_w, dispatch_h) = if finish {
            (canvas.shape.width, canvas.shape.height)
        } else {
            (w, h)
        };
        let mut params = [0; 32];
        let (sin, cos) = frame.angle.sin_cos();
        let f = |v: f64| (v as f32).to_bits();
        params[..16].copy_from_slice(&[
            canvas.shape.width as u32,
            canvas.shape.height as u32,
            canvas.shape.channels as u32,
            source.shape.width as u32,
            source.shape.height as u32,
            x as u32,
            y as u32,
            w as u32,
            h as u32,
            u32::from(finish),
            f(cos),
            f(sin),
            f(frame.weight),
            f(canvas.limb_darkening),
            f(edge_margin(canvas, frame.disk, source.shape)),
            edge_count as u32,
        ]);
        for (disk, start) in [(canvas.disk, 16), (frame.disk, 24)] {
            params[start..start + 8].copy_from_slice(
                &[
                    disk.cx,
                    disk.cy,
                    disk.rx,
                    disk.ry,
                    disk.cos_pa,
                    disk.sin_pa,
                    disk.cos_lat,
                    disk.sin_lat,
                ]
                .map(f),
            );
        }
        e.queue
            .write_buffer(&self.source, 0, bytemuck::cast_slice(source.pixels));
        let data = e
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: None,
                contents: bytemuck::cast_slice(&params),
                usage: Usage::STORAGE,
            });
        let entries = [
            &self.source,
            &self.sums,
            output,
            &data,
            edge_binding.unwrap_or(&self.empty_edges),
            &self.ambiguity,
        ]
        .map(Buffer::as_entire_binding);
        let bindings = e.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &e.layout,
            entries: &std::array::from_fn::<_, 6, _>(|i| wgpu::BindGroupEntry {
                binding: i as u32,
                resource: entries[i].clone(),
            }),
        });
        let mut pass = encoder.begin_compute_pass(&Default::default());
        pass.set_pipeline(&e.pipeline);
        pass.set_bind_group(0, &bindings, &[]);
        pass.dispatch_workgroups(
            dispatch_w.div_ceil(8) as u32,
            dispatch_h.div_ceil(8) as u32,
            1,
        );
    }
}

fn edge_margin(canvas: Canvas, source: Disk, shape: Shape) -> f64 {
    let scale = source.rx.max(source.ry) / canvas.disk.rx.min(canvas.disk.ry);
    let canvas_span = canvas.shape.width.max(canvas.shape.height) as f64
        + canvas.disk.cx.abs().max(canvas.disk.cy.abs());
    let magnitude = shape.width.max(shape.height) as f64
        + source.cx.abs().max(source.cy.abs())
        + canvas_span * scale;
    16. * f64::from(f32::EPSILON) * (1. + magnitude)
}

// The reference image mapping is affine. Find candidates by intersecting
// each output row with the source's four clipping boundaries. Evaluate
// those samples with the same f64 geometry as the CPU path.
fn reference_edges(canvas: Canvas, reference: Raster<'_>, margin: f64) -> Vec<[u32; 4]> {
    let mut edges = Vec::new();
    let mut candidates = Vec::new();
    let last = canvas.shape.width - 1;
    let position = |x, y| {
        let (u, v) = canvas.disk.uv(x, y);
        canvas.reference.plane(u, v)
    };
    for y in 0..canvas.shape.height {
        let (x0, y0) = position(0, y);
        let (x1, y1) = position(last, y);
        candidates.clear();
        for (start, end, bound) in [
            (x0, x1, (reference.shape.width - 1) as f64),
            (y0, y1, (reference.shape.height - 1) as f64),
        ] {
            let slope = (end - start) / last.max(1) as f64;
            for edge in [0., bound] {
                if slope == 0. {
                    if (start - edge).abs() <= margin {
                        candidates.extend(0..=last);
                    }
                } else {
                    let a = (edge - margin - start) / slope;
                    let b = (edge + margin - start) / slope;
                    let lo = a.min(b).floor().max(0.);
                    let hi = a.max(b).ceil().min(last as f64);
                    if lo <= hi {
                        candidates.extend(lo as usize..=hi as usize);
                    }
                }
            }
        }
        candidates.sort_unstable();
        candidates.dedup();
        for &x in &candidates {
            let (sx, sy) = position(x, y);
            let rgb = if reference.contains(sx, sy) {
                reference.sample(sx as f32, sy as f32, true)
            } else {
                [0.; 3]
            };
            edges.push([
                (y * canvas.shape.width + x) as u32,
                rgb[0].to_bits(),
                rgb[1].to_bits(),
                rgb[2].to_bits(),
            ]);
        }
    }
    edges
}
