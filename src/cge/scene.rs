//! シーン（§7、§13）。ファイルは YAML、パックの中は固定長レコードの `SCENE`。
//! 読み込みは `sdk/rust/cge/src/scene.rs`。
//!
//! `SCENE`（big-endian）: `capacity` `u32`、`count` `u32`、続いて 40 byte のレコード × `count`。
//!
//! | offset | 内容 |
//! |---:|---|
//! | 0 | 種類 `u32`（0 = なし、1 = スプライト、2 = モデル） |
//! | 4 | アセットの ID `u32`（名前の FNV-1a） |
//! | 8 | `tag` `u32` |
//! | 12 | 位置 x、y、z（`Fx` 16.16、`i32`） |
//! | 24 | 回転 x、y、z（`u16`、65536 = 360°） |
//! | 30 | flags `u16`（bit0 = 左右反転、bit1 = 上下反転） |
//! | 32 | 拡大（`Fx`） |
//! | 36 | パレット base `u8`（8 色単位の番号）、優先度 `u8`、フレーム `u16` |

use serde::{Deserialize, Serialize};

use super::pack::name_id;

pub const RECORD_LEN: usize = 40;
pub const ENTITY_NONE: u32 = 0;
pub const ENTITY_SPRITE: u32 = 1;
pub const ENTITY_MODEL: u32 = 2;
pub const DEFAULT_CAPACITY: u32 = 1024;

fn one() -> f64 {
    1.0
}

