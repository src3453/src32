//! CGE のアセットパイプライン（doc/spec_CGE.md §11、§13）。
//!
//! エディタ（`cge_editor`）と CLI（`cge-tool`）が共有するホスト側のライブラリです。
//! PNG／OBJ／`.pal` を、ゲストが実行時に変換せずに使える形式へ変換し、`data.cgp` にまとめます。
//! 実行時の読み込みは `sdk/rust/cge`（`pack`、`scene`）です。

pub mod convert;
pub mod editor;
pub mod game;
pub mod pack;
pub mod png;
pub mod preview;
pub mod project;
pub mod scene;
pub mod tilemap;

/// アセットの種類（パックのエントリの `kind`）。`sdk/rust/cge/src/pack.rs` の `KIND_*` と同じ値。
pub mod kind {
    pub const PAL: u32 = 1;
    pub const SPR: u32 = 2;
    pub const TILESET: u32 = 3;
    pub const TILEMAP: u32 = 4;
    pub const MODEL: u32 = 5;
    pub const TEX: u32 = 6;
    pub const MUSIC: u32 = 7;
    pub const SFX: u32 = 8;
    pub const SCENE: u32 = 9;
}
