#include "video_gfx.h"
#include <string.h>

static unsigned pow2_ge(unsigned v) {
    unsigned p = 8;
    while (p < v) p <<= 1;
    return p;
}

/* 8x8タイル内の モートン順オフセット(main.c の swizzle_rgba5551 と同じ式) */
static u8 g_mort[64];
static bool g_mort_ready;

static void build_mort(void) {
    for (unsigned y = 0; y < 8; y++) {
        for (unsigned x = 0; x < 8; x++) {
            g_mort[y * 8 + x] = (u8)((x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3));
        }
    }
    g_mort_ready = true;
}

bool vtex_init(VideoTex *v, u32 w, u32 h) {
    memset(v, 0, sizeof *v);
    if (w == 0 || h == 0) return false;
    if (!g_mort_ready) build_mort();
    u32 aw = (w + 15) & ~15u, ah = (h + 15) & ~15u; /* フレームの実際の大きさ */
    u32 tw = pow2_ge(aw), th = pow2_ge(ah);
    if (tw > 1024 || th > 1024) return false;
    if (!C3D_TexInit(&v->tex, (u16)tw, (u16)th, GPU_RGB565)) return false;
    memset(v->tex.data, 0, v->tex.size);
    C3D_TexSetFilter(&v->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&v->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    v->w = w;
    v->h = h;
    v->sub.width = (u16)w;
    v->sub.height = (u16)h;
    v->sub.left = 0.0f;
    v->sub.top = 1.0f;
    v->sub.right = (float)w / (float)tw;
    v->sub.bottom = 1.0f - (float)h / (float)th;
    v->img.tex = &v->tex;
    v->img.subtex = &v->sub;
    v->ok = true;
    return true;
}

void vtex_upload(VideoTex *v, const VFrame *f) {
    if (!v->ok || !f) return;
    const u16 *src = (const u16 *)f->pix;
    u16 *dst = (u16 *)v->tex.data;
    u32 tiles_x = v->tex.width >> 3;
    u32 w = (v->w + 15) & ~15u, h = (v->h + 15) & ~15u;
    for (u32 ty = 0; ty < (h >> 3); ty++) {
        for (u32 tx = 0; tx < (w >> 3); tx++) {
            u16 *tile = dst + (((size_t)ty * tiles_x + tx) << 6);
            const u16 *s0 = src + (size_t)(ty << 3) * w + (tx << 3);
            for (u32 y = 0; y < 8; y++) {
                const u16 *s = s0 + (size_t)y * w;
                const u8 *m = &g_mort[y * 8];
                tile[m[0]] = s[0]; tile[m[1]] = s[1]; tile[m[2]] = s[2]; tile[m[3]] = s[3];
                tile[m[4]] = s[4]; tile[m[5]] = s[5]; tile[m[6]] = s[6]; tile[m[7]] = s[7];
            }
        }
    }
    GSPGPU_FlushDataCache(v->tex.data, v->tex.size);
}

void vtex_draw(const VideoTex *v, float x, float y, float draw_w, float draw_h) {
    if (!v->ok) return;
    C2D_DrawImageAt(v->img, x, y, 0.0f, NULL, draw_w / (float)v->sub.width, draw_h / (float)v->sub.height);
}

void vtex_free(VideoTex *v) {
    if (v->ok) C3D_TexDelete(&v->tex);
    memset(v, 0, sizeof *v);
}
