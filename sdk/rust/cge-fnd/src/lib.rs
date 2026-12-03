//! CGE の Foundation 用プラットフォーム層（doc/spec_CGE.md §4.2）。
//! `/dev/sgc`、`/dev/fb0`、`/dev/input` の呼び出しを Rust の型で包む。エンジン本体（`cge`）はここに依存しない。
#![no_std]

extern crate alloc;

pub mod player;

use cge::sprite::{ENTRY_BYTES, SpriteTable};
use fnd::{Result, check, sys};

const OP_SGC_SPRITE_INIT: u32 = 0x1204;
const OP_SGC_SAT_WRITE: u32 = 0x1205;
const OP_SGC_PATTERN_WRITE: u32 = 0x1206;
const OP_SGC_SET_RESOLUTION: u32 = 0x1207;
const OP_FB_SET_FORMAT: u32 = 0x1101;
const OP_FB_CLUT_WRITE: u32 = 0x1103;
const OP_SGC_SET_OUTPUT: u32 = 0x1201;
const OP_ST_SEEK: u32 = 0x0003;
const OP_FB_WAIT_VSYNC: u32 = 0x1104;
const OP_ST_WRITE: u32 = 0x0002;
const OP_INPUT_GET_STATE: u32 = 0x1500;
const OP_INPUT_GRAB: u32 = 0x1501;
const OP_VPU_GET_STATUS: u32 = 0x1600;
const OP_VPU_SET_OUTPUT: u32 = 0x1601;
const OP_VPU_RESET: u32 = 0x1602;
const OP_VPU_WAIT_IDLE: u32 = 0x1603;
const OP_VPU_SET_RESOLUTION: u32 = 0x1604;
const VPU_SUBMIT_WORDS: usize = 4096 / 4;
pub const INPUT_STATE_BYTES: usize = 352;
const FOREVER: u32 = 0xFFFF_FFFF;
const SGC_FIFO_WORDS: usize = 256;
pub const SGC_OP_SET_COLOR: u32 = 0x0100_0000;
pub const SGC_OP_RECT: u32 = 0x1100_0000;
pub const SGC_OP_SCREEN_FILL: u32 = 0x1400_0000;
/// SAT の 1 回の書き込みで送れる最大のエントリ数（IPC のデータは 4096 byte まで）。
pub const SAT_WRITE_MAX: usize = 4096 / ENTRY_BYTES;

#[repr(C)]
#[derive(Default)]
struct Msg {
    op: u32,
    flags: u32,
    a0: u32,
    a1: u32,
    a2: u32,
    a3: u32,
    buf: u32,
    len: u32,
}

unsafe extern "C" {
    fn fnd_call(
        h: u32,
        op: u32,
        args: *const u32,
        data: *const u8,
        len: u32,
        resp: *mut u8,
        cap: u32,
        rep: *mut Msg,
    ) -> i32;
}

/// ストリーム 1 つ。閉じるのは `Drop`。
struct Device(sys::fnd_handle);

impl Device {
    fn open(path: &core::ffi::CStr, flags: u32) -> Result<Device> {
        let mut h = 0;
        check(unsafe { sys::fnd_file_open(path.as_ptr(), flags, 0xFFFF_FFFF, &mut h) })?;
        Ok(Device(h))
    }

    fn call(&self, op: u32, args: [u32; 4], data: &[u8], resp: &mut [u8]) -> Result<Msg> {
        let mut rep = Msg::default();
        check(unsafe {
            fnd_call(
                self.0,
                op,
                args.as_ptr(),
                data.as_ptr(),
                data.len() as u32,
                resp.as_mut_ptr(),
                resp.len() as u32,
                &mut rep,
            )
        })?;
        Ok(rep)
    }
}

impl Drop for Device {
    fn drop(&mut self) {
        unsafe { sys::fnd_close(self.0) };
    }
}

/// `/dev/sgc`（スプライトと 2D コマンド）。WRITE で開く。
pub struct Sgc {
    dev: Device,
}

impl Sgc {
    pub fn open() -> Result<Sgc> {
        Ok(Sgc { dev: Device::open(c"/dev/sgc", sys::FND_OPEN_READ | sys::FND_OPEN_WRITE)? })
    }

