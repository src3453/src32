//! エディタ `cge_editor` の状態と操作（GUI を含まない。§13）。
//! 画面（imgui）は `src/bin/cge_editor.rs` にあり、ここはホストでテストできる。

use std::path::{Path, PathBuf};

use super::project::{self, AssetKind, Project};
use super::scene::{EntityDef, SceneFile};

pub struct SceneDoc {
    pub name: String,
    pub path: PathBuf,
    pub file: SceneFile,
    dirty: bool,
    undo: Vec<SceneFile>,
    redo: Vec<SceneFile>,
}

pub struct Editor {
    pub dir: PathBuf,
    pub project: Project,
    pub scenes: Vec<SceneDoc>,
    pub current: usize,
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
        Ok(Editor { dir: dir.to_path_buf(), project, scenes, current: 0, selected: None, project_dirty: false, group: None })
    }

    /// 空のプロジェクト（`cge.yaml` と空のシーン 1 枚）を作って開く。既にあればエラー。
    pub fn create(dir: &Path, name: &str) -> Result<Editor, String> {
        if dir.join("cge.yaml").exists() {
            return Err(format!("{} already has a cge.yaml", dir.display()));
        }
        for d in ["assets", "scenes"] {
            std::fs::create_dir_all(dir.join(d)).map_err(|e| format!("{}: {e}", dir.display()))?;
        }
        let project = Project {
            name: name.to_string(),
            target: project::Target::Foundation,
            heap_bytes: 2 * 1024 * 1024,
            palettes: None,
            scenes: vec![PathBuf::from("scenes/main.yaml")],
            assets: vec![],
        };
        let w = |p: PathBuf, t: String| std::fs::write(&p, t).map_err(|e| format!("{}: {e}", p.display()));
        w(dir.join("scenes/main.yaml"), SceneFile::default().to_yaml()?)?;
        w(dir.join("cge.yaml"), project.to_yaml()?)?;
        Editor::open(dir)
    }

    pub fn scene(&self) -> Option<&SceneDoc> {
        self.scenes.get(self.current)
    }

    pub fn is_dirty(&self) -> bool {
        self.project_dirty || self.scenes.iter().any(|s| s.dirty)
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
        let Some(doc) = self.scenes.get_mut(self.current) else { return false };
        let Some(prev) = doc.undo.pop() else { return false };
        doc.redo.push(std::mem::replace(&mut doc.file, prev));
        doc.dirty = true;
        self.clamp_selection();
        true
    }

    pub fn redo(&mut self) -> bool {
        self.group = None;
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
        if self.project_dirty {
            let p = self.dir.join("cge.yaml");
            std::fs::write(&p, self.project.to_yaml()?).map_err(|e| format!("{}: {e}", p.display()))?;
            self.project_dirty = false;
        }
        Ok(())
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
}
