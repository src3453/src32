---
aliases:
  - Systems and CPU
  - システムと CPU
tags:
  - cpt32/wiki
  - cpt32/system
---

# システムと CPU

[[doc/Home|ドキュメントホーム]] · [[doc/Hardware|ハードウェア]] · [[doc/Software|ソフトウェア]] · [[doc/Guides|ガイド]]

## システム構成

- [[doc/spec|CPT32 ファンタジーコンソール仕様]] — 全体設計とシステム要素
- [CPT32 アーキテクチャ図（HTML）](cpt32-architecture.html) — [D2 ソース](cpt32-architecture.d2) / [SVG](cpt32-architecture.svg)

## SRC32

- [[doc/spec_CPU|SRC32 Specification]] — ISA・命令形式・CPU MMIO の英語原文
- [[doc/ja/spec_CPU|SRC32 仕様（日本語）]] — 原文対応の日本語版
- [[doc/spec_CPU_p|Extension p — Pipelining]] / [[doc/ja/spec_CPU_p|Extension p 仕様（日本語）]]
- [[doc/spec_CPU_u|SRC32u 仕様（草案）]] — レジスタ 16 本の小型版。サブ CPU 用
- [[doc/spec_SubCPU|サブ CPU 仕様（草案）]] — 専用 SRAM、許可窓、メールボックス、BMC 上のマスター
- [[doc/spec_ABI|SRC32 ABI Specification]] / [[doc/ja/spec_ABI|SRC32 ABI 仕様（日本語）]]

## 関連分野

- バス調停と DMA は [[doc/Hardware#バスと割り込み|ハードウェア仕様]] を参照。
- 言語・コンパイラは [[doc/Software#言語とコンパイラ|ソフトウェアノート]] を参照。
- 実装の全体像を読むときは [[doc/Guides#設計資料|設計資料]] へ。
