#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "html.h"
#include "charset.h"

#define MAX_BODY (2 * 1024 * 1024)
#define URL_MAX 1024
#define HIST_MAX 32
#define MAX_RUNS 800

#define COL_BG    C2D_Color32(255, 255, 255, 255)
#define COL_TEXT  C2D_Color32(20, 20, 20, 255)
#define COL_LINK  C2D_Color32(0, 70, 200, 255)
#define COL_SELBG C2D_Color32(0, 70, 200, 255)
#define COL_SELTX C2D_Color32(255, 255, 255, 255)
#define COL_BAR   C2D_Color32(150, 150, 150, 255)
#define COL_UIBG  C2D_Color32(235, 238, 245, 255)
#define COL_BTN   C2D_Color32(70, 90, 140, 255)
#define COL_BTNP  C2D_Color32(40, 55, 100, 255)
#define COL_BTNTX C2D_Color32(255, 255, 255, 255)

/* ---------- グローバル ---------- */
static C2D_Font font;
static C2D_TextBuf runBuf, uiBuf, dynBuf, measBuf;
static C3D_RenderTarget *topT, *botT;

static Buf page;
static LinkList links;
static char page_title[128];
static char cur_url[URL_MAX];
static char status[160];

typedef struct { int start, end; } Line;
static Line *lines;
static int nlines, linecap;

static float cpw[0x10000];
static float baseH = 30.0f;
static float fscale = 0.5f;
static float lineH = 17.0f;
static int visRows = 14;
static int scroll_y;
static int sel = -1;
static int view_dirty = 1;
static int ui_dirty = 1;

typedef struct { C2D_Text t; float x, w; int row, link; } Run;
static Run runs[MAX_RUNS];
static int nruns;

typedef struct { char url[URL_MAX]; int scroll; } Hist;
static Hist hist[HIST_MAX];
static int hcount, hpos = -1;

/* ---------- テキスト解析のヘルパー ---------- */
static const char *parse_line(C2D_Text *t, C2D_TextBuf b, const char *s) {
    return font ? C2D_TextFontParseLine(t, font, b, s, 0) : C2D_TextParseLine(t, b, s, 0);
}

