//! Native blocks with a conservative per-cycle path and a bus-free idle path.
//! Generated code only accesses the explicit [u32; 32] register array.
use super::*;
use cranelift_codegen::ir::{
    AbiParam, Block, InstBuilder, JumpTableData, MemFlags, Value, condcodes::IntCC, types,
};
use cranelift_codegen::settings::{self, Configurable};
use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext, Variable};
use cranelift_jit::{JITBuilder, JITModule};
use cranelift_module::{Linkage, Module};
use std::any::Any;
use std::cell::Cell;
use std::collections::{BTreeMap, HashMap};
use std::hash::{BuildHasherDefault, Hasher};
use std::panic::{AssertUnwindSafe, catch_unwind, resume_unwind};
use std::rc::Rc;

const MAX_BLOCKS: usize = 1024;
/// Dispatch visits before a block's batch tier is compiled. Compiling briefly
/// warm startup code cost more than it saved on real guests.
const HOT_THRESHOLD: u32 = 128;
/// Hot-block dispatches that could not batch (DMA, budget or window edges)
/// before the conservative per-cycle tier is compiled. That tier barely beats
/// the interpreter but cost most of the compile time when built eagerly.
const STRICT_THRESHOLD: u32 = 32;

type NativeBlock = unsafe extern "C" fn(*mut Runtime, u64);
type NativeBatch = unsafe extern "C" fn(*mut u32, u32, *mut BatchContext) -> u32;

const BATCH_CONTINUE: u32 = 0;
const BATCH_STOP_AFTER: u32 = 1;
const BATCH_STOP_BEFORE: u32 = 2;

#[derive(Clone, Copy)]
struct NativeFunctions {
    strict: Option<NativeBlock>,
    batch: Option<NativeBatch>,
}

#[derive(Clone, Copy)]
struct BlockInstruction {
    pc: u32,
    instruction: Instruction,
}

/// Dispatch keys are guest PCs; SipHash dominated block dispatch.
#[derive(Default)]
struct PcHasher(u64);

impl Hasher for PcHasher {
    fn write(&mut self, bytes: &[u8]) {
        for &byte in bytes {
            self.0 = (self.0.rotate_left(8) ^ u64::from(byte)).wrapping_mul(0x9E37_79B9_7F4A_7C15);
        }
    }

    fn write_u32(&mut self, value: u32) {
        self.0 = u64::from(value).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    }

    fn write_u64(&mut self, value: u64) {
        self.0 = (value ^ (value >> 29)).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    }

    fn finish(&self) -> u64 {
        // Fold the well-mixed high half into the bucket-selecting low bits.
        self.0 ^ (self.0 >> 32)
    }
}

type PcMap<V> = HashMap<u32, V, BuildHasherDefault<PcHasher>>;

/// Proof that every instruction of a block was a valid Cached hit: no cache
/// slot was written since, and every generation unit it covers is unchanged.
#[derive(Clone, Copy)]
struct BatchStamp {
    fills: u64,
    units: [(u64, u32); MAX_STAMP_UNITS],
    unit_count: usize,
}

const MAX_STAMP_UNITS: usize = 2;

type Lookup = (
    NativeFunctions,
    *const BlockInstruction,
    usize,
    *const Cell<Option<BatchStamp>>,
);

struct Entry {
    instructions: Box<[BlockInstruction]>,
    // Boxed so the pointer handed out by lookup stays put if the map grows.
    stamp: Box<Cell<Option<BatchStamp>>>,
    visits: u32,
    strict_requests: u32,
    function: Option<NativeFunctions>,
    failed: bool,
    invalid: bool,
}

/// A `jit-relaxed` region: the code reachable from a hot start inside one
/// 4 KiB physical page (see `discover_region`), compiled as one function
/// whose basic-block leaders are all entry points. Valid while that page's
/// generation is unchanged.
struct Region {
    /// Region instructions in address order; the memory helper indexes them.
    instructions: Box<[BlockInstruction]>,
    /// `None` for a region too short to compile or one that failed.
    batch: Option<NativeBatch>,
}

/// One entry point of a relaxed region: leader `entry` of `region`. Created
/// for every leader when the region is compiled, so re-entering a loop at
/// any block (after a device flush, say) needs no compilation. Until a start
/// is hot its visits are counted in `JitEngine::heat` instead.
struct RelaxedEntry {
    region: Rc<Region>,
    entry: u32,
    generation: u64,
}

/// Upper bound on instructions in one relaxed region.
const REGION_MAX_INSTRUCTIONS: usize = 32;

/// Relaxed blocks are keyed by (virtual PC, physical PC): the code bytes come
/// from the physical page and the emitted PCs are virtual.
type BlockMap<V> = HashMap<u64, V, BuildHasherDefault<PcHasher>>;

const RELAXED_PAGE: u32 = 4096;
/// Relaxed blocks and module definitions kept before the module is rebuilt.
/// Foundation has many distinct hot starts (one per process mapping and per
/// interpreter-handled instruction); 1024 forced repeated recompilation.
const MAX_RELAXED_BLOCKS: usize = 8192;
/// One slot of the relaxed JIT's software TLB: virtual page `tag` maps to
/// host memory `host` of physical RAM page `physical`, whose instruction
/// generation is at `generation`. `flags` holds the access kinds already
/// proven allowed (and in plain RAM) by the memory helper. Generated code reads
/// it at fixed offsets (see `emit_fast_memory`); keep `#[repr(C)]`.
#[repr(C)]
#[derive(Clone, Copy)]
struct FastPage {
    tag: u32,
    flags: u32,
    host: *mut u8,
    generation: *mut u64,
    physical: u32,
    _pad: u32,
}

const _: () = assert!(std::mem::size_of::<FastPage>() == 32);
const FAST_SLOTS: usize = 256;
const FAST_READ: u32 = 1;
const FAST_WRITE: u32 = 2;
const FAST_EMPTY: FastPage = FastPage {
    tag: u32::MAX,
    flags: 0,
    host: std::ptr::null_mut(),
    generation: std::ptr::null_mut(),
    physical: 0,
    _pad: 0,
};

/// Direct-mapped cache in front of relaxed dispatch, one table per mode,
/// indexed by virtual PC. A hit needs no translation, map probe or Bus
/// lookup: the slot holds the block and a pointer to its RAM page generation.
/// A slot never outlives its entry: entries are removed only when that
/// generation changed (so the slot misses too) or on reset (which clears the
/// slots). The user table is cleared with the user software TLB.
#[derive(Clone, Copy)]
struct DispatchSlot {
    pc: u32,
    /// Entry-point index passed to the region function.
    entry: u32,
    function: Option<NativeBatch>,
    instructions: *const BlockInstruction,
    generation_pointer: *const u64,
    generation: u64,
    page: u32,
}

const DISPATCH_SLOTS: usize = 4096;
const DISPATCH_EMPTY: DispatchSlot = DispatchSlot {
    pc: u32::MAX,
    entry: 0,
    function: None,
    instructions: std::ptr::null(),
    generation_pointer: std::ptr::null(),
    generation: 0,
    page: 0,
};

/// Direct-mapped front table for relaxed dispatch: per slot the last block
/// start seen there and either its visit count or `HEAT_ENTRY` when it has an
/// entry. Cold interpreter boundaries cost one slot access, not a map probe.
const HEAT_SLOTS: usize = 16384;
const HEAT_ENTRY: u32 = u32::MAX;
/// CPU cycles between halvings of every visit count, so only code that is
/// hot now (not code run 128 times over a whole session) is compiled.
/// Counted in cycles, not lookups: dispatch-cache hits skip the lookup.
const HEAT_DECAY_CYCLES: u128 = 1 << 19;

pub(super) struct JitEngine {
    module: Option<JITModule>,
    entries: PcMap<Entry>,
    relaxed: bool,
    relaxed_entries: BlockMap<RelaxedEntry>,
    heat: Box<[(u64, u32)]>,
    heat_decayed_at: u128,
    /// Software TLBs for supervisor and user mode. A translated one follows
    /// `SystemState::invalidated_since` (see `forget_translations`).
    fast: [Box<[FastPage]>; 2],
    /// Translation epoch the S-mode and U-mode tables were filled at;
    /// `UNTRANSLATED_EPOCH` for untranslated S mode, which never goes stale.
    fast_epoch: [u64; 2],
    dispatch: [Box<[DispatchSlot]>; 2],
    definitions: usize,
    max_instructions: usize,
    /// Visits before the batch tier compiles (default HOT_THRESHOLD).
    hot_threshold: u32,
    /// Declined batch dispatches before the strict tier compiles (default
    /// STRICT_THRESHOLD); 0 compiles it together with the batch tier.
    strict_threshold: u32,
    stats: JitStats,
}

impl JitEngine {
    pub(super) fn new(max_instructions: usize, relaxed: bool) -> Self {
        let module = match Self::create_module() {
            Ok(module) => Some(module),
            Err(error) => {
                tracing::warn!("CPU JIT unavailable; using Cached execution: {error}");
                None
            }
        };
        Self {
            stats: JitStats {
                compile_failures: u64::from(module.is_none()),
                ..JitStats::default()
            },
            module,
            entries: PcMap::default(),
            relaxed,
            relaxed_entries: BlockMap::default(),
            heat_decayed_at: 0,
            fast: [
                vec![FAST_EMPTY; FAST_SLOTS].into_boxed_slice(),
                vec![FAST_EMPTY; FAST_SLOTS].into_boxed_slice(),
            ],
            fast_epoch: [UNTRANSLATED_EPOCH; 2],
            dispatch: [
                vec![DISPATCH_EMPTY; DISPATCH_SLOTS].into_boxed_slice(),
                vec![DISPATCH_EMPTY; DISPATCH_SLOTS].into_boxed_slice(),
            ],
            heat: vec![(u64::MAX, 0); if relaxed { HEAT_SLOTS } else { 0 }].into_boxed_slice(),
            definitions: 0,
            hot_threshold: HOT_THRESHOLD,
            strict_threshold: STRICT_THRESHOLD,
            max_instructions: max_instructions
                .clamp(2, crate::cpu_select::MAX_JIT_BLOCK_SIZE as usize),
        }
    }

    fn create_module() -> Result<JITModule, String> {
        // The IR verifier dominated compile time; keep it for debug builds.
        let verifier = if cfg!(debug_assertions) {
            "true"
        } else {
            "false"
        };
        let mut flags = settings::builder();
        flags
            .set("enable_verifier", verifier)
            .map_err(|e| e.to_string())?;
        // Cranelift 0.117's PIC JIT allocates GOT and PLT separately, then
        // unwraps their distance as i32. Windows can place them >2 GiB apart.
        // Non-PIC code uses full-width helper addresses and needs no GOT/PLT.
        // with_flags forces is_pic=true even if passed false: use with_isa.
        flags.set("is_pic", "false").map_err(|e| e.to_string())?;
        flags
            .set("use_colocated_libcalls", "false")
            .map_err(|e| e.to_string())?;
        let isa = cranelift_native::builder()
            .map_err(|e| e.to_string())?
            .finish(settings::Flags::new(flags))
            .map_err(|e| e.to_string())?;
        let mut builder = JITBuilder::with_isa(isa, cranelift_module::default_libcall_names());
        builder.symbol("src32_prepare", prepare as *const u8);
        builder.symbol("src32_finish", finish as *const u8);
        builder.symbol("src32_batch_memory", batch_memory as *const u8);
        Ok(JITModule::new(builder))
    }

