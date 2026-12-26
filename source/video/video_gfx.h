/*
 * video_gfx.h — RGB565 フレーム(VFrame)を citro2d で描くためのテクスチャ変換
 *
 * 変換は main.c の画像表示(swizzle_rgba5551)と同じタイル配列・同じ向きの規約。
 * 幅と高さは 8 の倍数(MVDは16の倍数が無難。400x240 など)。
 */
#ifndef VIDEO_GFX_H
#define VIDEO_GFX_H

#include <citro2d.h>
#include "frame_pool.h"

typedef struct {
    C3D_Tex           tex;
    Tex3DS_SubTexture sub;
    C2D_Image         img;
    u32               w, h;
    bool              ok;
} VideoTex;

bool vtex_init(VideoTex *v, u32 w, u32 h);
void vtex_upload(VideoTex *v, const VFrame *f);            /* UIスレッドで。CPUでタイル化する */
void vtex_draw(const VideoTex *v, float x, float y, float draw_w, float draw_h);
void vtex_free(VideoTex *v);

#endif
