//! WGSL JIT recompiler for VPU v2 shader programs (doc/spec_VPU.md §11).
//!
//! This is the approximate GPU path of `doc/plan_VPU_wgsl_recompiler.md`: the
//! VS and FS programs are translated to WGSL instruction by instruction and
//! compiled the first time a program pair is drawn (just in time), then cached.
//! The vertex stage, the rasterizer (viewport, 1/16-pixel snap, top-left rule,
//! perspective-correct varyings) and the fragment stage all run as compute
//! shaders; results are read back into VRAM. No hardware rasterizer or sampler
//! is used.
//!
//! The reference remains the software implementation in `fmath.rs`,
//! `shader.rs`, `pipeline.rs` and `texture.rs` (and the FPGA). GPU results are
//! expected to differ by a few ULP; only the fast path is provided.
//!
//! Enable with `CPT32_VPU_GPU=1` (or `Vpu::set_gpu`). If no adapter is
//! available or validation fails, the caller falls back to the CPU pipeline
//! before anything was drawn, so command semantics do not change.

use std::collections::HashMap;
use std::fmt::Write as _;
#[cfg(test)]
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{LazyLock, Mutex};

use super::fmath;
use super::pipeline::{self, Coverage, DrawState, RasterStats};
use super::shader::{self, ATTRIBUTES, Bank, CONSTANTS, Cond, Instr, Op, Precision, Program, SAMPLERS, Stage, Src};
use super::texture::{SamplerMode, Texture, Wrap};
use super::vpu::Target;

const COMPONENTS: [&str; 4] = ["x", "y", "z", "w"];
const WORKGROUP: u32 = 64;
/// One clipped vertex in the GPU triangle buffer: position plus 8 varyings.
const VERTEX_VECS: usize = 1 + shader::VARYINGS;
const TRIANGLE_VECS: usize = 3 * VERTEX_VECS;

// ---- WGSL emission ---------------------------------------------------------

fn hash_source(source: &str) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    for b in source.bytes() {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x100_0000_01b3);
    }
    h
}

/// Helpers shared by the VS and the raster module.
const COMMON_HELPERS: &str = r#"
fn ftz1(x: f32) -> f32 {
    let b = bitcast<u32>(x);
    let denormal = (b & 0x7f800000u) == 0u && (b & 0x007fffffu) != 0u;
    return select(x, bitcast<f32>(b & 0x80000000u), denormal);
}

fn ftz4(v: vec4<f32>) -> vec4<f32> {
    return vec4<f32>(ftz1(v.x), ftz1(v.y), ftz1(v.z), ftz1(v.w));
}

fn sat1(x: f32) -> f32 {
    return select(clamp(x, 0.0, 1.0), 0.0, x != x);
}

fn sat4(v: vec4<f32>) -> vec4<f32> {
    return vec4<f32>(sat1(v.x), sat1(v.y), sat1(v.z), sat1(v.w));
}

fn unorm8(x: f32) -> u32 {
    let v = select(clamp(x, 0.0, 1.0), 0.0, x != x);
    return u32(floor(v * 255.0 + 0.5));
}

// FP16 precision mode (spec §11.4): round the significand to 10 bits, then a
// signed zero below 2^-14 and a signed infinity above 2^15. The value stays
// binary32.
fn r16(x: f32) -> f32 {
    let b = bitcast<u32>(x);
    let sign = b & 0x80000000u;
    let mag = b & 0x7fffffffu;
    if (mag >= 0x7f800000u) {
        return x;
    }
    if (mag < 0x00800000u) {
        return bitcast<f32>(sign);
    }
    var e = (mag >> 23u) & 0xffu;
    var m = mag & 0x007fffffu;
    m = m + 0x00001000u + ((m >> 13u) & 1u);
    if (m >= 0x00800000u) {
        m = m - 0x00800000u;
        e = e + 1u;
    }
    m = m & 0x007fe000u;
    let exp = i32(e) - 127;
    if (exp < -14) {
        return bitcast<f32>(sign);
    }
    if (exp > 15) {
        return bitcast<f32>(sign | 0x7f800000u);
    }
    return bitcast<f32>(sign | (e << 23u) | m);
}

fn r16_4(v: vec4<f32>) -> vec4<f32> {
    return vec4<f32>(r16(v.x), r16(v.y), r16(v.z), r16(v.w));
}

fn rcp1(x: f32) -> f32 {
    return 1.0 / x;
}

fn rsq1(x: f32) -> f32 {
    return 1.0 / sqrt(abs(x));
}

fn dp3(a: vec4<f32>, b: vec4<f32>) -> f32 {
    return (a.x * b.x + a.y * b.y) + a.z * b.z;
}

fn dp4(a: vec4<f32>, b: vec4<f32>) -> f32 {
    return ((a.x * b.x + a.y * b.y) + a.z * b.z) + a.w * b.w;
}

// H flag (v2.1 §11.11): round sources and results like the FP16 mode.
fn rh4(v: vec4<f32>) -> vec4<f32> { return r16_4(ftz4(v)); }
fn wrh(x: f32) -> f32 { return r16(ftz1(x)); }
fn wrh4(v: vec4<f32>) -> vec4<f32> { return r16_4(ftz4(v)); }
fn wrhs(x: f32) -> f32 { return r16(sat1(ftz1(x))); }
fn wrhs4(v: vec4<f32>) -> vec4<f32> { return r16_4(sat4(ftz4(v))); }

// Packed binary16 (v2.1 §11.12), approximate on the GPU path.
fn h2f(h: u32) -> f32 {
    let sign = (h & 0x8000u) << 16u;
    let e = (h >> 10u) & 0x1fu;
    let m = h & 0x3ffu;
    if (e == 0u) {
        return bitcast<f32>(sign);
    }
    if (e == 31u) {
        return bitcast<f32>(sign | 0x7f800000u | (m << 13u));
    }
    return bitcast<f32>(sign | ((e + 112u) << 23u) | (m << 13u));
}

fn h2f_exact(h: u32) -> f32 {
    let sign = (h & 0x8000u) << 16u;
    let e = (h >> 10u) & 0x1fu;
    let m = h & 0x3ffu;
    if (e == 0u) {
        let v = f32(m) * 0.000000059604644775390625;
        return select(v, -v, sign != 0u);
    }
    if (e == 31u) {
        return bitcast<f32>(sign | 0x7f800000u | (m << 13u));
    }
    return bitcast<f32>(sign | ((e + 112u) << 23u) | (m << 13u));
}

fn f2h(x: f32) -> u32 {
    let b = bitcast<u32>(x);
    if ((b & 0x7fffffffu) > 0x7f800000u) {
        return 0x7e00u;
    }
    let r = r16(x);
    let rb = bitcast<u32>(r);
    let sign = (rb >> 16u) & 0x8000u;
    let mag = rb & 0x7fffffffu;
    if (mag >= 0x7f800000u) {
        return sign | 0x7c00u;
    }
    if (mag == 0u) {
        return sign;
    }
    let e = ((mag >> 23u) & 0xffu) - 112u;
    let m = (mag >> 13u) & 0x3ffu;
    return sign | (e << 10u) | m;
}

fn pdaz_word(w: u32) -> u32 {
    let hi = select(w >> 16u, (w >> 16u) & 0x8000u, ((w >> 16u) & 0x7c00u) == 0u);
    let lo = select(w & 0xffffu, w & 0x8000u, (w & 0x7c00u) == 0u);
    return (hi << 16u) | lo;
}

fn pdazv(v: vec4<f32>) -> vec4<f32> {
    let w = bitcast<vec4<u32>>(v);
    return bitcast<vec4<f32>>(vec4<u32>(pdaz_word(w.x), pdaz_word(w.y), pdaz_word(w.z), pdaz_word(w.w)));
}

fn half_pair2(a: u32, b: u32, op: u32) -> u32 {
    let ah = a >> 16u;
    let al = a & 0xffffu;
    let bh = b >> 16u;
    let bl = b & 0xffffu;
    var hi = ah;
    var lo = al;
    if (op == 0u) {
        hi = f2h(h2f(ah) + h2f(bh));
        lo = f2h(h2f(al) + h2f(bl));
    } else if (op == 1u) {
        hi = f2h(h2f(ah) * h2f(bh));
        lo = f2h(h2f(al) * h2f(bl));
    } else if (op == 2u) {
        hi = select(ah, bh, h2f(bh) < h2f(ah) || h2f(ah) != h2f(ah));
        lo = select(al, bl, h2f(bl) < h2f(al) || h2f(al) != h2f(al));
    } else if (op == 3u) {
        hi = select(ah, bh, h2f(bh) > h2f(ah) || h2f(ah) != h2f(ah));
        lo = select(al, bl, h2f(bl) > h2f(al) || h2f(al) != h2f(al));
    } else {
        hi = select(0u, 0x3c00u, h2f(ah) < h2f(bh));
        lo = select(0u, 0x3c00u, h2f(al) < h2f(bl));
    }
    return (hi << 16u) | lo;
}

fn half_pair3(a: u32, b: u32, c: u32, op: u32) -> u32 {
    let ah = a >> 16u;
    let al = a & 0xffffu;
    let bh = b >> 16u;
    let bl = b & 0xffffu;
    let ch = c >> 16u;
    let cl = c & 0xffffu;
    var hi = ah;
    var lo = al;
    if (op == 0u) {
        let ph = f2h(h2f(ah) * h2f(bh));
        let pl = f2h(h2f(al) * h2f(bl));
        hi = f2h(h2f(ph) + h2f(ch));
        lo = f2h(h2f(pl) + h2f(cl));
    } else {
        hi = select(ch, bh, h2f(ah) < 0.0);
        lo = select(cl, bl, h2f(al) < 0.0);
    }
    return (hi << 16u) | lo;
}

