# IP over CNET のホスト側ゲートウェイ（Issue 253）

`tools/cnet-gateway/cnet_gateway.py`（ノード `.FF05`、契約は `doc/spec_NET_IP.md` §6）。利用者空間の NAT で、ゲストの TCP はゲートウェイで終端し、ホストの普通のソケットにつなぎ直す。

- **状態は `Gateway.run` の 1 スレッドだけが触る。** 受信フレーム、名前解決、ping の結果はキューで渡す。別スレッドから `tcp`／`udp`／`policy` を触らない。
- 送信ウィンドウは最大 16 MSS。CNET カードの受信キューが小さいので、65535 byte まで一度に送らない。
- TCP の再送は go-back-N。巻き戻し（`rewind`）の後にも、巻き戻す前に送った分への ACK が届くので、ACK の範囲は `nxt` ではなく送信バッファの長さで確かめる。
- 許可の照合はパケットの IP アドレスで行う。名前の許可は、DNS の中継が許可した名前だけを引き、結果のアドレスを覚えることで働く。ループバックは `--allow-any` でも拒否する（ホストだけに開いたサービスを守る）。だからテストは `host_address` を差し替えて 127.0.0.1 へ向ける。
- BusyBox の `udhcpc` は packet socket で宛先を 6 byte の `FF` にするため、CNET の宛先が `FFFF.FFFF` になる。ノードは NET が 0 か自分のものしか受けないので、カーネルの `cnet_header_create` がブロードキャストの NET を 0 にする。
- `udhcpc` はスクリプトがないとアドレスを設定しない。`rootfs/etc/udhcpc.script` を `/usr/share/udhcpc/default.script` に入れた。
- 性能（testbench、pipeline、ゲートウェイからゲストへ）: カード 77 KiB/s、SLINK 41 KiB/s。

検証: 単体テスト 11 件、`test_net.py` 5 件（pipeline のみ）、手動で example.com へ DHCP・DNS・ping・HTTP（カード、Windows ホスト）。Linux ホストでの実行、SLINK から実際の外部サイトへの接続、Tang 実機は未確認。
