# SRC32 Specification
Revision 4.1 (2026-12-17)

# Changelog
- 4.1 (2026-12-17): **Incompatible:** the CPU's IRQ input is level sensitive (§4.6).
  A request stays up until its source is acknowledged, so a handler that returns
  with `IRET` before acknowledging its IRQC source is entered again at once, and
  the number is read when the request is accepted. All sixteen IRQ slots reset to
  `HALT`, not `NOP`. Added `WAIT` (`HALT` with bit 0 set, §4.6). Extension I now
  includes `MFSR`/`MTSR` of `STATUS`, `EPC` and `CAUSE`. CPUID does not change.
- 4.0 (2026-12-17): **Incompatible:** the exception vectors `0xFFFF0004/08/0C` hold
  one instruction, like the IRQ slots, instead of a handler address. Their reset
  content is `HALT`. A supervisor program that installs exception or SYSCALL
  handlers must be rebuilt. CPUID does not change.
- 3.7 (2026-12-12): Added the experimental Extension D (dispatch, `DIS imm16`,
  opcode `0x26`; see `doc/spec_CPU_dispatch.md`). CPUID bit 12. `CPUID` now also
  writes R3 (execution units; `0` without Extension D). Every CPU kind executes
  `DIS` as `NOP` except the `dispatch` CPU, which groups instructions.
- 3.6 (2026-12-10): Implemented Extension a (§4.9) in every CPU kind and fixed its
  cycle counts. CPUID bit 11; scalar/cached/JIT report `0xB7F`, pipeline `0xFFF`.
- 3.5 (2026-12-10): Defined Extension a (atomic instructions and `FENCE`, §4.9). Not implemented yet;
  CPUID values do not change.
- 3.4 (2026-12-10): Implemented Extension F (single-precision floating point, §4.7)
  in every CPU kind. CPUID bit 6; scalar/cached/JIT report `0x37F`, pipeline `0x7FF`.
- 3.3 (2026-10-31): Tidied up the specification, added a few missing details, and clarified some points. No ISA change.
- 3.2 (2026-10-26): Added Extension C (split L1 instruction/data cache, micro-architectural,
  no ISA change). See `doc/spec_CPU_cache.md`. CPUID bit 10; the pipeline CPU reports `0x7BF`.
  CPU-reserved MMIO `0xFFFF0300..0xFFFF033F` holds the cache registers.
- 3.1 (2026-10-21): Added Extension P (privilege levels and system calls):
  `SYSCALL`/`MFSR`/`MTSR`, S/U modes, banked R28–R30, user-mode protection
  regions, and exception CAUSE codes. See `doc/spec_CPU_priv.md`. CPUID bit 8;
  scalar/cached/JIT report `0x33F`, pipeline `0x3BF`. Illegal instructions now
  trap instead of stopping the host. Bus error CAUSE is `0x8002_0000`.
- 3.0 (2026-10-18): Added host-side GUI CPU execution policies; no ISA change.
- 2.9 (2026-10-18): JIT batches validated warm native instructions inside idle-device windows; no ISA change.
- 2.8 (2026-10-18): JIT also uses bounded idle-device batching; no ISA change.
- 2.7 (2026-10-18): Added experimental opt-in `cached-relaxed` idle-device batching; no ISA change.
- 2.6 (2026-10-18): Added an opt-in experimental Cranelift JIT engine using
  Cached timing and instruction semantics; no ISA change.
- 2.5 (2026-10-18): Added an optional Cached Interpreter mode with a
  write-coherent instruction decode cache; no ISA change.
- 2.4 (2026-10-15): Added Extension p (lowercase, Pipelining) as a
  micro-architectural extension; see `doc/spec_CPU_p.md`. No ISA change.
  Pipelined CPUs report `CPU_FEATURES` bit 7 (`0xBF`); scalar and cached
  interpreter modes report `0x3F`.
- 2.3 (2026-09-17): Aligned CPUID, interrupt vectors, implemented extensions, and CPU-reserved MMIO with the Rust CPU.
- 2.2 (2026-09-17): Added Extension F definitions as a future extension; the current CPU does not implement F.
- 2.1 (2026-08-09): Added Extension S (Shortened Instructions Format).
- 2.0 (2026-08-08): Major revision with updated instruction set and encoding.
- 1.1 (2026-07-02): Added Extension M (Multiplication and Division) instructions, and `SLTU` instruction in Extension A.
- 1.0 (2026-06-20): Initial release of the specification.

## 1. Overview

SRC32 (**S**calable **32**-bit **R**ISC **C**PU) is a 32-bit educational RISC CPU.
Normal Mode uses fixed-length 32-bit instructions, and Extension S adds a Short Mode with 16-bit instructions.
This repository includes:

- CPU emulator in Rust (`src/main.rs`)
- Assembler in Python (`asm.py`)

The goal is clarity and experimentation over micro-architectural complexity.

## 1.1 CPU microarchitectures

`--cpu scalar|cached|pipeline` selects the execution engine; the same value may be set with `cpu.microarchitecture` in `config.yaml`. The pipeline remains the default. Cached interpretation uses a direct-mapped 1024-entry decode cache for devices that expose instruction generations. RAM generations change when bytes in a 4 KiB page are modified, so CPU stores, debugger writes, and DMA writes invalidate cached instructions in that page. Cache hits skip the instruction-fetch bus access; this can change bus arbitration relative to Scalar/Pipeline while leaving decoded instruction semantics unchanged. Non-cacheable devices continue through normal fetch and decode. Cached mode commits simple instructions in one cycle, MUL/MULH in three, and DIV/DIVU/MOD in sixteen; it has no pipeline hazards or branch-flush penalty.

### Experimental cached-relaxed timing

Select `--cpu cached-relaxed` or YAML `cpu.microarchitecture: cached-relaxed`
without requiring the JIT feature. This uses Cached instructions and CPUID
(`0xB7F`), but batches idle device progression in groups of at most 256 CPU
cycles (5.3 us at 48 MHz). Accesses to timing-sensitive devices (DMAC, IDC,
BMC, IRQC, PeC, CPU registers, expansion cards), timer IRQ deadlines,
HALT/IRET, and `run` budget exits flush deferred cycles. Accesses to
timing-insensitive devices (RAM/ROM, VDP/VRAM, VPU, SGU, RNG, UART; see §1.5)
do not, because no device can observe the difference. CPU cycle
budgets and multiply/divide latency remain unchanged. DMA beats, IDC
deadlines and aborts, and busy memory-to-memory channels (even when globally
disabled) retain per-cycle device processing. An IDC command waiting for its
media, with or without a DMA channel waiting on it, batches up to the cycle
before its next deadline, and any installed expansion card ends the window at
its next event. Idle IDC time advances by
the complete elapsed amount; batching must not substitute system-clock advance
for active IDC ticks or DMA arbitration.

This mode permits delayed host-input IRQ observation and altered idle bus
arbitration history. IRQ pending latches, acknowledgments, and source-level
transitions are retained; input queues are not discarded. Known timer deadlines
still split batches. VSync/IRQ0 remains host-frame driven. Profiling and direct
ticks/debug steps use ordinary per-cycle processing, so profiling does not
measure the batched engine. JIT enables the same idle-device batching while
retaining its per-instruction native-code validation and CPU budget checks.
Pipeline remains the default.

