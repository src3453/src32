//! `data.cgp` のシーンを表示して動かすプレイヤー（doc/spec_CGE.md §13）。
//! エディタが作るゲームは、`Game` を実装して `run` を呼ぶだけの 1 クレートです。
//!
//! 引数: `[frames] [hold]`。`frames` を省くと Esc を押すまで動く。`hold` は最後のフレームの画面を保ったまま待つ。
use alloc::ffi::CString;
use alloc::vec::Vec;

use cge::mat::Mat4;
use cge::pack::{KIND_MODEL, KIND_PAL, KIND_SCENE, KIND_SPR, KIND_TEX, KIND_TILEMAP, KIND_TILESET, Pack};
use cge::scene::{ENTITY_MODEL, ENTITY_SPRITE, Scene};
use cge::sprite::{MAX_SPRITES, SpriteTable};
use cge::tilemap::{TileFormat, Tilemap, Tileset};
use cge::vpu::{self, CommandBuffer, Shading};
use cge::world::{Model, SCREEN_H, SCREEN_W, SpriteSheet, World, background_line, model_matrix, scene_camera};
use fnd::{Error, Result};

use crate::{Frame, INPUT_STATE_BYTES, Input, Sgc, Vpu};

/// HID usage（page 7）。
pub const KEY_ESCAPE: u8 = 41;
pub const KEY_RIGHT: u8 = 79;
pub const KEY_LEFT: u8 = 80;
pub const KEY_DOWN: u8 = 81;
pub const KEY_UP: u8 = 82;

const FOREVER: u32 = 0xFFFF_FFFF;
/// 重ねる順（VDP の GP 番号が大きいほど手前）: 背景 0、モデル 1、スプライト 2。
const GP_MODELS: u32 = 1;
const GP_SPRITES: u32 = 2;

/// `/dev/input` の状態のうち、キーボード。
pub struct Keys([u8; INPUT_STATE_BYTES]);

impl Keys {
    fn bit(&self, base: usize, usage: u8) -> bool {
        let at = base + usage as usize / 32 * 4;
        let word = u32::from_be_bytes([self.0[at], self.0[at + 1], self.0[at + 2], self.0[at + 3]]);
        word >> (usage % 32) & 1 != 0
    }

    pub fn down(&self, usage: u8) -> bool {
        self.bit(0x10, usage)
    }

    /// 前のフレームからの間に押された。
    pub fn pressed(&self, usage: u8) -> bool {
        self.bit(0x30, usage)
    }
}

/// ゲームのロジック。VSync ごとに 1 回呼ばれる。
pub trait Game {
    fn update(&mut self, world: &mut World, keys: &Keys);
}

fn parse_u32(s: &str) -> Option<u32> {
    if s.is_empty() {
        return None;
    }
    s.bytes().try_fold(0u32, |n, c| n.checked_mul(10)?.checked_add((c as char).to_digit(10)?))
}

/// ゲームの `main` から呼ぶ。`path` はパックの絶対パス、`scene` はシーン名の ID（`None` は最初のシーン）。
/// 戻り値はプロセスの終了コード。
pub fn run<G: Game>(path: &str, scene: Option<u32>, game: &mut G) -> i32 {
    let frames = fnd::arg(1).and_then(parse_u32);
    let hold = fnd::args().any(|a| a == "hold");
    match play(path, scene, frames, hold, game) {
        // Printed after play() returns: closing /dev/fb0 restores the console text it saved.
        Ok(s) => {
            fnd::println!("cge: frames={} sprites={} models={}", s.frames, s.sprites, s.models);
            0
        }
        Err(e) => {
            fnd::eprintln!("cge: {}: {}", path, e);
            1
        }
    }
}

struct Summary {
    frames: u32,
    sprites: usize,
    models: usize,
}

fn read_all(path: &str) -> Result<Vec<u8>> {
    let path = CString::new(path).map_err(|_| Error::BAD_ARG)?;
    let mut file = fnd::fs::File::open(&path, fnd::sys::FND_OPEN_READ)?;
    let size = file.stat()?.size_lo as usize;
    let mut data = Vec::new();
    data.try_reserve_exact(size).map_err(|_| Error::NO_MEMORY)?;
    data.resize(size, 0);
    let mut done = 0;
    while done < size {
        let n = file.read(&mut data[done..])?;
        if n == 0 {
            return Err(Error::BAD_ARG);
        }
        done += n;
    }
    Ok(data)
}

struct Assets<'a> {
    whole: &'a [u8],
    pack: Pack<'a>,
}

