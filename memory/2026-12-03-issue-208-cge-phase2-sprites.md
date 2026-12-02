# CGE フェーズ 2: SGC スプライトと 2D の見本（Issue #208 の続き）

- 実装: `foundation/kernel/sgc.c`（`SGC_SPRITE_INIT`／`SAT_WRITE`／`PATTERN_WRITE`／`SET_RESOLUTION`）、`sdk/rust/cge/src/sprite.rs`（SAT のエントリと影、変わった区間だけを書く）、`sdk/rust/cge-fnd`（`/dev/sgc`・`/dev/fb0`・`/dev/input` の Rust ラッパー）、`examples/cge-2d`。API の正は `doc/spec_Foundation_API.md` §9.3。
- **pattern offset の基準は「SAT の後ろのパターン領域の先頭」**（VRAM `0x23000`）。仕様の草案は「プールの先頭」だったが、SAT を 256 エントリ分（4096 byte）固定で取り、戻り値（905,216 byte）と一致させた。ドライバが SAT の `+0x06` へ `0x23000` を足す。有効なエントリだけ範囲を検査し、無効なエントリは検査しない（オフセットだけ直す）。
- ドライバは VRAM を `fb.c` の `fb_vram_write`（ワード単位の書き込み）で書く。外部 VRAM への CPU 書き込みは 1 回ごとに高いので、byte 単位のループにしない。
- **`/dev/fb0` を閉じると、開いている間に console へ出した文字は消える**（fb が保存した文字面を戻すため）。見本は結果を、デバイスを閉じたあとに表示する（`play()` が戻ってから `println!`）。
- **WAX のコマンド名にハイフンは使えない**（イメージ ID は `[a-z][a-z0-9_]*`）。`examples/cge-2d` のコマンドは `cge2d`。
- Rust の見本のテストは `foundation/tests/rust`（`cge2d 120` が `missed=0 max_gap=1` を出すこと、`cge2d 20 hold` で静止したスプライトの画素が見えること）。`FND_MM=nommu` でも通す。
- SGC のテスト（`foundation/tests/sgc`）に、範囲外・無効な操作の BAD_ARG、スプライトの画素（320×240 と 640×480 の scale 2）を足した。ゲストは `sgccheck s`／`h`。
- 未実装: タイルマップ（BG）、パレット編集、回転パターンの生成、`cge-bare`（ベアメタル）、SGC 文字（HUD）の層。