## 1.2 Experimental Cranelift JIT

Build with `--features jit` and select `--cpu jit` (or YAML
`cpu.microarchitecture: jit`). Builds without the feature reject that selection.
Pipeline remains the default. JIT reports CPUID features `0xB7F` and follows
Cached instruction, IRQ, bus, and cycle-budget semantics, including 3-cycle
MUL/MULH and 16-cycle DIV/DIVU/MOD.

Supported Normal-mode instructions are integer ALU, half-immediate, CPUID,
branch/call/return, MUL/MULH/DIV/DIVU/MOD, and LD/LDH/LDB/ST/STH/STB. The block
maximum is set by `cpu.jit_block_size` (2..=256, default 16); recommended
presets are Small=16, Medium=32, and Big=64. Blocks still end at branches and
unsupported instructions (including `SYSCALL`, `MFSR` and `MTSR`). Native
blocks run only in supervisor mode; user mode uses Cached execution because
native code does not check Extension P protection. On measured guests, larger blocks compiled more
overlapping code without running faster, so the default remains 16. Short mode,
mode transitions, HALT, IRET, and non-previewable instruction memory use Cached
execution. Single-instruction blocks remain interpreted. Only memory exposing
an explicit side-effect-free preview and generation tracking is previewed.

Compilation is tiered. After 128 dispatch visits a block's **batch** function
is compiled. It runs a validated prefix inside an idle device window without
per-instruction Rust calls. Every instruction must already hit the decode cache
with matching identity and both endpoint generations; a block that passed this
check once is stamped and only revalidated after any decode-cache fill or a
generation change in the pages it covers. The prefix is limited by the run
budget and by the idle window (Cached cycles, so MUL/DIV count 3/16). The window
ends BEFORE the next device update or known timer deadline, with no active
DMA/IDC or installed expansion cards and no pending enabled CPU IRQ.
Multiply/divide execute natively with the interpreter's results for division
by zero and `INT_MIN / -1`. A load/store calls a helper that first hands the
elapsed batch cycles to the deferred device window, then performs the same Bus
access as the interpreter, so device synchronization matches `cached-relaxed`.
Only accesses wholly inside one timing-insensitive device (§1.5) run in a
batch; any other address stops the batch before the access. A batch that finds
the deferred window used up flushes it at its starting instruction boundary. The batch also
stops right after an access if IRQC output changed or a store changed the
block's own code. Consecutive batches chain in native registers; the CPU
register MMIO block and IRQ sampling are synchronized when the chain ends.

The **conservative** function executes one instruction per cycle boundary
through Rust: Cached fetch after device/DMA progress, then native execution if
the validated decoded identity matches. A mismatch executes the actual
instruction in Cached mode and invalidates the block. Multiply/divide and memory
instructions are issued to the interpreter there. It is compiled lazily, only
after a hot block has declined the batch path 32 times (e.g. during DMA or at
budget/window edges); until then those cycles are interpreted.

Idle device progression batches up to 256 cycles using the `cached-relaxed`
policy. MMIO, timer and IDC deadlines, DMA beats, expansion cards, HALT/IRET, and
run-budget exit force synchronization. VSync remains host-frame driven. Single
stepping and `--profile-cpu` use Cached execution and strict per-cycle device
updates; profiling therefore describes the fallback engine rather than native
execution. Release builds disable the Cranelift IR verifier (debug builds keep
it); it dominated compile time.
Compilation errors fall back to Cached and are counted/logged. Dispatch entries
and accumulated native definitions are bounded at 1024 each. Cold uncompiled
entries are pruned first; if compiled/failed entries still fill dispatch, or
native block definitions reach the limit (each can own conservative and batch
functions), the module is reset only after native
execution returns. CPU reset also
clears native dispatch and releases generated code. `jit_stats()` reports
compilation time, compiled functions of either tier, batch-tier compilations, native instructions,
native batches and batched instructions, fallback cycles, invalidations,
cache resets, active blocks, and live native instruction bytes (excluding
allocator padding and metadata). JIT counters are cumulative across CPU reset,
while active block/code-byte counts describe the current cache.

This is an experimental implementation, with no guaranteed speedup over Cached.
See `doc/cpu-jit-design.md` for validation and measurement details.

### Experimental relaxed JIT (`jit-relaxed`)

`--cpu jit-relaxed` (YAML `cpu.microarchitecture: jit-relaxed`, same feature)
compiles **regions** instead of the batch functions above and runs them with
a looser contract, in supervisor **and user** mode:

- A region is the code reachable from a hot start inside one 4 KiB physical
  page: fall-through and the static targets of BEQ/BNE/JMP that stay in the
  page, and the return address after a JAL (the callee is not followed). It
  stops at JR/JALR, unsupported instructions and the page end, and holds at
  most 32 instructions. Branches between its basic blocks are native jumps;
  every basic-block leader is an entry point, so dispatch to any of them uses
  the same compiled code.
- A run of a region enters a basic block only if the block's cycles fit the
  run's cycle limit (the run budget and the idle device window, < 256
  cycles), so known timer deadlines and run-budget exits are unchanged. It
  also leaves before the next basic block after a memory-helper access (that
  access can let devices run). Instruction semantics, cycle costs (1/3/16) and
  CPUID are those of Cached. Unsupported instructions (SYSCALL, MFSR/MTSR,
  IRET, HALT, Short mode, …) and MMIO run in the interpreter between runs.
- IRQ inputs are sampled, and a pending enabled IRQ is accepted, only between
  runs (and at every interpreted instruction as in `cached-relaxed`). IRQC
  output only changes at a device flush or a helper access, and both end a
  run within one basic block. Because a run's device window ends at a
  basic-block boundary instead of an instruction, acceptance can differ from
  `cached-relaxed` by up to one basic block. Consecutive runs reuse the last
  IRQ sample and idle budget until a flush or a helper access.
- Entries are keyed by virtual PC and the physical address of that PC, and a
  region stays valid while the RAM generation of its page is unchanged. It
  does not depend on the Cached decode cache, so cold fetches inside native
  code have no bus side effects. A store that changes the region's own page
  ends the run after the store; other code on a changed page is rebuilt at its
  next dispatch.
- Fetch and data addresses in user mode are translated with the regions
  (Extension P) or a TLB hit (Extension V) without a table walk. A TLB miss, a
  page-crossing access, a denied access, or an access outside one
  timing-insensitive device ends the run before that instruction, which the
  interpreter then executes (walking the table or raising the precise fault).
- Loads and stores to plain RAM run inline through a 256-entry software TLB
  per mode (supervisor: physical; user: translated). A slot records a virtual
  page, its host RAM page and the access kinds the memory helper already
  performed there; it is only filled for whole plain-RAM pages whose
  permission is uniform (a TLB mapping, one region covering the page, or
  supervisor mode). A translated mode's table follows software invalidation, not TLB
  replacement: `TLBINV` drops that page (everything after more than 8 since
  the mode last ran natively); `TLBFLUSH` and writes to `PTBR`, `VCTL` or a
  region drop everything. A translation can therefore stay in use after the
  16-entry TLB evicted it (spec_CPU_vm section 8), so TLB contents may differ
  from `cached-relaxed`. An inline store that changes
  memory bumps the page's RAM generation and the Bus effectful-access counter
  as the Bus would. After a run that completed a memory access the Bus
  arbitration state is that of a plain CPU access. Misses use the memory
  helper.
