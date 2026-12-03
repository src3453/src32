//! imgui screens of `cge_editor`: asset/scene list, 2D scene view, inspector and build log.
//! All state changes go through `cpt32::cge::editor::Editor`, which is covered by host tests.

use std::collections::HashMap;

use cpt32::cge::editor::{Editor, Preview};
use cpt32::cge::project::AssetKind;
use cpt32::cge::scene::EntityDef;
use imgui::{Condition, Key, MouseButton, Ui};

/// 2D view size in scene pixels (spec §2.1: 320x240 or 640x480).
const SCREEN: [f32; 2] = [320.0, 240.0];

pub struct App {
    pub ed: Editor,
    previews: HashMap<(String, usize), Result<Preview, String>>,
    zoom: f32,
    new_scene: String,
    log: Vec<String>,
    drag: Option<(usize, [f32; 2], [f64; 2])>, // entity, mouse at start, entity xy at start
    tilesets: HashMap<String, Result<Vec<Preview>, String>>,
    tile_sel: u16,
    fill_tool: bool,
    show_attrs: bool,
    new_map: String,
    resize_to: [i32; 2],
}

impl App {
    pub fn new(ed: Editor) -> Self {
        App { ed, previews: HashMap::new(), zoom: 2.0, new_scene: String::new(), log: vec![], drag: None, tilesets: HashMap::new(), tile_sel: 1, fill_tool: false, show_attrs: true, new_map: String::new(), resize_to: [0, 0] }
    }

    fn say(&mut self, line: impl Into<String>) {
        self.log.push(line.into());
        if self.log.len() > 200 {
            self.log.remove(0);
        }
    }

    fn preview(&mut self, name: &str, frame: usize) -> Option<&Preview> {
        let key = (name.to_string(), frame);
        if !self.previews.contains_key(&key) {
            let p = self.ed.sprite_preview(name, frame);
            self.previews.insert(key.clone(), p);
        }
        self.previews.get(&key).and_then(|r| r.as_ref().ok())
    }

    fn ensure_tileset(&mut self, name: &str) {
        if !self.tilesets.contains_key(name) {
            let r = self.ed.tileset_preview(name);
            if let Err(e) = &r {
                self.log.push(format!("tileset {name}: {e}"));
            }
            self.tilesets.insert(name.to_string(), r);
        }
    }

    fn save(&mut self) {
        match self.ed.save() {
            Ok(()) => self.say("saved"),
            Err(e) => self.say(format!("save failed: {e}")),
        }
    }

    fn build(&mut self) {
        self.previews.clear();
        self.tilesets.clear();
        match self.ed.build() {
            Ok(lines) => {
                self.say("--- build ok ---");
                for l in lines {
                    self.say(l);
                }
            }
            Err(e) => self.say(format!("build failed: {e}")),
        }
    }

    pub fn draw(&mut self, ui: &Ui) {
        self.shortcuts(ui);
        self.menu(ui);
        let [w, h] = ui.io().display_size;
        let top = 22.0;
        let (left_w, right_w, log_h) = (240.0, 320.0, 150.0);
        ui.window("Project")
            .position([0.0, top], Condition::Always)
            .size([left_w, h - top], Condition::Always)
            .movable(false)
            .resizable(false)
            .build(|| self.project_panel(ui));
        ui.window("Inspector")
            .position([w - right_w, top], Condition::Always)
            .size([right_w, h - top - log_h], Condition::Always)
            .movable(false)
            .resizable(false)
            .build(|| self.inspector(ui));
        ui.window("Scene")
            .position([left_w, top], Condition::Always)
            .size([w - left_w - right_w, h - top - log_h], Condition::Always)
            .movable(false)
            .resizable(false)
            .build(|| self.scene_view(ui));
        ui.window("Log")
            .position([left_w, h - log_h], Condition::Always)
            .size([w - left_w, log_h], Condition::Always)
            .movable(false)
            .resizable(false)
            .build(|| {
                for l in &self.log {
                    ui.text_wrapped(l);
                }
                if ui.scroll_y() >= ui.scroll_max_y() - 1.0 {
                    ui.set_scroll_here_y();
                }
            });
    }

