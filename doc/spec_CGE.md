# CGE（CPT32 Game Engine）仕様 v0（草案）

CPT32 と Foundation の上で動く 2D/3D ゲームエンジン「CGE」（名前は仮）の仕様です。エンジン本体は Rust（`no_std`、`tools/llvm-src32/cargo_src32.py` 経由）で書きます。エディタはホストで動く Rust の GUI です。Foundation に足りないデバイス API（PeC 入力、VSync 待ち、SGC スプライト、VPU）もこの文書で提案します。

この文書は草案です。「（計測で確定）」と書いた数値は、§14 のフェーズ 0 の計測で決めます。デバイス API（§12）は、実装時に [Foundation API](spec_Foundation_API.md) の該当節へ移し、そちらを正とします。

## 1. 目的と範囲

- 320×240 の 2D ゲーム（スプライト、スクロールする背景、タイルマップ）と、VPU を使う 3D ゲームを、同じエンジンで作れるようにします。SGC と VPU は 640×480 の描画面も選べるので、エンジンは画面の解像度（§2.1）をシーンごとの設定にします。
- 主な実行先は Foundation のプロセス（WAX v3）です。BIOS なしのベアメタル（raw `.bin`）でも動くよう、ハードウェアへの依存はプラットフォーム層（§4.2）に閉じ込めます。
- ゲームのロジックは、まずゲーム側の Rust クレートで書きます。組み込みのスクリプト言語は、フェーズ 5（§13）で速度を測ってから決めます。
- エディタはホスト PC で動くネイティブの GUI です。CPT32 の上で動くエディタは範囲外です。

範囲外: ネットワーク対戦、複数ウィンドウ、物理エンジン（剛体の回転・拘束）、ボーンアニメーション、シェーダー（VPU にないため）。

## 2. 前提となる制約

| 項目 | 値 | エンジンへの影響 |
|---|---|---|
| CPU | SRC32、48 MHz、単精度 FPU（Extension F。FPGA 実装には仮定しない） | `f64` は SoftFloat の呼び出しで遅く、`f32` も FPU がなければ同じ。エンジンの計算は固定小数点（§6）で行う |
| フレーム予算 | 60 Hz で 800,000 サイクル/フレーム | §5.3 の配分を守る |
| Main RAM | 既定 16 MiB（16〜256 MiB） | Foundation のプロセスのヒープは既定 128 KiB。`--heap-hint` で増やす（§11.3） |
| 実行イメージ | `FND_EXEC_IMAGE_MAX` = 3 MiB | アセットは WAX に埋め込まず、パック（§11）から読む |
| VRAM | 既定 8 MiB（8〜128 MiB、`0x10000000`〜） | 配置は §10 |
| 2D | GP0 ビットマップ（INDEX8／RGB555／RGB888、**常に 320×240**、スクロールレジスタなし）、PCG（文字セルとハードウェアスクロール）、SGC（スプライト 256 枚、4bpp、64 色 CLUT。2D コマンド FIFO。描画面は 320×240 か 640×480） | §8 |
| 3D | VPU（固定機能 T&L、三角形のみ、RGBA4444 テクスチャ、行列は binary32、モデルのキャッシュ `MODEL_UPLOAD`／`DRAW_MODEL`。描画面は 320×240 か 640×480） | §9 |
| 音 | SGU 2 基（各 8 チャンネル）と PCMRAM 1 MiB、FIFO DAC | §10.2 の既存 `/dev/sgu` を使う |
| 入力 | PeC のイベント FIFO（キーボード、マウス、ゲームパッド 4 台） | Foundation には今、キーボード以外の API がない。§12.1 で追加する |
| 同期 | VSync は IRQ0。VDP に VBlank ラッチはない（ダブルバッファは SGC／VPU の `DISPLAY_BASE`） | §12.2 で VSync 待ちを追加する。描画中の書き換えは画面に途中から反映される |

### 2.1 解像度（`Resolution`）

画面の合成フレームは、SGC か VPU の `RESOLUTION` が 640×480 なら 640×480、そうでなければ 320×240 です（[VDP §2](spec_VDP.md)）。エンジンはシーンごとに `Resolution::{Low, High}` を持ちます（`cge::Resolution`、`Low` = 320×240 が既定）。

| 供給元 | `Low` | `High` |
|---|---|---|
| GP0 ビットマップ（BG） | 320×240 | 320×240 のまま。VDP が画素・ラインを 2 倍に繰り返す（背景は粗くなる） |
| SGC スプライト・FIFO | 座標は 320×240 | 座標は 640×480。パターンの大きさは変わらない（拡大は整数 1〜4 倍の `scale`） |
| VPU | ビューポート 320×240 | ビューポート 640×480。カラー・Z ターゲットが 4 倍になる（§10.1） |
| PCG（HUD） | 80×30 の文字。画面モードで 640×240 か 640×480 | 同じ（`SCREEN_MODE` の解像度のまま、同じ座標で合成） |

- ワールドの座標（`Fx`）は解像度に依らず「ピクセル」です。`Low` と `High` の切り替えで変わるのは、画面へ出すときの変換（スプライトの位置、VPU の射影行列の縦横比とビューポート）だけです。ゲームのロジックは解像度に依存しません。
- `Resolution` を切り替えると、SGC の描画面と VPU のカラー・Z 面は消えます（各仕様）。エンジンはシーンの読み込み時にだけ切り替えます。
- 衝突判定の一様グリッド（§7.4）は、解像度の大きさで作ります（`Grid::new(width, height, cell)`）。

## 3. 実装言語：Rust を使い、条件を満たせなければ C に戻す

### 3.1 Rust を選ぶ理由

- **メモリ管理**: 所有権と借用で、シーンの読み込みと破棄、アセットの寿命を型で管理できます。C で起きやすい解放忘れや二重解放、ダングリングポインタを避けられます。
- **組み込み Rust の手法をそのまま使える**: `no_std` と `alloc`、MMIO の型付きラッパー、固定容量のコレクション、`#[repr(C)]` の構造体、ゼロコスト抽象化（ジェネリクスによる静的ディスパッチ）が使えます。
- **ホストでテストできる**: エンジンのコア（§4.1 の `cge`）はハードウェアに依存しないので、ホストで `cargo test` できます。固定小数点の数学、衝突判定、シーンの読み込みを、testbench なしで速く確かめられます。
- ツールチェーンはすでに動いています（`sdk/rust`、`examples/rust-foundation`、`foundation/tests/rust`）。

### 3.2 この環境の Rust で使えるもの・使えないもの

[`sdk/rust/README.md`](../sdk/rust/README.md) の制約がそのまま当てはまります。エンジンの設計はこれを前提にします。

| 機能 | 可否 | エンジンでの扱い |
|---|---|---|
| `core`、`alloc`（`Vec`、`Box`、`String`、`BTreeMap`、`Rc`、`RefCell`） | 使える | Foundation では `fnd` の `global-allocator`。ベアメタルではエンジンが `#[global_allocator]` を用意する |
| アトミック（`core::sync::atomic`、`Arc`） | 使えない（`max-atomic-width` 0） | エンジンはシングルスレッドにする。共有には `Rc`、内部可変性には `Cell`／`RefCell` を使う |
| `f32`／`f64` | 使えるが SoftFloat で遅い | エンジンでは使わない（§3.4）。VPU に渡す binary32 は整数演算で作る（§6.3） |
| `i64`／`u64` | 使える | 固定小数点の乗算の中間値に使う |
| `i128`、SIMD、インラインアセンブリ、`f16`/`f128` | 使えない | 使わない |
| panic | `abort` のみ | エラーは `Result` で返す。panic は「バグ」だけに使う |
| WAL（共有ライブラリ）化 | 事実上できない | WAL はロード時の再配置がなく、アドレスを含む静的データ（vtable、`&'static str` の表など）を持てない（[WAX v3 §3.1](spec_WAX_v3.md)、#195）。エンジンはゲームごとに静的リンクする（§4.3） |
| `core::fmt` | 使えるが大きい（数十 KB） | 実行時の経路では使わない。デバッグ出力は feature `debug-fmt` の中だけ |