fn pv2(a: vec4<f32>, b: vec4<f32>, op: u32) -> vec4<f32> {
    return bitcast<vec4<f32>>(vec4<u32>(
        half_pair2(bitcast<u32>(a.x), bitcast<u32>(b.x), op),
        half_pair2(bitcast<u32>(a.y), bitcast<u32>(b.y), op),
        half_pair2(bitcast<u32>(a.z), bitcast<u32>(b.z), op),
        half_pair2(bitcast<u32>(a.w), bitcast<u32>(b.w), op),
    ));
}

fn pv3(a: vec4<f32>, b: vec4<f32>, c: vec4<f32>, op: u32) -> vec4<f32> {
    return bitcast<vec4<f32>>(vec4<u32>(
        half_pair3(bitcast<u32>(a.x), bitcast<u32>(b.x), bitcast<u32>(c.x), op),
        half_pair3(bitcast<u32>(a.y), bitcast<u32>(b.y), bitcast<u32>(c.y), op),
        half_pair3(bitcast<u32>(a.z), bitcast<u32>(b.z), bitcast<u32>(c.z), op),
        half_pair3(bitcast<u32>(a.w), bitcast<u32>(b.w), bitcast<u32>(c.w), op),
    ));
}

fn fixv(v: vec4<f32>, absolute: bool, negative: bool) -> vec4<f32> {
    var w = bitcast<vec4<u32>>(v);
    if (absolute) { w = w & vec4<u32>(0x7fff7fffu); }
    if (negative) { w = w ^ vec4<u32>(0x80008000u); }
    return bitcast<vec4<f32>>(w);
}

fn hsat_word(w: u32) -> u32 {
    let hi = select(f2h(clamp(h2f(w >> 16u), 0.0, 1.0)), 0u, h2f(w >> 16u) != h2f(w >> 16u));
    let lo = select(f2h(clamp(h2f(w & 0xffffu), 0.0, 1.0)), 0u, h2f(w & 0xffffu) != h2f(w & 0xffffu));
    return (hi << 16u) | lo;
}

fn hsatv(v: vec4<f32>) -> vec4<f32> {
    let w = bitcast<vec4<u32>>(v);
    return bitcast<vec4<f32>>(vec4<u32>(hsat_word(w.x), hsat_word(w.y), hsat_word(w.z), hsat_word(w.w)));
}

fn pkh(a: vec4<f32>, b: vec4<f32>) -> vec4<f32> {
    let w0 = (f2h(a.x) << 16u) | f2h(a.y);
    let w1 = (f2h(a.z) << 16u) | f2h(a.w);
    let w2 = (f2h(b.x) << 16u) | f2h(b.y);
    let w3 = (f2h(b.z) << 16u) | f2h(b.w);
    return bitcast<vec4<f32>>(vec4<u32>(w0, w1, w2, w3));
}

fn uph0(a: vec4<f32>) -> vec4<f32> {
    let w0 = bitcast<u32>(a.x);
    let w1 = bitcast<u32>(a.y);
    return vec4<f32>(h2f_exact(w0 >> 16u), h2f_exact(w0 & 0xffffu), h2f_exact(w1 >> 16u), h2f_exact(w1 & 0xffffu));
}

fn uph1(a: vec4<f32>) -> vec4<f32> {
    let w0 = bitcast<u32>(a.z);
    let w1 = bitcast<u32>(a.w);
    return vec4<f32>(h2f_exact(w0 >> 16u), h2f_exact(w0 & 0xffffu), h2f_exact(w1 >> 16u), h2f_exact(w1 & 0xffffu));
}

// 8-bit RGBA arithmetic (v2.1 §11.13), exact on the GPU path.
fn bmul8(a: u32, b: u32) -> u32 {
    let t = a * b + 128u;
    return (t + (t >> 8u)) >> 8u;
}

fn byte2(a: u32, b: u32, op: u32) -> u32 {
    var out = 0u;
    for (var i = 0u; i < 4u; i = i + 1u) {
        let sh = i * 8u;
        let x = (a >> sh) & 0xffu;
        let y = (b >> sh) & 0xffu;
        var v = x;
        if (op == 0u) { v = bmul8(x, y); }
        else if (op == 1u) { v = min(255u, x + y); }
        else if (op == 2u) { v = x - min(x, y); }
        else if (op == 3u) { v = min(x, y); }
        else if (op == 4u) { v = max(x, y); }
        out = out | (v << sh);
    }
    return out;
}

fn byte3(a: u32, b: u32, c: u32, op: u32) -> u32 {
    var out = 0u;
    for (var i = 0u; i < 4u; i = i + 1u) {
        let sh = i * 8u;
        let x = (a >> sh) & 0xffu;
        let y = (b >> sh) & 0xffu;
        let z = (c >> sh) & 0xffu;
        var v = x;
        if (op == 0u) { v = min(255u, bmul8(x, z) + bmul8(y, 255u - z)); }
        else { v = min(255u, bmul8(x, y) + z); }
        out = out | (v << sh);
    }
    return out;
}

fn c8v2(a: vec4<f32>, b: vec4<f32>, op: u32) -> vec4<f32> {
    return bitcast<vec4<f32>>(vec4<u32>(
        byte2(bitcast<u32>(a.x), bitcast<u32>(b.x), op),
        byte2(bitcast<u32>(a.y), bitcast<u32>(b.y), op),
        byte2(bitcast<u32>(a.z), bitcast<u32>(b.z), op),
        byte2(bitcast<u32>(a.w), bitcast<u32>(b.w), op),
    ));
}

fn c8v3(a: vec4<f32>, b: vec4<f32>, c: vec4<f32>, op: u32) -> vec4<f32> {
    return bitcast<vec4<f32>>(vec4<u32>(
        byte3(bitcast<u32>(a.x), bitcast<u32>(b.x), bitcast<u32>(c.x), op),
        byte3(bitcast<u32>(a.y), bitcast<u32>(b.y), bitcast<u32>(c.y), op),
        byte3(bitcast<u32>(a.z), bitcast<u32>(b.z), bitcast<u32>(c.z), op),
        byte3(bitcast<u32>(a.w), bitcast<u32>(b.w), bitcast<u32>(c.w), op),
    ));
}

fn pk8(v: vec4<f32>) -> vec4<f32> {
    let w = (unorm8(v.x) << 24u) | (unorm8(v.y) << 16u) | (unorm8(v.z) << 8u) | unorm8(v.w);
    return bitcast<vec4<f32>>(vec4<u32>(w));
}

fn up8(v: vec4<f32>) -> vec4<f32> {
    let w = bitcast<u32>(v.x);
    return vec4<f32>(
        f32((w >> 24u) & 0xffu) / 255.0,
        f32((w >> 16u) & 0xffu) / 255.0,
        f32((w >> 8u) & 0xffu) / 255.0,
        f32(w & 0xffu) / 255.0,
    );
}

fn spa8(v: vec4<f32>) -> vec4<f32> {
    return bitcast<vec4<f32>>(vec4<u32>(bitcast<u32>(v.x) & 0xffu) * vec4<u32>(0x01010101u));
}

fn tex8(v: vec4<f32>) -> vec4<f32> {
    let w = (unorm8(v.x) << 24u) | (unorm8(v.y) << 16u) | (unorm8(v.z) << 8u) | unorm8(v.w);
    return bitcast<vec4<f32>>(vec4<u32>(w));
}
"#;

/// Read/write conversions for one precision mode. Reads from `v`/`c` round in
/// FP16 mode; temporary reads and all writes flush denormals.
fn precision_helpers(precision: Precision) -> &'static str {
    match precision {
        Precision::Fp32 => r#"
fn rdv(v: vec4<f32>) -> vec4<f32> { return ftz4(v); }
fn rdt(v: vec4<f32>) -> vec4<f32> { return ftz4(v); }
fn wr(x: f32) -> f32 { return ftz1(x); }
fn wr4(v: vec4<f32>) -> vec4<f32> { return ftz4(v); }
fn wrs(x: f32) -> f32 { return sat1(ftz1(x)); }
fn wrs4(v: vec4<f32>) -> vec4<f32> { return sat4(ftz4(v)); }
"#,
        Precision::Fp16 => r#"
fn rdv(v: vec4<f32>) -> vec4<f32> { return r16_4(ftz4(v)); }
fn rdt(v: vec4<f32>) -> vec4<f32> { return ftz4(v); }
fn wr(x: f32) -> f32 { return r16(ftz1(x)); }
fn wr4(v: vec4<f32>) -> vec4<f32> { return r16_4(ftz4(v)); }
fn wrs(x: f32) -> f32 { return r16(sat1(ftz1(x))); }
fn wrs4(v: vec4<f32>) -> vec4<f32> { return r16_4(sat4(ftz4(v))); }
"#,
    }
}

/// Swizzled register expression with the bits untouched (packed/colour-8 ops).
fn source_expr_raw(src: &Src) -> String {
    let base = match src.bank {
        Bank::Input => format!("v{}", src.index),
        Bank::Const => format!("c[{}]", src.index),
        Bank::Temp => format!("r{}", src.index),
        Bank::Output => "vec4<f32>(0.0)".to_string(),
    };
    swizzled(src, &base)
}