    // Called only outside generated code. No function pointer escapes the CPU.
    pub(super) fn relaxed(&self) -> bool {
        self.relaxed
    }

    /// Drop what a mode's software TLB and dispatch table know about `pages`
    /// (virtual page numbers), or everything for `None`. TLB replacement is
    /// not an invalidation, so both may outlive the architectural TLB entry.
    fn forget_translations(&mut self, mode: usize, pages: Option<impl Iterator<Item = u32>>) {
        let Some(pages) = pages else {
            self.fast[mode].fill(FAST_EMPTY);
            self.dispatch[mode].fill(DISPATCH_EMPTY);
            return;
        };
        for page in pages {
            let fast = &mut self.fast[mode][page as usize % FAST_SLOTS];
            if fast.tag == page {
                *fast = FAST_EMPTY;
            }
            // The slots are indexed by instruction address, so the ones a
            // page can use are contiguous.
            let words = (RELAXED_PAGE / 4) as usize;
            let first = (page as usize % (DISPATCH_SLOTS / words)) * words;
            for slot in &mut self.dispatch[mode][first..first + words] {
                if slot.pc >> 12 == page {
                    *slot = DISPATCH_EMPTY;
                }
            }
        }
    }

    pub(super) fn reset(&mut self) {
        self.fast_epoch = [UNTRANSLATED_EPOCH; 2];
        self.entries.clear();
        self.relaxed_entries.clear();
        self.heat.fill((u64::MAX, 0));
        for table in &mut self.fast {
            table.fill(FAST_EMPTY);
        }
        for table in &mut self.dispatch {
            table.fill(DISPATCH_EMPTY);
        }
        if let Some(module) = self.module.take() {
            // SAFETY: all native calls have returned, and dispatch was cleared.
            unsafe { module.free_memory() };
        }
        self.module = match Self::create_module() {
            Ok(module) => Some(module),
            Err(error) => {
                tracing::warn!("CPU JIT cache recreation failed; using Cached: {error}");
                None
            }
        };
        self.definitions = 0;
        self.stats.native_code_bytes = 0;
        self.stats.cache_resets += 1;
        if self.module.is_none() {
            self.stats.compile_failures += 1;
        }
    }

    pub(super) fn stats(&self) -> JitStats {
        JitStats {
            cached_blocks: self
                .entries
                .values()
                .filter(|e| e.function.is_some() && !e.invalid)
                .count()
                + self
                    .relaxed_entries
                    .values()
                    .filter(|e| e.region.batch.is_some())
                    .count(),
            ..self.stats
        }
    }

    pub(super) fn set_tier_thresholds(&mut self, hot: u32, strict: u32) {
        self.hot_threshold = hot.max(1);
        self.strict_threshold = strict;
    }

    pub(super) fn record_fallback_cycle(&mut self) {
        self.stats.fallback_cycles += 1;
    }

    fn lookup(&mut self, bus: &Bus, pc: u32) -> Option<Lookup> {
        self.module.as_ref()?;
        // Hot path: an established block whose slow path would only count the
        // visit (no compile, prune or reset is due).
        if self.entries.len() < MAX_BLOCKS && self.definitions < MAX_BLOCKS {
            if let Some(entry) = self.entries.get_mut(&pc) {
                if entry.visits > self.hot_threshold
                    && !entry.invalid
                    && !entry.failed
                    && entry.instructions.len() >= 2
                {
                    if let Some(function) = entry.function {
                        entry.visits = entry.visits.saturating_add(1);
                        return Some((
                            function,
                            entry.instructions.as_ptr(),
                            entry.instructions.len(),
                            &*entry.stamp,
                        ));
                    }
                }
            }
        }
        if self.entries.get(&pc).is_some_and(|entry| entry.invalid) {
            self.entries.remove(&pc);
        }
        // Bound both live dispatch entries and total executable allocations,
        // including invalidated definitions retained in the module.
        if self.entries.len() >= MAX_BLOCKS {
            // A long cold code path must not repeatedly throw away hot native
            // blocks just because its interpreter-only entries filled the map.
            self.entries
                .retain(|_, entry| entry.function.is_some() || entry.failed);
        }
        if self.entries.len() >= MAX_BLOCKS || self.definitions >= MAX_BLOCKS {
            self.reset();
            self.module.as_ref()?;
        }
        let entry = self.entries.entry(pc).or_insert_with(|| Entry {
            instructions: preview(bus, pc, self.max_instructions).into_boxed_slice(),
            stamp: Box::new(Cell::new(None)),
            strict_requests: 0,
            visits: 0,
            function: None,
            failed: false,
            invalid: false,
        });
        // A one-instruction native block cannot amortize dispatch/ABI costs.
        if entry.instructions.len() < 2 || entry.failed {
            return None;
        }
        entry.visits = entry.visits.saturating_add(1);
        let mut eager_strict = false;
        if entry.function.is_none() && entry.visits == self.hot_threshold {
            let start = Instant::now();
            let serial = self.definitions;
            let module = self.module.as_mut().unwrap();
            let result = match compile_native(module, Tier::Batch, serial, &entry.instructions) {
                Ok((Native::Batch(batch), bytes)) => Ok((
                    NativeFunctions {
                        strict: None,
                        batch: Some(batch),
                    },
                    bytes,
                )),
                Ok(_) => unreachable!("batch tier compiles a batch function"),
                Err(error) => {
                    tracing::warn!(
                        "CPU JIT batch at {pc:#010x} failed; using conservative native code: {error}"
                    );
                    self.stats.compile_failures += 1;
                    compile_native(module, Tier::Strict, serial, &entry.instructions).map(
                        |(native, bytes)| {
                            let Native::Strict(strict) = native else {
                                unreachable!("strict tier compiles a strict function")
                            };
                            (
                                NativeFunctions {
                                    strict: Some(strict),
                                    batch: None,
                                },
                                bytes,
                            )
                        },
                    )
                }
            };
            self.stats.compile_time += start.elapsed();
            self.definitions += 1;
            match result {
                Ok((functions, bytes)) => {
                    entry.function = Some(functions);
                    self.stats.compilations += 1;
                    self.stats.batch_compilations += u64::from(functions.batch.is_some());
                    self.stats.native_code_bytes += bytes;
                    tracing::info!(
                        "CPU JIT compiled {} block at {pc:#010x}: {} instructions, {bytes} bytes",
                        if functions.batch.is_some() {
                            "batch"
                        } else {
                            "strict"
                        },
                        entry.instructions.len()
                    );
                    eager_strict = self.strict_threshold == 0 && functions.strict.is_none();
                }
                Err(error) => {
                    entry.failed = true;
                    self.stats.compile_failures += 1;
                    tracing::warn!("CPU JIT block at {pc:#010x} failed; using Cached: {error}");
                }
            }
        }
        if eager_strict {
            self.compile_strict(pc);
        }
        let entry = self.entries.get(&pc)?;
        Some((
            entry.function?,
            entry.instructions.as_ptr(),
            entry.instructions.len(),
            &*entry.stamp,
        ))
    }
}

impl JitEngine {
    /// `jit-relaxed` dispatch: the batch function for the block at virtual
    /// `pc` whose code is at physical `pa`, if it is compiled and its page is
    /// unchanged since. Stale entries are dropped and rebuilt from memory.
    fn lookup_relaxed(
        &mut self,
        bus: &Bus,
        pc: u32,
        pa: u32,
        now: u128,
    ) -> Option<(NativeBatch, *const BlockInstruction, u32, u64)> {
        self.module.as_ref()?;
        let key = (u64::from(pc) << 32) | u64::from(pa);
        let slot = (key.wrapping_mul(0x9E37_79B9_7F4A_7C15) >> 50) as usize % HEAT_SLOTS;
        let (owner, count) = self.heat[slot];
        if now.wrapping_sub(self.heat_decayed_at) >= HEAT_DECAY_CYCLES {
            self.heat_decayed_at = now;
            for (_, count) in self
                .heat
                .iter_mut()
                .filter(|(_, count)| *count != HEAT_ENTRY)
            {
                *count /= 2;
            }
        }
        if owner == key && count != HEAT_ENTRY {
            let count = count + 1;
            if count < self.hot_threshold {
                self.heat[slot].1 = count;
                return None;
            }
        } else if let Some(entry) = self.relaxed_entries.get(&key) {
            self.heat[slot] = (key, HEAT_ENTRY);
            let generation = bus.instruction_cache_generation(pa)?;
            if entry.generation == generation {
                return Some((
                    entry.region.batch?,
                    entry.region.instructions.as_ptr(),
                    entry.entry,
                    generation,
                ));
            }
            if entry.region.batch.is_some() {
                self.stats.invalidations += 1;
            }
            self.relaxed_entries.remove(&key);
            self.heat[slot] = (key, 1);
            return None;
        } else {
            self.heat[slot] = (key, 1);
            if self.hot_threshold > 1 {
                return None;
            }
        }
        self.heat[slot] = (key, HEAT_ENTRY);
        let generation = bus.instruction_cache_generation(pa)?;
        if self.relaxed_entries.len() >= MAX_RELAXED_BLOCKS
            || self.definitions >= MAX_RELAXED_BLOCKS
        {
            self.reset();
            self.module.as_ref()?;
        }
        let (instructions, leaders) = discover_region(bus, pc, pa);
        let mut batch = None;
        if instructions.len() >= 2 {
            let start = Instant::now();
            let module = self.module.as_mut().unwrap();
            let code_page = pa & !(RELAXED_PAGE - 1);
            let result =
                compile_region(module, self.definitions, &instructions, &leaders, code_page)
                    .and_then(|(id, bytes)| {
                        module.finalize_definitions().map_err(|e| e.to_string())?;
                        let code = module.get_finalized_function(id);
                        // SAFETY: `compile_region` declares the NativeBatch signature;
                        // the code lives until module reset, which clears every entry.
                        Ok((
                            unsafe { std::mem::transmute::<*const u8, NativeBatch>(code) },
                            bytes,
                        ))
                    });
            self.stats.compile_time += start.elapsed();
            self.definitions += 1;
            match result {
                Ok((function, bytes)) => {
                    batch = Some(function);
                    self.stats.compilations += 1;
                    self.stats.batch_compilations += 1;
                    self.stats.native_code_bytes += bytes;
                    tracing::info!(
                        "CPU JIT compiled region at {pc:#010x}: {} instructions, {bytes} bytes",
                        instructions.len()
                    );
                }
                Err(error) => {
                    self.stats.compile_failures += 1;
                    tracing::warn!("CPU JIT region at {pc:#010x} failed; using Cached: {error}");
                }
            }
        }
        let page_va = pc & !(RELAXED_PAGE - 1);
        let page_pa = pa & !(RELAXED_PAGE - 1);
        let region = Rc::new(Region {
            instructions: instructions.into_boxed_slice(),
            batch,
        });
        // Register every leader (the requested start is leader 0) unless it
        // already starts another live region.
        let leader_pcs: Vec<u32> = if region.batch.is_some() {
            leaders
                .iter()
                .map(|&index| region.instructions[index as usize].pc)
                .collect()
        } else {
            vec![pc]
        };
        for (entry, leader) in leader_pcs.into_iter().enumerate() {
            let leader_key = (u64::from(leader) << 32) | u64::from(page_pa | (leader - page_va));
            if leader_key != key && self.relaxed_entries.contains_key(&leader_key) {
                continue;
            }
            self.relaxed_entries.insert(
                leader_key,
                RelaxedEntry {
                    region: region.clone(),
                    entry: entry as u32,
                    generation,
                },
            );
            let heat = (leader_key.wrapping_mul(0x9E37_79B9_7F4A_7C15) >> 50) as usize % HEAT_SLOTS;
            self.heat[heat] = (leader_key, HEAT_ENTRY);
        }
        Some((region.batch?, region.instructions.as_ptr(), 0, generation))
    }

