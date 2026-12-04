//! `cge3d [frames] [hold]`: 64 rotating cubes on a 320x240 VPU scene, paced by
//! FB_WAIT_VSYNC (doc/spec_CGE.md phase 3). The model and a 1x1 white texture
//! are uploaded once, then each frame sends VIEW/PROJECTION and, for the
//! objects inside the frustum, MODEL and DRAW_MODEL (spec_CGE.md §9.1).
//! Prints the VSyncs it missed after the stream is closed.
#![no_std]

extern crate alloc;

use alloc::vec::Vec;
use cge::camera::{Camera, Frustum};
use cge::vpu::{self, CommandBuffer, Shading, Triangle, Vertex};
use cge::{Fx, mat::Mat4, trig, vec::Vec3};
use cge_fnd::{Frame, Vpu};

fnd::main!(run);

const COUNT: usize = 64;
const MODEL_ID: u32 = 1;
const TEXTURE_ID: u32 = 1;
const TEXEL_WHITE: u16 = 0xFFFF;
const RADIUS: Fx = Fx::from_int(2);
const DEG60: trig::Angle = (60u32 * 65536 / 360) as u16;
const FOREVER: u32 = 0xFFFF_FFFF;

fn parse(s: Option<&str>, default: u32) -> u32 {
    s.and_then(|s| {
        let mut n = 0u32;
        for c in s.bytes() {
            if !c.is_ascii_digit() {
                return None;
            }
            n = n.checked_mul(10)?.checked_add((c - b'0') as u32)?;
        }
        if s.is_empty() { None } else { Some(n) }
    })
    .unwrap_or(default)
}

fn run() -> i32 {
    let frames = parse(fnd::arg(1), 120);
    let hold = fnd::args().any(|a| a == "hold");
    match play(frames, hold) {
        Ok((missed, max_gap)) => {
            // Printed after play() returns: closing /dev/fb0 restores the console text it saved.
            fnd::println!("cge-3d frames={} objects={} missed={} max_gap={}", frames, COUNT, missed, max_gap);
            0
        }
        Err(e) => {
            fnd::eprintln!("cge-3d: {}", e);
            1
        }
    }
}

fn vertex(x: i32, y: i32, z: i32) -> Vertex {
    Vertex::new(Vec3::new(Fx::from_int(x), Fx::from_int(y), Fx::from_int(z)), Vec3::ZERO, 0)
}

/// A unit cube, one colour per face. The VPU model record stores the colour
/// in every vertex; `Shading::Flat` uses vertex 0.
fn cube() -> Vec<Triangle> {
    let mut tris = Vec::with_capacity(12);
    let faces: [([Vertex; 4], u32); 6] = [
        ([vertex(1, -1, -1), vertex(1, 1, -1), vertex(1, 1, 1), vertex(1, -1, 1)], vpu::rgba(240, 60, 60, 255)),
        ([vertex(-1, -1, 1), vertex(-1, 1, 1), vertex(-1, 1, -1), vertex(-1, -1, -1)], vpu::rgba(60, 200, 90, 255)),
        ([vertex(-1, 1, -1), vertex(-1, 1, 1), vertex(1, 1, 1), vertex(1, 1, -1)], vpu::rgba(70, 120, 240, 255)),
        ([vertex(-1, -1, 1), vertex(-1, -1, -1), vertex(1, -1, -1), vertex(1, -1, 1)], vpu::rgba(230, 200, 60, 255)),
        ([vertex(-1, -1, 1), vertex(1, -1, 1), vertex(1, 1, 1), vertex(-1, 1, 1)], vpu::rgba(60, 210, 220, 255)),
        ([vertex(1, -1, -1), vertex(-1, -1, -1), vertex(-1, 1, -1), vertex(1, 1, -1)], vpu::rgba(220, 70, 200, 255)),
    ];
    for (quad, color) in faces {
        let mut v = [quad[0], quad[1], quad[2]];
        for x in &mut v { x.color = color; }
        tris.push(Triangle { texture: TEXTURE_ID, vertices: v });
        let mut v = [quad[0], quad[2], quad[3]];
        for x in &mut v { x.color = color; }
        tris.push(Triangle { texture: TEXTURE_ID, vertices: v });
    }
    tris
}

