//! Blocks of a disk image kept in host memory, and the choice of which one to
//! drop when the cache is full.

use std::collections::{BTreeSet, HashMap};

/// The newest blocks are never dropped. They are the ones just read ahead: LFU
/// would otherwise drop them first, before the guest gets to use them.
const PROTECTED_BLOCKS: u64 = 8;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub(super) enum CacheStrategy {
    /// Drop the block that was not used for the longest time.
    #[default]
    Lru,
    /// Drop the block that was used the fewest times, the oldest among equals.
    Lfu,
}

impl CacheStrategy {
    pub(super) fn from_config(value: &str) -> Option<Self> {
        match value {
            "lru" => Some(Self::Lru),
            "lfu" => Some(Self::Lfu),
            _ => None,
        }
    }

    pub(super) fn name(self) -> &'static str {
        match self {
            Self::Lru => "lru",
            Self::Lfu => "lfu",
        }
    }
}

struct Block {
    data: Vec<u8>,
    /// Whether `get` returned it since it was read.
    used: bool,
    /// Counted for LFU only; 0 for LRU, so that `rank` orders by time alone.
    uses: u32,
    last_use: u64,
}

pub(super) struct BlockCache {
    strategy: CacheStrategy,
    capacity: usize,
    blocks: HashMap<u64, Block>,
    /// `(uses, last_use, index)` of every block: the first is dropped first.
    rank: BTreeSet<(u32, u64, u64)>,
    clock: u64,
    /// The block of the last access. A run of sectors in one block is one use.
    current: Option<u64>,
    /// Blocks dropped since the use counts were last halved.
    dropped: usize,
    evictions: u64,
}

impl BlockCache {
    pub(super) fn new(strategy: CacheStrategy, capacity: usize) -> Self {
        assert!(capacity as u64 > PROTECTED_BLOCKS);
        Self {
            strategy,
            capacity,
            blocks: HashMap::new(),
            rank: BTreeSet::new(),
            clock: 0,
            current: None,
            dropped: 0,
            evictions: 0,
        }
    }

    pub(super) fn strategy(&self) -> CacheStrategy {
        self.strategy
    }

    pub(super) fn capacity(&self) -> usize {
        self.capacity
    }

    pub(super) fn len(&self) -> usize {
        self.blocks.len()
    }

    /// Blocks dropped to make room, since the start.
    pub(super) fn evictions(&self) -> u64 {
        self.evictions
    }

    /// Whether a cached block was used since it was read.
    pub(super) fn was_used(&self, index: u64) -> bool {
        self.blocks.get(&index).is_some_and(|block| block.used)
    }

    pub(super) fn contains(&self, index: u64) -> bool {
        self.blocks.contains_key(&index)
    }

    pub(super) fn clear(&mut self) {
        self.blocks.clear();
        self.rank.clear();
        self.current = None;
    }

    /// Add a block that is not cached.
    pub(super) fn insert(&mut self, index: u64, data: Vec<u8>) {
        if self.blocks.len() >= self.capacity {
            self.drop_one();
        }
        self.clock += 1;
        let block = Block {
            data,
            used: false,
            uses: 0,
            last_use: self.clock,
        };
        self.rank.insert((block.uses, block.last_use, index));
        self.blocks.insert(index, block);
    }

    /// The data of a cached block, counted as a use.
    pub(super) fn get(&mut self, index: u64) -> Option<&mut Vec<u8>> {
        let block = self.blocks.get_mut(&index)?;
        block.used = true;
        if self.current != Some(index) {
            self.current = Some(index);
            self.clock += 1;
            self.rank.remove(&(block.uses, block.last_use, index));
            if self.strategy == CacheStrategy::Lfu {
                block.uses = block.uses.saturating_add(1);
            }
            block.last_use = self.clock;
            self.rank.insert((block.uses, block.last_use, index));
        }
        Some(&mut block.data)
    }

    fn drop_one(&mut self) {
        // Times are unique, so at most PROTECTED_BLOCKS entries are skipped.
        let newest = self.clock.saturating_sub(PROTECTED_BLOCKS);
        let Some(&victim) = self.rank.iter().find(|entry| entry.1 <= newest) else {
            return;
        };
        self.rank.remove(&victim);
        self.blocks.remove(&victim.2);
        self.dropped += 1;
        self.evictions += 1;
        if self.strategy == CacheStrategy::Lfu && self.dropped >= self.capacity {
            self.age();
        }
    }

    /// Halve the use counts, so that blocks which were popular long ago do not
    /// stay for ever.
    fn age(&mut self) {
        self.dropped = 0;
        self.rank.clear();
        for (&index, block) in &mut self.blocks {
            block.uses /= 2;
            self.rank.insert((block.uses, block.last_use, index));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CAPACITY: usize = 16;

    fn cache(strategy: CacheStrategy) -> BlockCache {
        BlockCache::new(strategy, CAPACITY)
    }

    fn access(cache: &mut BlockCache, index: u64) {
        if !cache.contains(index) {
            cache.insert(index, vec![index as u8]);
        }
        assert_eq!(cache.get(index).unwrap()[0], index as u8);
        assert!(cache.blocks.len() <= CAPACITY);
        assert_eq!(cache.blocks.len(), cache.rank.len());
    }

    /// Two blocks used again and again, then one pass over many others.
    fn after_scan(strategy: CacheStrategy, scan: u64) -> BlockCache {
        let mut cache = cache(strategy);
        for _ in 0..10 {
            access(&mut cache, 0);
            access(&mut cache, 1);
        }
        for index in 100..100 + scan {
            access(&mut cache, index);
        }
        cache
    }

    #[test]
    fn lru_drops_the_least_recently_used_block() {
        let mut cache = cache(CacheStrategy::Lru);
        for index in 0..CAPACITY as u64 {
            access(&mut cache, index);
        }
        access(&mut cache, 0);
        access(&mut cache, 50);
        assert!(cache.contains(0) && !cache.contains(1) && cache.contains(2));
        let cache = after_scan(CacheStrategy::Lru, 20);
        assert!(!cache.contains(0) && !cache.contains(1));
    }

    #[test]
    fn lfu_keeps_frequently_used_blocks_through_a_scan_but_not_for_ever() {
        let cache = after_scan(CacheStrategy::Lfu, 20);
        assert!(cache.contains(0) && cache.contains(1));
        let cache = after_scan(CacheStrategy::Lfu, CAPACITY as u64 * 8);
        assert!(!cache.contains(0) && !cache.contains(1));
    }

    #[test]
    fn lfu_counts_a_run_of_accesses_to_one_block_once() {
        let mut cache = cache(CacheStrategy::Lfu);
        for _ in 0..128 {
            access(&mut cache, 7);
        }
        assert_eq!(cache.blocks[&7].uses, 1);
        access(&mut cache, 8);
        access(&mut cache, 7);
        assert_eq!(cache.blocks[&7].uses, 2);
    }

    #[test]
    fn lfu_does_not_drop_blocks_that_were_just_read_ahead() {
        let mut cache = cache(CacheStrategy::Lfu);
        for _ in 0..3 {
            for index in 0..CAPACITY as u64 {
                access(&mut cache, index);
            }
        }
        for index in 100..105 {
            cache.insert(index, vec![0]);
        }
        assert!((100..105).all(|index| cache.contains(index)));
    }
}
