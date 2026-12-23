//! Cranelift code generation for the native CPU JIT (see `cpu_jit.rs`).
use super::*;
use cranelift_codegen::ir::{
    AbiParam, Block, InstBuilder, JumpTableData, MemFlags, Value, condcodes::IntCC, types,
};
use cranelift_codegen::settings::{self, Configurable};
use cranelift_frontend::{FunctionBuilder, FunctionBuilderContext, Variable};
use cranelift_jit::{JITBuilder, JITModule};
use cranelift_module::{Linkage, Module};

pub(super) struct Backend(JITModule);

impl Backend {
    pub(super) fn new() -> Result<Self, String> {
        Self::create_module().map(Self)
    }

    /// # Safety
    /// No generated code is running, and none of its pointers is used again.
    pub(super) unsafe fn free(self) {
        unsafe { self.0.free_memory() };
    }

    /// Define one tier and make it executable.
    pub(super) fn compile_native(
        &mut self,
        tier: Tier,
        serial: usize,
        instructions: &[BlockInstruction],
    ) -> Result<(Native, usize), String> {
        define_native(&mut self.0, tier, serial, instructions)
    }

    /// Define a relaxed region (see `compile_region`) and make it executable.
    pub(super) fn compile_region(
        &mut self,
        serial: usize,
        instructions: &[BlockInstruction],
        leaders: &[u32],
        code_page: u32,
    ) -> Result<(NativeBatch, usize), String> {
        let module = &mut self.0;
        let (id, bytes) = compile_region(module, serial, instructions, leaders, code_page)?;
        module.finalize_definitions().map_err(|e| e.to_string())?;
        let code = module.get_finalized_function(id);
        // SAFETY: `compile_region` declares the NativeBatch signature; the
        // code lives until `free`, before which every entry is cleared.
        let function = unsafe { std::mem::transmute::<*const u8, NativeBatch>(code) };
        Ok((function, bytes))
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

fn define_native(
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