    /// Count a hot block dispatch that could not batch, and compile the
    /// conservative tier once that keeps happening. Never resets the module,
    /// so pointers from the preceding lookup stay valid.
    fn request_strict(&mut self, pc: u32) -> Option<NativeBlock> {
        self.module.as_ref()?;
        let entry = self.entries.get_mut(&pc)?;
        let functions = entry.function.as_mut()?;
        if let Some(strict) = functions.strict {
            return Some(strict);
        }
        entry.strict_requests = entry.strict_requests.saturating_add(1);
        if entry.strict_requests < self.strict_threshold {
            return None;
        }
        self.compile_strict(pc)
    }

    /// Compile the conservative tier for an entry that has native functions.
    fn compile_strict(&mut self, pc: u32) -> Option<NativeBlock> {
        let module = self.module.as_mut()?;
        let entry = self.entries.get_mut(&pc)?;
        let functions = entry.function.as_mut()?;
        if entry.failed || self.definitions >= MAX_BLOCKS {
            return None;
        }
        let start = Instant::now();
        let result = compile_native(module, Tier::Strict, self.definitions, &entry.instructions);
        self.stats.compile_time += start.elapsed();
        self.definitions += 1;
        match result {
            Ok((Native::Strict(strict), bytes)) => {
                functions.strict = Some(strict);
                self.stats.compilations += 1;
                self.stats.native_code_bytes += bytes;
                tracing::info!(
                    "CPU JIT compiled strict block at {pc:#010x}: {} instructions, {bytes} bytes",
                    entry.instructions.len()
                );
                Some(strict)
            }
            Ok(_) => unreachable!("strict tier compiles a strict function"),
            Err(error) => {
                // Do not retry on every later dispatch.
                entry.failed = true;
                self.stats.compile_failures += 1;
                tracing::warn!("CPU JIT block at {pc:#010x} failed; using Cached: {error}");
                None
            }
        }
    }
}

impl Drop for JitEngine {
    fn drop(&mut self) {
        self.entries.clear();
        if let Some(module) = self.module.take() {
            // SAFETY: a CPU cannot be dropped while its exclusive run call is active.
            unsafe { module.free_memory() };
        }
    }
}

fn supported(instruction: Instruction) -> bool {
    matches!(
        instruction,
        Instruction::Nop
            | Instruction::Dis { .. }
            | Instruction::Add { .. }
            | Instruction::Addi { .. }
            | Instruction::Sub { .. }
            | Instruction::Slt { .. }
            | Instruction::Sltu { .. }
            | Instruction::And { .. }
            | Instruction::Or { .. }
            | Instruction::Xor { .. }
            | Instruction::Sll { .. }
            | Instruction::Srl { .. }
            | Instruction::Sla { .. }
            | Instruction::Sra { .. }
            | Instruction::Ldil { .. }
            | Instruction::Ldih { .. }
            | Instruction::Beq { .. }
            | Instruction::Bne { .. }
            | Instruction::Jmp { .. }
            | Instruction::Jal { .. }
            | Instruction::Jr { .. }
            | Instruction::Jalr { .. }
            | Instruction::Cpuid
            | Instruction::Mul { .. }
            | Instruction::Mulh { .. }
            | Instruction::Div { .. }
            | Instruction::Divu { .. }
            | Instruction::Mod { .. }
            | Instruction::Ld { .. }
            | Instruction::Ldb { .. }
            | Instruction::Ldh { .. }
            | Instruction::St { .. }
            | Instruction::Stb { .. }
            | Instruction::Sth { .. }
    )
}

/// Base register, offset, width and direction of a supported memory access.
fn memory_access(instruction: Instruction) -> Option<(u8, i16, u32, bool)> {
    match instruction {
        Instruction::Ld { base, offset, .. } => Some((base, offset, 4, false)),
        Instruction::Ldh { base, offset, .. } => Some((base, offset, 2, false)),
        Instruction::Ldb { base, offset, .. } => Some((base, offset, 1, false)),
        Instruction::St { base, offset, .. } => Some((base, offset, 4, true)),
        Instruction::Sth { base, offset, .. } => Some((base, offset, 2, true)),
        Instruction::Stb { base, offset, .. } => Some((base, offset, 1, true)),
        _ => None,
    }
}

/// Cached-mode cycles from issue to commit (`Cpu::latency`).
fn latency(instruction: Instruction) -> u64 {
    u64::from(Cpu::latency(PendingInstruction::Normal(instruction)))
}

/// Multi-cycle instructions stall in Cached's FSM with device progress between
/// issue and commit; the conservative path hands them to the interpreter.
/// Memory accesses use the interpreter's bus path there as well.
fn interpreter_only_in_strict(instruction: Instruction) -> bool {
    latency(instruction) != 1 || memory_access(instruction).is_some()
}

fn ends_block(instruction: Instruction) -> bool {
    matches!(
        instruction,
        Instruction::Beq { .. }
            | Instruction::Bne { .. }
            | Instruction::Jmp { .. }
            | Instruction::Jal { .. }
            | Instruction::Jr { .. }
            | Instruction::Jalr { .. }
    )
}

fn preview(bus: &Bus, mut pc: u32, max_instructions: usize) -> Vec<BlockInstruction> {
    let mut instructions = Vec::new();
    for _ in 0..max_instructions {
        // No speculative MMIO reads. Both APIs must opt in for the entire word.
        let raw = (0..4).try_fold(0u32, |word, offset| {
            let address = pc.wrapping_add(offset);
            bus.instruction_cache_generation(address)?;
            Some((word << 8) | u32::from(bus.peek_instruction_u8(address)?))
        });
        let Some(raw) = raw else { break };
        let instruction = Cpu::decode(raw);
        if !supported(instruction) {
            break;
        }
        instructions.push(BlockInstruction { pc, instruction });
        if ends_block(instruction) {
            break;
        }
        pc = pc.wrapping_add(4);
    }
    instructions
}

/// `preview` of the block at virtual `pc`, reading the code at physical `pa`
/// and stopping at the end of its 4 KiB page, so that one translation and one
/// page generation cover the whole block.
/// The code reachable from virtual `pc` (physical `pa`) inside its 4 KiB
/// page: fall-through, the static targets of BEQ/BNE/JMP that stay in the
/// page and the return address of JAL, stopping at unsupported instructions,
/// JR/JALR and the page end,
/// up to `REGION_MAX_INSTRUCTIONS`. Returns the instructions in address order
/// and the indices of their basic-block leaders, the entry first.
fn discover_region(bus: &Bus, pc: u32, pa: u32) -> (Vec<BlockInstruction>, Vec<u32>) {
    let page_va = pc & !(RELAXED_PAGE - 1);
    let page_pa = pa & !(RELAXED_PAGE - 1);
    let words = RELAXED_PAGE / 4;
    let in_page = |target: u32| {
        (target & !(RELAXED_PAGE - 1) == page_va && target & 3 == 0)
            .then_some((target - page_va) / 4)
    };
    let mut found: BTreeMap<u32, Instruction> = BTreeMap::new();
    let mut targets = vec![(pc - page_va) / 4];
    let mut work = targets.clone();
    while let Some(mut word) = work.pop() {
        while word < words && !found.contains_key(&word) && found.len() < REGION_MAX_INSTRUCTIONS {
            let address = page_pa + word * 4;
            let raw = (0..4).try_fold(0u32, |value, offset| {
                Some((value << 8) | u32::from(bus.peek_instruction_u8(address + offset)?))
            });
            let Some(raw) = raw else { break };
            let instruction = Cpu::decode(raw);
            if !supported(instruction) {
                break;
            }
            found.insert(word, instruction);
            let next = page_va + word * 4 + 4;
            match instruction {
                Instruction::Beq { offset, .. } | Instruction::Bne { offset, .. } => {
                    if let Some(target) = in_page(Cpu::branch_target(next, offset)) {
                        targets.push(target);
                        work.push(target);
                    }
                    word += 1;
                }
                Instruction::Jal { .. } => {
                    // Not followed, so a callee is not copied into each
                    // caller's region. Its return lands on the next
                    // instruction, which becomes an entry point.
                    if word + 1 < words {
                        targets.push(word + 1);
                        work.push(word + 1);
                    }
                    break;
                }
                Instruction::Jmp { offset } => match in_page(Cpu::branch_target(next, offset)) {
                    Some(target) => {
                        targets.push(target);
                        word = target;
                    }
                    None => break,
                },
                Instruction::Jr { .. } | Instruction::Jalr { .. } => break,
                _ => word += 1,
            }
        }
    }
    let entry = (pc - page_va) / 4;
    let instructions: Vec<BlockInstruction> = found
        .iter()
        .map(|(&word, &instruction)| BlockInstruction {
            pc: page_va + word * 4,
            instruction,
        })
        .collect();
    let mut leaders = vec![];
    for (index, (&word, _)) in found.iter().enumerate() {
        let after_end = word == 0
            || found
                .get(&(word - 1))
                .is_none_or(|&previous| ends_block(previous));
        if word == entry {
            leaders.insert(0, index as u32);
        } else if after_end || targets.contains(&word) {
            leaders.push(index as u32);
        }
    }
    (instructions, leaders)
}

/// State shared by a native batch and its memory helper.
#[repr(C)]
struct BatchContext {
    /// Software TLB for the current mode, or null (generated code reads the
    /// fields up to `budget_stop` at the `CONTEXT_*` offsets).
    fast: *mut FastPage,
    /// The Bus's effectful-access counter.
    effectful: *mut u64,
    /// Relaxed regions: cycles the run may use (run budget and idle window).
    cycle_limit: u64,
    /// Relaxed regions, written on exit: cycles and instructions executed,
    /// whether a memory instruction completed, and whether the run stopped
    /// because the next basic block did not fit `cycle_limit`.
    done_cycles: u64,
    done_instructions: u32,
    done_memory: u8,
    budget_stop: u8,
    /// `jit-relaxed`: translate U-mode addresses and keep going when the IRQ
    /// controller output changes (it is sampled between blocks).
    relaxed: bool,
    cpu: *mut Cpu,
    instructions: *const BlockInstruction,
    /// Instructions executed when the helper stopped the batch early.
    executed: Option<u32>,
    /// Batch cycles already handed to the Bus before a memory access.
    deferred: u64,
    /// Code units of a stamped block; `None` makes every store stop the batch.
    stamp: Option<BatchStamp>,
    panic: Option<Box<dyn Any + Send>>,
}

/// `Jit::fast_epoch` of a mode whose addresses are physical.
const UNTRANSLATED_EPOCH: u64 = u64::MAX;

struct Runtime {
    cpu: *mut Cpu,
    instructions: *const BlockInstruction,
    entry_pc: u32,
    panic: Option<Box<dyn Any + Send>>,
}

impl Cpu {
    /// Run native code from PC; false when the interpreter must take a cycle.
    pub(super) fn run_jit(&mut self, budget: u128) -> bool {
        if self.jit.as_ref().unwrap().relaxed {
            self.run_jit_relaxed(budget)
        } else {
            self.run_jit_block(budget)
        }
    }

