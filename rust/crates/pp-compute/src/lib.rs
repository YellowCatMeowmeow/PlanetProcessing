//! On-demand preview computation. Backend failures leave the CPU path available.
#![forbid(unsafe_code)]

pub mod derotate;
mod gpu;
pub mod performance;
pub mod post;
mod sampling;
pub mod sharpen;

use pp_core::preview::PreviewStf;
use rayon::prelude::*;
use std::{env, io, sync::OnceLock};

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum ComputePolicy {
    #[default]
    Auto,
    Cpu,
    Gpu(Option<usize>),
}

impl ComputePolicy {
    // Multi-scale and projection passes repeatedly stream full-sized buffers.
    // On shared-memory adapters this competes with the CPU for bandwidth.
    // Keep explicit device requests intact, including for parity tests.
    fn bandwidth_device(self, large_enough: bool) -> Option<Option<usize>> {
        self.choose_bandwidth_device(large_enough, || {
            static DISCRETE: OnceLock<Option<usize>> = OnceLock::new();
            *DISCRETE.get_or_init(|| {
                std::panic::catch_unwind(|| {
                    gpu::hardware_candidates(None)
                        .into_iter()
                        .find(|(_, a)| a.get_info().device_type == wgpu::DeviceType::DiscreteGpu)
                        .map(|(index, _)| index)
                })
                .unwrap_or(None)
            })
        })
    }

    fn choose_bandwidth_device(
        self,
        large_enough: bool,
        discrete: impl FnOnce() -> Option<usize>,
    ) -> Option<Option<usize>> {
        match self {
            Self::Gpu(index) => Some(index),
            Self::Auto if large_enough => discrete().map(Some),
            _ => None,
        }
    }

    pub fn from_env() -> Self {
        Self::parse(env::var("PP_COMPUTE_BACKEND").as_deref().unwrap_or(""))
    }