- Dispatch goes through a 4096-entry cache per mode indexed by virtual PC. A
  slot holds the region function, the entry index and a pointer to its page's
  RAM generation, so a hit needs no translation or lookup and misses as soon
  as that page changes. It is invalidated together with the software TLB of
  its mode.

A start is compiled after 128 visits counted in a direct-mapped table whose
counts are halved every 2^19 CPU cycles, so only currently hot code is
compiled. Up to 8192 entry points/definitions are kept before the module is
reset. `jit` keeps its stricter per-instruction contract for comparison.

## 1.3 Host CPU execution policies

These policies govern CPU scheduling in the GUI host loop; they do not change
instruction semantics or per-instruction cycle costs. Select a policy with
`--cpu-execution strict|best-effort|cycle-independent`. The default is
`best-effort`. The Debug Controls window can change the policy while running.
`config.yaml` can set the startup values as `cpu.execution` and
`cpu.time_slice_ms`; the command-line flags override them. The headless
testbench ignores both and always runs the exact cycle budget.

- `strict` executes exactly the configured `Cycles / frame` budget. It preserves
  the existing cycle count but may block GUI input and rendering when CPU work
  exceeds the frame interval.
- `best-effort` executes up to that cycle budget or the wall-time slice,
  whichever comes first. The unexecuted cycle remainder is dropped, not carried
  into later frames; overload slows guest progress instead of accumulating GUI
  catch-up work.
- `cycle-independent` ignores `Cycles / frame` and executes until its wall-time
  slice expires. Its cycle count depends on host performance.

`--cpu-time-slice-ms` sets the time slice from 1 to 16 ms (default 8 ms); the
same value is editable in Debug Controls. Timed policies check the deadline
between batches of at most 256 CPU cycles, so one batch may cross the requested
time. This is a soft GUI-work limit, not a hard real-time guarantee. Strict mode
does not use the time slice. Performance reports cycle-budget utilization as
N/A in cycle-independent mode.

## 1.4 Spin-loop fast-forward

All CPU kinds skip whole iterations of a loop that spins on unchanging inputs,
such as polling DMAC/IDC status during a disk transfer. Results are identical to
executing the loop: registers, PC, cycle/instruction/stall/flush counters,
decode-cache statistics, device state and timing all match. A loop qualifies
when one complete iteration (from a loop head back to the same head) did all of
the following:

- returned to an identical CPU state (registers, PC/mode, IRQ latches; on the
  Pipeline also every pipeline latch);
- made no effectful bus access: no write except a store of the bytes plain
  memory (RAM/BIOS ROM) already holds (such as a compiler's stack spill of an
  unchanged value), no bus error, and only reads of plain memory or of
  registers whose read has no side effect (DMAC registers except REMAIN and
  ROWS_REMAIN of a busy channel, IDC registers except DATA);
- caused no decode-cache fill;
- ran entirely inside a *quiet window*: no DMA channel can request the bus
  (except one transfer handled as below), the IDC cannot reach a sector
  deadline or abort, no timer/RTC IRQ or expansion event is due, and no
  expansion card is installed.

Iterations are then skipped up to the end of the quiet window or of the `run`
budget, advancing devices by the same number of cycles.

A loop may also be skipped while exactly one DMA channel is busy, such as
`dmac_wait` polling STATUS during a memory copy, BitBlt (including colour key
and ROP) or IDC READ/WRITE. A busy memory channel requests the bus on every
cycle, and an IDC channel does so on every cycle while the IDC has a sector
staged for it, so the number of bus operations it is granted per iteration
depends only on the BMC state, not on the data. For an IDC transfer the
iteration must also leave the IDC's completed-sector count, staging readiness
and abort request as they were, and skipped operations stop before the one
that moves the staged sector's last byte (after which the IDC stops requesting
and may finish its command). The iteration must
additionally leave the BMC state (grant, wait history, round-robin position) and
the DMAC enable, BUSY and IRQ status as they were; when only the DMA state
differs, the comparison may span up to 4 iterations (an odd-cycle loop against
2-operation beats). The skipped iterations' DMA operations then run back to back
in the same order. They are limited to beats whose source and destination stay
in mapped Main RAM/VRAM/PCMRAM (or are the IDC DATA endpoint), and they stop before the transfer's final
operation (STATUS change and IRQ) and before any beat that would fail. Nothing
is skipped when the loop accessed (read, write or instruction fetch) a 4 KiB
page that those DMA writes may reach since the transfer started, or, on the
Pipeline, when they may reach Main RAM (its L1 snoops DMA writes by index).
Loop heads are backward
control transfers (on the Pipeline, backward taken-branch redirects); the
pending IRQ, host register/PC writes, host IRQ input changes and reset discard
the observation. Host input is asynchronous and is not part of the window.
Profiling (`--profile-cpu`) and single stepping execute every cycle.

A halted CPU (waiting for an IRQ) advances devices in bulk with the same
results as per-cycle ticks. Without busy DMA or an active IDC command it skips
to the next timer/expansion event. During an IDC command it skips to the IDC
deadline (access latency, next sector load or write commit) while no DMA
channel requests the bus, and while exactly one channel requests it runs one
bus operation per cycle back to back, bounded like the spin fast-forward
(memory windows, before the staged sector's last byte and the transfer's final
operation, before the next timer/expansion event). Each skipped strict tick
leaves the BMC request latch as `grant` would (cached-relaxed/JIT defer idle
ticks and leave it alone, as before).

## 1.5 Timing-insensitive devices

A bus device may declare `Device::is_timing_insensitive()` (constant per
device; plain memory implies it). It promises that the device is not an IRQ
source, never faults, that its values do not depend on the system clock or on
ticked devices (DMA, IDC, PeC timers, expansion cards), and that its accesses
do not change those devices, IRQ sources, or the CPU. RAM, BIOS ROM, VDP
(VRAM, registers, SGC), VPU, SGU (registers, PCM RAM), RNG and UART declare it;
DMAC, IDC, BMC, IRQC, PeC input/timer, CPU registers/vectors and expansion cards
do not. The Bus uses it to:

- skip relaxed-device flushes for those accesses (cached-relaxed/JIT);
- skip IRQ re-sampling after those accesses (all CPU kinds);
- perform 32-bit accesses with one bus arbitration when no DMA request is
  pending (all CPU kinds; the four byte beats still occur in order);
- let JIT batches perform those accesses natively.

All results are identical to treating every device as timing-sensitive.
Never declare it for a device whose reads or writes interact with time, DMA,
IRQs or CPU state.

The debug GUI `Reset` button resets the CPU to the loaded machine's original
boot entry and pauses execution. With a BIOS configured this is its ROM entry
(`0xFF000000` for raw BIOS, the declared entry for WAX BIOS); otherwise it is
the program entry. Loading another cartridge updates this reset target.
CPU counters and IRQ-controller state are cleared; guest RAM and bus time
are preserved.

## 2. Registers