static unsigned utf8_dec(const char *p, int *len) {
    unsigned char c = (unsigned char)p[0];
    if (c < 0x80) { *len = 1; return c; }
    if ((c & 0xE0) == 0xC0 && p[1]) { *len = 2; return ((c & 0x1Fu) << 6) | (p[1] & 0x3Fu); }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
        *len = 3;
        return ((c & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
    }
    if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        *len = 4;
        return ((c & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
    }
    *len = 1;
    return '?';
}

/* 1文字の幅(scale=1.0時)。結果はキャッシュする */
static float cp_width(unsigned cp) {
    if (cp >= 0x10000) cp = 0xFFFD;
    if (cpw[cp] < 0) {
        char s[8];
        int n = utf8_encode(cp, s);
        s[n] = 0;
        float w = 0, h = 0;
        C2D_Text t;
        C2D_TextBufClear(measBuf);
        if (parse_line(&t, measBuf, s)) C2D_TextGetDimensions(&t, 1.0f, 1.0f, &w, &h);
        cpw[cp] = w;
    }
    return cpw[cp];
}

static void update_metrics(void) {
    lineH = baseH * fscale + 2.0f;
    visRows = (int)(240.0f / lineH);
    if (visRows < 1) visRows = 1;
}

/* ---------- 折り返し ---------- */
static void add_line(int s, int e) {
    if (nlines >= linecap) {
        int nc = linecap ? linecap * 2 : 512;
        Line *t = realloc(lines, (size_t)nc * sizeof(Line));
        if (!t) return;
        lines = t; linecap = nc;
    }
    lines[nlines].start = s;
    lines[nlines].end = e;
    nlines++;
}

static void layout(void) {
    nlines = 0;
    const char *t = page.d;
    int n = (int)page.n;
    if (!t) return;
    const float maxw = 394.0f;
    int pos = 0;
    while (pos < n) {
        int ls = pos, i = pos, end = -1, next = -1;
        int bvalid = 0, bend = 0, bnext = 0;
        float x = 0;
        while (i < n) {
            if (t[i] == '\n') { end = i; next = i + 1; break; }
            int len;
            unsigned cp = utf8_dec(t + i, &len);
            float w = cp_width(cp) * fscale;
            if (x + w > maxw && i > ls) {
                if (bvalid && bend > ls) { end = bend; next = bnext; }
                else { end = i; next = i; }
                break;
            }
            if (cp == ' ') { bvalid = 1; bend = i; bnext = i + 1; }
            else if (cp >= 0x3000) { bvalid = 1; bend = i + len; bnext = i + len; }
            x += w;
            i += len;
        }
        if (end < 0) { end = n; next = n; }
        add_line(ls, end);
        pos = next;
    }
}

static int line_of(int off) {
    int lo = 0, hi = nlines - 1, ans = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (lines[mid].start <= off) { ans = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return ans;
}

static int first_link_after(int pos) {
    int lo = 0, hi = links.n - 1, ans = links.n;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (links.v[mid].e > pos) { ans = mid; hi = mid - 1; }
        else lo = mid + 1;
    }
    return ans;
}

static void clamp_scroll(void) {
    int maxs = nlines > visRows ? nlines - visRows : 0;
    if (scroll_y > maxs) scroll_y = maxs;
    if (scroll_y < 0) scroll_y = 0;
}

static void relayout(void) {
    int off = (nlines > 0 && scroll_y < nlines) ? lines[scroll_y].start : 0;
    layout();
    scroll_y = nlines ? line_of(off) : 0;
    clamp_scroll();
    view_dirty = 1;
}

/* 見えている行の描画用テキスト(色分けの区間ごと)を作る */
static void rebuild_view(void) {
    C2D_TextBufClear(runBuf);
    nruns = 0;
    for (int row = 0; row < visRows + 1 && scroll_y + row < nlines; row++) {
        Line L = lines[scroll_y + row];
        int pos = L.start;
        float x = 2.0f;
        int li = first_link_after(pos);
        while (pos < L.end && nruns < MAX_RUNS) {
            int runEnd, lk = -1;
            if (li < links.n && links.v[li].s <= pos) {
                lk = li;
                runEnd = links.v[li].e < L.end ? links.v[li].e : L.end;
            } else {
                runEnd = (li < links.n && links.v[li].s < L.end) ? links.v[li].s : L.end;
            }
            if (runEnd <= pos) runEnd = L.end;
            char tmp[1024];
            int len = runEnd - pos;
            if (len > 1023) {
                len = 1023;
                while (len > 0 && ((unsigned char)page.d[pos + len] & 0xC0) == 0x80) len--;
            }
            memcpy(tmp, page.d + pos, (size_t)len);
            tmp[len] = 0;
            Run *r = &runs[nruns];
            if (parse_line(&r->t, runBuf, tmp)) {
                float w = 0, h = 0;
                C2D_TextOptimize(&r->t);
                C2D_TextGetDimensions(&r->t, fscale, fscale, &w, &h);
                r->x = x; r->w = w; r->row = row; r->link = lk;
                nruns++;
                x += w;
            }
            pos = runEnd;
            if (lk >= 0) li++;
        }
    }
    view_dirty = 0;
}

/* ---------- 通信 ---------- */
static int fetch(const char *url0, Buf *out, char *ctype, size_t cts, char *finalurl, size_t fsz) {
    char url[URL_MAX];
    snprintf(url, sizeof url, "%s", url0);
    ctype[0] = 0;
    u8 *chunk = malloc(0x4000);
    if (!chunk) { snprintf(status, sizeof status, "メモリ不足"); return 0; }

    for (int hop = 0; hop < 8; hop++) {
        httpcContext ctx;
        Result rc = httpcOpenContext(&ctx, HTTPC_METHOD_GET, url, 1);
        if (R_FAILED(rc)) {
            snprintf(status, sizeof status, "open failed: %08lX", (unsigned long)rc);
            free(chunk);
            return 0;
        }
        httpcSetSSLOpt(&ctx, SSLCOPT_DisableVerify); /* 証明書検証なし */
        httpcSetKeepAlive(&ctx, HTTPC_KEEPALIVE_ENABLED);
        httpcAddRequestHeaderField(&ctx, "User-Agent", "Mozilla/5.0 (Nintendo 3DS) 3dsbrowser/0.2");
        httpcAddRequestHeaderField(&ctx, "Accept-Language", "ja,en;q=0.8");
        httpcAddRequestHeaderField(&ctx, "Connection", "Keep-Alive");

        rc = httpcBeginRequest(&ctx);
        if (R_FAILED(rc)) {
            snprintf(status, sizeof status, "request failed: %08lX", (unsigned long)rc);
            httpcCloseContext(&ctx);
            free(chunk);
            return 0;
        }

        u32 code = 0;
        httpcGetResponseStatusCode(&ctx, &code);

        if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
            char loc[URL_MAX];
            rc = httpcGetResponseHeader(&ctx, "Location", loc, sizeof loc);
            httpcCloseContext(&ctx);
            if (R_FAILED(rc)) {
                snprintf(status, sizeof status, "リダイレクト先が不明");
                free(chunk);
                return 0;
            }
            char nu[URL_MAX];
            resolve_url(url, loc, nu, sizeof nu);
            snprintf(url, sizeof url, "%s", nu);
            continue;
        }

        if (R_FAILED(httpcGetResponseHeader(&ctx, "Content-Type", ctype, (u32)cts))) ctype[0] = 0;

        do {
            u32 got = 0;
            rc = httpcDownloadData(&ctx, chunk, 0x4000, &got);
            if (got && out->n + got <= MAX_BODY) buf_add(out, (const char *)chunk, got);
        } while (rc == (Result)HTTPC_RESULTCODE_DOWNLOADPENDING);

        httpcCloseContext(&ctx);
        free(chunk);
        if (R_FAILED(rc)) {
            snprintf(status, sizeof status, "download failed: %08lX", (unsigned long)rc);
            return 0;
        }
        snprintf(finalurl, fsz, "%s", url);
        snprintf(status, sizeof status, "HTTP %lu / %u bytes", (unsigned long)code, (unsigned)out->n);
        return 1;
    }

    free(chunk);
    snprintf(status, sizeof status, "リダイレクトが多すぎます");
    return 0;
}

/* ---------- ページ読み込み ---------- */
static void set_page_text(const char *s) {
    free(page.d);
    page.d = NULL; page.n = page.cap = 0;
    buf_add(&page, s, strlen(s));
    links_free(&links);
    page_title[0] = 0;
    sel = -1;
    layout();
    scroll_y = 0;
    view_dirty = 1;
    ui_dirty = 1;
}

static void draw_frame(void);

static int has_ci(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, l) == 0) return 1;
    return 0;
}

