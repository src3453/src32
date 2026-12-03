//! エディタ `cge_editor` の状態と操作（GUI を含まない。§13）。
//! 画面（imgui）は `src/bin/cge_editor.rs` にあり、ここはホストでテストできる。

use std::path::{Path, PathBuf};

use super::convert::{self, TileFormat};
use super::png;
use super::project::{self, AssetDef, AssetKind, Project};
use super::scene::{EntityDef, SceneFile};
use super::tilemap::{self, MapFile};

pub struct SceneDoc {
    pub name: String,
    pub path: PathBuf,
    pub file: SceneFile,
    dirty: bool,
    undo: Vec<SceneFile>,
    redo: Vec<SceneFile>,
}

pub struct MapDoc {
    pub name: String,
    pub path: PathBuf,
    pub file: MapFile,
    dirty: bool,
    undo: Vec<MapFile>,
    redo: Vec<MapFile>,
}

pub struct Editor {
    pub dir: PathBuf,
    pub project: Project,
    pub scenes: Vec<SceneDoc>,
    pub current: usize,
    pub maps: Vec<MapDoc>,
    /// `Some(i)` のとき、アンドゥ・やり直し・選択はタイルマップ `i` に対して働く。
    pub map_mode: Option<usize>,
    /// 現在のシーンで選択中のエンティティ。
    pub selected: Option<usize>,
    pub project_dirty: bool,
    /// 直前の編集のキー。同じキーが続く間は 1 回のアンドゥにまとめる（ドラッグ、スライダー）。
    group: Option<String>,
}

/// スプライトの 1 フレームのプレビュー（RGBA8）。
pub struct Preview {
    pub width: usize,
    pub height: usize,
    pub rgba: Vec<u8>,
}

const UNDO_LIMIT: usize = 100;

fn scene_name(p: &Path) -> String {
    p.file_stem().and_then(|s| s.to_str()).unwrap_or("scene").to_string()
}

