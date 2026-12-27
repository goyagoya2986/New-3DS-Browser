#include "player.h"
#include "demux_mp4.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PL_STACK_BYTES   (128 * 1024)
#define PL_QUEUE_N       96              /* 先読みする映像サンプル数 */
#define PL_QUEUE_BYTES   (3u << 20)
#define PL_STALL_MS      30000

#define A_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define A_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

struct Player {
    PlayerConfig cfg;
    char        *url;
    HttpStream  *hs;
    Mp4          mp4;
    VDec         dec;
    FramePool    pool;
    Thread       thread;
    volatile u32 stop;
    volatile u32 cancel_read;     /* 非0: サンプル読み待ちを中断(終了 or シーク要求) */

    LightLock    lock;            /* 以下を保護 */
    bool         dec_open;        /* デコーダを open 済み(close が必要) */
    bool         opened;          /* mp4/dec/pool が使える */
    bool         failed;
    char         err[160];
    u32          w, h, duration_ms;

    bool         paused, buffering, ended, eos;
    bool         want_first;      /* 次に来る最初のフレームを(時計に関係なく)表示する */
    bool         running;         /* 時計が進んでいるか */
    u32          base_wall, base_media, frozen_pos, pos_cache;
    VFrame      *cur;
    bool         audio_open;      /* close が必要 */
    bool         has_audio;       /* 音声を流している */
    char         audio_msg[96];

    bool         seek_req;
    u32          seek_target;
    u32          seek_gen;
    u32          ack_gen;         /* デコード側が flush まで終えたシーク世代。seek_gen と一致するまで UI は古いフレームを出さない */
};

/* ---------------------------------------------------------------- */

static void fail(Player *p, const char *msg) {
    LightLock_Lock(&p->lock);
    if (!p->failed) {
        p->failed = true;
        snprintf(p->err, sizeof p->err, "%s", msg);
    }
    LightLock_Unlock(&p->lock);
}

/* AVCC のサンプルを NAL 単位で vdec に流す。戻り値: 1=フレーム完成 0=未完成 -1=エラー */
static int feed_sample(Player *p, const u8 *s, size_t n, bool send_params) {
    VDec *d = &p->dec;
    u8 *buf = d->ops->nal_buffer(d);
    size_t cap = p->mp4.max_sample + 16;
    int frame = 0;

    if (send_params) {
        for (int i = 0; i < p->mp4.ps_count; i++) {
            size_t len = p->mp4.ps_len[i];
            if (len + 3 > cap) return -1;
            buf[0] = 0; buf[1] = 0; buf[2] = 1;
            memcpy(buf + 3, p->mp4.ps[i], len);
            if (d->ops->feed(d, len + 3) == VDEC_ERROR) return -1;
        }
    }
    size_t pos = 0;
    u32 nl = p->mp4.nal_len;
    while (pos + nl <= n) {
        u32 len = 0;
        for (u32 k = 0; k < nl; k++) len = (len << 8) | s[pos + k];
        pos += nl;
        if (len == 0 || len > n - pos || (size_t)len + 3 > cap) return -1;
        u32 type = s[pos] & 0x1Fu;
        buf[0] = 0; buf[1] = 0; buf[2] = 1;
        memcpy(buf + 3, s + pos, len);
        int r = d->ops->feed(d, (size_t)len + 3);
        if (r == VDEC_ERROR) return -1;
        if (type >= 1 && type <= 5) frame = (r == VDEC_FRAME);   /* 最後のスライスの結果で判断 */
        pos += len;
    }
    return frame;
}


typedef struct { u8 *data; u32 idx; } Packet;

static void audio_off(Player *p, const char *why) {
    p->cfg.audio->set_playing(false);
    p->cfg.audio->flush();
    LightLock_Lock(&p->lock);
    p->has_audio = false;
    snprintf(p->audio_msg, sizeof p->audio_msg, "%s", why);
    LightLock_Unlock(&p->lock);
}

static u32 audio_ms(const Mp4 *m, u32 i) { return (u32)((u64)m->a_dts[i] * 1000u / m->a_timescale); }

