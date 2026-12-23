//! `jit-relaxed` backend for wasm32: regions become WebAssembly modules that
//! the host page instantiates into the emulator's own function table, so a
//! region is called through an ordinary Rust function pointer.
use super::wasm_emit::{Layout, emit_region};
use super::*;
use crate::web_host;
use std::mem::offset_of;

pub(super) struct Backend {
    /// Table indices of the live regions, returned to the host on `free`.
    functions: Vec<u32>,
    layout: Layout,
}

impl Backend {
    pub(super) fn new() -> Result<Self, String> {
        let helper: unsafe extern "C" fn(*mut BatchContext, u32, u32) -> u32 = batch_memory;
        Ok(Self {
            functions: Vec::new(),
            layout: Layout {
                helper: helper as usize as u32,
                context_fast: offset_of!(BatchContext, fast) as u32,
                context_effectful: offset_of!(BatchContext, effectful) as u32,
                context_cycle_limit: offset_of!(BatchContext, cycle_limit) as u32,
                context_done_cycles: offset_of!(BatchContext, done_cycles) as u32,
                context_done_instructions: offset_of!(BatchContext, done_instructions) as u32,
                context_done_memory: offset_of!(BatchContext, done_memory) as u32,
                context_budget_stop: offset_of!(BatchContext, budget_stop) as u32,
                fast_tag: offset_of!(FastPage, tag) as u32,
                fast_flags: offset_of!(FastPage, flags) as u32,
                fast_host: offset_of!(FastPage, host) as u32,
                fast_generation: offset_of!(FastPage, generation) as u32,
                fast_physical: offset_of!(FastPage, physical) as u32,
            },
        })
    }

    /// # Safety
    /// No generated code is running, and none of its pointers is used again.
    pub(super) unsafe fn free(self) {
        for function in self.functions {
            web_host::jit_free(function);
        }
    }

    pub(super) fn compile_native(
        &mut self,
        _tier: Tier,
        _serial: usize,
        _instructions: &[BlockInstruction],
    ) -> Result<(Native, usize), String> {
        Err("the browser build only has jit-relaxed".into())
    }

    pub(super) fn compile_region(
        &mut self,
        _serial: usize,
        instructions: &[BlockInstruction],
        leaders: &[u32],
        code_page: u32,
    ) -> Result<(NativeBatch, usize), String> {
        let module = emit_region(instructions, leaders, code_page, &self.layout);
        let index = web_host::jit_compile(&module)
            .ok_or("the host could not instantiate the module")?;
        self.functions.push(index);
        // SAFETY: a wasm32 function pointer is a table index, and the module
        // exports exactly the `NativeBatch` signature. The slot stays filled
        // until `free`, before which every entry is cleared.
        let function = unsafe { std::mem::transmute::<usize, NativeBatch>(index as usize) };
        Ok((function, module.len()))
    }
}
