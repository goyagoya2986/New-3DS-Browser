# video/ — New 3DS 向け動画ストリーミング再生 (MVD / H.264)

HTTP(S) の MP4 を、別スレッドで Range 受信しながら New 3DS のハードウェアデコーダ(MVD)で再生する。
`Makefile` の `SRC := $(wildcard source/*.c source/video/*.c)` で自動的にビルドされる。

## 構成

| ファイル | 役割 | 検証 |
|---|---|---|
| `ringbuf` | 生産者1/消費者1のリングバッファ(ファイルオフセットと世代番号つき) | ホストPCで検証済み |
| `http_stream` | 別スレッドで HTTP(S)+Range → リング。一時停止/再接続/シーク | ホストPCで検証済み |
| `demux_mp4` | moov を読み、サンプル表(offset/size/時刻/キーフレーム)を作る | ffprobe と全サンプル照合 + ファジング |
| `vdec.h` | デコーダ抽象(NAL1個を入れて、フレームが出来たら RGB565 を取り出す) | — |
| `vdec_mvd` | New 3DS のハードウェア H.264 | **コンパイルのみ。実機未確認** |
| `frame_pool` | 起動時に `linearMemAlign` で確保したフレームを使い回す(free/ready の2キュー) | ホストPCで検証済み |
| `player` | デコードスレッド + クロック + シーク + バッファリング | ホストPCで検証済み(ダミーデコーダ) |
| `video_gfx` | RGB565 フレーム → citro2d テクスチャ(main.c の画像と同じタイル規約) | **コンパイルのみ。実機未確認** |

## スレッド構成

```
 [通信スレッド]            [デコードスレッド]                 [UIスレッド]
  curl(multi)               mp4 → AVCC→Annex-B → vdec          下画面: シークバー/一覧
   │ on_body                  │   ▲                            上画面: player_tick() が返すフレーム
   ▼                          ▼   │ free                       を vtex_upload → vtex_draw
 ┌──────────┐ hs_read     FramePool(linear, 4枚)──ready────▶  (どれもブロックしない)
 │ RingBuf  │ ──────────▶
 └──────────┘
```

- 通信は `http_stream` だけが行う。リングが満杯なら受信を止め、サーバーに切られたら続きから Range で再接続する。
- UI スレッドが待たされるのは各ロックの取得時のみ(一瞬)。`player_tick()` はブロックしない。
- シーク: 目標時刻の直前のキーフレームから復号し、目標より前のフレームは **描画せず捨てる**(MVD への
  RenderVideoFrame を省略)。古いフレームが一瞬映らないよう、デコード側の flush 完了(世代の ack)まで
  UI は新フレームを取り込まない。
- 再生が追いつかなくなると自動で BUFFERING になり、時計を止める(フレームは落とさない)。

## 動画の作り方(必須の制約)

```
ffmpeg -i input.mp4 \
  -vf "scale=400:240:force_original_aspect_ratio=decrease,pad=400:240:(ow-iw)/2:(oh-ih)/2" \
  -c:v libx264 -profile:v baseline -level 3.0 -bf 0 -refs 1 -g 30 -pix_fmt yuv420p \
  -an -movflags +faststart out.mp4
```

- **Bフレーム禁止**(`-bf 0`)。表示順が崩れるため、含む動画は ERROR で止める。
- 幅・高さは 16 の倍数(400x240 など)。`-movflags +faststart`(moov を先頭に)。
- 音声は未実装。入っていても読み飛ばして再生できる(テスト済み)が、音は出ない。
- 4GB を超えるファイルは非対応。

## 使い方(最小)

```c
#include "video/player.h"
#include "video/video_gfx.h"

static Player *pl; static VideoTex vt;

void video_start(const char *url) {
    if (linearSpaceFree() < (13u << 20)) { /* 「メモリ不足」表示 */ return; }   /* 下記「メモリ」参照 */
    PlayerConfig c; player_config_default(&c, &vdec_mvd_ops);
    c.stream.ring_bytes = 2u << 20;
    pl = player_open(url, &c);                       /* すぐ戻る */
}

/* 毎フレーム (C3D_FrameBegin より前) */
u32 w, h; bool changed;
const VFrame *f = player_tick(pl, (u32)osGetTime(), &changed);
if (!vt.ok && player_video_size(pl, &w, &h)) vtex_init(&vt, w, h);
if (f && changed) vtex_upload(&vt, f);
/* 上画面の描画中に */      vtex_draw(&vt, 0, 0, 400, 240);
/* 状態表示 */              PlState st = player_state(pl);   /* OPENING/BUFFERING/PLAYING/PAUSED/ENDED/ERROR */
                            player_position_ms(pl) / player_duration_ms(pl) / player_buffer_percent(pl)
/* 操作 */                  player_set_paused(pl, true);  player_seek_ms(pl, ms);
/* 終了 */                  player_close(pl); vtex_free(&vt);
```
エラー時は `player_error_text()` に原因が入る(MVD の戻りコードなど)。

