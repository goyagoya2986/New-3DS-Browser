/*
 * frame_pool.h — 起動時に1回だけ linear メモリを確保し、フレームを使い回す
 *
 *   デコード側: fp_acquire_free → (書き込み) → fp_submit_ready
 *   表示側    : fp_peek_ready / fp_pop_ready → (描画) → fp_release
 *
 * ループ内で malloc/linearAlloc しない。free/ready の2本のFIFOキューを1つのロックで保護。
 */
#ifndef VIDEO_FRAME_POOL_H
#define VIDEO_FRAME_POOL_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    u8    *pix;       /* RGB565, linear メモリ */
    size_t bytes;
    u32    pts_ms;
    int    idx;
} VFrame;

typedef struct {
    VFrame   *f;
    int       n;
    int      *freeq, *readyq;
    int       fh, fc;       /* free キューの先頭/個数 */
    int       rh, rc;       /* ready キューの先頭/個数 */
    LightLock lock;
} FramePool;

bool    fp_init(FramePool *p, int n, size_t bytes_each);
void    fp_destroy(FramePool *p);

VFrame *fp_acquire_free(FramePool *p);          /* 空きが無ければ NULL */
void    fp_submit_ready(FramePool *p, VFrame *f);
VFrame *fp_peek_ready(FramePool *p);            /* 最古の ready を取り出さずに見る */
VFrame *fp_pop_ready(FramePool *p);
void    fp_release(FramePool *p, VFrame *f);    /* 表示済み/破棄 → free へ */
void    fp_flush_ready(FramePool *p);           /* ready を全部 free に戻す(シーク時) */
int     fp_free_count(FramePool *p);
int     fp_ready_count(FramePool *p);

#endif
