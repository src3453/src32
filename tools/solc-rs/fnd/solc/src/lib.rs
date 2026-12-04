//! `/bin/solc`: the sol compiler on Foundation. `!abi_compat "Foundation"`
//! is implied.
#![no_std]

fnd::main!(run);

fn run() -> i32 {
    solc_core::cli::run(&solc_fnd_system::arguments(), true, &solc_fnd_system::Foundation)
}
