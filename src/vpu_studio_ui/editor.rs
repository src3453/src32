//! The source editor: an imgui multi-line input whose own text is invisible,
//! with colored text, line numbers, error marks and the caret drawn at the same
//! places. The input is as large as its text and the child window around it
//! scrolls, so both always line up.

use std::ops::Range;

use cpt32::devices::vpu::asm;
use cpt32::vpu_studio::project::Language;
use imgui::{InputTextCallbackHandler, InputTextMultilineCallback, StyleColor, StyleVar, TextCallbackData, Ui};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Class {
    Plain,
    Comment,
    Keyword,
    Type,
    Builtin,
    Number,
    Directive,
}

impl Class {
    pub fn color(self) -> [f32; 4] {
        match self {
            Self::Plain => [0.86, 0.88, 0.91, 1.0],
            Self::Comment => [0.47, 0.57, 0.47, 1.0],
            Self::Keyword => [0.86, 0.6, 0.76, 1.0],
            Self::Type => [0.45, 0.78, 0.78, 1.0],
            Self::Builtin => [0.55, 0.73, 0.96, 1.0],
            Self::Number => [0.9, 0.74, 0.5, 1.0],
            Self::Directive => [0.78, 0.8, 0.48, 1.0],
        }
    }
}

const KEYWORDS: &[&str] = &[
    "attribute", "break", "const", "continue", "discard", "do", "else", "false", "for", "highp", "if", "in", "inout", "invariant",
    "lowp", "mediump", "out", "precision", "return", "struct", "true", "uniform", "varying", "while",
];
const TYPES: &[&str] = &[
    "bool", "bvec2", "bvec3", "bvec4", "float", "int", "ivec2", "ivec3", "ivec4", "mat2", "mat3", "mat4", "sampler2D", "vec2", "vec3",
    "vec4", "void",
];
const BUILTINS: &[&str] = &[
    "abs", "acos", "all", "any", "asin", "atan", "ceil", "clamp", "cos", "cross", "degrees", "distance", "dot", "equal", "exp", "exp2",
    "faceforward", "floor", "fract", "greaterThan", "greaterThanEqual", "inversesqrt", "length", "lessThan", "lessThanEqual", "log",
    "log2", "matrixCompMult", "max", "min", "mix", "mod", "normalize", "not", "notEqual", "pow", "radians", "reflect", "refract", "sign",
    "sin", "smoothstep", "sqrt", "step", "tan", "texture2D", "texture2DLod", "texture2DProj",
];

fn glsl_word(word: &str) -> Class {
    if KEYWORDS.contains(&word) {
        Class::Keyword
    } else if TYPES.contains(&word) {
        Class::Type
    } else if BUILTINS.contains(&word) || word.starts_with("gl_") {
        Class::Builtin
    } else {
        Class::Plain
    }
}

fn asm_word(word: &str) -> Class {
    let register = word.len() > 1 && word.starts_with(['v', 'c', 'r', 'o', 's']) && word[1..].bytes().all(|b| b.is_ascii_digit());
    if register {
        Class::Builtin
    } else if asm::is_mnemonic(word) || asm::is_mnemonic(word.strip_suffix("_sat").unwrap_or(word)) {
        Class::Keyword
    } else {
        Class::Plain
    }
}