## メモリ(計算値。実機での実測はまだ)

| 項目 | 場所 | サイズ |
|---|---|---|
| MVD ワークバッファ | linear | 約 9.4MB (`mvdstdInit` が確保) |
| フレーム 400x240 RGB565 x4枚 | linear | 約 0.75MB |
| NAL 入力バッファ | linear | 最大サンプルサイズ + 16 |
| 表示テクスチャ 512x256 RGB565 | linear | 256KB |
| リングバッファ | 通常ヒープ | 2MB 推奨 |

`main.c` は `__ctru_heap_size = 48MB` 固定で、アプリ領域の残りが linear になる。ブラウザの画像
キャッシュ(New 3DS は 4MB)と合わせて **約 15MB の linear が必要**。アプリ領域が 64MB だと
linear は 16MB を切るので足りない恐れがある。`app.rsf` の `SystemMode` を 80MB にしておくこと。

## app.rsf の変更点

- `ServiceAccessControl` に `mvd:STD` を追加
- `ReleaseKernelMinor` を `"33"` → `"44"`(libctru の mvd サンプルが要求する 2.44 以上)
  ※ `.3dsx` を Luma3DS 等の CFW で動かす場合はサービス制限が緩むので、CIA でなくても動く可能性がある。

## 実機で最初に確認すること(ここは未検証)

1. `mvdstdInit` が成功するか(失敗すると `player_error_text` に 0x… が出る。権限/カーネル版/linear不足)
2. 色が青赤反転していないか → 反転なら `vdec_mvd.c` の `VDEC_MVD_OUTPUT` を `MVD_OUTPUT_BGR565` に
3. 映像が上下逆/ずれていないか(出力は行詰めの RGB565 を想定。`video_gfx.c` は main.c の画像と同じ規約)
4. シーク後の最初のフレームが乱れないか(再投入する SPS/PPS → IDR の順で MVD が復帰する想定)
5. 400x240 が実時間で再生できるか。遅いなら `player_buffer_percent` と BUFFERING の頻度を見る
6. 通信スレッドを core 2 に置いたとき、`threadCreate` が成功するか(失敗時は既定コアに自動フォールバック)
7. ブラウザ本体の `fetch()` と動画の TLS 接続が同時に走っても壊れないか(mbedTLS のスレッド安全性は未確認)

## Old 3DS について

MVD は New 3DS 専用。`vdec_mvd` は Old 3DS では `open` が「New 3DS 専用」エラーを返す。
Old 3DS 向けは `vdec.h` の別実装(軽い形式のソフトデコーダ)を作る。ストリーム層・デマックス・
プレイヤーは形式に依存しないのでそのまま使える(デマックスだけ形式ごとに必要)。

## ホストPCでのテスト

```
./source/video/test/run_tests.sh     # 要: gcc / libcurl開発ヘッダ / python3 / (動画テストは ffmpeg)
```

- リング: 2スレッド 20MB 転送の内容検証
- 受信: Range / 切断復帰 / バックプレッシャ / シーク / Range非対応 / 404 / 再接続中の close
- デマックス: ffprobe の全パケット表と照合(moov先頭・末尾・音声あり・Bフレーム)、moov のファジング 6000回
- プレイヤー: 実際の H.264 MP4 を再生し、デコーダに渡した NAL が ffmpeg の Annex-B と全バイト一致すること、
  シーク(前方/後方/連打/一時停止中/末尾越え)、デコード遅延時の BUFFERING、Bフレーム動画の拒否
- ASan/UBSan/TSan でもクリーン。実機相当のクロスコンパイル(本物の libctru/citro2d/citro3d ヘッダ)も警告なし
