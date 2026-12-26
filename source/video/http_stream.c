#include "http_stream.h"
#include "ringbuf.h"

#include <curl/curl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define HS_STACK_BYTES    (96 * 1024)     /* TLSハンドシェイク用に余裕を持たせる */
#define HS_CHUNK          16384           /* curl が1回に渡す最大量 (CURL_MAX_WRITE_SIZE) */
#define HS_RESUME_SPACE   (2 * HS_CHUNK)  /* 一時停止からの復帰に必要な空き(ヒステリシス) */
#define HS_STALL_MS       20000           /* 受信が止まったとみなす時間 */
#define HS_IDLE_NS        (5LL * 1000 * 1000)

#define A_LOAD(p)     __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define A_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)

struct HttpStream {
    HsConfig     cfg;
    char        *url;
    RingBuf      ring;
    Thread       thread;
    CURL        *easy;     /* 使い回す(TLSセッション/DNSキャッシュを保つため) */
    CURLM       *multi;

    volatile u32 stop;
    volatile u32 state;    /* HsState */
    volatile u32 err;      /* HsError */

    LightLock    meta_lock;   /* 以下の64bit値/文字列を保護(ARMv6Kでは64bitアトミックに頼らない) */
    u64          total;
    bool         total_known;
    bool         range_ok;
    long         http_code;
    u64          total_rx;
    char         errtext[96];
};

/* 1回のリクエストごとの状態(通信スレッド内だけで使う) */
typedef struct {
    HttpStream *s;
    CURL       *easy;
    u32         gen;
    u64         req_off;
    bool        checked;     /* 最初のボディでヘッダ判定を済ませたか */
    bool        paused;
    bool        gen_lost;
    int         fatal;       /* HsError (HS_OK 以外なら致命的) */
    s64         cl;          /* Content-Length (-1: 不明) */
    s64         cr_total;    /* Content-Range の総サイズ (-1: 不明) */
    u64         got;
    u64         last_rx_ms;
} ReqCtx;

typedef enum { RQ_DONE, RQ_STOP, RQ_GEN, RQ_FATAL, RQ_FAIL } RqResult;

/* ------------------------------------------------------------------ */

static void set_state(HttpStream *s, HsState st) {
    if (st != HS_ERROR) A_STORE(&s->err, (u32)HS_OK);   /* エラー表示は ERROR 状態の間だけ有効 */
    A_STORE(&s->state, (u32)st);
}

