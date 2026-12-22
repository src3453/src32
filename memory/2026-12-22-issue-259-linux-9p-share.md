# CPT32 Linux とホストの 9P ファイル共有（Issue 259）

クライアントはカーネルの v9fs（`NET_9P_FD`、`9P_FS`）、サーバーは `tools/cnet-gateway/hostshare.py`。契約は `doc/spec_NET_IP.md` §6.2。ゲートウェイの `--share` で動かし、ゲストでは `hostmount` を使う。

- **サーバーはゲートウェイと `socketpair` でつなぐ。** 待ち受けポートを開くと、ホストの他のプログラムからも届いてしまう。ゲートウェイはループバックへの中継を拒否するので、独立したサーバーを 127.0.0.1 に置いて中継する構成も取れない。
- `tools/fs2/ninep.py` は FS2 イメージ用の 9P2000（.L ではない）。POSIX の操作（ディレクトリをまたぐ rename、mode、Linux の errno）が要るので別に作った。
- **シンボリックリンクをサーバーがたどらないことが、共有の外へ出さないための要。** 要求のたびに途中の要素を `lstat` で確かめる。Windows のジャンクションは `S_ISLNK` にならないので、reparse tag の name surrogate bit で判定する。
- errno は番号ではなく名前で Linux の値へ直す（Windows の `ENOTEMPTY` は 41、Linux は 39）。
- Windows の落とし穴:
  - `os.open` は `FILE_SHARE_DELETE` を付けないので、開いているファイルを削除できない。`CreateFileW` で開く。
  - それでも `os.replace` は、開いているファイルへの置き換えに失敗する。`FileRenameInfoEx` の POSIX semantics を使う。
  - 中のファイルが開いているディレクトリの rename は、この方法でも失敗する（制限として残した）。
  - パスに `\\?\` を付けると、`nul` や末尾の `.` も文字どおりの名前になる。`:` と `\` は残るので、WSL と同じ U+F0xx へ置き換える。
- ディスクのカーネルは `cpt32-linux-tools/boot/update-disk.sh` で差し替えられる。`e2fsck IMAGE?offset=N` はジャーナルの再生で失敗し（Bad magic number）、ファイルシステムを中途半端に残すので、パーティションを取り出してから処理する。
- 性能（testbench）: 読み取りはカード 73〜92 KiB/s、SLINK 22〜41 KiB/s（pipeline）、全部入りディスクの cached-relaxed で 130 KiB/s。

未確認: Tang 実機、JIT、`cpt32` の GUI。Linux ホストではサーバーの単体テストだけを実行した。

検証:

```
python -m unittest discover -s tools/cnet-gateway                      # Windows と Linux
SRC32_LINUX_NET_IMAGE=<Image> python -m unittest discover -s . -p test_net.py -k share   # cpt32-linux-tools
```
