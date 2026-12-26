/*
 * http_stream.h — 別スレッドで HTTP(S) を Range 付きで読み、リングバッファに溜める
 *
 *   UI/メイン  : hs_state / hs_buffered / hs_tell ... (ノンブロッキング・軽量)
 *   デコード側 : hs_read / hs_peek / hs_seek          (ノンブロッキング)
 *   通信スレッド: curl(multi) → on_body → rb_write_gen   (この中だけがネットワークに触る)
 *
 * 使い方の前提:
 *   - socInit() と curl_global_init() が済んでから hs_open() すること(main.c は済ませている)。
 *   - hs_open() は接続を待たずに戻る。接続中・エラーは hs_state() で見る。
 *   - 全関数はスレッドをまたいで呼んでよい。ただし hs_read/hs_peek/hs_seek を呼ぶのは
 *     「消費者」1スレッドだけにすること(リングバッファは生産者1/消費者1)。
 */
#ifndef VIDEO_HTTP_STREAM_H
#define VIDEO_HTTP_STREAM_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct HttpStream HttpStream;

typedef enum {
    HS_IDLE = 0,
    HS_CONNECTING,   /* 接続〜最初のデータ到着まで */
    HS_STREAMING,    /* 受信中(リングが満杯で一時停止中も含む) */
    HS_RETRYING,     /* 切断後の再接続待ち/接続中 */
    HS_EOF,          /* 末尾まで受信済み(バッファに残りがある場合あり) */
    HS_ERROR         /* 致命的エラー。hs_error() / hs_error_text() 参照 */
} HsState;

typedef enum {
    HS_OK = 0,
    HS_ERR_CURL,       /* リトライ上限まで失敗 */
    HS_ERR_NO_RANGE,   /* サーバーが Range 非対応なのにシークが必要になった */
    HS_ERR_ALLOC,
    HS_ERR_THREAD
} HsError;

typedef struct {
    size_t      ring_bytes;     /* 2の冪, 128KB以上。旧3DS: 1MB前後 / New3DS: 2〜4MB 目安 */
    int         core;           /* -1: 自動(旧3DS=syscore(1), New3DS=core 2)。0以上: 明示指定 */
    int         cpu_limit_pct;  /* 旧3DSで syscore に許可するCPU割合(%)。既定30。上げるとHOME等が重くなる */
    bool        verify_tls;     /* false: main.c の fetch() と同じ(証明書検証なし) */
    int         max_retries;    /* 進捗ゼロのまま連続で失敗できる回数。既定5 */
    const char *user_agent;     /* NULL で既定 */
} HsConfig;

void        hs_config_default(HsConfig *cfg);

/* 接続は通信スレッドが行う。NULLが返るのはメモリ/スレッド作成失敗時のみ。 */
HttpStream *hs_open(const char *url, const HsConfig *cfg /* NULL可 */);
/* 停止してスレッドを join し、全て解放する。DNS解決中などは最大で数秒待つことがある。 */
void        hs_close(HttpStream *s);

/* ---- 状態(どのスレッドから呼んでもよい) ---- */
HsState     hs_state(HttpStream *s);
HsError     hs_error(HttpStream *s);
void        hs_error_text(HttpStream *s, char *out, size_t n);
long        hs_http_code(HttpStream *s);
bool        hs_total_size(HttpStream *s, u64 *out);   /* サイズ判明済みなら true */
bool        hs_range_ok(HttpStream *s);               /* 最初の応答が 206 だったか */
u64         hs_total_rx(HttpStream *s);               /* これまでの受信バイト総数(速度表示用) */
size_t      hs_ring_capacity(HttpStream *s);

/* ---- 消費者 ---- */
size_t      hs_buffered(HttpStream *s);               /* 今すぐ読めるバイト数 */
u64         hs_tell(HttpStream *s);                   /* 次に読むファイルオフセット */
size_t      hs_read(HttpStream *s, void *dst, size_t n);  /* 読めた分だけ返す(ブロックしない) */
size_t      hs_peek(HttpStream *s, void *dst, size_t n);
size_t      hs_skip(HttpStream *s, size_t n);
bool        hs_at_eof(HttpStream *s);                 /* 末尾まで受信 かつ バッファ空 */

/* 「n バイト揃うまで待つ」版。デコード/パーサ用スレッドからだけ使うこと(UIスレッドでは使わない)。
 * timeout_ms は「進捗が無い時間」の上限。cancel が非0になったら即 CANCEL で戻る。 */
typedef enum { HS_READ_OK = 0, HS_READ_CANCEL, HS_READ_TIMEOUT, HS_READ_ERROR, HS_READ_EOF } HsReadResult;
HsReadResult hs_read_full(HttpStream *s, void *dst, size_t n, int timeout_ms, const volatile u32 *cancel);

/* バッファ内の前方シークなら即座に完了。巻き戻し/範囲外ならリングを捨てて Range で取り直す。
 * 戻り値は受け付けたかどうか。データの到着は hs_buffered() で見る。 */
bool        hs_seek(HttpStream *s, u64 off);

#endif
