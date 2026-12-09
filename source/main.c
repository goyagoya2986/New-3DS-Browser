#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <malloc.h>

#define SOC_SIZE 0x100000
#define MAX_BODY (1024 * 1024)
#define COLS 49
#define ROWS 30
#define HIST_MAX 16
#define URL_MAX 512

typedef struct { char *d; size_t n, cap; } Buf;
typedef struct { size_t off; int len; } Line;

static PrintConsole top, bot;
static Buf page;                 /* 表示用テキスト */
static Line *lines;
static int nlines, linecap;
static int scroll_y;
static char hist[HIST_MAX][URL_MAX];
static int hn;
static char status[128] = "";
static int dirty = 1;

/* ---------- バッファ ---------- */
static int buf_add(Buf *b, const char *p, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n + 1) c *= 2;
        char *t = realloc(b->d, c);
        if (!t) return 0;
        b->d = t; b->cap = c;
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
    b->d[b->n] = 0;
    return 1;
}

/* ---------- HTTP取得 (libctru httpc) ---------- */
static int fetch(const char *url0, Buf *out) {
    char url[URL_MAX * 2];
    snprintf(url, sizeof url, "%s", url0);
    u8 *chunk = malloc(0x4000);
    if (!chunk) { snprintf(status, sizeof status, "out of memory"); return 0; }

    for (int hop = 0; hop < 6; hop++) {
        httpcContext ctx;
        Result rc = httpcOpenContext(&ctx, HTTPC_METHOD_GET, url, 1);
        if (R_FAILED(rc)) {
            snprintf(status, sizeof status, "open failed: %08lX", (unsigned long)rc);
            free(chunk);
            return 0;
        }
        httpcSetSSLOpt(&ctx, SSLCOPT_DisableVerify); /* v1: 証明書検証なし */
        httpcSetKeepAlive(&ctx, HTTPC_KEEPALIVE_ENABLED);
        httpcAddRequestHeaderField(&ctx, "User-Agent", "Mozilla/5.0 (Nintendo 3DS) 3dsbrowser/0.1");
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
            char loc[URL_MAX * 2];
            rc = httpcGetResponseHeader(&ctx, "Location", loc, sizeof loc);
            httpcCloseContext(&ctx);
            if (R_FAILED(rc)) {
                snprintf(status, sizeof status, "redirect without Location");
                free(chunk);
                return 0;
            }
            if (loc[0] == '/') {
                /* 相対パスのリダイレクト: スキーム+ホストを付ける */
                char base[URL_MAX * 2];
                snprintf(base, sizeof base, "%s", url);
                char *sch = strstr(base, "://");
                if (sch) {
                    char *slash = strchr(sch + 3, '/');
                    if (slash) *slash = 0;
                }
                snprintf(url, sizeof url, "%s%s", base, loc);
            } else {
                snprintf(url, sizeof url, "%s", loc);
            }
            continue;
        }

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
        snprintf(status, sizeof status, "HTTP %lu, %u bytes", (unsigned long)code, (unsigned)out->n);
        return 1;
    }

    free(chunk);
    snprintf(status, sizeof status, "too many redirects");
    return 0;
}

/* ---------- HTML -> テキスト ---------- */
static const char *ci_find(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, l) == 0) return h;
    return NULL;
}

static void brk(Buf *o, int n) {
    while (o->n && o->d[o->n - 1] == ' ') o->d[--o->n] = 0;
    if (o->n == 0) return;
    int c = 0;
    size_t i = o->n;
    while (i > 0 && o->d[i - 1] == '\n') { c++; i--; }
    for (; c < n; c++) buf_add(o, "\n", 1);
}

static void put(Buf *o, int *ws, char ch) {
    if (ch == ' ') {
        if (!*ws) { buf_add(o, " ", 1); *ws = 1; }
    } else {
        buf_add(o, &ch, 1);
        *ws = 0;
    }
}

static const struct { const char *n; char c; } ent[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '}
};

