/*
 * demux_mp4.h — MP4(H.264/avc1) のサンプル表だけを読む最小デマックス
 *
 *  - moov を読み、映像トラックの「各サンプルの ファイル内オフセット/サイズ/時刻/キーフレーム」を
 *    メモリ上の表にする。mdat 本体は読まない(再生時に HttpStream から Range で取る)。
 *  - moov が mdat の後ろにあっても動く(skip して末尾へ Range ジャンプ)が、
 *    ffmpeg -movflags +faststart で先頭に置いたほうが接続が1回少ない。
 *  - 外部入力なので全フィールドを境界チェックしている。不正なら false とエラー文字列。
 *  - 対応: avc1 + avcC / チャンクは stco/co64(4GB未満) / stss / stts / stsz / stsc
 *  - 非対応: Bフレーム(ctts が一定でない) / avc3 / フラグメントMP4 / AAC以外の音声(無音になる)
 */
#ifndef VIDEO_DEMUX_MP4_H
#define VIDEO_DEMUX_MP4_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include "http_stream.h"

#define MP4_MAX_PS       8              /* SPS+PPS の最大個数 */
#define MP4_MAX_SAMPLES  300000u        /* 30fpsで約2.7時間。表は1サンプル12バイト */
#define MP4_MAX_MOOV     (6u << 20)

typedef struct {
    u32  width, height;
    u32  timescale;
    u32  duration_ms;
    u32  nsamples;
    u32  max_sample;       /* 最大サンプルサイズ */
    u8   nal_len;          /* サンプル内の NAL 長フィールドのバイト数 (1/2/4) */
    bool has_bframes;      /* 表示順 != 復号順 の可能性(ctts が一定でない) */
    u32 *off, *size, *dts; /* dts は timescale 単位 */
    u8  *sync;             /* ビット配列(1=キーフレーム) */
    int  ps_count;
    u8  *ps[MP4_MAX_PS];   /* SPS/PPS の NAL 本体(開始コードなし) */
    u16  ps_len[MP4_MAX_PS];
    /* AAC音声(無ければ a_n=0) */
    u32  a_n, a_timescale, a_max;
    u32 *a_off, *a_size, *a_dts;
    u8   asc[64];          /* AudioSpecificConfig */
    u8   asc_len;
} Mp4;

/* moov ボックスの「中身」を解析する(単体テスト/ファジング用に公開) */
bool mp4_parse_moov(Mp4 *m, const u8 *moov_body, size_t len, char *err, size_t errn);

/* HttpStream の先頭から ftyp/moov を探して解析する(デコードスレッド用・ブロックする) */
bool mp4_open(Mp4 *m, HttpStream *hs, const volatile u32 *cancel, char *err, size_t errn);
void mp4_free(Mp4 *m);

static inline bool mp4_is_sync(const Mp4 *m, u32 i) { return (m->sync[i >> 3] >> (i & 7)) & 1; }
u32  mp4_ms(const Mp4 *m, u32 i);                 /* サンプル i の時刻[ms] */
u32  mp4_sample_at_ms(const Mp4 *m, u32 ms);      /* 時刻 ms 以前で最後のサンプル */
u32  mp4_prev_sync(const Mp4 *m, u32 i);          /* i 以前で最も近いキーフレーム(i自身を含む) */

#endif