- General-purpose registers: `R0`-`R31` (32 registers, 32-bit)
- `R0` is hardwired to zero (reads as `0`, writes ignored)
- Convention-only aliases:
  - `R28`: `SP`
  - `R29`: `FP`
  - `R30`: `GP`
  - `R31`: `LR`
- Program Counter: `PC` (32-bit byte address)

## 3. Instruction Encoding

All instructions are 4 bytes (32 bits), big-endian bit layout.

### 3.1 Standard formats

- Register mode:
  - `[op:6][rd:5][rs1:5][rs2:5][unused:11]`
- Immediate mode:
  - `[op:6][rd:5][rs1:5][imm16:16]`
- Memory mode:
  - `[op:6][rd:5][base:5][off16:16]`


Bit positions:

- `op`: bits `31..26`
- `rd`: bits `25..21`
- `rs1/base`: bits `20..16`
- `rs2`: bits `15..11` (register mode only)
- `imm16/off16`: bits `15..0` (immediate/memory modes)


### 3.2 Extended formats
- Extended formats are currently needed for:
  - Floating-point instructions (Extension F)
  - Other future extensions
- EXTR/EXTI/EXTM use the sub-opcode (`op2`), with `op` values in the range `0x39`-`0x3B`.
- EXTI and EXTM use a 10-bit signed immediate (`imm10`, -512 to 511) instead of the 16-bit immediate in standard formats.

- EXTR:
  - `[0x39][op2:6][rd:5][rs1:5][rs2:5][rs3:5]`
- EXTI:
  - `[0x3A][op2:6][rd:5][rs1:5][imm10:10]`
- EXTM:
  - `[0x3B][op2:6][rd:5][base:5][off10:10]`

## 4. ISA

### 4.1 Base ISA

- `0x00 (reg)`: `NOP`: No operation
- `0x01 (mem)`: `LD rd, [base + off16]`: Load 32-bit word from memory at `base + off16` into `rd`
- `0x02 (mem)`: `ST [base + off16], rd`: Store 32-bit word from `rd` into memory at `base + off16`
- `0x03 (reg)`: `ADD rd, rs1, rs2`: Add `rs1` and `rs2`, store result in `rd`
- `0x04 (imm)`: `ADDI rd, rs1, imm16`: Add `rs1` and sign-extended `imm16`, store result in `rd`
- `0x05 (reg)`: `SUB rd, rs1, rs2`: Subtract `rs2` from `rs1`, store result in `rd`
- `0x06 (reg)`: `SLT rd, rs1, rs2` (signed): Set `rd = 1` if `rs1 < rs2`, else `rd = 0`
- `0x07 (imm)`: `BEQ rs1, rs2, off16`: Branch to `PC + 4 + sign_extend(off16)` if `rs1 == rs2`
- `0x08 (imm)`: `BNE rs1, rs2, off16`: Branch to `PC + 4 + sign_extend(off16)` if `rs1 != rs2`
- `0x09 (imm)`: `JMP off16`: Jump to `PC + 4 + sign_extend(off16)`
- `0x0A (imm)`: `JAL off16`: Jump and link: `R31 <- PC + 4`, then `PC <- PC + 4 + sign_extend(off16)`
- `0x0B (reg)`: `JR rd`: Jump to address in `rd`: `PC <- R[rd]`
- `0x21 (reg)`: `JALR rd`: Jump and link register: `R31 <- PC + 4`, then `PC <- R[rd]`
- `0x26 (imm)`: `DIS imm16`: Extension D grouping hint; `NOP` without Extension D (`doc/spec_CPU_dispatch.md`)
- `0x39 (ext)`: reserved for `EXTR` encoding (Extension Register mode)
- `0x3A (ext)`: reserved for `EXTI` encoding (Extension Immediate mode)
- `0x3B (ext)`: reserved for `EXTM` encoding (Extension Memory mode)
- `0x3C (imm)`: `LDIL rd, imm16`: Load the low 16 bits into `rd`, preserving the upper 16 bits
- `0x3D (imm)`: `LDIH rd, imm16`: Load the high 16 bits into `rd`, preserving the lower 16 bits
- `0x3E (reg)`: `CPUID`: Write CPU ID/features to fixed registers:
  - `R1 <- CPU_ID`
  - `R2 <- CPU_FEATURES`
- `0x3F (reg)`: `HALT`: Stop instruction execution. Without Extension I the CPU stays stopped; Extension I defines the wake-up (§4.6). `HALT` with bit 0 of the word set is `WAIT` (§4.6)
`BEQ`/`BNE` note:

- In encoding, `rs2` is stored in the `rd` field for immediate mode.

`CPUID` note:
- `CPU_ID` is a fixed 32-bit value identifying the CPU model.
  - `CPU_ID = 0x53524332` ("SRC2" in ASCII)
- `CPU_FEATURES` is a fixed 32-bit bitmask indicating supported extensions:
  - Bit 0: Base ISA
  - Bit 1: Extension A (ALU)
  - Bit 2: Extension L (Load/Store)
  - Bit 3: Extension M (Multiplication/Division)
  - Bit 4: Extension S (Short Mode)
  - Bit 5: Extension I (Interrupts)
  - Bit 6: Extension F (single-precision floating point)
  - Bit 7: Extension p (pipelining; pipeline CPU only)
  - Bit 8: Extension P (privilege levels and system calls)
  - Bit 9: Extension V (virtual memory; see `doc/spec_CPU_vm.md`)
  - Bit 10: Extension C (L1 cache; pipeline CPU only; see `doc/spec_CPU_cache.md`)
  - Bit 11: Extension a (atomic instructions; §4.9)
  - Bit 12: Extension D (dispatch; `dispatch` CPU only; see `doc/spec_CPU_dispatch.md`)
- `CPUID` also writes `R3 <-` the maximum number of execution units of
  Extension D, or `0` without it. R1, R2 and R3 are all overwritten.

The current CPU implements Base and Extensions A, L, M, S, I, F, P, V and a. It reports
`CPU_FEATURES = 0x00000B7F` (pipeline, with Extensions p and C: `0x00000FFF`).

### 4.6 Extension I (Interrupts)

The CPU exposes one external interrupt input from the separate `IRQC` device:

- `irq_valid`: interrupt request level
- `irq_number[3:0]`: selected source number

The CPU input is level sensitive. While `irq_valid` is 1 and `STATUS.IE` is 1, the
CPU accepts the request after an instruction has completed, and it reads
`irq_number` at that moment. There is no latch in the CPU. A request that is not
acknowledged at its source is accepted again as soon as `IRET` sets `IE`, so a
handler acknowledges the IRQC source (IRQC §5) before it returns. On
acceptance:

```
EPC = PC                 # next instruction after the completed instruction
CAUSE = irq_number
IRQ_ENABLE = 0
PC = 0xFFFF0100 + irq_number * 4
```

`IRET` restores the instruction mode that was active at interrupt entry, sets
`PC = EPC`, and restores `IE` from `STATUS.PIE` (1 for every IRQ entry).
With Extension P, IRQ entry also saves the mode and switches to supervisor
mode; see `doc/spec_CPU_priv.md` §6 for the complete trap rule.
Nested interrupts are disabled in this revision. Source arbitration is not a
CPU function: the external `IRQC` selects the lowest-numbered enabled pending
IRQ and drives `irq_valid`/`irq_number`.