    /// `jit-relaxed`: chain whole blocks in S and U mode. IRQ inputs are
    /// sampled, and a pending IRQ accepted, only at block boundaries; blocks
    /// are revalidated by the generation of their physical page only. Each
    /// block still fits the bus-free device window and the run budget.
    fn run_jit_relaxed(&mut self, budget: u128) -> bool {
        let start_cycles = self.cycles;
        let mut entered = false;
        let mut flushed = false;
        // IRQC output and the idle window only change at a Bus flush or a
        // helper access, so chained blocks reuse both until one happens.
        let mut sample_irq = true;
        let mut idle: Option<u64> = None;
        loop {
            if !self.running
                || self.state != CpuState::Fetch
                || self.instr_mode != InstructionMode::Normal
                || self.pc & 3 != 0
            {
                break;
            }
            let remaining = budget - (self.cycles - start_cycles);
            if remaining < 2 {
                break;
            }
            let pc = self.pc;
            let user = self.sys.user;
            let epoch = if user || self.sys.translating() {
                self.sys.translation_epoch()
            } else {
                UNTRANSLATED_EPOCH
            };
            let jit = self.jit.as_mut().unwrap();
            let seen = jit.fast_epoch[usize::from(user)];
            if seen != epoch {
                let pages = (seen != UNTRANSLATED_EPOCH && epoch != UNTRANSLATED_EPOCH)
                    .then(|| self.sys.invalidated_since(seen))
                    .flatten();
                jit.forget_translations(usize::from(user), pages);
                jit.fast_epoch[usize::from(user)] = epoch;
            }
            let index = (pc >> 2) as usize % DISPATCH_SLOTS;
            let mut slot = self.jit.as_ref().unwrap().dispatch[usize::from(user)][index];
            // SAFETY: a slot's generation pointer targets RAM owned by the Bus,
            // which outlives the JIT tables (see `Device::native_page`).
            let hit = slot.pc == pc && unsafe { *slot.generation_pointer } == slot.generation;
            if !hit {
                // Most misses return to the interpreter, so look the block up
                // before any register-block or IRQ work. Fetch translation
                // never walks; a miss or a fault is the interpreter's fetch.
                let Some(pa) = self.sys.translate_without_walk(pc, 4, Access::Fetch) else {
                    break;
                };
                let Some((function, instructions, entry, generation)) = self
                    .jit
                    .as_mut()
                    .unwrap()
                    .lookup_relaxed(&self.bus, pc, pa, self.cycles)
                else {
                    break;
                };
                let page = pa & !(RELAXED_PAGE - 1);
                slot = DispatchSlot {
                    pc,
                    entry,
                    function: Some(function),
                    instructions,
                    generation_pointer: std::ptr::null(),
                    generation,
                    page,
                };
                if let Some((_, pointer)) = self.bus.native_page(page) {
                    slot.generation_pointer = pointer;
                    self.jit.as_mut().unwrap().dispatch[usize::from(user)][index] = slot;
                }
            }
            let Some(function) = slot.function else {
                break;
            };
            if !entered {
                self.sync_from_register_block();
                entered = true;
                continue;
            }
            if sample_irq {
                let output = self.irq_controller.borrow().irq_output();
                self.irqc_line = output.valid;
                self.irqc_number = output.number;
                self.refresh_irq_input();
                sample_irq = false;
            }
            if self.accept_pending_irq() {
                continue;
            }
            let idle_now = *idle.get_or_insert_with(|| self.bus.native_idle_budget());
            let cycle_limit = remaining.min(u128::from(idle_now)) as u64;
            if cycle_limit == 0 {
                // No window (a full one, or active DMA/IDC, which the
                // interpreter runs cycle by cycle): skip the native call.
                if !flushed && self.bus.has_deferred_cycles() {
                    self.bus.flush_relaxed_devices();
                    flushed = true;
                    idle = None;
                    sample_irq = true;
                    continue;
                }
                break;
            }
            let jit = self.jit.as_mut().unwrap();
            let fast = jit.fast[usize::from(user)].as_mut_ptr();
            let mut context = BatchContext {
                fast,
                effectful: self.bus.effectful_accesses_ptr(),
                cycle_limit,
                done_cycles: 0,
                done_instructions: 0,
                done_memory: 0,
                budget_stop: 0,
                relaxed: true,
                cpu: self,
                instructions: slot.instructions,
                executed: None,
                deferred: 0,
                stamp: Some(BatchStamp {
                    fills: 0,
                    units: [(slot.generation, slot.page), (0, 0)],
                    unit_count: 1,
                }),
                panic: None,
            };
            let registers = self.reg.as_mut_ptr();
            // SAFETY: generated code touches only this live register array, the
            // software TLB and RAM it names, and calls the memory helper, which
            // reaches the CPU through `context`. It runs basic blocks only while
            // they fit `cycle_limit`, within the device window and run budget.
            let next_pc = unsafe { function(registers, slot.entry, &mut context) };
            if let Some(panic) = context.panic {
                resume_unwind(panic);
            }
            let executed = context.done_instructions;
            if executed == 0 {
                if context.budget_stop != 0 && !flushed && self.bus.has_deferred_cycles() {
                    // Catch devices up at this boundary and open a fresh
                    // window, as the relaxed interpreter does when its window
                    // fills. The flush may raise an IRQ: sample it first.
                    self.bus.flush_relaxed_devices();
                    flushed = true;
                    idle = None;
                    sample_irq = true;
                    continue;
                }
                break;
            }
            flushed = false;
            let cycles = context.done_cycles;
            if context.done_memory != 0 {
                // Native accesses skip the Bus; leave its arbitration state as
                // a plain CPU access would.
                self.bus.note_native_memory_access();
            }
            if context.deferred != 0 {
                // A helper access ran: re-read the window and IRQ inputs.
                idle = None;
                sample_irq = true;
            } else if let Some(idle) = idle.as_mut() {
                *idle -= cycles;
            }
            self.bus.defer_native_idle_cycles(cycles - context.deferred);
            self.pc = next_pc;
            self.cycles += u128::from(cycles);
            self.running_cycles += u128::from(cycles);
            self.instructions_executed += u128::from(executed);
            let stats = &mut self.jit.as_mut().unwrap().stats;
            stats.native_instructions += u128::from(executed);
            stats.batched_instructions += u64::from(executed);
            stats.native_batches += 1;
        }
        if entered {
            self.sync_register_block();
        }
        self.cycles != start_cycles
    }

    pub(super) fn run_jit_block(&mut self, budget: u128) -> bool {
        let start_cycles = self.cycles;
        // Consecutive batches stay in native registers: between them only
        // plain-memory accesses happen, which cannot touch the CPU register
        // block or change IRQC output without stopping the batch. The block
        // is synchronized once when the chain ends.
        let mut chained = false;
        loop {
            // Native code skips protection checks and translation:
            // untranslated S mode only.
            if !self.running
                || self.state != CpuState::Fetch
                || self.instr_mode != InstructionMode::Normal
                || self.sys.user
                || self.sys.translating()
            {
                break;
            }
            let remaining = budget - (self.cycles - start_cycles);
            if remaining == 0 {
                break;
            }
            let Some((functions, instructions, length, stamp)) =
                self.jit.as_mut().unwrap().lookup(&self.bus, self.pc)
            else {
                break;
            };
            // SAFETY: lookup metadata remains allocated until the next
            // lookup/reset. Neither the preflight nor native batch can mutate
            // the JIT cache.
            let items = unsafe { std::slice::from_raw_parts(instructions, length) };
            if functions.batch.is_some_and(|batch| {
                // SAFETY: same lifetime as `items`; the stamp is a boxed Cell.
                self.run_native_idle_batch(batch, items, unsafe { &*stamp }, remaining, chained)
            }) {
                chained = true;
                continue;
            }
            if chained {
                // Usually the deferred window ran out; let the next dispatch
                // start a fresh one instead of counting a strict-tier decline.
                break;
            }
            let strict = match functions.strict {
                Some(strict) => Some(strict),
                None => self.jit.as_mut().unwrap().request_strict(self.pc),
            };
            let Some(strict) = strict else {
                break;
            };
            self.run_strict_block(strict, instructions, remaining);
            return self.cycles != start_cycles;
        }
        if chained {
            self.sync_register_block();
        }
        self.cycles != start_cycles
    }

    fn run_strict_block(
        &mut self,
        strict: NativeBlock,
        instructions: *const BlockInstruction,
        budget: u128,
    ) {
        let mut runtime = Runtime {
            cpu: self,
            instructions,
            entry_pc: self.pc,
            panic: None,
        };
        // SAFETY: the module and instruction array remain owned by this CPU for
        // the whole call. Helpers never evict/reset them, and all borrows from
        // lookup have ended. Native code uses only registers returned by prepare.
        unsafe { strict(&mut runtime, budget.min(u128::from(u64::MAX)) as u64) };
        if let Some(panic) = runtime.panic {
            resume_unwind(panic);
        }
    }

    fn run_native_idle_batch(
        &mut self,
        function: NativeBatch,
        items: &[BlockInstruction],
        stamp: &Cell<Option<BatchStamp>>,
        budget: u128,
        chained: bool,
    ) -> bool {
        if !self.relaxed_run || budget < 2 {
            return false;
        }
        // Longest prefix whose Cached cycle cost fits the bus-free window.
        let prefix = |idle: u64| {
            let cycle_limit = budget.min(u128::from(idle)) as u64;
            let mut cycles = 0;
            let mut limit = 0;
            for item in items {
                let next = cycles + latency(item.instruction);
                if next > cycle_limit {
                    break;
                }
                cycles = next;
                limit += 1;
            }
            (cycles, limit)
        };
        let (mut cycles, mut limit) = prefix(self.bus.native_idle_budget());
        if (limit == 0 || cycles < 2) && !chained && self.bus.has_deferred_cycles() {
            // Timing-insensitive accesses no longer end the deferred window;
            // catch devices up at this instruction boundary, as the relaxed
            // interpreter does at its window limit, and open a new window.
            // IRQ inputs are sampled below, after the flush.
            self.bus.flush_relaxed_devices();
            (cycles, limit) = prefix(self.bus.native_idle_budget());
        }
        if limit == 0 || cycles < 2 {
            return false;
        }
        if !chained {
            self.sync_from_register_block();
            let output = self.irq_controller.borrow().irq_output();
            self.irqc_line = output.valid;
            self.irqc_number = output.number;
            self.refresh_irq_input();
        }
        if self.pc != items[0].pc
            || self.instr_mode != InstructionMode::Normal
            || (self.sys.ie && self.irq_pending)
        {
            return false;
        }
        // Only cache HITS are eligible: cold fetches have bus/IRQ side effects.
        // No device progresses, no CPU store executes, and exclusive run owns
        // the bus, so these generations cannot change during the native call.
        let fills = self.instruction_cache_fills;
        let stamped = stamp.get().is_some_and(|stamp| {
            stamp.fills == fills
                && stamp.units[..stamp.unit_count]
                    .iter()
                    .all(|&(generation, address)| {
                        self.bus.instruction_cache_generation(address) == Some(generation)
                    })
        });
        let count = if stamped {
            limit
        } else {
            self.validate_native_batch(items, stamp, limit)
        };
        if count != limit {
            return false;
        }
        let registers = self.reg.as_mut_ptr();
        let mut context = BatchContext {
            fast: std::ptr::null_mut(),
            effectful: std::ptr::null_mut(),
            cycle_limit: 0,
            done_cycles: 0,
            done_instructions: 0,
            done_memory: 0,
            budget_stop: 0,
            relaxed: false,
            cpu: self,
            instructions: items.as_ptr(),
            executed: None,
            deferred: 0,
            stamp: stamp.get(),
            panic: None,
        };
        // SAFETY: generated code touches only this live register array and
        // calls the memory helper, which reaches the CPU through `context`;
        // arithmetic cannot trap. count is a validated prefix that cannot
        // cross a branch or event boundary.
        let next_pc = unsafe { function(registers, count as u32, &mut context) };
        if let Some(panic) = context.panic {
            resume_unwind(panic);
        }
        let executed = context.executed.map_or(count, |executed| executed as usize);
        let cycles: u64 = items[..executed]
            .iter()
            .map(|item| latency(item.instruction))
            .sum();
        if executed == 0 {
            return false;
        }
        self.bus.defer_native_idle_cycles(cycles - context.deferred);
        self.pc = next_pc;
        self.cycles += u128::from(cycles);
        self.running_cycles += u128::from(cycles);
        self.instructions_executed += executed as u128;
        self.instruction_cache_hits += executed as u128;
        let stats = &mut self.jit.as_mut().unwrap().stats;
        stats.native_instructions += executed as u128;
        stats.batched_instructions += executed as u64;
        stats.native_batches += 1;
        true
    }
}

