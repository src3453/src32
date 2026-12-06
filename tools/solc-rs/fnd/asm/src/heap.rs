//! The global allocator of `/bin/asm`: size classes with a free list each over
//! `fnd_mem_alloc`. The first-fit heap of libfnd searches all blocks on every
//! allocation, which is quadratic for the strings the assembler makes per line
//! of a large input. Blocks are not split, merged or given back.

use core::alloc::{GlobalAlloc, Layout};
use core::cell::UnsafeCell;
use core::ptr::null_mut;

use fnd::sys::fnd_mem_alloc;

/// Classes of 8 bytes up to `SMALL`, then doubling.
const SMALL: usize = 256;
const CLASSES: usize = 56;
const CHUNK: usize = 0x10000;
const ALIGN: usize = 8;

struct State {
    free: [*mut u8; CLASSES],
    chunk: *mut u8,
    left: usize,
}

struct Heap(UnsafeCell<State>);

// A process of `asm` has one thread.
unsafe impl Sync for Heap {}

/// The class of a block and its size.
fn class_of(size: usize) -> (usize, usize) {
    if size <= SMALL {
        let bytes = (size.max(1) + 7) & !7;
        return (bytes / 8 - 1, bytes);
    }
    let (mut class, mut bytes) = (SMALL / 8, SMALL * 2);
    while bytes < size {
        bytes *= 2;
        class += 1;
    }
    (class, bytes)
}

unsafe impl GlobalAlloc for Heap {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        // Nothing in the assembler needs more than 8-byte alignment.
        if layout.align() > ALIGN || layout.size() > 0x200_0000 {
            return null_mut();
        }
        let (class, bytes) = class_of(layout.size());
        let state = unsafe { &mut *self.0.get() };
        let block = state.free[class];
        if !block.is_null() {
            state.free[class] = unsafe { block.cast::<*mut u8>().read() };
            return block;
        }
        if bytes > CHUNK / 4 {
            return unsafe { fnd_mem_alloc(bytes as u32) };
        }
        if bytes > state.left {
            state.chunk = unsafe { fnd_mem_alloc(CHUNK as u32) };
            state.left = if state.chunk.is_null() { 0 } else { CHUNK };
            if state.chunk.is_null() {
                return null_mut();
            }
        }
        let block = state.chunk;
        state.chunk = unsafe { block.add(bytes) };
        state.left -= bytes;
        block
    }

    unsafe fn dealloc(&self, block: *mut u8, layout: Layout) {
        let (class, _) = class_of(layout.size());
        let state = unsafe { &mut *self.0.get() };
        unsafe { block.cast::<*mut u8>().write(state.free[class]) };
        state.free[class] = block;
    }
}

#[global_allocator]
static HEAP: Heap = Heap(UnsafeCell::new(State {
    free: [null_mut(); CLASSES],
    chunk: null_mut(),
    left: 0,
}));