All sixteen IRQ slots reset to `HALT`: an IRQ that nobody handles stops the CPU
at its own slot instead of running on into the next one. `STATUS` resets with
`IE = 1`; IRQC resets with every source disabled, so no IRQ arrives until
software enables one.

`WAIT` (`0x3F`, bit 0 of the word set) closes the window between checking a
flag and `HALT`. It sleeps until `irq_valid` is 1, whatever `IE` is:

- `irq_valid` is already 1 when `WAIT` executes: it does nothing.
- `IE = 0`: the CPU continues at the next instruction and no handler runs.
- `IE = 1`: the request is accepted as an interrupt. `EPC` holds the instruction
  after `WAIT`.

Unlike `HALT` the word is not `0xFC000000`, so code that set the unused bits of
a `HALT` word by accident now sleeps differently.

`MFSR` and `MTSR` of `STATUS` (`0x00`), `EPC` (`0x01`) and `CAUSE` (`0x02`) are
part of Extension I, so a CPU without Extension P can enable and disable
interrupts and read the cause. Only those three registers exist without P; any
other number is an illegal instruction there.

A trap overwrites `EPC`, `CAUSE` and `PIE` without saving them. An exception
that a handler takes while it runs (`IE` is 0 there) destroys the interrupted
context, so a handler that can fault saves `EPC`, `CAUSE` and `STATUS` first.

IRQCのレジスタ、edge latch、pending ACK、source配線は[IRQC仕様](spec_IRQC.md)を参照してください。

### 4.2 Extension A (ALU)

- `0x0C (reg)`: `AND rd, rs1, rs2`: Bitwise AND of `rs1` and `rs2`, store result in `rd`
- `0x0D (reg)`: `OR rd, rs1, rs2`: Bitwise OR of `rs1` and `rs2`, store result in `rd`
- `0x0E (reg)`: `XOR rd, rs1, rs2`: Bitwise XOR of `rs1` and `rs2`, store result in `rd`
- `0x0F (reg)`: `SLL rd, rs1, rs2` (logical left): Shift `rs1` left by `rs2` bits, store result in `rd`
- `0x10 (reg)`: `SRL rd, rs1, rs2` (logical right): Shift `rs1` right by `rs2` bits, store result in `rd`
- `0x11 (reg)`: `SLA rd, rs1, rs2`: Implemented identically to `SLL` (logical left shift); the shift amount is the low 5 bits of `rs2`.
- `0x12 (reg)`: `SRA rd, rs1, rs2` (arithmetic right): Shift `rs1` right by `rs2` bits, preserving sign, store result in `rd`
- `0x17 (reg)`: `SLTU rd, rs1, rs2` (unsigned): Set `rd = 1` if `rs1 < rs2` (unsigned), else `rd = 0` (Note: Added in revision 1.1)

### 4.3 Extension L (Extended Load/Store)
- `0x13 (mem)`: `LDB rd, [base + off16]` (load byte): Load the least significant byte from memory at `base + off16` into `rd`, zero-extended.
- `0x14 (mem)`: `LDH rd, [base + off16]` (load halfword): Load the least significant halfword from memory at `base + off16` into `rd`, zero-extended.
- `0x15 (mem)`: `STB [base + off16], rd` (store byte): Store the least significant byte of `rd` into memory at `base + off16`.
- `0x16 (mem)`: `STH [base + off16], rd` (store halfword): Store the least significant halfword of `rd` into memory at `base + off16`.

### 4.4 Extension M (Multiplication and Division) (Note: Added in revision 1.1)
- `0x18 (reg)`: `MUL rd, rs1, rs2`: Multiply `rs1` and `rs2`, store lower 32 bits in `rd`
- `0x19 (reg)`: `DIV rd, rs1, rs2`: Divide `rs1` by `rs2`, store quotient in `rd`. If `rs2` is zero, store `0`; `INT_MIN / -1` returns `INT_MIN`.
- `0x1A (reg)`: `MOD rd, rs1, rs2`: Divide `rs1` by `rs2`, store remainder in `rd`. If `rs2` is zero, store `0`; `INT_MIN % -1` returns `0`.
- `0x1B (reg)`: `MULH rd, rs1, rs2`: Multiply `rs1` and `rs2`, store upper 32 bits in `rd`
- `0x1C (reg)`: `DIVU rd, rs1, rs2`: Divide `rs1` by `rs2` (unsigned), store quotient in `rd`. If `rs2` is zero, store `0` in `rd`.

### 4.5.1 Extension S (Short Mode Instructions Format) (Note: Added in revision 2.1)
Extension S provides a compact "Short Mode" 16-bit instruction encoding for common operations.
These instructions are mainly intended for compilers to generate smaller code size, especially for tight loops or frequently executed code.
All of the Short Mode instructions are prefixed with `S.` in the assembler syntax.
It will add 3 new opcodes to enter Short Mode:
- `0x1D (imm)` : `JMPS off16`: Jump and Enter Short Mode
- `0x1E (imm)` : `JALS off16`: Jump And Link and Enter Short Mode
- `0x1F (reg)` : `JRS rd`: Jump Register and Enter Short Mode 
- `0x22 (reg)` : `JALRS rd`: Jump And Link Register and Enter Short Mode
- `0x23`–`0x25`: `SYSCALL`, `MFSR`, `MTSR` belong to Extension P (§4.8).

### 4.5.2 Short Mode Instructions
It will add 1 read-only register to the CPU, `INSTR_MODE`, which indicates the current instruction mode:
- `INSTR_MODE = 0`: Normal Mode (32-bit instructions)
- `INSTR_MODE = 1`: Short Mode (16-bit instructions)
Short mode has two addressing modes and uses a 16-bit instruction format:
- Register mode: `[op:4][rd:4][rs1:4][rs2:4]`
- Immediate mode: `[op:4][rd:4][imm8:8]`
- Immediate 12-bit mode: `[op:4][imm12:12]`
- `op`: bits `15..12`
- `rd`: bits `11..8`
- `rs1`: bits `7..4`
- `rs2`: bits `3..0`
PC is automatically incremented by 2 after each Short Mode instruction, and the next instruction is fetched from the next 16-bit aligned address.
(`PC = PC + 2`)
Register 0-14 is mapped to `R0-R14`, and register 15 is mapped to `R31` (LR).

- Supported Short Mode instructions:
- `0x0 (reg)`: `S.MOV rd, rs1`: Move `rs1` to `rd`
- `0x1 (reg)`: `S.ADD rd, rs1, rs2`: Add `rs1` and `rs2`, store result in `rd`
- `0x2 (imm)`: `S.ADDI rd, imm8`: Add sign-extended `imm8` to `rd`
- `0x3 (reg)`: `S.LD rd, rs1`: Load 32-bit word from memory at address in `rs1` into `rd`
- `0x4 (reg)`: `S.ST rd, rs1`: Store 32-bit word from `rs1` into memory at address in `rd`
- `0x5 (imm)`: `S.BZ rd, off8`: Branch to `PC + 2 + sign_extend(off8)` if `rd == 0`
- `0x6 (imm)`: `S.BNZ rd, off8`: Branch to `PC + 2 + sign_extend(off8)` if `rd != 0`
- `0x7 (reg)`: `S.JR rd`: Jump to address in `rd`
- `0x8 (imm12)`: `S.JAL off12`: Jump and link: `R31 <- PC + 2`, then `PC <- PC + 2 + sign_extend(off12)`
- `0x9 (imm)`: `S.LDI rd, imm8`: Load unsigned `imm8` into `rd` (other bits of `rd` are cleared)
- `0xF (imm)`: `S.RET`: Return from Short Mode to Normal Mode (rd and imm8 fields are ignored). `PC <- PC + 2`, then `INSTR_MODE <- 0`.

