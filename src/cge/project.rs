//! プロジェクト `cge.yaml`（§13.1）とビルド（`data.cgp` の作成）。
//!
//! ```yaml
//! name: sample
//! target: foundation          # foundation | bare
//! heap_bytes: 2097152
//! palettes: assets/main.pal   # PAL 名はファイル名の拡張子を除いたもの（main）。スプライトの既定のパレット
//! scenes: [scenes/title.yaml] # SCENE 名はファイル名の拡張子を除いたもの（title）
//! assets:
//!   - {name: ship, kind: spr, source: assets/ship.png, frame_w: 16, frame_h: 16, group: 1, collider: [0, 0, 16, 16]}
//!   - {name: crate, kind: tex, source: assets/crate.png}
//!   - {name: cube, kind: model, source: assets/cube.obj, texture: 0, color: "#FFFFFFFF"}
//!   - {name: bgm, kind: music, source: assets/bgm.sgub}
//! ```

use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use std::collections::BTreeMap;

use super::{convert, kind, pack::PackBuilder, png, scene, tilemap};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Target {
    Foundation,
    Bare,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum AssetKind {
    Pal,
    Spr,
    Tileset,
    Tex,
    Model,
    Music,
}

impl AssetKind {
    pub fn pack_kind(self) -> u32 {
        match self {
            AssetKind::Pal => kind::PAL,
            AssetKind::Spr => kind::SPR,
            AssetKind::Tileset => kind::TILESET,
            AssetKind::Tex => kind::TEX,
            AssetKind::Model => kind::MODEL,
            AssetKind::Music => kind::MUSIC,
        }
    }
}

fn white() -> String {
    "#FFFFFFFF".into()
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct AssetDef {
    pub name: String,
    pub kind: AssetKind,
    pub source: PathBuf,
    /// spr: フレームの大きさ。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub frame_w: Option<usize>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub frame_h: Option<usize>,
    /// spr: 使うパレットの名前（省略すると `palettes`）。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub palette: Option<String>,
    /// spr: パレットの 8 色の組の番号（0〜7）。
    #[serde(default)]
    pub group: usize,
    /// spr: 当たり判定 `[x, y, w, h]`。省略するとフレーム全体。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub collider: Option<[i16; 4]>,
    /// model: 三角形の texture 番号。
    #[serde(default)]
    pub texture: u32,
    /// tileset: タイルの大きさ（画素）。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tile_w: Option<usize>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tile_h: Option<usize>,
    /// tileset: `rgb555`（既定）か `index8`。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub format: Option<convert::TileFormat>,
    /// tileset: タイル番号 → 属性名（`solid` `platform` `slope_l` `slope_r` `hazard`）。
    #[serde(default, skip_serializing_if = "BTreeMap::is_empty")]
    pub attrs: BTreeMap<u32, Vec<String>>,
    /// model: 頂点色 `#RRGGBB` か `#RRGGBBAA`。
    #[serde(default = "white")]
    pub color: String,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Project {
    pub name: String,
    pub target: Target,
    #[serde(default)]
    pub heap_bytes: u32,
    #[serde(default)]
    pub palettes: Option<PathBuf>,
    #[serde(default)]
    pub scenes: Vec<PathBuf>,
    /// タイルマップ（YAML）。名前はファイル名の拡張子を除いたもの。
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub maps: Vec<PathBuf>,
    #[serde(default)]
    pub assets: Vec<AssetDef>,
}

impl Project {
    pub fn from_yaml(text: &str) -> Result<Self, String> {
        yaml_serde::from_str(text).map_err(|e| format!("cge.yaml: {e}"))
    }

    pub fn to_yaml(&self) -> Result<String, String> {
        yaml_serde::to_string(self).map_err(|e| format!("cge.yaml: {e}"))
    }

    pub fn load(dir: &Path) -> Result<Self, String> {
        let path = dir.join("cge.yaml");
        let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        Self::from_yaml(&text)
    }
}

pub struct Built {
    pub pack: Vec<u8>,
    /// 1 行 1 エントリの報告（種類、名前、大きさ）。
    pub report: Vec<String>,
}

fn stem(p: &Path) -> Result<String, String> {
    p.file_stem().and_then(|s| s.to_str()).map(str::to_string).ok_or_else(|| format!("bad file name {}", p.display()))
}

pub(crate) fn parse_color(s: &str) -> Result<u32, String> {
    let h = s.trim_start_matches('#');
    let ok = h.bytes().all(|b| b.is_ascii_hexdigit());
    match (h.len(), ok) {
        (6, true) => Ok(u32::from_str_radix(h, 16).unwrap() << 8 | 0xFF),
        (8, true) => Ok(u32::from_str_radix(h, 16).unwrap()),
        _ => Err(format!("color {s:?} must be #RRGGBB or #RRGGBBAA")),
    }
}

fn read(path: &Path) -> Result<Vec<u8>, String> {
    std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))
}

pub fn load_palette(path: &Path) -> Result<Vec<[u8; 3]>, String> {
    let ctx = |e: String| format!("{}: {e}", path.display());
    if path.extension().and_then(|e| e.to_str()).is_some_and(|e| e.eq_ignore_ascii_case("png")) {
        convert::palette_from_image(&png::decode(&read(path)?).map_err(ctx)?).map_err(ctx)
    } else {
        convert::parse_pal_text(&String::from_utf8(read(path)?).map_err(|e| ctx(e.to_string()))?).map_err(ctx)
    }
}

/// SPR の変換（ビルドとエディタのプレビューで共有する）。`palettes` は宣言済みの PAL。
pub fn convert_sprite(
    a: &AssetDef,
    dir: &Path,
    palettes: &[(String, Vec<[u8; 3]>)],
    default_palette: Option<&str>,
) -> Result<Vec<u8>, String> {
    let ctx = |e: String| format!("asset {:?}: {e}", a.name);
    let src = dir.join(&a.source);
    let img = png::decode(&read(&src).map_err(ctx)?).map_err(|e| ctx(format!("{}: {e}", src.display())))?;
    let fw = a.frame_w.unwrap_or(img.width);
    let fh = a.frame_h.unwrap_or(img.height);
    let pname = a.palette.as_deref().or(default_palette);
    let pal: &[[u8; 3]] = match pname {
        Some(n) => &palettes
            .iter()
            .find(|(m, _)| m == n)
            .ok_or_else(|| ctx(format!("unknown palette {n:?} (declare it before the sprite)")))?
            .1,
        None if img.indices.is_some() => &[],
        None => return Err(ctx("an RGBA sprite needs a palette (set `palette:` or the project's `palettes:`)".into())),
    };
    if a.group > 7 {
        return Err(ctx(format!("group {} must be 0..=7", a.group)));
    }
    let c = a.collider.unwrap_or([0, 0, fw as i16, fh as i16]);
    convert::sprite_sheet(&img, fw, fh, pal, a.group, convert::Collider { x: c[0], y: c[1], w: c[2], h: c[3] }).map_err(ctx)
}

/// プロジェクトのディレクトリからパックを作る。参照するファイルはこのディレクトリからの相対パス。
pub fn build(dir: &Path) -> Result<Built, String> {
    let project = Project::load(dir)?;
    build_project(&project, dir)
}

pub fn build_project(project: &Project, dir: &Path) -> Result<Built, String> {
    let mut pack = PackBuilder::new();
    let mut report = Vec::new();
    let mut palettes: Vec<(String, Vec<[u8; 3]>)> = Vec::new();
    let mut tilesets: Vec<(String, usize, Vec<u8>)> = Vec::new();
    let mut add = |pack: &mut PackBuilder, k: u32, label: &str, name: &str, data: Vec<u8>| -> Result<(), String> {
        report.push(format!("{label:<6} {name:<24} {} bytes", data.len()));
        pack.add(k, name, data)
    };

    let default_palette = match &project.palettes {
        Some(p) => {
            let name = stem(p)?;
            let pal = load_palette(&dir.join(p))?;
            add(&mut pack, kind::PAL, "pal", &name, convert::palette_bytes(&pal))?;
            palettes.push((name.clone(), pal));
            Some(name)
        }
        None => None,
    };
    for a in &project.assets {
        let ctx = |e: String| format!("asset {:?}: {e}", a.name);
        let src = dir.join(&a.source);
        match a.kind {
            AssetKind::Pal => {
                let pal = load_palette(&src).map_err(ctx)?;
                add(&mut pack, kind::PAL, "pal", &a.name, convert::palette_bytes(&pal))?;
                palettes.push((a.name.clone(), pal));
            }
            AssetKind::Spr => {
                let data = convert_sprite(a, dir, &palettes, default_palette.as_deref())?;
                add(&mut pack, kind::SPR, "spr", &a.name, data)?;
            }
            AssetKind::Tileset => {
                let img = png::decode(&read(&src).map_err(ctx)?).map_err(|e| ctx(format!("{}: {e}", src.display())))?;
                let (tw, th) = (a.tile_w.unwrap_or(img.width), a.tile_h.unwrap_or(img.height));
                let (data, count) = convert::tileset(&img, tw, th, a.format.unwrap_or_default()).map_err(ctx)?;
                let mut flags = vec![0u8; count];
                for (tile, names) in &a.attrs {
                    let slot = flags.get_mut(*tile as usize).ok_or_else(|| ctx(format!("attrs: tile {tile} out of range (0..{count})")))?;
                    for n in names {
                        *slot |= tilemap::attr_flag(n).ok_or_else(|| ctx(format!("unknown tile attribute {n:?}")))?;
                    }
                }
                tilesets.push((a.name.clone(), count, flags));
                add(&mut pack, kind::TILESET, "tiles", &a.name, data)?;
            }
            AssetKind::Tex => {
                let img = png::decode(&read(&src).map_err(ctx)?).map_err(|e| ctx(format!("{}: {e}", src.display())))?;
                add(&mut pack, kind::TEX, "tex", &a.name, convert::texture(&img).map_err(ctx)?)?;
            }
            AssetKind::Model => {
                let text = String::from_utf8(read(&src).map_err(ctx)?).map_err(|e| ctx(e.to_string()))?;
                let color = parse_color(&a.color).map_err(ctx)?;
                add(&mut pack, kind::MODEL, "model", &a.name, convert::obj_model(&text, a.texture, color).map_err(ctx)?)?;
            }
            AssetKind::Music => add(&mut pack, kind::MUSIC, "music", &a.name, read(&src).map_err(ctx)?)?,
        }
    }
    for m in &project.maps {
        let name = stem(m)?;
        let path = dir.join(m);
        let ctx = |e: String| format!("{}: {e}", path.display());
        let text = String::from_utf8(read(&path)?).map_err(|e| ctx(e.to_string()))?;
        let map = tilemap::MapFile::from_yaml(&text).map_err(&ctx)?;
        let (_, count, attrs) = tilesets
            .iter()
            .find(|(n, _, _)| *n == map.tileset)
            .ok_or_else(|| ctx(format!("unknown tileset {:?} (declare it in `assets` as kind tileset)", map.tileset)))?;
        add(&mut pack, kind::TILEMAP, "map", &name, tilemap::encode(&map, *count, attrs).map_err(&ctx)?)?;
    }
    for s in &project.scenes {
        let name = stem(s)?;
        let path = dir.join(s);
        let text = String::from_utf8(read(&path)?).map_err(|e| format!("{}: {e}", path.display()))?;
        let file = scene::SceneFile::from_yaml(&text).map_err(|e| format!("{}: {e}", path.display()))?;
        let data = scene::encode(&file, |k, n| pack.contains(k, n)).map_err(|e| format!("{}: {e}", path.display()))?;
        add(&mut pack, kind::SCENE, "scene", &name, data)?;
    }
    Ok(Built { pack: pack.build(), report })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cge::pack::PackView;

    fn tmpdir(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("cge-project-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("assets")).unwrap();
        std::fs::create_dir_all(d.join("scenes")).unwrap();
        d
    }

    fn write_sample(d: &Path) {
        std::fs::write(d.join("assets/main.pal"), "#000000\n#ff0000\n#00ff00\n").unwrap();
        let px: Vec<u8> = (0..4 * 2).flat_map(|i| if i % 2 == 0 { [255, 0, 0, 255] } else { [0, 255, 0, 255] }).collect();
        std::fs::write(d.join("assets/ship.png"), png::encode_rgba(4, 2, &px)).unwrap();
        std::fs::write(d.join("assets/tri.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n").unwrap();
        std::fs::write(
            d.join("scenes/title.yaml"),
            "entities:\n  - sprite: ship\n    x: 10\n    y: 20\n  - model: tri\n    z: -3\n",
        )
        .unwrap();
        std::fs::write(
            d.join("cge.yaml"),
            "name: t\ntarget: foundation\nheap_bytes: 65536\npalettes: assets/main.pal\nscenes: [scenes/title.yaml]\nassets:\n  - {name: ship, kind: spr, source: assets/ship.png, frame_w: 2, frame_h: 2}\n  - {name: tri, kind: model, source: assets/tri.obj, color: \"#336699\"}\n",
        )
        .unwrap();
    }

    #[test]
    fn builds_a_pack_with_every_kind() {
        let d = tmpdir("ok");
        write_sample(&d);
        let built = build(&d).unwrap();
        let v = PackView::parse(&built.pack).unwrap();
        let e = v.entries().unwrap();
        let kinds: Vec<(u32, &str)> = e.iter().map(|(k, n, _)| (*k, n.as_str())).collect();
        assert_eq!(kinds, vec![(kind::PAL, "main"), (kind::SPR, "ship"), (kind::MODEL, "tri"), (kind::SCENE, "title")]);
        assert_eq!(e[0].2, &[0, 0, 0, 255, 0, 0, 0, 255, 0]);
        assert_eq!(&e[1].2[0..6], &[0, 2, 0, 2, 0, 2]); // 2 frames of 2x2
        assert_eq!(e[3].2.len(), 8 + 2 * scene::RECORD_LEN);
        assert_eq!(built.report.len(), 4);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn reports_which_asset_failed() {
        let d = tmpdir("bad");
        write_sample(&d);
        std::fs::write(d.join("scenes/title.yaml"), "entities:\n  - sprite: nope\n").unwrap();
        let err = build(&d).err().unwrap();
        assert!(err.contains("title.yaml") && err.contains("unknown sprite"), "{err}");
        std::fs::write(d.join("assets/tri.obj"), "v 0 0 0\n").unwrap();
        let err = build(&d).err().unwrap();
        assert!(err.contains("\"tri\"") && err.contains("no faces"), "{err}");
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn rgba_sprite_without_palette_is_an_error() {
        let d = tmpdir("nopal");
        write_sample(&d);
        let mut p = Project::load(&d).unwrap();
        p.palettes = None;
        let err = build_project(&p, &d).err().unwrap();
        assert!(err.contains("needs a palette"), "{err}");
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn yaml_round_trip_and_unknown_keys() {
        let d = tmpdir("yaml");
        write_sample(&d);
        let p = Project::load(&d).unwrap();
        assert_eq!(Project::from_yaml(&p.to_yaml().unwrap()).unwrap(), p);
        assert!(Project::from_yaml("name: x\ntarget: foundation\nbogus: 1\n").is_err());
        assert!(Project::from_yaml("name: x\ntarget: mars\n").is_err());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn builds_tileset_and_tilemap_with_attrs() {
        let d = tmpdir("tiles");
        write_sample(&d);
        std::fs::create_dir_all(d.join("maps")).unwrap();
        let px: Vec<u8> = [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255]].concat();
        std::fs::write(d.join("assets/t.png"), png::encode_rgba(3, 1, &px)).unwrap();
        std::fs::write(d.join("maps/l1.yaml"), "tileset: t\nwidth: 2\nheight: 1\nrows:\n- '0 2'\n").unwrap();
        let mut p = Project::load(&d).unwrap();
        p.maps.push(PathBuf::from("maps/l1.yaml"));
        let mut def = p.assets[0].clone();
        def.name = "t".into();
        def.kind = AssetKind::Tileset;
        def.source = PathBuf::from("assets/t.png");
        def.tile_w = Some(1);
        def.tile_h = Some(1);
        def.attrs.insert(2, vec!["solid".into(), "hazard".into()]);
        p.assets.push(def.clone());
        let built = build_project(&p, &d).unwrap();
        let e = PackView::parse(&built.pack).unwrap().entries().unwrap();
        let map = e.iter().find(|(k, n, _)| *k == kind::TILEMAP && n == "l1").unwrap().2;
        assert_eq!(&map[16..20], &[0, 0, 0, 2]);
        assert_eq!(&map[20..24], &[0, 0, 17, 0]); // solid|hazard on tile 2
        assert!(e.iter().any(|(k, n, _)| *k == kind::TILESET && n == "t"));
        // errors name the map or asset
        std::fs::write(d.join("maps/l1.yaml"), "tileset: t\nwidth: 1\nheight: 1\nrows:\n- '3'\n").unwrap();
        assert!(build_project(&p, &d).err().unwrap().contains("out of range"));
        std::fs::write(d.join("maps/l1.yaml"), "tileset: zz\nwidth: 1\nheight: 1\nrows:\n- '0'\n").unwrap();
        assert!(build_project(&p, &d).err().unwrap().contains("unknown tileset"));
        p.assets.last_mut().unwrap().attrs.insert(9, vec!["solid".into()]);
        assert!(build_project(&p, &d).err().unwrap().contains("out of range"));
        p.assets.last_mut().unwrap().attrs = [(0, vec!["lava".to_string()])].into();
        assert!(build_project(&p, &d).err().unwrap().contains("lava"));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn colors() {
        assert_eq!(parse_color("#336699").unwrap(), 0x336699FF);
        assert_eq!(parse_color("33669980").unwrap(), 0x33669980);
        assert!(parse_color("#12").is_err());
    }
}
