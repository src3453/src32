//! Raw disk image file behind a cache and an I/O thread.
//!
//! The IDC moves one 512-byte sector at a time on the emulation thread. When
//! the image is on a slow path (a WSL or network share costs hundreds of
//! microseconds per call, whatever its size), a call per sector is slower than
//! the emulated drive and stalls the whole emulator. Here a thread reads whole
//! blocks ahead of the guest, normally within the emulated seek latency, and
//! writes adjacent sectors together.
//!
//! None of this is visible to the guest: a sector that is not cached yet is
//! waited for, and the IDC calls [`HostImage::flush`] before it ends a WRITE.

use std::collections::HashSet;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::ops::Range;
use std::sync::mpsc::{Receiver, Sender, channel};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

use super::block_cache::{BlockCache, CacheStrategy};
use super::stats::{CacheCounters, Durations, HostImageStats};

const BLOCK_SIZE: usize = 64 * 1024;
/// Blocks requested ahead of the one the guest is reading. Kept small: a miss
/// elsewhere has to wait for the requests already queued.
const READ_AHEAD_BLOCKS: u64 = 4;
/// Adjacent written bytes that are handed to the I/O thread at once.
const WRITE_BATCH: usize = 64 * 1024;

struct WriteRun {
    offset: u64,
    data: Vec<u8>,
    /// What `data` replaces, to undo a write that failed part way.
    original: Vec<u8>,
}

enum Request {
    Read {
        block: u64,
        length: usize,
    },
    Write(WriteRun),
    /// Report the first write error since the last flush.
    Flush,
}

enum Reply {
    /// Block, its data, and how long the file took.
    Read(u64, io::Result<Vec<u8>>, Duration),
    /// First write error, and how long the writes took.
    Flushed(io::Result<()>, Durations),
}

/// `cache_size_mib` and `cache_strategy` of a configured disk.
#[derive(Clone, Copy, Debug)]
pub(super) struct CacheConfig {
    pub(super) size_mib: usize,
    pub(super) strategy: CacheStrategy,
}

impl CacheConfig {
    pub(super) const MAX_SIZE_MIB: usize = 65_536;
}

impl Default for CacheConfig {
    fn default() -> Self {
        Self {
            size_mib: 64,
            strategy: CacheStrategy::default(),
        }
    }
}

pub(super) struct HostImage {
    length: u64,
    cache: BlockCache,
    /// Requested blocks whose reply has not been taken.
    in_flight: HashSet<u64>,
    /// Range of the last `prefetch`, to notice sequential access.
    last_range: Range<u64>,
    /// Written sectors not handed to the I/O thread yet.
    pending: Option<WriteRun>,
    /// Whether a write was handed over since the last flush.
    unflushed: bool,
    /// The block the running command counted last.
    counted: Option<u64>,
    counters: CacheCounters,
    /// `BlockCache::evictions` when the statistics were reset.
    evictions_before: u64,
    reads: Durations,
    writes: Durations,
    stalls: Durations,
    requests: Option<Sender<Request>>,
    replies: Receiver<Reply>,
    thread: Option<JoinHandle<()>>,
}

fn worker_gone() -> io::Error {
    io::Error::other("the disk image I/O thread stopped")
}

fn read_block(file: &mut File, block: u64, length: usize) -> io::Result<Vec<u8>> {
    let mut data = vec![0; length];
    file.seek(SeekFrom::Start(block * BLOCK_SIZE as u64))?;
    file.read_exact(&mut data)?;
    Ok(data)
}

fn write_run(file: &mut File, run: &WriteRun) -> io::Result<()> {
    let mut put = |data: &[u8]| {
        file.seek(SeekFrom::Start(run.offset))?;
        file.write_all(data)?;
        file.flush()
    };
    put(&run.data).map_err(|error| match put(&run.original) {
        Ok(()) => error,
        Err(rollback) => io::Error::new(
            error.kind(),
            format!("{error}; restoring the uncommitted sectors failed: {rollback}"),
        ),
    })
}

/// Serves requests in order, so a read queued after a write sees its data.
fn serve(mut file: File, requests: Receiver<Request>, replies: Sender<Reply>) {
    let mut failure = None;
    let mut writes = Durations::default();
    for request in requests {
        let reply = match request {
            Request::Read { block, length } => {
                let start = Instant::now();
                let result = read_block(&mut file, block, length);
                Reply::Read(block, result, start.elapsed())
            }
            Request::Write(run) => {
                // Nothing after a failed write of the same command is written.
                if failure.is_none() {
                    let start = Instant::now();
                    failure = write_run(&mut file, &run).err();
                    writes.add(start.elapsed().as_secs_f64());
                }
                continue;
            }
            Request::Flush => Reply::Flushed(
                failure.take().map_or(Ok(()), Err),
                std::mem::take(&mut writes),
            ),
        };
        if replies.send(reply).is_err() {
            return;
        }
    }
}

