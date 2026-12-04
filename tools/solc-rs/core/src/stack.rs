//! Static data stack depth check: one pass over each function in instruction
//! order.
//!
//! It replaces the worklist analysis of `check_static_stack_safety`. sol only
//! has `if` and `while`, so every forward target is recorded before it is
//! reached and every backward target (a loop start) has already been visited:
//! comparing depths at jumps is enough. Code after `ret`, `retn`, `halt` or
//! `jmp` is skipped until a recorded target.

use alloc::string::String;
use alloc::vec;
use alloc::vec::Vec;

use crate::front::{Op, Program};
use crate::{Error, Result};

const UNKNOWN: i32 = -1;

pub fn check(program: &Program, capacity_bytes: u32) -> Result<()> {
    let count = program.instructions.len();
    let capacity = (capacity_bytes / 4) as i32;
    // Segment starts: the main program at 0, then each function.
    let mut starts: Vec<(usize, Option<&str>)> = vec![(0, None)];
    for name in program.functions.keys() {
        starts.push((program.labels[name], Some(name)));
    }
    starts.sort_by_key(|s| s.0);

    // The depth on entry of each instruction, once known.
    let mut depths = vec![UNKNOWN; count];
    for (k, &(start, function)) in starts.iter().enumerate() {
        let end = starts.get(k + 1).map_or(count, |s| s.0);
        let mut depth = Some(0i32);
        for pc in start..end {
            let inst = &program.instructions[pc];
            let fail = |message: String| -> Error {
                match &inst.loc {
                    Some(l) => error!("{}: {message}", l.format()),
                    None => Error(message),
                }
            };
            let known = depths[pc];
            let current = match depth {
                Some(d) => {
                    if known != UNKNOWN && known != d {
                        return Err(fail(alloc::format!(
                            "inconsistent stack depth at pc {pc}: {known} and {d}"
                        )));
                    }
                    d
                }
                None if known != UNKNOWN => known,
                None => continue,
            };
            depths[pc] = current;

            let op = inst.op;
            // (values required, change of depth)
            let (required, delta) = match op {
                Op::Push | Op::Arg | Op::ArgAddr | Op::LocalAddr | Op::StackSize => (0, 1),
                Op::Add | Op::Sub | Op::Mul | Op::Div | Op::Mod | Op::And | Op::Or | Op::Xor
                | Op::Shl | Op::Shr | Op::Eq | Op::Neq | Op::Lt | Op::Gt | Op::Le | Op::Ge => (2, -1),
                Op::Neg | Op::Not | Op::Sgn | Op::Ld | Op::Ldb | Op::Ldh => (1, 0),
                Op::Dup => (1, 1),
                Op::Drop => (1, -1),
                Op::Swap => (2, 0),
                Op::Rot => (3, 0),
                Op::Over | Op::Tuck => (2, 1),
                Op::Nip => (2, -1),
                Op::St | Op::Stb | Op::Sth => (2, -2),
                Op::Jz | Op::Jnz => (1, -1),
                Op::Call => {
                    let name = inst.text();
                    let Some(meta) = program.functions.get(name) else {
                        return Err(fail(alloc::format!("call to unknown function: {name}")));
                    };
                    // A function with any `ret` leaves one value.
                    let returns = program.instructions[program.labels[name]..]
                        .iter()
                        .enumerate()
                        .take_while(|(offset, _)| {
                            let at = program.labels[name] + offset;
                            at == program.labels[name] || !starts.iter().any(|s| s.0 == at)
                        })
                        .any(|(_, x)| x.op == Op::Ret);
                    (meta.argcount as i32, returns as i32 - meta.argcount as i32)
                }
                Op::Ret => (1, 0),
                // `retn` discards whatever the function left.
                Op::Retn => (0, -current),
                Op::Jmp | Op::Halt | Op::Asm => (0, 0),
            };
            if current < required {
                return Err(fail(alloc::format!(
                    "stack underflow at {} (pc {pc}): requires {required}, has {current}",
                    op.name()
                )));
            }
            let after = current + delta;
            if after > capacity {
                return Err(fail(alloc::format!(
                    "stack overflow at {} (pc {pc}): depth {after} exceeds {capacity}",
                    op.name()
                )));
            }
            if let Some(name) = function {
                if (op == Op::Ret && after != 1) || (op == Op::Retn && after != 0) {
                    return Err(fail(alloc::format!(
                        "function '{name}' returns with invalid stack depth {after}"
                    )));
                }
            }
            if matches!(op, Op::Jmp | Op::Jz | Op::Jnz) {
                let target = program.labels[inst.text()];
                if target < start || target >= end {
                    return Err(fail(alloc::format!("invalid control-flow target at pc {pc}")));
                }
                match depths[target] {
                    UNKNOWN if target > pc => depths[target] = after,
                    // A loop start inside skipped code is never reached.
                    UNKNOWN => {}
                    known if known != after => {
                        return Err(fail(if target <= pc && after > known {
                            alloc::format!("stack overflow: loop increases depth from {known} to {after}")
                        } else {
                            alloc::format!("inconsistent stack depth at pc {target}: {known} and {after}")
                        }));
                    }
                    _ => {}
                }
            }
            depth = match op {
                Op::Halt | Op::Ret | Op::Retn | Op::Jmp => None,
                _ => Some(after),
            };
        }
    }
    Ok(())
}
