/* AAC(FAAD2) → ndsp。DSPファーム(sdmc:/3ds/dspfirm.cdc)が必要 */
#include "audio.h"
#include <neaacdec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NBUF     128                 /* 約3秒分 */
#define BUF_SIZE (2048 * 2 * 2)      /* HE-AAC の 2048サンプル x 2ch x 16bit */

static NeAACDecHandle g_dec;
static ndspWaveBuf    g_wb[NBUF];
static u32            g_pts[NBUF];
static u8            *g_mem;
static int            g_next;
static u32            g_rate;
static int            g_ch;          /* 0: 出力形式は未設定 */
static bool           g_ndsp;
volatile bool adbg_tone;
volatile u32  adbg_rate, adbg_ch, adbg_peak, adbg_frames, adbg_errors, adbg_rc;

/* 調査用: 解読した音(WAV)と元のAAC(ADTS)の先頭を SD に保存する */
#define DUMP_PCM (1024 * 1024)
#define DUMP_AAC (192 * 1024)
static u8 *d_pcm, *d_aac;
static size_t d_pn, d_an;
static u8 d_asc[2];

static void dump_frame(const u8 *f, size_t n) {
    if (!d_aac || d_an + n + 7 > DUMP_AAC) return;
    u32 obj = d_asc[0] >> 3, sfi = ((d_asc[0] & 7u) << 1) | (d_asc[1] >> 7), cc = (d_asc[1] >> 3) & 15u;
    u32 len = (u32)n + 7, prof = (obj >= 1 && obj <= 4) ? obj - 1 : 1;
    u8 *h = d_aac + d_an;
    h[0] = 0xFF; h[1] = 0xF1;
    h[2] = (u8)((prof << 6) | (sfi << 2) | (cc >> 2));
    h[3] = (u8)(((cc & 3) << 6) | (len >> 11));
    h[4] = (u8)(len >> 3);
    h[5] = (u8)(((len & 7) << 5) | 0x1F);
    h[6] = 0xFC;
    memcpy(h + 7, f, n);
    d_an += len;
}

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void dump_save(void) {
    if (d_pcm && d_pn && g_ch && g_rate) {
        FILE *f = fopen("sdmc:/3ds/audio_debug.wav", "wb");
        if (f) {
            u8 h[44] = "RIFF....WAVEfmt ";
            put32(h + 4, (u32)d_pn + 36);
            put32(h + 16, 16);
            put32(h + 20, 1u | ((u32)g_ch << 16));
            put32(h + 24, g_rate);
            put32(h + 28, g_rate * (u32)g_ch * 2);
            put32(h + 32, ((u32)g_ch * 2) | (16u << 16));
            memcpy(h + 36, "data", 4);
            put32(h + 40, (u32)d_pn);
            fwrite(h, 1, sizeof h, f);
            fwrite(d_pcm, 1, d_pn, f);
            fclose(f);
        }
    }
    if (d_aac && d_an) {
        FILE *f = fopen("sdmc:/3ds/audio_debug.aac", "wb");
        if (f) { fwrite(d_aac, 1, d_an, f); fclose(f); }
    }
    free(d_pcm); free(d_aac);
    d_pcm = d_aac = NULL;
    d_pn = d_an = 0;
}

static void ao_close(void) {
    dump_save();
    if (g_ndsp) { ndspChnWaveBufClear(0); ndspExit(); g_ndsp = false; }
    if (g_dec) { NeAACDecClose(g_dec); g_dec = NULL; }
    if (g_mem) { linearFree(g_mem); g_mem = NULL; }
}

static bool ao_open(const u8 *asc, size_t n, char *err, size_t en) {
    g_dec = NeAACDecOpen();
    if (!g_dec) { snprintf(err, en, "音声: メモリ不足"); return false; }
    NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(g_dec);
    c->outputFormat = FAAD_FMT_16BIT;
    c->downMatrix = 1;
    NeAACDecSetConfiguration(g_dec, c);
    unsigned long sr = 0;
    unsigned char ch = 0;
    if (NeAACDecInit2(g_dec, (unsigned char *)asc, (unsigned long)n, &sr, &ch) != 0) {
        snprintf(err, en, "音声: 未対応のAAC形式");
        ao_close();
        return false;
    }
    g_mem = (u8 *)linearAlloc(NBUF * BUF_SIZE);
    if (!g_mem) { snprintf(err, en, "音声: linearメモリ不足"); ao_close(); return false; }
    if (R_FAILED(ndspInit())) {
        snprintf(err, en, "音声なし: /3ds/dspfirm.cdc が必要です");
        ao_close();
        return false;
    }
    g_ndsp = true;
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetPaused(0, true);
    memset(g_wb, 0, sizeof g_wb);
    g_next = 0;
    g_ch = 0;
    g_rate = 0;
    d_asc[0] = asc[0];
    d_asc[1] = n > 1 ? asc[1] : 0;
    d_pcm = (u8 *)malloc(DUMP_PCM);
    d_aac = (u8 *)malloc(DUMP_AAC);
    d_pn = d_an = 0;
    adbg_tone = false;
    adbg_rate = adbg_ch = adbg_peak = adbg_frames = adbg_errors = adbg_rc = 0;
    return true;
}

