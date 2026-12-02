//! 世代付きエンティティ（§7.1）。上限はシーンごとに固定。
use alloc::vec::Vec;

#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub struct Entity { pub index: u16, pub generation: u16 }

pub struct Entities {
    generations: Vec<u16>,
    alive: Vec<bool>,
    free: Vec<u16>,
    count: usize,
}

impl Entities {
    /// 読み込み時に容量をまとめて確保する（実行中は伸ばさない）。
    pub fn with_capacity(cap: u16) -> Entities {
        let n = cap as usize;
        Entities {
            generations: alloc::vec![0; n],
            alive: alloc::vec![false; n],
            free: (0..cap).rev().collect(),
            count: 0,
        }
    }

    pub fn capacity(&self) -> usize { self.generations.len() }
    pub fn len(&self) -> usize { self.count }
    pub fn is_empty(&self) -> bool { self.count == 0 }

    pub fn spawn(&mut self) -> Option<Entity> {
        let index = self.free.pop()?;
        self.alive[index as usize] = true;
        self.count += 1;
        Some(Entity { index, generation: self.generations[index as usize] })
    }

    pub fn is_alive(&self, e: Entity) -> bool {
        self.alive.get(e.index as usize) == Some(&true) && self.generations[e.index as usize] == e.generation
    }

    pub fn despawn(&mut self, e: Entity) -> bool {
        if !self.is_alive(e) { return false; }
        let i = e.index as usize;
        self.alive[i] = false;
        self.generations[i] = self.generations[i].wrapping_add(1);
        self.free.push(e.index);
        self.count -= 1;
        true
    }
}

/// 番号で引く SoA のコンポーネントプール（§7.2）。
pub struct ComponentPool<T> {
    items: Vec<Option<(u16, T)>>, // (世代, 値)
}

impl<T> ComponentPool<T> {
    pub fn with_capacity(cap: u16) -> ComponentPool<T> {
        let mut items = Vec::with_capacity(cap as usize);
        items.resize_with(cap as usize, || None);
        ComponentPool { items }
    }
    pub fn insert(&mut self, e: Entity, v: T) -> bool {
        match self.items.get_mut(e.index as usize) {
            Some(slot) => { *slot = Some((e.generation, v)); true }
            None => false,
        }
    }
    pub fn get(&self, e: Entity) -> Option<&T> {
        match self.items.get(e.index as usize)? { Some((g, v)) if *g == e.generation => Some(v), _ => None }
    }
    pub fn get_mut(&mut self, e: Entity) -> Option<&mut T> {
        match self.items.get_mut(e.index as usize)? { Some((g, v)) if *g == e.generation => Some(v), _ => None }
    }
    pub fn remove(&mut self, e: Entity) -> Option<T> {
        let slot = self.items.get_mut(e.index as usize)?;
        match slot { Some((g, _)) if *g == e.generation => slot.take().map(|(_, v)| v), _ => None }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stale_handles_are_rejected() {
        let mut w = Entities::with_capacity(2);
        let a = w.spawn().unwrap();
        let _b = w.spawn().unwrap();
        assert!(w.spawn().is_none());
        assert!(w.despawn(a));
        assert!(!w.despawn(a));
        let a2 = w.spawn().unwrap();
        assert_eq!(a2.index, a.index);
        assert_ne!(a2.generation, a.generation);
        assert!(!w.is_alive(a));
        assert!(w.is_alive(a2));
    }

    #[test]
    fn pool_respects_generation() {
        let mut w = Entities::with_capacity(4);
        let mut p = ComponentPool::<u32>::with_capacity(4);
        let a = w.spawn().unwrap();
        p.insert(a, 7);
        assert_eq!(p.get(a), Some(&7));
        w.despawn(a);
        let a2 = w.spawn().unwrap();
        assert_eq!(p.get(a2), None);
        assert_eq!(p.get(a), Some(&7)); // 呼び出し側が despawn 時に remove する契約
        assert_eq!(p.remove(a), Some(7));
    }
}