static int load_page(const char *url) {
    snprintf(status, sizeof status, "読み込み中...");
    ui_dirty = 1;
    draw_frame();

    Buf raw = {0};
    char ctype[128], fin[URL_MAX];
    if (!fetch(url, &raw, ctype, sizeof ctype, fin, sizeof fin)) {
        free(raw.d);
        ui_dirty = 1;
        return 0;
    }
    const char *rd = raw.d ? raw.d : "";

    if (ctype[0] && !has_ci(ctype, "text") && !has_ci(ctype, "html") && !has_ci(ctype, "xml")) {
        char msg[256];
        snprintf(msg, sizeof msg, "表示できない形式です\n%s", ctype);
        free(raw.d);
        set_page_text(msg);
        snprintf(cur_url, sizeof cur_url, "%s", fin);
        return 1;
    }

    Enc enc = charset_detect(ctype, rd, raw.n);
    size_t un = 0;
    char *utf = charset_to_utf8(rd, raw.n, enc, &un);
    free(raw.d);
    if (!utf) { snprintf(status, sizeof status, "メモリ不足"); ui_dirty = 1; return 0; }

    Buf txt = {0};
    LinkList nl = {0};
    char title[128];
    html_parse(utf, fin, &txt, &nl, title, sizeof title);
    free(utf);
    if (!txt.n) buf_add(&txt, "(空のページ)", strlen("(空のページ)"));

    free(page.d);
    page = txt;
    links_free(&links);
    links = nl;
    snprintf(page_title, sizeof page_title, "%s", title);
    snprintf(cur_url, sizeof cur_url, "%s", fin);
    sel = -1;
    layout();
    scroll_y = 0;
    view_dirty = 1;
    ui_dirty = 1;
    return 1;
}

