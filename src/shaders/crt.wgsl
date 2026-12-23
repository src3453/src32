struct CrtParams {
    // xy: raster size, zw: source grid origin (raster px).
    geometry: vec4<f32>,
    // xy: raster px per source pixel, zw: viewport size (physical px).
    pitch_out: vec4<f32>,
    // scanline strength, beam sigma min, beam sigma max, mask strength.
    beam: vec4<f32>,
    // mask type, curvature, bloom, brightness.
    look: vec4<f32>,
    // encode sRGB (0/1), vignette, unused, unused.
    output: vec4<f32>,
};

@group(0) @binding(0) var raster_texture: texture_2d<f32>;
@group(0) @binding(1) var linear_sampler: sampler;
@group(0) @binding(2) var bloom_texture: texture_2d<f32>;
@group(0) @binding(3) var<uniform> crt: CrtParams;

fn warp(uv: vec2<f32>) -> vec2<f32> {
    let k = crt.look.y;
    var c = uv * 2.0 - 1.0;
    c = c * vec2<f32>(1.0 + c.y * c.y * k, 1.0 + c.x * c.x * k * 1.3333333);
    return c * 0.5 + 0.5;
}

// Linear-light colour of source pixel (ix, iy) of the current mode's grid.
// Cells outside the raster clamp to its edge, which is the border colour.
fn fetch(ix: f32, iy: f32) -> vec3<f32> {
    let p = crt.geometry.zw + (vec2<f32>(ix, iy) + 0.5) * crt.pitch_out.xy;
    let max_texel = vec2<i32>(crt.geometry.xy) - vec2<i32>(1, 1);
    let t = clamp(vec2<i32>(floor(p)), vec2<i32>(0, 0), max_texel);
    return textureLoad(raster_texture, t, 0).rgb;
}

fn lanczos2(x: f32) -> f32 {
    let ax = abs(x);
    if (ax < 1e-4) {
        return 1.0;
    }
    if (ax >= 2.0) {
        return 0.0;
    }
    let pi_x = 3.14159265 * ax;
    return 2.0 * sin(pi_x) * sin(pi_x * 0.5) / (pi_x * pi_x);
}

// One scanline, horizontally resampled with an anti-ringing Lanczos2.
fn scanline_color(gx: f32, iy: f32) -> vec3<f32> {
    let x = gx - 0.5;
    let x0 = floor(x);
    let f = x - x0;
    let a = fetch(x0 - 1.0, iy);
    let b = fetch(x0, iy);
    let c = fetch(x0 + 1.0, iy);
    let d = fetch(x0 + 2.0, iy);
    let wa = lanczos2(f + 1.0);
    let wb = lanczos2(f);
    let wc = lanczos2(1.0 - f);
    let wd = lanczos2(2.0 - f);
    let sum = (a * wa + b * wb + c * wc + d * wd) / (wa + wb + wc + wd);
    return clamp(sum, min(b, c), max(b, c));
}

// Gaussian beam whose width grows with brightness (per channel), normalised
// so a fully lit line keeps its average energy.
fn beam(color: vec3<f32>, distance: f32) -> vec3<f32> {
    let sigma = mix(vec3<f32>(crt.beam.y), vec3<f32>(crt.beam.z), sqrt(color));
    let x = vec3<f32>(distance) / sigma;
    return color * exp(-0.5 * x * x) / (sigma * 2.5066283);
}

fn triad(i: i32, dark: f32, light: f32) -> vec3<f32> {
    var m = vec3<f32>(dark);
    m[i] = light;
    return m;
}

fn phosphor_mask(pos: vec2<f32>) -> vec3<f32> {
    let kind = i32(crt.look.x + 0.5);
    let s = crt.beam.w;
    let dark = 1.0 - s;
    let light = 1.0 + s;
    let column = i32(floor(pos.x)) % 3;
    if (kind == 1) {
        // Aperture grille: vertical RGB stripes.
        return triad(column, dark, light);
    }
    if (kind == 2) {
        // Slot mask: RGB triads with staggered horizontal gaps.
        let group = i32(floor(pos.x / 3.0));
        let row = (i32(floor(pos.y)) + (group & 1) * 2) % 4;
        if (row == 3) {
            return vec3<f32>(dark);
        }
        return triad(column, dark, light);
    }
    if (kind == 3) {
        // Shadow mask: dot triads shifted on every row.
        let shifted = i32(floor(pos.x) + floor(pos.y) * 3.0);
        return triad(shifted % 3, dark, light);
    }
    return vec3<f32>(1.0);
}

fn encode_srgb(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(c, vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    let uv = warp(in.uv);
    let src_size = crt.geometry.xy;
    let pitch = crt.pitch_out.xy;
    let out_size = crt.pitch_out.zw;

    // Source-grid coordinates of this output pixel.
    let g = (uv * src_size - crt.geometry.zw) / pitch;
    let ly = g.y - 0.5;
    let l0 = floor(ly);
    let f = ly - l0;
    let c0 = scanline_color(g.x, l0);
    let c1 = scanline_color(g.x, l0 + 1.0);
    // Without beams, blend lines over a short window so curved edges stay
    // anti-aliased while lines remain sharp.
    let flat_color = mix(c0, c1, smoothstep(0.3, 0.7, f));
    let beam_color = beam(c0, f) + beam(c1, 1.0 - f);

    // Fade the beam out when one source line covers too few output pixels
    // to draw it without moire (e.g. the 480-line mode in a small window).
    let line_px = out_size.y * pitch.y / src_size.y;
    let strength = crt.beam.x * smoothstep(1.5, 3.0, line_px);
    var color = mix(flat_color, beam_color, strength);

    color = color * phosphor_mask(in.position.xy) * crt.look.w;
    let bloom = textureSampleLevel(bloom_texture, linear_sampler, uv, 0.0).rgb;
    color = color + bloom * crt.look.z;

    // Vignette and a rounded, anti-aliased tube edge.
    let v = clamp(16.0 * uv.x * uv.y * (1.0 - uv.x) * (1.0 - uv.y), 0.0, 1.0);
    color = color * mix(1.0, pow(v, 0.25), crt.output.y);
    let radius = min(out_size.x, out_size.y) * clamp(crt.look.y * 1.5, 0.0, 0.08);
    let q = abs(uv - 0.5) * out_size - (out_size * 0.5 - vec2<f32>(radius));
    let dist = length(max(q, vec2<f32>(0.0))) + min(max(q.x, q.y), 0.0) - radius;
    color = color * clamp(0.5 - dist, 0.0, 1.0);

    color = clamp(color, vec3<f32>(0.0), vec3<f32>(1.0));
    if (crt.output.x > 0.5) {
        color = encode_srgb(color);
    }
    return vec4<f32>(color, 1.0);
}
