//! The WAX v2 writer of `tools/wax/wax.py` (`.wax` executables only).

use alloc::vec::Vec;

use crate::Result;

const HEADER_SIZE: u32 = 64;
const FLAG_PROTECTED: u16 = 2;
const PERM_X: u32 = 4;
/// Region 0 of a PROTECTED image is the user stack.
const MAX_PROTECTED_BLOCKS: usize = 7;
const CPU_RESERVED_BASE: u64 = 0xFFFF_0000;

pub struct Block<'a> {
    pub address: u32,
    pub data: &'a [u8],
    /// R/W/X mask, used in a PROTECTED image.
    pub perm: u32,
}

/// Packs `blocks` into an executable entered at `base + entry_offset`.
/// `protection` is (stack top, stack size) of a PROTECTED image.
pub fn pack(
    base: u32,
    entry_offset: u32,
    mut blocks: Vec<Block>,
    protection: Option<(u32, u32)>,
) -> Result<Vec<u8>> {
    blocks.sort_by_key(|b| (b.address, b.data, b.perm));
    if blocks.is_empty() {
        bail!("at least one data block is required");
    }
    let mut previous_end = 0u64;
    for block in &blocks {
        if block.data.is_empty() {
            bail!("block address and nonempty size must fit u32");
        }
        let end = block.address as u64 + block.data.len() as u64;
        if end > 1 << 32 {
            bail!("block address range wraps u32");
        }
        if (block.address as u64) < previous_end {
            bail!("overlapping blocks");
        }
        previous_end = end;
    }
    if base != blocks[0].address {
        bail!("base must equal the lowest WAX block address");
    }
    let Some(entry) = base.checked_add(entry_offset) else {
        bail!("entry address wraps u32");
    };
    let contains = |b: &Block| {
        b.address <= entry && (entry as u64) < b.address as u64 + b.data.len() as u64
    };
    if !blocks.iter().any(contains) {
        bail!("entry outside image blocks");
    }
    let mut entry_size = 12u32;
    if let Some((top, size)) = protection {
        if blocks.len() > MAX_PROTECTED_BLOCKS {
            bail!("protected WAX allows at most {MAX_PROTECTED_BLOCKS} blocks");
        }
        if size == 0 || size % 4 != 0 || top % 4 != 0 {
            bail!("protected stack top/size must be nonzero multiples of 4");
        }
        if top as u64 > CPU_RESERVED_BASE || size > top {
            bail!("protected stack lies outside user-addressable memory");
        }
        let stack_start = (top - size) as u64;
        for block in &blocks {
            let end = block.address as u64 + block.data.len() as u64;
            if block.perm == 0 || block.perm > 7 {
                bail!("protected block permission must be a nonzero R/W/X mask");
            }
            if stack_start < end && block.address < top {
                bail!("protected stack overlaps an image block");
            }
            if end > CPU_RESERVED_BASE {
                bail!("protected block reaches the CPU-reserved area");
            }
        }
        if !blocks.iter().any(|b| contains(b) && b.perm & PERM_X != 0) {
            bail!("protected entry must lie in an executable block");
        }
        entry_size = 16;
    }

    let table_size = blocks.len() as u32 * entry_size;
    let mut cursor = HEADER_SIZE + table_size;
    let mut offsets = Vec::with_capacity(blocks.len());
    for block in &blocks {
        cursor = (cursor + 3) & !3;
        offsets.push(cursor);
        cursor += block.data.len() as u32;
    }

    let mut out = Vec::with_capacity(cursor as usize);
    out.extend_from_slice(b"WAX\0");
    let flags = if protection.is_some() { FLAG_PROTECTED } else { 0 };
    // version, type (.wax), architecture (SRC32), flags
    for half in [2u16, 1, 1, flags] {
        out.extend_from_slice(&half.to_be_bytes());
    }
    let (stack_top, stack_size) = protection.unwrap_or((0, 0));
    // header size, base, entry, block table, count, entry size, debug, file size, stack
    for word in [
        HEADER_SIZE,
        base,
        entry_offset,
        HEADER_SIZE,
        blocks.len() as u32,
        entry_size,
        0,
        0,
        cursor,
        stack_top,
        stack_size,
        0,
        0,
    ] {
        out.extend_from_slice(&word.to_be_bytes());
    }
    for (block, &offset) in blocks.iter().zip(&offsets) {
        for word in [block.address, offset, block.data.len() as u32] {
            out.extend_from_slice(&word.to_be_bytes());
        }
        if protection.is_some() {
            out.extend_from_slice(&block.perm.to_be_bytes());
        }
    }
    for (block, &offset) in blocks.iter().zip(&offsets) {
        out.resize(offset as usize, 0);
        out.extend_from_slice(block.data);
    }
    Ok(out)
}