## 4.6 Extension I (Interrupts)
Extension I adds support for external interrupts, additional read-only registers, and the `IRET` instruction to return from interrupt handlers. `IRET` is not part of the Base ISA.

- `0x20 (reg)`: `IRET`: Return from interrupt (`PC <- EPC`, `IE <- PIE`, restore mode)
- `0x24`, `0x25`: `MFSR`/`MTSR` of `STATUS`, `EPC`, `CAUSE` only (§4.6); Extension P defines the rest
- `HALT` wake-up: a halted CPU resumes when an enabled IRQ is accepted. `EPC` holds the instruction after the `HALT`, so `IRET` resumes there.
- `WAIT` (`HALT` with bit 0 set): wakes on any request, even with `IE = 0` (§4.6)

## 4.8 Extension P (Privilege Levels and System Calls)

Full definition: `doc/spec_CPU_priv.md`.

- `0x23 (imm)`: `SYSCALL imm16`: trap to the slot `0xFFFF000C`; `imm16[7:0]` is the
  call number (0–255), `imm16[15:8]` a context byte, both copied to CAUSE.
- `0x24 (imm)`: `MFSR rd, sr`: read system register `imm16` (supervisor only).
- `0x25 (imm)`: `MTSR sr, rs1`: write system register `imm16` (supervisor only).
- `HALT`, `IRET`, `MFSR` and `MTSR` are privileged in user mode.

## 4.7 Extension F (Single-precision floating point)

Extension F adds IEEE 754 binary32 arithmetic. It has no floating-point register
file and no control or status register: every operand is a general-purpose
register (like RISC-V Zfinx), so `LD`, `ST` and the integer instructions move
and inspect values, and nothing extra has to be saved on a context switch. `R0`
reads as `+0.0` and ignores writes. The instructions are not privileged. There
is no Short Mode form.

All CPU kinds implement F and report CPUID `CPU_FEATURES` bit 6.

### Encoding

F uses the EXTR format (§3.2) with opcode `0x39`:

`[0x39:6][op2:6][rd:5][rs1:5][rs2:5][rs3:5]`

An undefined `op2`, or a nonzero register field that the instruction does not
use, is an illegal instruction.

### Instructions

| op2 | Instruction | Value written to `rd` | Cycles |
| --- | --- | --- | --- |
| `0x00` | `FADD rd, rs1, rs2` | `rs1 + rs2` | 3 |
| `0x01` | `FSUB rd, rs1, rs2` | `rs1 - rs2` | 3 |
| `0x02` | `FMUL rd, rs1, rs2` | `rs1 * rs2` | 3 |
| `0x03` | `FDIV rd, rs1, rs2` | `rs1 / rs2` | 16 |
| `0x04` | `FABS rd, rs1` | `rs1` with the sign bit cleared | 1 |
| `0x05` | `FNEG rd, rs1` | `rs1` with the sign bit inverted | 1 |
| `0x06` | `FSQRT rd, rs1` | square root of `rs1` | 16 |
| `0x07` | `FFTS rd, rs1` | `rs1` converted to a signed integer | 3 |
| `0x08` | `FSTF rd, rs1` | signed integer `rs1` converted to binary32 | 3 |
| `0x09` | `FFTU rd, rs1` | `rs1` converted to an unsigned integer | 3 |
| `0x0A` | `FUTF rd, rs1` | unsigned integer `rs1` converted to binary32 | 3 |
| `0x0B` | `FEQ rd, rs1, rs2` | `1` if `rs1 == rs2`, else `0` | 1 |
| `0x0C` | `FLT rd, rs1, rs2` | `1` if `rs1 < rs2`, else `0` | 1 |
| `0x0D` | `FLE rd, rs1, rs2` | `1` if `rs1 <= rs2`, else `0` | 1 |
| `0x0E` | `FMAD rd, rs1, rs2, rs3` | `rs1 * rs2 + rs3`, rounded once | 3 |
| `0x0F` | `FMAX rd, rs1, rs2` | larger of `rs1` and `rs2` | 1 |
| `0x10` | `FMIN rd, rs1, rs2` | smaller of `rs1` and `rs2` | 1 |

The cycle column is the issue-to-commit time on the Cached, JIT and Pipeline
CPUs (the same classes as `MUL` and `DIV`). The Scalar CPU adds its usual
fetch, decode and writeback phases. The JIT does not translate F instructions;
they run in the Cached interpreter between native blocks.

### Common rules

- Arithmetic and integer-to-float results are rounded to nearest, ties to even.
  There are no rounding modes or exception flags, and no operation traps.
- Subnormal inputs and results are supported (no flush-to-zero).
- A NaN produced by `FADD`, `FSUB`, `FMUL`, `FDIV`, `FSQRT`, `FMAD`, `FMAX` or
  `FMIN` is the canonical NaN `0x7FC00000`. `FABS` and `FNEG` change only the
  sign bit, including for NaN.
- `FEQ`, `FLT` and `FLE` return `0` if either operand is NaN. `-0.0` equals
  `+0.0`.
- `FMAX` and `FMIN` return the other operand if exactly one operand is NaN, and
  the canonical NaN if both are. `-0.0` is smaller than `+0.0`.
- `FFTS` and `FFTU` round toward zero and saturate to the range of the result
  type (`INT32_MIN`..`INT32_MAX`, `0`..`UINT32_MAX`). A NaN input gives
  `INT32_MAX` or `UINT32_MAX`.

## 4.9 Extension a (Atomic Instructions)
Extension a adds atomic read-modify-write instructions for shared memory access. These instructions are useful for implementing synchronization primitives in multi-threaded or multi-core environments.

All CPU kinds implement `a`. The operations are in `src/cpu_atomic.rs`.
`tools/llvm-src32` generates them from LLVM atomics, for C, C++ and Rust guests;
`tools/chibicc` does not yet.

Like Extension F, it uses general-purpose registers only and adds no system
register, so nothing extra has to be saved on a context switch. The instructions
are not privileged and have no Short Mode form. Lowercase `a` is unrelated to
Extension A (ALU). Multithreading, multicore and SMP belong to Extension `s`;
this section defines only what they need from atomic instructions.

A CPU that implements `a` sets CPUID `CPU_FEATURES` bit 11 (`0x800`). On a CPU
without it these encodings are illegal instructions.

### Encoding

The instructions use the EXTR format (§3.2) with opcode `0x39`:

`[0x39:6][op2:6][rd:5][rs1:5][rs2:5][rs3:5]`

`op2` values `0x20`-`0x2F` are assigned to this extension. An undefined `op2`, or
a nonzero register field that the instruction does not use, is an illegal
instruction.

### Instructions

`M[a]` is the 32-bit big-endian word at address `a`.

