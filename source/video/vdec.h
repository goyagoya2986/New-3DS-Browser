/*
 * vdec.h — ビデオデコーダ抽象。プレイヤーはこの形だけを知る。
 *   vdec_mvd.c  : New 3DS のハードウェア H.264 (MVD)
 *   (将来)      : Old 3DS 用の軽量ソフトデコーダ など
 *   test/vdec_fake.c : ホストPCでのテスト用(NAL の並びを検証するだけ)
 *
 * 入力は「開始コード 00 00 01 付きの NAL 1個」。MP4 の AVCC(長さ前置)→Annex-B 変換は
 * プレイヤー側で行う。入力バッファはデコーダが所有する(MVDはlinearメモリ必須のため)。
 * 出力は固定で RGB565、幅×高さ、行は詰めて(stride = width*2)並ぶ。
 */
#ifndef VIDEO_VDEC_H
#define VIDEO_VDEC_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

/* 実機の切り分け用: 工程 / 投入NAL数 / 出力フレーム数 / 最後のMVD結果 */
extern volatile u32 vdbg_stage, vdbg_in, vdbg_out, vdbg_res;

enum { VDEC_NEED_MORE = 0, VDEC_FRAME = 1, VDEC_ERROR = -1 };

typedef struct VDec VDec;

typedef struct VDecOps {
    const char *name;
    /* max_nal: 受け付ける NAL(開始コード込み)の最大バイト数 */
    bool   (*open)(VDec *d, u32 w, u32 h, size_t max_nal, char *err, size_t errn);
    void   (*close)(VDec *d);
    u8    *(*nal_buffer)(VDec *d);                    /* 呼び出し側がここに NAL を書く */
    int    (*feed)(VDec *d, size_t len);              /* nal_buffer の先頭 len バイトを処理 */
    bool   (*render)(VDec *d, void *dst);             /* 直前の feed が VDEC_FRAME のとき、dst に出力 */
    size_t (*frame_bytes)(VDec *d);                   /* render が書き込む最大バイト数 */
    void   (*last_error)(VDec *d, char *out, size_t n);
} VDecOps;

struct VDec {
    const VDecOps *ops;
    void          *ctx;
};

extern const VDecOps vdec_mvd_ops;   /* vdec_mvd.c (3DS実機ビルドのみ) */

#endif
