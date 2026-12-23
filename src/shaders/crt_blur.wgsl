struct BlurParams {
    // xy: one tap step along the blur direction (uv units).
    step: vec4<f32>,
};

@group(0) @binding(0) var src_tex: texture_2d<f32>;
@group(0) @binding(1) var src_sampler: sampler;
@group(0) @binding(2) var<uniform> blur: BlurParams;

fn tap(uv: vec2<f32>) -> vec3<f32> {
    return textureSampleLevel(src_tex, src_sampler, uv, 0.0).rgb;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    let d = blur.step.xy;
    var c = tap(in.uv) * 0.2270270270;
    c += (tap(in.uv + d) + tap(in.uv - d)) * 0.1945945946;
    c += (tap(in.uv + d * 2.0) + tap(in.uv - d * 2.0)) * 0.1216216216;
    c += (tap(in.uv + d * 3.0) + tap(in.uv - d * 3.0)) * 0.0540540541;
    c += (tap(in.uv + d * 4.0) + tap(in.uv - d * 4.0)) * 0.0162162162;
    return vec4<f32>(c, 1.0);
}