fn swizzled(src: &Src, base: &str) -> String {
    if src.swizzle == [0, 1, 2, 3] {
        base.to_string()
    } else {
        let sw = src.swizzle.map(|c| COMPONENTS[c as usize]);
        format!("vec4<f32>({base}.{}, {base}.{}, {base}.{}, {base}.{})", sw[0], sw[1], sw[2], sw[3])
    }
}

fn source_expr(src: &Src, half: bool) -> String {
    modified(src, half, source_expr_raw(src))
}

/// Applies the source conversions and modifiers to a swizzled register.
fn modified(src: &Src, half: bool, raw: String) -> String {
    let helper = if src.bank == Bank::Temp { "rdt" } else { "rdv" };
    let mut e = format!("{helper}({raw})");
    if half {
        e = format!("rh4({e})");
    }
    if src.abs {
        e = format!("abs({e})");
    }
    if src.negate {
        e = format!("-({e})");
    }
    e
}

fn op_expr(i: &Instr) -> String {
    match i.op {
        Op::Mov => "s0".into(),
        Op::Add => "s0 + s1".into(),
        Op::Mul => "s0 * s1".into(),
        Op::Mad => "s0 * s1 + s2".into(),
        Op::Dp3 => "vec4<f32>(dp3(s0, s1))".into(),
        Op::Dp4 => "vec4<f32>(dp4(s0, s1))".into(),
        // Spec: pick s1 when `s1 < s0` (MIN) or `s1 > s0` (MAX), or when s0 is
        // NaN; otherwise s0.
        Op::Min => "select(s0, s1, (s1 < s0) | (s0 != s0))".into(),
        Op::Max => "select(s0, s1, (s1 > s0) | (s0 != s0))".into(),
        Op::Slt => "select(vec4<f32>(0.0), vec4<f32>(1.0), s0 < s1)".into(),
        Op::Sge => "select(vec4<f32>(0.0), vec4<f32>(1.0), s0 >= s1)".into(),
        Op::Cmp => "select(s2, s1, s0 < vec4<f32>(0.0))".into(),
        Op::Frc => "s0 - floor(s0)".into(),
        Op::Flr => "floor(s0)".into(),
        Op::Rcp => "vec4<f32>(rcp1(s0.x))".into(),
        Op::Rsq => "vec4<f32>(rsq1(s0.x))".into(),
        Op::Ex2 => "vec4<f32>(exp2(s0.x))".into(),
        Op::Lg2 => "vec4<f32>(log2(abs(s0.x)))".into(),
        // `LDC` and control flow are emitted separately.
        Op::Ldc | Op::If | Op::Else | Op::Endif | Op::Loop | Op::Endloop | Op::Brk | Op::Cont => {
            "vec4<f32>(0.0)".into()
        }
        Op::Nop | Op::End | Op::Kil | Op::Tex | Op::Txb | Op::Txl | Op::Tex8 => "vec4<f32>(0.0)".into(),
        // Packed and colour-8 instructions are emitted by `emit_raw_instruction`.
        Op::Pmov | Op::Padd | Op::Pmul | Op::Pmad | Op::Pmin | Op::Pmax | Op::Pcmp | Op::Pslt
        | Op::Pkh | Op::Uph0 | Op::Uph1 | Op::Pk8 | Op::Up8 | Op::Mul8 | Op::Add8 | Op::Sub8
        | Op::Min8 | Op::Max8 | Op::Lrp8 | Op::Mad8 | Op::Spa8 => "vec4<f32>(0.0)".into(),
    }
}

fn emit_write(code: &mut String, i: &Instr, value: &str) {
    let dst = match i.dst_bank {
        Bank::Temp => format!("r{}", i.dst_index),
        _ => format!("o{}", i.dst_index),
    };
    let (vector, scalar) = if i.half {
        if i.saturate { ("wrhs4", "wrhs") } else { ("wrh4", "wrh") }
    } else if i.saturate {
        ("wrs4", "wrs")
    } else {
        ("wr4", "wr")
    };
    if i.mask == 0xf {
        let _ = writeln!(code, "            {dst} = {vector}({value});");
    } else {
        for c in 0..4 {
            if i.mask & (1 << c) != 0 {
                let component = COMPONENTS[c];
                let _ = writeln!(code, "            {dst}.{component} = {scalar}({value}.{component});");
            }
        }
    }
}

/// Writes a packed/colour-8 value without FTZ or FP16 rounding.
fn emit_write_raw(code: &mut String, i: &Instr, value: &str) {
    let dst = match i.dst_bank {
        Bank::Temp => format!("r{}", i.dst_index),
        _ => format!("o{}", i.dst_index),
    };
    if i.mask == 0xf {
        let _ = writeln!(code, "            {dst} = {value};");
    } else {
        for c in 0..4 {
            if i.mask & (1 << c) != 0 {
                let component = COMPONENTS[c];
                let _ = writeln!(code, "            {dst}.{component} = {value}.{component};");
            }
        }
    }
}

fn emit_raw_instruction(code: &mut String, i: &Instr) {
    let sources: Vec<String> = (0..i.op.sources()).map(|k| source_expr_raw(&i.src[k])).collect();
    let _ = writeln!(code, "        {{");
    for (k, e) in sources.iter().enumerate() {
        let _ = writeln!(code, "            let s{k} = {e};");
    }
    let value = match i.op {
        Op::Pk8 => "pk8(s0)".to_string(),
        Op::Up8 => "up8(s0)".to_string(),
        Op::Spa8 => "spa8(s0)".to_string(),
        Op::Tex8 => {
            let component = COMPONENTS[i.sampler as usize];
            format!("tex8(sample2d(tex{}, params.sampler_modes.{component}, s0.xy))", i.sampler)
        }
        Op::Mul8 => "c8v2(s0, s1, 0u)".to_string(),
        Op::Add8 => "c8v2(s0, s1, 1u)".to_string(),
        Op::Sub8 => "c8v2(s0, s1, 2u)".to_string(),
        Op::Min8 => "c8v2(s0, s1, 3u)".to_string(),
        Op::Max8 => "c8v2(s0, s1, 4u)".to_string(),
        Op::Lrp8 => "c8v3(s0, s1, s2, 0u)".to_string(),
        Op::Mad8 => "c8v3(s0, s1, s2, 1u)".to_string(),
        Op::Pmov => "pdazv(fixv(s0, ABS0, NEG0))".to_string(),
        Op::Padd => "pv2(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), 0u)".to_string(),
        Op::Pmul => "pv2(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), 1u)".to_string(),
        Op::Pmin => "pv2(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), 2u)".to_string(),
        Op::Pmax => "pv2(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), 3u)".to_string(),
        Op::Pslt => "pv2(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), 4u)".to_string(),
        Op::Pmad => "pv3(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), fixv(s2, ABS2, NEG2), 0u)".to_string(),
        Op::Pcmp => "pv3(fixv(s0, ABS0, NEG0), fixv(s1, ABS1, NEG1), fixv(s2, ABS2, NEG2), 1u)".to_string(),
        Op::Pkh => {
            let f = |name: &str, k: usize| {
                let mut e = name.to_string();
                if i.src[k].abs {
                    e = format!("abs({e})");
                }
                if i.src[k].negate {
                    e = format!("-({e})");
                }
                if i.saturate {
                    e = format!("sat4({e})");
                }
                e
            };
            format!("pkh({}, {})", f("s0", 0), f("s1", 1))
        }
        Op::Uph0 => "uph0(fixv(s0, ABS0, NEG0))".to_string(),
        Op::Uph1 => "uph1(fixv(s0, ABS0, NEG0))".to_string(),
        _ => "vec4<f32>(0.0)".to_string(),
    };
    let mut value = value;
    for k in 0..3 {
        value = value.replace(&format!("ABS{k}"), if i.src[k].abs { "true" } else { "false" });
        value = value.replace(&format!("NEG{k}"), if i.src[k].negate { "true" } else { "false" });
    }
    let value = if i.saturate {
        if matches!(i.op, Op::Uph0 | Op::Uph1) {
            format!("sat4({value})")
        } else if i.op == Op::Pkh {
            value
        } else if i.op.is_packed() {
            format!("hsatv({value})")
        } else {
            value
        }
    } else {
        value
    };
    emit_write_raw(code, i, &value);
    let _ = writeln!(code, "        }}");
}

fn emit_instruction(code: &mut String, i: &Instr) {
    if matches!(i.op, Op::Nop | Op::End) {
        return;
    }
    if i.op.uses_raw_bits() {
        emit_raw_instruction(code, i);
        return;
    }
    let sources: Vec<String> = (0..i.op.sources()).map(|k| source_expr(&i.src[k], i.half)).collect();
    let _ = writeln!(code, "        {{");
    for (k, e) in sources.iter().enumerate() {
        let _ = writeln!(code, "            let s{k} = {e};");
    }
    match i.op {
        Op::Ldc => {
            // `s1` is the offset; NaN is 0. The table is read at a clamped index.
            let base = i.src[0].index;
            let _ = writeln!(
                code,
                "            let at = clamp(i32(clamp(floor(select(0.0, s1.x, s1.x == s1.x)), -512.0, 512.0)) + {base}, 0, 255);"
            );
            let loaded = modified(&i.src[0], i.half, swizzled(&i.src[0], "c[at]"));
            // `s0` (the unindexed base) is unused.
            let _ = writeln!(code, "            let value = {loaded};");
            emit_write(code, i, "value");
        }
        Op::Kil => {
            let _ = writeln!(code, "            if (any(s0 < vec4<f32>(0.0))) {{ killed = true; }}");
        }
        Op::Tex | Op::Txb | Op::Txl => {
            let component = COMPONENTS[i.sampler as usize];
            let _ = writeln!(
                code,
                "            let value = sample2d(tex{}, params.sampler_modes.{component}, s0.xy);",
                i.sampler
            );
            emit_write(code, i, "value");
        }
        _ => {
            let _ = writeln!(code, "            let value = {};", op_expr(i));
            emit_write(code, i, "value");
        }
    }
    let _ = writeln!(code, "        }}");
}