    fn shortcuts(&mut self, ui: &Ui) {
        if ui.io().want_text_input {
            return;
        }
        let ctrl = ui.io().key_ctrl || ui.io().key_super;
        if ctrl && ui.is_key_pressed_no_repeat(Key::S) {
            self.save();
        } else if ctrl && ui.io().key_shift && ui.is_key_pressed(Key::Z) || ctrl && ui.is_key_pressed(Key::Y) {
            self.ed.redo();
        } else if ctrl && ui.is_key_pressed(Key::Z) {
            self.ed.undo();
        } else if self.ed.map_mode.is_none()
            && (ui.is_key_pressed_no_repeat(Key::Delete) || ui.is_key_pressed_no_repeat(Key::Backspace))
        {
            self.ed.remove_selected();
        }
    }

    fn menu(&mut self, ui: &Ui) {
        if let Some(_bar) = ui.begin_main_menu_bar() {
            if let Some(_m) = ui.begin_menu("File") {
                if ui.menu_item_config("Save").shortcut("Ctrl+S").build() {
                    self.save();
                }
                if ui.menu_item_config("Build data.cgp").build() {
                    self.build();
                }
            }
            if let Some(_m) = ui.begin_menu("Edit") {
                if ui.menu_item_config("Undo").shortcut("Ctrl+Z").build() {
                    self.ed.undo();
                }
                if ui.menu_item_config("Redo").shortcut("Ctrl+Shift+Z").build() {
                    self.ed.redo();
                }
                if ui.menu_item_config("Duplicate").build() {
                    self.ed.duplicate_selected();
                }
                if ui.menu_item_config("Delete").shortcut("Del").build() {
                    self.ed.remove_selected();
                }
            }
            let dirty = if self.ed.is_dirty() { " *" } else { "" };
            ui.text(format!("   {}{}", self.ed.project.name, dirty));
        }
    }

    fn project_panel(&mut self, ui: &Ui) {
        ui.text("Scenes");
        for i in 0..self.ed.scenes.len() {
            let label = self.ed.scenes[i].name.clone();
            if ui.selectable_config(&label).selected(self.ed.map_mode.is_none() && i == self.ed.current).build() && (i != self.ed.current || self.ed.map_mode.is_some()) {
                self.ed.map_mode = None;
                self.ed.current = i;
                self.ed.selected = None;
                self.ed.end_edit_group();
            }
        }
        ui.input_text("##newscene", &mut self.new_scene).hint("new scene name").build();
        ui.same_line();
        if ui.button("Add") {
            let name = std::mem::take(&mut self.new_scene);
            if let Err(e) = self.ed.add_scene(&name) {
                self.say(e);
                self.new_scene = name;
            }
        }
        ui.separator();
        ui.text("Tile maps");
        for i in 0..self.ed.maps.len() {
            let label = self.ed.maps[i].name.clone();
            if ui.selectable_config(&label).selected(self.ed.map_mode == Some(i)).build() {
                self.ed.map_mode = Some(i);
                self.ed.end_edit_group();
                let f = &self.ed.maps[i].file;
                self.resize_to = [f.width as i32, f.height as i32];
            }
        }
        ui.input_text("##newmap", &mut self.new_map).hint("new map name").build();
        ui.same_line();
        if ui.button("Add##map") {
            let name = std::mem::take(&mut self.new_map);
            match self.ed.assets_of(AssetKind::Tileset).first().map(|s| s.to_string()) {
                None => self.say("no tileset assets in cge.yaml (kind: tileset)"),
                Some(ts) => match self.ed.add_map(&name, &ts, 20, 15) {
                    Ok(()) => self.resize_to = [20, 15],
                    Err(e) => {
                        self.say(e);
                        self.new_map = name;
                    }
                },
            }
        }
        ui.separator();
        for (title, kind) in [
            ("Palettes", AssetKind::Pal),
            ("Sprites", AssetKind::Spr),
            ("Tilesets", AssetKind::Tileset),
            ("Textures", AssetKind::Tex),
            ("Models", AssetKind::Model),
            ("Music", AssetKind::Music),
        ] {
            let names: Vec<String> = self.ed.assets_of(kind).into_iter().map(String::from).collect();
            if names.is_empty() {
                continue;
            }
            ui.text(title);
            for n in names {
                ui.bullet_text(&n);
                if kind == AssetKind::Spr && ui.is_item_hovered() {
                    let p = self.preview(&n, 0).map(|p| (p.width, p.height, p.rgba.clone()));
                    ui.tooltip(|| match &p {
                        Some((w, h, rgba)) => {
                            let o = ui.cursor_screen_pos();
                            draw_pixels(&ui.get_window_draw_list(), o, 3.0, *w, *h, rgba);
                            ui.dummy([*w as f32 * 3.0, *h as f32 * 3.0]);
                        }
                        None => ui.text("(no preview)"),
                    });
                }
            }
            ui.separator();
        }
        if self.ed.project.assets.is_empty() {
            ui.text_wrapped("No assets. Add them to `assets:` in cge.yaml (see doc/spec_CGE.md §13.1), then reopen.");
        }
    }

