# Foundation API 仕様 v1

FPGA 専用の `--platform tang-console` では `/dev/con` と UART を使う。UART はカーネルが持ち、console は
`dev.conserial` を通して入出力する（[SLINK 仕様](spec_SLINK.md)）。PeC 入力窓の grant はない。
端末は 80×30、表示設定は 80 のみとし、40 列・8×16 の要求には `FND_E_UNSUPPORTED` を
返す。カーソル座標と ANSI 解析状態は従来の処理で保持し、物理キーボード状態は空である。
画面・音源・乱数デバイスの lookup は `FND_E_UNSUPPORTED` を返す。FS2 は RAM ディスク
上で通常のファイル API を提供する。電源断・RAM ディスクの再ロードで内容は失われる。

Revision 0.1、2026-10-24。Status: **ドラフト（主要な設計判断は確定、一部実装）**。libfnd は起動、ストリーム、ファイル・cwd、ディレクトリ列挙、プロセス、コンソールの一部を実装し、fs／consoleサービスをIPCで呼びます。現在の提供範囲は [`foundation/include/foundation/fnd.h`](../foundation/include/foundation/fnd.h) と [sol API](../sol/foundation/README.md) を参照してください。本書は Foundation OS のサービス間プロトコルと、アプリ向けライブラリ libfnd の API を定めます。対象は、ストリーム（ファイル、コンソール、デバイス）、fs サービスのセッションとパス操作、ディレクトリの列挙、コンソールの入出力、起動ブロックと標準ストリーム、プロセスの起動、名前照合、API のエラーコードです。カーネル ABI は [spec_Foundation.md](spec_Foundation.md)、ディスク形式と VFS の意味は [spec_FS2.md](spec_FS2.md)、シェルは [spec_Foundation_shell.md](spec_Foundation_shell.md) を参照してください。本書と [実装案](foundation_os_plan.md) が異なる場合は本書が優先します。

「〜しなければならない (MUST)」「〜してはならない (MUST NOT)」「〜してよい (MAY)」は規範的な要求を表します。

## 1. 範囲

| 項目 | 内容 |
|---|---|
| プロトコル | [Foundation §8](spec_Foundation.md) の IPC（`fnd_msg`、`ipc_call`、ハンドル転送）の上に載る、サービスとクライアントの約束 |
| サービス | fs（`svc_lookup("fs")`）、console（`svc_lookup("console")`）、デバイスサービス |
| ライブラリ | libfnd（`foundation/lib/fnd`、C11、WAL `fnd` 1.5 または静的リンク） |
| ヘッダ | `foundation/include/foundation/{fnd.h,api.h}`。`api.h` は本書の番号と構造体、`fnd.h` は libfnd の関数 |

本書が定めないもの：

- FS2 の媒体上の構造と、各操作の意味（権限、BUSY、DIRTY など）は FS2 仕様に従います。本書は、それをどの IPC で呼ぶかと、エラーの数値を定めます。
- disk サービスと fs の間のプロトコル、init の起動設定の形式。
- sol 向けには [`sol/foundation/libfnd.sol`](../sol/foundation/libfnd.sol) から現在の C 実装を呼べます。[値・構造体・リンク方法と未対応操作](../sol/foundation/README.md) は別記します。仕様のみの API も含めて全操作が実装済みという意味ではありません。

## 2. 共通規約

### 2.1 メッセージ

- 要求は `fnd_msg` の `op` に操作コードを入れ、引数を `a0`〜`a3` と `buf`/`len` に入れます。使わない引数は 0 にしなければなりません。
- 応答の `op` には結果（`i32`）を入れます。0 以上は成功、負はエラーです（§3）。`ipc_call` 自体の結果（R1）は配送の成否で、操作の結果は応答の `op` にあります（[Foundation §8.3](spec_Foundation.md)）。
- 応答の値は `a0`〜`a3` に入れ、データは応答の `buf`/`len` で返します。
- 未知の `op` には `FND_E_UNSUPPORTED` を返します。そのオブジェクトの種類で使えない操作（ファイルに対するコンソール操作など）も同じです。
- 予約欄が 0 でない要求には `FND_E_BAD_ARG` を返します。

### 2.2 値の表し方

- 64-bit の値（ファイルの位置、大きさ、時刻の秒）は 2 つの語で渡し、上位語を先にします（`a1` = 上位、`a2` = 下位など）。構造体の中でも上位語を先に置きます。
- 符号付きの 64-bit 値（時刻の秒、SEEK の移動量）は 2 の補数です。
- 文字列は UTF-8 で、IPC のデータでは NUL で終端せず、`len` で長さを表します。NUL を含む文字列は `FND_E_BAD_PATH`（パス）または `FND_E_BAD_ARG`（その他）です。
- 1 回の転送のデータは 4096 bytes（`FND_IPC_MAX_DATA`）までです。

### 2.3 操作コードの範囲

| 範囲 | 用途 |
|---|---|
| `0x0000` | 予約 |
| `0x0001–0x00FF` | ストリーム操作（§5）。すべてのストリームに共通 |
| `0x0100–0x01FF` | fs セッション操作（§6） |
| `0x0200–0x02FF` | ディレクトリ操作（§7） |
| `0x0300–0x03FF` | デバイスサービスの操作（§9） |
| `0x0400–0x04FF` | pipe サービスの操作（§9.5） |
| `0x0500–0x05FF` | fs と netfs の間、netfs の操作（§9.7） |
| `0x1000–0x10FF` | コンソール操作（§8） |
| `0x1100–0x11FF` | VDPビットマップ／CLUT操作（§9.1） |
| `0x1200–0x12FF` | SGC 状態・出力GP・リセット・スプライト・解像度（§9.3） |
| `0x1300–0x13FF` | SGU FIFO DAC 操作（§9.2） |
| `0x1400–0x14FF` | CNET ソケット操作（§9.6） |
| `0x1500–0x15FF` | PeC 入力 `/dev/input`（§9.8） |
| `0x1600–0x16FF` | VPU 3D コマンド FIFO `/dev/vpu`（§9.9） |
| `0x1700–0x17FF` | pty マスターの操作（§9.10） |
| `0x8000–0xFFFEFFFF` | 各サービスの独自操作 |
| `0xFFFF0000–` | カーネルの通知（[Foundation §8.5](spec_Foundation.md)） |

## 3. エラーコード

カーネルの -1〜-63（[Foundation §4](spec_Foundation.md)）に加えて、次を定めます。FS2 仕様の意味上のエラー名は、右の列のとおりに対応させます。

| 値 | 名前 | FS2 の名前・意味 |
|---:|---|---|
| -64 | `FND_E_NOT_DIR` | パスの途中、またはディレクトリを要求した場所がディレクトリでない |
| -65 | `FND_E_IS_DIR` | ファイルを要求した操作の対象がディレクトリ |
| -66 | `FND_E_NOT_EMPTY` | 空でないディレクトリの rmdir |
| -67 | `FND_E_BAD_PATH` | BAD_PATH。空のパス、不正な名前、不正な UTF-8 |
| -68 | `FND_E_NAME_TOO_LONG` | NAME_TOO_LONG |
| -69 | `FND_E_NO_SPACE` | NO_SPACE |
| -70 | `FND_E_CROSS_DEVICE` | CROSS_DEVICE。別 mount への rename |
| -71 | `FND_E_INTERRUPTED` | Ctrl+C による入力待ちの中断（§8.4） |
| -72 | `FND_E_NEEDS_FSCK` | DIRTY の媒体の通常 mount を拒否した（FS2 §9.1） |
| -73 | `FND_E_STALE` | ネットワークの相手がセッションやファイルを失った（[L3P](spec_NET_L3P.md) の結合が壊れた後の操作、[CFP](spec_NET_FP.md) の無効になった fid） |

- -74〜-255 は予約です。
- FS2 の EXISTS、BUSY、LIMIT、ACCESS、READ_ONLY、FORMAT、UNSUPPORTED、NO_MEDIA、IO、NOT_FOUND は、カーネルの同名のコードを使います。
- 文字列への変換は `fnd_strerror`（§11.9）が行います。

## 4. オブジェクトとハンドル

### 4.1 種類

サービスがクライアントに渡すオブジェクトは、すべてカーネルの CHANNEL です。ユーザーサービスは自分の PORT から `chan_create` で CHANNEL を作り、badge でオブジェクトを区別します。カーネルドライバの CHANNEL は PORT を持たず、`ipc_call` 内で同期実行します（§9.1）。複製・転送・プロセス終了時の close は通常の CHANNEL と同じです。

| オブジェクト | 作る操作 | 使える操作 |
|---|---|---|
| fs セッション | `svc_lookup("fs")`、`FS_SESSION_NEW` | §6 |
| ストリーム | `FS_OPEN`、`DEV_OPEN`（ファイル、コンソール、デバイス）、`PIPE_OPEN`（pipe の両端） | §5。コンソールなら §8 も |
| ディレクトリ | `FS_DIR_OPEN` | §7 |

- 開いたファイル 1 つが 1 つの CHANNEL です。libfnd のファイルハンドルは、カーネルのハンドル番号そのものです（実装案 §4.4 の「別の名前空間」という案は採らない）。
- そのため、同時に開けるオブジェクトの数は、プロセスのハンドル表（63 個）から他の用途を引いた数です。

### 4.2 ケーパビリティとしての扱い

- CHANNEL を持つプロセスは、そのオブジェクトを開いたときに許可された操作だけを行えます。許可は開いた時点の資格情報と mode で決まり、後から変わりません（[FS2 §8・§11.2](spec_FS2.md)）。
- CHANNEL は IPC のハンドル転送や `proc_spawn` の `handles` で他のプロセスへ渡せます。渡した先でも許可は同じで、広がることはありません。
- `handle_dup` や `proc_spawn` で複製したハンドルは、同じオブジェクトを指します。ファイルの位置も共有します。
- サービスは、要求本文の PID や UID の自己申告を信用してはなりません。オブジェクトの識別には badge だけを使います。

### 4.3 後始末

- クライアントは `handle_close` でオブジェクトを閉じます。専用の CLOSE 操作はありません。
- オブジェクトを指す最後のハンドルが閉じられると（プロセスの終了を含む）、サービスに `FND_NOTIFY_CLIENT_GONE` が届きます。サービスはその badge のオブジェクトを解放しなければなりません。未完了の書き込みバッファがあれば、解放の前に書き出します。
- サービスが終了すると、クライアントの操作は `FND_E_PEER_GONE` になります。

### 4.4 badge の割り当て

- `svc_lookup` で得た CHANNEL の badge は、カーネルが割り当てます（bit 31 = 1）。fs ではこれが初期セッションです。
- サービスが `chan_create` で作る CHANNEL の badge は 1〜`0x7FFFFFFF` で、サービスが割り当てます。値の意味（オブジェクト表の添字と世代など）はサービスが決めます。解放した badge を、同じ PORT の別のオブジェクトにすぐ再利用してはなりません（古い CLIENT_GONE と区別できなくなるため）。

## 5. ストリームプロトコル

すべてのストリーム（ファイル、コンソール、デバイス）は、次の操作を受け付けなければなりません。種類として意味のない操作は `FND_E_UNSUPPORTED` を返します。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x0001` | `ST_READ` | `a0` = 最大 byte 数（1〜4096） | データ。`len` = 読んだ byte 数。0 は EOF |
| `0x0002` | `ST_WRITE` | データ（1〜4096 bytes） | `a0` = 書いた byte 数 |
| `0x0003` | `ST_SEEK` | `a0` = whence（0 SET、1 CUR、2 END）、`a1:a2` = 移動量（i64） | `a0:a1` = 新しい位置 |
| `0x0004` | `ST_STAT` | — | データ = `fnd_stat`（§10.1） |
| `0x0005` | `ST_TRUNCATE` | `a1:a2` = 新しい長さ | — |
| `0x0006` | `ST_SYNC` | — | — |

- `ST_READ` が返すのは、`a0` とクライアントの受信容量の小さい方までです。ファイルでは、EOF でなければ要求どおりの長さを返します（途中で短くなるのは EOF のときだけ）。デバイスとコンソールは、1 byte 以上が揃うまで応答を保留し、揃った分だけ返してよいです。
- `ST_WRITE` は、ファイルでは全部を書くかエラーです。エラーの場合、書き込み済みの先頭部分が残ることがあります（FS2 §9.1）。`APPEND` で開いたストリームは、毎回その時点の末尾に書きます。
- 読み取り権限のないストリームへの `ST_READ`、書き込み権限のないストリームへの `ST_WRITE` と `ST_TRUNCATE` は `FND_E_ACCESS` です。
- `ST_SEEK` で負の位置になる場合は `FND_E_BAD_ARG` です。末尾より先へは移動でき、そこへの書き込みで生じる穴は 0 で埋まります（FS2 §9）。コンソールとシーク不可のデバイスは `FND_E_UNSUPPORTED` です。
- コンソールに対する `ST_SYNC` は何もせず成功します。

## 6. fs セッションプロトコル

### 6.1 セッション

- セッションは fs のクライアントを表し、資格情報（UID）と cwd を持ちます。
- `svc_lookup("fs")` で得た CHANNEL は新しいセッションで、cwd は `/` です。
- v1 では、すべてのセッションの UID は 0 です（[FS2 §8](spec_FS2.md) の単一ユーザー運用）。これはユーザー分離ではありません。UID を認証する経路は、カーネル ABI の拡張と一緒に定めます。
- セッションの CHANNEL も §4.2 のとおり転送できますが、転送先と cwd を共有することになります。子プロセスには `FS_SESSION_NEW` で作った別のセッションを渡してください。

### 6.2 パスの渡し方

- パスは要求のデータ（`buf`/`len`）で渡します。長さは 1〜4096 bytes です。0 bytes は `FND_E_BAD_PATH`、4096 を超えるものは送れません（libfnd が `FND_E_NAME_TOO_LONG` を返す）。
- 相対パスは、fs がそのセッションの cwd から解決します。libfnd はパスを書き換えずに送ります。途中の `..` を文字列操作で消してはなりません（FS2 §11.1）。絶対化した後の長さにも 4096 bytes の上限を適用し、超えれば `FND_E_NAME_TOO_LONG` です。
- 実装案 §7 の「libfnd が絶対パスに変換して送る」は採りません。cwd の生存参照を持つ fs が解決する方が、改名や削除との整合を一か所で扱えるためです。

### 6.3 操作

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x0100` | `FS_OPEN` | パス、`a0` = flags（§6.4）、`a1` = 作成時の mode | `a3` = ストリーム（`XFER_HANDLE`）、`a0` = 種類（§10.1） |
| `0x0101` | `FS_STAT` | パス | データ = `fnd_stat` |
| `0x0102` | `FS_DIR_OPEN` | パス | `a3` = ディレクトリ（`XFER_HANDLE`） |
| `0x0103` | `FS_MKDIR` | パス、`a1` = mode | — |
| `0x0104` | `FS_UNLINK` | パス | — |
| `0x0105` | `FS_RMDIR` | パス | — |
| `0x0106` | `FS_RENAME` | データ = 旧パスと新パスを連結したもの、`a0` = 旧パスの byte 数 | — |
| `0x0107` | `FS_CHMOD` | パス、`a0` = mode | — |
| `0x0108` | `FS_CHOWN` | パス、`a0` = UID | — |
| `0x0109` | `FS_SYNC` | パス（そのパスを含むボリューム） | — |
| `0x010A` | `FS_CWD_SET` | パス | — |
| `0x010B` | `FS_CWD_GET` | — | データ = cwd の絶対パス |
| `0x010C` | `FS_SESSION_NEW` | — | `a3` = 新しいセッション（`XFER_HANDLE`）。資格情報は同じ、cwd は複製 |
| `0x010D` | `FS_VOLUME_INFO` | パス | データ = `fnd_volinfo`（§10.3） |

- mode に `0xFFFFFFFF`（`FND_MODE_DEFAULT`）を渡すと FS2 の既定値（ファイル `0x0034`、ディレクトリ `0x003D`）になります。それ以外で bit 6〜15 が 0 でなければ `FND_E_BAD_ARG` です。
- 権限、BUSY、予約名、mount 境界、DSFS の読み取り専用などの意味は FS2 §8〜§11 に従います。
- `FS_RENAME` では、2 つのパスの合計が 4096 bytes 以下でなければなりません。超える組み合わせは v1 では `FND_E_NAME_TOO_LONG` です（パスを切り詰めて操作してはならない）。
- `FS_CWD_GET` の結果が受信容量に収まらない場合、fs は `FND_E_LIMIT` を返します（[Foundation §8.2](spec_Foundation.md)）。cwd は 4096 bytes 以下なので、4096 bytes の容量を用意すれば必ず収まります。
- `FS_CWD_SET` の対象はディレクトリで、探索権限（X）が必要です。