impl<'a> Assets<'a> {
    fn data(&self, kind: u32, id: u32) -> Result<&'a [u8]> {
        let e = self.pack.find(kind, id).ok_or(Error::NOT_FOUND)?;
        self.pack.slice(self.whole, &e).map_err(|_| Error::BAD_ARG)
    }

    /// パックの中で `kind` の `n` 番目（0 始まり）。
    fn nth(&self, kind: u32, n: usize) -> Option<&'a [u8]> {
        let e = (0..self.pack.len()).filter_map(|i| self.pack.entry(i)).filter(|e| e.kind == kind).nth(n)?;
        self.pack.slice(self.whole, &e).ok()
    }
}

fn draw_background(frame: &Frame, set: Option<(&Tileset<'_>, &Tilemap<'_>)>, camera: [cge::Fx; 2]) -> Result<()> {
    const LINE: usize = SCREEN_W as usize * 2;
    const LINES: usize = 4096 / LINE;
    let mut chunk = [0u8; LINES * LINE];
    frame.seek(0)?;
    let mut y = 0;
    while y < SCREEN_H {
        let n = LINES.min((SCREEN_H - y) as usize);
        for (i, line) in chunk.chunks_exact_mut(LINE).take(n).enumerate() {
            match set {
                Some((set, map)) => background_line(set, map, camera, y + i as i32, line),
                None => line.fill(0),
            }
        }
        frame.write(&chunk[..n * LINE])?;
        y += n as i32;
    }
    Ok(())
}

fn submit_all(vpu: &Vpu, words: &[u32]) -> Result<()> {
    let mut sent = 0;
    while sent < words.len() {
        match vpu.submit(&words[sent..])? {
            0 => vpu.wait_idle(FOREVER)?,
            n => sent += n,
        }
    }
    Ok(())
}

/// アセット ID ごとのスプライトシートと、パターン領域での置き場所。
struct Loaded<'a> {
    id: u32,
    sheet: SpriteSheet<'a>,
    base: u32,
}