static void set_error(HttpStream *s, HsError e, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void set_error(HttpStream *s, HsError e, const char *fmt, ...) {
    va_list ap;
    LightLock_Lock(&s->meta_lock);
    va_start(ap, fmt);
    vsnprintf(s->errtext, sizeof s->errtext, fmt, ap);
    va_end(ap);
    LightLock_Unlock(&s->meta_lock);
    A_STORE(&s->err, (u32)e);
    set_state(s, HS_ERROR);
}

static bool total_of(HttpStream *s, u64 *out) {
    LightLock_Lock(&s->meta_lock);
    bool k = s->total_known;
    if (k && out) *out = s->total;
    LightLock_Unlock(&s->meta_lock);
    return k;
}

/* ヘッダ行は NUL終端されていないので必ずコピーしてから解釈する */
static size_t on_header(char *b, size_t sz, size_t nm, void *ud) {
    ReqCtx *c = (ReqCtx *)ud;
    size_t n = sz * nm;
    char tmp[160];
    size_t m = n < sizeof tmp - 1 ? n : sizeof tmp - 1;
    memcpy(tmp, b, m);
    tmp[m] = 0;

    if (strncasecmp(tmp, "HTTP/", 5) == 0) {          /* リダイレクトで複数回来る */
        c->cl = -1;
        c->cr_total = -1;
    } else if (strncasecmp(tmp, "content-length:", 15) == 0) {
        c->cl = (s64)strtoll(tmp + 15, NULL, 10);
    } else if (strncasecmp(tmp, "content-range:", 14) == 0) {
        const char *slash = strchr(tmp, '/');
        if (slash && slash[1] != '*') c->cr_total = (s64)strtoll(slash + 1, NULL, 10);
    }
    return n;
}

static size_t on_body(char *p, size_t sz, size_t nm, void *ud) {
    ReqCtx *c = (ReqCtx *)ud;
    HttpStream *s = c->s;
    size_t n = sz * nm;

    if (!c->checked) {
        long code = 0;
        curl_easy_getinfo(c->easy, CURLINFO_RESPONSE_CODE, &code);
        if (code == 200 && c->req_off > 0) {          /* Range を無視された: 途中からは取れない */
            c->fatal = HS_ERR_NO_RANGE;
            return 0;
        }
        bool known = false;
        u64 total = 0;
        if (code == 206) {
            if (c->cr_total >= 0)      { total = (u64)c->cr_total; known = true; }
            else if (c->cl >= 0)       { total = c->req_off + (u64)c->cl; known = true; }
        } else if (c->cl >= 0) {
            total = (u64)c->cl; known = true;
        }
        LightLock_Lock(&s->meta_lock);
        s->http_code = code;
        s->range_ok = (code == 206);
        if (known) { s->total = total; s->total_known = true; }
        LightLock_Unlock(&s->meta_lock);
        c->checked = true;
        set_state(s, HS_STREAMING);
    }

    int r = rb_write_gen(&s->ring, c->gen, p, n);
    if (r > 0) {
        c->got += n;
        c->last_rx_ms = osGetTime();
        LightLock_Lock(&s->meta_lock);
        s->total_rx += n;
        LightLock_Unlock(&s->meta_lock);
        return n;
    }
    if (r == 0) {                       /* リング満杯: 受け取らず保留(curlが同じデータを再送する) */
        c->paused = true;
        return CURL_WRITEFUNC_PAUSE;
    }
    c->gen_lost = true;                 /* シークされた: このリクエストは用済み */
    return 0;
}

static RqResult run_request(HttpStream *s, u32 gen, u64 off, ReqCtx *c, CURLcode *res_out) {
    memset(c, 0, sizeof *c);
    c->s = s;
    c->easy = s->easy;
    c->gen = gen;
    c->req_off = off;
    c->cl = -1;
    c->cr_total = -1;
    c->last_rx_ms = osGetTime();

    CURL *e = s->easy;
    curl_easy_reset(e);   /* 接続・TLSセッション・DNSキャッシュは保持される */

    char range[32];
    snprintf(range, sizeof range, "%llu-", (unsigned long long)off);

    curl_easy_setopt(e, CURLOPT_URL, s->url);
    curl_easy_setopt(e, CURLOPT_USERAGENT, s->cfg.user_agent);
    curl_easy_setopt(e, CURLOPT_RANGE, range);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(e, CURLOPT_BUFFERSIZE, (long)HS_CHUNK);
    curl_easy_setopt(e, CURLOPT_SSL_VERIFYPEER, s->cfg.verify_tls ? 1L : 0L);
    curl_easy_setopt(e, CURLOPT_SSL_VERIFYHOST, s->cfg.verify_tls ? 2L : 0L);
    curl_easy_setopt(e, CURLOPT_SSL_ENABLE_ALPN, 0L);   /* main.c と同じ: HTTP/1.1 固定 */
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, c);
    curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(e, CURLOPT_HEADERDATA, c);

    curl_multi_add_handle(s->multi, e);

    RqResult rr = RQ_FAIL;
    CURLcode res = CURLE_OK;
    int running = 1;

    for (;;) {
        if (A_LOAD(&s->stop))            { rr = RQ_STOP; break; }
        if (rb_gen(&s->ring) != gen)     { rr = RQ_GEN;  break; }

        if (c->paused) {
            if (rb_space(&s->ring) < HS_RESUME_SPACE) {
                svcSleepThread(HS_IDLE_NS * 2);
                continue;
            }
            c->paused = false;
            curl_easy_pause(e, CURLPAUSE_CONT);   /* 保留していたデータはここで再送されることがある */
        }

        u64 before = c->got;
        curl_multi_perform(s->multi, &running);

        if (c->gen_lost) { rr = RQ_GEN; break; }

        if (!running) {
            CURLMsg *m;
            int left = 0;
            while ((m = curl_multi_info_read(s->multi, &left))) {
                if (m->msg == CURLMSG_DONE && m->easy_handle == e) res = m->data.result;
            }
            if (c->fatal != HS_OK)       rr = RQ_FATAL;
            else if (res == CURLE_OK)    rr = RQ_DONE;
            else                         rr = RQ_FAIL;
            break;
        }

        if (!c->paused && osGetTime() - c->last_rx_ms > HS_STALL_MS) {
            res = CURLE_OPERATION_TIMEDOUT;
            rr = RQ_FAIL;
            break;
        }

        /* 進捗が無かった周回だけ眠る(受信中は全力で回す)。curl_multi_wait/poll には依存しない */
        if (c->got == before) svcSleepThread(HS_IDLE_NS);
    }

    if (rr == RQ_FAIL || rr == RQ_FATAL) {
        long code = 0;
        curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &code);
        LightLock_Lock(&s->meta_lock);
        if (code) s->http_code = code;
        LightLock_Unlock(&s->meta_lock);
    }
    curl_multi_remove_handle(s->multi, e);
    *res_out = res;
    return rr;
}

static void wait_gen_change(HttpStream *s, u32 gen) {
    while (!A_LOAD(&s->stop) && rb_gen(&s->ring) == gen) svcSleepThread(10LL * 1000 * 1000);
}