fn condition_expr(i: &Instr) -> String {
    let op = match i.cond {
        Cond::Always => return "true".to_string(),
        Cond::Lt => "<",
        Cond::Ge => ">=",
        Cond::Eq => "==",
        Cond::Ne => "!=",
    };
    format!("({}).x {op} ({}).x", source_expr(&i.src[0], false), source_expr(&i.src[1], false))
}

/// VSIv2 control flow maps to WGSL's: one invocation is one lane. `depth` is
/// the loop nesting level, used to name the counters.
fn emit_control(code: &mut String, i: &Instr, depth: &mut usize) {
    let line = match i.op {
        Op::If => format!("if ({}) {{", condition_expr(i)),
        Op::Else => "} else {".to_string(),
        Op::Endif => "}".to_string(),
        Op::Loop => {
            let d = *depth;
            *depth += 1;
            let count = if i.count_src {
                let x = format!("({}).x", source_expr(&i.src[0], false));
                // NaN fails the comparison and counts as 0.
                format!("select(0u, u32(min(floor({x}), {}.0)), {x} >= 1.0)", i.max)
            } else {
                format!("{}u", i.max)
            };
            format!("{{ let n{d} = {count};\n        for (var i{d} = 0u; i{d} < n{d}; i{d} = i{d} + 1u) {{")
        }
        Op::Endloop => {
            *depth -= 1;
            "} }".to_string()
        }
        // `if (true)` keeps the statements that follow reachable for naga.
        Op::Brk => format!("if ({}) {{ break; }}", condition_expr(i)),
        Op::Cont => format!("if ({}) {{ continue; }}", condition_expr(i)),
        _ => return,
    };
    let _ = writeln!(code, "        {line}");
}

fn emit_body(code: &mut String, program: &Program) {
    let mut depth = 0;
    for i in &program.code {
        if i.op.is_control() {
            emit_control(code, i, &mut depth);
        } else {
            emit_instruction(code, i);
        }
    }
}

const VS_BINDINGS: &str = r#"
@group(0) @binding(0) var<storage, read> attrs: array<vec4<f32>>;
@group(0) @binding(1) var<storage, read> c: array<vec4<f32>, 256>;
@group(0) @binding(2) var<storage, read_write> results: array<vec4<f32>>;
"#;

/// WGSL module for the vertex stage: one invocation per vertex.
pub fn vertex_wgsl(program: &Program) -> String {
    let mut s = String::new();
    s.push_str(COMMON_HELPERS);
    s.push_str(precision_helpers(program.precision));
    s.push_str(VS_BINDINGS);
    s.push_str("@compute @workgroup_size(64)\nfn main(@builtin(global_invocation_id) gid: vec3<u32>) {\n");
    s.push_str("    let vertex = gid.x;\n");
    s.push_str("    if (vertex * 16u >= arrayLength(&attrs)) { return; }\n");
    s.push_str("    let base = vertex * 16u;\n");
    for k in 0..ATTRIBUTES {
        let _ = writeln!(s, "    let v{k} = attrs[base + {k}u];");
    }
    for k in 0..16 {
        let _ = writeln!(s, "    var r{k} = vec4<f32>(0.0);");
    }
    for k in 0..=shader::VARYINGS {
        let _ = writeln!(s, "    var o{k} = vec4<f32>(0.0);");
    }
    emit_body(&mut s, program);
    s.push_str("    let out_base = vertex * 9u;\n");
    for k in 0..=shader::VARYINGS {
        let _ = writeln!(s, "    results[out_base + {k}u] = o{k};");
    }
    s.push_str("}\n");
    s
}

/// Texture read helpers; the generated FS function goes between these and
/// `RASTER_MAIN`.
const SAMPLE_HELPERS: &str = r#"
fn wrap_i(i: i32, n: i32, mode: u32) -> i32 {
    if (mode == 1u) {
        return clamp(i, 0, n - 1);
    }
    if (mode == 0u) {
        return ((i % n) + n) % n;
    }
    let nn = 2 * n;
    let m = ((i % nn) + nn) % nn;
    return select(m, nn - 1 - m, m >= n);
}

// Approximate texture read: level 0 only, no LOD, no cube faces. The wrap mode
// and the mag/min linear bit of SET_SAMPLER are honoured.
fn sample2d(tex: texture_2d<f32>, mode: u32, coord: vec2<f32>) -> vec4<f32> {
    let size = vec2<i32>(textureDimensions(tex));
    let um = mode & 3u;
    let vm = (mode >> 2u) & 3u;
    let x = select(coord.x, 0.0, coord.x != coord.x);
    let y = select(coord.y, 0.0, coord.y != coord.y);
    if ((mode & 0x30u) == 0u) {
        let i = wrap_i(i32(floor(x * f32(size.x))), size.x, um);
        let j = wrap_i(i32(floor(y * f32(size.y))), size.y, vm);
        return textureLoad(tex, vec2<i32>(i, j), 0);
    }
    let u = x * f32(size.x) - 0.5;
    let v = y * f32(size.y) - 0.5;
    let uf = floor(u);
    let vf = floor(v);
    let a = u - uf;
    let b = v - vf;
    let i0 = i32(uf);
    let j0 = i32(vf);
    let i1 = i0 + 1;
    let j1 = j0 + 1;
    let c00 = textureLoad(tex, vec2<i32>(wrap_i(i0, size.x, um), wrap_i(j0, size.y, vm)), 0);
    let c10 = textureLoad(tex, vec2<i32>(wrap_i(i1, size.x, um), wrap_i(j0, size.y, vm)), 0);
    let c01 = textureLoad(tex, vec2<i32>(wrap_i(i0, size.x, um), wrap_i(j1, size.y, vm)), 0);
    let c11 = textureLoad(tex, vec2<i32>(wrap_i(i1, size.x, um), wrap_i(j1, size.y, vm)), 0);
    return mix(mix(c00, c10, a), mix(c01, c11, a), b);
}
"#;