fn play<G: Game>(path: &str, scene: Option<u32>, frames: Option<u32>, hold: bool, game: &mut G) -> Result<Summary> {
    let whole = read_all(path)?;
    let assets = Assets { whole: &whole, pack: Pack::parse(&whole).map_err(|_| Error::BAD_ARG)? };
    let scene_data = match scene {
        Some(id) => assets.data(KIND_SCENE, id)?,
        None => assets.nth(KIND_SCENE, 0).ok_or(Error::NOT_FOUND)?,
    };
    let scene = Scene::parse(scene_data).map_err(|_| Error::BAD_ARG)?;
    let mut world = World::from_scene(&scene);

    let background = match scene.map {
        Some(id) => {
            let map = Tilemap::parse(assets.data(KIND_TILEMAP, id)?).map_err(|_| Error::BAD_ARG)?;
            let set = Tileset::parse(assets.data(KIND_TILESET, map.tileset)?).map_err(|_| Error::BAD_ARG)?;
            if set.format != TileFormat::Rgb555 {
                fnd::eprintln!("cge: only RGB555 tile sets can be drawn");
                return Err(Error::BAD_ARG);
            }
            Some((set, map))
        }
        None => None,
    };

    let frame = Frame::open()?;
    frame.set_format_rgb555()?;
    // The first palette in the pack is the project's: the sprites' 64 colours.
    if let Some(pal) = assets.nth(KIND_PAL, 0) {
        let n = pal.len().min(64 * 3) / 3 * 3;
        frame.clut_write(0, &pal[..n])?;
    }
    let background = background.as_ref().map(|(s, m)| (s, m));
    let mut drawn_camera = world.camera;
    draw_background(&frame, background, drawn_camera)?;

    // Sprites: one SAT entry per sprite actor, patterns uploaded once per sheet.
    let sprite_actors: Vec<usize> =
        (0..world.actors.len()).filter(|&i| world.actors[i].kind == ENTITY_SPRITE).collect();
    if sprite_actors.len() > MAX_SPRITES {
        fnd::eprintln!("cge: {} sprites; only {} are shown", sprite_actors.len(), MAX_SPRITES);
    }
    let shown = sprite_actors.len().min(MAX_SPRITES);
    let mut sheets: Vec<Loaded<'_>> = Vec::new();
    let sgc = match shown {
        0 => None,
        _ => {
            let sgc = Sgc::open()?;
            sgc.set_output(GP_SPRITES)?;
            let room = sgc.sprite_init(shown as u32)?;
            let mut used = 0u32;
            for &i in &sprite_actors[..shown] {
                let id = world.actors[i].asset;
                if sheets.iter().any(|s| s.id == id) {
                    continue;
                }
                let sheet = SpriteSheet::parse(assets.data(KIND_SPR, id)?).ok_or(Error::BAD_ARG)?;
                let len = sheet.patterns.len() as u32;
                if len > room - used {
                    return Err(Error::NO_MEMORY);
                }
                for (n, part) in sheet.patterns.chunks(4096).enumerate() {
                    sgc.pattern_write(used + n as u32 * 4096, part)?;
                }
                sheets.push(Loaded { id, sheet, base: used });
                used += len;
            }
            Some(sgc)
        }
    };
    let mut table = SpriteTable::new(shown.max(1));

    // Models: textures first (texture n >= 1 is the n-th TEX of the pack, anything else is white).
    let model_actors: Vec<usize> =
        (0..world.actors.len()).filter(|&i| world.actors[i].kind == ENTITY_MODEL).collect();
    let mut model_ids: Vec<u32> = Vec::new();
    let vpu_dev = match model_actors.is_empty() {
        true => None,
        false => {
            let dev = Vpu::open()?;
            dev.set_output(GP_MODELS)?;
            let mut textures: Vec<u32> = Vec::new();
            for &i in &model_actors {
                let id = world.actors[i].asset;
                if model_ids.contains(&id) {
                    continue;
                }
                let model = Model::parse(assets.data(KIND_MODEL, id)?).ok_or(Error::BAD_ARG)?;
                let mut words = Vec::new();
                for t in model.texture_ids() {
                    if textures.contains(&t) {
                        continue;
                    }
                    textures.push(t);
                    match (t as usize).checked_sub(1).and_then(|n| assets.nth(KIND_TEX, n)) {
                        Some(tex) => texture_command(&mut words, t, tex)?,
                        None => vpu::texture_upload(&mut words, t, 1, 1, &[vpu::WHITE_RGBA4444]),
                    }
                }
                model.upload(model_ids.len() as u32, &mut words);
                submit_all(&dev, &words)?;
                model_ids.push(id);
            }
            Some(dev)
        }
    };
    let camera = scene_camera();
    let mut commands = CommandBuffer::with_capacity(2 * 18 + model_actors.len() * 21 + 8);

    let input = Input::open()?;
    input.grab(true)?;
    let mut keys = Keys([0; INPUT_STATE_BYTES]);

    let mut last = frame.vsync_now(0)?;
    let mut count = 0u32;
    loop {
        input.state(&mut keys.0)?;
        if keys.pressed(KEY_ESCAPE) {
            break;
        }
        // With `hold`, the picture stays after the last frame (screen dumps) until Esc.
        if frames.is_none_or(|n| count < n) {
            game.update(&mut world, &keys);
            if world.camera != drawn_camera {
                drawn_camera = world.camera;
                draw_background(&frame, background, drawn_camera)?;
            }
            if let Some(sgc) = &sgc {
                for (slot, &i) in sprite_actors[..shown].iter().enumerate() {
                    let actor = &world.actors[i];
                    if let Some(l) = sheets.iter().find(|l| l.id == actor.asset) {
                        table.set(slot, l.sheet.sprite(actor, world.camera, l.base));
                    }
                }
                sgc.flush(&mut table)?;
            }
            if let Some(dev) = &vpu_dev {
                commands.clear();
                commands.clear_target(3, 0, 0x3F80_0000);
                commands.set_matrix(vpu::MATRIX_VIEW, &camera.view);
                commands.set_matrix(vpu::MATRIX_PROJECTION, &camera.projection);
                for &i in &model_actors {
                    let actor = &world.actors[i];
                    let Some(model) = model_ids.iter().position(|&id| id == actor.asset) else { continue };
                    if !actor.visible {
                        continue;
                    }
                    let matrix: Mat4 = model_matrix(actor, world.camera);
                    commands.set_matrix(vpu::MATRIX_MODEL, &matrix);
                    commands.draw_model(model as u32, Shading::Flat);
                }
                // A short write drops the rest of this frame; the next one starts over.
                let _ = dev.submit(commands.as_slice())?;
            }
            count += 1;
            if frames == Some(count) && !hold {
                break;
            }
        }
        last = frame.wait_vsync(last)?;
    }
    input.grab(false)?;
    Ok(Summary { frames: count, sprites: shown, models: model_actors.len() })
}

/// `TEX`（幅、高さ、RGBA4444）を `TEXTURE_UPLOAD` にする。1 コマンドは 1 回の IPC（1024 語）まで。
fn texture_command(words: &mut Vec<u32>, id: u32, tex: &[u8]) -> Result<()> {
    let be32 = |at: usize| -> Result<u32> {
        let b = tex.get(at..at + 4).ok_or(Error::BAD_ARG)?;
        Ok(u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
    };
    let (w, h) = (be32(0)?, be32(4)?);
    let texels = (w as usize).checked_mul(h as usize).ok_or(Error::BAD_ARG)?;
    if texels > 2042 {
        fnd::eprintln!("cge: a texture can hold at most 2042 texels");
        return Err(Error::BAD_ARG);
    }
    let data = tex.get(8..8 + texels * 2).ok_or(Error::BAD_ARG)?;
    let texels: Vec<u16> = data.chunks_exact(2).map(|p| u16::from_be_bytes([p[0], p[1]])).collect();
    vpu::texture_upload(words, id, w, h, &texels);
    Ok(())
}