参考値: [examples/bench-c-rust](../examples/bench-c-rust/README.md) の 2026-11-11 の計測では、添字アクセスが中心の処理（sort、matmul）は Rust が C の 1.4〜1.5 倍遅く、スライスを走査する処理（crc32、sieve）は 0.8 倍でした。この計測は llvm-src32 にレジスタ割り当てが入る前（2026-11-22 より前）なので、フェーズ 0 で測り直します。

### 3.3 C に戻す判断基準

フェーズ 0（§14）で次を確かめます。一つでも満たせなければ、その範囲を C で書きます。

| 確認項目 | 合格の条件 | 満たせないときの対応 |
|---|---|---|
| ビルド | `cge` と見本のゲームが `cargo_src32.py --foundation-wal` で WAX v3 になり、Foundation で起動する | バックエンドの不足を Issue にする。直せなければエンジン全体を C にする |
| 速度 | §14 の代表処理（スプライト 256 枚の更新と SAT の書き出し、AABB 衝突 256×256 の粗判定、4×4 固定小数点行列 64 個）が、同じ処理の C 版の 1.3 倍以内（計測で確定） | 遅い処理だけを C で書き、`cargo_src32.py` に `.c` を足してリンクする（§3.5） |
| コードサイズ | 見本の 2D ゲームの WAX が 512 KiB 以下（計測で確定） | `opt-level = "s"`、`core::fmt` の排除、ジェネリクスの単相化を減らす。それでも超えるなら該当部分を C にする |
| メモリ | 2D の見本がヒープ 2 MiB 以内で動く | アロケータの断片化を測り、シーン単位のアリーナ（§7.3）に切り替える |
| ホストテスト | `cge` がホストで `cargo test` できる | ハードウェア依存をプラットフォーム層へ移す |

### 3.3.1 フェーズ 0 の結果（2026-12-03、Rust 1.96 / llvmlite 0.50 / Clang 20、`--cpu pipeline`、C -O2、Rust opt-level 2）

`python examples/bench-cge/run.py`（[bench-c-rust](../examples/bench-c-rust/README.md) と同じハーネス。Rust 版は `cge` クレートの型をそのまま使う）。

| 代表処理 | C（サイクル） | Rust | Rust/C |
|---|--:|--:|--:|
| スプライト 256 枚の更新と SAT の書き出し | 32,342 | 26,733 | 0.83 |
| AABB 256×256 の総当たり（32,640 組） | 1,721,767 | 1,686,306 | 0.98 |
| 4×4 固定小数点行列 64 個の積＋binary32 化 | 518,544 | 617,102 | 1.19 |

- 速度は基準（1.3 倍以内）を満たしました。最悪は行列＋binary32 化の 1.19 倍です。
- **AABB の総当たりは 1 フレーム（800,000 サイクル）の 2 倍かかります**。256 個の粗判定は、必ず一様グリッド（§7.4）を使い、総当たりを使いません。
- コード: 行列＋binary32 化は Rust が 5,224 byte で C の 2,224 byte の 2.3 倍です（境界検査と `Mat4` の配列の入れ子）。見本のゲームの大きさは、フェーズ 2 で測ります。
- ビルド: `cge` ＋ `fnd` の最小プログラム（`examples/cge-smoke`）が `--foundation-wal` で WAX v3（32,268 byte）になります。**Foundation での実行はまだ確かめていません**。
- ホストの `cargo test`（`sdk/rust/cge`）は通ります。
- 未確認: 2D 見本のヒープ 2 MiB 以内、512 KiB 以内のコードサイズ（見本が無い）。

ツールチェーンの前提（rustc の LLVM メジャー版と llvmlite の一致、`RUSTC_BOOTSTRAP=1`）が満たせない開発環境では、エンジンをビルドできません。CI では `foundation/tests/rust` と同じく skip し、skip を通過として報告しません。

### 3.4 コーディング規約

- **浮動小数点を使わない**: `f32`／`f64` は `cge::vpu::float` モジュール（§6.3）の中だけで使います。clippy の `disallowed_types` で他の場所での使用を禁じます。
- **実行中に確保しない**: 確保はシーンの読み込み時にまとめて行います。毎フレームの処理では `Vec` を伸ばしません。容量は固定（`heapless` 風の自前の型か、読み込み時に `with_capacity` で確保）にします。
- **ホットループの添字**: 境界検査が遅いので、イテレータで書きます。どうしても添字が要る箇所は、安全な API の内側で `get_unchecked` を使い、`debug_assert!` で範囲を確かめます。
- **バイト順**: ファイルとデバイスに渡すデータは、明示的に big-endian で読み書きします（`u32::from_be_bytes` など）。ホストでのテストと CPT32 で結果を一致させるためです。
- **`unsafe`**: MMIO、デバイスへの生のバッファ、`get_unchecked` に限ります。プラットフォーム層の外へ `unsafe` な API を出しません。

### 3.5 C との混在

`cargo_src32.py` は `.c` ファイルを追加入力として受け取り、同じイメージにリンクします（`sdk/rust/README.md` の「ベアメタル」）。C の関数は `extern "C"` で宣言し、引数は `u32`／`i32`／ポインタだけにします。C で書く部分は `cge/csrc/` に置き、Rust 側に安全なラッパーを書きます。

## 4. 全体構成

### 4.1 クレートとツール

| 場所 | 種類 | 内容 |
|---|---|---|
| `sdk/rust/cge` | `no_std` ライブラリ | エンジンのコア。固定小数点の数学、シーン、エンティティ、衝突判定、アニメーション、入力のアクション割り当て、描画コマンドの組み立て、アセットパックの読み込み。ハードウェアには触らない |
| `sdk/rust/cge-fnd` | `no_std` ライブラリ | Foundation のプラットフォーム層。`fnd` クレートと §12 のデバイス API を使う |
| `sdk/rust/cge-bare` | `no_std` ライブラリ | ベアメタルのプラットフォーム層。`cpt32` クレートと MMIO を直接使う |
| `src/cge/`、`src/bin/cge_tool.rs` | ホストの Rust | アセット変換（§11.2）とパック作成。エディタからも CLI（`cge-tool`）からも使う |
| `src/bin/cge_editor.rs` | ホストの Rust | エディタ（§13） |
| `examples/cge-2d`、`examples/cge-3d` | ゲーム | 見本。テストにも使う |

### 4.2 プラットフォーム層

`cge` はハードウェアを `Platform` トレイトを通して使います。実装は `cge-fnd` と `cge-bare` にあり、ゲームはどちらか一方を選びます。ジェネリクスによる静的ディスパッチで、vtable を使いません。

```rust
pub trait Platform {
    type Error;
    fn input(&mut self, out: &mut InputState) -> Result<(), Self::Error>;   // §12.1
    fn wait_frame(&mut self, last: u32) -> Result<u32, Self::Error>;          // §12.2。VSync の通し番号を返す
    fn sprites(&mut self) -> &mut dyn SpriteDevice;   // §12.3（実装は静的。ここは概略）
    fn bitmap(&mut self) -> &mut dyn BitmapDevice;    // /dev/fb0
    fn vpu(&mut self) -> Option<&mut dyn VpuDevice>;  // §12.4。2D だけのゲームでは None
    fn audio(&mut self) -> &mut dyn AudioDevice;      // /dev/sgu
    fn open_asset(&mut self, path: &str) -> Result<AssetFile, Self::Error>;
    fn ticks(&self) -> u32;                           // 100 Hz の tick（Foundation）
}
```

`dyn` はこの概略を読みやすくするためで、実装では関連型にします。

### 4.3 リンクと実行形式

- ゲームは `cge` と `cge-fnd`（または `cge-bare`）に依存する 1 つのクレートです。`cargo_src32.py --build-std core,alloc --foundation-wal …/fnd.1.wal` で、1 つの WAX v3（PIE、再配置可能）にします。エンジンを WAL にしない理由は §3.2 のとおりです。
- ディスク上の配置は `/games/<name>/game.wax` と `/games/<name>/data.cgp`（§11）です。シェルから `/games/<name>/game.wax` を起動します。
- ベアメタルでは raw `.bin` にし、パックは IDC ディスクから読むか、`.bin` の後ろに連結します（未決、§15）。