static void hist_push(const char *url) {
    hcount = hpos + 1;
    if (hcount == HIST_MAX) {
        memmove(&hist[0], &hist[1], (HIST_MAX - 1) * sizeof(Hist));
        hcount--;
    }
    snprintf(hist[hcount].url, URL_MAX, "%s", url);
    hist[hcount].scroll = 0;
    hpos = hcount;
    hcount++;
}

static int navigate(const char *url) {
    int os = scroll_y;
    if (!load_page(url)) return 0;
    if (hpos >= 0) hist[hpos].scroll = os;
    hist_push(cur_url);
    return 1;
}

static void go_hist(int target) {
    if (target < 0 || target >= hcount) return;
    hist[hpos].scroll = scroll_y;
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", hist[target].url);
    if (load_page(u)) {
        hpos = target;
        scroll_y = hist[hpos].scroll;
        clamp_scroll();
        view_dirty = 1;
    }
}

static void reload_page(void) {
    if (!cur_url[0]) return;
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", cur_url);
    int s = scroll_y;
    if (load_page(u)) {
        scroll_y = s;
        clamp_scroll();
        view_dirty = 1;
    }
}

/* ---------- 入力(URL / 検索) ---------- */
static int ask_text(char *out, size_t sz) {
    SwkbdState s;
    swkbdInit(&s, SWKBD_TYPE_NORMAL, 2, (int)(sz / 4));
    swkbdSetHintText(&s, "URL または 検索ワード");
    out[0] = 0;
    return swkbdInputText(&s, out, sz) == SWKBD_BUTTON_CONFIRM;
}

static void go_input(const char *in) {
    while (isspace((unsigned char)*in)) in++;
    if (!*in) return;
    char url[URL_MAX];
    if (strstr(in, "://")) { navigate(in); return; }

    int ascii = 1;
    for (const char *p = in; *p; p++)
        if ((unsigned char)*p >= 0x80) ascii = 0;

    if (ascii && !strchr(in, ' ') && strchr(in, '.')) {
        snprintf(url, sizeof url, "https://%s", in);
        if (navigate(url)) return;
        snprintf(url, sizeof url, "http://%s", in);
        navigate(url);
        return;
    }
    /* 検索 */
    char q[URL_MAX];
    size_t k = 0;
    for (const char *p = in; *p && k + 4 < sizeof q; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') q[k++] = (char)c;
        else if (c == ' ') q[k++] = '+';
        else k += (size_t)snprintf(q + k, 4, "%%%02X", c);
    }
    q[k] = 0;
    snprintf(url, sizeof url, "https://html.duckduckgo.com/html/?q=%s", q);
    navigate(url);
}

/* ---------- 下画面UI ---------- */
enum { B_BACK, B_FWD, B_RELOAD, B_URL, B_SMALL, B_BIG, B_TOP, B_OPEN, B_COUNT };
typedef struct { float x, y, w, h; C2D_Text t; float tw, th; } Btn;
static Btn btns[B_COUNT];
static const char *blabels[B_COUNT] = {"戻る", "進む", "更新", "URL", "小", "大", "先頭", "開く"};
static C2D_Text tHelp1, tHelp2;
static C2D_Text tUrl, tTitle, tStat, tLink;
static int hasLink;
static int pressed = -1;