    fn scene_view(&mut self, ui: &Ui) {
        if let Some(m) = self.ed.map_mode {
            return self.map_view(ui, m);
        }
        ui.slider("Zoom", 1.0, 4.0, &mut self.zoom);
        ui.same_line();
        if ui.button("+ Sprite") {
            let first = self.ed.assets_of(AssetKind::Spr).first().map(|s| s.to_string());
            if first.is_none() {
                self.say("no sprite assets in cge.yaml");
            } else {
                self.ed.add_entity(EntityDef { sprite: first, x: 16.0, y: 16.0, ..Default::default() });
            }
        }
        ui.same_line();
        if ui.button("+ Model") {
            let first = self.ed.assets_of(AssetKind::Model).first().map(|s| s.to_string());
            if first.is_none() {
                self.say("no model assets in cge.yaml");
            } else {
                self.ed.add_entity(EntityDef { model: first, ..Default::default() });
            }
        }
        ui.same_line();
        if ui.button("+ Empty") {
            self.ed.add_entity(EntityDef::default());
        }
        let z = self.zoom;
        let origin = ui.cursor_screen_pos();
        let avail = ui.content_region_avail();
        let size = [SCREEN[0] * z, SCREEN[1] * z];
        let dl = ui.get_window_draw_list();
        dl.add_rect(origin, [origin[0] + size[0], origin[1] + size[1]], [0.08, 0.09, 0.12, 1.0]).filled(true).build();
        let mut g = 0.0;
        while g <= SCREEN[0] {
            dl.add_line([origin[0] + g * z, origin[1]], [origin[0] + g * z, origin[1] + size[1]], [1.0, 1.0, 1.0, 0.05]).build();
            g += 16.0;
        }
        g = 0.0;
        while g <= SCREEN[1] {
            dl.add_line([origin[0], origin[1] + g * z], [origin[0] + size[0], origin[1] + g * z], [1.0, 1.0, 1.0, 0.05]).build();
            g += 16.0;
        }
        dl.add_rect(origin, [origin[0] + size[0], origin[1] + size[1]], [0.5, 0.5, 0.6, 1.0]).build();

        let entities = self.ed.scene().map(|d| d.file.entities.clone()).unwrap_or_default();
        // sort by priority so higher priority draws later (on top); keep original index for picking
        let mut order: Vec<usize> = (0..entities.len()).collect();
        order.sort_by_key(|&i| entities[i].priority);
        let mut rects: Vec<(usize, [f32; 2], [f32; 2])> = Vec::new();
        for &i in &order {
            let e = &entities[i];
            let p = [origin[0] + e.x as f32 * z, origin[1] + e.y as f32 * z];
            let mut extent = [16.0 * z, 16.0 * z];
            if let Some(name) = &e.sprite {
                if let Some(pv) = self.preview(name, e.frame as usize) {
                    let sc = z * e.scale as f32;
                    draw_pixels_flipped(&dl, p, sc, pv.width, pv.height, &pv.rgba, e.flip_h, e.flip_v);
                    extent = [pv.width as f32 * sc, pv.height as f32 * sc];
                } else {
                    dl.add_rect(p, [p[0] + extent[0], p[1] + extent[1]], [1.0, 0.3, 0.3, 1.0]).build();
                }
            } else if let Some(name) = &e.model {
                let c = [p[0] + extent[0] / 2.0, p[1] + extent[1] / 2.0];
                let r = extent[0] / 2.0;
                dl.add_polyline(vec![[c[0], c[1] - r], [c[0] + r, c[1]], [c[0], c[1] + r], [c[0] - r, c[1]], [c[0], c[1] - r]], [0.4, 0.8, 1.0, 1.0]).build();
                dl.add_text([p[0], p[1] + extent[1]], [0.4, 0.8, 1.0, 1.0], name);
            } else {
                dl.add_rect(p, [p[0] + extent[0], p[1] + extent[1]], [0.6, 0.6, 0.6, 1.0]).build();
            }
            if self.ed.selected == Some(i) {
                dl.add_rect([p[0] - 1.0, p[1] - 1.0], [p[0] + extent[0] + 1.0, p[1] + extent[1] + 1.0], [1.0, 0.9, 0.2, 1.0]).build();
            }
            rects.push((i, p, extent));
        }

        ui.invisible_button("canvas", [size[0].min(avail[0]).max(1.0), size[1].min(avail[1] - 30.0).max(1.0)]);
        let mouse = ui.io().mouse_pos;
        if ui.is_item_hovered() && ui.is_mouse_clicked(MouseButton::Left) {
            let hit = rects.iter().rev().find(|(_, p, s)| mouse[0] >= p[0] && mouse[0] < p[0] + s[0] && mouse[1] >= p[1] && mouse[1] < p[1] + s[1]).map(|r| r.0);
            self.ed.selected = hit;
            self.drag = hit.map(|i| (i, mouse, [entities[i].x, entities[i].y]));
        }
        if let Some((i, start, xy)) = self.drag {
            if ui.is_mouse_down(MouseButton::Left) {
                let nx = (xy[0] + f64::from((mouse[0] - start[0]) / z)).round();
                let ny = (xy[1] + f64::from((mouse[1] - start[1]) / z)).round();
                if (nx, ny) != (entities[i].x, entities[i].y) {
                    self.ed.move_entity(i, nx, ny);
                }
            } else {
                self.drag = None;
                self.ed.end_edit_group();
            }
        }
        ui.text(format!("{} entities (capacity {})", entities.len(), self.ed.scene().map_or(0, |d| d.file.capacity)));
    }

