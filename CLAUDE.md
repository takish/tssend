# CLAUDE.md

## プロジェクト概要

`tssend` は C で書かれた UDP トラフィックジェネレータ / パケットロス測定ツール。
クライアントモードで UDP パケットを送信し、サーバーモードでパケットロス率・ジッターを計測する。

## ビルドコマンド

```bash
make          # ビルド（gcc -O2 -g -Wall、-lncurses リンク）
make clean    # 生成物を削除
make install  # /usr/local/bin/ へコピー
make tar      # 日付付きtarball生成
```

ビルドには ncurses 開発ヘッダが必要（macOS / 主要 Linux ディストリは標準同梱。Debian 系は `libncurses-dev`）。
ランタイムの実行には root 権限が必要な場合がある（raw ソケット使用時）。

## ファイル構成

| ファイル | 役割 |
|---------|------|
| `tssend.c` | main・client・server ロジック、統計レポート |
| `raw_send.c` | raw IP/UDP ソケット初期化・ヘッダ生成 |
| `raw_send.h` | `tx_iphdr` / `tx_udphdr` の OS 非依存定義 |
| `rtc.h` | Linux RTC 高精度タイマー（`#define RTC` 時のみ有効） |
| `Makefile` | ビルド定義 |

## アーキテクチャ

- `main()` でオプション解析後、`client()` または `server()` に分岐
- `permute_args()` を `getopt()` の前に呼び出して argv を「オプション群 → 操作対象」へ並び替え（macOS(BSD) は最初の非オプションでパースを打ち切るため）
- 統計表示は 1 秒ごとの `SIGALRM` を契機に行うが、**ハンドラ (`display_log`) はフラグ `g_tick` を立てるだけ**。実際のスナップショット・描画・カウンタリセットは通常コンテキストの `collect_and_render()` が担い、client/server の各ループ先頭で `g_tick` を見て呼ぶ。ncurses 描画関数は async-signal-safe でないため、この分離が必須
- 表示は 2 バックエンド: テキスト（既定）と **ncurses ダッシュボード（`-G`、現状クライアント専用）**。`collect_and_render()` 内で `g_tui` により分岐
- ncurses 層は `tui_init()` / `tui_teardown()` / `render_tui_client()`。レート履歴はリングバッファ `rate_hist[HIST_LEN]` に毎ティック push し、スパークラインで描画。キー操作は非ブロッキング `getch()`（`q`=終了, `r`=カウンタ＆履歴リセット, `KEY_RESIZE`=再描画）
- クライアントモードの送信カウンタは `pkt_count`（試行数）と `send_drop`（ENOBUFS でスキップした数）の 2 本立て。表示レートは `pkt_count - send_drop`（実送信数）で算出
- raw ソケット (`-r` オプション) は `raw_send.c` の `raw_udpip_init()` / `fill_udpip_hdr()` を使用
- `rtc.h` の RTC タイマーは Linux 専用・デフォルト無効（`tssend.c` の `#define RTC` をコメントアウト）

## シグナル

| シグナル | ハンドラ | 動作 |
|--------|---------|------|
| `SIGALRM` | `display_log` | フラグ `g_tick` を立てるだけ。描画はループ側の `collect_and_render()` |
| `SIGINT` | `intr_handler` | 終了フラグ `g_quit` を立てる。ループが検知して `endwin()`（TUI時）後に正常終了 |
| `SIGUSR1` | `reset_handler` | 累積カウンタ (`cumulate_lost`, `cumulate_cnt`, `jitter`) をリセット。測定は継続 |
| `SIGHUP` | `update_handler` | 何もしない（将来拡張用） |

## プラットフォーム注意点

- `raw_send.h` は `struct iphdr` が存在しない macOS に対応するため、`tx_iphdr` / `tx_udphdr` を自前定義
- `rtc.h` は `#if defined(__linux__)` ガードで macOS ビルドに影響しない
- RTC タイマー有効時は root 権限が必要（`geteuid() != 0` チェックあり）

## よくある落とし穴

- `-r` (raw ソケット) は root 権限が必要。非 root で実行すると `socket()` が失敗する
- `-b` (帯域幅) と `-n` (パケット数) と `-l` (ペイロード長) を同時指定した場合の優先順位: `p_len` が DEFAULT_PL 以外なら `pkt_num = band/p_len`、`pkt_num` が DEFAULT_PKT_NUM 以外なら `p_len = band/pkt_num`、それ以外は `pkt_num = band/DEFAULT_PL`
- デフォルトポートは 9000（クライアント送信・サーバー受信ともに）
- クライアント出力の **Sent** は `sendto()` 成功数（ENOBUFS スキップ分を除く）。ドライバ/リンク層でのロスは見えないため、ワイヤ上の真値は `netstat -ib` で要確認
- macOS では ENOBUFS（送信キュー溢れ）が発生しやすい。high-rate テスト時に **Dropped** が増えた場合はレートを下げるか送信ソケットのバッファ (`SO_SNDBUF`) を拡大する
- `-G` (ncurses ダッシュボード) は現状クライアント専用。`-s -G` はテキスト表示にフォールバックする（server の TUI 化＝`poll()` 化は今後の拡張）。TUI は実 TTY が必要（パイプ/リダイレクト不可）
- TUI モードでは printf 系のログ（`show_client_init` 等）を抑止している。ncurses 画面を直接の標準出力で汚さないため