impl Cpu {
    /// Count the leading instructions that are current Cached hits, checking
    /// the whole block so a fully valid block can be stamped for later visits.
    fn validate_native_batch(
        &self,
        items: &[BlockInstruction],
        stamp: &Cell<Option<BatchStamp>>,
        limit: usize,
    ) -> usize {
        let cache = self.instruction_cache.as_ref().unwrap();
        // Blocks normally sit in one generation unit (a RAM page); reuse its
        // token. Nothing can write memory during this validation.
        let mut span: Option<(u64, u32, u32)> = None;
        let mut units = [(0, 0); MAX_STAMP_UNITS];
        let mut unit_count = 0;
        let mut stampable = true;
        let mut generation = |address: u32| {
            if let Some((generation, first, last)) = span {
                if (first..=last).contains(&address) {
                    return Some(generation);
                }
            }
            span = self.bus.instruction_cache_generation_span(address);
            if let Some((generation, first, _)) = span {
                if unit_count < MAX_STAMP_UNITS {
                    units[unit_count] = (generation, first);
                    unit_count += 1;
                } else {
                    stampable = false;
                }
            }
            span.map(|(generation, _, _)| generation)
        };
        let hits = items
            .iter()
            .take_while(|item| {
                let index = Self::instruction_cache_index(item.pc, cache.len());
                cache[index].is_some_and(|entry| {
                    entry.pc == item.pc
                        && entry.mode == InstructionMode::Normal
                        && entry.instruction == PendingInstruction::Normal(item.instruction)
                        && generation(item.pc) == Some(entry.start_generation)
                        && generation(item.pc.wrapping_add(3)) == Some(entry.end_generation)
                })
            })
            .count();
        stamp.set((hits == items.len() && stampable).then_some(BatchStamp {
            fills: self.instruction_cache_fills,
            units,
            unit_count,
        }));
        hits.min(limit)
    }
}

// Neither Rust panics nor Rust object layouts cross the native ABI. A panic is
// transported to the enclosing Rust run call after generated code has returned.
unsafe extern "C" fn prepare(runtime: *mut Runtime, index: u32, previous_pc: u32) -> *mut u32 {
    // SAFETY: only generated blocks call this with their live stack Runtime and
    // a statically bounded instruction index. Copy metadata before mutating CPU.
    let runtime = unsafe { &mut *runtime };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let expected = unsafe { *runtime.instructions.add(index as usize) };
        let cpu = unsafe { &mut *runtime.cpu };
        // Fuse the previous commit with the next cycle boundary so a native
        // instruction normally needs only one Rust ABI call, not two.
        if index != 0 {
            commit_native(cpu, previous_pc);
        }
        if !cpu.running
            || cpu.state != CpuState::Fetch
            || cpu.pc != expected.pc
            || cpu.instr_mode != InstructionMode::Normal
        {
            return std::ptr::null_mut();
        }
        if !cpu.begin_cached_cycle::<false>() {
            return std::ptr::null_mut();
        }
        if cpu.pc != expected.pc
            || cpu.instr_mode != InstructionMode::Normal
            || cpu.state != CpuState::Fetch
        {
            cpu.execute_cached_cycle::<false>();
            cpu.jit.as_mut().unwrap().record_fallback_cycle();
            return std::ptr::null_mut();
        }
        // This retains Cached's cold-fetch bus effects and validates both page
        // generations AFTER device/DMA progress, on every instruction. Comparing
        // the decoded identity also covers instruction changes mid-block.
        let actual = cpu.fetch_cached_instruction();
        if actual == PendingInstruction::Normal(expected.instruction)
            && interpreter_only_in_strict(expected.instruction)
        {
            // Issue exactly like Cached; the stall cycles and commit continue
            // in the interpreter, and native execution resumes at a new entry.
            cpu.issue_cached_instruction::<false>(actual);
            cpu.sync_register_block();
            return std::ptr::null_mut();
        }
        if actual != PendingInstruction::Normal(expected.instruction) {
            let jit = cpu.jit.as_mut().unwrap();
            jit.entries.get_mut(&runtime.entry_pc).unwrap().invalid = true;
            jit.stats.invalidations += 1;
            jit.record_fallback_cycle();
            cpu.issue_cached_instruction::<false>(actual);
            cpu.sync_register_block();
            return std::ptr::null_mut();
        }
        cpu.reg.as_mut_ptr()
    }));
    match result {
        Ok(registers) => registers,
        Err(panic) => {
            runtime.panic = Some(panic);
            std::ptr::null_mut()
        }
    }
}

/// Perform one batched load/store exactly as the relaxed interpreter would:
/// device time up to and including this cycle is deferred first, so the Bus
/// flushes it at the access. Only plain memory is accessed here.
unsafe extern "C" fn batch_memory(context: *mut BatchContext, index: u32, cycles: u32) -> u32 {
    // SAFETY: only generated batches call this with their live context.
    let context = unsafe { &mut *context };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let item = unsafe { *context.instructions.add(index as usize) };
        let cpu = unsafe { &mut *context.cpu };
        cpu.jit.as_mut().unwrap().stats.memory_helper_calls += 1;
        let (base, offset, width, store) =
            memory_access(item.instruction).expect("batched memory instruction");
        let address = Cpu::add_signed(cpu.read_reg(usize::from(base)), offset);
        let physical = if context.relaxed {
            let access = if store { Access::Write } else { Access::Read };
            // TLB misses, faults and page-crossing accesses go to the
            // interpreter, which walks the table or raises the exception.
            match cpu.sys.translate_without_walk(address, width, access) {
                Some(physical) => physical,
                None => {
                    context.executed = Some(index);
                    return BATCH_STOP_BEFORE;
                }
            }
        } else {
            address
        };
        if !cpu.bus.is_timing_insensitive_range(physical, width) {
            context.executed = Some(index);
            return BATCH_STOP_BEFORE;
        }
        let cycles = u64::from(cycles);
        cpu.bus.defer_native_idle_cycles(cycles - context.deferred);
        context.deferred = cycles;
        cpu.pc = item.pc;
        cpu.defer_register_sync = true;
        cpu.execute_normal(item.instruction);
        cpu.defer_register_sync = false;
        if !context.fast.is_null() {
            fill_fast_page(cpu, context.fast, address, physical, store);
        }
        let faulted = cpu.bus.take_bus_error();
        debug_assert!(!faulted, "plain memory cannot fault");
        // The flush may have changed IRQC output (e.g. host input); the
        // interpreter would sample it at the next cycle, so return to Rust.
        let output = cpu.irq_controller.borrow().irq_output();
        let irq_changed =
            !context.relaxed && (output.valid != cpu.irqc_line || output.number != cpu.irqc_number);
        let code_changed = store
            && !context.stamp.is_some_and(|stamp| {
                stamp.units[..stamp.unit_count]
                    .iter()
                    .all(|&(generation, address)| {
                        cpu.bus.instruction_cache_generation(address) == Some(generation)
                    })
            });
        if faulted || irq_changed || code_changed {
            context.executed = Some(index + 1);
            BATCH_STOP_AFTER
        } else {
            BATCH_CONTINUE
        }
    }));
    match result {
        Ok(status) => status,
        Err(panic) => {
            context.panic = Some(panic);
            context.executed = Some(index);
            BATCH_STOP_BEFORE
        }
    }
}

/// Record in the software TLB that `address` (at `physical`) may be read or
/// written directly. Only whole plain-RAM pages whose permission is uniform
/// over the page are recorded: a TLB mapping, a region covering the page, or
/// supervisor mode.
fn fill_fast_page(cpu: &mut Cpu, table: *mut FastPage, address: u32, physical: u32, store: bool) {
    let access = if store { Access::Write } else { Access::Read };
    let virtual_page = address & !(RELAXED_PAGE - 1);
    let page = physical & !(RELAXED_PAGE - 1);
    if cpu.sys.user && !cpu.sys.translating() && !cpu.sys.grants_page(virtual_page, access) {
        return;
    }
    let Some((host, generation)) = cpu.bus.native_page(page) else {
        return;
    };
    let tag = address >> 12;
    // SAFETY: `table` is the live FAST_SLOTS-entry table of this CPU's JIT.
    let entry = unsafe { &mut *table.add(tag as usize % FAST_SLOTS) };
    if entry.tag != tag || entry.physical != page || entry.host != host {
        *entry = FastPage {
            tag,
            flags: 0,
            host,
            generation,
            physical: page,
            _pad: 0,
        };
    }
    let flag = if store { FAST_WRITE } else { FAST_READ };
    if entry.flags & flag == 0 {
        entry.flags |= flag;
        cpu.jit.as_mut().unwrap().stats.fast_page_fills += 1;
    }
}

unsafe extern "C" fn finish(runtime: *mut Runtime, next_pc: u32) -> u8 {
    // SAFETY: the generated caller passed the same live Runtime as prepare.
    let runtime = unsafe { &mut *runtime };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let cpu = unsafe { &mut *runtime.cpu };
        commit_native(cpu, next_pc);
    }));
    match result {
        Ok(()) => 1,
        Err(panic) => {
            runtime.panic = Some(panic);
            0
        }
    }
}

fn commit_native(cpu: &mut Cpu, next_pc: u32) {
    cpu.pc = next_pc;
    cpu.instructions_executed += 1;
    cpu.jit.as_mut().unwrap().stats.native_instructions += 1;
    cpu.accept_pending_irq();
    cpu.sync_register_block();
}

fn load(builder: &mut FunctionBuilder, registers: Value, reg: u8) -> Value {
    if reg == 0 {
        builder.ins().iconst(types::I32, 0)
    } else {
        builder
            .ins()
            .load(types::I32, MemFlags::new(), registers, i32::from(reg) * 4)
    }
}

fn store(builder: &mut FunctionBuilder, registers: Value, reg: u8, value: Value) {
    if reg != 0 {
        builder
            .ins()
            .store(MemFlags::new(), value, registers, i32::from(reg) * 4);
    }
}