    fn map_view(&mut self, ui: &Ui, m: usize) {
        let Some(doc) = self.ed.maps.get(m) else { return };
        let tsname = doc.file.tileset.clone();
        let (mw, mh) = (doc.file.width, doc.file.height);
        let cells = doc.file.cells().unwrap_or_default();
        self.ensure_tileset(&tsname);
        let Some(Ok(tiles)) = self.tilesets.get(&tsname) else {
            ui.text_wrapped(format!("tileset {tsname:?} cannot be shown (see the log)"));
            return;
        };
        let attrs = self.ed.tile_attrs(&tsname);
        let (tw, th) = tiles.first().map_or((16, 16), |t| (t.width, t.height));
        ui.slider("Zoom", 1.0, 4.0, &mut self.zoom);
        ui.same_line();
        ui.checkbox("Fill tool", &mut self.fill_tool);
        ui.same_line();
        ui.checkbox("Attributes", &mut self.show_attrs);
        ui.text("Tiles (click to pick)");
        // tile picker, 16 per row at 2x
        let pick_scale = 2.0;
        let cols = 16usize;
        let cell = [tw as f32 * pick_scale + 2.0, th as f32 * pick_scale + 2.0];
        let o = ui.cursor_screen_pos();
        {
            let dl = ui.get_window_draw_list();
            for (i, t) in tiles.iter().enumerate() {
                let p = [o[0] + (i % cols) as f32 * cell[0], o[1] + (i / cols) as f32 * cell[1]];
                draw_pixels(&dl, p, pick_scale, t.width, t.height, &t.rgba);
                if i == self.tile_sel as usize {
                    dl.add_rect([p[0] - 1.0, p[1] - 1.0], [p[0] + cell[0] - 1.0, p[1] + cell[1] - 1.0], [1.0, 0.9, 0.2, 1.0]).build();
                }
            }
        }
        let rows = tiles.len().div_ceil(cols).max(1);
        let ntiles = tiles.len();
        ui.invisible_button("picker", [cell[0] * cols.min(ntiles.max(1)) as f32, cell[1] * rows as f32]);
        if ui.is_item_hovered() && ui.is_mouse_clicked(MouseButton::Left) {
            let mp = ui.io().mouse_pos;
            let (cx, cy) = (((mp[0] - o[0]) / cell[0]) as usize, ((mp[1] - o[1]) / cell[1]) as usize);
            let i = cy * cols + cx;
            if cx < cols && i < ntiles {
                self.tile_sel = i as u16;
            }
        }
        ui.separator();
        let z = self.zoom;
        let origin = ui.cursor_screen_pos();
        let size = [mw as f32 * tw as f32 * z, mh as f32 * th as f32 * z];
        {
            let dl = ui.get_window_draw_list();
            for y in 0..mh {
                for x in 0..mw {
                    let t = cells.get(y * mw + x).copied().unwrap_or(0) as usize;
                    let p = [origin[0] + (x * tw) as f32 * z, origin[1] + (y * th) as f32 * z];
                    if let Some(tile) = tiles.get(t) {
                        draw_pixels(&dl, p, z, tile.width, tile.height, &tile.rgba);
                    } else {
                        dl.add_rect(p, [p[0] + tw as f32 * z, p[1] + th as f32 * z], [1.0, 0.0, 0.0, 1.0]).filled(true).build();
                    }
                    let a = attrs.get(t).copied().unwrap_or(0);
                    if self.show_attrs && a != 0 {
                        let c = if a & 16 != 0 { [1.0, 0.2, 0.2, 0.45] } else if a & 1 != 0 { [0.2, 0.5, 1.0, 0.35] } else { [0.2, 1.0, 0.4, 0.35] };
                        dl.add_rect(p, [p[0] + tw as f32 * z, p[1] + th as f32 * z], c).filled(true).build();
                    }
                }
            }
            for x in 0..=mw {
                let gx = origin[0] + (x * tw) as f32 * z;
                dl.add_line([gx, origin[1]], [gx, origin[1] + size[1]], [1.0, 1.0, 1.0, 0.12]).build();
            }
            for y in 0..=mh {
                let gy = origin[1] + (y * th) as f32 * z;
                dl.add_line([origin[0], gy], [origin[0] + size[0], gy], [1.0, 1.0, 1.0, 0.12]).build();
            }
        }
        let avail = ui.content_region_avail();
        ui.invisible_button("map", [size[0].min(avail[0]).max(1.0), size[1].min(avail[1] - 10.0).max(1.0)]);
        let mp = ui.io().mouse_pos;
        let (fx, fy) = ((mp[0] - origin[0]) / (tw as f32 * z), (mp[1] - origin[1]) / (th as f32 * z));
        let inside = fx >= 0.0 && fy >= 0.0 && (fx as usize) < mw && (fy as usize) < mh;
        if ui.is_item_hovered() && inside {
            let (cx, cy) = (fx as usize, fy as usize);
            ui.tooltip_text(format!("({cx}, {cy}) tile {}", cells[cy * mw + cx]));
            let sel = self.tile_sel;
            if self.fill_tool {
                if ui.is_mouse_clicked(MouseButton::Left) {
                    self.ed.flood_fill(m, cx, cy, sel);
                } else if ui.is_mouse_clicked(MouseButton::Right) {
                    self.ed.flood_fill(m, cx, cy, 0);
                }
            } else if ui.is_mouse_down(MouseButton::Left) {
                self.ed.paint(m, cx, cy, sel);
            } else if ui.is_mouse_down(MouseButton::Right) {
                self.ed.paint(m, cx, cy, 0);
            }
        }
        if !ui.is_mouse_down(MouseButton::Left) && !ui.is_mouse_down(MouseButton::Right) {
            self.ed.end_edit_group();
        }
    }