const RASTER_HELPERS: &str = r#"
fn edgef(a: vec2<f32>, b: vec2<f32>, p: vec2<f32>) -> f32 {
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

fn top_left(a: vec2<f32>, b: vec2<f32>) -> bool {
    let d = b - a;
    return d.y < 0.0 || (d.y == 0.0 && d.x > 0.0);
}

fn covers(e: f32, a: vec2<f32>, b: vec2<f32>) -> bool {
    return e > 0.0 || (e == 0.0 && top_left(a, b));
}

fn depth_ok(z: f32, stored: f32, func: u32) -> bool {
    if (func == 0u) { return false; }
    if (func == 1u) { return z < stored; }
    if (func == 2u) { return z <= stored; }
    if (func == 3u) { return z == stored; }
    if (func == 4u) { return z >= stored; }
    if (func == 5u) { return z > stored; }
    return true;
}

fn unpack_rgba(p: u32) -> vec4<u32> {
    return vec4<u32>(p & 0xffu, (p >> 8u) & 0xffu, (p >> 16u) & 0xffu, (p >> 24u) & 0xffu);
}

fn mul8(a: u32, b: u32) -> u32 {
    let t = a * b + 128u;
    return (t + (t >> 8u)) >> 8u;
}

fn blend_factor(f: u32, c: u32, s: vec4<u32>, d: vec4<u32>, k: vec4<u32>) -> u32 {
    if (f == 0u) { return 0u; }
    if (f == 1u) { return 255u; }
    if (f == 2u) { return s[c]; }
    if (f == 3u) { return 255u - s[c]; }
    if (f == 4u) { return d[c]; }
    if (f == 5u) { return 255u - d[c]; }
    if (f == 6u) { return s.w; }
    if (f == 7u) { return 255u - s.w; }
    if (f == 8u) { return d.w; }
    if (f == 9u) { return 255u - d.w; }
    if (f == 10u) { return k[c]; }
    if (f == 11u) { return 255u - k[c]; }
    if (f == 12u) { return k.w; }
    if (f == 13u) { return 255u - k.w; }
    if (c == 3u) { return 255u; }
    return min(s.w, 255u - d.w);
}

fn blend_channel(eq: u32, c: u32, s: vec4<u32>, d: vec4<u32>, k: vec4<u32>) -> u32 {
    let a = mul8(s[c], blend_factor(eq & 0xfu, c, s, d, k));
    let b = mul8(d[c], blend_factor((eq >> 4u) & 0xfu, c, s, d, k));
    let op = (eq >> 8u) & 0x7u;
    if (op == 0u) { return min(255u, a + b); }
    if (op == 1u) { return a - min(a, b); }
    if (op == 2u) { return b - min(b, a); }
    if (op == 3u) { return min(s[c], d[c]); }
    return max(s[c], d[c]);
}

fn rgb555(c: u32, x: i32, y: i32) -> u32 {
    var table = array<u32, 16>(0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u);
    let t = table[u32((y & 3) * 4 + (x & 3))];
    let scaled = c * 31u;
    var level = scaled / 255u;
    let remainder = scaled % 255u;
    if (remainder * 32u > (t * 2u + 1u) * 255u) {
        level = level + 1u;
    }
    return (min(level, 31u) * 255u + 15u) / 31u;
}
"#;

const RASTER_BINDINGS: &str = r#"
struct Params {
    size: vec2<u32>,
    triangles: u32,
    flags: u32,
    depth_func: u32,
    write_mask: u32,
    rgb_eq: u32,
    alpha_eq: u32,
    blend_const: vec4<u32>,
    sampler_modes: vec4<u32>,
};

struct FsOut {
    color: vec4<f32>,
    depth: f32,
    killed: bool,
};

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var<storage, read> tris: array<vec4<f32>>;
@group(0) @binding(2) var<storage, read> c: array<vec4<f32>, 256>;
@group(0) @binding(3) var<storage, read_write> color: array<u32>;
@group(0) @binding(4) var<storage, read_write> depth: array<f32>;
"#;

/// The rasterizer and FS module. Returns the WGSL and the sampler units it binds.
pub fn raster_wgsl(fs: &Program) -> (String, u8) {
    let mut s = String::new();
    s.push_str(RASTER_BINDINGS);
    let units = fs.samplers_used;
    for unit in 0..SAMPLERS {
        if units & (1 << unit) != 0 {
            let _ = writeln!(s, "@group(1) @binding({unit}) var tex{unit}: texture_2d<f32>;");
        }
    }
    s.push_str(COMMON_HELPERS);
    s.push_str(precision_helpers(fs.precision));
    s.push_str(SAMPLE_HELPERS);
    s.push_str(RASTER_HELPERS);
    // Fragment program.
    let params: Vec<String> = (0..9).map(|k| format!("v{k}: vec4<f32>")).collect();
    let _ = writeln!(s, "fn run_fs({}) -> FsOut {{", params.join(", "));
    for k in 0..16 {
        let _ = writeln!(s, "    var r{k} = vec4<f32>(0.0);");
    }
    // VSIv2: a path that skips the `o1` write keeps the interpolated depth.
    let o1 = if fs.isa >= 2 && fs.stage == Stage::Fragment && fs.writes_depth {
        "vec4<f32>(v0.z, 0.0, 0.0, 0.0)"
    } else {
        "vec4<f32>(0.0)"
    };
    let _ = writeln!(s, "    var o0 = vec4<f32>(0.0);\n    var o1 = {o1};\n    var killed = false;");
    emit_body(&mut s, fs);
    s.push_str("    return FsOut(o0, o1.x, killed);\n}\n");
    let depth = if fs.writes_depth { "true" } else { "false" };
    s.push_str(&RASTER_MAIN.replace("DEPTH_FROM_FS", depth));
    (s, units)
}

const RASTER_MAIN: &str = r#"
@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) gid: vec3<u32>) {
    let w = i32(params.size.x);
    let h = i32(params.size.y);
    let index = gid.x;
    if (index >= u32(w) * u32(h)) {
        return;
    }
    let x = i32(index % u32(w));
    let y = i32(index / u32(w));
    let p = vec2<f32>(f32(x) + 0.5, f32(y) + 0.5);
    for (var t = 0u; t < params.triangles; t = t + 1u) {
        let base = t * 27u;
        var sx = array<f32, 3>(0.0, 0.0, 0.0);
        var sy = array<f32, 3>(0.0, 0.0, 0.0);
        var sz = array<f32, 3>(0.0, 0.0, 0.0);
        var iw = array<f32, 3>(0.0, 0.0, 0.0);
        for (var k = 0u; k < 3u; k = k + 1u) {
            let at = base + k * 9u;
            let position = tris[at + 0u];
            let inv = 1.0 / position.w;
            sx[k] = round((position.x * inv + 1.0) * f32(w) * 0.5 * 16.0) / 16.0;
            sy[k] = round((1.0 - position.y * inv) * f32(h) * 0.5 * 16.0) / 16.0;
            sz[k] = position.z * inv;
            iw[k] = inv;
        }
        let q0 = vec2<f32>(sx[0], sy[0]);
        let q1 = vec2<f32>(sx[1], sy[1]);
        let q2 = vec2<f32>(sx[2], sy[2]);
        let area = edgef(q0, q1, q2);
        if (area == 0.0) {
            continue;
        }
        var i0 = 0u;
        var i1 = 1u;
        var i2 = 2u;
        if (area > 0.0) {
            if ((params.flags & 8u) != 0u) {
                continue;
            }
        } else {
            i1 = 2u;
            i2 = 1u;
        }
        let a0 = vec2<f32>(sx[i0], sy[i0]);
        let a1 = vec2<f32>(sx[i1], sy[i1]);
        let a2 = vec2<f32>(sx[i2], sy[i2]);
        let min_x = min(a0.x, min(a1.x, a2.x));
        let max_x = max(a0.x, max(a1.x, a2.x));
        let min_y = min(a0.y, min(a1.y, a2.y));
        let max_y = max(a0.y, max(a1.y, a2.y));
        if (p.x < min_x || p.x > max_x || p.y < min_y || p.y > max_y) {
            continue;
        }
        let e0 = edgef(a1, a2, p);
        let e1 = edgef(a2, a0, p);
        let e2 = edgef(a0, a1, p);
        if (!covers(e0, a1, a2) || !covers(e1, a2, a0) || !covers(e2, a0, a1)) {
            continue;
        }
        let aa = abs(area);
        let b0 = e0 / aa;
        let b1 = e1 / aa;
        let b2 = e2 / aa;
        let z = sz[i0] + b1 * (sz[i1] - sz[i0]) + b2 * (sz[i2] - sz[i0]);
        let q = vec3<f32>(b0 * iw[i0], b1 * iw[i1], b2 * iw[i2]);
        let d = q.x + q.y + q.z;
        let rd = 1.0 / d;
        let p1 = q.y * rd;
        let p2 = q.z * rd;
        var va: array<vec4<f32>, 8>;
        for (var k = 0u; k < 8u; k = k + 1u) {
            let at0 = base + i0 * 9u + 1u + k;
            let at1 = base + i1 * 9u + 1u + k;
            let at2 = base + i2 * 9u + 1u + k;
            let av0 = tris[at0];
            let av1 = tris[at1];
            let av2 = tris[at2];
            va[k] = av0 + p1 * (av1 - av0) + p2 * (av2 - av0);
        }
        let v0 = vec4<f32>(p.x, p.y, z, d);
        let f = run_fs(v0, va[0], va[1], va[2], va[3], va[4], va[5], va[6], va[7]);
        if (f.killed) {
            continue;
        }
        var zf = z;
        if (DEPTH_FROM_FS) {
            zf = f.depth;
        }
        if (zf != zf) {
            continue;
        }
        zf = clamp(zf, 0.0, 1.0);
        if ((params.flags & 1u) != 0u) {
            if (!depth_ok(zf, depth[index], params.depth_func)) {
                continue;
            }
        }
        if ((params.flags & 2u) != 0u) {
            depth[index] = zf;
        }
        let src = vec4<u32>(unorm8(f.color.x), unorm8(f.color.y), unorm8(f.color.z), unorm8(f.color.w));
        var out = src;
        if ((params.flags & 4u) != 0u) {
            let dst = unpack_rgba(color[index]);
            out = vec4<u32>(
                blend_channel(params.rgb_eq, 0u, src, dst, params.blend_const),
                blend_channel(params.rgb_eq, 1u, src, dst, params.blend_const),
                blend_channel(params.rgb_eq, 2u, src, dst, params.blend_const),
                blend_channel(params.alpha_eq, 3u, src, dst, params.blend_const),
            );
        }
        var cr = out.x;
        var cg = out.y;
        var cb = out.z;
        if ((params.flags & 16u) == 0u) {
            cr = rgb555(out.x, x, y);
            cg = rgb555(out.y, x, y);
            cb = rgb555(out.z, x, y);
        }
        var packed = color[index];
        if ((params.write_mask & 1u) != 0u) { packed = (packed & 0xffffff00u) | cr; }
        if ((params.write_mask & 2u) != 0u) { packed = (packed & 0xffff00ffu) | (cg << 8u); }
        if ((params.write_mask & 4u) != 0u) { packed = (packed & 0xff00ffffu) | (cb << 16u); }
        if ((params.write_mask & 8u) != 0u) { packed = (packed & 0x00ffffffu) | (out.w << 24u); }
        color[index] = packed;
    }
}
"#;

// ---- GPU execution ---------------------------------------------------------

struct VsEntry {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
}

struct RasterEntry {
    pipeline: wgpu::ComputePipeline,
    layout0: wgpu::BindGroupLayout,
    layout1: Option<wgpu::BindGroupLayout>,
}

enum Slot {
    Empty,
    Failed,
    Ready(Engine),
}

struct Engine {
    device: wgpu::Device,
    queue: wgpu::Queue,
    runtime: tokio::runtime::Runtime,
    /// Adapter the device came from, for the JIT info logs.
    adapter: String,
    backend: wgpu::Backend,
    vs_cache: HashMap<u64, VsEntry>,
    raster_cache: HashMap<u64, RasterEntry>,
    broken: bool,
}

static ENGINE: LazyLock<Mutex<Slot>> = LazyLock::new(|| Mutex::new(Slot::Empty));
/// Successful GPU draws; `vpu` tests use it to prove the path ran.
#[cfg(test)]
static DRAWS: AtomicU64 = AtomicU64::new(0);

#[cfg(test)]
pub fn draws() -> u64 {
    DRAWS.load(Ordering::Relaxed)
}