static void shorten(char *dst, size_t dsz, const char *src, int maxchars) {
    size_t k = 0;
    int cnt = 0;
    const char *p = src;
    while (*p && cnt < maxchars && k + 5 < dsz) {
        int len;
        utf8_dec(p, &len);
        memcpy(dst + k, p, (size_t)len);
        k += (size_t)len;
        p += len;
        cnt++;
    }
    if (*p && k + 4 < dsz) { memcpy(dst + k, "...", 3); k += 3; }
    dst[k] = 0;
}

static void rebuild_ui(void) {
    char b[320];
    C2D_TextBufClear(dynBuf);
    shorten(b, sizeof b, cur_url, 42);
    parse_line(&tUrl, dynBuf, b); C2D_TextOptimize(&tUrl);
    shorten(b, sizeof b, page_title, 22);
    parse_line(&tTitle, dynBuf, b); C2D_TextOptimize(&tTitle);
    shorten(b, sizeof b, status, 36);
    parse_line(&tStat, dynBuf, b); C2D_TextOptimize(&tStat);
    hasLink = 0;
    if (sel >= 0 && sel < links.n) {
        char u[300];
        shorten(u, sizeof u, links.v[sel].url, 40);
        snprintf(b, sizeof b, "> %s", u);
        parse_line(&tLink, dynBuf, b); C2D_TextOptimize(&tLink);
        hasLink = 1;
    }
    ui_dirty = 0;
}

static void init_ui(void) {
    for (int i = 0; i < B_COUNT; i++) {
        int row = i / 4, col = i % 4;
        btns[i].x = 6.0f + 78.0f * col;
        btns[i].y = 6.0f + 46.0f * row;
        btns[i].w = 74.0f;
        btns[i].h = 40.0f;
        parse_line(&btns[i].t, uiBuf, blabels[i]);
        C2D_TextOptimize(&btns[i].t);
        C2D_TextGetDimensions(&btns[i].t, 0.6f, 0.6f, &btns[i].tw, &btns[i].th);
    }
    parse_line(&tHelp1, uiBuf, "十字キー:移動  左右:リンク選択  A:開く");
    C2D_TextOptimize(&tHelp1);
    parse_line(&tHelp2, uiBuf, "B:戻る  X:URL  Y:更新  L/R:ページ  START:終了");
    C2D_TextOptimize(&tHelp2);
}

static int hit_button(int px, int py) {
    for (int i = 0; i < B_COUNT; i++)
        if (px >= btns[i].x && px < btns[i].x + btns[i].w && py >= btns[i].y && py < btns[i].y + btns[i].h)
            return i;
    return -1;
}

static void draw_top(void) {
    C2D_TargetClear(topT, COL_BG);
    C2D_SceneBegin(topT);
    for (int i = 0; i < nruns; i++) {
        Run *r = &runs[i];
        float y = 1.0f + r->row * lineH;
        if (r->link < 0) {
            C2D_DrawText(&r->t, C2D_WithColor, r->x, y, 0.0f, fscale, fscale, COL_TEXT);
        } else if (r->link == sel) {
            C2D_DrawRectSolid(r->x, y, 0.0f, r->w, lineH, COL_SELBG);
            C2D_DrawText(&r->t, C2D_WithColor, r->x, y, 0.0f, fscale, fscale, COL_SELTX);
        } else {
            C2D_DrawText(&r->t, C2D_WithColor, r->x, y, 0.0f, fscale, fscale, COL_LINK);
            C2D_DrawRectSolid(r->x, y + lineH - 2.0f, 0.0f, r->w, 1.0f, COL_LINK);
        }
    }
    if (nlines > visRows) {
        float th = 240.0f * visRows / nlines;
        if (th < 8.0f) th = 8.0f;
        float ty = (240.0f - th) * scroll_y / (nlines - visRows);
        C2D_DrawRectSolid(397.0f, ty, 0.0f, 3.0f, th, COL_BAR);
    }
}