impl HostImage {
    /// `length` is the image length found at load time; the image never grows.
    pub(super) fn new(file: File, length: u64, cache: CacheConfig) -> io::Result<Self> {
        let (requests, request_queue) = channel();
        let (reply_queue, replies) = channel();
        let thread = thread::Builder::new()
            .name("idc-image-io".into())
            .spawn(move || serve(file, request_queue, reply_queue))?;
        Ok(Self {
            length,
            cache: BlockCache::new(cache.strategy, cache.size_mib * ((1 << 20) / BLOCK_SIZE)),
            in_flight: HashSet::new(),
            last_range: 0..0,
            pending: None,
            unflushed: false,
            counted: None,
            counters: CacheCounters::default(),
            evictions_before: 0,
            reads: Durations::default(),
            writes: Durations::default(),
            stalls: Durations::default(),
            requests: Some(requests),
            replies,
            thread: Some(thread),
        })
    }

    /// A new command starts: the blocks it uses count anew.
    pub(super) fn begin_command(&mut self) {
        self.counted = None;
    }

    pub(super) fn stats(&self) -> HostImageStats {
        HostImageStats {
            strategy: self.cache.strategy().name(),
            cached_bytes: (self.cache.len() * BLOCK_SIZE) as u64,
            capacity_bytes: (self.cache.capacity() * BLOCK_SIZE) as u64,
            cache: CacheCounters {
                evictions: self.cache.evictions() - self.evictions_before,
                ..self.counters
            },
            reads: self.reads,
            writes: self.writes,
            stalls: self.stalls,
        }
    }

    pub(super) fn reset_stats(&mut self) {
        self.counters = CacheCounters::default();
        self.evictions_before = self.cache.evictions();
        self.reads = Durations::default();
        self.writes = Durations::default();
        self.stalls = Durations::default();
    }

    fn send(&self, request: Request) -> io::Result<()> {
        self.requests
            .as_ref()
            .ok_or_else(worker_gone)?
            .send(request)
            .map_err(|_| worker_gone())
    }

    fn request_block(&mut self, block: u64) -> io::Result<()> {
        if self.cache.contains(block) || self.in_flight.contains(&block) {
            return Ok(());
        }
        let start = block * BLOCK_SIZE as u64;
        let length = self.length.saturating_sub(start).min(BLOCK_SIZE as u64) as usize;
        self.send(Request::Read { block, length })?;
        self.in_flight.insert(block);
        Ok(())
    }

    /// Start reading the blocks of `range` that the guest reaches first, and
    /// blocks past its end when it continues the previous range.
    /// Errors are left for the access that needs the block.
    pub(super) fn prefetch(&mut self, range: Range<u64>) {
        let sequential = (self.last_range.start..=self.last_range.end).contains(&range.start);
        let ahead = if sequential {
            READ_AHEAD_BLOCKS * BLOCK_SIZE as u64
        } else {
            0
        };
        let end = range.end.saturating_add(ahead).min(self.length);
        self.last_range = range.clone();
        if range.start >= end {
            return;
        }
        let first = range.start / BLOCK_SIZE as u64;
        let last = (end - 1) / BLOCK_SIZE as u64;
        for block in first..=last.min(first + READ_AHEAD_BLOCKS) {
            if self.request_block(block).is_err() {
                return;
            }
        }
    }

    /// Store a block that the I/O thread read.
    fn take_block(
        &mut self,
        block: u64,
        result: io::Result<Vec<u8>>,
        time: Duration,
    ) -> io::Result<()> {
        self.in_flight.remove(&block);
        self.reads.add(time.as_secs_f64());
        self.cache.insert(block, result?);
        Ok(())
    }

    /// The cached block, waiting for the I/O thread if it is not there yet.
    fn block(&mut self, block: u64) -> io::Result<&mut Vec<u8>> {
        // Blocks that are ready are taken first: they need no waiting.
        while !self.cache.contains(block) {
            let Ok(Reply::Read(index, result, time)) = self.replies.try_recv() else {
                break;
            };
            let result = self.take_block(index, result, time);
            if index == block {
                result?;
            }
        }
        let ready = self.cache.contains(block);
        if self.counted != Some(block) {
            self.counted = Some(block);
            let counter = match (ready, self.cache.was_used(block)) {
                (false, _) => &mut self.counters.waited,
                (true, false) => &mut self.counters.read_ahead,
                (true, true) => &mut self.counters.hits,
            };
            *counter += 1;
        }
        if !ready {
            let start = Instant::now();
            let result = self.wait_for_block(block);
            self.stalls.add(start.elapsed().as_secs_f64());
            result?;
        }
        Ok(self.cache.get(block).expect("cached above"))
    }