static void decode_main(void *arg) {
    Player *p = (Player *)arg;
    char err[160];
    Packet q[PL_QUEUE_N];
    int qh = 0, qn = 0;
    size_t qbytes = 0;
    u8 *asample = NULL;

    vdbg_stage = 1;
    if (!mp4_open(&p->mp4, p->hs, &p->stop, err, sizeof err)) {
        if (!A_LOAD(&p->stop)) fail(p, err);
        return;
    }
    Mp4 *m = &p->mp4;
    if (m->has_bframes) { fail(p, "Bフレームを含む動画は未対応です(ffmpeg の -bf 0 で再エンコードしてください)"); return; }

    VDec *d = &p->dec;
    d->ops = p->cfg.vdec;
    vdbg_stage = 2;
    if (!d->ops->open(d, m->width, m->height, (size_t)m->max_sample + 16, err, sizeof err)) { fail(p, err); return; }
    p->dec_open = true;
    vdbg_stage = 3;
    if (!fp_init(&p->pool, p->cfg.frame_slots, d->ops->frame_bytes(d))) { fail(p, "フレームバッファ(linear)を確保できません"); return; }

    bool audio = false;
    const AudioOps *ao = p->cfg.audio;
    char amsg[96] = "";
    if (ao) {
        if (!m->a_n || !m->a_timescale) snprintf(amsg, sizeof amsg, "音声なし(AACの音声がありません)");
        else if (!(asample = (u8 *)malloc(m->a_max ? m->a_max : 1))) snprintf(amsg, sizeof amsg, "音声: メモリ不足");
        else if (ao->open(m->asc, m->asc_len, amsg, sizeof amsg)) audio = p->audio_open = true;
    }

    LightLock_Lock(&p->lock);
    p->w = m->width;
    p->h = m->height;
    p->duration_ms = m->duration_ms;
    p->has_audio = audio;
    snprintf(p->audio_msg, sizeof p->audio_msg, "%s", amsg);
    p->opened = true;
    p->buffering = true;
    p->want_first = true;
    u32 my_gen = p->seek_gen;
    LightLock_Unlock(&p->lock);

    u32 ridx = 0, aidx = 0, discard_until = 0;
    bool need_params = true;
    int consecutive_errors = 0;
    u64 stuck_since = 0;

    while (!A_LOAD(&p->stop)) {
        /* --- シーク要求 --- */
        bool do_seek = false;
        u32 target = 0;
        LightLock_Lock(&p->lock);
        if (p->seek_req) {
            p->seek_req = false;
            target = p->seek_target;
            my_gen = p->seek_gen;
            p->eos = false;
            p->cancel_read = 0;
            do_seek = true;
        }
        LightLock_Unlock(&p->lock);
        if (do_seek) {
            while (qn) { free(q[qh].data); qh = (qh + 1) % PL_QUEUE_N; qn--; }
            qbytes = 0;
            fp_flush_ready(&p->pool);
            if (audio) {
                ao->set_playing(false);
                ao->flush();
                u32 lo = 0, hi = m->a_n;
                while (lo < hi) {
                    u32 mid = lo + (hi - lo) / 2;
                    if (audio_ms(m, mid) < target) lo = mid + 1; else hi = mid;
                }
                aidx = lo;
            }
            LightLock_Lock(&p->lock);
            p->ack_gen = my_gen;
            LightLock_Unlock(&p->lock);
            ridx = mp4_prev_sync(m, mp4_sample_at_ms(m, target));
            discard_until = target;
            need_params = true;
        }

        bool did = false;

        /* --- 先頭の映像サンプルをデコード --- */
        if (qn) {
            u32 idx = q[qh].idx;
            u32 pts = mp4_ms(m, idx);
            bool will_render = pts >= discard_until;
            if (!will_render || fp_free_count(&p->pool) > 0) {
                int r = feed_sample(p, q[qh].data, m->size[idx], need_params);
                free(q[qh].data);
                qbytes -= m->size[idx];
                qh = (qh + 1) % PL_QUEUE_N;
                qn--;
                did = true;
                if (r < 0) {
                    char e[96];
                    d->ops->last_error(d, e, sizeof e);
                    if (++consecutive_errors > 10) { snprintf(err, sizeof err, "デコード失敗が続いた: %s", e); fail(p, err); break; }
                    need_params = true;
                } else {
                    consecutive_errors = 0;
                    need_params = false;
                    if (r == 1 && will_render) {
                        VFrame *f = fp_acquire_free(&p->pool);
                        if (f) {
                            bool ok = d->ops->render(d, f->pix);
                            LightLock_Lock(&p->lock);
                            bool stale = (p->seek_gen != my_gen);
                            LightLock_Unlock(&p->lock);
                            if (!ok) {
                                char e[96];
                                d->ops->last_error(d, e, sizeof e);
                                snprintf(err, sizeof err, "映像の出力に失敗: %s", e);
                                fp_release(&p->pool, f);
                                fail(p, err);
                                break;
                            }
                            if (!stale) {
                                f->pts_ms = pts;
                                fp_submit_ready(&p->pool, f);
                            } else {
                                fp_release(&p->pool, f);
                            }
                        }
                    }
                }
            }
        }

        /* --- ファイル内で先にある方(映像か音声)を読む --- */
        bool vleft = ridx < m->nsamples;
        bool aleft = audio && aidx < m->a_n;
        if (vleft || aleft) {
            bool take_a = aleft && (!vleft || m->a_off[aidx] < m->off[ridx]);
            bool room = take_a ? ao->free_slots() > 0 : (qn < PL_QUEUE_N && qbytes < PL_QUEUE_BYTES);
            if (take_a && !room && vleft && !qn && fp_ready_count(&p->pool) == 0) {
                /* 音声が満杯で映像が読めない(映像と音声が離れて格納されたファイル) */
                if (!stuck_since) stuck_since = osGetTime();
                else if (osGetTime() - stuck_since > 2000) {
                    audio = false;
                    audio_off(p, "音声なし(映像と音声が離れすぎています)");
                }
            } else {
                stuck_since = 0;
            }
            if (room) {
                u32 off = take_a ? m->a_off[aidx] : m->off[ridx];
                u32 sz = take_a ? m->a_size[aidx] : m->size[ridx];
                if (hs_tell(p->hs) != off) hs_seek(p->hs, off);
                /* デコード待ちがある間は、受信を待って止まらない */
                HsState hst = hs_state(p->hs);
                bool wait = qn && sz < hs_ring_capacity(p->hs) && hs_buffered(p->hs) < sz && hst != HS_EOF && hst != HS_ERROR;
                if (!wait) {
                    u8 *buf = take_a ? asample : (u8 *)malloc(sz ? sz : 1);
                    if (!buf) { fail(p, "メモリ不足"); break; }
                    vdbg_stage = 4;
                    HsReadResult rr = hs_read_full(p->hs, buf, sz, PL_STALL_MS, &p->cancel_read);
                    if (rr != HS_READ_OK) {
                        if (!take_a) free(buf);
                        if (rr == HS_READ_CANCEL) continue;     /* シーク/終了: 先頭で処理 */
                        char e[96] = "";
                        hs_error_text(p->hs, e, sizeof e);
                        snprintf(err, sizeof err, "動画データの受信に失敗 (%d) %s", (int)rr, e);
                        fail(p, err);
                        break;
                    }
                    vdbg_stage = 0;
                    if (take_a) {
                        ao->push(buf, sz, audio_ms(m, aidx));
                        aidx++;
                    } else {
                        int t = (qh + qn) % PL_QUEUE_N;
                        q[t].data = buf;
                        q[t].idx = ridx++;
                        qn++;
                        qbytes += sz;
                    }
                    did = true;
                }
            }
        }

        LightLock_Lock(&p->lock);
        p->eos = ridx >= m->nsamples && !qn && !p->seek_req;
        LightLock_Unlock(&p->lock);
        if (!did) svcSleepThread(3LL * 1000 * 1000);
    }

    while (qn) { free(q[qh].data); qh = (qh + 1) % PL_QUEUE_N; qn--; }
    free(asample);
}

