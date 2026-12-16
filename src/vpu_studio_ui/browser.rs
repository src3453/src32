//! A small file chooser for opening and saving.

use std::path::{Path, PathBuf};

use imgui::Ui;

pub struct Browser {
    directory: PathBuf,
    /// The directory box while the user types in it.
    typed: String,
    name: String,
    extensions: &'static [&'static str],
    saving: bool,
    /// Directories first; the flag marks them.
    entries: Vec<(String, bool)>,
    error: String,
}

pub enum Choice {
    Pending,
    Cancelled,
    Chosen(PathBuf),
}

impl Browser {
    /// `start` is a directory or a file in it.
    pub fn new(start: &Path, extensions: &'static [&'static str], saving: bool) -> Self {
        let start = std::path::absolute(start).unwrap_or_else(|_| start.to_path_buf());
        let (directory, name) = if start.is_dir() {
            (start, String::new())
        } else {
            let name = start.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            (start.parent().map(Path::to_path_buf).unwrap_or_default(), name)
        };
        let mut b =
            Self { directory, typed: String::new(), name, extensions, saving, entries: Vec::new(), error: String::new() };
        b.read();
        b
    }

    fn read(&mut self) {
        self.typed = self.directory.display().to_string();
        self.entries.clear();
        self.error.clear();
        let listing = match std::fs::read_dir(&self.directory) {
            Ok(l) => l,
            Err(e) => {
                self.error = e.to_string();
                return;
            }
        };
        for entry in listing.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            let directory = entry.path().is_dir();
            if name.starts_with('.') || !(directory || self.accepts(&name)) {
                continue;
            }
            self.entries.push((name, directory));
        }
        self.entries.sort_by_key(|(name, directory)| (!directory, name.to_lowercase()));
    }

    fn accepts(&self, name: &str) -> bool {
        Path::new(name).extension().is_some_and(|e| self.extensions.iter().any(|x| e.eq_ignore_ascii_case(x)))
    }

    /// The contents of the modal.
    pub fn draw(&mut self, ui: &Ui) -> Choice {
        let width = 620.0;
        ui.set_next_item_width(width - 40.0);
        if ui.input_text("##directory", &mut self.typed).enter_returns_true(true).build() {
            self.directory = PathBuf::from(self.typed.trim());
            self.read();
        }
        ui.same_line();
        if ui.button("Up") && self.directory.parent().is_some() {
            self.directory.pop();
            self.read();
        }
        let mut enter = None;
        let mut accept = false;
        ui.child_window("files").size([width, 320.0]).border(true).build(|| {
            for (name, directory) in &self.entries {
                let label = if *directory { format!("{name}/") } else { name.clone() };
                let selected = !directory && *name == self.name;
                if ui.selectable_config(&label).selected(selected).allow_double_click(true).build() {
                    if *directory {
                        enter = Some(name.clone());
                    } else {
                        self.name.clone_from(name);
                        accept = !self.saving && ui.is_mouse_double_clicked(imgui::MouseButton::Left);
                    }
                }
            }
            if self.entries.is_empty() {
                ui.text_disabled(format!("No {} files here", self.extensions.join(", ")));
            }
        });
        if let Some(name) = enter {
            self.directory.push(name);
            self.read();
        }
        ui.set_next_item_width(width);
        accept |= ui.input_text("##name", &mut self.name).hint("File name").enter_returns_true(true).build();
        if !self.error.is_empty() {
            ui.text_colored([1.0, 0.5, 0.45, 1.0], &self.error);
        }

        let mut name = self.name.trim().to_string();
        if self.saving && !name.is_empty() && !self.accepts(&name) {
            name = format!("{name}.{}", self.extensions[0]);
        }
        let path = self.directory.join(&name);
        let replaces = self.saving && path.is_file();
        let label = if replaces { "Replace" } else if self.saving { "Save" } else { "Open" };
        let usable = !name.is_empty() && (self.saving || path.is_file());
        ui.disabled(!usable, || accept |= ui.button_with_size(label, [100.0, 0.0]));
        ui.same_line();
        if ui.button_with_size("Cancel", [100.0, 0.0]) || ui.is_key_pressed(imgui::Key::Escape) {
            return Choice::Cancelled;
        }
        if replaces {
            ui.same_line();
            ui.text_disabled(format!("{name} exists already"));
        }
        if accept && usable { Choice::Chosen(path) } else { Choice::Pending }
    }
}