    fn wait_for_block(&mut self, block: u64) -> io::Result<()> {
        while !self.cache.contains(block) {
            // A write still held back here must reach the file before a read.
            self.submit_pending()?;
            self.request_block(block)?;
            match self.replies.recv().map_err(|_| worker_gone())? {
                Reply::Read(index, result, time) => {
                    let result = self.take_block(index, result, time);
                    if index == block {
                        result?;
                    }
                }
                Reply::Flushed(..) => unreachable!("flush takes its own reply"),
            }
        }
        Ok(())
    }

    /// The accesses below stay inside one block: they are sector-aligned and at
    /// most one sector long.
    fn locate(offset: u64, length: usize) -> (u64, Range<usize>) {
        let start = (offset % BLOCK_SIZE as u64) as usize;
        (offset / BLOCK_SIZE as u64, start..start + length)
    }

    pub(super) fn read(&mut self, offset: u64, buffer: &mut [u8]) -> io::Result<()> {
        let (block, range) = Self::locate(offset, buffer.len());
        let data = self.block(block)?.get(range);
        buffer.copy_from_slice(data.ok_or(io::ErrorKind::UnexpectedEof)?);
        Ok(())
    }

    /// Later reads see the data at once; the file has it after `flush`.
    pub(super) fn write(&mut self, offset: u64, data: &[u8]) -> io::Result<()> {
        let (block, range) = Self::locate(offset, data.len());
        let cached = self.block(block)?.get_mut(range);
        let cached = cached.ok_or(io::ErrorKind::UnexpectedEof)?;
        let original = cached.to_vec();
        cached.copy_from_slice(data);
        match &mut self.pending {
            Some(run) if run.offset + run.data.len() as u64 == offset => {
                run.data.extend_from_slice(data);
                run.original.extend_from_slice(&original);
            }
            _ => {
                self.submit_pending()?;
                self.pending = Some(WriteRun {
                    offset,
                    data: data.to_vec(),
                    original,
                });
            }
        }
        if self
            .pending
            .as_ref()
            .is_some_and(|run| run.data.len() >= WRITE_BATCH)
        {
            self.submit_pending()?;
        }
        Ok(())
    }

    fn submit_pending(&mut self) -> io::Result<()> {
        if let Some(run) = self.pending.take() {
            self.unflushed = true;
            self.send(Request::Write(run))?;
        }
        Ok(())
    }

    /// Wait until every write so far is in the file. After an error the cache
    /// is dropped, because it holds data that the file does not.
    pub(super) fn flush(&mut self) -> io::Result<()> {
        self.submit_pending()?;
        if !self.unflushed {
            return Ok(());
        }
        self.unflushed = false;
        self.send(Request::Flush)?;
        let start = Instant::now();
        let result = loop {
            match self.replies.recv().map_err(|_| worker_gone())? {
                Reply::Read(index, result, time) => {
                    // A failed read ahead is retried by the access.
                    let _ = self.take_block(index, result, time);
                }
                Reply::Flushed(result, writes) => {
                    self.writes.merge(&writes);
                    break result;
                }
            }
        };
        self.stalls.add(start.elapsed().as_secs_f64());
        if result.is_err() {
            self.cache.clear();
        }
        result
    }
}