/// Colored ranges of one line. `in_comment` carries a `/* */` over lines.
pub fn highlight(line: &str, language: Language, in_comment: &mut bool) -> Vec<(Range<usize>, Class)> {
    let bytes = line.as_bytes();
    let mut out: Vec<(Range<usize>, Class)> = Vec::new();
    let mut push = |range: Range<usize>, class: Class| match out.last_mut() {
        _ if range.is_empty() => {}
        Some((last, c)) if *c == class => last.end = range.end,
        _ => out.push((range, class)),
    };
    let asm = language == Language::Asm;
    let mut i = 0;
    while i < bytes.len() {
        let rest = &line[i..];
        let start = i;
        if *in_comment || (!asm && rest.starts_with("/*")) {
            let skip = if *in_comment { 0 } else { 2 };
            let end = rest[skip..].find("*/").map(|n| n + skip + 2);
            *in_comment = end.is_none();
            i += end.unwrap_or(rest.len());
            push(start..i, Class::Comment);
        } else if asm && rest.starts_with(";@") {
            let end = rest[2..].find(';').map_or(rest.len(), |n| n + 2);
            i += end;
            push(start..i, Class::Directive);
        } else if (asm && bytes[i] == b';') || (!asm && rest.starts_with("//")) {
            i = bytes.len();
            push(start..i, Class::Comment);
        } else if (bytes[i] == b'#' && !asm) || (bytes[i] == b'.' && asm && line[..i].trim().is_empty()) {
            i = if asm { bytes.len().min(i + rest.find(';').unwrap_or(rest.len())) } else { bytes.len() };
            push(start..i, Class::Directive);
        } else if bytes[i].is_ascii_digit() || (bytes[i] == b'.' && bytes.get(i + 1).is_some_and(u8::is_ascii_digit)) {
            while i < bytes.len() && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'.') {
                i += 1;
            }
            push(start..i, Class::Number);
        } else if bytes[i].is_ascii_alphabetic() || bytes[i] == b'_' {
            while i < bytes.len() && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_') {
                i += 1;
            }
            let word = &line[start..i];
            // `.x` after a value is a swizzle, never a function.
            let member = start > 0 && bytes[start - 1] == b'.';
            let class = if member { Class::Plain } else if asm { asm_word(word) } else { glsl_word(word) };
            push(start..i, class);
        } else {
            i += rest.chars().next().map_or(1, char::len_utf8);
            push(start..i, Class::Plain);
        }
    }
    out
}

/// Draws `line` in color with its upper left corner at `pos`.
pub fn draw_line(ui: &Ui, pos: [f32; 2], line: &str, spans: &[(Range<usize>, Class)]) {
    let list = ui.get_window_draw_list();
    let mut x = pos[0];
    for (range, class) in spans {
        let part = &line[range.clone()];
        list.add_text([x, pos[1]], class.color(), part);
        x += ui.calc_text_size(part)[0];
    }
}

#[derive(Default)]
pub struct Editor {
    cursor: usize,
    /// Byte position to move the caret to.
    goto: Option<usize>,
    blink: f32,
    /// Frames left to keep the caret in view; imgui scrolls on its own just
    /// after the focus moves.
    follow: u8,
}

struct Handler<'a> {
    cursor: &'a mut usize,
    goto: &'a mut Option<usize>,
    active: &'a mut bool,
    /// Length before this frame's edit, to tell typing from deleting.
    length: usize,
}

impl InputTextCallbackHandler for Handler<'_> {
    fn on_completion(&mut self, mut data: TextCallbackData) {
        let cursor = data.cursor_pos();
        data.insert_chars(cursor, "  ");
        (*self.active, *self.cursor) = (true, data.cursor_pos());
    }

    /// Enter keeps the indentation and deepens it after `{`.
    fn on_edit(&mut self, mut data: TextCallbackData) {
        let cursor = data.cursor_pos();
        let text = data.str();
        if text.len() == self.length + 1 && text[..cursor].ends_with('\n') {
            let previous = text[..cursor - 1].rsplit('\n').next().unwrap_or("");
            let mut indent: String = previous.chars().take_while(|c| *c == ' ' || *c == '\t').collect();
            if previous.trim_end().ends_with('{') {
                indent.push_str("  ");
            }
            if !indent.is_empty() {
                data.insert_chars(cursor, &indent);
            }
        }
        (*self.active, *self.cursor) = (true, data.cursor_pos());
    }

    fn on_always(&mut self, mut data: TextCallbackData) {
        if let Some(at) = self.goto.take() {
            let at = at.min(data.str().len());
            data.set_cursor_pos(at);
            data.clear_selection();
        }
        (*self.active, *self.cursor) = (true, data.cursor_pos());
    }
}

