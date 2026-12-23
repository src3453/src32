//! Functions the page (`web/www/worker.js`) provides to the wasm32 build,
//! imported from the module `cpt32`. Everything is synchronous.

mod imports {
    #[link(wasm_import_module = "cpt32")]
    unsafe extern "C" {
        pub fn now_ms() -> f64;
        pub fn unix_ms() -> f64;
        pub fn random() -> u32;
        pub fn jit_compile(module: *const u8, len: usize) -> u32;
        pub fn jit_free(index: u32);
        pub fn gpu_available() -> u32;
        pub fn gpu_command(words: *const u32, count: usize, data: *const u8, len: usize);
        pub fn gpu_read(surface: u32, out: *mut u8, len: usize) -> u32;
        pub fn disk_read(slot: u32, offset: f64, out: *mut u8, len: usize) -> u32;
        pub fn disk_write(slot: u32, offset: f64, data: *const u8, len: usize) -> u32;
    }
}

/// Monotonic milliseconds.
pub fn now_ms() -> f64 {
    unsafe { imports::now_ms() }
}

/// Time since the Unix epoch.
pub fn unix_time() -> std::time::Duration {
    std::time::Duration::from_secs_f64(unsafe { imports::unix_ms() }.max(0.0) / 1000.0)
}

/// 32 bits from the host's cryptographic random source.
pub fn random() -> u32 {
    unsafe { imports::random() }
}

/// Instantiate a region module and put its export into the function table.
/// Returns the table index.
pub fn jit_compile(module: &[u8]) -> Option<u32> {
    let index = unsafe { imports::jit_compile(module.as_ptr(), module.len()) };
    (index != 0).then_some(index)
}

pub fn jit_free(index: u32) {
    unsafe { imports::jit_free(index) }
}

/// Whether the page has a WebGPU device this build can wait for.
pub fn gpu_available() -> bool {
    unsafe { imports::gpu_available() != 0 }
}

/// Queue one command for the GPU worker (layout: `devices/vpu/wgsl_web.rs`).
/// The page copies both slices before it returns.
pub fn gpu_command(words: &[u32], data: &[u8]) {
    unsafe { imports::gpu_command(words.as_ptr(), words.len(), data.as_ptr(), data.len()) }
}

/// Wait for the queued commands and copy a surface back. False if the device
/// was lost.
pub fn gpu_read(surface: u32, out: &mut [u8]) -> bool {
    unsafe { imports::gpu_read(surface, out.as_mut_ptr(), out.len()) != 0 }
}

/// Read a disk image the page holds. False on a host error.
pub fn disk_read(slot: u32, offset: u64, out: &mut [u8]) -> bool {
    unsafe { imports::disk_read(slot, offset as f64, out.as_mut_ptr(), out.len()) != 0 }
}

pub fn disk_write(slot: u32, offset: u64, data: &[u8]) -> bool {
    unsafe { imports::disk_write(slot, offset as f64, data.as_ptr(), data.len()) != 0 }
}
