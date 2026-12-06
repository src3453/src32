//! SRC32 assembler ([`asm`], a port of `tools/asm/asm.py`) and WAX v2 writer
//! ([`wax`], `tools/wax/wax.py`), `no_std` so that they run on Foundation.
//! The Python tools are the reference: the output bytes are the same.
#![no_std]

extern crate alloc;

use alloc::string::String;
use alloc::vec::Vec;

/// An error message, worded as the Python tools word it.
#[derive(Debug)]
pub struct Error(pub String);

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter) -> core::fmt::Result {
        f.write_str(&self.0)
    }
}

pub type Result<T> = core::result::Result<T, Error>;

/// `format!` into an [`Error`].
#[macro_export]
macro_rules! error {
    ($($arg:tt)*) => { $crate::Error($crate::format!($($arg)*)) };
}
/// Returns `Err(error!(…))`.
#[macro_export]
macro_rules! bail {
    ($($arg:tt)*) => { return Err($crate::Error($crate::format!($($arg)*))) };
}
pub use alloc::format;

pub mod asm;
pub mod cli;
pub mod wax;

/// The file system includes are read from.
pub trait Files {
    /// The absolute, normalised form of `path`.
    fn absolute(&self, path: &str) -> String;
    /// The absolute path of `name` included by a file in `base_dir` (`None`:
    /// the main source has no path). A missing file may be returned as is;
    /// [`Files::read`] then reports it.
    fn resolve(&self, base_dir: Option<&str>, name: &str) -> String;
    /// The text of the file at `path` with `\n` line endings, or `None` if
    /// there is no such file.
    fn read(&self, path: &str) -> Result<Option<String>>;
    /// The directory of the absolute path `path`.
    fn dirname(&self, path: &str) -> String;
}

/// Turns the line endings of a text file into `\n`, as Python's text mode does.
pub fn normalize_newlines(text: String) -> String {
    if !text.contains('\r') {
        return text;
    }
    let mut out = String::with_capacity(text.len());
    let mut chars = text.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\r' {
            if chars.peek() == Some(&'\n') {
                chars.next();
            }
            out.push('\n');
        } else {
            out.push(c);
        }
    }
    out
}

/// Joins `path` to `base` (unless absolute) and removes `.`, `..` and repeated
/// separators from the `/`-separated result (POSIX `abspath`).
pub fn normalize_path(base: &str, path: &str) -> String {
    let joined = if path.starts_with('/') {
        String::from(path)
    } else {
        alloc::format!("{base}/{path}")
    };
    let mut parts: Vec<&str> = Vec::new();
    for part in joined.split('/') {
        match part {
            "" | "." => {}
            ".." => {
                parts.pop();
            }
            _ => parts.push(part),
        }
    }
    alloc::format!("/{}", parts.join("/"))
}
