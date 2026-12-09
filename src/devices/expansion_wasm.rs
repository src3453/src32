//! wasm32 stand-in for the WASM expansion-card subsystem.
//!
//! Expansion cards run as wasmtime instances, and wasmtime is not available
//! when the emulator core is itself compiled to wasm32. The bus and the CPU
//! interfaces still mention the card types, so this module keeps the same
//! public surface with no cards installable. Everything that actually runs a
//! card (`src/devices/expansion.rs`) is native-only.

use crate::bus::Device;

pub const EXPANSION_SLOT_COUNT: u8 = 8;
pub const EXPANSION_SLOT_SIZE: u32 = 0x0200_0000;
pub const EXPANSION_BASE: u32 = 0xA000_0000;

/// A card run by a host that cannot execute wasm32 guest modules.
pub struct ExpansionCard {
    slot: u8,
}

impl ExpansionCard {
    pub(crate) fn slot(&self) -> u8 {
        self.slot
    }
}

impl Device for ExpansionCard {
    fn read(&mut self, _addr: u32) -> u8 {
        0
    }

    fn write(&mut self, _addr: u32, _value: u8) {}

    fn size(&self) -> u32 {
        EXPANSION_SLOT_SIZE
    }
}

/// Debug snapshot of one card (empty: no cards exist on this host).
#[derive(Debug, Default)]
pub struct ExpansionCardDebugInfo;

/// One widget described by a card's panel.
#[derive(Debug, Default)]
pub struct ExpansionUiItem;

/// User input for one panel widget.
#[derive(Debug, Default)]
pub struct ExpansionUiEvent;
