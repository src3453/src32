//! The host file system for the shared command lines. Paths are resolved as
//! the Python tools resolve them.

use std::path::{Path, PathBuf};

use src32_asm::cli::System;
use src32_asm::{Error, Files, Result, normalize_newlines};

pub struct Host;

fn absolute(path: &Path) -> PathBuf {
    std::path::absolute(path).unwrap_or_else(|_| path.to_path_buf())
}

fn text(path: impl AsRef<Path>) -> String {
    path.as_ref().to_string_lossy().into_owned()
}

impl Files for Host {
    fn absolute(&self, path: &str) -> String {
        text(absolute(Path::new(path)))
    }

    fn resolve(&self, base_dir: Option<&str>, name: &str) -> String {
        match base_dir {
            Some(base) => text(absolute(&Path::new(base).join(name))),
            None => text(absolute(Path::new(name))),
        }
    }

    fn read(&self, path: &str) -> Result<Option<String>> {
        if !Path::new(path).exists() {
            return Ok(None);
        }
        match std::fs::read_to_string(path) {
            Ok(content) => Ok(Some(normalize_newlines(content))),
            Err(e) => Err(Error(format!("cannot read '{path}': {e}"))),
        }
    }

    fn dirname(&self, path: &str) -> String {
        text(Path::new(path).parent().unwrap_or(Path::new(path)))
    }
}

impl System for Host {
    fn write(&self, path: &str, data: &[u8]) -> Result<()> {
        std::fs::write(path, data).map_err(|e| Error(format!("cannot write '{path}': {e}")))
    }

    fn out(&self, line: &str) {
        println!("{line}");
    }

    fn err(&self, line: &str) {
        eprintln!("{line}");
    }
}
