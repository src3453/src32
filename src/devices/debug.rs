//! Read-only data for the debug GUI: command logs and CPU-side images.
//! Nothing here is visible to the guest.

use std::collections::VecDeque;

/// Commands a log keeps before the oldest is dropped.
pub const COMMAND_LOG_CAPACITY: usize = 1024;
/// Words kept per command (texture and shader uploads are truncated).
pub const COMMAND_LOG_WORDS: usize = 40;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CommandRecord {
    /// Position in the stream since capture was enabled.
    pub seq: u64,
    pub opcode: u8,
    /// Header and payload, at most `COMMAND_LOG_WORDS`.
    pub words: Vec<u32>,
    pub total_words: usize,
    /// The command raised no new error.
    pub ok: bool,
}

#[derive(Debug, Default)]
pub struct CommandLog {
    entries: VecDeque<CommandRecord>,
    next_seq: u64,
}

impl CommandLog {
    pub fn push(&mut self, opcode: u8, words: &[u32], ok: bool) {
        if self.entries.len() == COMMAND_LOG_CAPACITY {
            self.entries.pop_front();
        }
        self.entries.push_back(CommandRecord {
            seq: self.next_seq,
            opcode,
            words: words[..words.len().min(COMMAND_LOG_WORDS)].to_vec(),
            total_words: words.len(),
            ok,
        });
        self.next_seq += 1;
    }

    pub fn mark_last_failed(&mut self) {
        if let Some(entry) = self.entries.back_mut() {
            entry.ok = false;
        }
    }

    pub fn entries(&self) -> &VecDeque<CommandRecord> {
        &self.entries
    }

    pub fn clear(&mut self) {
        self.entries.clear();
    }

    /// Commands since capture was enabled, including dropped ones.
    pub fn total(&self) -> u64 {
        self.next_seq
    }
}

/// Tightly packed RGBA8888.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct DebugImage {
    pub width: usize,
    pub height: usize,
    pub rgba: Vec<u8>,
}

impl DebugImage {
    pub fn new(width: usize, height: usize) -> Self {
        Self {
            width,
            height,
            rgba: vec![0; width * height * 4],
        }
    }

    pub fn put(&mut self, x: usize, y: usize, pixel: [u8; 4]) {
        let at = (y * self.width + x) * 4;
        self.rgba[at..at + 4].copy_from_slice(&pixel);
    }

    pub fn pixel(&self, x: usize, y: usize) -> [u8; 4] {
        let at = (y * self.width + x) * 4;
        self.rgba[at..at + 4].try_into().expect("four bytes")
    }

    /// RGBA8888 rows `stride` bytes apart starting at `base`. `None` when the
    /// surface does not fit in `memory`.
    pub fn from_surface(
        memory: &[u8],
        base: usize,
        width: usize,
        height: usize,
        stride: usize,
    ) -> Option<Self> {
        let row = width.checked_mul(4)?;
        if width == 0 || height == 0 || stride < row {
            return None;
        }
        let end = (height - 1)
            .checked_mul(stride)?
            .checked_add(base)?
            .checked_add(row)?;
        if end > memory.len() {
            return None;
        }
        let mut image = Self::new(width, height);
        for y in 0..height {
            let from = base + y * stride;
            image.rgba[y * row..(y + 1) * row].copy_from_slice(&memory[from..from + row]);
        }
        Some(image)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn log_truncates_and_drops_the_oldest() {
        let mut log = CommandLog::default();
        for i in 0..COMMAND_LOG_CAPACITY + 2 {
            log.push(1, &[i as u32; COMMAND_LOG_WORDS + 1], true);
        }
        assert_eq!(log.entries().len(), COMMAND_LOG_CAPACITY);
        assert_eq!(log.entries()[0].seq, 2);
        assert_eq!(log.entries()[0].words.len(), COMMAND_LOG_WORDS);
        assert_eq!(log.entries()[0].total_words, COMMAND_LOG_WORDS + 1);
    }

    #[test]
    fn surface_images_check_bounds() {
        let memory: Vec<u8> = (0..32).collect();
        let image = DebugImage::from_surface(&memory, 4, 1, 2, 8).unwrap();
        assert_eq!(image.rgba, [4, 5, 6, 7, 12, 13, 14, 15]);
        assert!(DebugImage::from_surface(&memory, 28, 1, 2, 4).is_none());
        assert!(DebugImage::from_surface(&memory, 0, 2, 1, 4).is_none());
    }
}
