# SRC32 Extension D — Dispatch

Revision 0.1 (2026-12-12). Status: experimental. Implemented by the `dispatch`
CPU (`--cpu dispatch`, `src/cpu_dispatch.rs`).

Extension D lets a program group instructions that issue in the same cycle. It
is used to measure how much an explicitly grouped (VLIW-like) core would gain.

## 1. Instruction

| Opcode | Format | Instruction |
| --- | --- | --- |
| `0x26` | `[op:6][0:10][imm16:16]` | `DIS imm16` |

`DIS n` asks the CPU to issue the next `n` instructions together. `n` is a
signed 16-bit value. Let `W` be the maximum number of execution units (§2).

- `2 <= n <= W`: the next `n` instructions form a group.
- `n <= 1` (negative values, `0` and `1`) or `n > W`: ignored.

`DIS` is a timing hint. **The architectural result is always that of executing
the instructions one at a time, in order.** A CPU without Extension D executes
`DIS` as `NOP`, so the same binary runs on every CPU kind.

## 2. Discovery

- `CPU_FEATURES` bit 12 (`0x1000`) reports Extension D.
- `CPUID` writes the maximum number of execution units to **R3**. A CPU without
  Extension D writes `0`. `CPUID` therefore overwrites R1, R2 and R3.

The `dispatch` CPU has `W = 2` and reports `CPU_FEATURES = 0x1B7F`.

## 3. Grouping rules

The instructions of a group issue in one cycle. When the next instruction cannot
join, the group is split: that instruction starts the following cycle. A split
never changes results. It happens when the instruction:

- reads a register written earlier in the same cycle (true dependency);
- writes a register written earlier in the same cycle;
- is a second memory access, or a second `MUL`/`MULH`/`DIV`/`DIVU`/`MOD`;
- reads a register loaded in the previous cycle;
- is not groupable. Groupable instructions are `NOP`, the integer ALU
  operations, `MUL`/`DIV`/`MOD`, `LDIL`/`LDIH`, loads, stores, branches and
  jumps within Normal Mode. Everything else (Short Mode and the mode switches,
  `SYSCALL`, `MFSR`, `MTSR`, `IRET`, `HALT`, `CPUID`, Extensions F and a,
  another `DIS`) issues alone.

A later instruction of a group may overwrite a register that an earlier one
reads; it sees the old value, as in sequential execution.

A branch or jump ends the group, and so does any change of control flow (an
exception). Instructions that were still to be grouped issue one at a time.

## 4. Interrupts and faults

IRQs are accepted only between cycles. Because a group has sequential semantics,
faults stay precise: `EPC` is the faulting instruction, and earlier
instructions of the group have completed. Nothing about a group is saved across
a trap; after `IRET` the remaining instructions issue one at a time.

## 5. Timing model of the `dispatch` CPU

| Event | Cycles |
| --- | --- |
| Group, or a single instruction | 1 |
| `DIS` that forms a group | 0 |
| Ignored `DIS` | 1 |
| Load followed by a reader of the loaded register | +1 |
| `MUL`/`MULH` | +2 |
| `DIV`/`DIVU`/`MOD` | +15 |
| Jump, or conditional branch against backward-taken / forward-not-taken | +2 |

Without `DIS` this matches the pipeline CPU without caches except for pipeline
fill and trap entry. Not modelled: instruction fetch bandwidth, the size cost of
`DIS` in a fetch group, L1 caches, and load-use stalls after a load in Short
Mode. The results are therefore optimistic.

## 6. Compiler support

llvm-src32 schedules for Extension D with `--dispatch-width 2`
(`tools/llvm-src32/README.md`). It is off by default, because every `DIS` costs
a cycle on a CPU without the extension.
