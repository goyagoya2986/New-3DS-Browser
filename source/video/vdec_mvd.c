/*
 * vdec_mvd.c — New 3DS の MVD(ハードウェア H.264) バックエンド
 *
 * 呼び出し順は devkitPro/3ds-examples の mvd サンプルに合わせてある:
 *   mvdstdInit → mvdstdGenerateDefaultConfig →
 *   (NALごとに) 入力バッファへ書く → GSPGPU_FlushDataCache → mvdstdProcessVideoFrame
 *   → フレームが出来ていれば physaddr_outdata0 を差し替えて mvdstdRenderVideoFrame
 *
 * 必要なもの(app.rsf):  ServiceAccessControl に mvd:STD / ReleaseKernel 2.44 以上
 * 注意: 実機での動作は未確認。ホストPCでは動かせない。
 */
#include "vdec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MVD の出力形式。GPU_RGB565 テクスチャで赤と青が正しく出るのは BGR565 指定 */
#ifndef VDEC_MVD_OUTPUT
#define VDEC_MVD_OUTPUT MVD_OUTPUT_BGR565
#endif

volatile u32 vdbg_stage, vdbg_in, vdbg_out, vdbg_res;

typedef struct {
    u32           w, h;
    u8           *nal;
    size_t        cap;
    MVDSTD_Config cfg;
    size_t        out_bytes;
    bool          inited;
    Result        last;
} MvdCtx;

static bool mvd_open(VDec *d, u32 w, u32 h, size_t max_nal, char *err, size_t en) {
    bool is_new = false;
    APT_CheckNew3DS(&is_new);
    if (!is_new) {
        snprintf(err, en, "MVD(H.264ハードウェア)は New 3DS 専用です");
        return false;
    }
    MvdCtx *c = (MvdCtx *)calloc(1, sizeof *c);
    if (!c) { snprintf(err, en, "メモリ不足"); return false; }
    c->w = w;
    c->h = h;
    c->cap = (max_nal + 0x3F) & ~(size_t)0x3F;
    c->nal = (u8 *)linearMemAlign(c->cap, 0x40);
    if (!c->nal) {
        snprintf(err, en, "linearメモリ不足(NAL入力 %u バイト)", (unsigned)c->cap);
        free(c);
        return false;
    }
    memset(c->nal, 0, c->cap);

    /* ワークバッファ(約9.4MB)を libctru が linearAlloc する */
    Result r = mvdstdInit(MVDMODE_VIDEOPROCESSING, MVD_INPUT_H264, VDEC_MVD_OUTPUT, MVD_DEFAULT_WORKBUF_SIZE, NULL);
    if (r != 0) {
        snprintf(err, en, "mvdstdInit 失敗 0x%08lX (mvd:STD権限/カーネル2.44以上/linear不足を確認)", (unsigned long)r);
        linearFree(c->nal);
        free(c);
        return false;
    }
    c->inited = true;
    vdbg_stage = vdbg_in = vdbg_out = vdbg_res = 0;
    /* H.264 は16x16単位。854x480 なども 864x480 として出力し、表示側で切り抜く */
    u32 aw = (w + 15) & ~15u, ah = (h + 15) & ~15u;
    mvdstdGenerateDefaultConfig(&c->cfg, aw, ah, aw, ah, NULL, (u32 *)c->nal, (u32 *)c->nal);
    c->out_bytes = (size_t)aw * ah * 2 + 0x1000;
    d->ctx = c;
    return true;
}

static void mvd_close(VDec *d) {
    MvdCtx *c = (MvdCtx *)d->ctx;
    if (!c) return;
    if (c->inited) mvdstdExit();
    if (c->nal) linearFree(c->nal);
    free(c);
    d->ctx = NULL;
}

static u8 *mvd_nal_buffer(VDec *d) { return ((MvdCtx *)d->ctx)->nal; }

static int mvd_feed(VDec *d, size_t len) {
    MvdCtx *c = (MvdCtx *)d->ctx;
    if (len == 0 || len > c->cap) return VDEC_ERROR;
    GSPGPU_FlushDataCache(c->nal, (u32)len);
    MVDSTD_ProcessNALUnitOut out;
    vdbg_stage = 5; /* NAL処理中 */
    Result r = mvdstdProcessVideoFrame(c->nal, len, 0, &out);
    c->last = r;
    vdbg_stage = 0; vdbg_in++; vdbg_res = (u32)r;
    if (!MVD_CHECKNALUPROC_SUCCESS(r)) return VDEC_ERROR;
    if (r == MVD_STATUS_PARAMSET || r == MVD_STATUS_INCOMPLETEPROCESSING) return VDEC_NEED_MORE;
    return VDEC_FRAME;
}

static bool mvd_render(VDec *d, void *dst) {
    MvdCtx *c = (MvdCtx *)d->ctx;
    c->cfg.physaddr_outdata0 = osConvertVirtToPhys(dst);
    /* wait=true は BUSY の間ずっと戻らないので、約1秒で打ち切る */
    Result r;
    vdbg_stage = 6; /* 映像出力中 */
    u64 t0 = osGetTime();
    for (;;) {
        r = mvdstdRenderVideoFrame(&c->cfg, false);
        if (r != MVD_STATUS_BUSY || osGetTime() - t0 > 1000) break;
        svcSleepThread(1000 * 1000);
    }
    c->last = r;
    vdbg_res = (u32)r;
    vdbg_stage = 0;
    if (r == MVD_STATUS_OK) vdbg_out++;
    return r == MVD_STATUS_OK;
}

static size_t mvd_frame_bytes(VDec *d) { return ((MvdCtx *)d->ctx)->out_bytes; }

static void mvd_last_error(VDec *d, char *out, size_t n) {
    MvdCtx *c = (MvdCtx *)d->ctx;
    snprintf(out, n, "MVD 結果 0x%08lX", (unsigned long)(c ? c->last : 0));
}

const VDecOps vdec_mvd_ops = {
    "MVD(H.264 hw)", mvd_open, mvd_close, mvd_nal_buffer, mvd_feed, mvd_render, mvd_frame_bytes, mvd_last_error,
};