fn emit(builder: &mut FunctionBuilder, registers: Value, item: BlockInstruction) -> Value {
    let next = item.pc.wrapping_add(4);
    let mut next_pc = builder.ins().iconst(types::I32, i64::from(next));
    match item.instruction {
        Instruction::Nop | Instruction::Dis { .. } => {}
        Instruction::Add { rd, rs1, rs2 }
        | Instruction::Sub { rd, rs1, rs2 }
        | Instruction::And { rd, rs1, rs2 }
        | Instruction::Or { rd, rs1, rs2 }
        | Instruction::Xor { rd, rs1, rs2 }
        | Instruction::Slt { rd, rs1, rs2 }
        | Instruction::Sltu { rd, rs1, rs2 }
        | Instruction::Sll { rd, rs1, rs2 }
        | Instruction::Sla { rd, rs1, rs2 }
        | Instruction::Srl { rd, rs1, rs2 }
        | Instruction::Sra { rd, rs1, rs2 } => {
            let a = load(builder, registers, rs1);
            let b = load(builder, registers, rs2);
            let value = match item.instruction {
                Instruction::Add { .. } => builder.ins().iadd(a, b),
                Instruction::Sub { .. } => builder.ins().isub(a, b),
                Instruction::And { .. } => builder.ins().band(a, b),
                Instruction::Or { .. } => builder.ins().bor(a, b),
                Instruction::Xor { .. } => builder.ins().bxor(a, b),
                Instruction::Slt { .. } | Instruction::Sltu { .. } => {
                    let cc = if matches!(item.instruction, Instruction::Slt { .. }) {
                        IntCC::SignedLessThan
                    } else {
                        IntCC::UnsignedLessThan
                    };
                    let bit = builder.ins().icmp(cc, a, b);
                    builder.ins().uextend(types::I32, bit)
                }
                _ => {
                    let shift = builder.ins().band_imm(b, 31);
                    match item.instruction {
                        Instruction::Sll { .. } | Instruction::Sla { .. } => {
                            builder.ins().ishl(a, shift)
                        }
                        Instruction::Srl { .. } => builder.ins().ushr(a, shift),
                        _ => builder.ins().sshr(a, shift),
                    }
                }
            };
            store(builder, registers, rd, value);
        }
        Instruction::Mul { rd, rs1, rs2 }
        | Instruction::Mulh { rd, rs1, rs2 }
        | Instruction::Div { rd, rs1, rs2 }
        | Instruction::Divu { rd, rs1, rs2 }
        | Instruction::Mod { rd, rs1, rs2 } => {
            let a = load(builder, registers, rs1);
            let b = load(builder, registers, rs2);
            let value = match item.instruction {
                Instruction::Mul { .. } => builder.ins().imul(a, b),
                Instruction::Mulh { .. } => builder.ins().smulhi(a, b),
                _ => emit_division(builder, item.instruction, a, b),
            };
            store(builder, registers, rd, value);
        }
        Instruction::Addi { rd, rs1, imm } => {
            let value = load(builder, registers, rs1);
            let value = builder.ins().iadd_imm(value, i64::from(imm));
            store(builder, registers, rd, value);
        }
        Instruction::Ldil { rd, imm } | Instruction::Ldih { rd, imm } => {
            let current = load(builder, registers, rd);
            let high = matches!(item.instruction, Instruction::Ldih { .. });
            let masked = builder.ins().band_imm(
                current,
                if high {
                    0xFFFF
                } else {
                    0xFFFF_0000u32 as i32 as i64
                },
            );
            let bits = if high {
                u32::from(imm) << 16
            } else {
                u32::from(imm)
            };
            let value = builder.ins().bor_imm(masked, i64::from(bits));
            store(builder, registers, rd, value);
        }
        Instruction::Beq { rs1, rs2, offset } | Instruction::Bne { rs1, rs2, offset } => {
            let a = load(builder, registers, rs1);
            let b = load(builder, registers, rs2);
            let cc = if matches!(item.instruction, Instruction::Beq { .. }) {
                IntCC::Equal
            } else {
                IntCC::NotEqual
            };
            let condition = builder.ins().icmp(cc, a, b);
            let target = builder
                .ins()
                .iconst(types::I32, i64::from(Cpu::branch_target(next, offset)));
            next_pc = builder.ins().select(condition, target, next_pc);
        }
        Instruction::Jmp { offset } | Instruction::Jal { offset } => {
            if matches!(item.instruction, Instruction::Jal { .. }) {
                store(builder, registers, REG_LR as u8, next_pc);
            }
            next_pc = builder
                .ins()
                .iconst(types::I32, i64::from(Cpu::branch_target(next, offset)));
        }
        Instruction::Jr { rd } | Instruction::Jalr { rd } => {
            let target = load(builder, registers, rd);
            if matches!(item.instruction, Instruction::Jalr { .. }) {
                store(builder, registers, REG_LR as u8, next_pc);
            }
            next_pc = target;
        }
        Instruction::Cpuid => {
            let id = builder.ins().iconst(types::I32, i64::from(CPU_ID));
            let features = builder.ins().iconst(types::I32, i64::from(CPU_FEATURES));
            store(builder, registers, REG_CPUID as u8, id);
            store(builder, registers, REG_FEATURES as u8, features);
            let width = builder.ins().iconst(types::I32, 0);
            store(builder, registers, 3, width);
        }
        _ => unreachable!("only supported instructions reach the emitter"),
    }
    next_pc
}

/// Non-trapping SRC32 division: x/0 = 0 and x%0 = 0; DIV MIN/-1 = MIN and
/// MOD MIN/-1 = 0. The divisor is replaced with 1 in both special cases.
fn emit_division(
    builder: &mut FunctionBuilder,
    instruction: Instruction,
    a: Value,
    b: Value,
) -> Value {
    let zero = builder.ins().iconst(types::I32, 0);
    let one = builder.ins().iconst(types::I32, 1);
    let by_zero = builder.ins().icmp_imm(IntCC::Equal, b, 0);
    if matches!(instruction, Instruction::Divu { .. }) {
        let divisor = builder.ins().select(by_zero, one, b);
        let quotient = builder.ins().udiv(a, divisor);
        return builder.ins().select(by_zero, zero, quotient);
    }
    let min = builder.ins().icmp_imm(IntCC::Equal, a, i64::from(i32::MIN));
    let minus_one = builder.ins().icmp_imm(IntCC::Equal, b, -1);
    let overflow = builder.ins().band(min, minus_one);
    let special = builder.ins().bor(by_zero, overflow);
    let divisor = builder.ins().select(special, one, b);
    if matches!(instruction, Instruction::Mod { .. }) {
        // MIN % 1 and x % 1 are both 0.
        builder.ins().srem(a, divisor)
    } else {
        // MIN / 1 is MIN; only division by zero needs the explicit 0.
        let quotient = builder.ins().sdiv(a, divisor);
        builder.ins().select(by_zero, zero, quotient)
    }
}

fn compile(
    module: &mut JITModule,
    serial: usize,
    instructions: &[BlockInstruction],
) -> Result<(cranelift_module::FuncId, usize), String> {
    let pointer = module.target_config().pointer_type();
    let mut context = module.make_context();
    context.func.signature.params = vec![AbiParam::new(pointer), AbiParam::new(types::I64)];
    let mut prepare_signature = module.make_signature();
    prepare_signature.params = vec![
        AbiParam::new(pointer),
        AbiParam::new(types::I32),
        AbiParam::new(types::I32),
    ];
    prepare_signature.returns.push(AbiParam::new(pointer));
    let prepare_id = module
        .declare_function("src32_prepare", Linkage::Import, &prepare_signature)
        .map_err(|e| e.to_string())?;
    let mut finish_signature = module.make_signature();
    finish_signature.params = vec![AbiParam::new(pointer), AbiParam::new(types::I32)];
    finish_signature.returns.push(AbiParam::new(types::I8));
    let finish_id = module
        .declare_function("src32_finish", Linkage::Import, &finish_signature)
        .map_err(|e| e.to_string())?;
    let function_id = module
        .declare_function(
            &format!("src32_block_{serial}"),
            Linkage::Local,
            &context.func.signature,
        )
        .map_err(|e| e.to_string())?;
    let prepare_ref = module.declare_func_in_func(prepare_id, &mut context.func);
    let finish_ref = module.declare_func_in_func(finish_id, &mut context.func);
    let mut frontend = FunctionBuilderContext::new();
    let mut builder = FunctionBuilder::new(&mut context.func, &mut frontend);
    let entry = builder.create_block();
    let exit = builder.create_block();
    builder.append_block_params_for_function_params(entry);
    builder.switch_to_block(entry);
    let runtime = builder.block_params(entry)[0];
    let budget = builder.block_params(entry)[1];
    let mut previous_pc = builder.ins().iconst(types::I32, 0);
    for (index, item) in instructions.iter().enumerate() {
        let ready = builder.create_block();
        let execute = builder.create_block();
        let exhausted = builder.create_block();
        let within_budget =
            builder
                .ins()
                .icmp_imm(IntCC::UnsignedGreaterThan, budget, index as i64);
        builder
            .ins()
            .brif(within_budget, ready, &[], exhausted, &[]);
        builder.switch_to_block(exhausted);
        if index != 0 {
            builder.ins().call(finish_ref, &[runtime, previous_pc]);
        }
        builder.ins().jump(exit, &[]);
        builder.switch_to_block(ready);
        let index = builder.ins().iconst(types::I32, index as i64);
        let call = builder
            .ins()
            .call(prepare_ref, &[runtime, index, previous_pc]);
        let registers = builder.inst_results(call)[0];
        let valid = builder.ins().icmp_imm(IntCC::NotEqual, registers, 0);
        builder.ins().brif(valid, execute, &[], exit, &[]);
        builder.switch_to_block(execute);
        previous_pc = if memory_access(item.instruction).is_some() {
            // Unreachable: prepare executes it in the interpreter and exits.
            builder
                .ins()
                .iconst(types::I32, i64::from(item.pc.wrapping_add(4)))
        } else {
            emit(&mut builder, registers, *item)
        };
    }
    builder.ins().call(finish_ref, &[runtime, previous_pc]);
    builder.ins().jump(exit, &[]);
    builder.switch_to_block(exit);
    builder.ins().return_(&[]);
    builder.seal_all_blocks();
    builder.finalize();
    module
        .define_function(function_id, &mut context)
        .map_err(|e| e.to_string())?;
    let bytes = context.compiled_code().unwrap().code_buffer().len();
    Ok((function_id, bytes))
}

#[derive(Clone, Copy)]
enum Tier {
    Strict,
    Batch,
}

enum Native {
    Strict(NativeBlock),
    Batch(NativeBatch),
}

/// `BatchContext` field offsets read by generated code.
const CONTEXT_FAST: i32 = 0;
const CONTEXT_EFFECTFUL: i32 = 8;
const CONTEXT_CYCLE_LIMIT: i32 = 16;
const CONTEXT_DONE_CYCLES: i32 = 24;
const CONTEXT_DONE_INSTRUCTIONS: i32 = 32;
const CONTEXT_DONE_MEMORY: i32 = 36;
const CONTEXT_BUDGET_STOP: i32 = 37;
/// `FastPage` field offsets.
const FAST_TAG: i32 = 0;
const FAST_FLAGS: i32 = 4;
const FAST_HOST: i32 = 8;
const FAST_GENERATION: i32 = 16;
const FAST_PHYSICAL: i32 = 24;