### 6.4 `FS_OPEN` の flags

| bit | 名前 | 意味 |
|---:|---|---|
| 0 | `READ` | 読み取り。R 権限が必要 |
| 1 | `WRITE` | 書き込み。W 権限が必要 |
| 2 | `CREATE` | なければ作る（親の W + X が必要） |
| 3 | `EXCL` | `CREATE` と一緒に使い、すでにあれば `FND_E_EXISTS` |
| 4 | `TRUNC` | 長さを 0 にする。`WRITE` が必要 |
| 5 | `APPEND` | 書き込みを常に末尾へ。`WRITE` が必要 |
| 6 | `EXEC` | 実行のための読み取り。R と X の両方が必要。`WRITE` とは併用できない |

- `READ`、`WRITE`、`EXEC` のどれもない場合と、矛盾する組み合わせは `FND_E_BAD_ARG` です。
- ディレクトリを `FS_OPEN` すると `FND_E_IS_DIR` です。列挙には `FS_DIR_OPEN` を使います。
- `/dev` のノードを開くと、fs はデバイスサービスにそのストリームを作らせ（§9）、受け取った CHANNEL をそのままクライアントへ転送します。ノードの UID、mode、許可する flags は起動設定で決まります（FS2 §11.1）。

## 7. ディレクトリの列挙

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x0200` | `DIR_NEXT` | — | データ = エントリ（§10.2）を詰めたもの、`a0` = 件数。0 件なら終わり |
| `0x0201` | `DIR_REWIND` | — | — |

- 1 回の応答には、受信容量に収まるだけのエントリを入れます。1 件も入らない容量なら `FND_E_LIMIT` です。容量を 1096 bytes（エントリの最大）以上にすれば必ず 1 件は入ります。
- 列挙の順序は規定しません（FS2 §9）。並べ替えが必要なら、クライアントが行います。
- `.` と `..` は返しません。ルートでは、VFS の予約名（`dev`、`dd`、`os`、`tmp`）を 1 回だけ返します。
- 列挙中にディレクトリが変更された場合、変更されたエントリを返すかどうかは規定しません。ただし、同じエントリを 2 回返してはなりません。
- ディレクトリを開くには R + X が必要です（FS2 §8 の list）。

## 8. コンソール

console サービスは、画面（PCG/VDP）とキー入力を受け持ちます。コンソールのストリームは `/dev/con` を開くか、init が起動時に渡します。

FPGA 等での検証用に、console は PeC UART にも常時入出力を複製します。`ST_WRITE` と行編集のエコーは PCG と UART の両方へ出力し、UART だけ LF を CRLF に変換します（既存 CRLF はそのまま、呼び出し境界をまたぐ CR も保持）。UTF-8 と ANSI のバイト列はそれ以外変換しません。`CON_CLEAR`、`CON_SET_CURSOR`、`CON_SET_COLOR` は UART にも ANSI シーケンスを送ります。`CON_SET_DISPLAY` 成功時は UART も消去・ホームしますが、端末サイズの変更は要求しません。サイズ・カーソル位置の問い合わせは PCG の状態を返します。

UART 受信は PeC キーボードと共通のキー待ち行列へ追加し、`LINE`／`RAW`、`CON_READ_KEY`、Ctrl+C の待機に同じ規則を適用します。ポーリングはメッセージ処理間と最長1 tick（10 ms）の受信待ち後に行い、1回でキーボードを先に処理し、UART は最大256キーまで処理します。キュー満杯時は後着キーを捨てます。UART は UTF-8（分割受信可）、CR／LF／CRLF の Enter、BS／DEL の Backspace、Tab、制御バイトの Ctrl+文字（特に Ctrl+C/D）を扱います。矢印・Home／End は `ESC [ A/B/C/D/H/F` と `ESC O A/B/C/D/H/F`、Home／End／Delete は `ESC [ 1~/4~/7~/8~/3~` を扱います。単独 ESC は5 tick（50 ms）待って確定し、未完の CSI も同じ期限で破棄します。不正 UTF-8 の完結列や不正先頭バイトは U+FFFD、継続中に別の先頭バイトを受けた場合はそこから再同期します。PageUp／PageDown は `ESC [ 5~/6~`、Shift+Tab は `ESC [ Z` です。xterm の修飾付き形式（`ESC [ 1;m A` や `ESC [ 5;m ~`。`m` − 1 の bit 0 Shift、bit 1 Alt、bit 2 Ctrl、`m` は 8 まで）は修飾キーとして扱います。UART 入力は物理 HID の押下状態を持たず、`CON_KEY_STATE` には現れません。

console は UART の MMIO に触れません。回線はカーネルの SLINK ドライバ（[SLINK 仕様](spec_SLINK.md)）が持ち、console は `dev.conserial` を読み書きします。互換モードでは回線のバイト列そのもの、SLINK モードでは CONSOLE チャネルです。互換モードでは `/dev/uart0` と受信キューを共有するため、console 動作中に同デバイスを直接読むと入力を取り合います。通常の対話には `/dev/con` を使ってください。シリアル端末は UTF-8・ANSI、ローカルエコーなしで接続します。

### 8.1 出力

- `ST_WRITE` のデータは UTF-8 のテキストです。LF は改行（行頭へ戻って次の行）、CR は行頭へ戻る、BS は 1 文字戻る、TAB は次の 8 桁境界へ進む、として扱います。ESC から始まるシーケンスは §8.1.1 のサブセットを解釈し、その他の制御文字は表示しません。
- ASCII のほか、私用文字 **U+E000–U+E0FF** を PCG の字形番号 **0x00–0xFF** に直接対応させます。UTF-8 の3バイトで送り、字形 0x00、0x09、0x0A、0x1B も制御動作を起こさず1セルへ表示します。ANSI の色・反転・折返しは通常の文字と同じです。字形の形状は設定済み PCG フォントに従い、フォントや CLUT は変更しません。この範囲以外の非 ASCII 表示対象文字は、8×16表示（§8.1.2）の全角文字（下記）を除いて `?` です。UTF-8 の1文字は1回の `ST_WRITE` 内に収めてください。
- **全角文字（8×16表示のみ）**：JIS X 0208 の文字（U+00A2 など一部の記号、かな、記号、全角英数、漢字）と U+FFFD は、UTF-8 から UTF-16 の code unit（BMP）へ変換し、PCG mode 3 の2 byte文字として **2セル幅**で表示します（左セルが上位 byte、右セルが下位 byte で、前景属性 bit 7:6 = `01`／`10`。[VDP 仕様](spec_VDP.md) 2.1）。色・反転はANSIの現在値が2セルに同じく適用されます。JIS X 0208 以外のBMPの文字も、ディスクの `/lib/unifont.lzb`（下記）が読めれば、字形があるものを同じく2セル幅で表示します（U+00A0 未満と私用領域 U+E000–U+F8FF を除く）。補助平面の文字、字形のない文字、読めないブロックの文字、40列・80列（8×8）表示では従来どおり `?` 1セルです。
  - 全角文字は行をまたぎません。最終列では、その列を空白にして次の行の先頭へ折り返してから表示します（スクロールも通常どおり）。
  - BS は全角文字を1文字として扱い、2セル戻ります。全角文字の片方のセルへ別の文字を書く、または消去（`ESC [ K`、`ESC [ J` など）が片方だけに及ぶと、残ったもう片方は空白（元の色）になります。カーソルの移動（`ESC [ C`／`D`／`H` など）、`CON_SET_CURSOR`、`CON_GET_SIZE` の列数は常にセル単位です。
- 画面の最下行を越えるとスクロールします。

#### 8.1.1 ANSI 出力サブセット

7-bit の `ESC`（0x1B）を使います。`CSI` は `ESC [`、`n` は十進数です。移動量・座標の省略または 0 は 1、消去モードと SGR の省略は 0 です。座標は **行、桁の順で 1 から**指定し、画面外は端へ丸めます。相対移動はスクロールしません。

| シーケンス | 動作 |
|---|---|
| `CSI n A/B/C/D` | 上／下／右／左へ n セル |
| `CSI n E/F` | n 行下／上の行頭へ |
| `CSI n G`、`CSI n d` | 桁／行を絶対指定（他方は保持） |
| `CSI row ; col H` または `f` | 行・桁を絶対指定。`CSI H` は左上 |
| `CSI n J` | 0: カーソルから画面末尾、1: 画面先頭からカーソル、2: 画面全体を消去 |
| `CSI n L`／`CSI n M` | カーソル行に n 行を挿入／カーソル行から n 行を削除。カーソル行から画面の最下行までが下／上へ動き、入る行は現在の色の空白。カーソルは行頭へ。省略と 0 は 1 |
| `CSI n K` | 0: カーソルから行末、1: 行頭からカーソル、2: 行全体を消去 |
| `CSI s/u`、`ESC 7/8` | カーソル位置のみ保存／復元（共通の保存先） |
| `CSI ? 25 h/l` | カーソル表示／非表示 |
| `CSI p ; ... m` | SGR。以下の属性を左から適用 |

消去はカーソル位置を含み、現在の前景・背景色を持つ空白で埋めます。カーソル位置とスクロール位置は変えません。全消去後に左上へ移るには `ESC [ 2 J ESC [ H` を送ります（表記中の空白は送りません）。従来の `CON_CLEAR` は左上へ移動し、スクロールと解析途中のシーケンスをリセットしますが、色・カーソル可視性・保存位置は保持します。

SGR は `0`（属性初期化）、`1`／`22`（前景の高輝度化／解除）、`7`／`27`（反転／解除）、`30–37`／`40–47`（前景／背景の基本8色）、`90–97`／`100–107`（高輝度8色）、`39`／`49`（前景／背景の既定色）に対応します。初期状態と `SGR 0` は高輝度白の前景、黒の背景、高輝度化・反転なしです。`1` は基本8色の前景だけを高輝度にし、背景や既に高輝度の前景には作用しません。

色番号は ANSI 順（黒、赤、緑、黄、青、マゼンタ、シアン、白）を 0–7、高輝度版を 8–15 とします。`CON_SET_COLOR` も同じ番号を使い、高輝度化と反転を解除します。PCG の既存 RGB222 CLUT の index `[0,32,8,40,2,34,10,42,21,53,29,61,23,55,31,63]` へ対応づけ、CLUT 自体は書き換えません。他の描画機能が CLUT を変更した場合はその色になります。

解析状態・色・保存位置・カーソルは画面全体で共有し、別ストリームや別プロセスにも引き継がれます。シーケンスは複数の `ST_WRITE` に分割できます。各書き込みは到着順に連結して解析し、プロセス終了時には自動リセットしません。アプリは終了前に `SGR 0` と必要なカーソル表示復帰を送ってください。入力キー形式は変えず、端末応答も生成しません。

未対応の CSI／ESC は最終 byte まで消費して無視します。CSI は最大16引数、各値0–9999で、超過・不正な引数や中間 byte を持つ CSI は全体を無視します。未対応 SGR 属性は無視し、`38/48;5;n` と `38/48;2;r;g;b` は色情報をまとめて読み飛ばします（256色・RGB色は未対応）。OSC は BEL または `ESC \`、DCS／SOS／PM／APC は `ESC \` まで内容を捨て、保存用バッファは使いません。CAN／SUB は途中のシーケンスを中止し、CSI／ESC の途中の新しい ESC は解析をやり直します。途中のその他の C0 と DEL は無視します。8-bit CSI、下線・点滅、スクロール領域（`CSI r`）、代替画面、端末問合せは未対応です。

シーケンスの意味は [XTerm Control Sequences](https://invisible-island.net/xterm/ctlseqs/ctlseqs.html) を参照し、対応範囲・制限は本節を優先します。従来の LF の行頭復帰、TAB の空白書き込み、右端での即時折り返しは維持します。

#### 8.1.2 コンソール表示モード

表示モードは入力の `LINE`／`RAW` とは独立です。起動時は80列×30行、8×8字形です。すべてのコンソールストリームは同じ表示モードを共有します。

| `CON_SET_DISPLAY` の `a0` | 定数 | 列×行 | 字形 | 解像度 |
|---:|---|---|---|---|
| 0 | `FND_CON_DISPLAY_40` | 40×30 | 8×8 | 320×240 |
| 1 | `FND_CON_DISPLAY_80` | 80×30 | 8×8 | 640×240 |
| 3 | `FND_CON_DISPLAY_8X16` | 80×30 | 8×16 | 640×480 |

定義済み以外の値（2を含む）は `FND_E_BAD_ARG` とし、画面も状態も変更しません。成功時は同じモードの再指定でも画面を現在色で消去し、カーソル・スクロール・保存カーソルを左上へ戻し、解析途中のANSIシーケンスを中止します。色・高輝度化・反転・カーソル可視性・入力モード・入力キューは保持します。`CON_GET_SIZE` と `CON_SET_CURSOR` の範囲検査、ANSIの移動・消去・折返し、BS／TABとスクロールは選択後の列数とセル高に従います。mode 3のスクロールは1行16 pixelです。

8×16は専用VRAM `0x10021000`–`0x10021FFF` の既存字形を使います。Foundationは起動・表示切替（同じモードの再指定を含む）・消去・スクロールでフォント領域を読み書きしません。GUIエミュレータの `config.yaml` の `pcg.font_8x16`、またはlauncherの `PCG font 8x16` で事前に4096 byteのrawフォントを読み込んでください。未設定で領域が空なら8×16の文字は表示されません。既存8×8フォントの2バンクも保持します。UTF-8の表示範囲はASCIIと私用文字 U+E000–U+E0FF（§8.1）で、8×16表示ではさらにJIS X 0208の全角文字（2セル、§8.1）です。それ以外の表示対象文字は `?` です。コンソールのMMIO grantはVDPレジスタ・文字/属性面・PeC入力と、全角フォント領域（下記）だけで、この1 byte用フォント領域は含みません。

全角フォントは、起動時には置かず、コンソールが最初に8×16表示へ切り替えたときに一度だけ VRAM `0x10200000`–`0x103FFFFF` へ書き込みます（`WIDE_FONT_BASE` = `0x00200000`、code unit `u` の字形は `0x200000 + u * 32`）。字形は共通ROM（`assets/unifont-bmp.chr`）の JIS X 0208 の文字と U+FFFD で、Jiskan16 収録字形を優先し、残りは GNU Unifont を使い、ビルド時に `foundation/boot/wide_font.py` が生成しコンソールのイメージ（約240 KiB）へ含めます。BMPの残り（全体で約2 MiB）は、ディスクの `/lib/unifont.lzb` から必要になった分だけ読み込みます。形式は big-endian の `"UFB1"`、ブロック数（64）、ブロックごとの offset と size（8 byte、size 0 は空白）の表、続いて code unit 1024個（32 KiB）ごとの LZMA-Alone ストリーム（ヘッダーに展開サイズを持つ）です。コンソールは、そのブロックの文字を初めて表示するときに、fs サービス経由で読み、LZMA（LzmaDec、静的リンク）でVRAMの全角フォント領域へ直接展開します（1ブロック約7 M命令）。ファイルがない・fs が未起動・壊れたブロックのときは何も書かず、内蔵の字形だけで動きます（壊れたブロックは再試行しません。fs 未起動などの読み込み失敗は次の文字で再試行）。展開途中で壊れていると、そのブロックの内蔵字形も上書きされることがあります。配置は Unifont ROM と同じ並びなので、`GLYPH` コマンドと同じ字形です。RGB888ビットマップ（`/dev/fb0`、`0x200000`–`0x238400`）と重なるのは code unit 0x1C20 未満だけで、全角文字は使いません。他の範囲を `/dev/fb0` などで書き換えると、全角の字形が壊れます。

### 8.2 入力モード

コンソールのストリームは、入力モードを持ちます。モードはストリームのオブジェクトの状態で、そのストリームを指すすべてのハンドルで共有します。

| モード | `ST_READ` の動作 |
|---|---|
| 0 `LINE`（既定） | console が行を編集し、Enter で確定した行を LF 付きで返す。編集中の文字はエコーする。編集できるのは末尾への入力と Backspace だけ。1 行は 1023 bytes まで |
| 1 `RAW` | 入力された文字を、エコーせずに UTF-8 で返す。文字にならないキー（矢印など）は `ST_READ` に現れない |
| 2 `RAW_NOBREAK` | `RAW` と同じで、`CON_BREAK_WAIT` を待つクライアントがいても Ctrl+C を通常のキーとして渡す（§8.4）。スクリーンエディタ用 |

- `LINE` で確定した行が `a0` より長い場合、残りは次の `ST_READ` で返します。
- Ctrl+D（行の先頭で押した場合）は `LINE` での EOF です。そのときの `ST_READ` は 0 bytes を返します。
- キー単位の入力（矢印などを含む）は、モードに関係なく `CON_READ_KEY` で読めます。
- シェルのように子プロセスへコンソールを渡すプログラムは、子を起動する前にモードを `LINE` に戻さなければなりません。

### 8.3 操作

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1000` | `CON_SET_MODE` | `a0` = モード | — |
| `0x1001` | `CON_READ_KEY` | `a0` = フラグ（1 = `NOWAIT`） | `a0` = キーコード、`a1` = 文字（Unicode scalar。なければ 0）、`a2` = 修飾キー。`NOWAIT` で渡せるキーがなければ（先に待っている要求がある場合を含む）待たずに `FND_END` |
| `0x1002` | `CON_BREAK_WAIT` | — | —（Ctrl+C が押されたら応答する） |
| `0x1003` | `CON_CLEAR` | — | — |
| `0x1004` | `CON_GET_SIZE` | — | `a0` = 桁数、`a1` = 行数 |
| `0x1005` | `CON_SET_CURSOR` | `a0` = 桁、`a1` = 行（0 から） | — |
| `0x1006` | `CON_GET_CURSOR` | — | `a0` = 桁、`a1` = 行 |
| `0x1007` | `CON_SET_COLOR` | `a0` = 前景、`a1` = 背景（0〜15） | — |
| `0x1008` | `CON_KEY_STATE` | — | `fnd_keyboard`（96 bytes）。READ 権限が必要 |
| `0x1009` | `CON_SET_DISPLAY` | `a0` = 表示モード（§8.1.2） | — |
| `0x100A` | `CON_GET_DISPLAY` | — | `a0` = 現在の表示モード（0／1／3） |
| `0x100B` | `CON_SET_LAYOUT` | `a0` = キーボードレイアウト（0 = `en_US`、1 = `ja_JP`） | —。範囲外は `FND_E_BAD_ARG` |
| `0x100C` | `CON_GET_LAYOUT` | — | `a0` = 現在のレイアウト |

キーコード：

| 値 | キー | 値 | キー |
|---:|---|---:|---|
| 1 | Enter | 7 | ↓ |
| 2 | Backspace | 8 | Home |
| 3 | Delete | 9 | End |
| 4 | ← | 10 | Tab |
| 5 | → | 11 | Esc |
| 6 | ↑ | 0x100 | 文字（`a1` に文字） |

このほか、12 が PageUp、13 が PageDown です。

修飾キーは bit 0 Shift、bit 1 Ctrl、bit 2 Alt です。Ctrl と文字の組み合わせ（例：Ctrl+A）は、キーコード 0x100、`a1` = 文字（`a`）、Ctrl の bit で表します。

- 範囲外の座標と色は `FND_E_BAD_ARG` です。
- 入力の順序は、`ST_READ` と `CON_READ_KEY` で共通の 1 本の待ち行列です。両方を同時に待つクライアントがいる場合、先に届いた要求から順に満たします。

キーボードレイアウトは PeC キーボードの HID usage を文字へ変換する表で、起動時は `en_US`（US 配列）です。`ja_JP` は JIS 配列で、`CON_SET_LAYOUT` 以降に押されたキーから適用されます（押下時に変換するため、すでに待ち行列にあるキーは変わりません）。設定は console サービスが保持し、全クライアントで共有します。永続化はしません。UART 入力と、物理キーの状態を返す `CON_KEY_STATE`（HID usage）には影響しません。

- `ja_JP` が US と変わるキー：Shift+2 は `"`、Shift+6 は `&`、Shift+7 は `'`、Shift+8 は `(`、Shift+9 は `)`、Shift+0 は文字なし、`-` の右隣（usage 46）は `^`／Shift で `~`、usage 47 は `@`／`` ` ``、usage 48 は `[`／`{`、`]`（usage 50。GUI は scancode の都合で usage 49 として渡すため、両方）は `]`／`}`、usage 51 は `;`／`+`、usage 52 は `:`／`*`、Shift+usage 46 は `~`、Shift+`-`（usage 45）は `=`、usage 53（半角／全角）は文字なし。
- JIS 専用キー：ろ（usage 135）は `\`／Shift で `_`、￥（usage 137）は `\`／Shift で `|`（どちらも ASCII 0x5C。字形が ￥ になるフォントでも ASCII として扱います）。
- 英字・数字・Enter などのキーコード、Shift／CapsLock／Ctrl の扱いは両レイアウトで共通です。

`<foundation/keyboard.h>` の `fnd_con_key_state` は物理 HID page 7 の usage 0〜255 を返します。
構造体は `uint32_t down[8], pressed[8], released[8]` の順で、usage `u` は word `u/32` の bit `u%32` です。
`down` は現在の長押し・同時押し状態、後の2配列は前回の取得以降に起きた遷移を表します。
キーリピートは pressed を追加しません。取得は押下キーの通常キューを消費せず、遷移だけをクリアします。
同じ取得間隔中の押下・解放は両方の bit が立ちます。回数・順序は保持しません。
状態と遷移は物理キーボード1台について共有されるため、複数アプリが遷移を別々には取得できません。
応答容量不足は LIMIT で、状態を消費しません。PeC FIFO の overflow 時には失われたイベントを復元できません。

### 8.4 中断（Ctrl+C）

- `CON_BREAK_WAIT` を待っているクライアントがいて、入力モードが `RAW_NOBREAK`（§8.2）でないとき、Ctrl+C は入力として扱いません。console は次のことをします。
  1. `CON_BREAK_WAIT` に応答する（成功）。
  2. そのコンソールで保留中の `ST_READ` と `CON_READ_KEY` を、すべて `FND_E_INTERRUPTED` で終わらせる。
  3. `LINE` モードの編集中の行を捨てる。
- 待っているクライアントがいなければ、Ctrl+C は通常のキー（キーコード 0x100、`a1` = `c`、Ctrl）として扱います。`LINE` モードでは、編集中の行を捨てます。
- `CON_BREAK_WAIT` を同時に待てるのは、コンソールあたり 1 件です。2 件目は `FND_E_BUSY` です。待っていたクライアントの CHANNEL が閉じられたら、待ちは消えます。
- これは [シェル仕様 §9.3](spec_Foundation_shell.md) の中断の仕組みです。シェルは専用のスレッドで `CON_BREAK_WAIT` を待ち、行編集中に `CON_READ_KEY` が `FND_E_INTERRUPTED` で戻ったら、入力中の行を捨てます。

## 9. デバイスサービス

- デバイスサービスは、`dev.<name>` の形のサービス名で登録します（例：`dev.uart0`）。console は `console` と `dev.con` の両方で登録します。
- fs は、起動設定の表に従って `/dev/<name>` を対応するサービスへ結び付けます。表にないノードは公開しません。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x0300` | `DEV_OPEN` | `a0` = flags（§6.4 の `READ`、`WRITE` だけ） | `a3` = ストリーム（`XFER_HANDLE`） |

- `DEV_OPEN` を呼べるのは fs だけにすべきですが、v1 のカーネル ABI には呼び出し元を確かめる手段がありません。そのため v1 では、デバイスサービスは誰からの `DEV_OPEN` も受け付けます。権限の検査は `/dev` の mode に頼ることになり、`svc_lookup("dev.<name>")` を直接使えば回避できます（§14）。

### 9.1 カーネル VDP ビットマップドライバ `/dev/fb0`

`/dev/fb0`（UID 0、mode `0x0036`）は `foundation/kernel/fb.c` のカーネルドライバです。fs は `svc_lookup("dev.fb0")` → `DEV_OPEN` で作った CHANNEL をクライアントに転送します。`dev.fb0` はカーネル予約名で、`svc_register` は EXISTS を返します。新しい SYSCALL、ユーザードライバプロセス、クライアントへの MMIO grant は不要です。通常の IPC と同じメモリ検証後、`mm_copy_*` でバッファにアクセスします。入力ハンドルの転送は BAD_ARG です。

初版はビットマップと CLUT だけを扱います。PCG、SGC、VPU、GP合成設定、DMA、mmap、VSync待ちは公開しません。

- `DEV_OPEN` は READ／WRITE の少なくとも一方を指定し、他のbitは BAD_ARG。同時に開けるストリームは1個で、2個目は BUSY。複製・転送は同じストリームと位置を共有します。fs経由の flags 処理は §6.4 のとおりです。
- 新規ストリームは INDEX8、位置0です。WRITE付きopenは Graphics表示・bitmap INDEX8・PCG overlay無効・display enable（共通 `0x80000000` に1）に切り替えます。READだけのopenは INDEX8領域とCLUTを読み、表示設定は変更しません。
- WRITE付きopenで、表示設定（enable、display mode、bitmap format、PCG overlay）、全256色のCLUT、INDEX8と重なるPCG文字・属性領域（VRAM `0x00000..0x02FFF`）を保存します。最後の参照を閉じると復元します。正常終了・fault・killによる破棄や、open後のハンドル確保失敗でも復元します。それ以外のビットマップ内容は保持します。
- 保存はスナップショットです。open中に他プロセスが行ったPCG文字・属性・CLUTへの変更はcloseで元に戻ります。初版はコンソールとの描画調停を行わないため、描画中のコンソール出力を避けてください。既存の特権MMIO利用者との競合も調停しません。
- `ST_READ`／`ST_WRITE` は選択形式の生画素byte列を操作します。libfndは4096 bytesずつ転送します。読み取りは末尾で短い応答、EOFは0 bytes。末尾を超える書き込みは、その要求全体を変更せず NO_SPACE。位置は成功したbyte数だけ進みます。
- `ST_SEEK` は SET／CUR／END、i64 offset。位置は `0..size` に限定し、範囲外は BAD_ARG。`ST_STAT` は DEVICE、mode `0x0036`、SEEKABLE、選択形式のsize（READだけなら READ_ONLY）。`ST_TRUNCATE` は WRITEなしなら ACCESS、WRITEありでも UNSUPPORTED。`ST_SYNC` は即時成功で、表示完了・VSyncを保証しません。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1100` | `FB_GET_INFO` | — | データ = `fnd_fb_info`（24 bytes） |
| `0x1101` | `FB_SET_FORMAT` | `a0` = 0 INDEX8／1 RGB555／2 RGB888／3 INDEX8 640×480 | 位置を0へ戻す。画素は消去しない |
| `0x1102` | `FB_CLUT_READ` | `a0` = 先頭エントリ、`a1` = 件数 | RGB888列（件数×3 bytes） |
| `0x1103` | `FB_CLUT_WRITE` | `a0` = 先頭エントリ、`a1` = 件数、データ = RGB888列 | `a0` = 書いたbyte数 |
| `0x1104` | `FB_WAIT_VSYNC` | `a0` = 前回受け取った通し番号、`a1` = タイムアウト（tick、`FND_FOREVER` 可） | `a0` = 現在の通し番号 |
| `0x1105` | `FB_BLIT` | データ = 記述子 `fnd_fb_blit`（44 bytes）＋ `DATA` のときは w×h の画素 | `a0` = 1（DMAC が実行）／0（CPU が実行） |

`FB_WAIT_VSYNC` は READ か WRITE のどちらかで使えます。カーネルは IRQ0（VSync）の回数を u32 で数え（wrap する）、現在の番号が `a0` と異なれば待たずに返し、同じなら次の VSync の割り込みの中で起こして返します。`a1` = 0 は待たず WOULD_BLOCK、時間切れは `FND_E_TIMEOUT` です。数えるのは `/dev/fb0` か `/dev/input` が開いている間だけで（それ以外は IRQ0 を無効のまま保ち、サービスが `IRQ_BIND` できる）、値はフレームの通し番号であり時刻ではありません。C API は `fnd_fb_wait_vsync`。

`fnd_fb_info` は big-endian u32 の `{width, height, stride, size, format, clut_entries}`。幅320、高さ240、CLUT256色です。strideは320／640／960、sizeは76800／153600／230400。画素byte順とVRAM配置は [VDP §2.2](spec_VDP.md#22-ビットマップgp) に従い、RGB555はbig-endian、RGB888はR,G,B順です。

CLUT操作はどの形式でも可能で、範囲は `first <= 256 && count <= 256-first`、件数0も許します。WRITEのデータ長は厳密一致（不一致・範囲外は BAD_ARG）。READの受信容量不足は LIMIT で、部分転送しません。先頭64色も操作でき、closeで復元します。

`FB_SET_FORMAT`／`FB_CLUT_WRITE`／`ST_WRITE` は WRITE、`FB_CLUT_READ`／`ST_READ` は READ が必要で、権限不足は ACCESS。未知の操作は UNSUPPORTED、未知の形式は BAD_ARG、応答容量不足は LIMIT。BMCの実VRAM容量に必要領域が収まらない形式は NO_MEDIA で形式・位置を変えません。容量未報告（0）も NO_MEDIA です。

**形式 3（INDEX8 640×480）。** VDP の `BITMAP_COLOR_MODE` 3（[VDP §2.2](spec_VDP.md)）。`fnd_fb_info` は幅 640、高さ 480、stride 640、size 307200。選ぶと画面全体が 640×480 になる。BMC の VRAM 容量が `0x17B000` 未満なら NO_MEDIA。FPGA（`FND_PLATFORM_TANG`）では NO_MEDIA。

**`FB_BLIT`。** 8 ビット形式（INDEX8、INDEX8 640×480）の矩形操作で、WRITE が必要（権限不足は ACCESS、他の形式は UNSUPPORTED）。記述子は native の u32/i32 で `{kind, flags, rop, color, key, dx, dy, w, h, sx, sy}`（`<foundation/fb.h>` の `fnd_fb_blit`）。`kind` は 0 `FILL`（`color` で塗る）、1 `COPY`（同じビットマップ内の `(sx, sy)` から `(dx, dy)` へ。重なっても結果は元の画素から作ったものと同じ）、2 `DATA`（記述子の後ろに w×h 画素を行ごとに詰めて続ける）、3 `POOL`（SGC の窓プールの INDEX8 の面から複写する。`color` = 面内の複写元の先頭画素の VRAM オフセット、`sx` = 元の行間隔（w 以上）。元の行が窓プール `0x240000〜0x3FFFFF` に収まらない、`sx` < w は BAD_ARG、VRAM が 4 MiB 未満は NO_MEDIA。`rop` とキーは COPY と同じ。DMAC で実行）。`rop` は 0 COPY／1 AND／2 OR／3 XOR（`s op d`）。`flags` の bit 0 `KEY` は、元の値が `key` の下位 8 bit に等しい画素を飛ばす（FILL では `color` が元の値）。bit 1 `NO_DMA` は CPU 経路を強制する（テスト用）。範囲外（`dx`、`dy`、`sx`、`sy` が負、矩形が画面を出る）、`w`／`h` が 0 以下、未知の `kind`／`rop`／flag、データ長の不一致は BAD_ARG で、何も書かない。位置（`ST_SEEK`）は変わらない。画素の寸法を超える `DATA` は 1 回 4096 bytes（記述子込み）まで。

カーネルは DMAC の BitBlt（ch1、[BMC/DMAC §2.4](spec_BMC_DMAC.md)）で実行し、DMAC が無い・BitBlt 非対応・ch1 が使用中なら、同じ結果を CPU で出します（応答の `a0` で分かる）。同じ行が自分と重なる `COPY`（`dy == sy` で x が重なる）は DMAC の順序では壊れるので CPU で処理します。DMAC がエラーで止まったときは、ROP やキーの再実行で結果が変わるので再試行せず IO を返します。C API は `fnd_fb_blit_op`（`__attribute__((noinline))`、4 KiB のバッファを呼び出しごとのスタックに複製しないため）。

C API は `<foundation/fb.h>` の `fnd_fb_get_info`、`fnd_fb_set_format`、`fnd_fb_seek`、`fnd_fb_clut_read`、`fnd_fb_clut_write`。既存 `fnd_call` を使うheader helperで、WAL ABIは追加しません。open/read/write/closeは既存libfnd APIです。実行例は [examples/foundation-fb](../examples/foundation-fb/README.md)。

### 9.2 SGU 2基と共有 PCMRAM `/dev/sgu`

`foundation/kernel/sgu.c` が提供するカーネルドライバです。UID 0、mode `0x0036`。
fs が予約サービス `dev.sgu` へ `DEV_OPEN` を送り、ストリーム CHANNEL を転送します。
`READ` / `WRITE` / 両方で開けます。全体で同時に1ストリームだけ利用でき、2回目の open は BUSY。
dup・ハンドル転送は権限、位置、寿命を共有します。利用者の MMIO grant は不要です。

| ストリーム offset | 対応する領域 |
|---|---|
| `0x0000..0x0FFF` | SGU 0（MMIO `0x80020000..0x80020FFF`） |
| `0x1000..0x1FFF` | SGU 1（MMIO `0x80021000..0x80021FFF`） |
| `0x2000..0x101FFF` | 共有 1 MiB PCMRAM（MMIO `0x18000000..0x180FFFFF`） |

各コアの波形 RAM は `core + channel*0x100`、制御レジスタは
`core + 0x800 + channel*0x20`（channel 0〜7）。レジスタの意味は [SGU 仕様](spec_SGU.md) に従います。
予約領域の read/write もハードウェアと同じく0／無視です。
例外として PHASE_RESET は **read で実レジスタを読まず0を返します**。位相をリセットするには write します。

`ST_READ`、`ST_WRITE`、`ST_SEEK`（SET/CUR/END）、`ST_STAT`、`ST_SYNC` をサポートします。
stream stat の size は `0x102000`、path stat は0。seek の有効位置は0〜size（終端を含む）で範囲外は BAD_ARG。
終端 read は0 bytes、read の終端越えは切り詰め、1 IPC 要求の write の終端越えは NO_SPACE で無変更です。
libfnd が分割する大きな write は、先行する要求分まで書ける場合があります。
権限不足は ACCESS、不明 op は UNSUPPORTED、SYNC は即時成功で音声再生完了待ちではありません。
ユーザーバッファは通常 IPC と同じ検証と `mm_copy_*` を通します。

WRITE で open したときと、そのストリームの最後のハンドルが閉じたときに、
両コア・全16チャンネルの VOLUME と PCM_CONTROL を0にします。
正常終了、fault、kill、ハンドル生成失敗でも解放・消音します。
波形、その他のレジスタ、PCMRAM の内容は保持し、以前の設定や再生位置は復元しません。
READ-only の open/close は音を変更しません。既存の特権 MMIO grant を持つプログラムとの排他調停は行いません。
`<foundation/sgu.h>` は offset 定数と `fnd_sgu_seek` を提供するヘッダーで、WAL ABI の追加はありません。

#### FIFO DAC（SGU v2.1）

同ヘッダーの `fnd_sgu_dac_config` / `fnd_sgu_dac_submit` / `fnd_sgu_dac_start` は
既存の `fnd_call` を使い、追加のWAL exportを必要としません。全opはWRITE権限が必要です。

| op | 値 | 契約 |
|---|---|---|
| `FND_SGU_DAC_CONFIG` | `0x1300` | a0=1（mono）/2（stereo）。両SGUを消音し、SGU0 ch0/1をFIFO DAC、48kHz、音量255に設定。monoはPAN=0xFF、stereoはch0=0xF0/ch1=0x0F。FIFO・保持値をリセットし、再生停止状態にする。旧SGUはUNSUPPORTED |
| `FND_SGU_DAC_SUBMIT` | `0x1301` | buf/len=符号付きBE PCM16、stereoはL,Rの順でインターリーブ。lenは4096以下かつフレームサイズの倍数。両FIFOの空きがあるフレームだけ投入し、応答a0=受理byte数、a1=投入後の最大FIFO残量（フレーム数）。全く入らなければWOULD_BLOCK。len=0は状態照会で常にOK |
| `FND_SGU_DAC_START` | `0x1302` | CONFIGした全chのPCM_CONTROLを同じカーネル呼び出し内で1にする |

CONFIG前のSUBMIT/STARTはBAD_ARGです。CONFIG/START/SUBMITはストリーム位置を変えません。
SUBMITは待機せず、左右同数のフレームを投入します。アプリは受理したbyte数だけ進め、未送信分を再試行します。
`fnd_sgu_dac_submit(h, pcm, bytes, &done, &queued)` は上のa0/a1を返し、エラー時done=0です。
FIFO DAC操作中に生のST_WRITEで関連レジスタを変更する使い方は対象外です。
START前に先行充填し、終了時は0フレームを送り、残量0を確認してcloseします。
close（強制終了を含む）は従来通り全chを消音・停止します。

### 9.3 SGC 2D コマンド FIFO `/dev/sgc`

`foundation/kernel/sgc.c` が提供するカーネルドライバです。UID 0、mode `0x0036`。fs が予約サービス `dev.sgc`（`svc_register` は EXISTS）へ `DEV_OPEN` を送り、ストリーム CHANNEL を転送します。ハードウェアは [SGC 仕様](spec_SGC.md)。`READ`／`WRITE` のどちらか一方以上で開け、同時に開けるストリームは1個（2個目は BUSY）。dup・転送は権限と寿命を共有します。SGC の ID が `SGC1` でなければ NO_MEDIA です。

コマンド FIFO（線分・矩形・三角形・Unifont glyph・全面塗り・色指定）と、スプライト（SAT／パターン、下の `0x1204`〜）、描画面の解像度を公開します。`SGC_SPRITE_INIT` を呼ぶまで sprite count は 0 のままです。表示の有効化とCLUTは `/dev/fb0`（§9.1）か既存の仕組みで行い、SGC の色は 6-bit の CLUT index（先頭64色）です。SGC の描画面は GP に供給されるので、`/dev/fb0` のビットマップ（GP0）の上に重なります。

- WRITE 付き open でレジスタ（CONTROL、SAT_BASE、SPRITE_COUNT、OUTPUT_GP）を保存し、SGC を soft reset して有効化します（FIFO 空、描画面は透明、出力 GP 1、現在色0）。最後の参照が閉じる（正常終了・fault・kill・ハンドル確保失敗を含む）と、soft reset で FIFO と描画済み画素を捨て、保存したレジスタを戻します。READ だけの open は SGC を変更しません。
- `ST_WRITE` は SGC の FIFO word 列（big-endian、[SGC §7](spec_SGC.md)）を投入します。長さは4の倍数で、そうでなければ BAD_ARG。FIFO の空きに入る分だけ（word 単位）を投入し、`a0` に投入した byte 数を返します。要求より少ない場合があります（短い書き込み）。空きがなければ WOULD_BLOCK で、待ちません。コマンドの途中でも分割して投入できます。コマンドの内容はカーネルが検査せず、不正なコマンドは SGC の FIFO_ERROR になります。
- FIFO のコマンドは、最後の word が届いた時点で実行されます（[SGC 仕様 §6](spec_SGC.md)）。1 回の書き込みは FIFO の大きさ（256 word）で切られますが、続けて何度でも書けます。残るのは途中までのコマンドだけです。描画面はフレームをまたいで保持されるので、変化した部分だけを送れます。
- `ST_STAT` は DEVICE、mode `0x0036`、size 0（READ だけなら READ_ONLY）。`ST_SYNC` は即時成功で描画完了を保証しません。`ST_READ`、`ST_SEEK`、`ST_TRUNCATE` は UNSUPPORTED。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1200` | `SGC_GET_STATUS` | `a0` = STATUS の sticky bit（0x1E の範囲）を W1C で消すマスク（0 なら消さない。非0は WRITE が必要） | データ = `fnd_sgc_status`（24 bytes）。消去前の値 |
| `0x1201` | `SGC_SET_OUTPUT` | `a0` = 出力 GP 0〜7（範囲外は BAD_ARG） | — |
| `0x1202` | `SGC_RESET` | — | soft reset して有効化。open 直後と同じ状態に戻す |
| `0x1203` | `SGC_FIFO_CLEAR` | — | FIFO と未完コマンドを捨てる。描画済み画素は残す |
| `0x1204` | `SGC_SPRITE_INIT` | `a0` = 枚数（1〜256。範囲外は BAD_ARG） | `a0` = パターン領域の大きさ（byte、905,216）。SAT を置き、全エントリを無効にして SAT_BASE と SPRITE_COUNT を設定する。VRAM が 1 MiB 未満なら NO_MEDIA |
| `0x1205` | `SGC_SAT_WRITE` | `a0` = 先頭エントリ、データ = 16 byte × 件数（`ST_WRITE` と違い全件を書く。長さが 16 の倍数でない、`先頭 + 件数 > 枚数`、`SPRITE_INIT` 前は BAD_ARG） | — |
| `0x1206` | `SGC_PATTERN_WRITE` | `a0` = パターン領域内のオフセット（byte）、データ = パターン（領域の外にはみ出す、長さ 0、`SPRITE_INIT` 前は BAD_ARG） | — |
| `0x1207` | `SGC_SET_RESOLUTION` | `a0` = 0（320×240）か 1（640×480）。他は BAD_ARG | SGC の `RESOLUTION` を設定する。描画面は透明に戻る（SAT とパターンは残る）。ダブルバッファは解除する |
| `0x1208` | `SGC_SET_DOUBLE_BUFFER` | `a0` = 0（解除）か 1（有効）。他は BAD_ARG | — |
| `0x1209` | `SGC_FLIP` | `a1` = タイムアウト（tick、`FND_FOREVER` 可） | FIFO が空になってから表示面と描画面を入れ替える。0 で BUSY なら WOULD_BLOCK、時間切れは TIMEOUT |
| `0x120A` | `SGC_SET_FORMAT` | `a0` = 0（RGBA8888）か 1（INDEX8、[SGC 仕様](spec_SGC.md)「INDEX8 面」）。他は BAD_ARG | 両方の面を消し、描画先をリセット時の面へ戻す。BUSY（FIFO に語が残っている）なら BUSY。ダブルバッファは解除する。INDEX8 では `SET_COLOR` が 0〜255 を取り、index 0 は透明 |
| `0x120B` | `SGC_SET_TARGET` | `a0` = VRAM オフセット（窓プール `0x240000〜0x3FFFFF` の中、4 の倍数）か `0xFFFFFFFF`（既定の面とクリップへ戻る）、`a1` = 幅 \| 高さ << 16、`a2` = stride（0 は幅） | INDEX8 のときだけ。FIFO の描画先を窓プール内のオフスクリーン面にする（クリップは変えない）。幅・高さが 0、stride < 幅、範囲外は BAD_ARG、RGBA のときも BAD_ARG、BUSY なら BUSY |
| `0x120C` | `SGC_SET_CLIP` | `a0` = x \| y << 16、`a1` = 右 \| 下 << 16（排他） | 描画先のクリップ矩形（面と交差させる。既定は全体）。BUSY なら BUSY |
| `0x120D` | `SGC_POOL_WRITE` | `a0` = 窓プール内の VRAM オフセット（`0x240000`〜`0x400000`）、data = 書く byte（4096 まで） | 窓プールへ byte を書く（guisrv のグリフ atlas 用）。範囲外は BAD_ARG、VRAM がプールに足りなければ NO_MEDIA |

**ダブルバッファ**。有効の間、FIFO のコマンドは表示していない面に描き、`SGC_FLIP` でその面を表示します。面の番地はドライバが決めます（[CGE 仕様 §10.1](spec_CGE.md)）。`SGC_SET_DOUBLE_BUFFER` は BUSY（FIFO に語が残っている）の間は BUSY エラーで、有効化と解除はどちらの面も透明にします（解除済みの解除は何もしません）。2枚目の面が VRAM に収まらない場合は NO_MEDIA（320×240 は 8 MiB で足り、640×480 は `0x9DC000` 以上が必要）、`DISPLAY_BASE` のないデバイスは UNSUPPORTED です。有効でないときの `SGC_FLIP` は BAD_ARG です。flip 後の描画面には前の frame が残るので、`SCREEN_FILL` などで描き直してください（`SCREEN_FILL` は不透明色です）。スプライトはダブルバッファの対象外です。`SGC_RESET`、`SGC_SET_RESOLUTION`、open、close は解除します。VBlank のラッチはないので、`FB_WAIT_VSYNC` の直後に flip してください。2つの操作は WRITE が必要です。

スプライトのプール（VRAM `0x22000〜0xFFFFF`）は、先頭の 4096 byte が SAT（256 エントリ分、枚数によらず固定）、その後ろ（`0x23000〜`）がパターン領域です。**SAT のエントリの pattern offset（`+0x06`）と `SGC_PATTERN_WRITE` の `a0` は、パターン領域の先頭からのオフセット**です。`SGC_SAT_WRITE` は、有効なエントリ（flags の bit0）について幅・高さが 1〜64 で、パターン（`ceil(幅×高さ/2)` byte）が領域に収まるかを確かめ、満たさなければ全体を書かずに BAD_ARG を返します（無効なエントリは検査せず、オフセットだけを直す）。ドライバが VRAM の絶対オフセットへ直し、予約 byte（`+0x0F`）は 0 にします。一度に送れるデータは 4096 byte（SAT は 256 エントリまで）です。4 つとも WRITE が必要です（READ だけなら ACCESS）。soft reset（open、`SGC_RESET`、最後の close）で枚数は 0 に戻ります。

`fnd_sgc_status` は big-endian u32 の `{id, control, status, fifo_used, fifo_free, output_gp}`。権限不足は ACCESS、応答容量不足は LIMIT、未知の操作は UNSUPPORTED。

C API は `<foundation/sgc.h>` の `fnd_sgc_get_status`、`fnd_sgc_set_output`、`fnd_sgc_reset`、`fnd_sgc_fifo_clear`、`fnd_sgc_sprite_init`、`fnd_sgc_sat_write`、`fnd_sgc_pattern_write`、`fnd_sgc_set_resolution`、`fnd_sgc_set_double_buffer`、`fnd_sgc_flip`、`fnd_sgc_submit`（空きの分だけ投入し、word 数を返す。空きが全くなければ WOULD_BLOCK）とコマンド定数。既存 `fnd_call` を使う header helper で、WAL ABI は追加しません。`fnd_write` は短い書き込みを IO にするので、`/dev/sgc` には `fnd_sgc_submit` を使ってください。

#### libsgc（WAL `sgc` 1.0、`/lib/sgc.1.wal`）

`/dev/sgc` の上の高レベルライブラリです。ヘッダーは `<foundation/libsgc.h>`、実装は `foundation/lib/sgc`。`fnd` WAL を import する WAL で、`/lib/sgc.1.wal` として既定のディスクに入ります（利用側は `--import-wal` で `fnd` と `sgc` の両方を指定します）。静的状態は持たず、呼び出し側の `cpt_sgc` 文脈とコマンドバッファ（word 配列、`CPT_SGC_MAX_COMMAND`＝8 word 以上）を使います。

- `cpt_sgc_open` は `/dev/sgc` を WRITE で開きます。`cpt_sgc_display_init(first, count, rgb)` は `/dev/fb0` を開き、320×240・INDEX8 を確認して CLUT を書き、`cpt_sgc_close` まで開いたままにします（SGC の画素は fb0 ではなく SGC の描画面に描かれます）。
- 描画関数（`cpt_sgc_clear`／`rect`（x, y, 幅, 高さ）／`line`／`triangle`／`glyph`／`raw`）はコマンドをバッファへ積むだけです。色は 0〜63（範囲外は BAD_ARG）、直前と同じ色の SET_COLOR は省きます。座標は符号付き 16 bit に丸めます。面積のない矩形と一直線上の三角形（ハードウェアが FIFO_ERROR にする）は積まずに FND_OK を返します。
- `cpt_sgc_flush` は FIFO の空き（256 word）に入る分だけ投入し、待ちません。FIFO が満杯でも FND_OK で、残りは `cpt_sgc_pending` で分かります。描画関数はバッファが埋まると一度 flush を試し、なお入らなければコマンドを分割せず FND_E_WOULD_BLOCK を返します（呼び出し側は次のフレームで再試行）。`cpt_sgc_flush_wait` は 1 tick ずつ眠って空になるまで待ち、`CPT_SGC_WAIT_TICKS` 回進まなければ TIMEOUT です。
- `cpt_sgc_ellipse(cx, cy, rx, ry, color)` は楕円の輪郭、`cpt_sgc_fill_ellipse` は内部を描きます。半径は0..32767（範囲外はBAD_ARG）、同じ半径で円になります。0半径は線分または点です。中心のclamp、色、buffer/flushは他の描画関数と共通です。WALの既存export順は維持し、この2関数を末尾へ追加しています。
- `cpt_sgc_cancel`（未送信を捨てて FIFO clear）、`cpt_sgc_reset`、`cpt_sgc_set_output`、`cpt_sgc_status` は対応するデバイス操作です。cancel／reset と raw の後は現在色が不明になり、次の描画で SET_COLOR を送り直します。
- テストは `foundation/tests/libsgc`（ホスト側のモデルでコマンド列と FIFO 満杯・バッファ満杯を検証、Foundation 上で WAL を呼んで画素を確認）。`chip8` が利用者の例です。

#### libobj（WAL `obj` 1.1、`/lib/obj.1.wal`）

Wavefront OBJ／MTL の読み込みライブラリです。ヘッダーは `<foundation/libobj.h>`、実装は `foundation/lib/obj`。`fnd` を import し（ファイルとヒープに使う）、利用側は `--import-wal` で `fnd` と `obj` の両方を指定します。

- `cpt_obj_load(path, max_triangles, &model, &error)` がファイルと `mtllib` を読み、`cpt_obj_free(model)` で解放します。モデルのメモリは fnd のヒープです。
- 読むのは `v`、`vt`、`vn`、`f`（`v`、`v/t`、`v//n`、`v/t/n`、負の添字、凸多角形は扇形に分割）、`usemtl`、`mtllib` と、MTL の `newmtl`、`Kd`、`map_Kd`（map の行は最後の語をファイル名とし、MTL の場所から解決）です。他の行は無視します。座標は変換せず、画像も読みません。
- 添字は `positions`／`texcoords`／`normals` への 0 始まりです。`t`、`n` はないか範囲外なら -1、`v` が範囲外なら FORMAT です。材質のない面は `CPT_OBJ_NO_MATERIAL` です。
- 1.1 は材質ごとの `model->pbr[i]`（`cpt_obj_pbr`）を追加しました。MTL の PBR 拡張の `Pr`、`Pm`、`map_Pr`、`map_Pm`、`norm`（なければ `map_Bump`／`bump`）を読みます。`Pr` がなければ `Ns` から `(2/(Ns+2))^(1/4)`、どちらもなければ 0.5、`Pm` の既定は 0 です。
- 存在しない `mtllib` は失敗にせず、最初の 1 つを `missing_library` に残します。
- 失敗時は `error.path` と、OBJ の行が原因なら `error.line` を返します。面がない、面の頂点の添字が不正なら FORMAT、`max_triangles`（0 は無制限）、1 面 64 頂点、ファイル 8 MiB を超えると LIMIT です。

#### libstb（WAL `stb` 1.0、`/lib/stb.1.wal`）

[stb](https://github.com/nothings/stb) のライブラリをまとめた WAL です。ヘッダーは `<foundation/libstb.h>`、実装は `foundation/lib/stb`（上流の版は `vendor/UPSTREAM.md`、無改変）。`fnd` を import し（ヒープに使う）、利用側は `--import-wal` で `fnd` と `stb` の両方を指定します。stb のヘッダーを直接 include せず、`*_IMPLEMENTATION` は定義しません。libc を持たないプログラムは `-I foundation/include/stb-nolibc` も指定します（stb のヘッダーが `<stdlib.h>` を include するため）。

| 収録 | 用途 |
|---|---|
| stb_image / stb_image_write | PNG・JPEG・BMP・TGA・GIF・PSD・HDR・PNM などの読み込みと PNG・BMP・TGA・JPEG・HDR の書き出し、deflate |
| stb_truetype / stb_rect_pack | TrueType フォントの描画・SDF・アトラス作成、矩形詰め込み |
| stb_image_resize2 | 画像の拡大縮小（`stbir_resize*` の 4 関数のみ） |
| stb_sprintf | `float` も扱える `stbsp_snprintf` など |
| stb_perlin / stb_easy_font / stb_dxt | ノイズ、簡易ベクタ文字、DXT／BC 圧縮 |
| stb_vorbis | Ogg Vorbis のデコード（メモリ上のデータ、pushdata） |

名前と型は上流と同じです。違いは次のとおりです。

- stdio とコールバックはありません。ファイルは fnd で読み、`*_from_memory`／`*_to_mem` を使います。画像の書き出しは `stbi_write_png_to_mem` と `cpt_stbi_write_{bmp,tga,jpg,hdr}_to_mem` です。`stbi_io_callbacks`、`*_to_func`、`stbsp_vsprintfcb`、stbir の拡張 API（`STBIR_RESIZE`）は export しません。
- 戻されたメモリはライブラリのヒープ（fnd のヒープに独自のヘッダーを付けたもの）なので、`stbi_image_free`／`stbtt_FreeBitmap`／`cpt_stb_free` で解放します（`fnd_mem_free` は使えません）。`STBI_MALLOC` などの差し替えはできません。
- `float`／`char` の引数や `float`／構造体の戻り値を持つ関数は、call ABI 1 を越えられないため `cpt_<名前>` で export し、ヘッダーが上流の名前を inline 関数に割り当てます。関数ポインタは取れません。
- `float` は Extension F の命令になりますが、`double` は SoftFloat です。フォント描画・拡大縮小・Vorbis デコードは遅く、Vorbis の実時間再生は期待できません。
- 利用側の stack は大きめにします（テストは `--user-stack-size 0x10000`）。WAL は約 1.9 MiB あり、起動のたびに読み込まれます（exec の上限は 3 MiB）。

`stb_image_resize2` は静的な関数ポインタ表を持ち、WAL には置けないため、`gen_resize.py` がビルド時に「実行時に代入する」コピーを作ります。`stb.exports`、`wrappers.c`、`<foundation/libstb_abi.h>` は `gen_abi.py` の生成物です（手で直さない）。テストは `python3 -m unittest discover -s foundation/tests/stb`。

### 9.4 PeC 乱数・UART `/dev/trng`・`/dev/prng`・`/dev/uart0`

`foundation/kernel/pec.c` のカーネルドライバです。fs は予約サービス
`dev.trng`、`dev.prng`、`dev.uart0` に `DEV_OPEN` を送り、CHANNEL を転送します。
`svc_register` でこれらの名前を登録すると EXISTS です。新しい syscall や WAL ABI は追加しません。

| ノード | mode（UID 0） | open | `ST_READ` | `ST_WRITE` |
|---|---|---|---|---|
| `/dev/trng` | `0x0024` | READ のみ | PeC TRNG。READY=0 ならブロック | ACCESS |
| `/dev/prng` | `0x0024` | READ のみ | PeC PRNG。常に待機せず読み出す | ACCESS |
| `/dev/uart0` | `0x0036` | READ／WRITE の一方以上 | RX_READY=0 ならブロック | DATA_RW へ全バイトを投入 |

- `DEV_OPEN` は READ／WRITE 以外の bit、または 0 を BAD_ARG にします。乱数デバイスに WRITE を指定すると ACCESS です。fs 経由の CREATE／EXCL／TRUNC／APPEND は §6.4 の規則に従います。
- 複数の open を許します。すべてのストリームは同じハードウェアの乱数列／UART 受信キューを消費します。dup・転送は元の権限を共有します。open／close はシード、有効化、UART 設定を変更しません。
- `ST_READ` は要求 `a0` と応答バッファ容量の小さい方まで返します。0 bytes は MMIO に触れず即時成功します。1 byte も取得できなければ、TRNG と UART は呼び出しスレッドだけを `PEC_READ` で待機させます。カーネルは 100 Hz のタイマーで再確認し、データ取得後に IPC 応答とともに起こします。WOULD_BLOCK や EOF は返しません。1 byte 以上あれば短い読み出しを許します。終了・kill 済みのスレッドへ遅延コピーしません。
- RNG は 32-bit 出力を上位 byte から返します。先頭 lane の読み出しで次の word を生成し、4 lanes を順に消費します。要求末尾が 4 の倍数でなければ残りの bytes は破棄します。TRNG は各 word の前で READY を確認します。PRNG は GFSR（初期シード `0x55555555`）であり暗号用途の保証はありません。独自の entropy pool は設けず、TRNG の待機条件はハードウェアの READY に従います。エミュレータでは有効な TRNG は通常 READY です（[PeC 仕様](spec_PeC.md)）。
- UART は変換・行編集をしないバイト列です。NUL もデータとして扱います。UART の MMIO はカーネルの SLINK ドライバが持ちます（[SLINK 仕様](spec_SLINK.md)）。互換モードでは回線のバイト列そのもので、console と受信を取り合い、書き込みは全長を `a0` に返します。SLINK モードでは AUX チャネルを読み書きし、送信の空きが足りない書き込みは WOULD_BLOCK です。ホストが接続の途中なら書き込みは捨てます。
- `ST_STAT` は DEVICE、上表の mode、UID 0、size 0 を返します。乱数デバイスの flags は READ_ONLY、UART は 0 です。`ST_SYNC` は成功する no-op、seek／truncate／その他の操作は UNSUPPORTED。権限のない read／write は ACCESS です。ユーザーバッファは IPC の検証後に `mm_copy_*` でコピーします。
- C アプリは既存の `fnd_file_open`、`fnd_read`、`fnd_write`、`fnd_close` を使えます。たとえば `fnd_file_open("/dev/prng", FND_OPEN_READ, FND_MODE_DEFAULT, &h)` で開いて任意長を読み出せます。

### 9.5 pipe サービス `pipe`

名前なしの pipe（POSIX の `pipe(2)`）のためのサービスです。`svc_lookup("pipe")` で得た CHANNEL は `PIPE_OPEN` だけを受け付けます。pipe の両端は、サービスの PORT から作った CHANNEL 1 本ずつで、badge で端を区別します。端のハンドルは `dup`・`XFER_HANDLE`・`proc_fork` で増やせます。端の最後のハンドルが閉じる（`CLIENT_GONE`）と、その端が閉じたことになります。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x0400` | `PIPE_OPEN` | `a0` = 0: 新しい pipe を作る。1: `a1` = pipe の id の書き端を付ける | `a0` = pipe の id、`a3` = 端のストリーム（`XFER_HANDLE`）。作る呼び出しは読み端を返す |

- 書き端は pipe ごとに 1 回だけ付けられます（付け済みなら `FND_E_NOT_FOUND`）。読み端と書き端の両方が閉じると pipe は消えます。
- 端のストリームは §5 のうち `ST_READ`（読み端）、`ST_WRITE`（書き端）、`ST_STAT`（`type` = 5 PIPE）、`ST_SYNC`（何もしない）を受け付けます。`ST_SEEK` と `ST_TRUNCATE` は `FND_E_UNSUPPORTED`、向きが違う端への読み書きは `FND_E_ACCESS` です。
- `ST_READ` はデータが届くまで待ち、届いた分（最大 `a0`）を返します。書き端がすべて閉じていてデータがなければ、長さ 0（EOF）を返します。
- `ST_WRITE`（4096 bytes まで）は、全体が入る空きができるまで待ち、まとめて書きます（原子的）。読み端がすべて閉じていれば `FND_E_PEER_GONE` です。待っている要求は端が閉じたときに答えます。
- 容量は 1 つの pipe につき 4096 bytes、同時に待てる要求は 32 件、pipe は 32 本です。超えると `FND_E_LIMIT` です。
- サービスはどのバックエンドでも起動します。ただし `fork` で端を共有できるのは VM だけです（`proc_fork` が VM 専用のため）。

### 9.6 CNET ネットワーク `/dev/cnet`

`foundation/kernel/cnet.c` のカーネルドライバです。UID 0、mode `0x0036`。fs は予約サービス `dev.cnet` に `DEV_OPEN` を送り、ストリーム CHANNEL を転送します。`svc_register("dev.cnet")` は EXISTS です。新しい syscall は追加しません。ネットワークのプロトコル（ノード番号の取得、データグラム、CRC、エコー応答）は CNET 拡張カードの中で動き（[CNET 仕様](spec_NET.md)）、ドライバはデータグラムを運ぶだけです。カードがなくても SLINK のホストが接続していれば、カーネルが同じ結果コードで CNET のノードになります（[SLINK 仕様 §8](spec_SLINK.md)）。Tang Console 向けのビルドは拡張スロットを調べず、SLINK 版だけを使います。

- カードは最初の `DEV_OPEN` で拡張スロット 0〜7 を順に調べて見つけます（ID `"CNET"`、VERSION 1）。見つからず SLINK のホストもなければ NO_MEDIA です。拡張カードの MMIO はユーザープロセスに付与できない（[Foundation §10.3](spec_Foundation.md#103-mmio-の付与)）ので、ドライバをカーネルに置いています。
- 最初の `DEV_OPEN` でリンクを有効にし（CONTROL.ENABLE）、カードがノード番号の取得を始めます（約 100 ms）。以後リンクは有効のままです。
- 1 本のストリームが 1 個のソケットです。開いた直後は未 bind で、`CNET_BIND` でカードの 16 個のソケットハンドルの 1 つを確保します。ストリームの最後のハンドルが閉じる（終了・kill を含む）と、ソケットを閉じます。dup・転送したハンドルは同じソケットを共有します。
- `DEV_OPEN` の flags は READ／WRITE の少なくとも一方です（他の bit は BAD_ARG）。`CNET_SENDTO` は WRITE、`CNET_RECVFROM` は READ が必要で、ないと ACCESS です。
- アドレスは `NET << 16 | NODE` の u32 です。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1400` | `CNET_BIND` | `a0` = ソケット（0 なら 128〜254 から動的割当） | `a0` = 確保したソケット |
| `0x1401` | `CNET_SENDTO` | `a0` = 宛先アドレス、`a1` = 宛先ソケット \| PROTO << 8、データ = ペイロード（1024 bytes まで） | — |
| `0x1402` | `CNET_RECVFROM` | `a0` = 0 か `NONBLOCK`（1） | `a0` = 送信元アドレス、`a1` = 送信元ソケット \| PROTO << 8 \| flags << 16（bit16 = ブロードキャストで受信）、データ = ペイロード |
| `0x1403` | `CNET_INFO` | — | `a0` = 状態（bit0 LINK、bit1 PROBING、bit2 READY、bit3 CONFLICT）、`a1` = 自アドレス（READY でなければ 0）、`a2` = bind したソケット（未 bind は 0） |

- `CNET_BIND`: bind 済みは BUSY、255 超は BAD_ARG、使用中・予約のソケット（4 と 255）は EXISTS、空きがなければ LIMIT。
- `CNET_SENDTO`: 未 bind は BAD_ARG、1024 bytes 超は LIMIT、ノード 0 などの不正な宛先は BAD_ARG、ノード番号の取得中は BUSY、衝突で取得に失敗していれば ADDRESS_CONFLICT、セグメント未接続は NO_MEDIA、別のネットワーク宛て（ルータは未対応）は NOT_FOUND。届いたかどうかは分かりません（データグラムは失われることがあります）。
- `CNET_RECVFROM`: キューの先頭 1 個を返して取り除きます。空なら、呼び出しスレッドだけを `PEC_READ` と同じく待たせ、カーネルが 100 Hz のタイマーで再確認します（NONBLOCK なら WOULD_BLOCK）。応答バッファがペイロードより小さければ LIMIT で、データグラムはキューに残ります。カードの受信キューはソケットごとに 8 個で、あふれた分は捨てられます。
- `ST_STAT` は DEVICE、mode `0x0036`。`ST_SYNC` は成功する no-op。`ST_READ`／`ST_WRITE`／seek などは UNSUPPORTED です。ユーザーバッファは IPC の検証後に `mm_copy_*` でコピーします。
- 定数は `<foundation/cnet.h>` にあります。

#### libcnet（WAL `cnet` 1.1、`/lib/cnet.1.wal`）

`/dev/cnet` の上のライブラリです。ヘッダーは `<foundation/libcnet.h>`、実装は `foundation/lib/cnet`。`fnd` WAL を import する WAL で、既定のディスクに入ります（利用側は `--import-wal` で `fnd` と `cnet` の両方を指定します）。

- `cnet_open(socket, &h)` は `/dev/cnet` を READ|WRITE で開いて bind します。`cnet_close(h)` は `fnd_close` と同じです。
- `cnet_wait_ready(h, ticks)` は 1 tick ずつ眠ってノード番号の取得を待ちます（OK、NO_MEDIA、ADDRESS_CONFLICT、TIMEOUT）。`cnet_info_get(h, &info)` は `CNET_INFO` の結果を返します。
- `cnet_sendto(h, addr, socket, proto, data, len)` と `cnet_recvfrom(h, buf, cap, flags, &from)`。`cnet_recvfrom` は受信した長さ（0 以上）を返し、`from`（0 でもよい）に送信元アドレス・ソケット・PROTO・flags を入れます。
- `cnet_parse_addr("0001.0020", &addr)` は `NET.NODE` を読みます。既定は 16 進で、文字列の先頭に `!` を付けると NET・NODE が 10 進になります（`"!1.32"`。[spec_NET §2](spec_NET.md)）。ローカルネットワークのノードは短縮表記 `.NODE` または `NODE`（例: `.20`、`20`、10 進なら `!32`）でも指定でき、どちらも NET 0（自ネットワーク）になります。`cnet_format_addr(addr, out)` はフル表記の `"0001.0020"`（16 進 4 桁）を書きます（`out` は 12 byte）。
- `cnet_parse_endpoint("0001.0020:64", &addr, &socket)` はソケット付きのエンドポイント `ADDR:SOCK` を読みます（1.1 で追加）。ADDR は `cnet_parse_addr` と同じで、SOCK は常に 10 進の `0`〜`255` です（先頭の `!` は ADDR だけに効きます）。`:SOCK` がなければ `*socket` は呼び出し側の値（既定値）のまま変わりません。ソケットを必須にするときは 0 を入れて呼び、0 のままなら誤りとします。`cnet_format_endpoint(addr, socket, out)` は `"0001.0020:64"`（ADDR は 16 進 4 桁、SOCK は 10 進）を書きます（`out` は 16 byte）。
- シェルコマンド `cnet`（`foundation/bin/cnet.c`）が利用例です。`cnet` で状態とアドレスを表示し、`cnet ping ADDR [count]` はエコーで応答を確かめ、`cnet send ADDR:SOCK TEXT...` は PROTO 0x80 のテキストを送り、`cnet recv SOCK [count]` は受信して表示します。
- テストは `foundation/tests/cnet`。testbench の拡張スロット 0 に CNET カードを置き、UDP セグメントの向こう側を Python で書いた独立した CNET ノードにして、ping・送信・受信・タイムアウト・カードなしを確かめます。

#### libl3p（WAL `l3p` 1.0、`/lib/l3p.1.wal`）

CNET の上のトランスポート層 [L3P](spec_NET_L3P.md) のうち、開始側（トランザクション、ストリーム、結合なしの問い合わせ）を実装したライブラリです。ヘッダーは `<foundation/l3p.h>`、実装は `foundation/lib/l3p`。`fnd` だけを import し、libcnet のコード（`foundation/lib/cnet/cnet.c`）を静的に含みます。プロセスの領域は 8 個（Extension P）で、`fnd`・`cnet`・`l3p` の 3 つを import するプログラムは収まらないためです。アドレスの補助関数（`cnet_parse_endpoint` など）が要るプログラムも、`cnet` を import せずに `cnet.c` を一緒にリンクします（`telnet`／`ssh`）。既定のディスクに入ります。

- 結合の状態は呼び出し側の `l3p_assoc`（約 9 KiB）に置きます。結合ごとに動的割当の CNET ソケットを 1 個使います。1 つのスレッドから使います。
- `l3p_open(addr, socket, kind, opts, &a)` は結合を開き、確立まで（最大 15 秒）待ちます。暗号化（`L3P_OPT_ENC`）はまだ UNSUPPORTED です。
- トランザクション: `l3p_txn_send`（窓が満ちていれば WOULD_BLOCK）、`l3p_txn_wait`、`l3p_txn_call`。
- ストリーム: `l3p_write`（入るだけ受け取る）、`l3p_read`（OK、WOULD_BLOCK、相手の FIN の後は END）、`l3p_shutdown`。イベントループは 1 tick ごとに `l3p_poll` を呼び、再送とタイムアウトを進めます。
- `l3p_close`（未応答の要求や両方向の FIN を待って CLOSE）、`l3p_abort`（RESET ABORT）、`l3p_info`（状態、RESET の理由と文）、`l3p_ucall`（結合なしの問い合わせ。ブロードキャスト可）。
- エラー: 相手が応答しなくなると TIMEOUT（以後の操作は STALE）、相手の RESET は IO（理由と文は `l3p_info`）、相手が閉じた後は PEER_GONE。
- OPEN の NONCE と UREQ の SEQ には、プロセスごとに一度 `/dev/trng` から取った種（TRNG がなければ RTC の秒）を混ぜます。起動からの tick だけでは再起動したノードが同じ NONCE を送り、サーバーが古い結合を返すためです（spec_NET_L3P §4.1）。

### 9.7 netfs サービス `netfs` と `/net`

[CFP](spec_NET_FP.md) のクライアントです（spec_NET_FP §11）。`foundation/services/netfs` の同梱モジュールで、fs や pipe と同じく `FND_CAP_SVC` を持って `svc_register("netfs")` します（シェルから起動したプログラムは CAP_SVC を持てないので、サービスを登録できません）。libl3p と libcnet のコードを静的に含みます。何も mount していない間はメッセージを待つだけで、L3P の状態（mount ごとに約 9 KiB）は mount している間だけ確保します。

- `/net` はルートの予約名で、仮想ディレクトリです（FS2 §11.1）。その下の名前は netfs が mount したもので、fs は `NET_SET` で受け取った一覧を `/net` の列挙と検索に使います。
- `/net` を通るパスでは、fs は `.` と `..` を絶対パスの文字列の上で先に処理します（`/net/<名前>` の下の実体は fs が知らず、サーバー側で変わりうるため。spec_NET_FP §11.3）。結果が `/net/<名前>` の下なら netfs へ転送し、それ以外なら結果のパスで通常どおり探索します。`/net` を通らないパスは変わりません。cwd が `/net/<名前>` の下にあるセッションでは、cwd はパスとしてだけ持ちます。
- fs は転送する要求を 2 本のワーカースレッドに渡し、ワーカーが netfs を呼んでクライアントのトークンに応答します。そのため、ネットワークの応答待ち（最大 15 秒）の間もローカルのパスの操作は止まりません。3 つ目の転送要求は、ワーカーが空くまで fs のメインスレッドを待たせます。
- mount されていない名前の下は NOT_FOUND（`/net` 自体への作成は READ_ONLY）、mount をまたぐ改名と `/net` の外との改名は CROSS_DEVICE です。mount 点自体の削除・改名は netfs が BUSY、作成は EXISTS にします。

| op | 名前 | 送り先 | 要求 | 応答 |
|---|---|---|---|---|
| `0x0500` | `NET_SET` | fs のセッション | データ = mount 名（各 1〜31 byte の英小文字・数字・`_`・`-`、NUL 終端）を並べたもの。最大 8 個 | — |
| `0x0510` + n | `NET_FS` | netfs | fs の操作 `0x0100` + n（OPEN〜VOLUME_INFO）を、`a0`〜`a3` はそのまま、データ = `/net` より下のパス（`名前/a/b`。ディレクトリを指す末尾の `/` は残す）で。RENAME は 2 つのパスを続け、`a0` = 1 つ目の長さ | fs の操作と同じ。OPEN・DIR_OPEN は netfs のストリーム／ディレクトリ CHANNEL を `XFER_HANDLE` で返し、fs はそれをクライアントへ転送する |
| `0x0580` | `NET_MOUNT` | netfs | `a0` = サーバーのアドレス、`a1` = bit0 `RO`、bit1 `ENC`、`a2` = 輸出名の長さ、データ = 輸出名と mount 名 | — |
| `0x0581` | `NET_UMOUNT` | netfs | データ = mount 名 | — |
| `0x0582` | `NET_LIST` | netfs | — | `a0` = 数、データ = mount ごとに 76 byte（アドレス、flags、up の u32 をホストの byte 順、名前 32 byte、輸出名 32 byte） |

- NET_FS の FS_CWD_SET はワーカーが FS_STAT として送り、ディレクトリなら fs の内部の CHANNEL で cwd を設定します（fs の内部操作で、他からは使えません）。
- netfs が開いたファイル・ディレクトリへの `ST_*`・`DIR_*` は、fs を通らず netfs に届きます。`ST_READ`／`ST_WRITE` は IOUNIT ごとの READ／WRITE に分けて L3P の窓の範囲で続けて送り、位置は netfs が持ちます。L3P の結合が壊れると、そのセッションの CHANNEL は STALE を返し、次のパスの操作で新しい結合を作ります。
- mount の同時数は 4、netfs の開いたオブジェクトは 32 個です。1 本のスレッドで順に処理するので、応答の遅いサーバーは他の mount の操作も待たせます。
- `NET_MOUNT` の `ENC` は libl3p が暗号化に対応するまで UNSUPPORTED です。
- テスト: fs の転送の規則は `foundation/tests/fs`（NetTests）、シェルからの操作は `foundation/tests/cfp`（testbench と同じプロセスの `cfp_server.py`）。

### 9.8 PeC 入力 `/dev/input`

`<foundation/input.h>`。カーネルのドライバ（`kernel/input.c`）が PeC のイベント FIFO の唯一の読み手で、tick（100 Hz）とデバイス呼び出しのたびに FIFO を空にします。console には生のイベントを予約サービス `dev.coninput`（`FND_CAP_SVC` を持つプロセスだけ、1 ストリーム）で渡します。SLINK の PERIPH チャネル（[SLINK §7.4](spec_SLINK.md)）で届くホストのキーボード、マウス、ゲームパッドも、同じ状態・レコード・console の入力に合流します。FPGA（`FND_PLATFORM_TANG`）では PeC 入力の MMIO を読まず、入力は SLINK のホストからだけ届きます。

UID 0、mode `0x0024`。READ のみで開け（WRITE は BAD_ARG）、同時に 1 ストリーム（2 個目は BUSY）。最後の参照が閉じると GRAB を解除します。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1500` | `INPUT_GET_STATE` | — | データ = 状態（352 bytes、big-endian u32。容量不足は LIMIT で何も消費しない） |
| `0x1501` | `INPUT_GRAB` | `a0` = 1 で占有、0 で解除（他は BAD_ARG） | — |
| `0x1502` | `INPUT_GET_INFO` | — | `a0` = 接続中のパッドの bit（0〜3）、`a1` = マウスの有無（常に 1） |

状態のオフセット（`FND_INPUT_OFF_*`）: `0x04` フラグ（bit 0 overflow、bit 1 GRAB 中）、`0x08` VSync の通し番号、`0x10`／`0x30`／`0x50` キーボードの `down`／`pressed`／`released`（HID usage `u` は word `u/32` の bit `u%32`）、`0x70`〜`0x90` マウス（X、Y、DX と DY と縦横ホイールの累積、ボタンの down／pressed／released）、`0xA0 + slot × 0x30` パッド（STATUS、down、pressed、released、LEFT_X、LEFT_Y、RIGHT_X、RIGHT_Y、TRIGGERS、CAPS）。`pressed`／`released`／累積値は、このストリームで前回 `INPUT_GET_STATE` を呼んでからの変化で、取得すると 0 に戻ります（console の `CON_KEY_STATE` とは独立）。同じ間隔で押して離したキーは両方が立ち、`down` は 0 です。

`ST_READ` は 8 byte のレコード `{u32 tick, u32 event}`（event は PeC の EVENT_DATA そのまま）を返します。長さは 8 の倍数（他は BAD_ARG）、空なら WOULD_BLOCK、待ち行列は 256 件で、溢れたら新しいイベントを捨ててフラグ bit 0 を立てます。

`INPUT_GRAB(1)` の間、キーボードのイベントは console へ渡りません。例外は、console が押下を見たキーの解放と、Ctrl+C（押されている Ctrl を先に渡す）です。C API は `fnd_input_get_state`、`fnd_input_grab`、`fnd_input_get_info`。

### 9.9 VPU 3D コマンド FIFO `/dev/vpu`

`foundation/kernel/vpu.c` が提供するカーネルドライバです。UID 0、mode `0x0036`。fs が予約サービス `dev.vpu`（`svc_register` は EXISTS）へ `DEV_OPEN` を送り、ストリーム CHANNEL を転送します。ハードウェアは [VPU 仕様](spec_VPU.md)。READ／WRITE のどちらか以上で開け、同時に開けるストリームは1個（2個目は BUSY）。dup・転送は権限と寿命を共有します。VPU の ID が `VPU1` でなければ NO_MEDIA です。

- WRITE 付き open は OUTPUT_GP を保存して VPU を soft reset し、`RESOLUTION`=0 と色・Z ターゲット（§10.1 の `Low`）を設定します。最後の参照が閉じると soft reset して保存した OUTPUT_GP を戻します。READ だけの open は VPU を変更しません。
- 色・Z ターゲットの設定はドライバの仕事です。クライアントは `SET_TARGET` を送れません（送ると BAD_ARG）。ターゲットは [CGE 仕様 §10.1](spec_CGE.md) の番地（色 `0x400000`、Z `0x52C000`）です。VRAM が `Low` の Z ターゲット末尾（`0x577000`）に満たない環境では open は NO_MEDIA、`VPU_SET_RESOLUTION(1)` は `0x658000` を確かめて NO_MEDIA です。
- `ST_WRITE` は VPU のコマンド語の列（big-endian）です。長さは4の倍数で、そうでなければ BAD_ARG。**1回の呼び出しはコマンドの先頭から始まらなければならず、コマンドを呼び出しにまたがって分割できません。** 許可するのは、ペイロードにシステムアドレスを含まない `0x00` END、`0x01` SET_STATE、`0x02` SET_MATRIX、`0x04` CLEAR、`0x12` DRAW_FLAT_TRIANGLE、`0x14` DRAW_TL_TRIANGLE、`0x15` SET_LIGHT、`0x16` DRAW_TL_LIT_TRIANGLE、`0x17` TEXTURE_UPLOAD、`0x18` DRAW_TEXTURED_TRIANGLE、`0x19` DRAW_TEXTURED_LIT_TRIANGLE、`0x1A` MODEL_UPLOAD、`0x1B` DRAW_MODEL、`0x7F` NOP と、VPU v2 の `0x20`〜`0x27`（下の「クライアントヒープ」）だけです。`0x03` SET_TARGET、`0x10` DRAW_TRIANGLES、`0x11` DRAW_INDEXED と未知の opcode、固定長の不一致、データ末尾で切れたコマンドは BAD_ARG で、`a0` にその手前までに投入した byte 数を返します。FIFO（4096 語）に入る完全なコマンドだけを投入し、1個も入らなければ WOULD_BLOCK です。短い書き込みはコマンドの境界で止まるので、呼び出し側は `a0` の語数から再開できます。
- IPC のデータは 4096 bytes までなので、`ST_WRITE` 1回で送れる最大のコマンドは 1024 語です。それより大きい `TEXTURE_UPLOAD`／`MODEL_UPLOAD`／`SHADER_UPLOAD`／`SET_CONST` は `VPU_WRITE_PART` で分けて送ります。
- `VPU_WRITE_PART` は WRITE が必要で、`TEXTURE_UPLOAD`（`0x17`）、`MODEL_UPLOAD`（`0x1A`）、`SHADER_UPLOAD`（`0x20`）か `SET_CONST`（`0x22`）**1個**を複数回の呼び出しに分けて送ります。最初の呼び出しはコマンドの header から始め、続きの呼び出しは残りの語だけを送ります。他の opcode、コマンド長を超えるデータは BAD_ARG です（送りかけの状態は変わりません）。FIFO の空きの分だけ受け付けて `a0` に byte 数を返し、空きがなければ WOULD_BLOCK です。コマンドが完成するまで `ST_WRITE` と `VPU_SET_RESOLUTION` は BUSY です。`VPU_RESET` と close は送りかけのコマンドを捨てます。
- `ST_STAT` は DEVICE、mode `0x0036`、size 0（READ だけなら READ_ONLY）。`ST_SYNC` は即時成功で、描画完了を保証しません。`ST_READ`、`ST_SEEK`、`ST_TRUNCATE` は UNSUPPORTED。

| op | 名前 | 要求 | 応答 |
|---|---|---|---|
| `0x1600` | `VPU_GET_STATUS` | `a0` = STICKY（`0x3C`）の W1C マスク（0 なら消さない。非0は WRITE が必要） | `a0` = STATUS、`a1` = FIFO_LEVEL（語）、`a2` = FIFO_CAPACITY（語）。消去前の値 |
| `0x1601` | `VPU_SET_OUTPUT` | `a0` = 出力 GP 0〜7（範囲外は BAD_ARG） | — |
| `0x1602` | `VPU_RESET` | — | soft reset し、`RESOLUTION`=0 とターゲットを設定し直す |
| `0x1603` | `VPU_WAIT_IDLE` | `a1` = タイムアウト（tick、`FND_FOREVER` 可） | BUSY が解けたら返る。0 で BUSY なら WOULD_BLOCK |
| `0x1604` | `VPU_SET_RESOLUTION` | `a0` = 0（320×240）か 1（640×480）。他は BAD_ARG | `RESOLUTION` を設定し、ターゲットを `Low`／`High` へ置き直す。面は消える |
| `0x1605` | `VPU_WRITE_PART` | データ = アップロードコマンドの一部（4〜4096 bytes） | `a0` = 受け付けた byte 数、`a1` = 残りの語数 |
| `0x1606` | `VPU_SET_DOUBLE_BUFFER` | `a0` = 0（解除）か 1（有効）。他は BAD_ARG | — |
| `0x1607` | `VPU_FLIP` | `a1` = タイムアウト（tick、`FND_FOREVER` 可） | VPU が idle になってから表示面と描画面を入れ替える。0 で BUSY なら WOULD_BLOCK、時間切れは TIMEOUT |
| `0x1608` | `VPU_GET_INFO` | — | `a0` = クライアントヒープの byte 数、`a1` = `CAPS`、`a2` = `LIMITS`（[VPU 仕様 §7](spec_VPU.md)。v1 だけの VPU は両方 0） |
| `0x1609` | `VPU_HEAP_WRITE` | `a0` = ヒープ内 offset、データ = 書く内容（4〜4096 bytes） | `a0` = 書いた byte 数。WRITE が必要 |
| `0x160A` | `VPU_SET_RECT` | `a0`〜`a3` = x、y、幅、高さ（画素、左上原点） | 以後の描画と `CLEAR` をその矩形だけにする。WRITE が必要 |

**ダブルバッファ**。有効の間、描画コマンドは表示していない色面に描き、`VPU_FLIP` でその面を表示します。Z 面は1枚を共用します。面の番地はドライバが決めます（[CGE 仕様 §10.1](spec_CGE.md)）。`VPU_SET_DOUBLE_BUFFER` は VPU が BUSY か `VPU_WRITE_PART` の途中なら BUSY エラーです。有効化は1枚目の面を表示し、2枚目の色面（透明）と Z 面（1.0）を消します。解除は1枚目の面を表示して描画先にします（内容は消しません）。2枚目の面が VRAM に収まらない場合は NO_MEDIA（320×240 は 8 MiB で足り、640×480 は `0x8B0000` 以上が必要）、`DISPLAY_BASE` のないデバイスは UNSUPPORTED です。有効でないときの `VPU_FLIP` は BAD_ARG です。flip 後の描画面には前の frame が残るので `CLEAR` してください。`VPU_RESET`、`VPU_SET_RESOLUTION`、open、close は解除します。VBlank のラッチはないので、`FB_WAIT_VSYNC` の直後に flip してください。2つの操作は WRITE が必要です。

**クライアントヒープと VPU v2**。VPU v2（[VPU 仕様 §11](spec_VPU.md)）の頂点・インデックス・テクスチャは VRAM に置きます。ドライバは VRAM の一部をクライアントヒープとして貸し、v2 のコマンドはヒープの先頭からの offset で番地を書きます。ヒープは VRAM が `0xB00000` 以上なら `[0xA00000, VRAM 末尾)`、それ未満なら `[0x180000, 0x200000)`（512 KiB）です（[CGE 仕様 §10.1](spec_CGE.md)）。どちらも VDP・SGC・VPU のどの面とも重なりません。

- `ST_WRITE` は v2 の `0x20` SHADER_UPLOAD、`0x21` SET_SHADER、`0x22` SET_CONST、`0x23` SET_ATTR_LAYOUT、`0x24` SET_SAMPLER、`0x25` DRAW_V2、`0x26` SET_TEXTURE、`0x27` SET_BLEND を受け付けます。番地を含む2つはドライバが検査して VRAM の offset に直してから投入します。`SET_TEXTURE` は `base` が4の倍数、ID が `0xFFFFFFFF` でなく、形式・寸法・レベル数から求めた全体（各レベルを4 byte に切り上げ、キューブマップは6面）がヒープに収まることが必要です。`DRAW_V2` は、ドライバがこのストリームで最後に投入した有効な `SET_ATTR_LAYOUT` の stride を使い、`vertex_base` が4の倍数、`vertex_count` が1〜65536、頂点範囲がヒープ内、インデックスがあれば整列（U16 は2、U32 は4）、`index_count` が 2^20 以下でその範囲がヒープ内であることを確かめます。属性配置がまだない（open、`VPU_RESET` の後）か検査に通らなければ BAD_ARG です。`SET_ATTR_LAYOUT` も VPU と同じ規則（stride 4〜256 の4の倍数、属性1〜16個、各属性が stride に収まる）で検査し、通らなければ BAD_ARG です。
- `VPU_HEAP_WRITE` は CPU でヒープへ直接書きます。offset と長さは4の倍数で、範囲がヒープ内でなければ BAD_ARG。**FIFO の順序と無関係に即座に書く**ので、投入済みのコマンドがまだ読む範囲を書き換えるときは先に `VPU_WAIT_IDLE` してください。
- `VPU_SET_RECT` は描画ターゲットを現在の解像度の面の部分矩形に置き直す `SET_TARGET` を、投入済みのコマンドの後ろへ入れます。VPU にはその矩形がターゲット全体に見えるので、NDC の `[-1, 1]` がその矩形に写り、クリップもその縁で止まります（GL のビューポートとシザーに使う）。幅と高さが両方0なら面全体に戻します。矩形が面からはみ出す、幅か高さの一方だけ0は BAD_ARG、`VPU_WRITE_PART` の途中は BUSY、FIFO に7語の空きがなければ WOULD_BLOCK です。`VPU_SET_RESOLUTION`、`VPU_SET_DOUBLE_BUFFER`、`VPU_RESET`、open、close は面全体に戻します。`VPU_FLIP` は矩形を保ちます。

STATUS の bit は `0x01` BUSY、`0x02` FIFO_FULL、`0x04` DONE、`0x08` COMMAND_ERROR、`0x10` TARGET_ERROR、`0x20` FIFO_OVERFLOW です（`<foundation/vpu.h>` の `FND_VPU_STATUS_*`）。DONE とエラーは W1C です。

C API は `<foundation/vpu.h>` の `fnd_vpu_get_status`、`fnd_vpu_set_output`、`fnd_vpu_reset`、`fnd_vpu_wait_idle`、`fnd_vpu_set_resolution`、`fnd_vpu_set_double_buffer`、`fnd_vpu_flip`、`fnd_vpu_submit`（コマンド境界で分けて投入し、語数を返す。1個も入らなければ WOULD_BLOCK）、`fnd_vpu_upload`（`VPU_WRITE_PART` で大きなアップロードコマンド1個を送り切る）、`fnd_vpu_get_info`、`fnd_vpu_heap_write`（4096 bytes ごとに分けて書く）、`fnd_vpu_set_rect` とコマンド定数です。OpenGL 1.1 の互換ライブラリ libgl はこの上にあります（[libgl 仕様](spec_Foundation_gl.md)）。`fnd_write` は短い書き込みを IO にするので、`/dev/vpu` には `fnd_vpu_submit` を使ってください。

### 9.10 疑似端末 `/dev/ptmx`・`/dev/pty0`〜`/dev/pty7`

`pty` サービス（`dev.pty`、`foundation/services/pty`）が、端末エミュレータや遠隔ログインのためにコンソール互換の端末を作ります。8 組まで同時に使えます。fs は 9 個のノードを同じサービスへ結び付け、`DEV_OPEN` の `a1` でノードを区別します（0 = `ptmx`、n + 1 = `pty<n>`。ほかのデバイスサービスは `a1` を使いません）。

| ノード | mode | 型 | 意味 |
|---|---|---|---|
| `/dev/ptmx` | `0x0036` | DEVICE | 開くと空いている組の**マスター**になる。空きがなければ `FND_E_LIMIT` |
| `/dev/pty<n>` | `0x0036` | CONSOLE | 組 n の**スレーブ**。マスターが開いていなければ `FND_E_NO_MEDIA` |

マスターを開いたプログラム（端末エミュレータ）は、`FND_PTY_GET_INFO`（`0x1700`、応答 `a0` = n）で番号を知り、`/dev/pty<n>` を開いて、子プログラムの STDIN／STDOUT／STDERR に渡します。子がコンソールの操作（`fnd_con_*`、§8.3）も端末へ向けるには、`fnd_exec_t.flags` に `FND_EXEC_CONSOLE_STDIN` を指定して、`std_in` を CONSOLE の役割にします（指定しなければ子は親のコンソールを引き継ぎます）。スレーブの `ST_STAT` は型が CONSOLE なので、`fnd_stream_stat` による端末判定（`cat`、`more`、pkcl の `isatty`）が通ります。

- **マスター**：`ST_READ` はスレーブの出力（LINE モードのエコーを含む）を読みます。出力がなければ待ち、スレーブ側がすべて閉じたあとは残りを返してから 0 byte（EOF）です。`ST_WRITE` は端末の入力で、UTF-8 と §8 の UART と同じキー列（矢印、Home/End/Delete、PageUp/Down、`ESC [ 1;m A` などの修飾付き、`ESC O`、Ctrl+文字、CR／LF／CRLF の Enter、BS／DEL の Backspace、5 tick 待って確定する単独 ESC）をキーに変換します。マスターへの書き込みは待たず、読まれないキーはキュー（256 キー）が満杯のときに捨てます。マスターを閉じると**ハングアップ**になり、スレーブの `ST_READ` は 0 byte、`ST_WRITE` と `CON_BREAK_WAIT` は `FND_E_PEER_GONE` を返し、待っている要求も同じ結果で終わります。スレーブがすべて閉じ、マスターも閉じると組は解放されます。
- **スレーブ**：コンソールのプロトコル（§8.2〜§8.4）を話します。`LINE`／`RAW`／`RAW_NOBREAK` の入力、`CON_READ_KEY`、`CON_BREAK_WAIT`（Ctrl+C）、Ctrl+D の EOF は、キーがマスターの書き込みから来る点を除いてコンソールと同じです。`ST_WRITE` は出力バッファ（8192 bytes）にそのまま積まれ、入りきらないときは全体が入るまで待ちます（pipe と同じ原子的な書き込み）。`CON_CLEAR`、`CON_SET_CURSOR`、`CON_SET_COLOR` は ANSI（`ESC [ 2 J ESC [ H`、`ESC [ r ; c H`、`ESC [ 0 ; fg ; bg m`）としてマスターへ出ます。`CON_GET_SIZE` は端末の大きさです。`CON_GET_DISPLAY` は 1（80 列）を返し、`CON_GET_CURSOR`、`CON_KEY_STATE`、`CON_SET_DISPLAY`、レイアウトの操作は `FND_E_UNSUPPORTED` です（画面を持たず、物理キーもないため）。
- **マスターの操作**：`FND_PTY_SET_SIZE`（`0x1701`、`a0` = 桁、`a1` = 行、1〜1000。既定 80×24）、`FND_PTY_GET_SIZE`（`0x1702`、応答 `a0`、`a1`）、`FND_PTY_SET_FLAGS`（`0x1703`、`a0` = フラグ、応答 `a0` = 変更前のフラグ）。フラグは `FND_PTY_F_ONLCR`（1、既定で有効）だけで、有効なときスレーブの出力（LF の直前が CR でないもの）と LINE モードのエコーの LF を CR LF にします。バイト列をそのまま受け取りたいときは 0 にします。サイズの変更を知らせるシグナルや通知はありません。スレーブの `CON_GET_SIZE` が現在の値を返すので、クライアントが必要なときに読み直します。これらの操作をスレーブへ送ると `FND_E_UNSUPPORTED` です。
- `DEV_OPEN` ごとに 1 ストリームができ、fork や dup で増えたハンドルはそのストリームを共有します。サービスは、そのストリームの最後のハンドルが閉じられたとき（`CLIENT_GONE`）に閉じたと扱います。
- GUI の `terminal`（`/bin/terminal`）は、プログラムごとに pty を作り、スレーブを STDIN／STDOUT／STDERR と CONSOLE（`FND_EXEC_CONSOLE_STDIN`）にして起動します。実行中のキーは端末の入力としてマスターへ送るので、行編集とエコーはスレーブ側が行います。

## 10. 構造体

### 10.1 `fnd_stat`（64 bytes）

| Off | 名前 | 意味 |
|---:|---|---|
| 0 | `type` | 1 FILE、2 DIR、3 DEVICE、4 CONSOLE、5 PIPE |
| 4 | `mode` | FS2 §8 の mode |
| 8 | `uid` | 所有者 |
| 12 | `flags` | bit 0 `READ_ONLY`（mount か媒体が書き込み禁止）、bit 1 `SEEKABLE`。その他は 0 |
| 16 | `size_hi`／20 `size_lo` | 大きさ（byte） |
| 24 | `created_sec_hi`／28 `created_sec_lo` | 作成時刻（i64 UNIX 秒） |
| 32 | `created_ms` | 0〜999 |
| 36 | `modified_sec_hi`／40 `modified_sec_lo` | 更新時刻 |
| 44 | `modified_ms` | |
| 48 | `changed_sec_hi`／52 `changed_sec_lo` | 変更時刻 |
| 56 | `changed_ms` | |
| 60 | — | 予約。0 |

- デバイスとコンソールの大きさと時刻は原則0です。`fb0` のストリームstatは選択形式のビットマップbyte数を返します（パスstatの大きさは0）。
- `ST_STAT` と `FS_STAT` は同じ形式を返します。

### 10.2 ディレクトリのエントリ

| Off | 名前 | 意味 |
|---:|---|---|
| 0 | `rec_len` | このエントリの byte 数（4 の倍数） |
| 4 | `stat` | `fnd_stat`（64 bytes） |
| 68 | `name_bytes`（u16）／70 `name_chars`（u16） | 名前の byte 数と scalar value の数 |
| 72 | `name` | UTF-8 の名前（NUL なし）。4-byte 境界まで 0 で埋める |

名前は保存されている形のまま返します。最大のエントリは 72 + 1024 = 1096 bytes です。

### 10.3 `fnd_volinfo`（32 bytes）

| Off | 名前 | 意味 |
|---:|---|---|
| 0 | `fs_type` | 1 FS2、2 DSFS、3 RAM、4 仮想（dev、os）、5 ネットワーク（`/net/<名前>`、§9.7。`slot` は `0xFFFFFFFF`） |
| 4 | `flags` | bit 0 `READ_ONLY` |
| 8 | `total_hi`／12 `total_lo` | データ領域の容量（byte） |
| 16 | `free_hi`／20 `free_lo` | 空き容量（byte） |
| 24 | `slot` | IDC slot（0〜3）。媒体がなければ `0xFFFFFFFF` |
| 28 | — | 予約。0 |

FS2 の容量は 508 bytes × データ block 数で数えます。

## 11. libfnd

### 11.1 型と規則

```c
typedef int32_t  fnd_status;   /* 0 = 成功、負 = エラー（§3） */
typedef uint32_t fnd_handle;   /* カーネルのハンドル番号。0 = なし */
```

- 関数は `fnd_status` を返し、結果は出力引数で返します。失敗したときは、出力引数を変更しません。
- 成功は 0 です。終わりに達したことを返す関数（`fnd_dir_next`、`fnd_con_read_line`）だけは、そのとき 1（`FND_END`）を返します。
- 文字列の引数は NUL で終わる UTF-8 です。
- libfnd の関数はスレッドから同時に呼んでよい（同じハンドルへの同時の呼び出しの順序は規定しない）。ただし `fnd_mem_*` は内部で排他します。
- 実装は `foundation/lib/fnd`、ABI の番号は `foundation/include/foundation/api.h` に置きます。

### 11.2 起動と終了

```c
fnd_status fnd_init(void);                /* 起動コードが main の前に呼ぶ */
uint32_t   fnd_argc(void);
const char *fnd_argv(uint32_t i);         /* 範囲外は NULL */
fnd_handle fnd_std_in(void);              /* 役割がなければ 0 */
fnd_handle fnd_std_out(void);
fnd_handle fnd_std_err(void);             /* なければ fnd_std_out() */
fnd_handle fnd_console(void);
fnd_handle fnd_fs(void);
void       fnd_exit(int32_t code);        /* proc_exit。戻らない */
```

- `fnd_init` は `proc_startup` で起動ブロック（[Foundation §9.3](spec_Foundation.md)）を読み、argv、cwd、役割表を取り出します。起動ブロックがない、または壊れている場合は、argc = 0、役割なしとして続けます。
- `FS` の役割がなければ、最初に fs を使うときに `svc_lookup("fs")` で新しいセッションを得ます。
- 起動ブロックの cwd は、fs のセッションの cwd に `FS_CWD_SET` で設定します。失敗した場合、cwd は `/` のままです。
- `main` から戻ると、その戻り値で `fnd_exit` します。

### 11.3 ストリームとファイル

```c
fnd_status fnd_file_open(const char *path, uint32_t flags, uint32_t mode, fnd_handle *out);
fnd_status fnd_read(fnd_handle h, void *buf, uint32_t len, uint32_t *got);
fnd_status fnd_write(fnd_handle h, const void *buf, uint32_t len, uint32_t *put);
fnd_status fnd_seek(fnd_handle h, int64_t off, uint32_t whence, uint64_t *pos);
fnd_status fnd_stream_stat(fnd_handle h, fnd_stat_t *st);
fnd_status fnd_truncate(fnd_handle h, uint64_t size);
fnd_status fnd_sync(fnd_handle h);
fnd_status fnd_close(fnd_handle h);       /* handle_close */
```

- `fnd_read` と `fnd_write` は 4096 bytes を超える要求を分割します。`fnd_read` は、EOF か、デバイスが短い応答を返したところで止めます。`fnd_write` は全部を書くか、エラーで止めます（書けた分は `*put` に入る。この場合だけ、失敗しても出力引数を設定する）。
- `fnd_file_open` の `mode` は `FND_MODE_DEFAULT` を使えます。

### 11.4 パスとディレクトリ

```c
fnd_status fnd_path_stat(const char *path, fnd_stat_t *st);
fnd_status fnd_file_delete(const char *path);
fnd_status fnd_file_rename(const char *old_path, const char *new_path);
fnd_status fnd_dir_make(const char *path, uint32_t mode);
fnd_status fnd_dir_remove(const char *path);
fnd_status fnd_path_chmod(const char *path, uint32_t mode);
fnd_status fnd_path_chown(const char *path, uint32_t uid);
fnd_status fnd_volume_info(const char *path, fnd_volinfo_t *vi);

fnd_status fnd_dir_open(const char *path, fnd_handle *out);
fnd_status fnd_dir_next(fnd_handle d, fnd_dirent_t *ent);   /* 終わりなら FND_END */
fnd_status fnd_dir_rewind(fnd_handle d);

fnd_status fnd_cwd_set(const char *path);
fnd_status fnd_cwd_get(char *buf, uint32_t cap, uint32_t *len);
```

- `fnd_dirent_t` は `fnd_stat_t stat`、`name_bytes`、`name_chars`、`char name[1025]`（NUL 終端）を持ちます。`fnd_dir_next` は `DIR_NEXT` の応答を内部にためて、1 件ずつ返します。
- C ABIでは長さ2欄はu32です。配置はstat=0、name_bytes=64、name_chars=68、name=72、全体1100 bytesです（§10.2のwire recordとは異なります）。`fnd_dir_rewind` は応答キャッシュも破棄し、`fnd_close` は確保したキャッシュを解放します。`FND_END` とエラー時には出力エントリを変更しません。これらと `fnd_file_rename` はWAL `fnd` 1.1の追加APIです。1.0の既存exportのシグネチャは変わりません。
- `fnd_cwd_get` の `cap` が足りなければ `FND_E_LIMIT` で、`*len` に必要な byte 数（NUL を含む）を入れます。
- `fnd_volume_info` は WAL `fnd` 1.5 の追加 API です。パスを含むボリュームの `fnd_volinfo_t`（§10.3）を返します。仮想ボリュームでは容量が 0、`slot` が `0xFFFFFFFF` です。`FS_VOLUME_INFO` の失敗（パスがない、容量が足りないなど）はそのまま返します。

### 11.5 コンソール

```c
fnd_status fnd_con_write(const char *text);                 /* STDOUT へ書く */
fnd_status fnd_con_read_line(char *buf, uint32_t cap, uint32_t *len);
fnd_status fnd_con_getkey(fnd_key_t *key);                  /* CONSOLE の CON_READ_KEY */
fnd_status fnd_con_pollkey(fnd_key_t *key);                 /* 非 blocking、入力なしは FND_END */
fnd_status fnd_con_set_mode(uint32_t mode);
fnd_status fnd_con_clear(void);
fnd_status fnd_con_size(uint32_t *cols, uint32_t *rows);
fnd_status fnd_con_set_cursor(uint32_t col, uint32_t row);
fnd_status fnd_con_get_cursor(uint32_t *col, uint32_t *row);
fnd_status fnd_con_set_color(uint32_t fg, uint32_t bg);
fnd_status fnd_con_break_wait(void);
```

- `fnd_con_read_line` は STDIN から LF まで（LF は含めず NUL で終端）を読みます。STDIN がコンソールでもファイルでも同じです。`cap` を超える行は、`cap - 1` bytes で切り、残りを次の呼び出しに回して `FND_E_LIMIT` を返します。EOF で何も読めなければ `FND_END` を返します。LF のない最後の行は、その行を返し、次の呼び出しが `FND_END` になります。
- `fnd_con_write` は STDOUT、`fnd_con_getkey` 以下は CONSOLE の役割のハンドルを使います。
- `fnd_con_pollkey` は入力があれば `FND_OK` とキーを返し、なければ待たずに `FND_END` を返します。キー順序と修飾キー処理は `fnd_con_getkey` と共通です。CONSOLE に `CON_READ_KEY` を `a0` = `FND_CON_NOWAIT`（1）で送ります（§8.3）。

### 11.6 プロセス

```c
typedef struct {
    uint32_t           argc;
    const char *const *argv;      /* argv[0] を含む */
    const char        *cwd;       /* NULL なら現在の cwd */
    fnd_handle         std_in, std_out, std_err;   /* 0 なら自分のものを渡す */
    uint32_t           flags;     /* FND_EXEC_KEEP_ARGV0（1）: argv[0] を置き換えずそのまま渡す。FND_EXEC_CONSOLE_STDIN（2）: 子の CONSOLE を std_in にする（§9.10）。他は予約。0 */
    const char *const *envp;      /* NULL 終端の "NAME=value"。NULL なら空の環境 */
} fnd_exec_t;

fnd_status fnd_proc_exec(const char *path, const fnd_exec_t *ex, fnd_handle *proc);
int32_t fnd_proc_fork(void);
fnd_status fnd_proc_wait(fnd_handle proc, int32_t *code);
fnd_status fnd_proc_kill(fnd_handle proc);
```

`fnd_runtime_start(info)` は WAL `fnd` 1.4 の追加で、コンパイラの起動コードが [WAX v4 §9](spec_WAX_v4.md#9-init-と-fini) の起動情報を渡すためのものです。`fnd_exit` はこれを使って FINI を呼びます。プログラムから呼ぶ必要はありません。

`fnd_proc_fork()` は WAL `fnd` 1.2 の追加 API です。カーネルの `proc_fork` を呼び、親に子の PROCESS ハンドル、子に 0、失敗時に負のエラーを返します。VM・単一スレッドなどの制約は [カーネル仕様 §9.6](spec_Foundation.md) を参照してください。ハンドルが指すファイル位置・fs セッション・cwd などのサービス側状態は親子で共有します。

環境変数は `WAL fnd 1.3` で加わりました。`fnd_envc()` と `fnd_env(i)` が、起動ブロック（[Foundation §9.3](spec_Foundation.md)、version 2）の環境を返します。子へは `fnd_exec_t.envp` で渡し、`fork` した子は環境をメモリごと引き継ぎます。環境と引数は合わせて起動ブロックの 4096 bytes に収まらなければならず、環境は 128 件までです。

`fnd_proc_exec` は次の手順で起動します。

1. `path` を `EXEC` で開き（X 権限の検査）、全体を `fnd_mem_alloc` の領域に読み込んで閉じる。大きさの上限は `FND_EXEC_IMAGE_MAX`（3 MiB）で、超えれば `FND_E_LIMIT`。カーネルの `FND_SPAWN_IMAGE_MAX` も 3 MiB で、WAX と依存 WAL の合計（4-byte 境界のパディングを含む）が staging 領域 `0x00100000..0x00400000` に収まらない場合も `FND_E_LIMIT`。親のヒープと子の実行用 RAM は別途必要。
2. `FS_SESSION_NEW` で子のための fs セッションを作る。
3. 起動ブロックを作る。cwd は `ex->cwd`、なければ `fnd_cwd_get` の値。役割表は 1 `STDIN`、2 `STDOUT`、3 `STDERR`、4 `FS`、5 `CONSOLE` で、`handles` にこの順に並べる（CONSOLE の役割がなければ 5 は省く）。
4. イメージが依存を持つ WAX v3／v4 なら、依存する WAL を集める（[Foundation §9.5](spec_Foundation.md)）。依存表の各 `(library_id, abi_major)` について `/lib/<library_id>.<abi_major>.wal` を `EXEC` で開いて読み込み、その WAL の依存表も同じようにたどる。同じ ID と major は 1 回だけ読む。ファイルがなければ `FND_E_DEPENDENCY`、合計が WAX を含めて 8 個を超えれば `FND_E_LIMIT` で、起動しない。WAL の中身の検証と minor の確認はカーネルが行う。
5. `proc_spawn` を `priority = APP`、`caps = 0`、MMIO の付与なし、`name` = パスの最後の成分から `.wax` を除いた先頭 15 bytes、`libs` = 手順 4 の一覧（なければ 0）で呼ぶ。
6. 成否にかかわらず、イメージと WAL の領域と、手順 2 のセッションのハンドルを解放する（子には dup されている）。

- 起動ブロックが 4096 bytes を超える場合は `FND_E_LIMIT` で、起動しません。
- `fnd_proc_wait` は `wait(proc, FND_FOREVER, code)` を呼び、PROCESS ハンドルを閉じます。

### 11.7 名前照合

```c
fnd_status fnd_name_fold(const char *name, char *out, uint32_t cap, uint32_t *len);
int        fnd_name_equal(const char *a, const char *b);        /* 1 = 同名 */
int        fnd_name_match(const char *pattern, const char *name); /* 1 = 一致 */
```

- 照合は FS2 §6 と同じ（Unicode 16.0.0 の C と F による full case folding、正規化なし）です。libfnd は、fs と同じ版の変換表を持たなければなりません。
- `fnd_name_match` のパターンは `*`（0 文字以上）と `?`（1 scalar value）だけを特別に扱い、folding した後の文字列どうしで照合します。シェルのワイルドカード（[シェル仕様 §5.2](spec_Foundation_shell.md)）はこの関数を使います。
- 不正な UTF-8 には、`fnd_name_fold` は `FND_E_BAD_PATH`、他の 2 つは 0 を返します。

### 11.8 メモリ

```c
void *fnd_mem_alloc(uint32_t size);   /* 8-byte 境界。失敗は NULL */
void  fnd_mem_free(void *p);
```

ヒープは `mem_grow` で伸ばします。伸ばしたヒープをカーネルへ返す手段は v1 にはありません。

### 11.9 エラーの文字列

```c
const char *fnd_strerror(fnd_status code);
```

ASCII の英語の短い文を返します。カーネルのコードの文は [シェル仕様 §11.1](spec_Foundation_shell.md) の表のとおりです。API のコードは次のとおりです。表にないコードは `error` です。

| コード | 文 | コード | 文 |
|---|---|---|---|
| `FND_E_NOT_DIR` | `not a directory` | `FND_E_NO_SPACE` | `no space` |
| `FND_E_IS_DIR` | `is a directory` | `FND_E_CROSS_DEVICE` | `cross-device move` |
| `FND_E_NOT_EMPTY` | `directory not empty` | `FND_E_INTERRUPTED` | `interrupted` |
| `FND_E_BAD_PATH` | `bad path` | `FND_E_NEEDS_FSCK` | `needs fsck` |
| `FND_E_NAME_TOO_LONG` | `name too long` | `FND_E_STALE` | `stale session` |

### 11.10 libtcon（WAL `tcon` 1.0、`/lib/tcon.1.wal`）

curses 風の差分描画の画面ライブラリです。`<foundation/libtcon.h>` と [edit／tcon 仕様 §6](spec_Foundation_edit.md) を参照してください。

## 12. 起動時のハンドルの受け渡し

init は、各サービスの起動後にシェルなどのアプリを起動するとき、次の役割を渡します。

| 役割 | 値 |
|---|---|
| `STDIN`、`STDOUT`、`STDERR`、`CONSOLE` | console の 1 つのストリーム（同じオブジェクト） |
| `FS` | init の fs セッションから `FS_SESSION_NEW` で作ったセッション |

アプリから見れば、リダイレクトされていない STDIN と CONSOLE は同じオブジェクトです。`fnd_stat` の `type` が 4（CONSOLE）かどうかで、STDIN がコンソールかを判定できます。

**`/etc/autorun.fsh`。** ディスクに `/etc/autorun.fsh` があれば、init は最初の対話シェルの前に 1 回だけ、`/bin/shell.wax /etc/autorun.fsh`（シェルのスクリプトモード、[シェル仕様](spec_Foundation_shell.md) §8）を上の役割で起動して終了を待ちます。fsh の仕様が定まるまでの暫定として、中身は 1 行 1 コマンドの列で、各行を対話入力と同じ規則（§3〜§7）で実行します（途中で失敗しても次の行へ進みます。空行は無視します）。起動に失敗したら理由をコンソールに出し、どちらの場合もシェルへ進みます。ファイルが無ければ何もしません。旧 `/etc/autorun`（1 行目のプログラムだけを起動）は廃止しました。`cge_editor` の「ビルドして実行」が使います。

## 13. 適合確認（実装時に追加するテスト）

以下は将来の実装に対する要求で、実行済みのテストではありません。

- **ストリーム**：ファイル、コンソール、`/dev/null` に同じ `ST_READ`／`ST_WRITE` が使える。4096 bytes を超える `fnd_read`／`fnd_write` が分割される。権限のない操作が `FND_E_ACCESS` になる。
- **ケーパビリティ**：読み取りで開いたストリームを子へ渡すと、子でも書き込みは `FND_E_ACCESS`。dup したハンドルで位置が共有される。最後のハンドルを閉じる（またはプロセスが終わる）と fs がファイルを解放し、BUSY が解ける。
- **セッション**：`FS_SESSION_NEW` のセッションの cwd を変えても、元のセッションの cwd は変わらない。相対パスが cwd から解決され、`/missing/../x` が `FND_E_NOT_FOUND` になる。
- **パス**：0 bytes、NUL 入り、4096 bytes を超える絶対化後のパス、合計が 4096 bytes を超える rename が、それぞれ §6.2〜§6.3 のエラーになる。
- **列挙**：エントリが応答の容量で分かれても、重複も欠落もない。ルートで予約名が 1 回だけ現れる。
- **コンソール**：`LINE` での行の分割返却、Ctrl+D の EOF、`RAW` でエコーされないこと、`CON_READ_KEY` の矢印キー。`CON_BREAK_WAIT` の待ちがあるときの Ctrl+C で保留中の読み取りが `FND_E_INTERRUPTED` になり、待ちがなければ通常のキーになる。2 件目の `CON_BREAK_WAIT` が `FND_E_BUSY` になる。
- **プロセス**：X 権限のないファイルの `fnd_proc_exec` が `FND_E_ACCESS` になる。起動ブロックの役割表が §11.6 のとおりになる。起動を繰り返しても、親のヒープ、ハンドル、fs のセッションが漏れない。
- **名前照合**：`fnd_name_equal("Straße", "STRASSE")` が 1、`é` と `e` + U+0301 が 0。`fnd_name_match("*.TXT", "readme.txt")` が 1。

## 14. 未決事項

| 論点 | 現在の案 |
|---|---|
| ファイルのハンドル | **決定（2026-10-22）**：開いたファイル 1 つ = 1 CHANNEL（§4） |
| コンソールの入力 | **決定（2026-10-22）**：`LINE` と `RAW` の 2 モード（§8.2） |
| UID の認証 | v1 は全セッション UID 0。カーネル ABI に資格情報を加えてから、`FS_SESSION_NEW` で UID を下げる操作などを定める |
| `DEV_OPEN` の呼び出し元の確認 | v1 では確認できない（§9）。カーネル ABI でサービスにケーパビリティ付きの CHANNEL を渡す方法を決めてから閉じる |
| 時刻の取得 | FS2 §7 の「一貫した時計のスナップショット」が未定義。libfnd の `fnd_time_now` はそれを待つ |
| 大きいイメージの起動 | `FND_EXEC_IMAGE_MAX` は 3 MiB。親がイメージ全体と依存 WAL をヒープに保持する必要があり、カーネル staging の合計上限も 3 MiB |
| WAL の一覧 | **決定（2026-10-22）**：`/lib/<image_id>.<abi_major>.wal` に置き、`fnd_proc_exec` が依存をたどって読み、`proc_spawn` の `libs` で渡す（§11.6、[Foundation §9.2・§9.5](spec_Foundation.md)） |
| sol のライブラリ | `sol/foundation/libfnd.sol` と `tools/solc/build_foundation.py` でC操作を利用可能。`examples/foundation-sol` は実FS2で5001 bytesのwrite/read/close、65件の列挙、rewind、ENDと資源解放、子の起動/待機を検証する |
| 64-bit 整数 | `tools/llvm-src32` での `int64_t` の対応を実装時に確認する。使えなければ、libfnd の 64-bit 引数を上位・下位の組に置き換える |