static bool slot_free(int i) { return g_wb[i].status == NDSP_WBUF_FREE || g_wb[i].status == NDSP_WBUF_DONE; }

static int ao_free_slots(void) {
    int n = 0;
    while (n < NBUF && slot_free((g_next + n) % NBUF)) n++;
    return n;
}

static void ao_push(const u8 *frame, size_t n, u32 pts) {
    if (!g_ndsp || !slot_free(g_next)) return;
    NeAACDecFrameInfo info;
    dump_frame(frame, n);
    void *pcm = NeAACDecDecode(g_dec, &info, (unsigned char *)frame, (unsigned long)n);
    if (info.error) { adbg_errors++; adbg_rc = info.error; }
    if (info.error || !pcm || !info.samples || info.channels < 1 || info.channels > 2) return;
    size_t bytes = info.samples * 2;
    if (bytes > BUF_SIZE) return;
    if (!g_ch) {
        g_ch = info.channels;
        g_rate = (u32)info.samplerate;
        float mix[12] = { 1.0f, 1.0f };
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetRate(0, (float)g_rate);
        ndspChnSetFormat(0, g_ch == 2 ? NDSP_FORMAT_STEREO_PCM16 : NDSP_FORMAT_MONO_PCM16);
        ndspChnSetMix(0, mix);
    }
    if (info.channels != g_ch) return;
    u8 *dst = g_mem + (size_t)g_next * BUF_SIZE;
    memcpy(dst, pcm, bytes);
    if (d_pcm && d_pn + bytes <= DUMP_PCM) { memcpy(d_pcm + d_pn, pcm, bytes); d_pn += bytes; }

    s16 *out = (s16 *)dst;
    u32 peak = 0;
    for (u32 i = 0; i < info.samples; i++) {
        u32 a = (u32)(out[i] < 0 ? -out[i] : out[i]);
        if (a > peak) peak = a;
    }
    adbg_peak = peak;
    adbg_rate = g_rate;
    adbg_ch = (u32)g_ch;
    adbg_frames++;
    if (adbg_tone) {
        /* 解読結果の代わりに、小さめの四角っぽくない三角波(約440Hz)を流す */
        static u32 phase;
        for (u32 i = 0; i < info.samples; i += info.channels) {
            phase += (u32)(440ull * 0x100000000ull / g_rate);
            u32 x = phase >> 16;
            s16 v = (s16)(((x < 32768 ? (s32)x : 65535 - (s32)x) - 16384) / 4);
            for (u32 c = 0; c < info.channels; c++) out[i + c] = v;
        }
    }
    DSP_FlushDataCache(dst, (u32)bytes);
    memset(&g_wb[g_next], 0, sizeof g_wb[0]);
    g_wb[g_next].data_vaddr = dst;
    g_wb[g_next].nsamples = (u32)(info.samples / info.channels);
    g_pts[g_next] = pts;
    ndspChnWaveBufAdd(0, &g_wb[g_next]);
    g_next = (g_next + 1) % NBUF;
}

static void ao_flush(void) {
    if (!g_ndsp) return;
    ndspChnWaveBufClear(0);
    memset(g_wb, 0, sizeof g_wb);
    g_next = 0;
    NeAACDecPostSeekReset(g_dec, -1);
}

static void ao_set_playing(bool playing) { if (g_ndsp) ndspChnSetPaused(0, !playing); }

static bool ao_position(u32 *ms) {
    if (!g_ndsp || !g_rate) return false;
    for (int i = 0; i < NBUF; i++) {
        if (g_wb[i].status != NDSP_WBUF_PLAYING) continue;
        *ms = g_pts[i] + (u32)((u64)ndspChnGetSamplePos(0) * 1000u / g_rate);
        return true;
    }
    return false;
}

const AudioOps audio_ndsp_ops = { ao_open, ao_close, ao_free_slots, ao_push, ao_flush, ao_set_playing, ao_position };