    /// SAT を置いてパターン領域の大きさ（byte）を返す。`count` は 1〜256。
    pub fn sprite_init(&self, count: u32) -> Result<u32> {
        Ok(self.dev.call(OP_SGC_SPRITE_INIT, [count, 0, 0, 0], &[], &mut [])?.a0)
    }

    pub fn sat_write(&self, first: usize, entries: &[u8]) -> Result<()> {
        self.dev.call(OP_SGC_SAT_WRITE, [first as u32, 0, 0, 0], entries, &mut []).map(|_| ())
    }

    /// `offset` はパターン領域の先頭からの byte 数。
    pub fn pattern_write(&self, offset: u32, data: &[u8]) -> Result<()> {
        self.dev.call(OP_SGC_PATTERN_WRITE, [offset, 0, 0, 0], data, &mut []).map(|_| ())
    }

    /// 出力 GP 0〜7（大きいほど手前）。
    pub fn set_output(&self, gp: u32) -> Result<()> {
        self.dev.call(OP_SGC_SET_OUTPUT, [gp, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    pub fn set_resolution(&self, high: bool) -> Result<()> {
        self.dev.call(OP_SGC_SET_RESOLUTION, [high as u32, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    /// 変わったスプライトだけを書く。1 回の呼び出しに入らない区間は分けて送る。
    pub fn flush(&self, table: &mut SpriteTable) -> Result<()> {
        table.flush(|first, bytes| {
            let mut done = 0;
            while done < bytes.len() {
                let n = (bytes.len() - done).min(SAT_WRITE_MAX * ENTRY_BYTES);
                self.sat_write(first + done / ENTRY_BYTES, &bytes[done..done + n])?;
                done += n;
            }
            Ok(())
        })
    }

    /// FIFO のコマンド語を投入する（C の `fnd_sgc_submit` と同じく、語のままカーネルへ渡す）。空きがなければ待たずに `Ok(送れた語数)`。
    pub fn submit(&self, words: &[u32]) -> Result<usize> {
        let mut sent = 0;
        while sent < words.len() {
            let n = (words.len() - sent).min(SGC_FIFO_WORDS);
            let mut bytes = [0u8; SGC_FIFO_WORDS * 4];
            for (i, w) in words[sent..sent + n].iter().enumerate() {
                bytes[i * 4..i * 4 + 4].copy_from_slice(&w.to_ne_bytes());
            }
            match self.dev.call(OP_ST_WRITE, [0; 4], &bytes[..n * 4], &mut []) {
                Ok(rep) => {
                    let got = rep.a0 as usize / 4;
                    sent += got;
                    if got < n {
                        break;
                    }
                }
                Err(fnd::Error(-9)) if sent > 0 => break, // WOULD_BLOCK
                Err(e) => return Err(e),
            }
        }
        Ok(sent)
    }
}

/// `/dev/fb0`（背景ビットマップ、CLUT、VSync 待ち）。
pub struct Frame {
    dev: Device,
}

impl Frame {
    pub fn open() -> Result<Frame> {
        Ok(Frame { dev: Device::open(c"/dev/fb0", sys::FND_OPEN_WRITE)? })
    }

    /// 320×240 の RGB555 ビットマップにする（位置は 0 に戻る）。
    pub fn set_format_rgb555(&self) -> Result<()> {
        self.dev.call(OP_FB_SET_FORMAT, [1, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    /// 画素の書き込み位置（byte、先頭から）。
    pub fn seek(&self, offset: u32) -> Result<()> {
        self.dev.call(OP_ST_SEEK, [0, 0, offset, 0], &[], &mut []).map(|_| ())
    }

    /// 現在の位置へ画素を書く。1 回は 4096 byte まで。
    pub fn write(&self, pixels: &[u8]) -> Result<()> {
        self.dev.call(OP_ST_WRITE, [0; 4], pixels, &mut []).map(|_| ())
    }

    /// `rgb` は 3 byte × 色数。
    pub fn clut_write(&self, first: u32, rgb: &[u8]) -> Result<()> {
        self.dev.call(OP_FB_CLUT_WRITE, [first, (rgb.len() / 3) as u32, 0, 0], rgb, &mut []).map(|_| ())
    }

    /// 通し番号が `last` と違うものになるまで待つ（落としたフレームの数は差で分かる）。
    pub fn wait_vsync(&self, last: u32) -> Result<u32> {
        Ok(self.dev.call(OP_FB_WAIT_VSYNC, [last, FOREVER, 0, 0], &[], &mut [])?.a0)
    }

    /// 待たずに現在の通し番号を読む（`last` と必ず違う値を渡す方法はないので、`last - 1` で呼ぶ）。
    pub fn vsync_now(&self, last: u32) -> Result<u32> {
        Ok(self.dev.call(OP_FB_WAIT_VSYNC, [last.wrapping_sub(1), 0, 0, 0], &[], &mut [])?.a0)
    }
}

/// `/dev/input`（状態の取得だけ。フィールドの意味は `foundation/include/foundation/input.h`）。
pub struct Input {
    dev: Device,
}

impl Input {
    pub fn open() -> Result<Input> {
        Ok(Input { dev: Device::open(c"/dev/input", sys::FND_OPEN_READ)? })
    }

    pub fn grab(&self, on: bool) -> Result<()> {
        self.dev.call(OP_INPUT_GRAB, [on as u32, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    pub fn state(&self, out: &mut [u8; INPUT_STATE_BYTES]) -> Result<()> {
        self.dev.call(OP_INPUT_GET_STATE, [0; 4], &[], out).map(|_| ())
    }
}

/// VPU の状態（`VPU_GET_STATUS` の `a0`〜`a2`）。
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct VpuStatus {
    pub status: u32,
    pub fifo_level: u32,
    pub fifo_capacity: u32,
}

/// `/dev/vpu`（3D コマンド FIFO）。WRITE で開く。
pub struct Vpu {
    dev: Device,
}

impl Vpu {
    pub fn open() -> Result<Vpu> {
        Ok(Vpu { dev: Device::open(c"/dev/vpu", sys::FND_OPEN_READ | sys::FND_OPEN_WRITE)? })
    }

    pub fn status(&self, clear: u32) -> Result<VpuStatus> {
        let rep = self.dev.call(OP_VPU_GET_STATUS, [clear, 0, 0, 0], &[], &mut [])?;
        Ok(VpuStatus { status: rep.a0, fifo_level: rep.a1, fifo_capacity: rep.a2 })
    }

    pub fn set_output(&self, gp: u32) -> Result<()> {
        self.dev.call(OP_VPU_SET_OUTPUT, [gp, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    pub fn reset(&self) -> Result<()> {
        self.dev.call(OP_VPU_RESET, [0; 4], &[], &mut []).map(|_| ())
    }

    /// 1 tick の粒度で待つ。`timeout` は tick。
    pub fn wait_idle(&self, timeout: u32) -> Result<()> {
        self.dev.call(OP_VPU_WAIT_IDLE, [0, timeout, 0, 0], &[], &mut []).map(|_| ())
    }

    pub fn set_resolution(&self, high: bool) -> Result<()> {
        self.dev.call(OP_VPU_SET_RESOLUTION, [high as u32, 0, 0, 0], &[], &mut []).map(|_| ())
    }

    /// コマンド語を投入する。短い結果はコマンドの境界で止まるので、返り値の
    /// 語数から再開できる。FIFO が満杯なら 0 を返す（待たない）。
    pub fn submit(&self, words: &[u32]) -> Result<usize> {
        let mut sent = 0;
        while sent < words.len() {
            // The driver parses each call from a command header, so only split
            // between commands. A command larger than one IPC message (4096
            // bytes) cannot be sent with this API.
            let mut end = sent;
            while end < words.len() {
                let len = 1 + (words[end] & 0x00FF_FFFF) as usize;
                if end + len > words.len() { return Err(fnd::Error::BAD_ARG); }
                if end + len - sent > VPU_SUBMIT_WORDS { break; }
                end += len;
            }
            if end == sent { return Err(fnd::Error::BAD_ARG); }
            let n = end - sent;
            let mut bytes = [0u8; VPU_SUBMIT_WORDS * 4];
            for (i, w) in words[sent..sent + n].iter().enumerate() {
                bytes[i * 4..i * 4 + 4].copy_from_slice(&w.to_ne_bytes());
            }
            match self.dev.call(OP_ST_WRITE, [0; 4], &bytes[..n * 4], &mut []) {
                Ok(rep) => {
                    let got = (rep.a0 as usize / 4).min(n);
                    sent += got;
                    if got < n { break; }
                }
                Err(fnd::Error(-9)) => break, // WOULD_BLOCK
                Err(e) => return Err(e),
            }
        }
        Ok(sent)
    }
}
