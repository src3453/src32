//! `cge2d [frames] [hold]`（コマンド名にハイフンは使えない: WAX のイメージ ID の規則）: 64 sprites bouncing on a 320x240 screen, paced by FB_WAIT_VSYNC
//! (doc/spec_CGE.md phase 2). Prints how many VSyncs it missed. Sprite 0 stays at (10,10) in the
//! palette's white (foundation/tests/rust checks that pixel); with `hold` the program keeps the
//! screen after the last frame instead of exiting.
#![no_std]

extern crate alloc;

use alloc::vec::Vec;
use cge::Fx;
use cge::entity::{ComponentPool, Entities};
use cge::sprite::{Sprite, SpriteTable, pack_4bpp, priority_from_y};
use cge_fnd::{Frame, Sgc};

fnd::main!(run);

const COUNT: usize = 64;
const SIZE: i32 = 8;
const W: i32 = 320;
const H: i32 = 240;

#[derive(Clone, Copy)]
struct Body {
    x: Fx,
    y: Fx,
    vx: Fx,
    vy: Fx,
}

struct Rng(u32);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 = self.0.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
        self.0 >> 8
    }
}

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
        // Printed after play() returns: closing /dev/fb0 restores the console text it saved.
        Ok((missed, max_gap)) => {
            fnd::println!("cge-2d frames={} missed={} max_gap={}", frames, missed, max_gap);
            0
        }
        Err(e) => {
            fnd::eprintln!("cge-2d: {}", e);
            1
        }
    }
}

fn play(frames: u32, hold: bool) -> fnd::Result<(u32, u32)> {
    let frame = Frame::open()?;
    let sgc = Sgc::open()?;

    // CLUT: entry 0 is black, then 7 colors per 8-color palette; palette p uses entries 8p+1..8p+7.
    let mut clut = [0u8; 64 * 3];
    for p in 0..8usize {
        for i in 1..8usize {
            let e = (p * 8 + i) * 3;
            clut[e] = if p == 0 { 255 } else { 32 + (p as u8 * 28) };
            clut[e + 1] = if p == 0 { 255 } else { 255 - (p as u8 * 24) };
            clut[e + 2] = if p == 0 { 255 } else { 64 + (i as u8 * 24) };
        }
    }
    frame.clut_write(0, &clut)?;

    let pool = sgc.sprite_init(COUNT as u32)?;
    // One pattern: a solid 8x8 block of texel 1 (the palette base picks the color).
    let pattern = pack_4bpp(&[1u8; (SIZE * SIZE) as usize]);
    sgc.pattern_write(0, &pattern)?;
    if pool < pattern.len() as u32 {
        return Err(fnd::Error::BAD_ARG);
    }

    let mut world = Entities::with_capacity(COUNT as u16);
    let mut bodies: ComponentPool<Body> = ComponentPool::with_capacity(COUNT as u16);
    let mut ids = Vec::with_capacity(COUNT);
    let mut rng = Rng(12345);
    for i in 0..COUNT {
        let e = world.spawn().ok_or(fnd::Error::NO_MEMORY)?;
        let still = i == 0;
        let body = Body {
            x: Fx::from_int(if still { 10 } else { (rng.next() % (W - SIZE) as u32) as i32 }),
            y: Fx::from_int(if still { 10 } else { (rng.next() % (H - SIZE) as u32) as i32 }),
            vx: if still { Fx::ZERO } else { Fx::ratio((rng.next() % 5) as i32 - 2, 1) + Fx::ratio(1, 4) },
            vy: if still { Fx::ZERO } else { Fx::ratio((rng.next() % 5) as i32 - 2, 1) - Fx::ratio(1, 4) },
        };
        bodies.insert(e, body);
        ids.push(e);
    }

    let mut table = SpriteTable::new(COUNT);
    let mut last = frame.vsync_now(0)?;
    let mut missed = 0u32;
    let mut shown = 0u32;
    let mut max_gap = 0u32;
    let (lo, hi_x, hi_y) = (Fx::ZERO, Fx::from_int(W - SIZE), Fx::from_int(H - SIZE));
    while shown < frames || hold {
        if shown < frames {
            for (i, e) in ids.iter().enumerate() {
                let b = bodies.get_mut(*e).ok_or(fnd::Error::BAD_ARG)?;
                b.x += b.vx;
                b.y += b.vy;
                if b.x < lo || b.x > hi_x {
                    b.vx = -b.vx;
                    b.x = b.x.clamp(lo, hi_x);
                }
                if b.y < lo || b.y > hi_y {
                    b.vy = -b.vy;
                    b.y = b.y.clamp(lo, hi_y);
                }
                let mut s = Sprite::new(b.x.to_pixel() as i16, b.y.to_pixel() as i16, SIZE as u8, SIZE as u8, 0);
                s.palette = if i == 0 { 0 } else { (8 * (1 + i % 7)) as u8 };
                s.priority = priority_from_y(b.y.to_pixel() * 2);
                table.set(i, s);
            }
            sgc.flush(&mut table)?;
            shown += 1;
            if shown == frames && !hold {
                break;
            }
        }
        let now = frame.wait_vsync(last)?;
        let gap = now.wrapping_sub(last);
        if gap > 1 && shown <= frames {
            missed += gap - 1;
        }
        max_gap = max_gap.max(gap);
        last = now;
    }
    Ok((missed, max_gap))
}