const _: () = {
    use std::mem::offset_of;
    assert!(
        std::mem::size_of::<usize>() == 8,
        "fast memory emits 64-bit pointers"
    );
    assert!(offset_of!(BatchContext, fast) == CONTEXT_FAST as usize);
    assert!(offset_of!(BatchContext, effectful) == CONTEXT_EFFECTFUL as usize);
    assert!(offset_of!(BatchContext, cycle_limit) == CONTEXT_CYCLE_LIMIT as usize);
    assert!(offset_of!(BatchContext, done_cycles) == CONTEXT_DONE_CYCLES as usize);
    assert!(offset_of!(BatchContext, done_instructions) == CONTEXT_DONE_INSTRUCTIONS as usize);
    assert!(offset_of!(BatchContext, done_memory) == CONTEXT_DONE_MEMORY as usize);
    assert!(offset_of!(BatchContext, budget_stop) == CONTEXT_BUDGET_STOP as usize);
    assert!(offset_of!(FastPage, tag) == FAST_TAG as usize);
    assert!(offset_of!(FastPage, flags) == FAST_FLAGS as usize);
    assert!(offset_of!(FastPage, host) == FAST_HOST as usize);
    assert!(offset_of!(FastPage, generation) == FAST_GENERATION as usize);
    assert!(offset_of!(FastPage, physical) == FAST_PHYSICAL as usize);
};

/// Host memory accesses that never trap (valid, possibly unaligned).
fn trusted() -> MemFlags {
    let mut flags = MemFlags::new();
    flags.set_notrap();
    flags
}

struct FastAccess {
    registers: Value,
    batch_context: Value,
    table: Value,
    item: BlockInstruction,
    code_page: u32,
    slow: Block,
    join: Block,
    /// Taken after a store that changed the region's own code page.
    stop: Block,
}

/// Inline load/store through the software TLB. A hit in a slot whose flags
/// allow the access, within one page, reads or writes host RAM directly and
/// jumps to `join`; anything else jumps to `slow` (the memory helper, which
/// may fill the slot). A store that changes memory bumps the page generation
/// and the effectful-access counter, as the Bus would, and jumps to `stop`
/// when the page holds this region's code.
fn emit_fast_memory(builder: &mut FunctionBuilder, access: FastAccess) {
    let (base, offset, width, store) =
        memory_access(access.item.instruction).expect("memory instruction");
    let pointer = types::I64;
    let address = load(builder, access.registers, base);
    let address = builder.ins().iadd_imm(address, i64::from(offset));
    let page_number = builder.ins().ushr_imm(address, 12);
    let slot = builder.ins().band_imm(page_number, (FAST_SLOTS - 1) as i64);
    let slot = builder.ins().uextend(pointer, slot);
    let slot = builder.ins().imul_imm(slot, 32);
    let entry = builder.ins().iadd(access.table, slot);
    let tag = builder.ins().load(types::I32, trusted(), entry, FAST_TAG);
    let flags = builder.ins().load(types::I32, trusted(), entry, FAST_FLAGS);
    let in_page = builder.ins().band_imm(address, 0xFFF);
    let tag_hit = builder.ins().icmp(IntCC::Equal, tag, page_number);
    let needed = if store { FAST_WRITE } else { FAST_READ };
    let allowed = builder.ins().band_imm(flags, i64::from(needed));
    let allowed = builder.ins().icmp_imm(IntCC::NotEqual, allowed, 0);
    let fits = builder.ins().icmp_imm(
        IntCC::UnsignedLessThanOrEqual,
        in_page,
        i64::from(4096 - width),
    );
    let hit = builder.ins().band(tag_hit, allowed);
    let hit = builder.ins().band(hit, fits);
    let fast = builder.create_block();
    builder.ins().brif(hit, fast, &[], access.slow, &[]);
    builder.switch_to_block(fast);
    let host = builder.ins().load(pointer, trusted(), entry, FAST_HOST);
    let in_page = builder.ins().uextend(pointer, in_page);
    let host = builder.ins().iadd(host, in_page);
    let memory_type = match width {
        1 => types::I8,
        2 => types::I16,
        _ => types::I32,
    };
    if !store {
        let rd = match access.item.instruction {
            Instruction::Ld { rd, .. }
            | Instruction::Ldh { rd, .. }
            | Instruction::Ldb { rd, .. } => rd,
            _ => unreachable!("load"),
        };
        let value = if width == 1 {
            builder.ins().uload8(types::I32, trusted(), host, 0)
        } else {
            // Guest memory is big-endian.
            let raw = builder.ins().load(memory_type, trusted(), host, 0);
            let value = builder.ins().bswap(raw);
            if width == 2 {
                builder.ins().uextend(types::I32, value)
            } else {
                value
            }
        };
        self::store(builder, access.registers, rd, value);
        builder.ins().jump(access.join, &[]);
        return;
    }
    let source = match access.item.instruction {
        Instruction::St { rd, .. } | Instruction::Sth { rd, .. } | Instruction::Stb { rd, .. } => {
            rd
        }
        _ => unreachable!("store"),
    };
    let value = load(builder, access.registers, source);
    let value = if width == 4 {
        value
    } else {
        builder.ins().ireduce(memory_type, value)
    };
    let raw = if width == 1 {
        value
    } else {
        builder.ins().bswap(value)
    };
    let old = builder.ins().load(memory_type, trusted(), host, 0);
    let changed = builder.ins().icmp(IntCC::NotEqual, old, raw);
    let write = builder.create_block();
    builder.ins().brif(changed, write, &[], access.join, &[]);
    builder.switch_to_block(write);
    builder.ins().store(trusted(), raw, host, 0);
    let generation = builder
        .ins()
        .load(pointer, trusted(), entry, FAST_GENERATION);
    let count = builder.ins().load(types::I64, trusted(), generation, 0);
    let count = builder.ins().iadd_imm(count, 1);
    builder.ins().store(trusted(), count, generation, 0);
    let effectful = builder
        .ins()
        .load(pointer, trusted(), access.batch_context, CONTEXT_EFFECTFUL);
    let count = builder.ins().load(types::I64, trusted(), effectful, 0);
    let count = builder.ins().iadd_imm(count, 1);
    builder.ins().store(trusted(), count, effectful, 0);
    let physical = builder
        .ins()
        .load(types::I32, trusted(), entry, FAST_PHYSICAL);
    let own_code = builder
        .ins()
        .icmp_imm(IntCC::Equal, physical, i64::from(access.code_page));
    builder
        .ins()
        .brif(own_code, access.stop, &[], access.join, &[]);
}

/// `CONTEXT_BUDGET_STOP` for exits other than the cycle check, which stores
/// 1 there.
const EXIT_OTHER: i64 = 0;