    fn map_inspector(&mut self, ui: &Ui, m: usize) {
        let Some(doc) = self.ed.maps.get(m) else { return };
        ui.text(format!("Map {}", doc.name));
        ui.text(format!("Tileset: {}", doc.file.tileset));
        ui.text(format!("Size: {} x {} tiles", doc.file.width, doc.file.height));
        ui.input_int2("new size", &mut self.resize_to).build();
        if ui.button("Resize") {
            let [w, h] = self.resize_to;
            if let Err(e) = self.ed.resize_map(m, w.max(0) as usize, h.max(0) as usize) {
                self.say(e);
            }
        }
        ui.separator();
        let tsname = self.ed.maps[m].file.tileset.clone();
        let a = self.ed.tile_attrs(&tsname).get(self.tile_sel as usize).copied().unwrap_or(0);
        ui.text(format!("Selected tile: {}", self.tile_sel));
        let names = [(1u8, "solid"), (2, "platform"), (4, "slope_l"), (8, "slope_r"), (16, "hazard")];
        let on: Vec<&str> = names.iter().filter(|(f, _)| a & f != 0).map(|(_, n)| *n).collect();
        ui.text(if on.is_empty() { "attributes: (none)".to_string() } else { format!("attributes: {}", on.join(", ")) });
        ui.text_wrapped("Left drag: paint. Right: erase (tile 0). Attributes are set per tile in cge.yaml (`attrs`).");
    }