## 5. 実行モデル

### 5.1 フレームループ

```text
loop {
    platform.input(&mut input)            // 入力のスナップショット（§12.1）
    while acc >= 1 frame { game.update(&input); acc -= 1 }   // 固定ステップ 60 Hz
    renderer.build(&scene)                // RAM 上にコマンドを組み立てる
    vsync = platform.wait_frame(vsync)    // VSync まで待つ（§12.2）
    renderer.submit()                     // SAT、VPU コマンド、BG の転送
}
```

- ロジックは 60 Hz の固定ステップで進めます。時間の単位は「フレーム」です。実時間（tick）は時計やタイムアウトにだけ使います。
- `wait_frame` は、前回から VSync が 2 回以上進んでいたら、その差を返します。エンジンは `update` を最大 4 回まで追加で回し、それ以上は捨てます（処理落ちを「スロー」で見せる）。
- 描画の転送（`submit`）は VSync の直後に行い、走査が画面上部に来る前に SAT を書き終えるようにします（VBlank ラッチがないため）。

### 5.2 シングルスレッド

エンジンはシングルスレッドです。音楽の再生も、毎フレームの `update` の中でシーケンサーを進めます（`sgubplay` と同じく PeC タイマーを使う方式は §10.2）。

### 5.3 フレーム予算（目標、計測で確定）

| 処理 | サイクル | 割合 |
|---|---:|---:|
| 入力の取得（IPC 1 回） | 20,000 | 2.5% |
| ゲームロジック | 300,000 | 37.5% |
| エンジンの更新（アニメーション、衝突） | 200,000 | 25% |
| 描画コマンドの組み立てと転送 | 200,000 | 25% |
| 音 | 40,000 | 5% |
| 予備 | 40,000 | 5% |

## 6. 数値

### 6.1 固定小数点 `Fx`

- `Fx` は `i32` の 16.16 固定小数点です（範囲 ±32768、分解能 1/65536）。加減算は整数のまま、乗算は `i64` で計算して 16 bit 右シフト、除算は `i64` で 16 bit 左シフトしてから割ります。
- 演算子（`Add`、`Mul` など）を実装し、オーバーフローは release で wrap します（debug ではパニック）。
- 座標は 2D でも 3D でも `Fx` です。画面のピクセル座標に変換するときに整数部を取ります。

### 6.2 角度と三角関数

- 角度は `u16` で、65536 が 1 周です。wrap で正規化が不要になります。
- `sin`／`cos` は 1024 要素の表（1/4 周期分 256 要素から作る）を線形補間します。`atan2` は CORDIC です。
- `Vec2`、`Vec3`、`Mat3`、`Mat4`、`Quat` は `Fx` で作ります。

### 6.3 VPU 用の binary32

VPU は行列と頂点を IEEE 754 binary32 で受け取ります。`cge::vpu::float` は `Fx` を binary32 のビット列へ、整数演算だけで変換します（先頭の 1 の位置を数えて指数と仮数を作る。丸めは最近接偶数）。SoftFloat を呼びません。

- 変換するのは、フレームごとにオブジェクト 1 つにつき MODEL 行列 16 個と、カメラの VIEW・PROJECTION です。
- 頂点データは読み込み時に変換済み（パックの中で binary32）なので、実行時に変換しません。

## 7. シーンとエンティティ

### 7.1 エンティティ

- エンティティは世代付きのインデックス（`u16` の番号と `u16` の世代）です。消したエンティティの番号を再利用しても、古い参照を見分けられます。
- 上限はシーンごとに固定で、既定は 1024（シーンファイルで変えられます）。

### 7.2 コンポーネント

エンジンの組み込みコンポーネントは次のとおりです。それぞれ SoA（構造体の配列ではなく、項目ごとの配列）で持ちます。

| コンポーネント | 内容 |
|---|---|
| `Transform2` | 位置 `Vec2`、角度 `u16`、拡大（SGC は整数 1〜4 倍） |
| `Transform3` | 位置 `Vec3`、回転 `Quat`、拡大 `Fx` |
| `Sprite` | パターン ID、パレット base、優先度、反転、アニメーションの状態 |
| `Model` | モデル ID（VPU のキャッシュ ID）、シェーディング方式 |
| `Collider` | AABB または円（2D）、AABB または球（3D）、レイヤーとマスク |
| `Tag` | ゲームが使う `u32` |

ゲームは自分のコンポーネントを `ComponentPool<T>` で足せます。ロジックは「システム」と呼ぶ普通の関数で、エンジンは呼ぶ順番だけを決めます。

### 7.3 メモリ

- シーンを読み込むとき、そのシーンで使うプールとアセットをすべて確保します。シーンを閉じると一括で解放します。
- アセット（パターン、モデル、テクスチャ）は、デバイスへ転送した後は RAM から捨てられます。デバイス側の資源（VRAM、VPU のモデル・テクスチャ ID）はエンジンの割り当て器が管理します（§10）。

### 7.4 衝突判定

- 2D は一様グリッド（既定 32×32 ピクセルのセル）で粗く絞り、AABB と円で詳しく判定します。タイルマップとの判定は、タイルの属性（壁、床、斜面）で行います。
- 3D は AABB と球だけです。三角形単位の判定は範囲外です。

## 8. 2D 描画

### 8.1 レイヤー

| レイヤー | ハードウェア | GP | 用途 |
|---|---|---:|---|
| BG | GP0 ビットマップ | 0 | 背景、タイルマップ（多色） |
| スプライト | SGC の SAT | 1 | キャラクター、弾（最大 256 枚） |
| HUD | PCG（mode 3、8×16 の VRAM グリフ）または SGC の GLYPH | 2 | スコア、テキスト |

GP の割り当てはシーンごとに変えられます（例: スプライトを BG の後ろに回す）。

### 8.2 背景（ビットマップ）

- ビットマップにはスクロールレジスタがありません。タイルマップは RAM にあり、エンジンが DMAC の BitBlt（[BMC/DMAC §2.4](spec_BMC_DMAC.md)）でビットマップへ描きます。
- スクロールしたフレームでは画面全体を描き直します（RGB555 で 153,600 byte の DMA）。スクロールしないフレームでは、変わったタイルだけを描きます。
- BG は解像度に依らず 320×240 です。`High` では VDP が 2 倍に拡大するので、タイルは 640×480 の画面で 2×2 画素に見えます。640×480 の細かい背景が要るときは、SGC の FIFO（`RESOLUTION`=1 の描画面）か、スプライトで描きます。
- 色形式は既定で **RGB555** です。INDEX8 は VRAM `0x00000〜0x12BFF` を使い、PCG の文字セルと属性の領域（`0x00000〜0x02FFF`）と重なるため、HUD に PCG を使うシーンでは INDEX8 を使えません（§10）。HUD を SGC の GLYPH で描くシーンは INDEX8 を選べます。
- ハードウェアの拡張候補: ビットマップ GP のスクロールレジスタ（PCG の `SCROLL_X/Y` と同じ形）。入れば、全画面の DMA が不要になります（§15）。

### 8.3 スプライト

- SGC の SAT（16 byte × 最大 256 枚）を RAM 上に影として持ち、毎フレーム変わったエントリだけを §12.3 の操作で書きます。
- パターンは 4bpp で、色は CLUT の先頭 64 色のうち `palette base + index`（mod 64）です。index 0 は透明です。
- 回転はハードウェアにないので、必要な角度のパターンを変換時に作ります（§11.2）。
- 優先度は SAT の priority で、エンジンは `Sprite` の優先度と Y 座標から決めます（シーンごとに選べる）。

### 8.4 パレット

- CLUT の先頭 64 色はスプライトと SGC の文字色に共通です（AGENTS.md の契約）。エンジンは 64 色を「8 色 × 8 パレット」として扱い、スプライトは `palette base` で 8 色単位に選びます。
- INDEX8 の BG は残りの 192 色（64〜255）を使います。RGB555 の BG は CLUT を使いません。

## 9. 3D 描画

### 9.1 描画の流れ

