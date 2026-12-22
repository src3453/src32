# CNET IP ゲートウェイ

CPT32 Linux の `cnet0`（[IP over CNET](../../doc/spec_NET_IP.md)）から外部の IPv4 ネットワークへ出るためのホストプログラムです。CNET の 1 ノード（既定 `.FF05`）として参加し、ゲストの TCP・UDP をホストの普通のソケットで中継します。DHCP サーバーと DNS の中継も兼ね、ホストのディレクトリを 9P で共有できます。管理者権限も仮想ネットワークアダプタも要りません（Python の標準ライブラリだけで動きます）。

## 使い方

CNET カードを使う場合は、エミュレータの `config.yaml` の `udp.peers` にゲートウェイのポートを入れます（書き方は [TCP ブリッジ](../cnet-bridge/README.md) と同じ）。SLINK を使う場合は `slinkd` に `--bind 127.0.0.1:32032 --peer 127.0.0.1:32041 --net 1` を付けます。

接続してよい宛先を `--allow` で指定して起動します。

```powershell
python tools/cnet-gateway/cnet_gateway.py --bind 127.0.0.1:32041 --peer 127.0.0.1:32032 --net 1 --allow example.com --allow "*.example.org:80"
```

ゲストで:

```sh
udhcpc -i cnet0
wget -O - http://example.com/
```

| オプション | 意味 |
|---|---|
| `--bind`、`--peer`、`--multicast`、`--segment-id`、`--net`、`--node` | セグメントへの参加（[TCP ブリッジ](../cnet-bridge/README.md) と同じ。`--node` の既定は `FF05`） |
| `--address IP/BITS` | ゲートウェイの IP アドレスとゲストのネットワーク（既定 `10.77.0.1/24`） |
| `--allow PATTERN` | 許す宛先。ホスト名（`*` 可）、IPv4 アドレス、`NETWORK/BITS`。それぞれ `:PORT` を付けられる（複数可） |
| `--allow-any` | すべての宛先を許す |
| `--share [NAME=]PATH[:ro]` | ホストのディレクトリを共有する（下記、複数可） |
| `--max-flows N` | TCP、UDP それぞれの同時接続数（既定 128） |

## ファイルの共有（9P）

`--share` で指定したディレクトリを、ゲストからマウントして読み書きできます。`NAME` を省くとディレクトリの名前になり、末尾の `:ro` で読み取り専用になります。共有だけなら `--allow` は要りません。

```powershell
python tools/cnet-gateway/cnet_gateway.py --bind 127.0.0.1:32040 --peer 127.0.0.1:32032 --net 1 --share work=C:\Users\me\cpt32
```

ゲストで（`hostmount` は、必要なら `cnet0` を DHCP で設定してからマウントします）:

```sh
hostmount work             # /mnt/work にマウント
mount -t 9p -o trans=tcp,version=9p2000.L,aname=work 10.77.0.1 /mnt/work   # 同じことを手で行う場合
umount /mnt/work
```

- **認証はありません。** セグメントの参加者は誰でも、共有したディレクトリを読み書き・削除できます。必要なディレクトリだけを共有し、マルチキャストで LAN に開いたセグメントでは使わないか `:ro` を付けます。
- 共有の外へは出られません。シンボリックリンクはゲストにはリンクとして見え、ゲストからは作れません。
- ゲートウェイを止めるとマウントは使えなくなります。起動し直した後、`umount` してマウントし直します。
- 所有者は常に root です。Windows では実行権が常に付き、使えない文字を含む名前は別の文字に置き換えて保存します。詳しくは [spec_NET_IP §6.2](../../doc/spec_NET_IP.md)。
- Windows では、中のファイルが開かれているディレクトリの名前は変えられません。
- 速度は CNET と同じで、数十〜100 KiB/s 程度です。大きなものはディスクイメージで渡します。

## 注意

- **何も許可しなければ、どこにも接続しません。** `--allow-any` では、ホストから見える LAN 内の機器（ルーターの管理画面など）にもゲストが届きます。セグメントの参加者は誰でもゲートウェイを使えます。
- ホスト名の許可は、ゲートウェイの DNS で引いた結果のアドレスに対して働きます。同じアドレスを共有する別のサイト（CDN など）は区別できません。ゲストが別の DNS サーバーを使うと、名前の許可は働きません。
- ホスト自身のループバック（`127.0.0.0/8`）へは、どの指定でも接続しません。
- 外からゲストへの接続（ポート転送）、IPv6、TCP・UDP・ping 以外のプロトコルはありません。
- ping はホストの `ping` コマンドで代行します。応答時間はその実行時間を含み、内容や大きさは相手に届きません。

## テスト

```powershell
python -m unittest discover -s tools/cnet-gateway -v
```

Linux ゲストとの通しは別リポジトリ `cpt32-linux-tools` の `test_net.py` です。