static void draw_bottom(void) {
    C2D_TargetClear(botT, COL_UIBG);
    C2D_SceneBegin(botT);
    for (int i = 0; i < B_COUNT; i++) {
        Btn *b = &btns[i];
        C2D_DrawRectSolid(b->x, b->y, 0.0f, b->w, b->h, i == pressed ? COL_BTNP : COL_BTN);
        C2D_DrawText(&b->t, C2D_WithColor, b->x + (b->w - b->tw) / 2, b->y + (b->h - b->th) / 2,
                     0.0f, 0.6f, 0.6f, COL_BTNTX);
    }
    C2D_DrawText(&tUrl, C2D_WithColor, 6.0f, 104.0f, 0.0f, 0.45f, 0.45f, COL_TEXT);
    C2D_DrawText(&tTitle, C2D_WithColor, 6.0f, 124.0f, 0.0f, 0.5f, 0.5f, COL_TEXT);
    C2D_DrawText(&tStat, C2D_WithColor, 6.0f, 146.0f, 0.0f, 0.45f, 0.45f, COL_TEXT);
    if (hasLink) C2D_DrawText(&tLink, C2D_WithColor, 6.0f, 166.0f, 0.0f, 0.45f, 0.45f, COL_LINK);
    C2D_DrawText(&tHelp1, C2D_WithColor, 6.0f, 200.0f, 0.0f, 0.4f, 0.4f, COL_TEXT);
    C2D_DrawText(&tHelp2, C2D_WithColor, 6.0f, 216.0f, 0.0f, 0.4f, 0.4f, COL_TEXT);
}

static void draw_frame(void) {
    if (view_dirty) rebuild_view();
    if (ui_dirty) rebuild_ui();
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    draw_top();
    draw_bottom();
    C3D_FrameEnd(0);
}

/* ---------- 操作 ---------- */
static void ensure_visible(int lk) {
    if (lk < 0 || lk >= links.n || nlines == 0) return;
    int ln = line_of(links.v[lk].s);
    if (ln < scroll_y || ln >= scroll_y + visRows) scroll_y = ln - visRows / 2;
    clamp_scroll();
}

static void select_next(void) {
    if (links.n == 0) return;
    if (sel < 0) {
        for (int i = 0; i < links.n; i++)
            if (line_of(links.v[i].s) >= scroll_y) { sel = i; break; }
        if (sel < 0) sel = links.n - 1;
    } else if (sel < links.n - 1) sel++;
    ensure_visible(sel);
    view_dirty = 1; ui_dirty = 1;
}

static void select_prev(void) {
    if (links.n == 0) return;
    if (sel < 0) {
        for (int i = links.n - 1; i >= 0; i--)
            if (line_of(links.v[i].s) < scroll_y + visRows) { sel = i; break; }
        if (sel < 0) sel = 0;
    } else if (sel > 0) sel--;
    ensure_visible(sel);
    view_dirty = 1; ui_dirty = 1;
}

static void open_selected(void) {
    if (sel < 0 || sel >= links.n) return;
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", links.v[sel].url);
    navigate(u);
}

static void prompt_url(void) {
    char buf[512];
    if (ask_text(buf, sizeof buf)) go_input(buf);
}

static void do_action(int id) {
    switch (id) {
    case B_BACK:   if (hpos > 0) go_hist(hpos - 1); break;
    case B_FWD:    if (hpos >= 0 && hpos + 1 < hcount) go_hist(hpos + 1); break;
    case B_RELOAD: reload_page(); break;
    case B_URL:    prompt_url(); break;
    case B_SMALL:
        if (fscale > 0.31f) { fscale -= 0.05f; update_metrics(); relayout(); }
        break;
    case B_BIG:
        if (fscale < 0.99f) { fscale += 0.05f; update_metrics(); relayout(); }
        break;
    case B_TOP:    scroll_y = 0; view_dirty = 1; break;
    case B_OPEN:   open_selected(); break;
    }
}

static int rep(int held, int *cnt) {
    if (held) {
        (*cnt)++;
        return *cnt == 1 || (*cnt > 18 && (*cnt % 4) == 0);
    }
    *cnt = 0;
    return 0;
}