fn with_engine<R>(f: impl FnOnce(&mut Engine) -> R) -> Option<R> {
    let mut slot = ENGINE.lock().unwrap_or_else(|e| e.into_inner());
    if matches!(*slot, Slot::Empty) {
        *slot = match Engine::new() {
            Some(engine) => Slot::Ready(engine),
            None => Slot::Failed,
        };
    }
    match &mut *slot {
        Slot::Ready(engine) if !engine.broken => Some(f(engine)),
        _ => None,
    }
}

/// Whether a usable GPU device could be created. Initializes the device on the
/// first call and remembers a failure.
pub fn available() -> bool {
    with_engine(|_| ()).is_some()
}

fn storage_entry(binding: u32, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: if read_only {
                wgpu::BufferBindingType::Storage { read_only: true }
            } else {
                wgpu::BufferBindingType::Storage { read_only: false }
            },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn uniform_entry(binding: u32) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: wgpu::ShaderStages::COMPUTE,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Uniform,
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn bytes_of_vec4(values: &[[f32; 4]]) -> Vec<u8> {
    let mut out = Vec::with_capacity(values.len() * 16);
    for v in values {
        for c in v {
            out.extend_from_slice(&c.to_ne_bytes());
        }
    }
    out
}

fn bytes_of_constants(constants: &[[f32; 4]; CONSTANTS]) -> Vec<u8> {
    bytes_of_vec4(&constants[..])
}

impl Engine {
    fn new() -> Option<Self> {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle());
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build().ok()?;
        let (adapter, (device, queue)) = runtime.block_on(async {
            let adapter = instance
                .request_adapter(&wgpu::RequestAdapterOptions {
                    power_preference: wgpu::PowerPreference::HighPerformance,
                    compatible_surface: None,
                    force_fallback_adapter: false,
                })
                .await
                .ok()?;
            let (device, queue) = adapter
                .request_device(&wgpu::DeviceDescriptor {
                    label: Some("CPT32 VPU GPU"),
                    required_features: wgpu::Features::empty(),
                    required_limits: wgpu::Limits::default(),
                    memory_hints: wgpu::MemoryHints::Performance,
                    trace: wgpu::Trace::Off,
                    experimental_features: wgpu::ExperimentalFeatures::default(),
                })
                .await
                .ok()?;
            Some((adapter, (device, queue)))
        })?;
        let info = adapter.get_info();
        Some(Self {
            device,
            queue,
            runtime,
            adapter: info.name,
            backend: info.backend,
            vs_cache: HashMap::new(),
            raster_cache: HashMap::new(),
            broken: false,
        })
    }

    fn vs_entry(&mut self, source: &str, instructions: usize) -> (wgpu::ComputePipeline, wgpu::BindGroupLayout) {
        let key = hash_source(source);
        if !self.vs_cache.contains_key(&key) {
            let module = self.device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("CPT32 VPU VS"),
                source: wgpu::ShaderSource::Wgsl(source.to_string().into()),
            });
            let entries = [storage_entry(0, true), storage_entry(1, true), storage_entry(2, false)];
            let layout = self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("CPT32 VPU VS layout"),
                entries: &entries,
            });
            let pipeline_layout = self.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("CPT32 VPU VS pipeline layout"),
                bind_group_layouts: &[Some(&layout)],
                immediate_size: 0,
            });
            let pipeline = self.device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("CPT32 VPU VS pipeline"),
                layout: Some(&pipeline_layout),
                module: &module,
                entry_point: Some("main"),
                compilation_options: wgpu::PipelineCompilationOptions::default(),
                cache: None,
            });
            tracing::info!(
                stage = "vertex",
                instructions,
                wgsl_bytes = source.len(),
                adapter = %self.adapter,
                backend = ?self.backend,
                hash = %format!("{key:016x}"),
                "VPU GPU: compiled shader"
            );
            self.vs_cache.insert(key, VsEntry { pipeline, layout });
        }
        let entry = &self.vs_cache[&key];
        (entry.pipeline.clone(), entry.layout.clone())
    }

    fn raster_entry(&mut self, source: &str, units: u8, instructions: usize, precision: Precision) -> RasterEntry {
        let key = hash_source(source);
        if !self.raster_cache.contains_key(&key) {
            let module = self.device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("CPT32 VPU raster"),
                source: wgpu::ShaderSource::Wgsl(source.to_string().into()),
            });
            let entries0 = [
                uniform_entry(0),
                storage_entry(1, true),
                storage_entry(2, true),
                storage_entry(3, false),
                storage_entry(4, false),
            ];
            let layout0 = self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("CPT32 VPU raster layout 0"),
                entries: &entries0,
            });
            let mut textures = Vec::new();
            for unit in 0..SAMPLERS {
                if units & (1 << unit) != 0 {
                    textures.push(wgpu::BindGroupLayoutEntry {
                        binding: unit as u32,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Texture {
                            sample_type: wgpu::TextureSampleType::Float { filterable: false },
                            view_dimension: wgpu::TextureViewDimension::D2,
                            multisampled: false,
                        },
                        count: None,
                    });
                }
            }
            let layout1 = if textures.is_empty() {
                None
            } else {
                Some(self.device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                    label: Some("CPT32 VPU raster layout 1"),
                    entries: &textures,
                }))
            };
            let layouts: Vec<Option<&wgpu::BindGroupLayout>> =
                std::iter::once(Some(&layout0)).chain(layout1.iter().map(Some)).collect();
            let pipeline_layout = self.device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("CPT32 VPU raster pipeline layout"),
                bind_group_layouts: &layouts,
                immediate_size: 0,
            });
            let pipeline = self.device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("CPT32 VPU raster pipeline"),
                layout: Some(&pipeline_layout),
                module: &module,
                entry_point: Some("main"),
                compilation_options: wgpu::PipelineCompilationOptions::default(),
                cache: None,
            });
            tracing::info!(
                stage = "fragment+raster",
                instructions,
                precision = ?precision,
                samplers = units.count_ones(),
                wgsl_bytes = source.len(),
                adapter = %self.adapter,
                backend = ?self.backend,
                hash = %format!("{key:016x}"),
                "VPU GPU: compiled shader"
            );
            self.raster_cache.insert(key, RasterEntry { pipeline, layout0, layout1 });
        }
        let entry = &self.raster_cache[&key];
        RasterEntry {
            pipeline: entry.pipeline.clone(),
            layout0: entry.layout0.clone(),
            layout1: entry.layout1.clone(),
        }
    }

    fn draw(
        &mut self,
        mem: &mut [u8],
        state: &DrawState<'_>,
        vs: &Program,
        vs_constants: &[[f32; 4]; CONSTANTS],
        attributes: &[[f32; 4]],
        indices: &[u32],
        topology: u32,
    ) -> Option<RasterStats> {
        if self.broken {
            return None;
        }
        let guard = self.device.push_error_scope(wgpu::ErrorFilter::Validation);
        let result = self.draw_inner(mem, state, vs, vs_constants, attributes, indices, topology);
        let error = self.runtime.block_on(guard.pop());
        if let Some(error) = error {
            // The command falls back to the reference pipeline; stop trying.
            tracing::warn!(%error, "VPU GPU path disabled after a validation error");
            self.broken = true;
            return None;
        }
        #[cfg(test)]
        if result.is_some() {
            DRAWS.fetch_add(1, Ordering::Relaxed);
        }
        result
    }

    fn draw_inner(
        &mut self,
        mem: &mut [u8],
        state: &DrawState<'_>,
        vs: &Program,
        vs_constants: &[[f32; 4]; CONSTANTS],
        attributes: &[[f32; 4]],
        indices: &[u32],
        topology: u32,
    ) -> Option<RasterStats> {
        let target = state.target;
        let width = target.width as usize;
        let height = target.height as usize;
        let vcount = attributes.len() / ATTRIBUTES;
        if vcount == 0 || width == 0 || height == 0 || indices.len() < 3 {
            return None;
        }

        // Vertex stage on the GPU.
        let vs_source = vertex_wgsl(vs);
        let (vs_pipeline, vs_layout) = self.vs_entry(&vs_source, vs.code.len());
        let (raster_source, units) = raster_wgsl(state.fs);
        let raster = self.raster_entry(&raster_source, units, state.fs.code.len(), state.fs.precision);

        let attribute_bytes = bytes_of_vec4(attributes);
        let out_size = (vcount * VERTEX_VECS * 16) as u64;
        let attribute_buffer = self.storage_buffer("VPU attributes", &attribute_bytes, true);
        let vs_constant_buffer = self.storage_buffer("VPU VS constants", &bytes_of_constants(vs_constants), true);
        let out_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU clip vertices"),
            size: out_size,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let out_stage = self.staging_buffer("VPU clip readback", out_size);
        let vs_group = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("VPU VS bind group"),
            layout: &vs_layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: attribute_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: vs_constant_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: out_buffer.as_entire_binding() },
            ],
        });
        let mut encoder = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("VPU VS encoder"),
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("VPU VS pass"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&vs_pipeline);
            pass.set_bind_group(0, &vs_group, &[]);
            pass.dispatch_workgroups((vcount as u32).div_ceil(WORKGROUP), 1, 1);
        }
        encoder.copy_buffer_to_buffer(&out_buffer, 0, &out_stage, 0, out_size);
        self.queue.submit(Some(encoder.finish()));
        let clip_bytes = self.read_buffer(&out_stage)?;
        let clip: Vec<[f32; 4]> = clip_bytes
            .chunks_exact(16)
            .map(|c| [0, 1, 2, 3].map(|k| f32::from_ne_bytes(c[k * 4..k * 4 + 4].try_into().unwrap())))
            .collect();

        // Fixed-function clipping (shared with the reference) and the triangle
        // list handed to the GPU rasterizer.
        let mut triangles: Vec<f32> = Vec::new();
        let mut stats = RasterStats::default();
        let triangle_count = match topology & 3 {
            0 => indices.len() / 3,
            _ => indices.len().saturating_sub(2),
        };
        for k in 0..triangle_count {
            let order: [usize; 3] = match topology & 3 {
                0 => [3 * k, 3 * k + 1, 3 * k + 2],
                1 if k % 2 == 1 => [k + 1, k, k + 2],
                1 => [k, k + 1, k + 2],
                _ => [0, k + 1, k + 2],
            };
            let mut vertices = [pipeline::ClipVertex { position: [0.0; 4], varyings: [[0.0; 4]; shader::VARYINGS] }; 3];
            for (slot, &index) in order.iter().enumerate() {
                let first = (indices[index] as usize) * VERTEX_VECS;
                let vertex = clip.get(first..first + VERTEX_VECS)?;
                vertices[slot].position = vertex[0];
                for v in 0..shader::VARYINGS {
                    vertices[slot].varyings[v] = vertex[1 + v];
                }
            }
            let polygon = pipeline::clip(vertices);
            for i in 1..polygon.len().saturating_sub(1) {
                let tri = [polygon[0], polygon[i], polygon[i + 1]];
                for vertex in tri {
                    triangles.extend_from_slice(&vertex.position);
                    for varying in vertex.varyings {
                        triangles.extend_from_slice(&varying);
                    }
                }
                stats.triangles += 1;
                if let Some(coverage) = screen_coverage(&tri, state.rop.cull_back, target.width, target.height) {
                    stats.bbox += coverage.bbox_pixels();
                }
            }
        }
        if triangles.is_empty() {
            return Some(stats);
        }

        let color_size = (width * height * 4) as u64;
        let depth_size = color_size;
        let (color_init, depth_init) = target_contents(mem, &target);
        let color_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU color"),
            size: color_size,
            usage: wgpu::BufferUsages::STORAGE
                | wgpu::BufferUsages::COPY_DST
                | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        let depth_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU depth"),
            size: depth_size,
            usage: wgpu::BufferUsages::STORAGE
                | wgpu::BufferUsages::COPY_DST
                | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        self.queue.write_buffer(&color_buffer, 0, &color_init);
        self.queue.write_buffer(&depth_buffer, 0, &depth_init);
        let triangle_buffer = self.storage_buffer("VPU triangles", &bytes_of_vec4_slice(&triangles), true);
        let fs_constant_buffer = self.storage_buffer("VPU FS constants", &bytes_of_constants(state.fs_constants), true);
        let params = params_bytes(&target, state, triangles.len() / (TRIANGLE_VECS * 4), units);
        let params_buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("VPU params"),
            size: params.len() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        self.queue.write_buffer(&params_buffer, 0, &params);

        // Textures of the sampler units the FS uses.
        let mut texture_views = Vec::new();
        for unit in 0..SAMPLERS {
            if units & (1 << unit) == 0 {
                continue;
            }
            let (texture, _) = state.samplers[unit].as_ref()?;
            texture_views.push(self.upload_texture(texture, mem));
        }
        let raster_group0 = self.device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("VPU raster bind group 0"),
            layout: &raster.layout0,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: params_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: triangle_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: fs_constant_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 3, resource: color_buffer.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 4, resource: depth_buffer.as_entire_binding() },
            ],
        });
        let raster_group1 = raster.layout1.as_ref().map(|layout| {
            let entries: Vec<wgpu::BindGroupEntry> = (0..SAMPLERS)
                .filter(|unit| units & (1 << unit) != 0)
                .enumerate()
                .map(|(n, unit)| wgpu::BindGroupEntry {
                    binding: unit as u32,
                    resource: wgpu::BindingResource::TextureView(&texture_views[n]),
                })
                .collect();
            self.device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("VPU raster bind group 1"),
                layout,
                entries: &entries,
            })
        });

        let color_stage = self.staging_buffer("VPU color readback", color_size);
        let depth_stage = self.staging_buffer("VPU depth readback", depth_size);
        let mut encoder = self.device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
            label: Some("VPU raster encoder"),
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("VPU raster pass"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&raster.pipeline);
            pass.set_bind_group(0, &raster_group0, &[]);
            if let Some(group) = &raster_group1 {
                pass.set_bind_group(1, group, &[]);
            }
            pass.dispatch_workgroups(((width * height) as u32).div_ceil(WORKGROUP), 1, 1);
        }
        encoder.copy_buffer_to_buffer(&color_buffer, 0, &color_stage, 0, color_size);
        encoder.copy_buffer_to_buffer(&depth_buffer, 0, &depth_stage, 0, depth_size);
        self.queue.submit(Some(encoder.finish()));

        let color_bytes = self.read_buffer(&color_stage)?;
        let depth_bytes = self.read_buffer(&depth_stage)?;
        if color_bytes.len() < width * height * 4 || depth_bytes.len() < width * height * 4 {
            return None;
        }
        for y in 0..height {
            let src = y * width * 4;
            let dst = target.color_base as usize + y * target.color_stride as usize;
            mem[dst..dst + width * 4].copy_from_slice(&color_bytes[src..src + width * 4]);
            for x in 0..width {
                let bits = f32::from_ne_bytes(depth_bytes[(src + x * 4)..(src + x * 4 + 4)].try_into().unwrap());
                let at = target.z_base as usize + y * target.z_stride as usize + x * 4;
                mem[at..at + 4].copy_from_slice(&bits.to_bits().to_be_bytes());
            }
        }
        Some(stats)
    }

    fn storage_buffer(&self, label: &str, bytes: &[u8], read_only: bool) -> wgpu::Buffer {
        let usage = if read_only {
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST
        } else {
            wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::COPY_SRC
        };
        let buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: bytes.len().max(16) as u64,
            usage,
            mapped_at_creation: false,
        });
        if !bytes.is_empty() {
            self.queue.write_buffer(&buffer, 0, bytes);
        }
        buffer
    }

    fn staging_buffer(&self, label: &str, size: u64) -> wgpu::Buffer {
        self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: size.max(4),
            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        })
    }

    fn upload_texture(&self, texture: &Texture, vram: &[u8]) -> wgpu::TextureView {
        let (width, height, rgba) = texture.rgba8(vram, 0, 0);
        let gpu = self.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("VPU texture"),
            size: wgpu::Extent3d { width: width.max(1), height: height.max(1), depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8Unorm,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let row = (width * 4) as usize;
        let padded = row.div_ceil(256) * 256;
        if padded == row {
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &gpu,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                &rgba,
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(row as u32),
                    rows_per_image: Some(height),
                },
                wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
            );
        } else {
            let mut padded_bytes = vec![0u8; padded * height as usize];
            for y in 0..height as usize {
                padded_bytes[y * padded..y * padded + row].copy_from_slice(&rgba[y * row..(y + 1) * row]);
            }
            self.queue.write_texture(
                wgpu::TexelCopyTextureInfo {
                    texture: &gpu,
                    mip_level: 0,
                    origin: wgpu::Origin3d::ZERO,
                    aspect: wgpu::TextureAspect::All,
                },
                &padded_bytes,
                wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(padded as u32),
                    rows_per_image: Some(height),
                },
                wgpu::Extent3d { width, height, depth_or_array_layers: 1 },
            );
        }
        gpu.create_view(&wgpu::TextureViewDescriptor::default())
    }

    fn read_buffer(&self, buffer: &wgpu::Buffer) -> Option<Vec<u8>> {
        let slice = buffer.slice(..);
        let (tx, rx) = std::sync::mpsc::channel();
        slice.map_async(wgpu::MapMode::Read, move |result| {
            let _ = tx.send(result);
        });
        self.device.poll(wgpu::PollType::wait_indefinitely()).ok()?;
        rx.recv().ok()?.ok()?;
        let data = {
            let view = slice.get_mapped_range();
            view.to_vec()
        };
        buffer.unmap();
        Some(data)
    }
}

