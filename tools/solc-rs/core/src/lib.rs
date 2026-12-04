//! sol compiler for SRC32: a `no_std` port of the compile path of
//! `tools/solc` (the front end `compile_program` and `sol_compiler.py`). The
//! sol VM and REPL are not ported. The assembler is the `src32-asm` crate.
//!
//! The Python implementation is the reference: for the same input this crate
//! produces the same assembly text and the same output bytes
//! (`tools/solc-rs/test_parity.py`). Change both together. The one deliberate
//! difference is the stack depth check ([`stack`]), a single linear pass.
#![no_std]

extern crate alloc;

use alloc::string::String;
use alloc::vec::Vec;

pub use src32_asm::{Error, Files, Result, asm, normalize_newlines, normalize_path, wax};

/// Returns an `Err` with a formatted message.
macro_rules! bail {
    ($($arg:tt)*) => { return Err($crate::Error(alloc::format!($($arg)*))) };
}
/// `format!` into an [`Error`].
macro_rules! error {
    ($($arg:tt)*) => { $crate::Error(alloc::format!($($arg)*)) };
}

/// Concatenates `parts`.
pub(crate) fn format_string(parts: &[&str]) -> String {
    parts.concat()
}

pub mod cli;
mod codegen;
mod float;
mod front;
mod lexer;
mod stack;

/// Command-line settings; `None` leaves the choice to the source or default.
#[derive(Clone, Default)]
pub struct Options {
    /// Add `; op arg` comments to the assembly.
    pub debug: bool,
    pub var_base: Option<u32>,
    pub stack_top: Option<u32>,
    pub rodata_base: Option<u32>,
    pub org: Option<u32>,
    pub no_short_mode: bool,
    pub keep_unused_functions: bool,
    /// Compile as if the main source had `!abi_compat "Foundation"`; the
    /// `solc` that runs on Foundation always sets this.
    pub foundation: bool,
}

/// A compiled program as assembly text.
pub struct Compiled {
    pub asm: String,
    /// Warnings (unused functions), without a `WARNING: ` prefix.
    pub warnings: Vec<String>,
}

/// Compiles sol `source` to SRC32 assembly.
pub fn compile(
    source: &str,
    source_path: Option<&str>,
    options: &Options,
    files: &dyn Files,
) -> Result<Compiled> {
    codegen::compile(source, source_path, options, files)
}