/* 再接続前の待ち。停止/シークが来たらすぐ抜ける */
static void backoff(HttpStream *s, u32 gen, int ms) {
    while (ms > 0 && !A_LOAD(&s->stop) && rb_gen(&s->ring) == gen) {
        svcSleepThread(20LL * 1000 * 1000);
        ms -= 20;
    }
}

static void worker_main(void *arg) {
    HttpStream *s = (HttpStream *)arg;
    int retries = 0;

    while (!A_LOAD(&s->stop)) {
        u32 gen;
        u64 off;
        rb_snapshot(&s->ring, &gen, &off);

        u64 total = 0;
        if (total_of(s, &total) && off >= total) {
            set_state(s, HS_EOF);
            wait_gen_change(s, gen);          /* シークされるまで待機 */
            retries = 0;
            continue;
        }

        set_state(s, retries ? HS_RETRYING : HS_CONNECTING);

        ReqCtx c;
        CURLcode res = CURLE_OK;
        RqResult rr = run_request(s, gen, off, &c, &res);

        if (rr == RQ_STOP) break;
        if (rr == RQ_GEN)  { retries = 0; continue; }

        if (rr == RQ_FATAL) {
            set_error(s, (HsError)c.fatal, "サーバーがRange非対応 (offset %llu)", (unsigned long long)off);
            wait_gen_change(s, gen);
            retries = 0;
            continue;
        }

        bool failed = (rr == RQ_FAIL);

        if (rr == RQ_DONE) {
            u32 g2;
            u64 off2;
            rb_snapshot(&s->ring, &g2, &off2);
            if (g2 != gen) { retries = 0; continue; }
            u64 t = 0;
            if (!total_of(s, &t)) {            /* 長さ不明の応答: 閉じた所が末尾 */
                LightLock_Lock(&s->meta_lock);
                s->total = off2;
                s->total_known = true;
                LightLock_Unlock(&s->meta_lock);
            } else if (off2 < t) {
                failed = true;                 /* 途中で閉じられた → 続きから取り直す */
                res = CURLE_PARTIAL_FILE;
            }
        }

        if (!failed) { retries = 0; continue; }   /* 先頭に戻って EOF 判定 */

        if (c.got > 0) retries = 0; else retries++;

        /* 404/403 などの恒久的エラーは再試行しても無駄なので即エラーにする */
        if (res == CURLE_HTTP_RETURNED_ERROR) {
            long hc;
            LightLock_Lock(&s->meta_lock);
            hc = s->http_code;
            LightLock_Unlock(&s->meta_lock);
            if (hc >= 400 && hc < 500 && hc != 408 && hc != 429) retries = s->cfg.max_retries + 1;
        }

        if (retries > s->cfg.max_retries) {
            long code;
            LightLock_Lock(&s->meta_lock);
            code = s->http_code;
            LightLock_Unlock(&s->meta_lock);
            set_error(s, HS_ERR_CURL, "curl(%d): %s%s%ld", (int)res, curl_easy_strerror(res),
                      code ? " / HTTP " : "", code);
            wait_gen_change(s, gen);
            retries = 0;
            continue;
        }
        set_state(s, HS_RETRYING);
        int wait_ms = c.got > 0 ? 200 : (500 << (retries - 1));
        if (wait_ms > 4000) wait_ms = 4000;
        backoff(s, gen, wait_ms);
    }
}

/* ------------------------------------------------------------------ */

void hs_config_default(HsConfig *cfg) {
    cfg->ring_bytes = 1024 * 1024;
    cfg->core = -1;
    cfg->cpu_limit_pct = 30;
    cfg->verify_tls = false;
    cfg->max_retries = 5;
    cfg->user_agent = "Mozilla/5.0 (Nintendo 3DS; U; ; ja) 3DSBrowser-Video";
}

static void destroy(HttpStream *s) {
    if (s->easy)  curl_easy_cleanup(s->easy);
    if (s->multi) curl_multi_cleanup(s->multi);
    rb_free(&s->ring);
    free(s->url);
    free(s);
}