| op2 | Instruction | Operation |
| --- | --- | --- |
| `0x20` | `CAS rd, [rs1], rs2, rs3` | `t = M[rs1]`; if `t == rs2` then `M[rs1] = rs3`; `rd = t` |
| `0x21` | `ASWAP rd, [rs1], rs2` | `t = M[rs1]`; `M[rs1] = rs2`; `rd = t` |
| `0x22` | `AADD rd, [rs1], rs2` | `t = M[rs1]`; `M[rs1] = t + rs2` (wraps); `rd = t` |
| `0x23`-`0x25` | - | Reserved for `AAND`, `AOR`, `AXOR` |
| `0x2F` | `FENCE` | Memory barrier; all register fields are 0 |

- The address is the value of `rs1`. There is no offset field.
- All source registers are read before `rd` is written, so `rd` may be the same
  register as any source.
- With `rd = R0` the memory operation still happens and the old value is
  discarded.
- `CAS` succeeded if and only if `rd` equals the expected value in `rs2`. To test
  this, use a different register for `rd` and `rs2`. `CAS` never fails spuriously.
- A `CAS` whose comparison fails does not write memory.
- `CAS` compares values only. It does not detect a word that changed and changed
  back (the ABA problem); software that needs this must add a version counter.

There are no 8-bit, 16-bit or 64-bit forms. Byte and halfword operations use a
`CAS` loop on the aligned word that contains them. Memory is big-endian: the byte
at word offset `n` is at bits `31-8n..24-8n`, and the halfword at offset `n`
(0 or 2) is at bits `31-8n..16-8n`.

### Atomicity

- The read and the write of one `CAS` or `A*` are indivisible with respect to
  every other instruction that accesses any byte of the word, including plain
  loads and stores and instructions of other hardware threads or cores.
- An IRQ is accepted only between instructions (§4.6), so a handler or a thread
  switch never observes or interrupts a half-finished operation.
- A 4-byte-aligned `LD` or `ST` to Main RAM is also indivisible with respect to
  other instructions. Atomic loads and stores therefore need no instruction of
  their own. An unaligned access has no such guarantee.
- **DMA is excluded.** A DMA beat may access the word between the read and the
  write. Software must not use atomic instructions on memory that an active DMA
  transfer writes.

### Address requirements and exceptions

An atomic access must be 4-byte aligned (unlike `LD`/`ST`) and must target Main
RAM. The following checks apply in this order, and the first failure is raised:

| Check | CAUSE | Vector slot |
| --- | --- | --- |
| `rs1` is not a multiple of 4 | `0x8007_0000` (misaligned atomic) | `0xFFFF0008` |
| U mode: the word is not both readable and writable | `0x8005_000k` or `0x8006_000k` | `0xFFFF0008` |
| The physical address is not in implemented Main RAM | `0x8002_0000` (bus error) | `0xFFFF0008` |

- `EPC` is the address of the faulting instruction. These exceptions are precise
  (`doc/spec_CPU_priv.md` §6.1): neither memory nor `rd` changes, and the
  instruction can be restarted after the handler has fixed the cause.
- The misaligned exception occurs in both S and U mode. No register holds the
  address; a handler decodes `rs1` from the instruction at `EPC`.
- Both read and write permission are always required, even for a `CAS` whose
  comparison would fail.
- `k` names one access. Write is checked first: a missing translation or a denied
  write reports a write (bit 1). Only when the write is allowed and the read is
  denied does it report a read (bit 0). An atomic access to a read-only
  copy-on-write page therefore gives the same `0x8006_000A` as `ST`. `VFAULT`
  receives `rs1` on a page fault.
- MMIO, VRAM, PCM RAM and the boot ROM are not valid targets. The bus error is
  raised before the bus is accessed, so a device sees no side effect.
- `FENCE` accesses no memory and raises none of these exceptions.

### Memory ordering

- `CAS` (also when the comparison fails) and `A*` are sequentially consistent:
  each acts as if a `FENCE` came immediately before and after it.
- `FENCE` orders every load and store, including MMIO, that precedes it in program
  order before every load and store that follows it, as observed by other
  hardware threads, cores and bus masters. Earlier stores have left any write
  buffer before a later access starts.
- Without `FENCE` or an atomic instruction, software must not assume that another
  hardware thread or core observes accesses to different addresses in program
  order. A single instruction stream always observes its own accesses in order.
- `FENCE` does not wait for a DMA transfer to finish; check the DMAC status for
  that. It is not needed after writing code: stores already keep instruction
  fetch coherent (`doc/spec_CPU_cache.md` §3).

The current CPUs execute memory accesses in order on a single core, so `FENCE` has
no visible effect on them beyond its execution time. Portable code must still use
it where the rules above require it.

Suggested mapping for the C11/C++11 and Rust memory orders:

| Operation | Sequence |
| --- | --- |
| Load, relaxed | `LD` |
| Load, acquire | `LD`; `FENCE` |
| Load, seq_cst | `FENCE`; `LD`; `FENCE` |
| Store, relaxed | `ST` |
| Store, release | `FENCE`; `ST` |
| Store, seq_cst | `FENCE`; `ST`; `FENCE` |
| Compare-exchange, any order | `CAS` |
| Exchange, any order | `ASWAP` |
| Fetch-add, any order | `AADD` |
| Fetch-sub, any order | Negate the operand, then `AADD` |
| Other read-modify-write, any order | `CAS` loop |
| Thread fence, acquire or stronger | `FENCE` |

### Implementation notes

- A successful write behaves like `ST`: it updates or invalidates the L1 caches
  and the emulator's decoded-instruction caches in the same way.
- With Extension C the read may hit the data cache while there is one core,
  because the cache is coherent with memory. Extension `s` must define coherence
  between cores before relying on this.
- On the pipeline, the access occupies `MEM` for both the read and the write, and
  the read and the write commit together. `rd` is available as late as a
  load result, so the load-use stall applies. `CAS` reads three registers, as
  `FMAD` does. An IRQ is held back while an instruction that has finished `MEM`
  has not committed, so it never runs twice.
- Cycles from issue to commit on the Cached and JIT CPUs: 2 for `CAS` and `A*`,
  1 for `FENCE`. The Scalar CPU adds its usual fetch, decode and writeback phases.
  The pipeline spends one extra `MEM` cycle on `CAS` and `A*`, plus the data
  cache stalls of the read and, if memory is written, of the write.
- The JIT does not translate these instructions; they run in the Cached
  interpreter between native blocks.

### Examples

Atomic OR (`R1` = address, `R2` = mask; returns the old value in `R3`):

```
    LD R4, [R1 + 0]       ; first guess of the old value
retry:
    OR R5, R4, R2
    CAS R3, [R1], R4, R5
    BEQ R3, R4, done      ; the word still held the guess
    ADD R4, R3, R0        ; retry with the value that was read
    JMP retry
done:
```

Try to take a lock (`R1` = address, 0 = free, 1 = held):

```
    ADDI R2, R0, 1
    ASWAP R3, [R1], R2
    BNE R3, R0, busy      ; it was already held
    ; critical section
    FENCE
    ST [R1 + 0], R0       ; release
```

On a single core a thread must not spin on `busy`: the holder cannot run until the
spinning thread is switched out, and never runs if the spinning thread has a higher
priority. Yield or block in the kernel instead.

## 5. Execution Semantics in Normal Mode

