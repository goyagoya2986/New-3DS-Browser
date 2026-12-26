/*
 * ringbuf.h — HTTPストリーム用リングバッファ (生産者1 / 消費者1)
 *
 *   通信スレッド(生産者) ──rb_write_gen──▶ [ リング ] ──rb_read/peek──▶ デコード/デマックス(消費者)
 *
 *  - 容量は2の冪。確保は通常ヒープ(malloc)。linear メモリはGPU/フレーム用に取っておく。
 *  - 内部は LightLock で保護。コピーはロック内で行うが、1回の書き込みは最大16KB程度なので
 *    UIスレッドが待たされる時間は無視できる。
 *  - head/tail は単調増加カウンタ(容量が2の冪なので32bitで巻き戻っても差分は正しい)。
 *  - off_tail は「tail位置がファイルの何バイト目か」。シーク判定・再接続位置の算出に使う。
 *  - gen(世代)は rb_reset のたびに増える。通信スレッドは「どの世代向けのデータか」を
 *    付けて書き込むので、シーク直後に古いデータが混入することはない。
 */
#ifndef VIDEO_RINGBUF_H
#define VIDEO_RINGBUF_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    u8       *buf;
    size_t    cap;       /* 2の冪 */
    size_t    mask;
    size_t    head;      /* 書き込み側カウンタ */
    size_t    tail;      /* 読み出し側カウンタ */
    u64       off_tail;  /* tail に対応するファイル内オフセット */
    u32       gen;       /* リセット世代 */
    LightLock lock;
} RingBuf;

bool   rb_init(RingBuf *rb, size_t cap_pow2);
void   rb_free(RingBuf *rb);

/* 全破棄して file_off から溜め直す。新しい世代番号を返す。消費者側から呼ぶ(シーク用)。 */
u32    rb_reset(RingBuf *rb, u64 file_off);

size_t rb_used(RingBuf *rb);
size_t rb_space(RingBuf *rb);
u32    rb_gen(RingBuf *rb);
u64    rb_tail_off(RingBuf *rb);               /* 次に読むファイルオフセット */
void   rb_snapshot(RingBuf *rb, u32 *gen, u64 *head_off); /* 世代と書き込み側オフセットを同時に取得 */

/* 生産者: gen が現在の世代と一致し、空きが n 以上なら全量書いて 1。
 *         空き不足なら何も書かず 0。世代不一致なら -1(データは捨てる)。 */
int    rb_write_gen(RingBuf *rb, u32 gen, const void *src, size_t n);

/* 消費者 */
size_t rb_peek(RingBuf *rb, void *dst, size_t n);   /* コピーのみ。消費しない */
size_t rb_read(RingBuf *rb, void *dst, size_t n);   /* コピーして消費 */
size_t rb_skip(RingBuf *rb, size_t n);              /* 読み捨て */

/* off が「これから読める範囲(tail〜head)」に入っていれば tail を進めて true。
 * 範囲外(巻き戻し/遠いシーク)は false → 呼び出し側が rb_reset する。 */
bool   rb_seek_in_window(RingBuf *rb, u64 off);

#endif