HttpStream *hs_open(const char *url, const HsConfig *cfg_in) {
    HttpStream *s = (HttpStream *)calloc(1, sizeof *s);
    if (!s) return NULL;

    if (cfg_in) s->cfg = *cfg_in; else hs_config_default(&s->cfg);
    if (!s->cfg.user_agent) s->cfg.user_agent = "3DSBrowser-Video";
    if (s->cfg.max_retries < 0) s->cfg.max_retries = 0;

    LightLock_Init(&s->meta_lock);
    s->url = strdup(url);
    if (!s->url || s->cfg.ring_bytes < 128 * 1024 || !rb_init(&s->ring, s->cfg.ring_bytes)) {
        destroy(s);
        return NULL;
    }
    s->easy = curl_easy_init();
    s->multi = curl_multi_init();
    if (!s->easy || !s->multi) { destroy(s); return NULL; }

    set_state(s, HS_CONNECTING);

    bool is_new = false;
    APT_CheckNew3DS(&is_new);
    int core = s->cfg.core;
    if (core < 0) {
        core = is_new ? 2 : 1;
        if (!is_new) APT_SetAppCpuTimeLimit((u32)(s->cfg.cpu_limit_pct > 0 ? s->cfg.cpu_limit_pct : 30));
    } else if (core == 1 && !is_new) {
        APT_SetAppCpuTimeLimit((u32)(s->cfg.cpu_limit_pct > 0 ? s->cfg.cpu_limit_pct : 30));
    }

    /* 優先度はメインスレッドより1つ低く(数値は大きく) */
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    prio += 1;
    if (prio > 0x3F) prio = 0x3F;

    s->thread = threadCreate(worker_main, s, HS_STACK_BYTES, prio, core, false);
    if (!s->thread && core != -1) s->thread = threadCreate(worker_main, s, HS_STACK_BYTES, prio, -1, false);
    if (!s->thread) {
        destroy(s);
        return NULL;
    }
    return s;
}

void hs_close(HttpStream *s) {
    if (!s) return;
    A_STORE(&s->stop, 1u);
    threadJoin(s->thread, U64_MAX);
    threadFree(s->thread);
    destroy(s);
}

HsState hs_state(HttpStream *s) { return (HsState)A_LOAD(&s->state); }
HsError hs_error(HttpStream *s) { return (HsError)A_LOAD(&s->err); }

void hs_error_text(HttpStream *s, char *out, size_t n) {
    if (!n) return;
    LightLock_Lock(&s->meta_lock);
    snprintf(out, n, "%s", s->errtext);
    LightLock_Unlock(&s->meta_lock);
}

long hs_http_code(HttpStream *s) {
    LightLock_Lock(&s->meta_lock);
    long v = s->http_code;
    LightLock_Unlock(&s->meta_lock);
    return v;
}

bool hs_total_size(HttpStream *s, u64 *out) { return total_of(s, out); }

bool hs_range_ok(HttpStream *s) {
    LightLock_Lock(&s->meta_lock);
    bool v = s->range_ok;
    LightLock_Unlock(&s->meta_lock);
    return v;
}

u64 hs_total_rx(HttpStream *s) {
    LightLock_Lock(&s->meta_lock);
    u64 v = s->total_rx;
    LightLock_Unlock(&s->meta_lock);
    return v;
}

size_t hs_ring_capacity(HttpStream *s) { return s->ring.cap; }
size_t hs_buffered(HttpStream *s)      { return rb_used(&s->ring); }
u64    hs_tell(HttpStream *s)          { return rb_tail_off(&s->ring); }
size_t hs_read(HttpStream *s, void *dst, size_t n) { return rb_read(&s->ring, dst, n); }
size_t hs_peek(HttpStream *s, void *dst, size_t n) { return rb_peek(&s->ring, dst, n); }
size_t hs_skip(HttpStream *s, size_t n)            { return rb_skip(&s->ring, n); }

bool hs_at_eof(HttpStream *s) {
    return hs_state(s) == HS_EOF && rb_used(&s->ring) == 0;
}

bool hs_seek(HttpStream *s, u64 off) {
    u64 total;
    if (total_of(s, &total) && off > total) off = total;
    if (rb_seek_in_window(&s->ring, off)) return true;
    rb_reset(&s->ring, off);    /* 通信スレッドが世代の変化に気づいて Range で張り直す */
    /* ワーカーが気づくまでの間、古い ERROR/EOF 表示が残らないようにする */
    HsState st = hs_state(s);
    if (st == HS_ERROR || st == HS_EOF) set_state(s, HS_CONNECTING);
    return true;
}

HsReadResult hs_read_full(HttpStream *s, void *dst, size_t n, int timeout_ms, const volatile u32 *cancel) {
    u8 *p = (u8 *)dst;
    size_t got = 0;
    u64 last_progress = osGetTime();
    while (got < n) {
        size_t r = rb_read(&s->ring, p + got, n - got);
        if (r) {
            got += r;
            last_progress = osGetTime();
            continue;
        }
        if (cancel && A_LOAD(cancel)) return HS_READ_CANCEL;
        if (hs_state(s) == HS_ERROR) return HS_READ_ERROR;
        if (hs_at_eof(s)) return HS_READ_EOF;
        if (osGetTime() - last_progress > (u64)timeout_ms) return HS_READ_TIMEOUT;
        svcSleepThread(2LL * 1000 * 1000);
    }
    return HS_READ_OK;
}