impl Drop for HostImage {
    fn drop(&mut self) {
        // Sectors committed by a command that is still running.
        if let Err(error) = self.flush() {
            tracing::warn!(%error, "IDC: writing the disk image failed");
        }
        self.requests = None;
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs::{self, OpenOptions};
    use std::path::PathBuf;

    const SECTOR: usize = 512;

    fn pattern(length: usize) -> Vec<u8> {
        (0..length as u32)
            .map(|index| (index.wrapping_mul(2_654_435_761) >> 13) as u8)
            .collect()
    }

    fn image(name: &str, data: &[u8], writable: bool) -> (PathBuf, HostImage) {
        let path =
            std::env::temp_dir().join(format!("cpt32-host-image-{}-{name}", std::process::id()));
        fs::write(&path, data).unwrap();
        let file = OpenOptions::new()
            .read(true)
            .write(writable)
            .open(&path)
            .unwrap();
        let image = HostImage::new(file, data.len() as u64, CacheConfig::default()).unwrap();
        (path, image)
    }

    #[test]
    fn reads_match_the_file_with_and_without_prefetch() {
        // The last block is short and not a whole number of sectors.
        let data = pattern(BLOCK_SIZE * 7 + SECTOR + 100);
        let (path, mut image) = image("read", &data, false);
        image.prefetch(0..u64::MAX);
        let mut sector = [0; SECTOR];
        for offset in (0..data.len() - SECTOR).step_by(SECTOR).rev().step_by(5) {
            image.read(offset as u64, &mut sector).unwrap();
            assert_eq!(sector, data[offset..offset + SECTOR]);
        }
        let tail = data.len() - 100;
        image.read(tail as u64, &mut sector[..100]).unwrap();
        assert_eq!(sector[..100], data[tail..]);
        assert!(image.read(data.len() as u64 + 512, &mut sector).is_err());
        drop(image);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn flushed_writes_are_in_the_file_and_survive_eviction() {
        let mut data = pattern(BLOCK_SIZE * 4);
        let (path, mut image) = image("write", &data, true);
        // Adjacent sectors over several batches, then scattered ones.
        let adjacent = (0..BLOCK_SIZE * 2 + SECTOR * 3).step_by(SECTOR);
        let scattered = [BLOCK_SIZE * 3 + SECTOR, SECTOR * 9, BLOCK_SIZE * 3];
        for (index, offset) in adjacent.chain(scattered).enumerate() {
            let sector = [index as u8 ^ 0x5A; SECTOR];
            image.write(offset as u64, &sector).unwrap();
            data[offset..offset + SECTOR].copy_from_slice(&sector);
            // Reread from the file while the writes are still queued.
            if index % 50 == 0 {
                image.cache.clear();
            }
            let mut read = [0; SECTOR];
            image.read(offset as u64, &mut read).unwrap();
            assert_eq!(read, sector);
        }
        image.flush().unwrap();
        assert_eq!(fs::read(&path).unwrap(), data);
        drop(image);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn statistics_tell_hits_read_ahead_and_waits_apart() {
        let (path, mut image) = image("stats", &pattern(BLOCK_SIZE * 3), true);
        let mut sector = [0; SECTOR];
        let mut read = |image: &mut HostImage, block: usize| {
            image.begin_command();
            for index in 0..4 {
                let offset = block * BLOCK_SIZE + index * SECTOR;
                image.read(offset as u64, &mut sector).unwrap();
            }
        };
        let counts = |image: &HostImage| {
            let cache = image.stats().cache;
            (cache.hits, cache.read_ahead, cache.waited)
        };
        read(&mut image, 0);
        assert_eq!(counts(&image), (0, 0, 1));
        // A later command that uses the same block is a hit, once.
        read(&mut image, 0);
        assert_eq!(counts(&image), (1, 0, 1));
        image.prefetch(BLOCK_SIZE as u64..BLOCK_SIZE as u64 * 2);
        // The queue is served in order: after the flush the block was read.
        image.write(0, &[1; SECTOR]).unwrap();
        image.flush().unwrap();
        let before = counts(&image);
        read(&mut image, 1);
        assert_eq!(counts(&image), (before.0, before.1 + 1, before.2));
        let stats = image.stats();
        assert_eq!(stats.cached_bytes, (image.cache.len() * BLOCK_SIZE) as u64);
        assert_eq!(stats.capacity_bytes, 64 << 20);
        assert_eq!((stats.writes.count, stats.stalls.count), (1, 2));
        assert!(stats.reads.count >= 2 && stats.reads.mean().unwrap() > 0.0);
        image.reset_stats();
        assert_eq!(image.stats().cache, CacheCounters::default());
        assert_eq!(image.stats().stalls, Durations::default());
        assert!(image.stats().cached_bytes > 0);
        drop(image);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn failed_write_is_reported_once_and_leaves_no_cached_data() {
        let data = pattern(BLOCK_SIZE);
        // Writing through a read-only handle fails in the I/O thread.
        let (path, mut image) = image("fail", &data, false);
        image.write(SECTOR as u64, &[0xEE; SECTOR]).unwrap();
        assert!(image.flush().is_err());
        assert!(image.flush().is_ok());
        let mut sector = [0; SECTOR];
        image.read(SECTOR as u64, &mut sector).unwrap();
        assert_eq!(sector, data[SECTOR..SECTOR * 2]);
        drop(image);
        assert_eq!(fs::read(&path).unwrap(), data);
        fs::remove_file(path).unwrap();
    }
}
