// A workgroup processes a complete radix-2 line. A tile is transformed
// horizontally and vertically, weighted in frequency space, then inverted.
@group(0) @binding(0) var<storage, read> image: array<f32>;
@group(0) @binding(1) var<storage, read> spectrum: array<vec2<f32>>;
@group(0) @binding(2) var<storage, read_write> transformed: array<vec2<f32>>;
@group(0) @binding(3) var<storage, read_write> output_image: array<f32>;
@group(0) @binding(4) var<storage, read> response: array<f32>;
@group(0) @binding(5) var<storage, read> params: array<u32>;
@group(0) @binding(6) var<storage, read> twiddle: array<vec2<f32>>;

const side = 256u;
const core_size = 192u;
const pad = 32u;
const area = side * side;
var<workgroup> line: array<vec2<f32>, 256>;

fn reflect(x: i32, n: i32) -> u32 {
    if (n == 1) { return 0u; }
    let period = 2 * (n - 1);
    let p = i32(u32(abs(x)) % u32(period));
    return u32(min(p, period - p));
}

fn complex_mul(a: vec2<f32>, b: vec2<f32>) -> vec2<f32> {
    return vec2<f32>(a.x*b.x - a.y*b.y, a.x*b.y + a.y*b.x);
}

@compute @workgroup_size(128)
fn main(@builtin(workgroup_id) group: vec3<u32>, @builtin(local_invocation_index) index: u32) {
    let width = params[0u];
    let height = params[1u];
    let tile_cols = params[2u];
    let tile = params[3u] + group.y;
    let phase = params[4u];
    let tile_x = tile % tile_cols * core_size;
    let tile_y = tile / tile_cols * core_size;
    let vertical = (phase % 2u) == 1u;
    let inverse = phase >= 2u;
    let tile_offset = group.y * area;
    for (var k = 0u; k < 2u; k++) {
        let item = index + 128u*k;
        let reversed = reverseBits(item) >> 24u;
        let x = select(reversed, group.x, vertical);
        let y = select(group.x, reversed, vertical);
        let i = y * side + x;
        var value = vec2<f32>(0.0);
        if (phase == 0u) {
            let sy = reflect(i32(tile_y + y) - i32(pad), i32(height));
            let sx = reflect(i32(tile_x + x) - i32(pad), i32(width));
            value.x = image[sy*width+sx];
        } else {
            value = spectrum[tile_offset+i];
            if (phase == 2u) { value *= response[i]; }
        }
        line[item] = value;
    }
    workgroupBarrier();
    for (var half = 1u; half < side; half <<= 1u) {
        let j = index % half;
        let start = (index / half) * half * 2u + j;
        var w = twiddle[j * (side / (half * 2u))];
        if (inverse) { w.y = -w.y; }
        let a = line[start];
        let b = complex_mul(line[start + half], w);
        line[start] = a + b;
        line[start + half] = a - b;
        workgroupBarrier();
    }
    for (var k = 0u; k < 2u; k++) {
        let item = index + 128u*k;
        let x = select(item, group.x, vertical);
        let y = select(group.x, item, vertical);
        if (phase < 3u) {
            transformed[tile_offset + y*side + x] = line[item];
        } else if (x >= pad && x < pad + core_size && y >= pad && y < pad + core_size) {
            let dx = tile_x + x - pad;
            let dy = tile_y + y - pad;
            if (dx < width && dy < height) {
                output_image[dy * width + dx] = line[item].x / f32(area);
            }
        }
    }
}