int main(void) {
    gfxInitDefault();
    cfguInit();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    topT = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    botT = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    int http_ok = !R_FAILED(httpcInit(0x100000));
    font = C2D_FontLoadSystem(CFG_REGION_JPN);

    runBuf = C2D_TextBufNew(8192);
    uiBuf = C2D_TextBufNew(512);
    dynBuf = C2D_TextBufNew(1024);
    measBuf = C2D_TextBufNew(64);
    for (int i = 0; i < 0x10000; i++) cpw[i] = -1.0f;

    {
        C2D_Text t;
        float w = 0, h = 0;
        C2D_TextBufClear(measBuf);
        if (parse_line(&t, measBuf, "あ")) C2D_TextGetDimensions(&t, 1.0f, 1.0f, &w, &h);
        if (h > 1.0f) baseH = h;
    }
    update_metrics();
    init_ui();

    set_page_text(
        "3DS Browser v0.2\n\n"
        "下画面の「URL」かXボタンでアドレスを入力します。\n"
        "キーワードを入れると検索します。\n\n"
        "上下: スクロール\n"
        "左右: リンクを選択 / Aボタンで開く\n"
        "Bボタン: 戻る / Yボタン: 更新\n"
        "L・R: ページ送り\n"
        "下画面のドラッグでもスクロールできます。\n"
        "START: 終了");
    if (!http_ok) snprintf(status, sizeof status, "httpcInit に失敗しました");

    int cu = 0, cd = 0, cl = 0, cr = 0;
    int touching = 0, tbtn = -1, lastX = 0, lastY = 0;
    float acc = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), kh = hidKeysHeld(), ku = hidKeysUp();
        if (kd & KEY_START) break;

        int old = scroll_y;
        if (rep((kh & KEY_UP) != 0, &cu)) scroll_y--;
        if (rep((kh & KEY_DOWN) != 0, &cd)) scroll_y++;
        if (kd & KEY_R) scroll_y += visRows - 1;
        if (kd & KEY_L) scroll_y -= visRows - 1;
        if (rep((kh & KEY_RIGHT) != 0, &cr)) select_next();
        if (rep((kh & KEY_LEFT) != 0, &cl)) select_prev();

        if (kd & KEY_A) open_selected();
        if ((kd & KEY_B) && hpos > 0) go_hist(hpos - 1);
        if (kd & KEY_X) prompt_url();
        if (kd & KEY_Y) reload_page();

        /* タッチ */
        if (kd & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            touching = 1;
            lastX = tp.px; lastY = tp.py;
            tbtn = hit_button(tp.px, tp.py);
            pressed = tbtn;
            acc = 0;
        }
        if ((kh & KEY_TOUCH) && touching) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (tbtn < 0 && tp.py >= 96) {
                acc += (float)(tp.py - lastY);
                while (acc >= lineH) { scroll_y--; acc -= lineH; }
                while (acc <= -lineH) { scroll_y++; acc += lineH; }
            }
            lastX = tp.px; lastY = tp.py;
            if (tbtn >= 0 && hit_button(lastX, lastY) != tbtn) pressed = -1;
            else pressed = tbtn;
        }
        if ((ku & KEY_TOUCH) && touching) {
            touching = 0;
            int hb = hit_button(lastX, lastY);
            pressed = -1;
            if (tbtn >= 0 && hb == tbtn) do_action(tbtn);
            tbtn = -1;
        }

        clamp_scroll();
        if (scroll_y != old) view_dirty = 1;

        draw_frame();
    }

    C2D_TextBufDelete(runBuf);
    C2D_TextBufDelete(uiBuf);
    C2D_TextBufDelete(dynBuf);
    C2D_TextBufDelete(measBuf);
    if (font) C2D_FontFree(font);
    free(page.d);
    free(lines);
    links_free(&links);
    httpcExit();
    C2D_Fini();
    C3D_Fini();
    cfguExit();
    gfxExit();
    return 0;
}
