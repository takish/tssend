# tssend

UDP トラフィックジェネレータ / パケットロス測定ツール。
クライアント・サーバー方式でパケットロス率・ジッターをリアルタイム測定する。

## ビルド

```bash
make
```

ビルド要件: gcc

クリーンビルド:

```bash
make clean && make
```

インストール（`/usr/local/bin/` へコピー）:

```bash
make install
```

## 使い方

### サーバー側

```bash
./tssend -s [-P <port>] [-m <multicast_addr>]
```

### クライアント側

```bash
./tssend [options] <dest_addr>
```

## オプション

| オプション | 説明 | デフォルト |
|----------|------|---------|
| `-s` | サーバーモードで起動 | - |
| `-b <Mbps>` | 送信帯域幅 [Mbps] | - |
| `-l <bytes>` | ペイロード長 | 1400 |
| `-p <port>` | 送信ポート | 9000 |
| `-P <port>` | 受信ポート | 9000 |
| `-n <count>` | 1秒あたりのパケット数 | 1024 |
| `-v <Mbps>` | 帯域幅を可変にする（seed 値） | - |
| `-m <addr>` | マルチキャストグループアドレス | - |
| `-t <ttl>` | マルチキャスト TTL | - |
| `-a <addr>` | 追加の送信先アドレス | - |
| `-r <addr>` | 送信元アドレスの偽装（raw ソケット使用） | - |

## 使用例

1 Mbps で送信:

```bash
./tssend -b 1 192.168.1.10
```

ペイロード 500 バイト、2 Mbps で送信:

```bash
./tssend -b 2 -l 500 192.168.1.10
```

マルチキャスト送信:

```bash
# サーバー側でマルチキャストグループに参加
./tssend -s -m 224.0.0.1

# クライアント側
./tssend -m 224.0.0.1 -t 16 224.0.0.1
```

## 出力（サーバーモード）

```
[ time  ]   Fract Lost   Fract Recv    Total Lost   Jitter[ms]  Loss Rate[%]
----------+-------------+------------+--------------+----------+----------
[HH:MM:SS]    N(burst)      N(chg)        N          J.JJJ     P.PP
```

30 秒ごとにインターバルレポートも表示される。

## 出力（クライアントモード）

```
[ time  ]     Sending Rate        Sent      Dropped    Payload
----------+------------------+----------+----------+---------------
[HH:MM:SS]     X.XX (Mbps)        N         N       PPPP (byte)
```

- **Sent**: `sendto()` が成功したパケット数（ENOBUFS でスキップした分を除く）
- **Dropped**: ENOBUFS（送信キュー溢れ）で捨てたパケット数

> ワイヤ上の真値は `netstat -ib` などで IF カウンタを確認すること。

## シグナル

| シグナル | 動作 |
|--------|------|
| `SIGINT` (Ctrl-C) | 即座に終了 |
| `SIGUSR1` | 累積統計カウンタをリセット（測定は継続） |
| `SIGHUP` | 何もしない（将来拡張用） |

## ファイル構成

| ファイル | 説明 |
|---------|------|
| `tssend.c` | メインロジック（クライアント/サーバー、統計表示） |
| `raw_send.c` | raw ソケット経由の IP/UDP パケット送信 |
| `raw_send.h` | raw_send のヘッダ（tx_iphdr / tx_udphdr 定義） |
| `rtc.h` | Linux RTC タイマー（`#define RTC` 有効時のみ使用） |
| `Makefile` | ビルド定義 |

## プラットフォーム

- **macOS**: デフォルト設定でビルド可能。RTC タイマーは無効（`#define RTC` はコメントアウト済み）。
- **Linux**: RTC タイマーを使う場合は `tssend.c` の `#define RTC` を有効化し、root 権限で実行。

raw ソケット（`-r` オプション）は root 権限が必要。
