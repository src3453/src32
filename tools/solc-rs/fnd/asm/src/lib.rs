//! `/bin/asm`: the SRC32 assembler on Foundation.
#![no_std]

mod heap;

fnd::main!(run);

fn run() -> i32 {
    src32_asm::cli::run(&solc_fnd_system::arguments(), &solc_fnd_system::Foundation)
}