impl Editor {
    pub fn open(dir: &Path) -> Result<Editor, String> {
        let project = Project::load(dir)?;
        let mut scenes = Vec::new();
        for rel in &project.scenes {
            let path = dir.join(rel);
            let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let file = SceneFile::from_yaml(&text).map_err(|e| format!("{}: {e}", path.display()))?;
            scenes.push(SceneDoc { name: scene_name(rel), path, file, dirty: false, undo: vec![], redo: vec![] });
        }
        let mut maps = Vec::new();
        for rel in &project.maps {
            let path = dir.join(rel);
            let text = std::fs::read_to_string(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let file = MapFile::from_yaml(&text).map_err(|e| format!("{}: {e}", path.display()))?;
            maps.push(MapDoc { name: scene_name(rel), path, file, dirty: false, undo: vec![], redo: vec![] });
        }
        Ok(Editor { dir: dir.to_path_buf(), project, scenes, current: 0, maps, map_mode: None, selected: None, project_dirty: false, group: None })
    }

    /// 空のプロジェクト（`cge.yaml` と空のシーン 1 枚）を作って開く。既にあればエラー。
    pub fn create(dir: &Path, name: &str) -> Result<Editor, String> {
        if dir.join("cge.yaml").exists() {
            return Err(format!("{} already has a cge.yaml", dir.display()));
        }
        for d in ["assets", "scenes", "game/src"] {
            std::fs::create_dir_all(dir.join(d)).map_err(|e| format!("{}: {e}", dir.display()))?;
        }
        let project = Project {
            name: name.to_string(),
            target: project::Target::Foundation,
            heap_bytes: 2 * 1024 * 1024,
            palettes: None,
            scenes: vec![PathBuf::from("scenes/main.yaml")],
            maps: vec![],
            assets: vec![],
        };
        let w = |p: PathBuf, t: String| std::fs::write(&p, t).map_err(|e| format!("{}: {e}", p.display()));
        w(dir.join("scenes/main.yaml"), SceneFile::default().to_yaml()?)?;
        w(dir.join("game/src/lib.rs"), super::game::template().to_string())?;
        w(dir.join("cge.yaml"), project.to_yaml()?)?;
        Editor::open(dir)
    }

    pub fn scene(&self) -> Option<&SceneDoc> {
        self.scenes.get(self.current)
    }

    pub fn is_dirty(&self) -> bool {
        self.project_dirty || self.scenes.iter().any(|s| s.dirty) || self.maps.iter().any(|m| m.dirty)
    }

    /// 現在のシーンを変更する。変更前をアンドゥ用に保存し、やり直しを捨てる。
    pub fn edit<R>(&mut self, f: impl FnOnce(&mut SceneFile) -> R) -> Option<R> {
        self.group = None;
        self.edit_inner(true, f)
    }

    /// `edit` と同じだが、`key` が直前の編集と同じなら 1 回のアンドゥにまとめる。
    /// `end_edit_group` かほかの編集で区切る。
    pub fn edit_grouped<R>(&mut self, key: &str, f: impl FnOnce(&mut SceneFile) -> R) -> Option<R> {
        let same = self.group.as_deref() == Some(key);
        self.group = Some(key.to_string());
        self.edit_inner(!same, f)
    }

    pub fn end_edit_group(&mut self) {
        self.group = None;
    }

    fn edit_inner<R>(&mut self, snapshot: bool, f: impl FnOnce(&mut SceneFile) -> R) -> Option<R> {
        let doc = self.scenes.get_mut(self.current)?;
        if snapshot {
            doc.undo.push(doc.file.clone());
            if doc.undo.len() > UNDO_LIMIT {
                doc.undo.remove(0);
            }
        }
        doc.redo.clear();
        doc.dirty = true;
        Some(f(&mut doc.file))
    }

    fn clamp_selection(&mut self) {
        let n = self.scene().map_or(0, |d| d.file.entities.len());
        if self.selected.is_some_and(|i| i >= n) {
            self.selected = n.checked_sub(1);
        }
    }

    pub fn undo(&mut self) -> bool {
        self.group = None;
        if let Some(m) = self.map_mode {
            let Some(doc) = self.maps.get_mut(m) else { return false };
            let Some(prev) = doc.undo.pop() else { return false };
            doc.redo.push(std::mem::replace(&mut doc.file, prev));
            doc.dirty = true;
            return true;
        }
        let Some(doc) = self.scenes.get_mut(self.current) else { return false };
        let Some(prev) = doc.undo.pop() else { return false };
        doc.redo.push(std::mem::replace(&mut doc.file, prev));
        doc.dirty = true;
        self.clamp_selection();
        true
    }

    pub fn redo(&mut self) -> bool {
        self.group = None;
        if let Some(m) = self.map_mode {
            let Some(doc) = self.maps.get_mut(m) else { return false };
            let Some(next) = doc.redo.pop() else { return false };
            doc.undo.push(std::mem::replace(&mut doc.file, next));
            doc.dirty = true;
            return true;
        }
        let Some(doc) = self.scenes.get_mut(self.current) else { return false };
        let Some(next) = doc.redo.pop() else { return false };
        doc.undo.push(std::mem::replace(&mut doc.file, next));
        doc.dirty = true;
        self.clamp_selection();
        true
    }

    /// 新しいエンティティを足して選択する。容量いっぱいなら `None`。
    pub fn add_entity(&mut self, def: EntityDef) -> Option<usize> {
        let doc = self.scenes.get(self.current)?;
        if doc.file.entities.len() >= doc.file.capacity as usize {
            return None;
        }
        let i = self.edit(|s| {
            s.entities.push(def);
            s.entities.len() - 1
        })?;
        self.selected = Some(i);
        Some(i)
    }

    pub fn remove_selected(&mut self) -> bool {
        let Some(i) = self.selected else { return false };
        if self.scene().is_none_or(|d| i >= d.file.entities.len()) {
            return false;
        }
        self.edit(|s| s.entities.remove(i));
        self.clamp_selection();
        true
    }

    pub fn duplicate_selected(&mut self) -> Option<usize> {
        let i = self.selected?;
        let mut copy = self.scene()?.file.entities.get(i)?.clone();
        copy.x += 8.0;
        copy.y += 8.0;
        self.add_entity(copy)
    }

    /// 2D ビューのドラッグ用。続けて呼ぶ間は 1 回のアンドゥ（`end_edit_group` で区切る）。
    pub fn move_entity(&mut self, i: usize, x: f64, y: f64) {
        if self.scene().is_some_and(|d| i < d.file.entities.len()) {
            self.edit_grouped(&format!("move{i}"), |s| {
                s.entities[i].x = x;
                s.entities[i].y = y;
            });
        }
    }

    /// マップを変更する。`key` が直前と同じなら 1 回のアンドゥにまとめる（`end_edit_group` で区切る）。
    fn edit_map(&mut self, m: usize, key: &str, f: impl FnOnce(&mut MapFile)) -> bool {
        let same = self.group.as_deref() == Some(key);
        let Some(doc) = self.maps.get_mut(m) else { return false };
        if !same {
            doc.undo.push(doc.file.clone());
            if doc.undo.len() > UNDO_LIMIT {
                doc.undo.remove(0);
            }
        }
        self.group = Some(key.to_string());
        doc.redo.clear();
        doc.dirty = true;
        f(&mut doc.file);
        true
    }

    /// セル `(x, y)` にタイル `tile` を置く。範囲外・同じ値なら何もしない。続けて呼ぶ間は 1 回のアンドゥ。
    pub fn paint(&mut self, m: usize, x: usize, y: usize, tile: u16) -> bool {
        let Some(doc) = self.maps.get(m) else { return false };
        let Ok(mut cells) = doc.file.cells() else { return false };
        let w = doc.file.width;
        if x >= w || y >= doc.file.height || cells[y * w + x] == tile {
            return false;
        }
        cells[y * w + x] = tile;
        self.edit_map(m, "paint", |f| f.set_cells(&cells))
    }

    /// つながった同じタイルを塗りつぶす（上下左右）。
    pub fn flood_fill(&mut self, m: usize, x: usize, y: usize, tile: u16) -> bool {
        let Some(doc) = self.maps.get(m) else { return false };
        let Ok(mut cells) = doc.file.cells() else { return false };
        let (w, h) = (doc.file.width, doc.file.height);
        if x >= w || y >= h || cells[y * w + x] == tile {
            return false;
        }
        let from = cells[y * w + x];
        let mut stack = vec![(x, y)];
        while let Some((cx, cy)) = stack.pop() {
            if cells[cy * w + cx] != from {
                continue;
            }
            cells[cy * w + cx] = tile;
            if cx > 0 { stack.push((cx - 1, cy)); }
            if cx + 1 < w { stack.push((cx + 1, cy)); }
            if cy > 0 { stack.push((cx, cy - 1)); }
            if cy + 1 < h { stack.push((cx, cy + 1)); }
        }
        self.group = None;
        self.edit_map(m, "fill", |f| f.set_cells(&cells))
    }

    /// 大きさを変える。広がった部分はタイル 0、縮めた部分は捨てる。
    pub fn resize_map(&mut self, m: usize, width: usize, height: usize) -> Result<(), String> {
        let doc = self.maps.get(m).ok_or("no such map")?;
        if width == 0 || height == 0 || width > tilemap::MAX_SIDE || height > tilemap::MAX_SIDE {
            return Err(format!("map size {width}x{height} must be 1..={} per side", tilemap::MAX_SIDE));
        }
        let old = doc.file.cells()?;
        let (ow, oh) = (doc.file.width, doc.file.height);
        let mut cells = vec![0u16; width * height];
        for y in 0..height.min(oh) {
            for x in 0..width.min(ow) {
                cells[y * width + x] = old[y * ow + x];
            }
        }
        self.group = None;
        self.edit_map(m, "resize", |f| {
            f.width = width;
            f.height = height;
            f.set_cells(&cells);
        });
        Ok(())
    }

    pub fn add_map(&mut self, name: &str, tileset: &str, width: usize, height: usize) -> Result<(), String> {
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-') {
            return Err(format!("map name {name:?} must be letters, digits, '_' or '-'"));
        }
        if self.maps.iter().any(|m| m.name == name) {
            return Err(format!("map {name:?} already exists"));
        }
        if !self.assets_of(AssetKind::Tileset).contains(&tileset) {
            return Err(format!("unknown tileset {tileset:?}"));
        }
        if width == 0 || height == 0 || width > tilemap::MAX_SIDE || height > tilemap::MAX_SIDE {
            return Err(format!("map size {width}x{height} must be 1..={} per side", tilemap::MAX_SIDE));
        }
        let rel = PathBuf::from(format!("maps/{name}.yaml"));
        self.project.maps.push(rel.clone());
        self.maps.push(MapDoc {
            name: name.to_string(),
            path: self.dir.join(rel),
            file: MapFile::new(tileset, width, height),
            dirty: true,
            undo: vec![],
            redo: vec![],
        });
        self.project_dirty = true;
        self.map_mode = Some(self.maps.len() - 1);
        Ok(())
    }

