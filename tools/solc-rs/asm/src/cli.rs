//! The `asm` command line, shared by the host and Foundation binaries.

use alloc::string::String;
use alloc::vec::Vec;

use crate::asm::Assembler;
use crate::{Files, Result};

/// What a command needs from the operating system besides includes.
pub trait System: Files {
    fn write(&self, path: &str, data: &[u8]) -> Result<()>;
    /// Prints a line to standard output.
    fn out(&self, line: &str);
    /// Prints a line to standard error.
    fn err(&self, line: &str);
}

/// Reads a source file named on the command line.
pub fn read_input(system: &dyn System, path: &str) -> Result<String> {
    system
        .read(path)?
        .ok_or_else(|| error!("cannot open '{path}'"))
}

/// `path` with its extension replaced.
pub fn with_extension(path: &str, extension: &str) -> String {
    let name_start = path.rfind(['/', '\\']).map_or(0, |p| p + 1);
    let end = match path[name_start..].rfind('.') {
        Some(p) if p > 0 => name_start + p,
        _ => path.len(),
    };
    crate::format!("{}.{extension}", &path[..end])
}

/// Whether `path` ends in `.extension`, ignoring case.
pub fn has_extension(path: &str, extension: &str) -> bool {
    path.rsplit_once('.')
        .is_some_and(|(_, e)| e.eq_ignore_ascii_case(extension))
}

/// Assembles `text` and returns the bytes of `output`: a `.wax` for that
/// extension, else the raw image.
pub fn assemble_file(
    system: &dyn System,
    text: &str,
    input: &str,
    output: &str,
    strip: bool,
    entry: Option<&str>,
) -> Result<Vec<u8>> {
    let wax = has_extension(output, "wax");
    let object = has_extension(output, "o");
    if entry.is_some() && !wax {
        bail!("--entry requires an output path with the .wax extension");
    }
    let mut assembler = Assembler::new(strip || wax, wax, system);
    if object {
        assembler.set_object();
    }
    let directory = system.dirname(&system.absolute(input));
    assembler.assemble(text, input, &directory)?;
    if object {
        Ok(assembler.object_file())
    } else if wax {
        assembler.wax(entry)
    } else if assembler.is_protected() {
        bail!(".PROTECTED requires an output path with the .wax extension")
    } else {
        Ok(assembler.output().to_vec())
    }
}

const USAGE: &str = "usage: asm INPUT [-o OUTPUT] [--strip] [--entry LABEL]
OUTPUT ending in .wax is a WAX executable (default: INPUT with .wax), in .o a
relocatable object for cc, else a raw image.";

/// Runs `asm` with the arguments after the program name; returns the exit status.
pub fn run(args: &[&str], system: &dyn System) -> i32 {
    let (mut input, mut output, mut entry, mut strip) = (None, None, None, false);
    let mut args = args.iter();
    while let Some(&arg) = args.next() {
        match arg {
            "-h" | "--help" => {
                system.out(USAGE);
                return 0;
            }
            "-o" | "--output" => output = args.next().copied(),
            "--entry" => entry = args.next().copied(),
            "--strip" => strip = true,
            _ if input.is_none() && !arg.starts_with('-') => input = Some(arg),
            _ => {
                system.err(USAGE);
                return 2;
            }
        }
    }
    let Some(input) = input else {
        system.err(USAGE);
        return 2;
    };
    let output = output.map_or_else(|| with_extension(input, "wax"), String::from);
    let result = read_input(system, input).and_then(|text| {
        let bytes = assemble_file(system, &text, input, &output, strip, entry)?;
        system.write(&output, &bytes)?;
        Ok(bytes.len())
    });
    match result {
        // Quiet for an object: cc assembles them on its way to a program.
        Ok(_) if has_extension(&output, "o") => 0,
        Ok(size) => {
            system.out(&crate::format!("Assembled {size} bytes -> {output}"));
            0
        }
        Err(e) => {
            system.err(&crate::format!("asm error: {e}"));
            1
        }
    }
}
