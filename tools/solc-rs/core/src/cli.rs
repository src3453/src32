//! The `solc` command line, shared by the host and Foundation binaries.

use alloc::string::{String, ToString};

use src32_asm::cli::{System, assemble_file, has_extension, read_input, with_extension};

use crate::{Options, Result, compile};

const USAGE: &str = "usage: solc INPUT.sol [-o OUTPUT] [options]
OUTPUT ending in .wax is a WAX executable (default: INPUT with .wax),
in .a or .s assembly, else a raw image.
  -S                      write assembly
  --debug                 comment the assembly
  -O size|speed           optimise for size (default) or speed
  --no-short-mode         do not use Short Mode
  --keep-unused-functions keep unreachable functions
  --var-base N  --stack-top N  --read-only-data-base N  --org N
  --foundation            imply !abi_compat \"Foundation\"";

fn number(text: &str) -> Option<u32> {
    let (digits, radix) = match text.get(..2) {
        Some("0x" | "0X") => (&text[2..], 16),
        Some("0b" | "0B") => (&text[2..], 2),
        _ => (text, 10),
    };
    u32::from_str_radix(digits, radix).ok()
}

fn build(
    system: &dyn System,
    input: &str,
    output: &str,
    assembly: bool,
    options: &Options,
) -> Result<()> {
    let source = read_input(system, input)?;
    let compiled = compile(&source, Some(input), options, system)?;
    // On Foundation, including an installed library would otherwise list every
    // function the program does not use.
    for warning in compiled.warnings.iter().filter(|w| !w.starts_with("/lib/sol/")) {
        system.err(&crate::format_string(&["WARNING: ", warning]));
    }
    if assembly {
        return system.write(output, compiled.asm.as_bytes());
    }
    let bytes = assemble_file(system, &compiled.asm, input, output, false, None)?;
    system.write(output, &bytes)
}

/// Runs `solc` with the arguments after the program name; returns the exit
/// status. `foundation` implies `!abi_compat "Foundation"`.
pub fn run(args: &[&str], foundation: bool, system: &dyn System) -> i32 {
    let mut options = Options {
        foundation,
        ..Options::default()
    };
    let (mut input, mut output, mut assembly) = (None, None, false);
    let mut args = args.iter();
    let usage = || {
        system.err(USAGE);
        2
    };
    while let Some(&arg) = args.next() {
        match arg {
            "-h" | "--help" => {
                system.out(USAGE);
                return 0;
            }
            "-o" | "--out" => match args.next() {
                Some(&path) => output = Some(path),
                None => return usage(),
            },
            "-S" => assembly = true,
            "--debug" => options.debug = true,
            "--no-short-mode" => options.no_short_mode = true,
            "--keep-unused-functions" => options.keep_unused_functions = true,
            "--foundation" => options.foundation = true,
            "-O" => match args.next() {
                Some(&"size") => {}
                Some(&"speed") => options.no_short_mode = true,
                _ => return usage(),
            },
            "--var-base" | "--stack-top" | "--read-only-data-base" | "--org" => {
                let Some(value) = args.next().and_then(|v| number(v)) else {
                    return usage();
                };
                let slot = match arg {
                    "--var-base" => &mut options.var_base,
                    "--stack-top" => &mut options.stack_top,
                    "--read-only-data-base" => &mut options.rodata_base,
                    _ => &mut options.org,
                };
                *slot = Some(value);
            }
            _ if input.is_none() && !arg.starts_with('-') => input = Some(arg),
            _ => return usage(),
        }
    }
    let Some(input) = input else {
        return usage();
    };
    let output = output.map_or_else(
        || with_extension(input, if assembly { "a" } else { "wax" }),
        ToString::to_string,
    );
    let assembly = assembly || has_extension(&output, "a") || has_extension(&output, "s");
    match build(system, input, &output, assembly, &options) {
        Ok(()) => {
            system.out(&crate::format_string(&["Wrote ", &output]));
            0
        }
        Err(e) => {
            let message: String = e.to_string();
            system.err(&crate::format_string(&["sol compile error: ", &message]));
            1
        }
    }
}