1. 読み込み時: モデルを `MODEL_UPLOAD`、テクスチャを `TEXTURE_UPLOAD` で VPU へ送ります。どちらもパックの中に VPU のコマンド形式のまま入っているので、そのまま転送します。
2. 毎フレーム: CPU で視錐台カリング（境界球、固定小数点）を行い、見えるオブジェクトだけについて `SET_MATRIX MODEL`（17 語）と `DRAW_MODEL`（2 語）を積みます。カメラは `SET_MATRIX VIEW`／`PROJECTION` をフレームに 1 回送ります。
3. 組み立てたコマンド列を §12.4 の操作で VPU へ渡します。

1 オブジェクトあたりのコマンドは 21 語（84 byte）です。CPU の負担は行列の合成（固定小数点）と binary32 への変換（§6.3）です。

### 9.2 2D との重ね合わせ

VPU の出力 GP の既定は 7（最前面）です。`High` では VPU の描画面も SGC の描画面も 640×480 に揃えます（VDP は片方だけ 640×480 でも合成フレームを 640×480 にしますが、320×240 側は 2 倍に拡大されます）。3D のシーンでは VPU を GP 0 か 1 に置き、スプライトと HUD をその上に重ねます。VPU の色ターゲットは RGBA8888 なので、A=0 の画素は下の GP が透けます。

### 9.3 ちらつき

エンジンは今のところダブルバッファを使いません。VPU の描画は VSync の直後に始め、描画中の画面が見えることを許容します。VPU と SGC には描画先とは別の `DISPLAY_BASE` レジスタがあり（[VPU 仕様 §5.3](spec_VPU.md)、[SGC 仕様 §6](spec_SGC.md)）、2 枚の面を切り替えられます。ユーザープロセスは `/dev/vpu`、`/dev/sgc` の切り替え操作を使います（§10.1）。

## 10. VRAM とデバイス資源の配置

### 10.1 VRAM の配置（案）

エンジンが画面を占有している間（§12 の各デバイスを WRITE で開いている間）の配置です。

| 範囲 | 大きさ | 用途 |
|---|---:|---|
| `0x000000〜0x002FFF` | 12 KiB | PCG の文字セルと属性（HUD） |
| `0x000000〜0x012BFF` | 75 KiB | INDEX8 ビットマップ（PCG と排他、§8.2） |
| `0x012C00〜0x012EFF` | 768 byte | CLUT |
| `0x020000〜0x020FFF` | 4 KiB | PCG の 8×8 フォント（既存） |
| `0x021000〜0x021FFF` | 4 KiB | PCG mode 3 の 8×16 フォント |
| `0x022000〜0x0FFFFF` | 約 888 KiB | **スプライトのプール**（SAT とパターン。§12.3 が管理） |
| `0x100000〜0x125FFF` | 150 KiB | RGB555 ビットマップ |
| `0x180000〜0x1FFFFF` | 512 KiB | `/dev/vpu` のクライアントヒープ（VRAM が `0xB00000` 未満のとき） |
| `0x200000〜0x2383FF` | 225 KiB | RGB888 ビットマップ（エンジンは使わない） |
| `0x400000〜0x52BFFF` | 1200 KiB | VPU 色ターゲット（RGBA8888。`Low` は先頭 300 KiB） |
| `0x52C000〜0x657FFF` | 1200 KiB | VPU Z ターゲット（binary32。`Low` は先頭 300 KiB） |
| `0x658000〜0x783FFF` | 1200 KiB | SGC の描画面（RGBA8888、`SURFACE_BASE` の reset 値） |
| `0x784000〜0x8AFFFF` | 1200 KiB | VPU の2枚目の色面（`High` のダブルバッファ） |
| `0x8B0000〜0x9DBFFF` | 1200 KiB | SGC の2枚目の描画面（`High` のダブルバッファ） |
| `0xA00000〜`VRAM 末尾 | 1 MiB 以上 | `/dev/vpu` のクライアントヒープ（VRAM が `0xB00000` 以上のとき） |

`Low` のダブルバッファの2枚目は、`High` 用の確保領域の中に置きます（VPU は `0x44B000`、SGC は `0x6A3000`）。`High` の2枚目は 8 MiB に収まらず、VPU には 9 MiB、SGC には 10 MiB 以上の VRAM が必要です。ドライバの操作は [Foundation API 仕様 §9.3、§9.9](spec_Foundation_API.md) です。

VPU のターゲットと SGC の描画面はデバイスの reset 値（[VPU 仕様 §5.1](spec_VPU.md)、[SGC 仕様 §6](spec_SGC.md)）で、`Low` と `High` で番地は変わりません。VRAM の最低容量 8 MiB の後半にあるので、先頭 4 MiB の領域とは重なりません。

クライアントヒープは VPU v2 の頂点・インデックス・テクスチャを置く領域で、`/dev/vpu` のクライアントはヒープの先頭からの offset で指定します（[Foundation API 仕様 §9.9](spec_Foundation_API.md)）。VRAM が足りるときはどの面の確保とも重ならない `0xA00000` から上全体、足りないときはどの VDP モードでも使わない `0x180000` からの 512 KiB です。

VRAM の各領域の持ち主はカーネルのドライバです。ユーザーは VRAM のアドレスを直接指定しません（§12.3、§12.4）。

### 10.2 音

