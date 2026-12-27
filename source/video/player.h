/*
 * player.h — 動画プレイヤー(通信スレッド + デコードスレッド + UIスレッドの接着)
 *
 *   UIスレッド      : player_tick() を毎フレーム呼ぶ。ブロックしない。表示すべきフレームを返す。
 *   デコードスレッド: MP4解析 → サンプル読み出し → AVCC→Annex-B → vdec → FramePool
 *   通信スレッド    : http_stream.c (HttpStream)
 *
 * クロックは本体時計(osGetTime)。音声は未実装なので A/V 同期はまだ無い。
 * バッファ不足(ready キューが空)になると自動で BUFFERING に入り、時計を止めて溜まるまで待つ。
 */
#ifndef VIDEO_PLAYER_H
#define VIDEO_PLAYER_H

#include "frame_pool.h"
#include "http_stream.h"
#include "vdec.h"
#include "audio.h"

typedef enum {
    PL_OPENING = 0,   /* 接続〜moov 解析〜デコーダ初期化 */
    PL_BUFFERING,
    PL_PLAYING,
    PL_PAUSED,
    PL_ENDED,
    PL_ERROR
} PlState;

typedef struct {
    HsConfig       stream;         /* リングバッファ容量など */
    const VDecOps *vdec;           /* 必須: &vdec_mvd_ops など */
    int            frame_slots;    /* フレームプールの枚数(3〜16)。既定4 */
    int            preroll_frames; /* 再生開始前に溜める枚数。既定2 */
    int            decode_core;    /* デコードスレッドのコア。-1=既定 */
    const AudioOps *audio;    /* NULL なら無音 */
} PlayerConfig;

typedef struct Player Player;

void    player_config_default(PlayerConfig *cfg, const VDecOps *vdec);
Player *player_open(const char *url, const PlayerConfig *cfg);   /* すぐ戻る */
void    player_close(Player *p);

PlState player_state(Player *p);
bool    player_paused(Player *p);
void    player_set_paused(Player *p, bool paused);
void    player_seek_ms(Player *p, u32 ms);                       /* すぐ戻る */
u32     player_position_ms(Player *p);                           /* 直近の player_tick 時点の位置 */
u32     player_duration_ms(Player *p);                           /* OPENING 中は 0 */
bool    player_video_size(Player *p, u32 *w, u32 *h);            /* 判明後 true */
int     player_buffer_percent(Player *p);                        /* 受信バッファの充填率 */
void    player_error_text(Player *p, char *out, size_t n);
void player_audio_text(Player *p, char *out, size_t n); /* 音声の状態 */
HttpStream *player_stream(Player *p);                            /* 診断表示用 */

/* UIスレッドから毎フレーム呼ぶ。now_ms は osGetTime() 由来の単調な時刻。
 * 戻り値は「いま表示すべきフレーム」(まだ無ければ NULL)。*changed が true なら前回と別のフレーム。
 * 戻り値のポインタは次の player_tick までの間だけ有効(その間デコーダは触らない)。 */
const VFrame *player_tick(Player *p, u32 now_ms, bool *changed);

#endif