    /// タイルセットの全タイルのプレビュー（ビルドと同じ変換）。INDEX8 は番号から作った灰色。
    pub fn tileset_preview(&self, name: &str) -> Result<Vec<Preview>, String> {
        let a = self
            .project
            .assets
            .iter()
            .find(|a| a.kind == AssetKind::Tileset && a.name == name)
            .ok_or_else(|| format!("unknown tileset {name:?}"))?;
        let src = self.dir.join(&a.source);
        let bytes = std::fs::read(&src).map_err(|e| format!("{}: {e}", src.display()))?;
        let img = png::decode(&bytes).map_err(|e| format!("{}: {e}", src.display()))?;
        let (tw, th) = (a.tile_w.unwrap_or(img.width), a.tile_h.unwrap_or(img.height));
        let format = a.format.unwrap_or_default();
        let (blob, count) = convert::tileset(&img, tw, th, format)?;
        let mut out = Vec::with_capacity(count);
        for t in 0..count {
            let mut rgba = Vec::with_capacity(tw * th * 4);
            for p in 0..tw * th {
                match format {
                    TileFormat::Rgb555 => {
                        let o = 16 + (t * tw * th + p) * 2;
                        let v = u16::from_be_bytes([blob[o], blob[o + 1]]);
                        let ex = |c: u16| ((c << 3) | (c >> 2)) as u8;
                        rgba.extend_from_slice(&[ex(v >> 10 & 31), ex(v >> 5 & 31), ex(v & 31), 255]);
                    }
                    TileFormat::Index8 => {
                        let i = blob[16 + t * tw * th + p].wrapping_sub(convert::BG_INDEX_BASE);
                        rgba.extend_from_slice(&[i.wrapping_mul(5); 3]);
                        rgba.push(255);
                    }
                }
            }
            out.push(Preview { width: tw, height: th, rgba });
        }
        Ok(out)
    }