fn grid() -> [Vec3; COUNT] {
    let mut positions = [Vec3::ZERO; COUNT];
    let coords = [-6, -2, 2, 6];
    let mut i = 0;
    for x in coords {
        for y in coords {
            for z in coords {
                positions[i] = Vec3::new(Fx::from_int(x), Fx::from_int(y), Fx::from_int(z));
                i += 1;
            }
        }
    }
    positions
}

fn play(frames: u32, hold: bool) -> fnd::Result<(u32, u32)> {
    let frame = Frame::open()?;
    let vpu = Vpu::open()?;

    // Load-time upload: a 1x1 white texture and the cube model. Retry a short
    // write; the FIFO drains once per VDP frame, so wait for idle between tries.
    let mut load = Vec::with_capacity(512);
    vpu::texture_upload(&mut load, TEXTURE_ID, 1, 1, &[TEXEL_WHITE]);
    vpu::model_upload(&mut load, MODEL_ID, &cube());
    let mut sent = 0;
    while sent < load.len() {
        let n = vpu.submit(&load[sent..])?;
        if n == 0 {
            vpu.wait_idle(FOREVER)?;
        } else {
            sent += n;
        }
    }

    let camera_view = Camera::look_at(
        Vec3::new(Fx::ZERO, Fx::ZERO, Fx::from_int(22)),
        Vec3::ZERO,
        Vec3::new(Fx::ZERO, Fx::ONE, Fx::ZERO),
    );
    let camera = Camera::new(camera_view, Camera::perspective(DEG60, Fx::ratio(4, 3), Fx::ONE, Fx::from_int(100)));
    let frustum: Frustum = camera.frustum();
    let positions = grid();
    let mut commands = CommandBuffer::with_capacity(2 * 18 + COUNT * 21 + 8);

    let mut last = frame.vsync_now(0)?;
    let mut missed = 0u32;
    let mut max_gap = 0u32;
    let mut shown = 0u32;
    let mut angle: trig::Angle = 0;
    while shown < frames || hold {
        commands.clear();
        // The VPU keeps its color and depth planes across frames; clear both so
        // the previous frame's depth cannot reject this frame's pixels.
        commands.clear_target(3, 0x0000_0000, 0x3F80_0000);
        commands.set_matrix(vpu::MATRIX_VIEW, &camera.view);
        commands.set_matrix(vpu::MATRIX_PROJECTION, &camera.projection);
        for (i, position) in positions.iter().enumerate() {
            if !frustum.visible(*position, RADIUS) {
                continue;
            }
            let spin = angle.wrapping_add((i as u32 * 2113) as u16);
            let model = Mat4::translation(*position)
                .mul(&Mat4::rotation_y(spin))
                .mul(&Mat4::rotation_x(spin.wrapping_mul(3)));
            commands.set_matrix(vpu::MATRIX_MODEL, &model);
            commands.draw_model(MODEL_ID, Shading::Flat);
        }
        // A short write drops the rest of this frame; the next frame starts with
        // VIEW/PROJECTION again, so the stale state cannot leak into it.
        let _ = vpu.submit(commands.as_slice())?;
        angle = angle.wrapping_add(160);
        if shown < frames {
            shown += 1;
            if shown == frames && !hold {
                break;
            }
        }
        let now = frame.wait_vsync(last)?;
        let gap = now.wrapping_sub(last);
        if shown <= frames {
            missed += gap.saturating_sub(1);
        }
        max_gap = max_gap.max(gap);
        last = now;
    }
    Ok((missed, max_gap))
}
