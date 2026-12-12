@group(0) @binding(0) var<storage, read> original: array<f32>;
@group(0) @binding(1) var<storage, read> second: array<f32>;
@group(0) @binding(2) var<storage, read> third: array<f32>;
@group(0) @binding(3) var<storage, read_write> result: array<f32>;
@group(0) @binding(4) var<storage, read> params: array<u32>;

fn parameter(i: u32) -> f32 {
    return bitcast<f32>(params[i]);
}

fn wrap(x: i32, period: i32) -> i32 {
    let n = u32(period);
    let magnitude = u32(abs(x)) % n;
    return i32(select(magnitude, (n - magnitude) % n, x < 0));
}

fn coordinate(x: i32, size: i32, mode: u32) -> i32 {
    if (x >= 0 && x < size) { return x; }
    if (mode == 0u || size == 1) { return clamp(x, 0, size - 1); }
    if (mode == 1u) {
        let p = i32(u32(select(x, -1 - x, x < 0)) % u32(2 * size));
        return min(p, 2 * size - 1 - p);
    }
    let period = 2 * (size - 1);
    let p = i32(u32(abs(x)) % u32(period));
    return min(p, period - p);
}

fn spline(site: i32, axis: i32, base: u32, stride: u32) -> f32 {
    let weights = array<f32, 5>(0.0625, 0.25, 0.375, 0.25, 0.0625);
    var value = 0.0;
    for (var k = 0; k < 5; k++) {
        let offset = f32(k - 2) * parameter(8u);
        let floor_offset = floor(offset);
        let f = offset - floor_offset;
        let a = u32(coordinate(site + i32(floor_offset), axis, 2u));
        let b = u32(coordinate(site + i32(floor_offset) + 1, axis, 2u));
        value += weights[k] * (original[base + a * stride] * (1.0 - f) + original[base + b * stride] * f);
    }
    return value;
}

fn gaussian(site: i32, axis: i32, base: u32, stride: u32) -> f32 {
    let radius = i32(params[8u]);
    let border = params[6u];
    var sum = 0.0;
    for (var k = -radius; k <= radius; k++) {
        let offset = u32(coordinate(site + k, axis, border));
        sum += original[base + offset * stride] * parameter(u32(k + radius) + 16u);
    }
    return sum;
}

fn box_filter(site: i32, axis: i32, base: u32, stride: u32) -> f32 {
    let radius = i32(params[8u]);
    let first = max(0, site - radius);
    let last = min(axis - 1, site + radius);
    var sum = f32(max(0, radius - site)) * original[base];
    sum += f32(max(0, site + radius - axis + 1)) * original[base + u32(axis - 1) * stride];
    for (var k = first; k <= last; k++) {
        sum += original[base + u32(k) * stride];
    }
    return sum / f32(2 * radius + 1);
}

fn custom_psf(x: i32, y: i32, w: i32, h: i32) -> f32 {
    var sum = 0.0;
    for (var k = 0u; k < params[8u]; k++) {
        let j = 16u + k * 3u;
        let dx = bitcast<i32>(params[j]);
        let dy = bitcast<i32>(params[j + 1u]);
        let tap = parameter(j + 2u);
        if (params[6u] == 0u) {
            let xx = coordinate(x - dx, w, 1u);
            let yy = coordinate(y - dy, h, 1u);
            sum += original[u32(yy * w + xx)] * tap;
        } else {
            let xs = vec2<i32>(wrap(x + dx, 2*w), wrap(2*w - 1 - x + dx, 2*w));
            let ys = vec2<i32>(wrap(y + dy, 2*h), wrap(2*h - 1 - y + dy, 2*h));
            for (var j_y = 0; j_y < 2; j_y++) {
                for (var j_x = 0; j_x < 2; j_x++) {
                    if (xs[j_x] < w && ys[j_y] < h) {
                        sum += original[u32(ys[j_y] * w + xs[j_x])] * tap;
                    }
                }
            }
        }
    }
    return sum;
}

fn smooth_weight(t: f32) -> f32 {
    return t*t*(3.0-2.0*t);
}

fn neighbor(x: i32, y: i32, channel: u32) -> f32 {
    let sx = u32(clamp(x, 0, i32(params[0u])-1));
    let sy = u32(clamp(y, 0, i32(params[1u])-1));
    return original[(sy*params[0u]+sx)*params[2u]+channel];
}

fn median_filter(x: i32, y: i32, channel: u32) -> f32 {
    let r = i32(params[8u]);
    var values: array<f32,49>;
    var count = 0u;
    for (var dy = -r; dy <= r; dy++) {
        for (var dx = -r; dx <= r; dx++) {
            let sample_value = neighbor(x+dx,y+dy,channel);
            var j = count;
            while (j > 0u) {
                if (values[j-1u] <= sample_value) { break; }
                values[j] = values[j-1u];
                j--;
            }
            values[j] = sample_value;
            count++;
        }
    }
    return values[count/2u];
}

