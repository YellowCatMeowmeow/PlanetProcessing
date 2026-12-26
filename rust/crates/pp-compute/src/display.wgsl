struct Params {
    shadows: f32,
    midtones: f32,
    highlights: f32,
    count: u32,
}

@group(0) @binding(0) var<storage, read> source: array<f32>;
@group(0) @binding(1) var<storage, read_write> display_values: array<f32>;
@group(0) @binding(2) var<uniform> params: Params;

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3<u32>) {
    if id.x >= params.count { return; }
    let x = clamp((source[id.x] - params.shadows) / (params.highlights - params.shadows), 0.0, 1.0);
    if x == 0.0 || x == 1.0 || params.midtones == 0.5 {
        display_values[id.x] = x;
    } else {
        display_values[id.x] = (1.0 - params.midtones) * x / (params.midtones + (1.0 - 2.0 * params.midtones) * x);
    }
}