    pub fn parse(value: &str) -> Self {
        match value.trim().to_ascii_lowercase().as_str() {
            "cpu" => Self::Cpu,
            "gpu" => Self::Gpu(None),
            _ => Self::Auto,
        }
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct AdapterInfo {
    pub index: usize,
    pub name: String,
    pub backend: String,
    pub device_type: String,
    pub driver: String,
    pub driver_info: String,
    pub vendor_id: u32,
    pub device_id: u32,
}

/// Enumerated on first use. The indices also select devices in ComputePolicy::Gpu.
pub fn adapters() -> &'static [AdapterInfo] {
    static INFO: OnceLock<Vec<AdapterInfo>> = OnceLock::new();
    INFO.get_or_init(gpu::adapter_infos)
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Backend {
    Cpu,
    Gpu(usize),
}

pub struct Transfer {
    pub backend: Backend,
    /// Normalized display values before 8-bit quantization.
    pub values: Vec<f32>,
}

pub struct Compute {
    policy: ComputePolicy,
    gpu: OnceLock<Option<gpu::Device>>,
    sharpen_gpu: OnceLock<Result<sharpen::gpu::Engine, String>>,
    derotation_gpu: OnceLock<Result<derotate::gpu::Engine, String>>,
}

impl Compute {
    pub fn new(policy: ComputePolicy) -> Self {
        Self {
            policy,
            gpu: OnceLock::new(),
            sharpen_gpu: OnceLock::new(),
            derotation_gpu: OnceLock::new(),
        }
    }

    pub fn from_env() -> Self {
        Self::new(ComputePolicy::from_env())
    }
    pub fn policy(&self) -> ComputePolicy {
        self.policy
    }

    pub fn display_transfer(&self, input: &[f32], stf: PreviewStf) -> io::Result<Transfer> {
        if !stf.is_valid() {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "invalid display STF",
            ));
        }
        // Transfer and readback are usually more expensive than this kernel for small images.
        const AUTO_GPU_SAMPLES: usize = 256 * 1024;
        let choose = match self.policy {
            ComputePolicy::Cpu => None,
            ComputePolicy::Auto if input.len() < AUTO_GPU_SAMPLES => None,
            ComputePolicy::Auto => Some(None),
            ComputePolicy::Gpu(index) => Some(index),
        };
        if let Some(index) = choose
            && gpu::suitable(input, stf)
            && let Some(device) = self.gpu.get_or_init(|| gpu::Device::open(index)).as_ref()
            && let Some(values) = device.transfer(input, stf)
        {
            return Ok(Transfer {
                backend: Backend::Gpu(device.index()),
                values,
            });
        }
        let convert = |&value: &f32| stf.transfer(f64::from(value)) as f32;
        let values = if input.len() >= 16 * 1024 {
            input.par_iter().map(convert).collect()
        } else {
            input.iter().map(convert).collect()
        };
        Ok(Transfer {
            backend: Backend::Cpu,
            values,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bandwidth_policy_respects_explicit_devices_and_skips_small_jobs() {
        let auto = ComputePolicy::Auto;
        assert_eq!(auto.choose_bandwidth_device(true, || None), None);
        assert_eq!(
            auto.choose_bandwidth_device(true, || Some(2)),
            Some(Some(2))
        );
        assert_eq!(auto.choose_bandwidth_device(false, || panic!()), None);
        assert_eq!(ComputePolicy::Cpu.bandwidth_device(true), None);
        assert_eq!(ComputePolicy::Gpu(None).bandwidth_device(false), Some(None));
        assert_eq!(
            ComputePolicy::Gpu(Some(3)).bandwidth_device(true),
            Some(Some(3))
        );
    }

    #[test]
    fn policy_and_cpu_fallback() {
        assert_eq!(ComputePolicy::parse(" Auto "), ComputePolicy::Auto);
        assert_eq!(ComputePolicy::parse("CPU"), ComputePolicy::Cpu);
        assert_eq!(ComputePolicy::parse("gpu"), ComputePolicy::Gpu(None));
        let data = [-1., f32::NAN, 0.5, 3.];
        let stf = PreviewStf::default();
        for policy in [
            ComputePolicy::Cpu,
            ComputePolicy::Auto,
            ComputePolicy::Gpu(Some(usize::MAX)),
        ] {
            let result = Compute::new(policy).display_transfer(&data, stf).unwrap();
            assert_eq!(result.backend, Backend::Cpu);
            assert_eq!(result.values, [0., 0., 0.5, 1.]);
        }
        let result = Compute::new(ComputePolicy::Gpu(Some(usize::MAX)))
            .display_transfer(&[0.25, 0.5], stf)
            .unwrap();
        assert_eq!(result.backend, Backend::Cpu);
        assert_eq!(result.values, [0.25, 0.5]);
    }

    #[test]
    fn gpu_matches_cpu_or_falls_back() {
        eprintln!("Graphics adapters: {:#?}", adapters());
        let data: Vec<_> = (0..91_893)
            .map(|i| ((i * 7919 % 5003) as f32 - 800.) / 3600.)
            .collect();
        let stf = PreviewStf {
            shadows: 0.071,
            midtones: 0.347,
            highlights: 0.931,
        };
        let cpu = Compute::new(ComputePolicy::Cpu)
            .display_transfer(&data, stf)
            .unwrap();
        let preferred = Compute::new(ComputePolicy::Gpu(None))
            .display_transfer(&data, stf)
            .unwrap();
        assert_eq!(preferred.values.len(), cpu.values.len());
        let error = preferred
            .values
            .iter()
            .zip(&cpu.values)
            .map(|(gpu, cpu)| (gpu - cpu).abs())
            .fold(0f32, f32::max);
        eprintln!(
            "Selected backend: {:?}; MaxAbsErr: {error:e}",
            preferred.backend
        );
        assert!(preferred.values.iter().all(|v| v.is_finite()));
        assert!(error < 1e-4);
        if preferred.backend == Backend::Cpu {
            assert_eq!(preferred.values, cpu.values);
            eprintln!("Hardware execution unavailable; verified CPU fallback.");
        }
    }
}