@compute @workgroup_size(128)
fn main(@builtin(global_invocation_id) global: vec3<u32>) {
    let i = global.x + global.y * params[7u] * 128u;
    let width = params[0u];
    let height = params[1u];
    let channels = params[2u];
    if (i >= width * height * channels) { return; }
    let x = i32(i / channels % width);
    let y = i32(i / channels / width);
    let vertical = params[5u] != 0u;
    let site = select(x, y, vertical);
    let axis = i32(select(width, height, vertical));
    let stride = channels * select(1u, width, vertical);
    let base = i - u32(site) * stride;
    let a = original[i];
    switch params[4u] {
        case 0u: {
            result[i] = 0.2126 * original[3u*i] + 0.7152 * original[3u*i+1u] + 0.0722 * original[3u*i+2u];
        }
        case 1u: {
            let b = second[i/3u];
            let c = third[i/3u];
            var value = a;
            if (b != c) {
                if (params[6u] == 1u) {
                    if (b > 1e-8) { value *= clamp(c/b, 0.2, 4.0); }
                } else {
                    value = c;
                    if (abs(b) > 1e-10) { value = a * (c/b); }
                }
            }
            result[i] = value;
        }
        case 2u: { result[i] = spline(site, axis, base, stride); }
        case 3u: { result[i] = gaussian(site, axis, base, stride); }
        case 4u: { result[i] = box_filter(site, axis, base, stride); }
        case 5u: {
            let detail = second[i] - third[i];
            let added = sign(detail) * max(0.0, abs(detail) - parameter(9u));
            result[i] = a + parameter(8u) * added;
        }
        case 6u: { result[i] = a + parameter(8u) * second[i]; }
        case 7u: { result[i] = max(a, 1e-8); }
        case 8u: { result[i] = 1.0; }
        case 9u: { result[i] = a / max(second[i], 1e-8); }
        case 10u: {
            var factor = second[i];
            if (params[6u] != 0u) {
                if (third[i] > 1e-8) { factor /= third[i]; } else { factor = 1.0; }
            }
            if (params[5u] != 0u) { factor = clamp(factor, 0.5, 2.0); }
            result[i] = a * factor;
        }
        case 11u: { result[i] = custom_psf(x, y, i32(width), i32(height)); }
        case 12u: { result[i] = smooth_weight(clamp((a - 0.006) / 0.024, 0.0, 1.0)); }
        case 13u: {
            let mask = select(1.0, third[i], params[6u] != 0u);
            result[i] = a + parameter(8u) * mask * (second[i] - a);
        }
        case 14u: {
            let b = second[i];
            var gain = parameter(8u);
            if (params[6u] == 2u) {
                let t = smooth_weight(clamp(0.5 + (b - parameter(10u)) / parameter(11u), 0.0, 1.0));
                gain += t * (parameter(9u) - gain);
            }
            var value = a + gain * (a - b);
            if (params[6u] == 0u) { value = max(0.0, value); }
            result[i] = value;
        }
        case 16u: {
            var sum = parameter(8u);
            for (var k=0u; k<25u; k++) {
                sum += parameter(16u+k)*neighbor(x+i32(k%5u)-2,y+i32(k/5u)-2,i%channels);
            }
            result[i] = clamp(sum,0.0,1.0);
        }
        case 17u: {
            let m = median_filter(x,y,i%channels);
            result[i] = select(m,a,params[6u]!=0u && abs(a-m)<=parameter(9u));
        }
        case 18u: {
            let r = i32(params[8u]);
            let range = parameter(9u);
            var k = 16u;
            var weighted = 0.0;
            var total = 0.0;
            for (var dy = -r; dy <= r; dy++) {
                for (var dx = -r; dx <= r; dx++) {
                    let n = neighbor(x+dx,y+dy,i%channels);
                    let delta = n-a;
                    let w = parameter(k)*exp(range*delta*delta);
                    total += w;
                    weighted += w*n;
                    k++;
                }
            }
            result[i] = weighted/total;
        }
        case 19u: { result[i] = select(a-second[i/3u],0.0,i%3u==1u); }
        case 20u: {
            let l = second[i/3u];
            if (i%3u==1u) { result[i] = l-(0.2126*original[i-1u]+0.0722*original[i+1u])/0.7152; }
            else { result[i] = l+a; }
        }
        case 22u: {
            var mask = 1.0;
            if ((params[6u] & 2u) != 0u) {
                let d = vec2<f32>(f32(x)-parameter(8u),f32(y)-parameter(9u));
                let sn = parameter(12u);
                let cs = parameter(13u);
                let uv = vec2<f32>(dot(d,vec2<f32>(cs,sn)),dot(d,vec2<f32>(sn,-cs)));
                let r = vec2<f32>(parameter(10u),parameter(11u));
                mask = clamp(0.5+((1.0-length(uv/r))*min(r.x,r.y)-parameter(14u))/parameter(15u),0.0,1.0);
            }
            if ((params[6u] & 1u) != 0u) {mask=1.0-mask;}
            let s = second[i];
            let lo = clamp(a,0.0,1.0);
            let hi = clamp(s,0.0,1.0);
            var value = s;
            switch params[5u] {
                case 1u: {value=1.0-(1.0-lo)*(1.0-hi);}
                case 2u: {value=lo*hi;}
                case 3u: {value=select(1.0-2.0*(1.0-lo)*(1.0-hi),2.0*lo*hi,lo<0.5);}
                case 4u: {value=(1.0-2.0*hi)*lo*lo+2.0*hi*lo;}
                case 5u: {value=max(a,s);}
                case 6u: {value=min(a,s);}
                case 7u: {value=a+s;}
                case 8u: {value=abs(a-s);}
                default: {}
            }
            result[i]=mix(a,value,parameter(16u)*mask);
        }
        case 21u: { result[i] = parameter(9u)*(second[i/3u]+parameter(8u)*(a-third[i/3u])); }
        default: {
            let delta = vec2<f32>(f32(x) - parameter(8u), f32(y) - parameter(9u));
            let sin_p = parameter(12u);
            let cos_p = parameter(13u);
            let rotated = vec2<f32>(dot(delta, vec2<f32>(cos_p, sin_p)), dot(delta, vec2<f32>(sin_p, -cos_p)));
            let radii = vec2<f32>(parameter(10u), parameter(11u));
            let rho = length(rotated / radii);
            let t = clamp(((1.0 - rho) * min(radii.x, radii.y) - parameter(14u)) / parameter(15u), 0.0, 1.0);
            result[i] = mix(a, second[i], smooth_weight(t));
        }
    }
}
