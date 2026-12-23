//! Disk statistics for the debug GUI. Nothing here is visible to the guest.

use super::idc::DriveType;

/// Count, mean, deviation and maximum of a set of durations. The unit is the
/// caller's: cycles for guest time, seconds for host time.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Durations {
    pub count: u64,
    pub total: f64,
    pub max: f64,
    squares: f64,
}

impl Durations {
    pub(super) fn add(&mut self, value: f64) {
        self.count += 1;
        self.total += value;
        self.squares += value * value;
        self.max = self.max.max(value);
    }

    pub(super) fn merge(&mut self, other: &Self) {
        self.count += other.count;
        self.total += other.total;
        self.squares += other.squares;
        self.max = self.max.max(other.max);
    }

    pub fn mean(&self) -> Option<f64> {
        (self.count != 0).then(|| self.total / self.count as f64)
    }

    /// Jitter: the standard deviation.
    pub fn deviation(&self) -> Option<f64> {
        let mean = self.mean()?;
        Some(
            (self.squares / self.count as f64 - mean * mean)
                .max(0.0)
                .sqrt(),
        )
    }
}

/// How the blocks a command needed were found. A command counts each block
/// once, however many of its sectors it moves.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct CacheCounters {
    /// Cached and used before.
    pub hits: u64,
    /// Read ahead for its first use, and there in time.
    pub read_ahead: u64,
    /// Not there yet: the emulator had to wait for the host.
    pub waited: u64,
    /// Blocks dropped because the cache was full.
    pub evictions: u64,
}

impl CacheCounters {
    pub fn accesses(&self) -> u64 {
        self.hits + self.read_ahead + self.waited
    }
}

/// The host side of a raw image file.
#[derive(Clone, Copy, Debug, Default)]
pub struct HostImageStats {
    /// `lru` or `lfu`.
    pub strategy: &'static str,
    pub cached_bytes: u64,
    pub capacity_bytes: u64,
    pub cache: CacheCounters,
    /// Seconds per block read from the file, in the I/O thread.
    pub reads: Durations,
    /// Seconds per run of sectors written to the file, in the I/O thread.
    pub writes: Durations,
    /// Seconds the emulation was stopped, waiting for the I/O thread.
    pub stalls: Durations,
}

/// Finished READ and WRITE commands, in guest cycles.
#[derive(Clone, Copy, Debug, Default)]
pub struct GuestDiskStats {
    pub reads: Durations,
    pub writes: Durations,
    pub errors: u64,
    pub sectors_read: u64,
    pub sectors_written: u64,
    /// Cycles with a command active, the unfinished one included.
    pub busy_cycles: u128,
    /// The part of `reads` and `writes` that the configured latency and
    /// transfer rate ask for. The rest is the guest moving the data.
    pub media_cycles: u128,
}

#[derive(Clone, Debug)]
pub struct DiskDebugInfo {
    pub slot: usize,
    pub kind: DriveType,
    pub capacity_sectors: u32,
    pub read_only: bool,
    pub transfer_rate_bytes_per_second: u64,
    pub access_latency_ms: u64,
    pub busy: bool,
    /// The command in progress is a WRITE.
    pub writing: bool,
    /// The sector being transferred.
    pub lba: Option<u32>,
    /// The IDC clock now and when the statistics were last reset.
    pub cycle: u128,
    pub since_cycle: u128,
    pub cycles_per_second: u64,
    pub guest: GuestDiskStats,
    /// `None` for package disks, which do not use the host cache.
    pub host: Option<HostImageStats>,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn durations_give_mean_deviation_and_maximum() {
        let mut first = Durations::default();
        assert_eq!((first.mean(), first.deviation()), (None, None));
        first.add(2.0);
        first.add(4.0);
        let mut second = Durations::default();
        second.add(9.0);
        first.merge(&second);
        assert_eq!((first.count, first.mean(), first.max), (3, Some(5.0), 9.0));
        // Population variance of 2, 4 and 9.
        assert!((first.deviation().unwrap() - (26.0f64 / 3.0).sqrt()).abs() < 1e-9);
    }
}
