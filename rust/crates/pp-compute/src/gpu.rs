use super::AdapterInfo;
use pp_core::preview::PreviewStf;
use std::sync::{
    Arc, Mutex, OnceLock,
    atomic::{AtomicBool, Ordering},
    mpsc,
};
use wgpu::util::DeviceExt;

pub(crate) fn native_adapters() -> &'static [wgpu::Adapter] {
    static ADAPTERS: OnceLock<Vec<wgpu::Adapter>> = OnceLock::new();
    ADAPTERS.get_or_init(|| {
        let backends = if cfg!(windows) {
            wgpu::Backends::DX12 | wgpu::Backends::VULKAN
        } else {
            wgpu::Backends::VULKAN
        };
        let instance = wgpu::Instance::new(&wgpu::InstanceDescriptor {
            backends,
            ..Default::default()
        });
        instance.enumerate_adapters(backends)
    })
}

pub(crate) fn hardware_candidates(
    preferred: Option<usize>,
) -> Vec<(usize, &'static wgpu::Adapter)> {
    let mut candidates: Vec<_> = native_adapters()
        .iter()
        .enumerate()
        .filter(|(i, adapter)| {
            preferred.is_none_or(|p| p == *i)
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
    candidates
}

pub(crate) fn adapter_infos() -> Vec<AdapterInfo> {
    native_adapters()
        .iter()
        .enumerate()
        .map(|(index, adapter)| {
            let info = adapter.get_info();
            AdapterInfo {
                index,
                name: info.name,
                backend: format!("{:?}", info.backend),
                device_type: format!("{:?}", info.device_type),
                driver: info.driver,
                driver_info: info.driver_info,
                vendor_id: info.vendor,
                device_id: info.device,
            }
        })
        .collect()
}

pub(crate) fn suitable(input: &[f32], stf: PreviewStf) -> bool {
    // Keep extreme slider settings on the f64 path, where subtraction and
    // shadow/highlight normalization do not lose significant float precision.
    !input.is_empty()
        && stf.highlights - stf.shadows >= 0.01
        && (0.025..=0.975).contains(&stf.midtones)
        && input.iter().all(|x| x.is_finite())
}

pub(crate) struct Device {
    index: usize,
    device: wgpu::Device,
    queue: wgpu::Queue,
    layout: wgpu::BindGroupLayout,
    pipeline: wgpu::ComputePipeline,
    failed: Arc<AtomicBool>,
    dispatch_lock: Mutex<()>,
}

impl Device {
    pub(crate) fn index(&self) -> usize {
        self.index
    }

    pub(crate) fn open(preferred: Option<usize>) -> Option<Self> {
        let mut candidates: Vec<_> = native_adapters()
            .iter()
            .enumerate()
            .filter(|(index, adapter)| {
                preferred.is_none_or(|choice| choice == *index)
                    && matches!(
                        adapter.get_info().device_type,
                        wgpu::DeviceType::DiscreteGpu
                            | wgpu::DeviceType::IntegratedGpu
                            | wgpu::DeviceType::VirtualGpu
                    )
            })
            .collect();
        candidates.sort_by_key(|(_, adapter)| match adapter.get_info().device_type {
            wgpu::DeviceType::DiscreteGpu => 0,
            wgpu::DeviceType::IntegratedGpu => 1,
            _ => 2,
        });
        candidates
            .into_iter()
            .find_map(|(index, adapter)| Self::initialize(index, adapter))
    }

    fn initialize(index: usize, adapter: &wgpu::Adapter) -> Option<Self> {
        let (device, queue) =
            pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default())).ok()?;
        let failed = Arc::new(AtomicBool::new(false));
        let failure = Arc::clone(&failed);
        device.on_uncaptured_error(Box::new(move |_| failure.store(true, Ordering::Relaxed)));
        let failure = Arc::clone(&failed);
        device.set_device_lost_callback(move |_, _| failure.store(true, Ordering::Relaxed));
        device.push_error_scope(wgpu::ErrorFilter::Validation);
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("PlanetProcessing display STF"),
            source: wgpu::ShaderSource::Wgsl(include_str!("display.wgsl").into()),
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("PlanetProcessing display STF"),
            layout: None,
            module: &shader,
            entry_point: Some("main"),
            compilation_options: Default::default(),
            cache: None,
        });
        if pollster::block_on(device.pop_error_scope()).is_some() || failed.load(Ordering::Relaxed)
        {
            return None;
        }
        let layout = pipeline.get_bind_group_layout(0);
        Some(Self {
            index,
            device,
            queue,
            layout,
            pipeline,
            failed,
            dispatch_lock: Mutex::new(()),
        })
    }

    pub(crate) fn transfer(&self, samples: &[f32], stf: PreviewStf) -> Option<Vec<f32>> {
        let _lock = self.dispatch_lock.lock().ok()?;
        if self.failed.load(Ordering::Relaxed) {
            return None;
        }
        let count = u32::try_from(samples.len()).ok()?;
        let bytes = u64::from(count) * 4;
        let groups = count.div_ceil(64);
        let limits = self.device.limits();
        if bytes > limits.max_buffer_size
            || bytes > u64::from(limits.max_storage_buffer_binding_size)
            || groups > limits.max_compute_workgroups_per_dimension
        {
            return None;
        }
        self.device.push_error_scope(wgpu::ErrorFilter::Validation);
        let result = self.dispatch(samples, stf, bytes, count, groups);
        let error = pollster::block_on(self.device.pop_error_scope()).is_some();
        if error || result.is_none() {
            self.failed.store(true, Ordering::Relaxed);
            return None;
        }
        result
    }

    fn dispatch(
        &self,
        samples: &[f32],
        stf: PreviewStf,
        bytes: u64,
        count: u32,
        groups: u32,
    ) -> Option<Vec<f32>> {
        use wgpu::BufferUsages as Usage;
        let source = self
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: None,
                contents: bytemuck::cast_slice(samples),
                usage: Usage::STORAGE,
            });
        let params = [
            (stf.shadows as f32).to_bits(),
            (stf.midtones as f32).to_bits(),
            (stf.highlights as f32).to_bits(),
            count,
        ];
        let uniform = self
            .device
            .create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: None,
                contents: bytemuck::cast_slice(&params),
                usage: Usage::UNIFORM,
            });
        let buffer = |usage| {
            self.device.create_buffer(&wgpu::BufferDescriptor {
                label: None,
                size: bytes,
                usage,
                mapped_at_creation: false,
            })
        };
        let target = buffer(Usage::STORAGE | Usage::COPY_SRC);
        let readback = buffer(Usage::MAP_READ | Usage::COPY_DST);
        let bind_group = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: None,
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: source.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: target.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: uniform.as_entire_binding(),
                },
            ],
        });
        let mut encoder = self.device.create_command_encoder(&Default::default());
        {
            let mut pass = encoder.begin_compute_pass(&Default::default());
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, &bind_group, &[]);
            pass.dispatch_workgroups(groups, 1, 1);
        }
        encoder.copy_buffer_to_buffer(&target, 0, &readback, 0, bytes);
        let index = self.queue.submit([encoder.finish()]);
        let slice = readback.slice(..);
        let (ready, finished) = mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |result| {
            let _ = ready.send(result);
        });
        self.device
            .poll(wgpu::PollType::WaitForSubmissionIndex(index))
            .ok()?;
        finished.recv().ok()?.ok()?;
        let mapped = slice.get_mapped_range();
        let values = bytemuck::try_cast_slice::<_, f32>(&mapped).ok()?.to_vec();
        drop(mapped);
        readback.unmap();
        Some(values)
    }
}
