@group(0) @binding(0) var<storage, read> pixels: array<f32>;
@group(0) @binding(1) var<storage, read_write> accum: array<vec4<f32>>;
@group(0) @binding(2) var<storage, read_write> output_image: array<f32>;
@group(0) @binding(3) var<storage, read> config: array<u32>;
@group(0) @binding(4) var<storage, read> edge_samples: array<vec4<u32>>;
@group(0) @binding(5) var<storage, read_write> ambiguity: array<atomic<u32>>;

struct Disk {
    center: vec2<f32>,
    radii: vec2<f32>,
    pa: vec2<f32>,
    latitude: vec2<f32>,
}

fn parameter(i: u32) -> f32 { return bitcast<f32>(config[i]); }

fn disk(i: u32) -> Disk {
    return Disk(vec2(parameter(i),parameter(i+1u)),vec2(parameter(i+2u),parameter(i+3u)),
        vec2(parameter(i+4u),parameter(i+5u)),vec2(parameter(i+6u),parameter(i+7u)));
}

fn plane(d: Disk, uv: vec2<f32>) -> vec2<f32> {
    let r = uv * d.radii;
    return d.center + vec2(r.x*d.pa.x+r.y*d.pa.y,r.x*d.pa.y-r.y*d.pa.x);
}

fn contains(point: vec2<f32>) -> bool {
    return all(point >= vec2(0.0)) && all(point <= vec2<f32>(f32(config[3u]-1u),f32(config[4u]-1u)));
}

fn near_edge(point:vec2<f32>,margin:f32) -> bool {
    let extent=vec2(f32(config[3u]-1u),f32(config[4u]-1u));
    if (any(point < vec2(-margin)) || any(point > extent+vec2(margin))) { return false; }
    let distance=min(abs(point),abs(point-extent));
    return min(distance.x,distance.y)<=margin;
}

fn reference_sky(i:u32, point:vec2<f32>) -> vec3<f32> {
    let count=config[15u];
    if (count>0u && near_edge(point,2.0*parameter(14u))) {
        var first=0u;
        var end=count;
        while (first<end) {
            let middle=(first+end)/2u;
            if (edge_samples[middle].x<i) { first=middle+1u; }
            else { end=middle; }
        }
        if (first<count && edge_samples[first].x==i) {
            return bitcast<vec3<f32>>(edge_samples[first].yzw);
        }
    }
    if (contains(point)) { return sample_pixel(point); }
    return vec3(0.0);
}

fn read_pixel(x: i32, y: i32) -> vec3<f32> {
    let w = i32(config[3u]);
    let h = i32(config[4u]);
    let channels = config[2u];
    let i = u32(clamp(y,0,h-1)*w+clamp(x,0,w-1))*channels;
    if (channels == 1u) { return vec3(pixels[i],0.0,0.0); }
    return vec3(pixels[i],pixels[i+1u],pixels[i+2u]);
}

fn cubic_weights(t: f32) -> vec4<f32> {
    let t2 = t*t;
    let t3 = t2*t;
    return vec4(-0.5*t+t2-0.5*t3,1.0-2.5*t2+1.5*t3,0.5*t+2.0*t2-1.5*t3,-0.5*t2+0.5*t3);
}

fn sample_pixel(point: vec2<f32>) -> vec3<f32> {
    let ix = i32(point.x);
    let iy = i32(point.y);
    let frac = fract(point);
    let a = read_pixel(ix,iy);
    if (all(frac == vec2(0.0))) { return a; }
    let b = read_pixel(ix+1,iy);
    let c = read_pixel(ix,iy+1);
    let d = read_pixel(ix+1,iy+1);
    let wx = cubic_weights(frac.x);
    let wy = cubic_weights(frac.y);
    var total = vec3(0.0);
    for (var j = 0i; j < 4; j++) {
        var line = vec3(0.0);
        for (var i = 0i; i < 4; i++) { line += wx[i]*read_pixel(ix+i-1,iy+j-1); }
        total += wy[j]*line;
    }
    return clamp(total,min(min(a,b),min(c,d)),max(max(a,b),max(c,d)));
}

@compute @workgroup_size(8,8)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
    let finish = config[9u] == 1u;
    let width = select(config[7u],config[0u],finish);
    let height = select(config[8u],config[1u],finish);
    if (gid.x >= width || gid.y >= height) { return; }
    let x = gid.x + select(config[5u],0u,finish);
    let y = gid.y + select(config[6u],0u,finish);
    let i = y*config[0u]+x;
    let canvas = disk(16u);
    let frame = disk(24u);
    let delta = vec2(f32(x),f32(y)) - canvas.center;
    let uv = vec2(delta.x*canvas.pa.x+delta.y*canvas.pa.y,delta.x*canvas.pa.y-delta.y*canvas.pa.x)/canvas.radii;
    if (finish) {
        let position = plane(frame,uv);
        var sky = reference_sky(i,position);
        var sum = vec4(0.0);
        if (x>=config[5u] && y>=config[6u] && x-config[5u]<config[7u] && y-config[6u]<config[8u]) {
            sum = accum[(y-config[6u])*config[7u]+x-config[5u]];
        }
        if (sum.w > 0.0) {
            let weight = clamp((1.0-length(uv))*canvas.radii.x/4.0,0.0,1.0);
            sky = mix(sky,sum.xyz/sum.w,weight);
        }
        let j = i*config[2u];
        output_image[j] = sky.x;
        if (config[2u] == 3u) {
            output_image[j+1u] = sky.y;
            output_image[j+2u] = sky.z;
        }
        return;
    }
    let zz = 1.0-uv.x*uv.x-uv.y*uv.y;
    if (zz < 0.0) { return; }
    let depth = sqrt(zz);
    let sy = uv.y*canvas.latitude.x+depth*canvas.latitude.y;
    let sz = depth*canvas.latitude.x-uv.y*canvas.latitude.y;
    let rx = uv.x*parameter(10u)-sz*parameter(11u);
    let rz = uv.x*parameter(11u)+sz*parameter(10u);
    let visible = sy*frame.latitude.y+rz*frame.latitude.x;
    if (visible <= 0.0) { return; }
    let position = plane(frame,vec2(rx,sy*frame.latitude.x-rz*frame.latitude.y));
    // Do not guess which pixels contribute when f32 could put the projected
    // point on the wrong side of a hard sensor crop. The host reads this bit
    // alongside the final output and replays the inputs on the f64 CPU path.
    if (near_edge(position,parameter(14u)/max(depth,0.05))) {
        atomicOr(&ambiguity[0],1u);
    }
    if (!contains(position)) { return; }
    let weight = parameter(12u)*visible*visible;
    let ld = parameter(13u);
    let correction = (ld+(1.0-ld)*depth)/(ld+(1.0-ld)*min(visible,1.0));
    accum[gid.y*config[7u]+gid.x] += vec4(weight*sample_pixel(position)*correction,weight);
}