/* ---------------------------------------------------------------- */

void player_config_default(PlayerConfig *cfg, const VDecOps *vdec) {
    memset(cfg, 0, sizeof *cfg);
    hs_config_default(&cfg->stream);
    cfg->vdec = vdec;
    cfg->frame_slots = 4;
    cfg->preroll_frames = 2;
    cfg->decode_core = -1;
}

Player *player_open(const char *url, const PlayerConfig *cfg_in) {
    if (!url || !cfg_in || !cfg_in->vdec) return NULL;
    Player *p = (Player *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->cfg = *cfg_in;
    if (p->cfg.frame_slots < 3) p->cfg.frame_slots = 3;
    if (p->cfg.frame_slots > 16) p->cfg.frame_slots = 16;
    if (p->cfg.preroll_frames < 1) p->cfg.preroll_frames = 1;
    if (p->cfg.preroll_frames > p->cfg.frame_slots - 1) p->cfg.preroll_frames = p->cfg.frame_slots - 1;
    LightLock_Init(&p->lock);
    p->url = strdup(url);
    p->buffering = true;
    p->want_first = true;
    if (!p->url) { free(p); return NULL; }

    p->hs = hs_open(url, &p->cfg.stream);
    if (!p->hs) { free(p->url); free(p); return NULL; }

    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    prio += 1;
    if (prio > 0x3F) prio = 0x3F;
    p->thread = threadCreate(decode_main, p, PL_STACK_BYTES, prio, p->cfg.decode_core, false);
    if (!p->thread && p->cfg.decode_core != -1) p->thread = threadCreate(decode_main, p, PL_STACK_BYTES, prio, -1, false);
    if (!p->thread) { hs_close(p->hs); free(p->url); free(p); return NULL; }
    return p;
}

void player_close(Player *p) {
    if (!p) return;
    A_STORE(&p->stop, 1u);
    A_STORE(&p->cancel_read, 1u);
    threadJoin(p->thread, U64_MAX);
    threadFree(p->thread);
    hs_close(p->hs);
    if (p->audio_open) p->cfg.audio->close();
    if (p->dec_open) p->dec.ops->close(&p->dec);
    if (p->pool.f) fp_destroy(&p->pool);
    mp4_free(&p->mp4);
    free(p->url);
    free(p);
}

/* ---- 時計 ---- */

static u32 clock_pos(const Player *p, u32 now) {
    return p->running ? p->base_media + (now - p->base_wall) : p->frozen_pos;
}

static void swap_cur(Player *p, VFrame *f) {
    if (p->cur) fp_release(&p->pool, p->cur);
    p->cur = f;
}

const VFrame *player_tick(Player *p, u32 now, bool *changed) {
    if (changed) *changed = false;
    LightLock_Lock(&p->lock);
    if (!p->opened || p->failed) {
        const VFrame *c = p->cur;
        LightLock_Unlock(&p->lock);
        return c;
    }
    u32 pos = clock_pos(p, now);
    bool synced = (p->ack_gen == p->seek_gen);

    if (!synced) {
        /* シーク直後: デコード側が古いフレームを捨て終えるまで何も取り込まない */
    } else if (p->want_first) {
        VFrame *f = fp_pop_ready(&p->pool);
        if (f) {
            swap_cur(p, f);
            p->want_first = false;
            pos = p->frozen_pos = f->pts_ms;
            if (changed) *changed = true;
        }
    } else if (p->running) {
        for (;;) {
            VFrame *n = fp_peek_ready(&p->pool);
            if (!n || n->pts_ms > pos) break;
            swap_cur(p, fp_pop_ready(&p->pool));
            if (changed) *changed = true;
        }
    }

    int ready = fp_ready_count(&p->pool);
    if (!synced) {
        p->pos_cache = p->frozen_pos;
        const VFrame *c0 = p->cur;
        LightLock_Unlock(&p->lock);
        return c0;
    }
    if (p->buffering) {
        if (!p->want_first && (ready >= p->cfg.preroll_frames || p->eos)) p->buffering = false;
    } else if (p->running && ready == 0 && !p->eos) {
        p->buffering = true;                                    /* アンダーラン */
    }
    if (p->eos && ready == 0) p->ended = true;   /* シーク先が末尾を越えていて表示できるフレームが無い場合も含む */

    bool run = !p->paused && !p->buffering && !p->ended;
    if (run != p->running) {
        if (run) { p->base_wall = now; p->base_media = p->frozen_pos; }
        else     { p->frozen_pos = pos; }
        p->running = run;
        if (p->has_audio) p->cfg.audio->set_playing(run);
    } else if (run && p->has_audio) {
        u32 apos;                                  /* 音声の時刻に映像を合わせる */
        if (p->cfg.audio->position(&apos)) {
            s32 diff = (s32)(apos - clock_pos(p, now));
            if (diff > 60 || diff < -60) { p->base_media = apos; p->base_wall = now; }
        }
    }
    p->pos_cache = p->running ? clock_pos(p, now) : p->frozen_pos;
    const VFrame *c = p->cur;
    LightLock_Unlock(&p->lock);
    return c;
}

/* ---- 操作/状態 ---- */

void player_seek_ms(Player *p, u32 ms) {
    LightLock_Lock(&p->lock);
    if (p->opened && ms > p->duration_ms) ms = p->duration_ms;
    if (p->has_audio) p->cfg.audio->set_playing(false);
    p->seek_req = true;
    p->seek_target = ms;
    p->seek_gen++;
    p->cancel_read = 1;
    p->want_first = true;
    p->buffering = true;
    p->ended = false;
    p->eos = false;
    p->running = false;
    p->frozen_pos = ms;
    p->pos_cache = ms;
    LightLock_Unlock(&p->lock);
}

void player_set_paused(Player *p, bool paused) {
    LightLock_Lock(&p->lock);
    p->paused = paused;
    LightLock_Unlock(&p->lock);
}

bool player_paused(Player *p) {
    LightLock_Lock(&p->lock);
    bool v = p->paused;
    LightLock_Unlock(&p->lock);
    return v;
}

PlState player_state(Player *p) {
    LightLock_Lock(&p->lock);
    PlState s;
    if (p->failed) s = PL_ERROR;
    else if (!p->opened) s = PL_OPENING;
    else if (p->ended) s = PL_ENDED;
    else if (p->paused) s = PL_PAUSED;
    else if (p->buffering) s = PL_BUFFERING;
    else s = PL_PLAYING;
    LightLock_Unlock(&p->lock);
    return s;
}

u32 player_position_ms(Player *p) {
    LightLock_Lock(&p->lock);
    u32 v = p->pos_cache;
    LightLock_Unlock(&p->lock);
    return v;
}

u32 player_duration_ms(Player *p) {
    LightLock_Lock(&p->lock);
    u32 v = p->duration_ms;
    LightLock_Unlock(&p->lock);
    return v;
}

bool player_video_size(Player *p, u32 *w, u32 *h) {
    LightLock_Lock(&p->lock);
    bool ok = p->opened;
    if (ok) { if (w) *w = p->w; if (h) *h = p->h; }
    LightLock_Unlock(&p->lock);
    return ok;
}

int player_buffer_percent(Player *p) {
    size_t cap = hs_ring_capacity(p->hs);
    return cap ? (int)((u64)hs_buffered(p->hs) * 100 / cap) : 0;
}

void player_error_text(Player *p, char *out, size_t n) {
    if (!n) return;
    LightLock_Lock(&p->lock);
    snprintf(out, n, "%s", p->err);
    LightLock_Unlock(&p->lock);
}

void player_audio_text(Player *p, char *out, size_t n) {
    if (!n) return;
    LightLock_Lock(&p->lock);
    snprintf(out, n, "%s", p->audio_msg);
    LightLock_Unlock(&p->lock);
}

HttpStream *player_stream(Player *p) { return p->hs; }