impl Editor {
    /// Moves the caret to the start of a line (from 1) and focuses the editor.
    pub fn go_to_line(&mut self, text: &str, line: usize) {
        let at = text.split_inclusive('\n').take(line.saturating_sub(1)).map(str::len).sum();
        self.goto = Some(at);
        self.cursor = usize::MAX;
    }

    /// Returns whether the text changed. `errors` are lines from 1 with messages.
    pub fn draw(&mut self, ui: &Ui, text: &mut String, language: Language, errors: &[(usize, &str)], size: [f32; 2]) -> bool {
        let mut changed = false;
        let background = ui.push_style_color(StyleColor::ChildBg, [0.075, 0.085, 0.105, 1.0]);
        let padding = ui.push_style_var(StyleVar::WindowPadding([0.0, 0.0]));
        ui.child_window("source").size(size).horizontal_scrollbar(true).build(|| changed = self.contents(ui, text, language, errors));
        padding.pop();
        background.pop();
        changed
    }

    fn contents(&mut self, ui: &Ui, text: &mut String, language: Language, errors: &[(usize, &str)]) -> bool {
        let height = ui.text_line_height();
        let space = ui.calc_text_size(" ")[0];
        let lines = text.split('\n').count();
        let digits = lines.to_string().len().max(3);
        let gutter = (digits + 2) as f32 * space;
        let pad = [4.0, 4.0];
        let widest = text.split('\n').map(|l| ui.calc_text_size(l)[0]).fold(0.0, f32::max);
        let view = ui.window_size();
        let size = [
            (widest + pad[0] * 2.0 + space * 4.0).max(view[0] - gutter - 16.0),
            ((lines + 2) as f32 * height + pad[1] * 2.0).max(view[1] - 18.0),
        ];
        let origin = ui.cursor_screen_pos();
        let top = origin[1] + pad[1];
        let left = origin[0] + gutter + pad[0];

        // Error lines go below the text.
        for (line, _) in errors {
            let y = top + (*line as f32 - 1.0) * height;
            ui.get_window_draw_list()
                .add_rect([origin[0], y], [origin[0] + gutter + size[0], y + height], [0.55, 0.16, 0.16, 0.45])
                .filled(true)
                .build();
        }

        let mut active = false;
        let before = self.cursor;
        ui.set_cursor_screen_pos([origin[0] + gutter, origin[1]]);
        if self.goto.is_some() {
            ui.set_keyboard_focus_here();
        }
        let changed = {
            let _styles = (
                ui.push_style_color(StyleColor::Text, [0.0; 4]),
                ui.push_style_color(StyleColor::FrameBg, [0.0; 4]),
                ui.push_style_color(StyleColor::NavHighlight, [0.0; 4]),
                ui.push_style_color(StyleColor::TextSelectedBg, [0.3, 0.5, 0.8, 0.4]),
                ui.push_style_var(StyleVar::FramePadding(pad)),
                ui.push_style_var(StyleVar::FrameBorderSize(0.0)),
                ui.push_style_var(StyleVar::ChildBorderSize(0.0)),
            );
            let handler = Handler { cursor: &mut self.cursor, goto: &mut self.goto, active: &mut active, length: text.len() };
            let events = InputTextMultilineCallback::ALWAYS | InputTextMultilineCallback::EDIT | InputTextMultilineCallback::COMPLETION;
            ui.input_text_multiline("##text", text, size).callback(events, handler).build()
        };

        let first = (ui.scroll_y() / height).floor().max(0.0) as usize;
        let last = first + (view[1] / height) as usize + 2;
        let mut in_comment = false;
        for (n, line) in text.split('\n').enumerate() {
            let spans = highlight(line, language, &mut in_comment);
            if n < first || n > last {
                continue;
            }
            let y = top + n as f32 * height;
            let bad = errors.iter().find(|(l, _)| *l == n + 1);
            let color = if bad.is_some() { [1.0, 0.6, 0.55, 1.0] } else { [0.4, 0.44, 0.5, 1.0] };
            ui.get_window_draw_list().add_text([origin[0] + space * 0.5, y], color, format!("{:>digits$}", n + 1));
            draw_line(ui, [left, y], line, &spans);
            if let Some((_, message)) = bad
                && ui.is_mouse_hovering_rect([origin[0], y], [left + size[0], y + height])
                && ui.is_window_hovered_with_flags(imgui::WindowHoveredFlags::CHILD_WINDOWS)
            {
                ui.tooltip_text(message);
            }
        }

        if active {
            self.blink = if self.cursor == before { self.blink + ui.io().delta_time } else { 0.0 };
            let mut at = self.cursor.min(text.len());
            while !text.is_char_boundary(at) {
                at -= 1;
            }
            let line_start = text[..at].rfind('\n').map_or(0, |p| p + 1);
            let x = ui.calc_text_size(&text[line_start..at])[0];
            let y = text[..at].matches('\n').count() as f32 * height;
            if self.blink % 1.0 < 0.6 {
                let (x, y) = (left + x, top + y);
                ui.get_window_draw_list().add_line([x, y], [x, y + height], [0.95, 0.95, 1.0, 1.0]).build();
            }
            self.follow = if self.cursor != before { 4 } else { self.follow.saturating_sub(1) };
            if self.follow > 0 {
                // With a line or a few columns to spare.
                let (sx, sy) = (ui.scroll_x(), ui.scroll_y());
                let bottom = y + height * 2.0 + pad[1] + 16.0;
                if y - height < sy {
                    ui.set_scroll_y((y - height).max(0.0));
                } else if bottom > sy + view[1] {
                    ui.set_scroll_y(bottom - view[1]);
                }
                let right = gutter + x + space * 6.0 + 16.0;
                if x - space * 4.0 < sx {
                    ui.set_scroll_x((x - space * 4.0).max(0.0));
                } else if right > sx + view[0] {
                    ui.set_scroll_x(right - view[0]);
                }
            }
        }
        changed
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn classes(line: &str, language: Language) -> Vec<(&str, Class)> {
        highlight(line, language, &mut false).into_iter().map(|(r, c)| (&line[r], c)).collect()
    }

    #[test]
    fn colors_cover_the_whole_line() {
        for (line, language) in [("vec3 a = b.xyz*2.0; // 日本語", Language::Glsl), ("  mad r0.x, v1, -c2 ; 説明", Language::Asm)] {
            let spans = highlight(line, language, &mut false);
            assert_eq!(spans.iter().map(|(r, _)| &line[r.clone()]).collect::<String>(), line);
        }
    }

    #[test]
    fn words_get_their_class() {
        let c = classes("float x = sin(1.5);", Language::Glsl);
        assert!(c.contains(&("float", Class::Type)) && c.contains(&("sin", Class::Builtin)) && c.contains(&("1.5", Class::Number)));
        let c = classes("dp3_sat r1.x, r0, c0 ; note", Language::Asm);
        assert!(c.contains(&("dp3_sat", Class::Keyword)) && c.contains(&("c0", Class::Builtin)) && c.contains(&("; note", Class::Comment)));
        assert_eq!(classes(";@ c0 vec3 tint", Language::Asm), [(";@ c0 vec3 tint", Class::Directive)]);
    }

    #[test]
    fn block_comments_continue_over_lines() {
        let mut state = false;
        highlight("a /* b", Language::Glsl, &mut state);
        assert!(state);
        assert_eq!(highlight("c */ d", Language::Glsl, &mut state)[0], (0..4, Class::Comment));
        assert!(!state);
    }
}