fn bytes_of_vec4_slice(values: &[f32]) -> Vec<u8> {
    let mut out = Vec::with_capacity(values.len() * 4);
    for v in values {
        out.extend_from_slice(&v.to_ne_bytes());
    }
    out
}

fn sampler_mode_word(mode: SamplerMode) -> u32 {
    let wrap = |w: Wrap| match w {
        Wrap::Repeat => 0,
        Wrap::Clamp => 1,
        Wrap::Mirror => 2,
    };
    wrap(mode.wrap_u)
        | wrap(mode.wrap_v) << 2
        | u32::from(mode.mag_linear) << 4
        | u32::from(mode.min_linear) << 5
}

fn params_bytes(target: &Target, state: &DrawState<'_>, triangles: usize, units: u8) -> Vec<u8> {
    let mut words = [0u32; 16];
    words[0] = target.width;
    words[1] = target.height;
    words[2] = triangles as u32;
    let rop = &state.rop;
    words[3] = u32::from(rop.depth_test)
        | u32::from(rop.depth_write) << 1
        | u32::from(rop.blend.enabled) << 2
        | u32::from(rop.cull_back) << 3
        | u32::from(rop.color888) << 4;
    words[4] = rop.depth_func;
    words[5] = u32::from(rop.write_mask);
    words[6] = u32::from(rop.blend.rgb.src) | u32::from(rop.blend.rgb.dst) << 4 | u32::from(rop.blend.rgb.op) << 8;
    words[7] = u32::from(rop.blend.alpha.src)
        | u32::from(rop.blend.alpha.dst) << 4
        | u32::from(rop.blend.alpha.op) << 8;
    words[8..12].copy_from_slice(&rop.blend.constant);
    for unit in 0..SAMPLERS {
        if units & (1 << unit) != 0 {
            if let Some((_, mode)) = &state.samplers[unit] {
                words[12 + unit] = sampler_mode_word(*mode);
            }
        }
    }
    let mut bytes = Vec::with_capacity(64);
    for word in words {
        bytes.extend_from_slice(&word.to_le_bytes());
    }
    bytes
}