    /// タイルセットの属性（タイル番号 → フラグ）。
    pub fn tile_attrs(&self, name: &str) -> Vec<u8> {
        let Some(a) = self.project.assets.iter().find(|a| a.kind == AssetKind::Tileset && a.name == name) else { return vec![] };
        let n = a.attrs.keys().max().map_or(0, |m| *m as usize + 1);
        let mut v = vec![0u8; n];
        for (t, names) in &a.attrs {
            for nm in names {
                v[*t as usize] |= tilemap::attr_flag(nm).unwrap_or(0);
            }
        }
        v
    }

    pub fn assets_of(&self, kind: AssetKind) -> Vec<&str> {
        self.project.assets.iter().filter(|a| a.kind == kind).map(|a| a.name.as_str()).collect()
    }

    pub fn add_scene(&mut self, name: &str) -> Result<(), String> {
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-') {
            return Err(format!("scene name {name:?} must be letters, digits, '_' or '-'"));
        }
        if self.scenes.iter().any(|s| s.name == name) {
            return Err(format!("scene {name:?} already exists"));
        }
        let rel = PathBuf::from(format!("scenes/{name}.yaml"));
        self.project.scenes.push(rel.clone());
        self.scenes.push(SceneDoc {
            name: name.to_string(),
            path: self.dir.join(rel),
            file: SceneFile::default(),
            dirty: true,
            undo: vec![],
            redo: vec![],
        });
        self.project_dirty = true;
        self.current = self.scenes.len() - 1;
        self.selected = None;
        Ok(())
    }

    /// 変更のあるシーンと `cge.yaml` を保存する。
    pub fn save(&mut self) -> Result<(), String> {
        for doc in self.scenes.iter_mut().filter(|d| d.dirty) {
            if let Some(parent) = doc.path.parent() {
                std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
            }
            std::fs::write(&doc.path, doc.file.to_yaml()?).map_err(|e| format!("{}: {e}", doc.path.display()))?;
            doc.dirty = false;
        }
        for doc in self.maps.iter_mut().filter(|d| d.dirty) {
            if let Some(parent) = doc.path.parent() {
                std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
            }
            std::fs::write(&doc.path, doc.file.to_yaml()?).map_err(|e| format!("{}: {e}", doc.path.display()))?;
            doc.dirty = false;
        }
        if self.project_dirty {
            let p = self.dir.join("cge.yaml");
            std::fs::write(&p, self.project.to_yaml()?).map_err(|e| format!("{}: {e}", p.display()))?;
            self.project_dirty = false;
        }
        Ok(())
    }

    /// ファイルをアセットとして加える。`source` がプロジェクトの外なら `assets/` へコピーする。
    /// 変換できることを確かめてから `cge.yaml` に足す（失敗したら何も変えない）。
    /// 最初のパレットは、プロジェクトの既定のパレット（`palettes:`）になる。
    pub fn import_asset(&mut self, mut def: AssetDef, source: &Path) -> Result<(), String> {
        let name = def.name.clone();
        if name.is_empty() || name.contains(char::is_whitespace) {
            return Err("an asset needs a name without spaces".into());
        }
        if self.project.assets.iter().any(|a| a.name == name) {
            return Err(format!("asset {name:?} already exists"));
        }
        let data = std::fs::read(source).map_err(|e| format!("{}: {e}", source.display()))?;
        let dir = std::path::absolute(&self.dir).map_err(|e| e.to_string())?;
        let full = std::path::absolute(source).map_err(|e| e.to_string())?;
        let mut copied = None;
        def.source = match full.strip_prefix(&dir) {
            Ok(inside) => inside.to_path_buf(),
            Err(_) => {
                let file = full.file_name().ok_or("the source has no file name")?;
                let relative = Path::new("assets").join(file);
                let target = self.dir.join(&relative);
                match std::fs::read(&target) {
                    Ok(old) if old == data => {}
                    Ok(_) => return Err(format!("{} already exists with other contents", target.display())),
                    Err(_) => {
                        std::fs::create_dir_all(self.dir.join("assets")).map_err(|e| e.to_string())?;
                        std::fs::write(&target, &data).map_err(|e| format!("{}: {e}", target.display()))?;
                        copied = Some(target);
                    }
                }
                relative
            }
        };
        // Paths in cge.yaml use '/' on every host.
        def.source = PathBuf::from(def.source.to_string_lossy().replace('\\', "/"));
        let mut candidate = self.project.clone();
        if def.kind == AssetKind::Pal && candidate.palettes.is_none() {
            candidate.palettes = Some(def.source.clone());
        } else {
            candidate.assets.push(def);
        }
        let assets_only = Project { scenes: vec![], maps: vec![], ..candidate.clone() };
        if let Err(e) = project::build_project(&assets_only, &self.dir) {
            if let Some(file) = copied {
                let _ = std::fs::remove_file(file);
            }
            return Err(e);
        }
        self.project = candidate;
        self.project_dirty = true;
        Ok(())
    }

    /// アセットを `cge.yaml` から外す（ファイルは残す）。シーンやマップが使っていれば拒む。
    pub fn remove_asset(&mut self, name: &str) -> Result<(), String> {
        let Some(i) = self.project.assets.iter().position(|a| a.name == name) else {
            return Err(format!("unknown asset {name:?}"));
        };
        let kind = self.project.assets[i].kind;
        let used = match kind {
            AssetKind::Spr => self.scenes.iter().any(|s| s.file.entities.iter().any(|e| e.sprite.as_deref() == Some(name))),
            AssetKind::Model => self.scenes.iter().any(|s| s.file.entities.iter().any(|e| e.model.as_deref() == Some(name))),
            AssetKind::Tileset => self.maps.iter().any(|m| m.file.tileset == name),
            AssetKind::Pal => self.project.assets.iter().any(|a| a.palette.as_deref() == Some(name)),
            AssetKind::Tex | AssetKind::Music => false,
        };
        if used {
            return Err(format!("asset {name:?} is in use"));
        }
        self.project.assets.remove(i);
        self.project_dirty = true;
        Ok(())
    }

    /// 現在のシーンの背景にするマップ。
    pub fn set_scene_map(&mut self, map: Option<String>) {
        if self.scene().is_some_and(|d| d.file.map != map) {
            self.edit(|s| s.map = map);
        }
    }

    /// 保存してから `build/data.cgp` を作る。報告の行を返す。
    pub fn build(&mut self) -> Result<Vec<String>, String> {
        self.save()?;
        let built = project::build(&self.dir)?;
        let out = self.dir.join("build");
        std::fs::create_dir_all(&out).map_err(|e| format!("{}: {e}", out.display()))?;
        let file = out.join("data.cgp");
        std::fs::write(&file, &built.pack).map_err(|e| format!("{}: {e}", file.display()))?;
        let mut report = built.report;
        report.push(format!("wrote {} ({} bytes)", file.display(), built.pack.len()));
        Ok(report)
    }

    /// スプライトの `frame` 番目をプレビュー用の RGBA にする（ビルドと同じ変換を通す）。
    pub fn sprite_preview(&self, name: &str, frame: usize) -> Result<Preview, String> {
        let a = self
            .project
            .assets
            .iter()
            .find(|a| a.kind == AssetKind::Spr && a.name == name)
            .ok_or_else(|| format!("unknown sprite {name:?}"))?;
        let mut palettes = Vec::new();
        let mut default = None;
        if let Some(p) = &self.project.palettes {
            let n = p.file_stem().and_then(|s| s.to_str()).unwrap_or("palettes").to_string();
            palettes.push((n.clone(), project::load_palette(&self.dir.join(p))?));
            default = Some(n);
        }
        for pa in self.project.assets.iter().filter(|a| a.kind == AssetKind::Pal) {
            palettes.push((pa.name.clone(), project::load_palette(&self.dir.join(&pa.source))?));
        }
        let blob = project::convert_sprite(a, &self.dir, &palettes, default.as_deref())?;
        // palette used for colours: same lookup as the converter
        let pname = a.palette.as_deref().or(default.as_deref());
        let pal: &[[u8; 3]] = pname.and_then(|n| palettes.iter().find(|(m, _)| m == n)).map_or(&[], |(_, p)| p);
        decode_sprite(&blob, pal, a.group, frame)
    }
}

