//! Files and the console of Foundation for the `solc` and `asm` commands.
#![no_std]

extern crate alloc;

use alloc::ffi::CString;
use alloc::string::String;
use alloc::vec::Vec;

use fnd::fs::File;
use fnd::io::{Stderr, Stdout};
use src32_asm::cli::System;
use src32_asm::{Error, Files, Result, format, normalize_newlines, normalize_path};

/// Where includes that are not next to the including file are looked up.
const LIBRARY_DIR: &str = "/lib/sol";

pub struct Foundation;

fn c_path(path: &str) -> Result<CString> {
    CString::new(path).map_err(|_| Error(format!("invalid path: {path}")))
}

fn failed(what: &str, path: &str, error: fnd::Error) -> Error {
    Error(format!("cannot {what} '{path}': {error}"))
}

fn exists(path: &str) -> bool {
    c_path(path).is_ok_and(|p| fnd::fs::stat(&p).is_ok())
}

impl Files for Foundation {
    fn absolute(&self, path: &str) -> String {
        let mut buffer = [0u8; 1025];
        let cwd = fnd::fs::current_dir(&mut buffer).unwrap_or("/");
        normalize_path(cwd, path)
    }

    fn resolve(&self, base_dir: Option<&str>, name: &str) -> String {
        let local = match base_dir {
            Some(base) => normalize_path(base, name),
            None => self.absolute(name),
        };
        if !name.starts_with('/') && !exists(&local) {
            let library = normalize_path(LIBRARY_DIR, name);
            if exists(&library) {
                return library;
            }
        }
        local
    }

    fn read(&self, path: &str) -> Result<Option<String>> {
        let mut file = match File::open(&c_path(path)?, fnd::fs::FND_OPEN_READ) {
            Ok(file) => file,
            Err(e) if e == fnd::Error::NOT_FOUND => return Ok(None),
            Err(e) => return Err(failed("open", path, e)),
        };
        let mut bytes = Vec::new();
        let mut chunk = alloc::vec![0u8; 4096];
        loop {
            let n = file.read(&mut chunk).map_err(|e| failed("read", path, e))?;
            if n == 0 {
                break;
            }
            bytes.extend_from_slice(&chunk[..n]);
        }
        let text = String::from_utf8(bytes).map_err(|_| Error(format!("'{path}' is not UTF-8")))?;
        Ok(Some(normalize_newlines(text)))
    }

    fn dirname(&self, path: &str) -> String {
        match path.rfind('/') {
            Some(0) | None => String::from("/"),
            Some(p) => String::from(&path[..p]),
        }
    }
}

impl System for Foundation {
    fn write(&self, path: &str, data: &[u8]) -> Result<()> {
        let mut file = File::create(&c_path(path)?).map_err(|e| failed("create", path, e))?;
        file.write_all(data).map_err(|e| failed("write", path, e))
    }

    fn out(&self, line: &str) {
        let _ = Stdout.write(line.as_bytes());
        let _ = Stdout.write(b"\n");
    }

    fn err(&self, line: &str) {
        let _ = Stderr.write(line.as_bytes());
        let _ = Stderr.write(b"\n");
    }
}

/// The arguments after the command name.
pub fn arguments() -> Vec<&'static str> {
    fnd::args().collect()
}