/// Initial color (RGBA bytes) and depth (binary32) of the draw target.
fn target_contents(mem: &[u8], target: &Target) -> (Vec<u8>, Vec<u8>) {
    let width = target.width as usize;
    let height = target.height as usize;
    let mut color = Vec::with_capacity(width * height * 4);
    let mut depth = Vec::with_capacity(width * height * 4);
    for y in 0..height {
        for x in 0..width {
            let at = target.color_offset(x, y);
            color.extend_from_slice(&mem[at..at + 4]);
            let at = target.z_base as usize + y * target.z_stride as usize + x * 4;
            let bits = u32::from_be_bytes(mem[at..at + 4].try_into().unwrap());
            depth.extend_from_slice(&f32::from_bits(bits).to_ne_bytes());
        }
    }
    (color, depth)
}

fn screen_position(position: &[f32; 4], width: u32, height: u32) -> (i64, i64) {
    let inv = fmath::rcp(position[3]);
    let sx = fmath::mul(fmath::add(fmath::mul(position[0], inv), 1.0), width as f32 * 0.5);
    let sy = fmath::mul(fmath::sub(1.0, fmath::mul(position[1], inv)), height as f32 * 0.5);
    (fmath::mul(sx, 16.0).round_ties_even() as i64, fmath::mul(sy, 16.0).round_ties_even() as i64)
}

fn screen_coverage(
    triangle: &[pipeline::ClipVertex; 3],
    cull_back: bool,
    width: u32,
    height: u32,
) -> Option<Coverage> {
    let points: [(i64, i64); 3] = std::array::from_fn(|i| screen_position(&triangle[i].position, width, height));
    Coverage::new(points, cull_back, width, height)
}

/// Runs one `DRAW_V2` on the GPU and writes the target back into VRAM. Returns
/// `None` when the GPU path is unavailable or failed, in which case the caller
/// must use the CPU pipeline (VRAM is untouched).
pub fn draw_target(
    mem: &mut [u8],
    state: &DrawState<'_>,
    vs: &Program,
    vs_constants: &[[f32; 4]; CONSTANTS],
    attributes: &[[f32; 4]],
    indices: &[u32],
    topology: u32,
) -> Option<RasterStats> {
    with_engine(|engine| engine.draw(mem, state, vs, vs_constants, attributes, indices, topology)).flatten()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::devices::vpu::shader::{Cond, encode_control, encode, encode_h, src};

    fn program(stage: u32, code: &[[u32; 4]]) -> Program {
        shader::decode(stage, &code.iter().flatten().copied().collect::<Vec<_>>()).unwrap()
    }

    fn validate(source: &str) {
        let module = match naga::front::wgsl::parse_str(source) {
            Ok(module) => module,
            Err(error) => panic!("{}", error.emit_to_string(source)),
        };
        let mut validator = naga::valid::Validator::new(
            naga::valid::ValidationFlags::all(),
            naga::valid::Capabilities::all(),
        );
        if let Err(error) = validator.validate(&module) {
            panic!("{error:?}");
        }
    }

    #[test]
    fn generated_wgsl_validates() {
        let o0 = (Bank::Output, 0, 0xf);
        let vs = program(
            0,
            &[
                encode(Op::Mov, o0, false, 0, &[src(Bank::Input, 0)]),
                encode(Op::Mov, (Bank::Output, 1, 0xf), false, 0, &[src(Bank::Input, 1)]),
            ],
        );
        validate(&vertex_wgsl(&vs));
        let fs = program(1, &[encode(Op::Mov, o0, false, 0, &[src(Bank::Input, 1)])]);
        validate(&raster_wgsl(&fs).0);
        // Every arithmetic opcode, the three texture instructions and KIL.
        let temp = |n: u8| src(Bank::Temp, n);
        let dst = |n: u8| (Bank::Temp, n, 0xf);
        let c = |n: u8| src(Bank::Const, n);
        let v1 = src(Bank::Input, 1);
        let v2 = src(Bank::Input, 2);
        let fs = program(
            1,
            &[
                encode(Op::Mul, dst(0), false, 0, &[v1, c(0)]),
                encode(Op::Add, dst(1), false, 0, &[temp(0), c(1)]),
                encode(Op::Dp3, dst(2), false, 0, &[v2, c(2)]),
                encode(Op::Dp4, dst(3), false, 0, &[v2, c(2)]),
                encode(Op::Min, dst(4), false, 0, &[temp(1), temp(2)]),
                encode(Op::Max, dst(5), false, 0, &[temp(1), temp(3)]),
                encode(Op::Slt, dst(6), false, 0, &[temp(1), temp(2)]),
                encode(Op::Sge, dst(7), false, 0, &[temp(1), temp(2)]),
                encode(Op::Cmp, dst(8), false, 0, &[c(0), temp(1), temp(2)]),
                encode(Op::Frc, dst(9), false, 0, &[temp(1)]),
                encode(Op::Flr, dst(10), false, 0, &[temp(1)]),
                encode(Op::Rcp, dst(11), false, 0, &[temp(1)]),
                encode(Op::Rsq, dst(12), false, 0, &[temp(1)]),
                encode(Op::Ex2, dst(13), false, 0, &[temp(1)]),
                encode(Op::Lg2, dst(14), false, 0, &[temp(1)]),
                encode(Op::Tex, dst(15), false, 0, &[v2]),
                encode(Op::Txb, dst(0), false, 1, &[v2]),
                encode(Op::Txl, dst(0), false, 2, &[v2]),
                encode(Op::Mad, o0, true, 0, &[temp(5), temp(6), temp(7)]),
                encode(Op::Kil, (Bank::Input, 0, 0), false, 0, &[temp(9)]),
                encode(Op::Mov, (Bank::Output, 1, 0x1), false, 0, &[temp(8)]),
            ],
        );
        validate(&raster_wgsl(&fs).0);
        // FP16 FS precision mode.
        let fs = program(0x11, &[encode(Op::Mov, o0, false, 0, &[src(Bank::Input, 1)])]);
        validate(&raster_wgsl(&fs).0);
        // v2.1: H flag, colour-8, packed FP16 and TEX8.
        let fs = program(
            1,
            &[
                encode_h(Op::Mov, dst(0), false, 0, true, &[v1]),
                encode(Op::Pk8, dst(1), false, 0, &[v1]),
                encode(Op::Mul8, dst(2), false, 0, &[temp(0), temp(1)]),
                encode(Op::Up8, o0, false, 0, &[temp(2)]),
            ],
        );
        validate(&raster_wgsl(&fs).0);
        let fs = program(
            1,
            &[
                encode(Op::Pkh, dst(0), false, 0, &[v1, v2]),
                encode(Op::Padd, dst(1), false, 0, &[temp(0), temp(0)]),
                encode(Op::Uph0, o0, false, 0, &[temp(1)]),
            ],
        );
        validate(&raster_wgsl(&fs).0);
        let fs = program(
            1,
            &[
                encode(Op::Tex8, dst(0), false, 0, &[v2]),
                encode(Op::Up8, o0, false, 0, &[temp(0)]),
            ],
        );
        validate(&raster_wgsl(&fs).0);
        // VSIv2: every control instruction, LDC and a depth write, VS and FS.
        let ctrl = |op, cond, srcs: &[u32]| encode_control(op, cond, 0, srcs);
        let body = |out: u32| {
            vec![
                encode_control(Op::Loop, Cond::Always, 4, &[]),
                encode_control(Op::Loop, Cond::Always, 8, &[c(2)]),
                ctrl(Op::If, Cond::Lt, &[temp(0), c(0)]),
                encode(Op::Ldc, dst(1), false, 0, &[c(16), temp(0)]),
                ctrl(Op::Brk, Cond::Always, &[]),
                ctrl(Op::Else, Cond::Always, &[]),
                ctrl(Op::Cont, Cond::Ne, &[temp(1), c(0)]),
                ctrl(Op::Brk, Cond::Ge, &[temp(1), c(0)]),
                ctrl(Op::If, Cond::Eq, &[temp(1), c(0)]),
                ctrl(Op::Cont, Cond::Always, &[]),
                ctrl(Op::Endif, Cond::Always, &[]),
                ctrl(Op::Endif, Cond::Always, &[]),
                encode(Op::Add, dst(0), false, 0, &[temp(0), c(1)]),
                ctrl(Op::Endloop, Cond::Always, &[]),
                ctrl(Op::Endloop, Cond::Always, &[]),
                encode(Op::Mov, o0, false, 0, &[out]),
                encode(Op::Mov, (Bank::Output, 1, 0x1), false, 0, &[temp(0)]),
            ]
        };
        validate(&vertex_wgsl(&program(0x100, &body(temp(1)))));
        validate(&raster_wgsl(&program(0x101, &body(temp(1)))).0);
    }
}