/// `jit-relaxed` region function (`NativeBatch`; the `u32` argument is the
/// entry-point index). Basic blocks jump to each other directly. Each block
/// first checks that it fits `cycle_limit` and that no memory-helper access
/// ran (the helper can let devices run, so the IRQ inputs must be read
/// again); otherwise the region exits before it. On exit the context holds
/// the executed cycles and instructions and whether memory was accessed.
fn compile_region(
    module: &mut JITModule,
    serial: usize,
    instructions: &[BlockInstruction],
    leaders: &[u32],
    code_page: u32,
) -> Result<(cranelift_module::FuncId, usize), String> {
    let mut context = module.make_context();
    let pointer = module.target_config().pointer_type();
    context.func.signature.params = vec![
        AbiParam::new(pointer),
        AbiParam::new(types::I32),
        AbiParam::new(pointer),
    ];
    context
        .func
        .signature
        .returns
        .push(AbiParam::new(types::I32));
    let mut memory_signature = module.make_signature();
    memory_signature.params = vec![
        AbiParam::new(pointer),
        AbiParam::new(types::I32),
        AbiParam::new(types::I32),
    ];
    memory_signature.returns.push(AbiParam::new(types::I32));
    let memory_id = module
        .declare_function("src32_batch_memory", Linkage::Import, &memory_signature)
        .map_err(|e| e.to_string())?;
    let id = module
        .declare_function(
            &format!("src32_region_{serial}"),
            Linkage::Local,
            &context.func.signature,
        )
        .map_err(|e| e.to_string())?;
    let memory_ref = module.declare_func_in_func(memory_id, &mut context.func);
    let mut frontend = FunctionBuilderContext::new();
    let mut builder = FunctionBuilder::new(&mut context.func, &mut frontend);
    let cycles_var = Variable::from_u32(0);
    let count_var = Variable::from_u32(1);
    let memory_var = Variable::from_u32(2);
    let helped_var = Variable::from_u32(3);
    builder.declare_var(cycles_var, types::I64);
    builder.declare_var(count_var, types::I32);
    builder.declare_var(memory_var, types::I8);
    builder.declare_var(helped_var, types::I8);

    let entry = builder.create_block();
    // exit(pc, instructions, cycles, memory, reason)
    let exit = builder.create_block();
    for ty in [types::I32, types::I32, types::I64, types::I8, types::I8] {
        builder.append_block_param(exit, ty);
    }
    let blocks: Vec<Block> = leaders.iter().map(|_| builder.create_block()).collect();
    let block_of = |index: usize| {
        leaders
            .iter()
            .position(|&leader| leader as usize == index)
            .map(|position| blocks[position])
    };
    builder.append_block_params_for_function_params(entry);
    builder.switch_to_block(entry);
    let registers = builder.block_params(entry)[0];
    let entry_index = builder.block_params(entry)[1];
    let batch_context = builder.block_params(entry)[2];
    let table = builder
        .ins()
        .load(pointer, trusted(), batch_context, CONTEXT_FAST);
    let limit = builder
        .ins()
        .load(types::I64, trusted(), batch_context, CONTEXT_CYCLE_LIMIT);
    let zero64 = builder.ins().iconst(types::I64, 0);
    let zero32 = builder.ins().iconst(types::I32, 0);
    let zero8 = builder.ins().iconst(types::I8, 0);
    builder.def_var(cycles_var, zero64);
    builder.def_var(count_var, zero32);
    builder.def_var(memory_var, zero8);
    builder.def_var(helped_var, zero8);
    let calls: Vec<_> = blocks
        .iter()
        .map(|&block| builder.func.dfg.block_call(block, &[]))
        .collect();
    // The default needs its own BlockCall: the SSA builder appends variable
    // arguments to each call, and a shared value list would be appended twice.
    let default = builder.func.dfg.block_call(blocks[0], &[]);
    let table_data = JumpTableData::new(default, &calls);
    let jump_table = builder.create_jump_table(table_data);
    builder.ins().br_table(entry_index, jump_table);

    let mut start = 0;
    while start < instructions.len() {
        // Basic block: from this leader to a control-flow instruction or the
        // next leader.
        let mut end = start + 1;
        while end < instructions.len()
            && !ends_block(instructions[end - 1].instruction)
            && block_of(end).is_none()
            && instructions[end].pc == instructions[end - 1].pc.wrapping_add(4)
        {
            end += 1;
        }
        let items = &instructions[start..end];
        let block_cycles: u64 = items.iter().map(|item| latency(item.instruction)).sum();
        let first_pc = items[0].pc;
        builder.switch_to_block(block_of(start).expect("basic blocks start at leaders"));
        let base_cycles = builder.use_var(cycles_var);
        let base_count = builder.use_var(count_var);
        let helped = builder.use_var(helped_var);
        let memory = builder.use_var(memory_var);
        let after = builder.ins().iadd_imm(base_cycles, block_cycles as i64);
        let over = builder.ins().icmp(IntCC::UnsignedGreaterThan, after, limit);
        let body = builder.create_block();
        let stop = builder.create_block();
        let leave = builder.ins().bor(over, helped);
        builder.ins().brif(leave, stop, &[], body, &[]);
        builder.switch_to_block(stop);
        let pc = builder.ins().iconst(types::I32, i64::from(first_pc));
        // `icmp` yields an i8 0/1: the budget flag when the block did not fit.
        builder
            .ins()
            .jump(exit, &[pc, base_count, base_cycles, memory, over]);
        builder.switch_to_block(body);

        let mut cycles = 0u64;
        let mut terminator = None;
        for (offset, item) in items.iter().enumerate() {
            let index = start + offset;
            let before_cycles = cycles;
            cycles += latency(item.instruction);
            if memory_access(item.instruction).is_some() {
                let join = builder.create_block();
                let slow = builder.create_block();
                let own_code = builder.create_block();
                emit_fast_memory(
                    &mut builder,
                    FastAccess {
                        registers,
                        batch_context,
                        table,
                        item: *item,
                        code_page,
                        slow,
                        join,
                        stop: own_code,
                    },
                );
                // A store changed this page: stop after it.
                builder.switch_to_block(own_code);
                let pc = builder
                    .ins()
                    .iconst(types::I32, i64::from(item.pc.wrapping_add(4)));
                let count = builder.ins().iadd_imm(base_count, offset as i64 + 1);
                let total = builder.ins().iadd_imm(base_cycles, cycles as i64);
                let one = builder.ins().iconst(types::I8, 1);
                let reason = builder.ins().iconst(types::I8, EXIT_OTHER);
                builder.ins().jump(exit, &[pc, count, total, one, reason]);

                builder.switch_to_block(slow);
                let memory_before = builder.use_var(memory_var);
                let index_value = builder.ins().iconst(types::I32, index as i64);
                let total = builder.ins().iadd_imm(base_cycles, cycles as i64);
                let total32 = builder.ins().ireduce(types::I32, total);
                let call = builder
                    .ins()
                    .call(memory_ref, &[batch_context, index_value, total32]);
                let status = builder.inst_results(call)[0];
                let resume = builder.create_block();
                let stopped = builder.create_block();
                builder.ins().brif(status, stopped, &[], resume, &[]);
                builder.switch_to_block(stopped);
                let is_after =
                    builder
                        .ins()
                        .icmp_imm(IntCC::Equal, status, i64::from(BATCH_STOP_AFTER));
                let pc_after = builder
                    .ins()
                    .iconst(types::I32, i64::from(item.pc.wrapping_add(4)));
                let pc_before = builder.ins().iconst(types::I32, i64::from(item.pc));
                let pc = builder.ins().select(is_after, pc_after, pc_before);
                let count_after = builder.ins().iadd_imm(base_count, offset as i64 + 1);
                let count_before = builder.ins().iadd_imm(base_count, offset as i64);
                let count = builder.ins().select(is_after, count_after, count_before);
                let cycles_before = builder.ins().iadd_imm(base_cycles, before_cycles as i64);
                let total = builder.ins().select(is_after, total, cycles_before);
                let one = builder.ins().iconst(types::I8, 1);
                let memory_now = builder.ins().select(is_after, one, memory_before);
                let reason = builder.ins().iconst(types::I8, EXIT_OTHER);
                builder
                    .ins()
                    .jump(exit, &[pc, count, total, memory_now, reason]);
                builder.switch_to_block(resume);
                let one = builder.ins().iconst(types::I8, 1);
                builder.def_var(helped_var, one);
                builder.ins().jump(join, &[]);
                builder.switch_to_block(join);
                let one = builder.ins().iconst(types::I8, 1);
                builder.def_var(memory_var, one);
            } else if offset + 1 == items.len() && ends_block(item.instruction) {
                terminator = Some(*item);
            } else {
                emit(&mut builder, registers, *item);
            }
        }
        let count = builder.ins().iadd_imm(base_count, items.len() as i64);
        let total = builder.ins().iadd_imm(base_cycles, block_cycles as i64);
        // Leave toward `target`: a direct jump to its basic block when it is
        // in the region, else an exit.
        let edge = |builder: &mut FunctionBuilder, target: u32| {
            let leader = instructions
                .iter()
                .position(|item| item.pc == target)
                .and_then(block_of);
            match leader {
                Some(block) => {
                    builder.def_var(count_var, count);
                    builder.def_var(cycles_var, total);
                    builder.ins().jump(block, &[]);
                }
                None => {
                    let pc = builder.ins().iconst(types::I32, i64::from(target));
                    let memory = builder.use_var(memory_var);
                    let reason = builder.ins().iconst(types::I8, EXIT_OTHER);
                    builder
                        .ins()
                        .jump(exit, &[pc, count, total, memory, reason]);
                }
            }
        };
        let last = items[items.len() - 1];
        let fall_through = last.pc.wrapping_add(4);
        match terminator.map(|item| item.instruction) {
            Some(Instruction::Beq { rs1, rs2, offset } | Instruction::Bne { rs1, rs2, offset }) => {
                let a = load(&mut builder, registers, rs1);
                let b = load(&mut builder, registers, rs2);
                let cc = if matches!(last.instruction, Instruction::Beq { .. }) {
                    IntCC::Equal
                } else {
                    IntCC::NotEqual
                };
                let condition = builder.ins().icmp(cc, a, b);
                let taken = builder.create_block();
                let not_taken = builder.create_block();
                builder.ins().brif(condition, taken, &[], not_taken, &[]);
                builder.switch_to_block(taken);
                edge(&mut builder, Cpu::branch_target(fall_through, offset));
                builder.switch_to_block(not_taken);
                edge(&mut builder, fall_through);
            }
            Some(Instruction::Jmp { offset } | Instruction::Jal { offset }) => {
                // JAL's link register write; the target is static.
                emit(&mut builder, registers, last);
                edge(&mut builder, Cpu::branch_target(fall_through, offset));
            }
            Some(_) => {
                // JR/JALR: dynamic target.
                let pc = emit(&mut builder, registers, last);
                let memory = builder.use_var(memory_var);
                let reason = builder.ins().iconst(types::I8, EXIT_OTHER);
                builder
                    .ins()
                    .jump(exit, &[pc, count, total, memory, reason]);
            }
            None => edge(&mut builder, fall_through),
        }
        start = end;
    }

    builder.switch_to_block(exit);
    let params = builder.block_params(exit).to_vec();
    builder.ins().store(
        trusted(),
        params[1],
        batch_context,
        CONTEXT_DONE_INSTRUCTIONS,
    );
    builder
        .ins()
        .store(trusted(), params[2], batch_context, CONTEXT_DONE_CYCLES);
    builder
        .ins()
        .store(trusted(), params[3], batch_context, CONTEXT_DONE_MEMORY);
    builder
        .ins()
        .store(trusted(), params[4], batch_context, CONTEXT_BUDGET_STOP);
    builder.ins().return_(&[params[0]]);
    builder.seal_all_blocks();
    builder.finalize();
    module
        .define_function(id, &mut context)
        .map_err(|e| e.to_string())?;
    let bytes = context.compiled_code().unwrap().code_buffer().len();
    Ok((id, bytes))
}

/// Define one tier and make it executable.
fn compile_native(
    module: &mut JITModule,
    tier: Tier,
    serial: usize,
    instructions: &[BlockInstruction],
) -> Result<(Native, usize), String> {
    let (id, bytes) = match tier {
        Tier::Strict => compile(module, serial, instructions)?,
        Tier::Batch => compile_batch(module, serial, instructions)?,
    };
    module.finalize_definitions().map_err(|e| e.to_string())?;
    let code = module.get_finalized_function(id);
    // SAFETY: each tier's declared host signature exactly matches NativeBlock
    // or NativeBatch. Ownership stays in JitEngine; callers can use these
    // pointers only until module reset.
    let native = unsafe {
        match tier {
            Tier::Strict => Native::Strict(std::mem::transmute::<*const u8, NativeBlock>(code)),
            Tier::Batch => Native::Batch(std::mem::transmute::<*const u8, NativeBatch>(code)),
        }
    };
    Ok((native, bytes))
}

/// Batch function: ALU/branch/multiply code inline, plain-memory accesses via
/// the batch helper. Observation and validation happen in Rust
/// before entry. Each early exit returns the PC of the executed prefix.
fn compile_batch(
    module: &mut JITModule,
    serial: usize,
    instructions: &[BlockInstruction],
) -> Result<(cranelift_module::FuncId, usize), String> {
    let mut context = module.make_context();
    let pointer = module.target_config().pointer_type();
    context.func.signature.params = vec![
        AbiParam::new(pointer),
        AbiParam::new(types::I32),
        AbiParam::new(pointer),
    ];
    context
        .func
        .signature
        .returns
        .push(AbiParam::new(types::I32));
    let mut memory_signature = module.make_signature();
    memory_signature.params = vec![
        AbiParam::new(pointer),
        AbiParam::new(types::I32),
        AbiParam::new(types::I32),
    ];
    memory_signature.returns.push(AbiParam::new(types::I32));
    let memory_id = module
        .declare_function("src32_batch_memory", Linkage::Import, &memory_signature)
        .map_err(|e| e.to_string())?;
    let id = module
        .declare_function(
            &format!("src32_batch_{serial}"),
            Linkage::Local,
            &context.func.signature,
        )
        .map_err(|e| e.to_string())?;
    let memory_ref = module.declare_func_in_func(memory_id, &mut context.func);
    let mut frontend = FunctionBuilderContext::new();
    let mut builder = FunctionBuilder::new(&mut context.func, &mut frontend);
    let entry = builder.create_block();
    let exit = builder.create_block();
    builder.append_block_param(exit, types::I32);
    builder.append_block_params_for_function_params(entry);
    builder.switch_to_block(entry);
    let registers = builder.block_params(entry)[0];
    let count = builder.block_params(entry)[1];
    let batch_context = builder.block_params(entry)[2];
    let mut cycles = 0;
    for (index, item) in instructions.iter().enumerate() {
        cycles += latency(item.instruction);
        let next_pc = if memory_access(item.instruction).is_some() {
            let join = builder.create_block();
            let index_value = builder.ins().iconst(types::I32, index as i64);
            let cycles_value = builder.ins().iconst(types::I32, cycles as i64);
            let call = builder
                .ins()
                .call(memory_ref, &[batch_context, index_value, cycles_value]);
            let status = builder.inst_results(call)[0];
            let resume = builder.create_block();
            let stopped = builder.create_block();
            builder.ins().brif(status, stopped, &[], resume, &[]);
            builder.switch_to_block(stopped);
            let after = builder
                .ins()
                .iconst(types::I32, i64::from(item.pc.wrapping_add(4)));
            let before = builder.ins().iconst(types::I32, i64::from(item.pc));
            let is_after =
                builder
                    .ins()
                    .icmp_imm(IntCC::Equal, status, i64::from(BATCH_STOP_AFTER));
            let stop_pc = builder.ins().select(is_after, after, before);
            builder.ins().jump(exit, &[stop_pc]);
            builder.switch_to_block(resume);
            builder.ins().jump(join, &[]);
            builder.switch_to_block(join);
            builder
                .ins()
                .iconst(types::I32, i64::from(item.pc.wrapping_add(4)))
        } else {
            emit(&mut builder, registers, *item)
        };
        if index + 1 == instructions.len() {
            builder.ins().jump(exit, &[next_pc]);
        } else {
            let next = builder.create_block();
            let more =
                builder
                    .ins()
                    .icmp_imm(IntCC::UnsignedGreaterThan, count, (index + 1) as i64);
            builder.ins().brif(more, next, &[], exit, &[next_pc]);
            builder.switch_to_block(next);
        }
    }
    builder.switch_to_block(exit);
    let pc = builder.block_params(exit)[0];
    builder.ins().return_(&[pc]);
    builder.seal_all_blocks();
    builder.finalize();
    module
        .define_function(id, &mut context)
        .map_err(|e| e.to_string())?;
    let bytes = context.compiled_code().unwrap().code_buffer().len();
    Ok((id, bytes))
}