/// SPR（`convert.rs` の形式）の 1 フレームを RGBA にする。色 0 は透明。
pub fn decode_sprite(blob: &[u8], palette: &[[u8; 3]], group: usize, frame: usize) -> Result<Preview, String> {
    if blob.len() < 16 {
        return Err("truncated SPR".into());
    }
    let (w, h, frames) = (
        u16::from_be_bytes([blob[0], blob[1]]) as usize,
        u16::from_be_bytes([blob[2], blob[3]]) as usize,
        u16::from_be_bytes([blob[4], blob[5]]) as usize,
    );
    if frame >= frames {
        return Err(format!("frame {frame} out of range (sprite has {frames})"));
    }
    let stride = (w * h).div_ceil(2).div_ceil(4) * 4;
    let data = blob.get(16 + frame * stride..16 + (frame + 1) * stride).ok_or("truncated SPR frame")?;
    let mut rgba = Vec::with_capacity(w * h * 4);
    for p in 0..w * h {
        let byte = data[p / 2];
        let ix = if p % 2 == 0 { byte >> 4 } else { byte & 0xF } as usize;
        if ix == 0 {
            rgba.extend_from_slice(&[0, 0, 0, 0]);
        } else {
            // Without a palette (indexed PNG source) show greys so the shape is visible.
            let c = palette.get(group * 8 + ix).copied().unwrap_or([ix as u8 * 32; 3]);
            rgba.extend_from_slice(&[c[0], c[1], c[2], 255]);
        }
    }
    Ok(Preview { width: w, height: h, rgba })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cge::png;

    fn tmpdir(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("cge-editor-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        d
    }

    fn sprite_def(name: &str) -> EntityDef {
        EntityDef { sprite: Some(name.into()), ..Default::default() }
    }

    #[test]
    fn import_remove_assets_and_scene_map() {
        let d = tmpdir("assets");
        let outside = tmpdir("assets-src");
        std::fs::create_dir_all(&outside).unwrap();
        let mut e = Editor::create(&d, "demo").unwrap();
        assert!(d.join("game/src/lib.rs").is_file());
        std::fs::write(outside.join("main.pal"), "#000000\n#ff0000\n").unwrap();
        std::fs::write(outside.join("ship.png"), png::encode_rgba(4, 4, &[255u8; 64])).unwrap();
        std::fs::write(outside.join("bad.obj"), "v 0 0 0\n").unwrap();
        let def = |name: &str, kind| AssetDef {
            name: name.into(),
            kind,
            source: PathBuf::new(),
            frame_w: None,
            frame_h: None,
            palette: None,
            group: 0,
            collider: None,
            texture: 0,
            tile_w: None,
            tile_h: None,
            format: None,
            attrs: Default::default(),
            color: "#FFFFFFFF".into(),
        };
        e.import_asset(def("main", AssetKind::Pal), &outside.join("main.pal")).unwrap();
        assert_eq!(e.project.palettes, Some(PathBuf::from("assets/main.pal")));
        e.import_asset(def("ship", AssetKind::Spr), &outside.join("ship.png")).unwrap();
        assert_eq!(e.project.assets[0].source, PathBuf::from("assets/ship.png"));
        assert!(e.import_asset(def("ship", AssetKind::Spr), &outside.join("ship.png")).is_err());
        // A file that cannot be converted is not added and not left in assets/.
        assert!(e.import_asset(def("bad", AssetKind::Model), &outside.join("bad.obj")).is_err());
        assert!(!d.join("assets/bad.obj").exists());
        e.add_entity(sprite_def("ship"));
        assert!(e.remove_asset("ship").unwrap_err().contains("in use"));
        e.set_scene_map(Some("level".into()));
        assert_eq!(e.scene().unwrap().file.map.as_deref(), Some("level"));
        assert!(e.undo());
        assert_eq!(e.scene().unwrap().file.map, None);
        assert!(e.undo());
        e.remove_asset("ship").unwrap();
        e.save().unwrap();
        assert!(Editor::open(&d).unwrap().project.assets.is_empty());
        let _ = std::fs::remove_dir_all(&d);
        let _ = std::fs::remove_dir_all(&outside);
    }

    #[test]
    fn create_edit_undo_redo_save_reopen() {
        let d = tmpdir("flow");
        let mut e = Editor::create(&d, "demo").unwrap();
        assert!(Editor::create(&d, "demo").is_err());
        assert!(!e.is_dirty());
        assert_eq!(e.add_entity(EntityDef { tag: 1, ..Default::default() }), Some(0));
        assert_eq!(e.add_entity(EntityDef { tag: 2, ..Default::default() }), Some(1));
        assert!(e.is_dirty());
        e.move_entity(0, 3.0, 3.0);
        e.move_entity(0, 5.0, 6.0); // same drag: one undo step
        assert_eq!((e.scene().unwrap().file.entities[0].x, e.scene().unwrap().file.entities[0].y), (5.0, 6.0));
        assert!(e.undo());
        assert_eq!(e.scene().unwrap().file.entities[0].x, 0.0);
        assert_eq!(e.scene().unwrap().file.entities.len(), 2);
        assert!(e.redo());
        assert_eq!(e.scene().unwrap().file.entities[0].x, 5.0);
        // a new edit clears redo
        assert!(e.undo());
        e.edit(|s| s.entities[1].tag = 9);
        assert!(!e.redo());
        e.selected = Some(1);
        assert_eq!(e.duplicate_selected(), Some(2));
        assert_eq!(e.scene().unwrap().file.entities[2].tag, 9);
        assert!(e.remove_selected());
        assert_eq!(e.selected, Some(1));
        e.save().unwrap();
        assert!(!e.is_dirty());
        let again = Editor::open(&d).unwrap();
        assert_eq!(again.scene().unwrap().file, e.scene().unwrap().file);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn capacity_and_scene_names() {
        let d = tmpdir("cap");
        let mut e = Editor::create(&d, "demo").unwrap();
        e.edit(|s| s.capacity = 1);
        assert!(e.add_entity(EntityDef::default()).is_some());
        assert!(e.add_entity(EntityDef::default()).is_none());
        assert!(e.add_scene("../x").is_err());
        assert!(e.add_scene("main").is_err());
        e.add_scene("stage1").unwrap();
        assert_eq!(e.current, 1);
        assert!(e.project_dirty);
        e.save().unwrap();
        assert!(d.join("scenes/stage1.yaml").exists());
        assert_eq!(Editor::open(&d).unwrap().scenes.len(), 2);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn build_reports_errors_and_writes_the_pack() {
        let d = tmpdir("build");
        let mut e = Editor::create(&d, "demo").unwrap();
        e.add_entity(sprite_def("nope"));
        let err = e.build().unwrap_err();
        assert!(err.contains("unknown sprite"), "{err}");
        e.edit(|s| s.entities.clear());
        let report = e.build().unwrap();
        assert!(report.last().unwrap().contains("data.cgp"));
        assert!(d.join("build/data.cgp").exists());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn sprite_preview_uses_the_build_conversion() {
        let d = tmpdir("prev");
        let mut e = Editor::create(&d, "demo").unwrap();
        std::fs::write(d.join("assets/main.pal"), "#000000\n#ff0000\n#00ff00\n").unwrap();
        let px: Vec<u8> = [[255, 0, 0, 255], [0, 0, 0, 0], [0, 255, 0, 255], [255, 0, 0, 255]].concat();
        std::fs::write(d.join("assets/s.png"), png::encode_rgba(2, 2, &px)).unwrap();
        e.project.palettes = Some(PathBuf::from("assets/main.pal"));
        e.project.assets.push(project::AssetDef {
            name: "s".into(),
            kind: AssetKind::Spr,
            source: PathBuf::from("assets/s.png"),
            frame_w: None,
            frame_h: None,
            palette: None,
            group: 0,
            collider: None,
            tile_w: None,
            tile_h: None,
            format: None,
            attrs: Default::default(),
            texture: 0,
            color: "#FFFFFFFF".into(),
        });
        assert_eq!(e.assets_of(AssetKind::Spr), vec!["s"]);
        let p = e.sprite_preview("s", 0).unwrap();
        assert_eq!((p.width, p.height), (2, 2));
        assert_eq!(&p.rgba[0..4], &[255, 0, 0, 255]);
        assert_eq!(&p.rgba[4..8], &[0, 0, 0, 0]);
        assert_eq!(&p.rgba[8..12], &[0, 255, 0, 255]);
        assert!(e.sprite_preview("s", 1).is_err());
        assert!(e.sprite_preview("zzz", 0).is_err());
        std::fs::remove_dir_all(&d).unwrap();
    }

    fn editor_with_tileset(tag: &str) -> (PathBuf, Editor) {
        let d = tmpdir(tag);
        let mut e = Editor::create(&d, "demo").unwrap();
        let px: Vec<u8> = [[255, 0, 0, 255], [0, 255, 0, 255], [0, 0, 255, 255]].concat();
        std::fs::write(d.join("assets/t.png"), png::encode_rgba(3, 1, &px)).unwrap();
        e.project.assets.push(project::AssetDef {
            name: "t".into(),
            kind: AssetKind::Tileset,
            source: PathBuf::from("assets/t.png"),
            frame_w: None,
            frame_h: None,
            palette: None,
            group: 0,
            collider: None,
            tile_w: Some(1),
            tile_h: Some(1),
            format: None,
            attrs: [(1, vec!["solid".to_string()])].into(),
            texture: 0,
            color: "#FFFFFFFF".into(),
        });
        e.project_dirty = true;
        (d, e)
    }

    #[test]
    fn map_paint_fill_resize_undo_and_build() {
        let (d, mut e) = editor_with_tileset("map");
        assert!(e.add_map("l1", "nope", 4, 3).is_err());
        assert!(e.add_map("l1", "t", 0, 3).is_err());
        e.add_map("l1", "t", 4, 3).unwrap();
        assert!(e.add_map("l1", "t", 4, 3).is_err());
        assert_eq!(e.map_mode, Some(0));
        // one stroke = one undo step
        assert!(e.paint(0, 1, 1, 2));
        assert!(e.paint(0, 2, 1, 2));
        assert!(!e.paint(0, 2, 1, 2)); // unchanged
        assert!(!e.paint(0, 9, 9, 1)); // out of range
        e.end_edit_group();
        assert_eq!(e.maps[0].file.rows[1], "0 2 2 0");
        assert!(e.undo());
        assert_eq!(e.maps[0].file.rows[1], "0 0 0 0");
        assert!(e.redo());
        // flood fill the empty cells (tile 0) with 1; the painted 2s stay
        assert!(e.flood_fill(0, 0, 0, 1));
        assert_eq!(e.maps[0].file.rows, vec!["1 1 1 1", "1 2 2 1", "1 1 1 1"]);
        assert!(e.undo());
        // resize keeps the overlap and pads with 0
        e.resize_map(0, 5, 2).unwrap();
        assert_eq!(e.maps[0].file.rows, vec!["0 0 0 0 0", "0 2 2 0 0"]);
        assert!(e.resize_map(0, 0, 2).is_err());
        assert_eq!(e.tile_attrs("t"), vec![0, 1]);
        let tiles = e.tileset_preview("t").unwrap();
        assert_eq!(tiles.len(), 3);
        assert_eq!(&tiles[1].rgba, &[0, 255, 0, 255]);
        e.build().unwrap();
        let again = Editor::open(&d).unwrap();
        assert_eq!(again.maps[0].file, e.maps[0].file);
        // painting a tile outside the tileset is a build error
        e.paint(0, 0, 0, 9);
        assert!(e.build().unwrap_err().contains("out of range"));
        std::fs::remove_dir_all(&d).unwrap();
    }
}