static int in_list(const char *nm, const char *list) {
    /* list: "p,h1,h2," 形式 */
    size_t l = strlen(nm);
    if (!l) return 0;
    const char *p = list;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t el = e ? (size_t)(e - p) : strlen(p);
        if (el == l && strncmp(p, nm, l) == 0) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static void html_to_text(const char *h, Buf *o) {
    int ws = 1;
    const char *p = h;
    while (*p) {
        unsigned char c = (unsigned char)*p;

        if (c == '<' && (isalpha((unsigned char)p[1]) || p[1] == '/' || p[1] == '!')) {
            if (strncmp(p, "<!--", 4) == 0) {
                const char *e = strstr(p + 4, "-->");
                if (!e) break;
                p = e + 3;
                continue;
            }
            const char *e = strchr(p, '>');
            if (!e) break;
            const char *t = p + 1;
            int cl = 0;
            if (*t == '/') { cl = 1; t++; }
            char nm[12];
            int i = 0;
            while (i < 11 && isalnum((unsigned char)t[i])) { nm[i] = (char)tolower((unsigned char)t[i]); i++; }
            nm[i] = 0;
            p = e + 1;

            if (!cl && (!strcmp(nm, "script") || !strcmp(nm, "style") || !strcmp(nm, "head"))) {
                char endtag[16];
                snprintf(endtag, sizeof endtag, "</%s", nm);
                const char *q = ci_find(p, endtag);
                if (q) p = q;
                else if (strcmp(nm, "head")) break;
            } else if (!strcmp(nm, "br")) {
                brk(o, 1); ws = 1;
            } else if (!strcmp(nm, "li")) {
                if (!cl) { brk(o, 1); buf_add(o, "* ", 2); ws = 1; }
            } else if (in_list(nm, "p,h1,h2,h3,h4,h5,h6,table,ul,ol,blockquote,pre,hr")) {
                brk(o, 2); ws = 1;
            } else if (in_list(nm, "div,tr,section,article,header,footer,nav,main,dd,dt,form")) {
                brk(o, 1); ws = 1;
            }
            continue;
        }

        if (c == '&') {
            const char *semi = strchr(p, ';');
            if (semi && semi - p <= 8) {
                int len = (int)(semi - p);
                if (p[1] == '#') {
                    long v = (p[2] == 'x' || p[2] == 'X') ? strtol(p + 3, NULL, 16) : strtol(p + 2, NULL, 10);
                    put(o, &ws, (v >= 32 && v < 127) ? (char)v : '?');
                    p = semi + 1;
                    continue;
                }
                int found = 0;
                for (size_t k = 0; k < sizeof ent / sizeof ent[0]; k++) {
                    if ((int)strlen(ent[k].n) == len - 1 && strncmp(p + 1, ent[k].n, len - 1) == 0) {
                        put(o, &ws, ent[k].c);
                        found = 1;
                        break;
                    }
                }
                if (found) { p = semi + 1; continue; }
            }
            put(o, &ws, '&');
            p++;
            continue;
        }

        if (isspace(c)) { put(o, &ws, ' '); p++; }
        else if (c < 0x20) { p++; }
        else if (c < 0x80) { put(o, &ws, (char)c); p++; }
        else {
            /* コンソールフォントはASCIIのみ。UTF-8の1文字を'?'にする */
            if ((c & 0xC0) != 0x80) put(o, &ws, '?');
            p++;
        }
    }
}

/* ---------- 折り返し ---------- */
static void add_line(size_t off, int len) {
    if (nlines >= linecap) {
        linecap = linecap ? linecap * 2 : 256;
        Line *t = realloc(lines, linecap * sizeof(Line));
        if (!t) return;
        lines = t;
    }
    lines[nlines].off = off;
    lines[nlines].len = len;
    nlines++;
}

static void wrap_text(const char *t, size_t n) {
    nlines = 0;
    size_t i = 0;
    while (i < n) {
        size_t j = i, lastsp = 0;
        while (j < n && t[j] != '\n' && (j - i) < COLS) {
            if (t[j] == ' ') lastsp = j;
            j++;
        }
        size_t end = j, next = j;
        if (j < n && t[j] != '\n' && t[j] != ' ' && lastsp > i) {
            end = lastsp;
            next = lastsp;
        }
        add_line(i, (int)(end - i));
        i = next;
        if (i < n && (t[i] == '\n' || t[i] == ' ')) i++;
    }
}

static void set_page_text(const char *s) {
    free(page.d);
    page.d = NULL; page.n = page.cap = 0;
    buf_add(&page, s, strlen(s));
    wrap_text(page.d, page.n);
    scroll_y = 0;
    dirty = 1;
}

/* ---------- 描画 ---------- */
static void present(void) {
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static void draw(void) {
    consoleSelect(&top);
    printf("\x1b[2J");
    for (int r = 0; r < ROWS && scroll_y + r < nlines; r++) {
        Line l = lines[scroll_y + r];
        printf("%.*s", l.len, page.d + l.off);
        if (r < ROWS - 1) printf("\n");
    }

    consoleSelect(&bot);
    printf("\x1b[2J");
    printf("3DS Browser v0.1\n\n");
    printf("URL:\n%.78s\n\n", hn ? hist[hn - 1] : "(none)");
    printf("%s\n\n", status);
    printf("Line %d / %d\n\n", nlines ? scroll_y + 1 : 0, nlines);
    printf("A: URL   B: Back   Y: Reload\n");
    printf("Up/Down: Scroll   L/R: Page\n");
    printf("START: Exit\n");
    dirty = 0;
}

/* ---------- ナビゲーション ---------- */
static int load_url(const char *url) {
    snprintf(status, sizeof status, "Loading...");
    draw();
    present();

    Buf raw = {0};
    int ok = fetch(url, &raw);
    if (ok) {
        Buf txt = {0};
        html_to_text(raw.d ? raw.d : "", &txt);
        if (!txt.n) buf_add(&txt, "(empty page)", 12);
        free(page.d);
        page = txt;
        wrap_text(page.d, page.n);
        scroll_y = 0;
    }
    free(raw.d);
    dirty = 1;
    return ok;
}

static void go(const char *input) {
    char url[URL_MAX];
    if (strstr(input, "://")) snprintf(url, sizeof url, "%s", input);
    else snprintf(url, sizeof url, "https://%s", input);

    if (load_url(url)) {
        if (hn == HIST_MAX) {
            memmove(hist[0], hist[1], (HIST_MAX - 1) * URL_MAX);
            hn--;
        }
        snprintf(hist[hn++], URL_MAX, "%s", url);
    }
}

static int ask_url(char *out, size_t sz, const char *init) {
    SwkbdState s;
    swkbdInit(&s, SWKBD_TYPE_WESTERN, 2, (int)sz - 1);
    swkbdSetValidation(&s, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    swkbdSetHintText(&s, "URL (e.g. example.com)");
    if (init && *init) swkbdSetInitialText(&s, init);
    return swkbdInputText(&s, out, sz) == SWKBD_BUTTON_CONFIRM;
}

int main(void) {
    gfxInitDefault();
    consoleInit(GFX_TOP, &top);
    consoleInit(GFX_BOTTOM, &bot);

    if (R_FAILED(httpcInit(0x100000))) {
        consoleSelect(&top);
        printf("httpcInit failed. Press START.\n");
        while (aptMainLoop()) {
            hidScanInput();
            if (hidKeysDown() & KEY_START) break;
            present();
        }
        gfxExit();
        return 1;
    }

    set_page_text("3DS Browser v0.1\n\nPress A to enter a URL.\n\nNote: only ASCII text is shown in this version.");

    unsigned frame = 0;
    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), kh = hidKeysHeld();
        frame++;

        if (kd & KEY_START) break;

        if (kd & KEY_A) {
            char buf[URL_MAX] = "";
            if (ask_url(buf, sizeof buf, hn ? hist[hn - 1] : "https://")) go(buf);
        }
        if ((kd & KEY_B) && hn > 1) {
            hn--;
            char url[URL_MAX];
            snprintf(url, sizeof url, "%s", hist[hn - 1]);
            if (!load_url(url)) hn++; /* 失敗したら元の位置に戻す */
        }
        if ((kd & KEY_Y) && hn) {
            char url[URL_MAX];
            snprintf(url, sizeof url, "%s", hist[hn - 1]);
            load_url(url);
        }

        int old = scroll_y;
        if ((kh & KEY_DOWN) && ((kd & KEY_DOWN) || frame % 3 == 0)) scroll_y++;
        if ((kh & KEY_UP) && ((kd & KEY_UP) || frame % 3 == 0)) scroll_y--;
        if (kd & KEY_R) scroll_y += ROWS - 2;
        if (kd & KEY_L) scroll_y -= ROWS - 2;
        int maxs = nlines > ROWS ? nlines - ROWS : 0;
        if (scroll_y > maxs) scroll_y = maxs;
        if (scroll_y < 0) scroll_y = 0;
        if (scroll_y != old) dirty = 1;

        if (dirty) draw();
        present();
    }

    httpcExit();
    free(page.d);
    free(lines);
    gfxExit();
    return 0;
}