既存の `/dev/sgu`（[API §9.2](spec_Foundation_API.md#92-sgu-2基と共有-pcmram-devsgu)）を使います。新しいデバイス API は要りません。

- SGU 0 を音楽（SGUB、`sgubplay` と同じ形式）、SGU 1 を効果音に使います。効果音は 8 チャンネルを優先度付きで割り当て、空きがなければ優先度の低い音を止めます。
- PCMRAM は、音楽用 512 KiB と効果音用 512 KiB に分けます。
- `sgubplay` の再生処理は C なので、`cargo_src32.py` に `.c` を足してリンクするか、Rust に移すかをフェーズ 2 で決めます（§15）。

## 11. アセットとパック

### 11.1 パック `data.cgp`

すべて big-endian です。

| オフセット | 大きさ | 内容 |
|---:|---:|---|
| 0 | 4 | マジック `CGP1` |
| 4 | 4 | エントリ数 `n` |
| 8 | 4 | 文字列表のオフセット |
| 12 | 4 | 予約（0） |
| 16 | 16×n | エントリ: 種類 `u32`、ID `u32`、データのオフセット `u32`、大きさ `u32` |

データは 4 byte 境界に置きます。ID は名前の FNV-1a 32 bit で、文字列表は衝突の検出とデバッグにだけ使います。パックは読み込み時に全体を読まず、エントリ単位で `seek` して読みます。

### 11.2 アセットの種類

| 種類 | 変換元 | パックの中の形式 |
|---|---|---|
| `PAL` | PNG、`.pal` | RGB888 × 色数 |
| `SPR` | PNG（シート） | 4bpp パターン（SGC の形式）、フレームの表、当たり判定 |
| `TILESET` | PNG | BG の形式（RGB555 か INDEX8）のタイル画像 |
| `TILEMAP` | エディタ、Tiled の `.tmx` | `u16` のタイル番号の配列と、タイルの属性 |
| `MODEL` | glTF 2.0、OBJ | VPU の `MODEL_UPLOAD` のペイロードそのまま、境界球 |
| `TEX` | PNG | VPU の `TEXTURE_UPLOAD` のペイロードそのまま（RGBA4444） |
| `MUSIC` | SGUB | SGUB のまま |
| `SFX` | WAV | PCMRAM へ転送する PCM と、SGU のチャンネル設定 |
| `SCENE` | エディタ | エンティティと初期コンポーネントの列（§13） |

変換は `src/cge/`（ホストの Rust ライブラリ、CLI は `cge-tool build <project-dir>`、エディタと共有）が行います。当初は `tools/cge/`（Python）の予定でしたが、PNG のデコードと YAML の読み書きが要り、標準ライブラリだけの Python では書けないため、`yaml_serde` を使える Rust にしました（§4.1）。実行時にデバイス向けの形式へ変換しないことが、この形式の目的です。

**実装済み（フェーズ 4a）**: 種類の値は `PAL`=1、`SPR`=2、`TILESET`=3、`TILEMAP`=4、`MODEL`=5、`TEX`=6、`MUSIC`=7、`SFX`=8、`SCENE`=9（`cge::pack::KIND_*`）。パックの中の形式の正は `src/cge/convert.rs` と `src/cge/scene.rs` の冒頭のコメントです。

- `PAL`: RGB888 × 最大 64 色。`.pal`（1 行 `#RRGGBB`）か PNG から。
- `SPR`: 16 byte のヘッダー（フレームの幅・高さ・枚数、当たり判定 `i16` ×4）の後に、フレームごとの 4bpp パターン（4 byte 境界）。色は、インデックス PNG なら番号そのまま（0 が透明、1〜7）、RGBA なら `palette` の `group` 番目の 8 色のうち最も近い色。
- `TEX`: 幅・高さ（`u32`）の後に RGBA4444。`TEXTURE_UPLOAD` の ID の後ろのペイロードそのまま。
- `MODEL`: 境界球（binary32 ×4）、三角形数、三角形（`MODEL_UPLOAD` の形式そのまま）。1 コマンドは 1 回の IPC に収まる必要があるため、三角形は 36 個まで（変換が拒否する）。
- `SCENE`: 40 byte の固定長レコード（種類、アセット ID、tag、位置、回転、flags、拡大、パレット base、優先度、フレーム）。シーンに背景のタイルマップ（YAML の `map:`）があれば、レコードの後ろにその ID（`u32`）が 1 個付く。ゲストの読み込みは `cge::scene`、実体（位置を持つ配列とカメラ）への展開は `cge::world`。パックでは、シーンより前にタイルマップを置く。
- `TILESET`: 16 byte のヘッダー（タイルの幅・高さ `u16`、タイル数 `u32`、形式 `u16`（0 = RGB555、1 = INDEX8）、予約）の後にタイル（行優先の画素。RGB555 は `u16`、INDEX8 は 1 byte で「PNG のパレット番号 + 64」＝BG の 192 色、§8.4）。タイルは PNG のシートから左→右、上→下の順。INDEX8 はインデックス PNG が必要。RGB555 と INDEX8 のどちらも DMAC の BitBlt の source にそのまま使える並び。
- `TILEMAP`: ヘッダー 16 byte（幅・高さ `u16`、tileset の ID `u32`、タイル数 `u32`、予約）、セル `u16` × 幅×高さ、タイルの属性 `u8` × タイル数。属性は `solid`=1、`platform`=2、`slope_l`=4、`slope_r`=8、`hazard`=16 で、`cge.yaml` のタイルセットの `attrs`（タイル番号 → 名前の列）から作る。ゲストの読み込みは `cge::tilemap`（`Tileset`、`Tilemap`、`attr_at_point`）。
- 未実装の種類: `SFX`（`MUSIC` は SGUB をそのまま入れる）。glTF、`.tmx`、WAV の取り込みも未実装。
- BG は `cge_fnd::player` が `/dev/fb0` へ行単位で書いて描く（カメラが動いたときだけ描き直す）。RGB555 のタイルセットだけで、**INDEX8 の描画、DMAC による貼り付けとスクロール、タイルマップとの衝突判定の適用は未実装**。

### 11.3 ヒープ

ゲームの WAX は `--heap-hint` で必要なヒープを宣言します。エディタは、シーンごとに読み込む資源の合計から必要量を見積もり、ビルド時に設定します。

## 12. Foundation に追加するデバイス API

いずれも既存の `/dev/fb0`、`/dev/sgc`、`/dev/sgu` と同じ形のカーネルドライバです。fs が予約サービス `dev.<name>` に `DEV_OPEN` を送り、ストリームの CHANNEL を転送します。新しい SYSCALL と WAL ABI は追加しません。C API は `<foundation/*.h>` のヘッダーで、Rust の束縛は `fnd` クレートに足します。

操作コードは、[API §2.3](spec_Foundation_API.md#23-操作コードの範囲) の空いている `0x1500〜0x15FF`（入力）と `0x1600〜0x16FF`（VPU）を使います。

### 12.1 PeC 入力 `/dev/input`

**実装済み（フェーズ 1）。正は [Foundation API §9.8](spec_Foundation_API.md) と §9.1 の `FB_WAIT_VSYNC`、実装は `foundation/kernel/input.c`、テストは `foundation/tests/input`。以下は設計の経緯です。**

#### 12.1.1 FIFO の持ち主

- 今は console サービスが PeC のイベント FIFO（`0x80040030`）を直接読んでいます（`foundation/services/console/con_pcg.c`）。`/dev/input` を入れると、**カーネルのドライバ（`foundation/kernel/input.c`）が FIFO の唯一の読み手**になります。
- ドライバは FIFO を**スケジューラの tick（100 Hz）ごと、およびデバイス API の呼び出しごと**に空にします（FIFO は 256 件、tick は 10 ms なので溢れません。IRQC source 3 は使いません）。console か `/dev/input` のどちらかが開いているときだけ読みます。読んだイベントでキーボード・マウス・パッドの状態を更新し、次の 2 つへ配ります。
  1. console: キーボードのイベントを、同じ順で生のイベント（PeC の EVENT_DATA そのまま、4 byte）として渡します。受け渡しには、予約サービス `dev.coninput`（カーネルのドライバ、`FND_CAP_SVC` を持つプロセスだけが 1 ストリーム開ける。ST_READ は空なら WOULD_BLOCK）を使います。console はこれを読んで従来どおり decode します。console の外から見た動作（§8 の `CON_READ_KEY`、`CON_KEY_STATE`、Ctrl+C）は変わりません。
  2. `/dev/input` を開いているストリーム: すべてのイベント。
- FPGA の構成（`FND_PLATFORM_TANG`）には PeC のイベント FIFO がありません。そこでは `/dev/input` と `dev.coninput` は NO_MEDIA を返し、ドライバは FIFO を読みません（§15）。
- マウスの有無は PeC から分からないので、`INPUT_GET_INFO` は常に 1 を返します。パッドの `down`、スティック、トリガー、CAPS は取得時に PeC のレジスタを読み、`pressed`／`released` はイベントから積みます。

#### 12.1.2 開き方

- UID 0、mode `0x0024`（読み取りのみ）。`DEV_OPEN` は READ が必須で、WRITE は BAD_ARG です。
- 同時に開けるストリームは 1 個で、2 個目は BUSY です。dup と転送は状態を共有します。
- 最後の参照が閉じる（正常終了、fault、kill、ハンドル確保の失敗を含む）と、GRAB（§12.1.4）を解除し、ストリームの状態を捨てます。

#### 12.1.3 状態の取得 `INPUT_GET_STATE`

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1500` | `INPUT_GET_STATE` | — | データ = `fnd_input_state`（352 bytes） |
| `0x1501` | `INPUT_GRAB` | `a0` = 1 で占有、0 で解除 | — |
| `0x1502` | `INPUT_GET_INFO` | — | `a0` = 接続中のパッドの bit（bit 0〜3）、`a1` = マウスの有無（bit 0） |

`fnd_input_state` は big-endian の u32 の並びです。

| オフセット | 内容 |
|---:|---|
| `0x00` | 構造体の大きさ（352） |
| `0x04` | フラグ: bit 0 = 前回の取得以降に PeC FIFO の overflow があった、bit 1 = このストリームが GRAB 中 |
| `0x08` | VSync の通し番号（§12.2 と同じ値） |
| `0x0C` | 予約（0） |
| `0x10` | キーボード `down[8]`（HID page 7 の usage `u` は word `u/32` の bit `u%32`） |
| `0x30` | キーボード `pressed[8]` |
| `0x50` | キーボード `released[8]` |
| `0x70` | マウス X（0〜639） |
| `0x74` | マウス Y（0〜479） |
| `0x78` | マウス DX の累積（符号付き、前回の取得以降） |
| `0x7C` | マウス DY の累積 |
| `0x80` | 縦ホイールの累積 |
| `0x84` | 横ホイールの累積 |
| `0x88` | マウスボタン `down`（bit 0〜4: 左、右、中、X1、X2） |
| `0x8C` | マウスボタン `pressed` |
| `0x90` | マウスボタン `released` |
| `0x94〜0x9F` | 予約（0） |
| `0xA0 + slot × 0x30` | パッド slot 0〜3 |

パッド 1 台分（0x30 byte）:

| オフセット | 内容 |
|---:|---|
| `+0x00` | STATUS（PeC と同じ: bit 0 接続、bit 1 digital、bit 2 analog） |
| `+0x04` | ボタン `down`（PeC の BUTTONS と同じ bit） |
| `+0x08` | ボタン `pressed` |
| `+0x0C` | ボタン `released` |
| `+0x10`〜`+0x1C` | LEFT_X、LEFT_Y、RIGHT_X、RIGHT_Y（符号拡張） |
| `+0x20` | TRIGGERS（LT bit 15:0、RT bit 31:16） |
| `+0x24` | CAPS |
| `+0x28〜+0x2F` | 予約（0） |

- `pressed`／`released` と累積値は、**このストリームで前回 `INPUT_GET_STATE` を呼んでから**の変化です。取得するとこのストリームの遷移と累積を 0 に戻します。console の `CON_KEY_STATE` の遷移とは独立です（両者は互いを消費しません）。
- 同じ取得間隔の中で押して離したキーは、`pressed` と `released` の両方が立ち、`down` は 0 です。押した回数と順番は残りません。順番が必要なときはイベント（§12.1.5）を読みます。
- 応答の容量が 352 byte 未満なら LIMIT で、状態を消費しません。

#### 12.1.4 GRAB

- `INPUT_GRAB(1)` の間、ドライバはキーボードのイベントを console へ渡しません。ゲームの操作でシェルに文字が溜まらないようにするためです。console が押下を見たキーの解放だけは渡します（console の修飾キーの状態が食い違わないように）。
- GRAB 中も Ctrl+C は console へ渡します（`CON_BREAK_WAIT` による中断を効かせるため）。そのとき、押されている Ctrl を先に console へ渡してから C を渡します。
- 解除は `INPUT_GRAB(0)` か、最後の参照が閉じたときです。GRAB 中に押されていたキーの解放イベントは console へ渡しません。

#### 12.1.5 イベント `ST_READ`

- `ST_READ` は 8 byte のレコードを、要求の長さに入るだけ返します。レコードは `{u32 tick, u32 event}` で、`tick` は 100 Hz の tick の下位 32 bit、`event` は PeC の EVENT_DATA そのまま（[PeC](spec_PeC.md) の `[31:28 type, 27:24 device, 23:16 code, 15:0 value]`）です。
- 長さは 8 の倍数でなければ BAD_ARG です。イベントがなければ待たずに WOULD_BLOCK です（`/dev/sgc` と同じ）。
- ストリームごとに 256 件の待ち行列を持ちます。溢れたら新しいイベントを捨て、`fnd_input_state` のフラグ bit 0 を立てます。
- `ST_STAT` は DEVICE、mode `0x0024`、READ_ONLY、size 0。`ST_SEEK`、`ST_WRITE`、`ST_TRUNCATE` は UNSUPPORTED。

C API は `<foundation/input.h>` の `fnd_input_get_state`、`fnd_input_grab`、`fnd_input_get_info` と構造体のオフセット定数です。

### 12.2 VSync 待ち `FB_WAIT_VSYNC`

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1104` | `FB_WAIT_VSYNC` | `a0` = 前回受け取った通し番号、`a1` = タイムアウト（tick、`FND_FOREVER` 可） | `a0` = 現在の VSync の通し番号 |

- カーネルは IRQ0（VSync）の回数を u32 で数えます（wrap する）。**数えるのは `/dev/fb0` か `/dev/input` のストリームが開いている間だけ**で、そのときだけ IRQ0 を有効にします（サービスが IRQ0 を `IRQ_BIND` する契約を保つため。IRQ0 を束縛したサービスがあるときはそちらが優先で、カウンターは止まります）。これは時刻ではなくフレームの通し番号です。tick と時刻には今どおり PeC タイマーを使います（[Foundation §10.1](spec_Foundation.md#101-スケジューラ) の「IRQ0 を時刻に使ってはならない」と矛盾しません）。
- 現在の番号が `a0` と異なれば、待たずにすぐ返ります。同じなら、次の VSync まで待ちます。呼び出し側は戻り値と `a0` の差で、落としたフレームの数が分かります。
- `/dev/fb0` のストリームで、READ か WRITE のどちらかがあれば使えます。
- タイムアウトの扱いは [Foundation §7.1](spec_Foundation.md#71-タイムアウト) と同じです（0 は待たず、条件を満たさなければ WOULD_BLOCK）。待つ呼び出しは、IRQ0 の割り込みの中で起こされます（tick の 10 ms 刻みではなくフレームの内側で返る）。時間切れは呼び出しの結果 `FND_E_TIMEOUT` です。

### 12.3 SGC スプライト

**実装済み（フェーズ 2）。正は [Foundation API §9.3](spec_Foundation_API.md#93-sgc-2d-コマンド-fifo-devsgc)、実装は `foundation/kernel/sgc.c`、テストは `foundation/tests/sgc`。以下は設計の経緯です。差分: pattern offset は「プールの先頭」ではなく「SAT の後ろのパターン領域の先頭」からで、SAT は 256 エントリ分（4096 byte）を固定で取ります。**

`/dev/sgc` に、スプライトの操作を足します。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1204` | `SGC_SPRITE_INIT` | `a0` = 枚数（1〜256） | `a0` = パターン用プールの大きさ（byte） |
| `0x1205` | `SGC_SAT_WRITE` | `a0` = 先頭エントリ、`a1` = 件数、データ = 16 byte × 件数 | — |
| `0x1206` | `SGC_PATTERN_WRITE` | `a0` = プール内のオフセット、データ = パターン | — |
| `0x1207` | `SGC_SET_RESOLUTION` | `a0` = 0（320×240）か 1（640×480） | SGC の `RESOLUTION` を設定する。描画面は透明に戻る（SAT とパターンは保持） |

- `SGC_SPRITE_INIT` は、VRAM のスプライトのプール（§10.1）に SAT を置き、SAT base と sprite count を設定して全エントリを無効にします。パターンに使える残りの大きさを返します。
- `SGC_SAT_WRITE` のエントリの pattern offset（SAT の `+0x06`）は、**プールの先頭からのオフセット**で書きます。ドライバが VRAM の絶対オフセットへ直し、パターンがプールの外へはみ出すエントリは BAD_ARG で、全体を書きません。範囲は `first + count <= 枚数`。
- `SGC_PATTERN_WRITE` はプールの範囲外なら BAD_ARG です。
- どれも WRITE が必要です。最後の参照が閉じると、既存の規則どおり SGC を soft reset して保存したレジスタ（SAT_BASE、SPRITE_COUNT を含む）を戻します。

### 12.4 VPU `/dev/vpu`

**実装済み（フェーズ 3）。正は [Foundation API §9.9](spec_Foundation_API.md#99-vpu-3d-コマンド-fifo-devvpu)、実装は `foundation/kernel/vpu.c`、テストは `foundation/tests/vpu`。以下は設計の経緯です。差分: 色・Z ターゲットはドライバだけが設定し、ユーザーの `SET_TARGET` は BAD_ARG。`ST_WRITE` はコマンドの先頭からのみ受け付け、FIFO が埋まったときはコマンド境界で短く書く（1 コマンドは 1 回の IPC に収まる必要がある）。**

新しいカーネルドライバ `foundation/kernel/vpu.c` です。

- UID 0、mode `0x0036`。READ／WRITE のどちらか以上で開け、同時に 1 ストリーム（2 個目は BUSY）。WRITE 付きの open で VPU を soft reset し、色と Z のターゲットを §10.1 の領域に設定します。最後の参照が閉じると soft reset し、出力 GP を戻します。
- `ST_WRITE` は VPU のコマンド語の列（big-endian）です。長さは 4 の倍数。ドライバはコマンドを解釈し、**許可する opcode だけを FIFO へ入れます**。

| 許可する | 理由 |
|---|---|
| `0x00` END、`0x01` SET_STATE、`0x02` SET_MATRIX、`0x04` CLEAR、`0x12` DRAW_FLAT_TRIANGLE、`0x14` DRAW_TL_TRIANGLE、`0x15` SET_LIGHT、`0x16` DRAW_TL_LIT_TRIANGLE、`0x17` TEXTURE_UPLOAD、`0x18` DRAW_TEXTURED_TRIANGLE、`0x19` DRAW_TEXTURED_LIT_TRIANGLE、`0x1A` MODEL_UPLOAD、`0x1B` DRAW_MODEL、`0x7F` NOP | ペイロードにアドレスを含まない |
| **拒否**: `0x03` SET_TARGET、`0x10` DRAW_TRIANGLES、`0x11` DRAW_INDEXED | システムの物理アドレスを含み、任意の RAM の読み出しや VRAM の破壊ができるため |

- 拒否する opcode や長さの不足を見つけたら、そのコマンドの前までを投入し、BAD_ARG を返します。`a0` に投入した byte 数を返します。
- FIFO の空きに入る分だけ投入し、空きがなければ WOULD_BLOCK です（`/dev/sgc` と同じく短い書き込みがあり得ます）。大きなバッチ（`MODEL_UPLOAD` など）は、ドライバがカーネルの作業領域へコピーして DMA で投入してもかまいません（実装の選択）。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1600` | `VPU_GET_STATUS` | `a0` = W1C で消す STATUS のマスク | `a0` = STATUS、`a1` = FIFO_LEVEL、`a2` = FIFO_CAPACITY |
| `0x1601` | `VPU_SET_OUTPUT` | `a0` = 出力 GP 0〜7 | — |
| `0x1602` | `VPU_RESET` | — | soft reset し、ターゲットを設定し直す |
| `0x1604` | `VPU_SET_RESOLUTION` | `a0` = 0 (320×240) か 1 (640×480) | `RESOLUTION` を設定し、色・Z ターゲットを §10.1 の `Low`／`High` の領域へ置き直す。面は消える |
| `0x1603` | `VPU_WAIT_IDLE` | `a1` = タイムアウト（tick） | BUSY が解けたら返る |

### 12.5 ベアメタル

`cge-bare` は、§12.1〜§12.4 と同じ意味をプラットフォーム層の中で MMIO を直接使って作ります。VSync は IRQ0 のハンドラーで通し番号を数えます。ベアメタルでは保護がないので、VPU のコマンドの検査は行いません。

## 13. エディタ `cge_editor`

### 13.1 構成

- `src/bin/cge_editor.rs` のホストの Rust バイナリです。GUI はエミュレータや `music_editor` と同じ `imgui` + `imgui-wgpu` + `winit` です。
- プロジェクトは `cge.yaml`（YAML。AGENTS.md の「設定の形式は YAML」に従う）と、`assets/`、`scenes/`、ゲームの Rust クレート `game/` からなります。

```yaml
# cge.yaml
name: sample
target: foundation        # foundation | bare
heap_bytes: 2097152
scenes: [scenes/title.yaml, scenes/stage1.yaml]
palettes: assets/main.pal
assets:
  - {name: ship, kind: spr, source: assets/ship.png, frame_w: 16, frame_h: 16, group: 1}
  - {name: cube, kind: model, source: assets/cube.obj, texture: 0, color: "#FFFFFFFF"}
```

`assets` はアセットの一覧（種類 `pal`／`spr`／`tileset`／`tex`／`model`／`music`）で、`maps` はタイルマップの YAML（`tileset`、`width`、`height`、`rows`。行ごとにタイル番号を空白で区切る）の一覧です。`palettes` と `scenes` の名前はファイル名の拡張子を除いたものです。シーンは YAML で、`entities` に `sprite` か `model`（アセット名）、`x`、`y`、`z`、`rot`（度）、`scale`、`palette`、`priority`、`frame`、`flip_h`、`flip_v`、`tag` を書きます。存在しないアセットや範囲外の値は、ビルドがファイル名とアセット名つきのエラーにします。

**実装済み（フェーズ 4b の一部）**: 起動は `cge_editor <project-dir>`、新規は `cge_editor --new <dir> <name>`。状態と操作は `src/cge/editor.rs`（ホストのテストあり）、画面は `src/cge_editor_ui.rs`。ショートカットは Ctrl+S（保存）、Ctrl+Z／Ctrl+Shift+Z（アンドゥ／やり直し）、Delete。ドラッグとインスペクタの連続した編集は 1 回のアンドゥにまとまる。

### 13.2 機能

| 機能 | 内容 |
|---|---|
| アセットの取り込み | PNG、glTF、OBJ、WAV、SGUB を `tools/cge/` で変換し、結果（4bpp、RGBA4444 など）をその場で表示する。64 色の制約に収まらない画像は減色を提案する |
| パレット | 8 色 × 8 パレットの編集。スプライトごとの割り当て |
| 2D シーン | タイルマップの描画、エンティティの配置、コライダーの表示、レイヤー（GP）の順 |
| 3D シーン | モデルの配置、カメラ、ライト（最大 8）。プレビューはエミュレータの VPU（wgpu）をそのまま使い、実機と同じ見た目にする |
| ビルド | `cargo_src32.py` でゲームを WAX にし、パックを作り、Foundation のディスクイメージ（`foundation/boot/build.py --bin-dir`）に入れる |
| 実行 | エミュレータのコアをエディタの中で動かし、ゲームを起動する。フレーム予算（§5.3）をサイクル数で表示する |

**実装済み（ビルドして実行）**: エディタの「Build & Run」（F5、Run メニュー）は、保存してから別スレッドで次を行い、出力を Log に流します。`cge-tool build-game <dir>`（ビルドだけ）と `cge-tool run <dir>`（ビルドして起動）も同じ `src/cge/game.rs` を使います。

1. `build/data.cgp` を作る。
2. `foundation/boot/build.py` で Foundation を作り（`/lib/fnd.1.wal` を得る）、`cargo_src32.py` でゲームを `game.wax` にする。ソースは `<dir>/game/src/lib.rs`（`--new` が雛形を置く。無ければ `src/cge/template_game.rs.in`）。
3. `/games/<name>/{game.wax,data.cgp}` と `/etc/autorun.fsh`（[Foundation API](spec_Foundation_API.md) §12）を入れたディスクを作る。`<name>` は `a-z 0-9 - _` の 32 文字まで。
4. `cargo build --release --bin cpt32` の後、`build/run/` の設定とディスクのコピーで `cpt32` を起動する。前に起動したエミュレータは止める（Run → Stop emulator でも止められる）。

Python、Clang、Cargo（`rust-src`）が必要です。環境変数 `PYTHON`、`CLANG`、`SRC32_ROOT` で上書きできます。

ゲームの本体は `cge_fnd::player::run` で、背景、スプライト（256 枚まで）、モデルを毎フレーム描き、`Game::update` に `World` とキー入力を渡します。Esc で終了してシェルへ戻ります。テクスチャは 2042 テクセルまでです。雛形は tag 1 のエンティティを矢印キーで動かします。

**実装済み（アセットと表示）**: 「Add asset...」（ウィンドウへのファイルのドロップでも開く）でファイルを `assets/` へコピーし、変換を確かめてから `cge.yaml` に載せます。一覧の `x` は `cge.yaml` から外します（使用中は拒否、ファイルは残す）。シーンの背景はインスペクタ（何も選んでいないとき）で選びます。2D ビューは背景、モデル、スプライトの順に描き、モデルはエミュレータの VPU（ソフトウェア）で描きます（`src/cge/preview.rs`）。表の残り（glTF、WAV、減色の提案、パレット編集、カメラとライト、コライダー表示、エディタ内でのエミュレータ実行、サイクル数の表示、タイルの属性の編集）は未実装です。入力欄への貼り付け（Ctrl+V）はできません。

### 13.3 実行中の更新（ホットリロード）

最初の版は「ビルドして再起動」です。その後、UART をデバッグ用の経路にして、アセット（パックのエントリ）を実行中のゲームへ送り直す仕組みを足します（プロトコルは §15）。

## 14. 開発の順序と検証

| フェーズ | 内容 | 完了の条件 |
|---|---|---|
| 0 | Rust で書けるかの確認（§3.3） | §3.3 の表をすべて計測し、結果をこの文書に書く。C に戻す範囲を決める |
| 1 | §12.1 `/dev/input`、§12.2 `FB_WAIT_VSYNC` | testbench でキーボードとパッドの状態・イベント・GRAB を確かめる。console の既存テスト（`foundation/tests/shell`、`FND_MM=nommu` も）が通る |
| 2 | `cge` の 2D、§12.3 SGC スプライト、`examples/cge-2d` | 見本の 2D ゲームが 60 fps（VSync の取りこぼしなし）で動く。**スプライトの影（`cge::sprite`）、プラットフォーム層（`sdk/rust/cge-fnd`）、見本（64 枚）は済み。タイルマップ（BG）は未実装** |
| 3 | §12.4 `/dev/vpu`、`cge` の 3D、`examples/cge-3d` | **済み**。64 オブジェクトのシーンが 30 fps 以上で動く（計測で確定）。2026-12-03、`--cpu cached`、`examples/cge-3d` の 120 フレームは 227 VSync（31.7 fps）、`missed=107`、`max_gap=2` |
| 4 | エディタ | 見本のゲームをエディタだけで作り直せる。**進行中。済み: `src/cge/`（パックと変換、`cge.yaml`）、`cge-tool`、`cge_editor`（シーン、エンティティ、タイルマップの編集、アセットの追加と削除、背景の選択、モデルのプレビュー、ビルドして実行）、`cge::world` と `cge_fnd::player`（§13.2）。残り: ホットリロード（§13.3）、§13.2 の未実装の項目** |
| 5 | スクリプト言語の決定 | 候補（Lua 5.5、PikaPython 1.14、専用のバイトコード）について、1 命令あたりのサイクル数と典型的なゲームループのコストを測って選ぶ。**Lua と PikaPython は計測済み（§14.1）。専用のバイトコードは実装がなく未計測。言語は未決定** |

フェーズ 0 の速度の計測は、`examples/bench-c-rust` と同じ方法（同じハーネス、PeC タイマー 0 の COUNT_LO）で行います。

### 14.1 フェーズ 5 の計測結果（2026-12-03、#209）

`python examples/bench-script/run.py`（[README](../examples/bench-script/README.md)）。Foundation 上の `/bin/lua.wax`（Lua 5.5.1、Newlib 4.4.0、`-O1`、整数 64 bit、浮動小数点 binary64）と `/bin/pika.wax`（PikaPython 1.14、`-O1`、binary32）で同じ処理を実行し、`src32_testbench --cpu pipeline` のカーネル tick で測りました。Clang 20、llvmlite 0.50（LLVM 22）です。

サイクルは 48 MHz のシステムクロックで、1 反復あたりです（ループ自体の処理を含みます）。命令数は実行したバイトコード命令の数です。

| 処理（1 反復） | Lua サイクル | Lua 命令 | Lua サイクル/命令 | Pika サイクル | Pika 命令 | Pika サイクル/命令 | Pika/Lua |
|---|--:|--:|--:|--:|--:|--:|--:|
| 空のループ | 2,436 | 3 | 812 | 44,256 | 9 | 4,917 | 18 |
| 整数演算 | 6,744 | 6 | 1,124 | 121,440 | 18 | 6,747 | 18 |
| 浮動小数点演算 | 6,048 | 5 | 1,210 | 120,480 | 15 | 8,032 | 20 |
| 関数呼び出し | 8,448 | 10 | 845 | 197,280 | 17 | 11,605 | 23 |
| 組み込み関数（`abs`） | 6,672 | 8 | 834 | 5,500,800 | 14 | 392,914 | 825 |
| 配列の読み書き | 8,256 | 8 | 1,032 | 298,080 | 19 | 15,688 | 36 |
| フィールドの読み書き | 5,856 | 7 | 837 | 98,160 | 13 | 7,551 | 17 |
| 2 要素の配列の生成 | 10,368 | 9 | 1,152 | 1,377,600 | 19 | 72,505 | 133 |
| オブジェクトの生成 | 18,720 | 14 | 1,337 | 2,217,600 | 32 | 69,300 | 119 |
| ゲーム 1 フレーム（64 体） | 1,128,000 | 1,425 | 792 | 41,760,000 | 4,385 | 9,523 | 37 |

- **ゲームの 1 フレーム**は、64 体の移動、画面端の反射、自機との AABB 判定です。描画、入力、音は含みません。Lua は 1.41 フレーム分（800,000 サイクル/フレーム）、PikaPython は 52 フレーム分かかります。
- §5.3 のゲームロジックの予算 300,000 サイクルで、毎フレーム更新できるのは、この内容なら Lua で約 17 体、PikaPython では 1 体未満です。
- 参考: §3.3.1 の Rust はスプライト 256 枚の更新と SAT の書き出しが 26,733 サイクル（約 100 サイクル/枚）です。処理の内容が違うので、そのまま比べることはできません。
- 計測時は PikaPython の添字、`len`、`for` が fault したため（#210）、配列は `get()`／`set()` で測っています。#210 は計測の後に修正しましたが、添字では測り直していません。組み込み関数と生成の遅さは #211 です。
- 起動（プロセス生成、読み込み、空のスクリプト）は Lua が約 2.1 秒、PikaPython が約 2.4 秒です。サイズは `lua.wax` が 1,700,776 byte、`pika.1.wal` が 1,039,708 byte です。
- 精度: 時間は 10 ms の tick で測ります。空のスクリプトの時間を引き（ゲームはフレーム数の差）、1 回だけ実行した値です。ゲームの Lua の値は差が 47 tick なので、数 % の誤差があります。
- 未計測: 専用のバイトコード、Lua の 32 bit 構成（`LUA_32BITS`）、`-O2`、GC の停止時間、Rust の関数をスクリプトから呼ぶコスト（組み込み関数で代用）。

計測からの案（未決定）:

- PikaPython は、現状の移植では採用できません（#211 の速度、#213 の内包表記）。
- Lua も、毎フレームの全エンティティの処理には使えません。使うなら、イベント、ステージ進行、少数の特別な敵のように呼び出しの少ない処理に限り、移動と衝突は Rust に置きます。

テスト:

- `cge` のコアは、ホストで `cargo test`（固定小数点、binary32 への変換、衝突、パックの読み込み）。binary32 への変換は、全 `Fx` の代表値について Rust の `as f32` の結果とビット単位で比べます。
- デバイス API は `foundation/tests/` に `input`、`vpu` を足し、testbench で確かめます。**testbench にはゲームパッドとマウスを入力する手段がありません**（キーボードの `--type` だけ）。フェーズ 1 で `--pad`／`--mouse` に相当するオプションを足します。
- 見本のゲームは、testbench の `--dump-pcg` と VRAM の比較で画面を確かめます。

## 15. 未決事項

| 論点 | 現在の案 |
|---|---|
| エンジンの名前 | 仮に CGE |
| FPGA（Tang）での入力 | PeC のイベント FIFO がないので、`/dev/input` は NO_MEDIA。FPGA に FIFO を入れるか、状態レジスタだけでドライバを作るかを決める |
| console とドライバの間のキーの受け渡し | カーネルの待ち行列を console が読む方式を、実装時に [Foundation](spec_Foundation.md) に定める |
| ビットマップ GP のスクロール | ハードウェア拡張の候補。入れば §8.2 の全画面 DMA が不要になる |
| ダブルバッファ | `/dev/vpu`、`/dev/sgc` にはある（[Foundation API 仕様](spec_Foundation_API.md)）。エンジンで使うか決める |
| VRAM の割り当て | §10.1 は「エンジンが画面を占有している間」の固定配置。複数のプロセスが画面を分け合う場合の割り当て器はカーネルに要る |
| 音楽の再生 | `sgubplay` の C の再生処理をリンクするか、Rust に移すか（フェーズ 2） |
| ベアメタルでのパック | IDC ディスクから読むか、`.bin` に連結するか |
| ホットリロードのプロトコル | UART の上のフレーム形式（フェーズ 4） |
| スクリプト言語 | 未決定。計測は §14.1（Lua 5.5 はイベント程度の処理なら使える速度、PikaPython 1.14 は現状では不可）。固定小数点を型に持つ専用のバイトコードは未計測 |