    fn inspector(&mut self, ui: &Ui) {
        if let Some(m) = self.ed.map_mode {
            return self.map_inspector(ui, m);
        }
        let Some(i) = self.ed.selected else {
            ui.text("Select an entity in the scene view.");
            return;
        };
        let Some(mut e) = self.ed.scene().and_then(|d| d.file.entities.get(i).cloned()) else { return };
        let before = e.clone();
        ui.text(format!("Entity {i}"));
        let sprites: Vec<String> = self.ed.assets_of(AssetKind::Spr).into_iter().map(String::from).collect();
        let models: Vec<String> = self.ed.assets_of(AssetKind::Model).into_iter().map(String::from).collect();
        asset_combo(ui, "Sprite", &sprites, &mut e.sprite);
        asset_combo(ui, "Model", &models, &mut e.model);
        if e.sprite.is_some() && e.model.is_some() {
            e.model = None; // exclusive; the sprite wins
        }
        let (mut x, mut y, mut z) = (e.x as f32, e.y as f32, e.z as f32);
        ui.input_float("x", &mut x).build();
        ui.input_float("y", &mut y).build();
        ui.input_float("z", &mut z).build();
        (e.x, e.y, e.z) = (f64::from(x), f64::from(y), f64::from(z));
        let mut rot = [e.rot[0] as f32, e.rot[1] as f32, e.rot[2] as f32];
        if ui.input_float3("rot (deg)", &mut rot).build() {
            e.rot = [f64::from(rot[0]), f64::from(rot[1]), f64::from(rot[2])];
        }
        let mut sc = e.scale as f32;
        if ui.input_float("scale", &mut sc).build() {
            e.scale = f64::from(sc);
        }
        let mut pal = i32::from(e.palette);
        if ui.slider("palette", 0, 7, &mut pal) {
            e.palette = pal as u8;
        }
        let mut prio = i32::from(e.priority);
        if ui.slider("priority", 0, 255, &mut prio) {
            e.priority = prio as u8;
        }
        let mut frame = i32::from(e.frame);
        if ui.input_int("frame", &mut frame).build() {
            e.frame = frame.clamp(0, 65535) as u16;
        }
        ui.checkbox("flip h", &mut e.flip_h);
        ui.same_line();
        ui.checkbox("flip v", &mut e.flip_v);
        let mut tag = i64::from(e.tag);
        if ui.input_scalar("tag", &mut tag).build() {
            e.tag = tag.clamp(0, i64::from(u32::MAX)) as u32;
        }
        if e != before {
            // one undo step per field while it is being edited
            let key = format!("inspect{i}");
            self.ed.edit_grouped(&key, |s| s.entities[i] = e);
        }
        if !ui.is_any_item_active() {
            self.ed.end_edit_group();
        }
        ui.separator();
        if ui.button("Duplicate") {
            self.ed.duplicate_selected();
        }
        ui.same_line();
        if ui.button("Delete") {
            self.ed.remove_selected();
        }
    }
}

fn asset_combo(ui: &Ui, label: &str, names: &[String], value: &mut Option<String>) {
    let cur = value.clone().unwrap_or_else(|| "(none)".into());
    if let Some(_c) = ui.begin_combo(label, &cur) {
        if ui.selectable_config("(none)").selected(value.is_none()).build() {
            *value = None;
        }
        for n in names {
            if ui.selectable_config(n).selected(value.as_deref() == Some(n)).build() {
                *value = Some(n.clone());
            }
        }
    }
}

fn draw_pixels(dl: &imgui::DrawListMut<'_>, origin: [f32; 2], scale: f32, w: usize, h: usize, rgba: &[u8]) {
    draw_pixels_flipped(dl, origin, scale, w, h, rgba, false, false);
}

/// Draws a sprite as horizontal runs of equal colour (far fewer rectangles than one per pixel).
#[allow(clippy::too_many_arguments)]
fn draw_pixels_flipped(dl: &imgui::DrawListMut<'_>, origin: [f32; 2], scale: f32, w: usize, h: usize, rgba: &[u8], fh: bool, fv: bool) {
    for y in 0..h {
        let sy = if fv { h - 1 - y } else { y };
        let mut x = 0;
        while x < w {
            let px = |xx: usize| {
                let sx = if fh { w - 1 - xx } else { xx };
                &rgba[(sy * w + sx) * 4..(sy * w + sx) * 4 + 4]
            };
            let c = px(x);
            let mut run = 1;
            while x + run < w && px(x + run) == c {
                run += 1;
            }
            if c[3] != 0 {
                let col = [f32::from(c[0]) / 255.0, f32::from(c[1]) / 255.0, f32::from(c[2]) / 255.0, 1.0];
                let a = [origin[0] + x as f32 * scale, origin[1] + y as f32 * scale];
                dl.add_rect(a, [a[0] + run as f32 * scale, a[1] + scale], col).filled(true).build();
            }
            x += run;
        }
    }
}