Instruction size is always 4 bytes in Normal Mode.

Default next PC:

- `next_pc = PC + 4`

Branch and jump targets:

- `target = next_pc + sign_extend(off16)`

Rules:

- `JAL`: `R31 <- next_pc`, then `PC <- target`
- `JR`: `PC <- R[rd]`
- `BEQ`: branch if `R[rs1] == R[rs2]`
- `BNE`: branch if `R[rs1] != R[rs2]`
- `SLT`: signed compare
- `LD`/`ST`: 32-bit big-endian accesses
- `CPUID`: writes ID/features to fixed registers
  - `R1 <- CPU_ID`
  - `R2 <- CPU_FEATURES`
- `HALT`: stop instruction execution (wake-up by IRQ is defined by Extension I)

## 6. Memory Model (Current Emulator)

- Address space: 32-bit
- Implemented RAM: configured from 16 to 256 MiB; default 16 MiB.
- CPU reads and writes to unmapped addresses raise the Bus Error exception.
- Bus Error entry records the faulting instruction address in EPC, sets CAUSE
  to `0x8002_0000`, masks interrupts, and executes the instruction in the slot
  at `0xFFFF0008`. The slot's reset content is `HALT`, so without a handler the
  CPU stops there instead of panicking the host process.
- An instruction fetch that fails raises its exception only when that
  instruction would execute. A pipelined CPU must discard the bus error of a
  prefetch that a branch skips, such as the unmapped word after the last slot.
- Every exception (illegal instruction, bus error, SYSCALL, privileged
  instruction, protection fault) follows the trap rule in
  `doc/spec_CPU_priv.md` §5–6.
Endianness:

- Byte-addressable memory
- Multi-byte values use big-endian byte order; accesses may be unaligned.
### 6.1 CPU-reserved MMIO

CPU vectors and state use byte-addressed MMIO. Multi-byte values use big-endian
byte order; accesses may be byte, halfword, or word sized and may be unaligned.

- `0xFFFF0000..0xFFFF000F`: writable exception vector instruction slots:
  illegal/privileged instruction `0x04`, bus error/protection fault `0x08`,
  SYSCALL `0x0C`. Exception entry sets PC to the slot and executes the
  instruction stored there. Reset content: `HALT` (`0xFC000000`). The word at
  `0x00` is reserved for reset; the CPU does not use it.
- `0xFFFF0100..0xFFFF013F`: sixteen writable IRQ vector instruction slots.
  IRQ entry sets PC to `0xFFFF0100 + CAUSE * 4` and executes the instruction
  stored in that slot. Reset content: `HALT`.
- `0xFFFF0040..0xFFFF004F`: IRQC pending and enable registers. The gaps between
  vector windows are left available for MMIO devices.
- `0xFFFF0200..0xFFFF0293`: CPU state. `R0..R31` occupy offsets
  `0x200..0x27C`, four bytes each; PC/EPC/CAUSE/STATUS/INSTR_MODE occupy
  offsets `0x280/0x284/0x288/0x28C/0x290` respectively.

`R0` reads as zero and ignores writes. `STATUS` bit 0 is IRQ enable; bits 1–4
are Extension P `PIE`, `U`, `PU`, `PSM`. The register view shows the R28–R30
bank of the current mode. Guest code changes STATUS/EPC/CAUSE with `MTSR`.
User mode cannot access `0xFFFF0000..0xFFFFFFFF` at all.
`0xFFFF0300..0xFFFF033F`: Extension C cache registers (`doc/spec_CPU_cache.md`).
`INSTR_MODE` bit 0 is 0 for Normal mode and 1 for Short mode; writes retain
only bit 0. CPU-owned state is published at instruction commit, so a CPU store
to CPU state registers is overwritten by that commit; stores to vector words
persist.


## 7. Assembler Specification (`asm.py`)

### 7.1 Supported syntax

- Labels:
  - `start:`
- Instructions:
  - `ADD R1, R2, R3`
  - `ADDI R1, R2, -4`
  - `LD R1, [R2 + 16]`
  - `ST R3, [R4 - 8]`
  - `BEQ R1, R2, loop`
  - `JAL func`
  - `LDIH R5, 0x1234`
  - `LDIL R5, 0x5678`
- Where a label is accepted as a value (`.DWORD`, `LDIH`, `LDIL`), `label+N` and `label-N` name the address `N` bytes from it.
- `LDIH`/`LDIL` accept a label as the immediate: `LDIH` loads its upper 16 bits and `LDIL` loads its lower 16 bits. Use both to construct a 32-bit absolute address.
- Directives:
  - `.ORG <address>`
  - `.BYTE <value>`
  - `.WORD <value>` (16-bit)
  - `.DWORD <value>` (32-bit)
  - `.DB <v1>, <v2>, ...` (numbers or quoted strings)
  - `.STRING "text"`
  - `.ZERO <n>`: `n` zero bytes.
  - `.PERM <rwx>`: bytes emitted after it start a new block with these R/W/X permissions (letters from `rwx`, e.g. `rx`). Only a `.PROTECTED` image uses the masks.
  - `.PROTECTED <stack_top>, <stack_size>`: once per source; makes the `.wax` output a PROTECTED image with this user stack. Every emitted byte must then follow a `.PERM`. A raw (non-`.wax`) output with `.PROTECTED` is an error.

### 7.2 Number literals

- Decimal: `42`
- Hex: `0x2A`
- Binary: `0b101010`
- Optional sign for decimal/hex/binary where meaningful.

### 7.3 Branch offsets

For label operands or absolute numeric targets of `BEQ`, `BNE`, `JMP`, `JAL`, `JMPS`, `JALS`, `S.JAL`:

- `offset = label_address - (current_pc + instruction_size)`, where
  `instruction_size` is 4 for Normal mode and 2 for `S.JAL`.

Numeric targets are treated as absolute byte addresses, so `JMP 0x100` and `JMP target` assemble to the same encoding when `target` is located at address `0x100`.

If a numeric operand is prefixed with `R!`, the assembler treats it as an explicit relative offset instead of an absolute address.

- `JMP R!0` means jump to the next instruction.
- `JMPS R!0` means enter Short Mode at the next instruction.

## 8. Build and Run

Rust CPU demo:

```bash
cargo run
```

Python assembler:

```bash
python asm.py input.s -o output.bin
```

## 9. Status

Implemented in this repository:

- Core CPU fetch/decode/execute loop
- Base ISA + Extensions A, L, M, S, I, F, P and V
- 16 MiB RAM-backed bus
- CPU-reserved vector and state MMIO
- Two-pass assembler with labels/directives
- ROM loader/boot flow
- Integration tests with assembled programs

Planning extensions:
V: Virtual Memory, MMU, TLB (implemented, see doc/spec_CPU_vm.md)
C: L1 Cache (implemented in the pipeline CPU, see doc/spec_CPU_cache.md)
P: Protection/Privilege Levels (implemented, see doc/spec_CPU_priv.md)
p: Pipelining (implemented as Extension p, see doc/spec_CPU_p.md)
v: Vector instructions, SIMD
F: Floating-point instructions, FPU (implemented, see §4.7)
a: Atomic instructions, memory barriers (implemented, see §4.9)
s: Multithreading, multicore, SMP