fn capacity() -> u32 {
    DEFAULT_CAPACITY
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct EntityDef {
    /// スプライトのアセット名（`sprite` か `model` のどちらか一方、または両方なし）。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub sprite: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub model: Option<String>,
    #[serde(default)]
    pub tag: u32,
    #[serde(default)]
    pub x: f64,
    #[serde(default)]
    pub y: f64,
    #[serde(default)]
    pub z: f64,
    /// 度。
    #[serde(default)]
    pub rot: [f64; 3],
    #[serde(default = "one")]
    pub scale: f64,
    #[serde(default)]
    pub palette: u8,
    #[serde(default)]
    pub priority: u8,
    #[serde(default)]
    pub frame: u16,
    #[serde(default)]
    pub flip_h: bool,
    #[serde(default)]
    pub flip_v: bool,
}

/// 何も指定しないエンティティ。`scale` は YAML の省略時と同じ 1（0 だとモデルが描けない）。
impl Default for EntityDef {
    fn default() -> Self {
        EntityDef {
            sprite: None,
            model: None,
            tag: 0,
            x: 0.0,
            y: 0.0,
            z: 0.0,
            rot: [0.0; 3],
            scale: one(),
            palette: 0,
            priority: 0,
            frame: 0,
            flip_h: false,
            flip_v: false,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SceneFile {
    #[serde(default = "capacity")]
    pub capacity: u32,
    /// 背景にするタイルマップの名前（`cge.yaml` の `maps` のファイル名）。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub map: Option<String>,
    #[serde(default)]
    pub entities: Vec<EntityDef>,
}

impl Default for SceneFile {
    fn default() -> Self {
        SceneFile { capacity: DEFAULT_CAPACITY, map: None, entities: Vec::new() }
    }
}

impl SceneFile {
    pub fn from_yaml(text: &str) -> Result<Self, String> {
        yaml_serde::from_str(text).map_err(|e| format!("scene YAML: {e}"))
    }

    pub fn to_yaml(&self) -> Result<String, String> {
        yaml_serde::to_string(self).map_err(|e| format!("scene YAML: {e}"))
    }
}

pub fn fx(v: f64) -> Result<i32, String> {
    let s = (v * 65536.0).round();
    if !s.is_finite() || s < f64::from(i32::MIN) || s > f64::from(i32::MAX) {
        return Err(format!("{v} does not fit in 16.16 fixed point"));
    }
    Ok(s as i32)
}

pub fn angle(deg: f64) -> u16 {
    ((deg / 360.0 * 65536.0).round() as i64).rem_euclid(65536) as u16
}

/// `exists(kind, name)` はアセットの存在確認（スプライトは SPR、モデルは MODEL）。
pub fn encode(scene: &SceneFile, mut exists: impl FnMut(u32, &str) -> bool) -> Result<Vec<u8>, String> {
    if scene.capacity == 0 || scene.capacity > 0xFFFF {
        return Err(format!("capacity {} must be 1..=65535 (entity index is 16-bit)", scene.capacity));
    }
    if scene.entities.len() > scene.capacity as usize {
        return Err(format!("{} entities exceed capacity {}", scene.entities.len(), scene.capacity));
    }
    let mut out = Vec::with_capacity(8 + scene.entities.len() * RECORD_LEN);
    out.extend_from_slice(&scene.capacity.to_be_bytes());
    out.extend_from_slice(&(scene.entities.len() as u32).to_be_bytes());
    for (i, e) in scene.entities.iter().enumerate() {
        let ctx = |m: String| format!("entity {i}: {m}");
        let (kind, asset) = match (&e.sprite, &e.model) {
            (Some(_), Some(_)) => return Err(ctx("sprite and model are exclusive".into())),
            (Some(n), None) => {
                if !exists(super::kind::SPR, n) {
                    return Err(ctx(format!("unknown sprite {n:?}")));
                }
                (ENTITY_SPRITE, name_id(n))
            }
            (None, Some(n)) => {
                if !exists(super::kind::MODEL, n) {
                    return Err(ctx(format!("unknown model {n:?}")));
                }
                (ENTITY_MODEL, name_id(n))
            }
            (None, None) => (ENTITY_NONE, 0),
        };
        if e.palette >= 8 {
            return Err(ctx(format!("palette {} must be 0..=7", e.palette)));
        }
        out.extend_from_slice(&kind.to_be_bytes());
        out.extend_from_slice(&asset.to_be_bytes());
        out.extend_from_slice(&e.tag.to_be_bytes());
        for v in [e.x, e.y, e.z] {
            out.extend_from_slice(&fx(v).map_err(&ctx)?.to_be_bytes());
        }
        for d in e.rot {
            out.extend_from_slice(&angle(d).to_be_bytes());
        }
        let flags = u16::from(e.flip_h) | u16::from(e.flip_v) << 1;
        out.extend_from_slice(&flags.to_be_bytes());
        out.extend_from_slice(&fx(e.scale).map_err(&ctx)?.to_be_bytes());
        out.push(e.palette * 8);
        out.push(e.priority);
        out.extend_from_slice(&e.frame.to_be_bytes());
    }
    if let Some(map) = &scene.map {
        if !exists(super::kind::TILEMAP, map) {
            return Err(format!("unknown tile map {map:?}"));
        }
        out.extend_from_slice(&name_id(map).to_be_bytes());
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cge::kind;

    #[test]
    fn yaml_defaults_and_unknown_fields() {
        let s = SceneFile::from_yaml("entities:\n  - sprite: ship\n    x: 1.5\n").unwrap();
        assert_eq!(s.capacity, 1024);
        assert_eq!(s.entities[0].scale, 1.0);
        assert!(SceneFile::from_yaml("entities:\n  - spirte: ship\n").is_err());
        let back = SceneFile::from_yaml(&s.to_yaml().unwrap()).unwrap();
        assert_eq!(back, s);
    }

    #[test]
    fn record_layout() {
        let s = SceneFile {
            capacity: 16,
            map: None,
            entities: vec![EntityDef {
                sprite: Some("ship".into()),
                tag: 7,
                x: 1.5,
                y: -2.0,
                z: 0.0,
                rot: [90.0, -90.0, 360.0],
                scale: 2.0,
                palette: 3,
                priority: 9,
                frame: 4,
                flip_h: true,
                ..Default::default()
            }],
        };
        let b = encode(&s, |k, n| k == kind::SPR && n == "ship").unwrap();
        assert_eq!(b.len(), 8 + RECORD_LEN);
        let w = |at: usize| u32::from_be_bytes(b[at..at + 4].try_into().unwrap());
        assert_eq!((w(0), w(4)), (16, 1));
        assert_eq!(w(8), ENTITY_SPRITE);
        assert_eq!(w(12), name_id("ship"));
        assert_eq!(w(16), 7);
        assert_eq!(w(20) as i32, 0x0001_8000);
        assert_eq!(w(24) as i32, -0x0002_0000);
        assert_eq!(&b[32..40], &[0x40, 0x00, 0xC0, 0x00, 0, 0, 0, 1]); // 90°, -90°, 360° = 0; flags = flip_h
        assert_eq!(w(8 + 32) as i32, 0x0002_0000);
        assert_eq!(&b[8 + 36..8 + 40], &[24, 9, 0, 4]);
    }

    #[test]
    fn validation() {
        let base = EntityDef { sprite: Some("a".into()), ..Default::default() };
        let scene = |e: EntityDef| SceneFile { capacity: 4, map: None, entities: vec![e] };
        assert!(encode(&scene(base.clone()), |_, _| false).unwrap_err().contains("unknown sprite"));
        let both = EntityDef { model: Some("m".into()), ..base.clone() };
        assert!(encode(&scene(both), |_, _| true).unwrap_err().contains("exclusive"));
        let bad = EntityDef { palette: 8, ..base.clone() };
        assert!(encode(&scene(bad), |_, _| true).unwrap_err().contains("palette"));
        let far = EntityDef { x: 1e6, ..base.clone() };
        assert!(encode(&scene(far), |_, _| true).is_err());
        let over = SceneFile { capacity: 1, map: None, entities: vec![base.clone(), base] };
        assert!(encode(&over, |_, _| true).unwrap_err().contains("capacity"));
    }
}
