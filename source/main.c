#include <3ds.h>
#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <malloc.h>
#include <sys/stat.h>
#include <curl/curl.h>
#include <webp/decode.h>
#define STBI_NO_STDIO
#include "stb_image.h"
#include "html.h"
#include "charset.h"

u32 __ctru_heap_size = 48 * 1024 * 1024;

#define W0 440.0f
#define CANVAS_W 400.0f
#define CANVAS_H 480.0f
#define BAR_H 40.0f
#define DEFAULT_ZOOM (320.0f / W0)
#define MAX_BODY (2 * 1024 * 1024)
#define MAX_IMG_BYTES (2 * 1024 * 1024)
#define MAX_PARALLEL_CAP 4
#define URL_MAX 1024
#define TITLE_MAX 128
#define HIST_MAX 32
#define SAVED_HIST_MAX 100
#define MAX_TABS 4
#define SOC_ALIGN      0x1000
#define SOC_BUFFERSIZE 0x100000

#define DATA_DIR  "sdmc:/3ds/3dsbrowser"
#define HIST_FILE "sdmc:/3ds/3dsbrowser/history.txt"
#define TABS_FILE "sdmc:/3ds/3dsbrowser/tabs.txt"

#define COL_BG    C2D_Color32(255, 255, 255, 255)
#define COL_TEXT  C2D_Color32(20, 20, 20, 255)
#define COL_LINK  C2D_Color32(0, 70, 200, 255)
#define COL_SELBG C2D_Color32(255, 235, 140, 255)
#define COL_BAR   C2D_Color32(150, 150, 150, 255)
#define COL_PH    C2D_Color32(225, 225, 225, 255)
#define COL_BORD  C2D_Color32(110, 110, 110, 255)
#define COL_FIELD C2D_Color32(255, 255, 255, 255)
#define COL_BTNBG C2D_Color32(228, 232, 240, 255)
#define COL_TB    C2D_Color32(55, 70, 110, 255)
#define COL_TBP   C2D_Color32(30, 40, 75, 255)
#define COL_TBTX  C2D_Color32(255, 255, 255, 255)
#define COL_DANGER C2D_Color32(185, 50, 50, 255)

/* ---------- 機種別ハードウェア上限設定 ---------- */
static bool is_new3ds = false;
static int max_tex_side = 256;
static size_t max_tex_total = 4 * 1024 * 1024;
static long long max_img_pixels = 1200000LL;
static int max_parallel_imgs = 1;
static int enable_images = 1;

/* ---------- グローバル ---------- */
static u32 *soc_buffer;
static CURL *g_curl;
static CURLM *g_curlm;
static C2D_Font font;
static C2D_TextBuf pageBuf, uiBuf, barBuf, measBuf, menuBuf;
static C3D_RenderTarget *topT, *botT;

static Doc doc;
static char cur_url[URL_MAX];
static char status[160];
static char last_img_err[96];

static float cpw[0x10000];
static float baseH = 30.0f;
static float S0 = 0.53f;
static float zoom = DEFAULT_ZOOM, panx, pany;
static int sel = -1;
static int show_bar = 1;
static int ui_dirty = 1;

/* ---------- メニュー・タブ・永続履歴 ---------- */
enum { MENU_NONE = 0, MENU_MAIN = 1, MENU_TABS = 2, MENU_HIST = 3, MENU_SETTINGS = 4 };
static int menu_mode = MENU_NONE;
static int hist_scroll = 0;

typedef struct {
    int used;
    char url[URL_MAX];
    char title[TITLE_MAX];
    float panx, pany, zoom;
} Tab;
static Tab tabs[MAX_TABS];
static int cur_tab = 0;

typedef struct {
    char url[URL_MAX];
    char title[TITLE_MAX];
} SavedHistItem;
static SavedHistItem saved_hist[SAVED_HIST_MAX];
static int n_saved_hist = 0;

/* ---------- レイアウト結果 ---------- */
enum { BK_TEXT, BK_IMG, BK_INPUT };
typedef struct { float x, y, w, h; int item, off, len; unsigned char kind; } Box;
typedef struct { int first, last; float y, h; } LLine;
static Box *boxes;  static int nboxes, boxcap;
static LLine *lls;  static int nll, llcap;
static float page_h;
static C2D_Text *btx;
static unsigned char *bpar;
static int *lfb;
static float *imgy;

static struct { float y, x, lineh, gap; int has, first, align, any; } L;

/* ---------- 画像 ---------- */
typedef struct {
    int st;
    int ow, oh;
    C3D_Tex tex;
    Tex3DS_SubTexture sub;
    C2D_Image im;
} ImgSt;
static ImgSt *ist;
static int nist;
static size_t tex_total;
static int need_relayout;
static int pending_msg_done;

typedef struct { Buf *out; size_t limit; } CurlWriteCtx;
typedef struct { char *ctype; size_t cts; } CurlHdrCtx;

typedef struct {
    int active;
    int img_idx;
    CURL *easy;
    struct curl_slist *hdrs;
    Buf raw;
    char ct[96];
    CurlWriteCtx wctx;
    CurlHdrCtx hctx;
} ImgSlot;
static ImgSlot slots[MAX_PARALLEL_CAP];

/* ---------- セッション内戻る/進む履歴 ---------- */
typedef struct { char url[URL_MAX]; float panx, pany, zoom; } Hist;
static Hist hist[HIST_MAX];
static int hcount, hpos = -1;

/* ---------- 文字 ---------- */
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

static float text_w(const char *s, int len, float sz) {
    float w = 0;
    for (int i = 0; i < len;) {
        int l;
        unsigned cp = utf8_dec(s + i, &l);
        w += cp_width(cp) * sz;
        i += l;
    }
    return w;
}

/* ---------- 永続履歴・タブセッション管理 (SDカード) ---------- */
static void ensure_data_dir(void) {
    mkdir("sdmc:/3ds", 0777);
    mkdir(DATA_DIR, 0777);
}

static void save_tabs_file(void) {
    ensure_data_dir();
    FILE *fp = fopen(TABS_FILE, "w");
    if (!fp) return;
    fprintf(fp, "%d\n", cur_tab);
    for (int i = 0; i < MAX_TABS; i++) {
        char clean_title[TITLE_MAX];
        snprintf(clean_title, sizeof clean_title, "%s", tabs[i].title[0] ? tabs[i].title : "新しいタブ");
        for (char *p = clean_title; *p; p++) {
            if (*p == '\t' || *p == '\r' || *p == '\n') *p = ' ';
        }
        fprintf(fp, "%d\t%.2f\t%.2f\t%.4f\t%s\t%s\n",
                tabs[i].used, tabs[i].panx, tabs[i].pany,
                tabs[i].zoom > 0.1f ? tabs[i].zoom : DEFAULT_ZOOM,
                clean_title, tabs[i].url);
    }
    fclose(fp);
}

static int load_tabs_file(void) {
    ensure_data_dir();
    FILE *fp = fopen(TABS_FILE, "r");
    if (!fp) return 0;

    char line[URL_MAX + TITLE_MAX + 64];
    if (!fgets(line, sizeof line, fp)) {
        fclose(fp);
        return 0;
    }
    int saved_cur = atoi(line);
    if (saved_cur < 0 || saved_cur >= MAX_TABS) saved_cur = 0;

    int any_used = 0;
    for (int i = 0; i < MAX_TABS; i++) {
        memset(&tabs[i], 0, sizeof tabs[i]);
        tabs[i].zoom = DEFAULT_ZOOM;
        if (!fgets(line, sizeof line, fp)) continue;
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;

        char *p1 = strchr(line, '\t');
        if (!p1) continue;
        *p1++ = 0;
        char *p2 = strchr(p1, '\t');
        if (!p2) continue;
        *p2++ = 0;
        char *p3 = strchr(p2, '\t');
        if (!p3) continue;
        *p3++ = 0;
        char *p4 = strchr(p3, '\t');
        if (!p4) continue;
        *p4++ = 0;
        char *p5 = strchr(p4, '\t');
        if (!p5) continue;
        *p5++ = 0;

        tabs[i].used = atoi(line) ? 1 : 0;
        tabs[i].panx = (float)atof(p1);
        tabs[i].pany = (float)atof(p2);
        tabs[i].zoom = (float)atof(p3);
        if (tabs[i].zoom < 0.1f || tabs[i].zoom > 5.0f) tabs[i].zoom = DEFAULT_ZOOM;
        snprintf(tabs[i].title, TITLE_MAX, "%s", p4);
        snprintf(tabs[i].url, URL_MAX, "%s", p5);
        if (tabs[i].used) any_used = 1;
    }
    fclose(fp);

    if (!any_used) return 0;
    if (!tabs[saved_cur].used) {
        for (int i = 0; i < MAX_TABS; i++) {
            if (tabs[i].used) { saved_cur = i; break; }
        }
    }
    cur_tab = saved_cur;
    return 1;
}

static void save_history_file(void) {
    ensure_data_dir();
    FILE *fp = fopen(HIST_FILE, "w");
    if (!fp) return;
    for (int i = 0; i < n_saved_hist; i++) {
        fprintf(fp, "%s\t%s\n", saved_hist[i].title, saved_hist[i].url);
    }
    fclose(fp);
}

static void load_history_file(void) {
    ensure_data_dir();
    n_saved_hist = 0;
    FILE *fp = fopen(HIST_FILE, "r");
    if (!fp) {
        fp = fopen(HIST_FILE, "w");
        if (fp) fclose(fp);
        return;
    }
    char line[URL_MAX + TITLE_MAX + 8];
    while (fgets(line, sizeof line, fp) && n_saved_hist < SAVED_HIST_MAX) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        const char *t = line;
        const char *u = tab + 1;
        if (!u[0]) continue;
        snprintf(saved_hist[n_saved_hist].title, TITLE_MAX, "%s", t[0] ? t : u);
        snprintf(saved_hist[n_saved_hist].url, URL_MAX, "%s", u);
        n_saved_hist++;
    }
    fclose(fp);
}

static void record_saved_history(const char *url, const char *title) {
    if (!url || !url[0] || strncmp(url, "http://localhost", 16) == 0) return;

    char clean_title[TITLE_MAX];
    snprintf(clean_title, sizeof clean_title, "%s", (title && title[0]) ? title : url);
    for (char *p = clean_title; *p; p++) {
        if (*p == '\t' || *p == '\r' || *p == '\n') *p = ' ';
    }

    int found = -1;
    for (int i = 0; i < n_saved_hist; i++) {
        if (strcmp(saved_hist[i].url, url) == 0) { found = i; break; }
    }
    if (found >= 0) {
        memmove(&saved_hist[1], &saved_hist[0], (size_t)found * sizeof(SavedHistItem));
    } else {
        int move_cnt = n_saved_hist < SAVED_HIST_MAX ? n_saved_hist : SAVED_HIST_MAX - 1;
        if (move_cnt > 0)
            memmove(&saved_hist[1], &saved_hist[0], (size_t)move_cnt * sizeof(SavedHistItem));
        if (n_saved_hist < SAVED_HIST_MAX) n_saved_hist++;
    }
    snprintf(saved_hist[0].url, URL_MAX, "%s", url);
    snprintf(saved_hist[0].title, TITLE_MAX, "%s", clean_title);
    save_history_file();
}

static void clear_saved_history(void) {
    n_saved_hist = 0;
    hist_scroll = 0;
    save_history_file();
    snprintf(status, sizeof status, "履歴をすべて削除しました");
    ui_dirty = 1;
}

/* ---------- レイアウト ---------- */
static Box *add_box(float x, float w, float h, int item, int off, int len, int kind) {
    if (nboxes >= boxcap) {
        int nc = boxcap ? boxcap * 2 : 1024;
        Box *t = realloc(boxes, (size_t)nc * sizeof(Box));
        if (!t) return NULL;
        boxes = t; boxcap = nc;
    }
    Box *b = &boxes[nboxes++];
    b->x = x; b->y = 0; b->w = w; b->h = h;
    b->item = item; b->off = off; b->len = len; b->kind = (unsigned char)kind;
    if (kind == BK_TEXT) h += 2.0f;
    if (h > L.lineh) L.lineh = h;
    return b;
}

static void start_line(int align) {
    L.has = 1; L.x = 0; L.lineh = 0; L.first = nboxes; L.align = align;
    if (L.gap > 0 && L.any) L.y += L.gap;
    L.gap = 0;
}

static void finish_line(void) {
    if (!L.has) return;
    if (nboxes > L.first) {
        Box *lb = &boxes[nboxes - 1];
        if (lb->kind == BK_TEXT && lb->len > 0 && doc.text.d[lb->off + lb->len - 1] == ' ') {
            lb->len--;
            lb->w -= cp_width(' ') * S0 * doc.items[lb->item].size;
            if (lb->w < 0) lb->w = 0;
        }
        float used = 0;
        for (int i = L.first; i < nboxes; i++)
            if (boxes[i].x + boxes[i].w > used) used = boxes[i].x + boxes[i].w;
        float shift = L.align == 1 ? (W0 - used) / 2 : L.align == 2 ? W0 - used : 0;
        if (shift < 0) shift = 0;
        for (int i = L.first; i < nboxes; i++) {
            boxes[i].x += shift;
            boxes[i].y = L.y + (L.lineh - boxes[i].h) / 2;
        }
    }
    if (L.lineh <= 0) L.lineh = baseH * S0 + 2.0f;
    if (nll >= llcap) {
        int nc = llcap ? llcap * 2 : 256;
        LLine *t = realloc(lls, (size_t)nc * sizeof(LLine));
        if (!t) { L.has = 0; return; }
        lls = t; llcap = nc;
    }
    lls[nll].first = L.first; lls[nll].last = nboxes; lls[nll].y = L.y; lls[nll].h = L.lineh;
    nll++;
    L.y += L.lineh;
    L.has = 0;
    L.any = 1;
}

static void place_text(int idx, int off, int len) {
    const Item *it = &doc.items[idx];
    float sz = S0 * it->size;
    const char *t = doc.text.d;
    int i = off, end = off + len;
    while (i < end) {
        if (!L.has) start_line(it->align);
        int fs = i, j = i, bvalid = 0, bend = 0, bnext = 0, cut = -1, nexti = -1;
        float fx = L.x;
        while (j < end) {
            int l;
            unsigned cp = utf8_dec(t + j, &l);
            float w = cp_width(cp) * sz;
            if (cp == ' ' && L.x == 0 && j == fs) { j += l; i = j; fs = j; fx = L.x; continue; }
            if (L.x + w > W0 + 0.01f && (j > fs || L.x > 0)) {
                if (bvalid && bend > fs) { cut = bend; nexti = bnext; }
                else if (fx > 0) { cut = fs; nexti = fs; }
                else if (j > fs) { cut = j; nexti = j; }
                else { cut = fs; nexti = fs; }
                break;
            }
            L.x += w;
            if (cp == ' ') { bvalid = 1; bend = j; bnext = j + l; }
            else if (cp >= 0x3000) { bvalid = 1; bend = j + l; bnext = j + l; }
            j += l;
        }
        int overflow = cut >= 0;
        if (!overflow) { cut = j; nexti = j; }
        if (cut > fs) {
            float w = text_w(t + fs, cut - fs, sz);
            add_box(fx, w, baseH * sz, idx, fs, cut - fs, BK_TEXT);
            L.x = fx + w;
        } else L.x = fx;
        i = nexti;
        if (overflow) finish_line();
        if (!overflow && j >= end) break;
    }
}

static void img_size(int ii, float *dw, float *dh) {
    const Img *im = &doc.imgs[ii];
    const ImgSt *s = &ist[ii];
    float w, h;
    if (s->st == 1) {
        float ow = (float)s->ow, oh = (float)s->oh;
        if (im->w > 0 && im->h > 0) { w = (float)im->w; h = (float)im->h; }
        else if (im->w > 0) { w = (float)im->w; h = w * oh / ow; }
        else if (im->h > 0) { h = (float)im->h; w = h * ow / oh; }
        else { w = ow; h = oh; }
    } else {
        w = im->w > 0 ? (float)im->w : 32.0f;
        h = im->h > 0 ? (float)im->h : 32.0f;
    }
    if (w > W0) { h = h * W0 / w; w = W0; }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *dw = w; *dh = h;
}

static void place_img(int idx) {
    const Item *it = &doc.items[idx];
    int ii = it->a;
    if (!enable_images || ist[ii].st == 2) {
        if (doc.imgs[ii].alt_len > 0) place_text(idx, doc.imgs[ii].alt_off, doc.imgs[ii].alt_len);
        return;
    }
    float dw, dh;
    img_size(ii, &dw, &dh);
    if (!L.has) start_line(it->align);
    if (L.x > 0 && L.x + dw > W0) { finish_line(); start_line(it->align); }
    add_box(L.x, dw, dh, idx, 0, 0, BK_IMG);
    L.x += dw + 2.0f;
}

static void place_input(int idx) {
    const Item *it = &doc.items[idx];
    const Input *in = &doc.inputs[it->a];
    float sz = S0;
    float w, h = baseH * sz + 10.0f;
    if (in->type == 'T' || in->type == 'P') {
        int n = in->size > 0 ? in->size : 20;
        w = n * cp_width('0') * sz + 12.0f;
        if (w < 70) w = 70;
        if (w > W0 - 4) w = W0 - 4;
    } else {
        const char *v = in->value ? in->value : "";
        w = text_w(v, (int)strlen(v), sz) + 22.0f;
        if (w > W0 - 4) w = W0 - 4;
    }
    if (!L.has) start_line(it->align);
    if (L.x > 0 && L.x + w > W0) { finish_line(); start_line(it->align); }
    add_box(L.x, w, h, idx, 0, 0, BK_INPUT);
    L.x += w + 4.0f;
}

static void layout(void) {
    nboxes = 0; nll = 0;
    memset(&L, 0, sizeof L);
    for (int i = 0; i < doc.nitems; i++) {
        const Item *it = &doc.items[i];
        switch (it->type) {
        case IT_TEXT: place_text(i, it->a, it->b); break;
        case IT_IMG:  place_img(i); break;
        case IT_INPUT: place_input(i); break;
        case IT_BREAK:
            if (it->a == 1) {
                if (L.has) finish_line();
                else {
                    if (L.gap > 0 && L.any) { L.y += L.gap; L.gap = 0; }
                    L.y += baseH * S0 * it->size + 2.0f;
                    L.any = 1;
                }
            } else {
                if (L.has) finish_line();
                float g = (float)it->b * baseH * S0 * 0.7f;
                if (g > L.gap) L.gap = g;
            }
            break;
        }
    }
    finish_line();
    page_h = L.y;

    free(btx); free(bpar); free(lfb);
    btx = calloc((size_t)(nboxes ? nboxes : 1), sizeof(C2D_Text));
    bpar = calloc((size_t)(nboxes ? nboxes : 1), 1);
    lfb = malloc((size_t)(doc.nlinks ? doc.nlinks : 1) * sizeof(int));
    for (int i = 0; i < doc.nlinks; i++) lfb[i] = -1;
    for (int b = 0; b < nboxes; b++) {
        int lk = doc.items[boxes[b].item].link;
        if (lk >= 0 && lk < doc.nlinks && lfb[lk] < 0) lfb[lk] = b;
    }
    free(imgy);
    imgy = malloc((size_t)(doc.nimgs ? doc.nimgs : 1) * sizeof(float));
    for (int i = 0; i < doc.nimgs; i++) imgy[i] = -1.0f;
    for (int b = 0; b < nboxes; b++) {
        const Item *it = &doc.items[boxes[b].item];
        if (it->type == IT_IMG && imgy[it->a] < 0) imgy[it->a] = boxes[b].y;
    }
    C2D_TextBufClear(pageBuf);
}

static void relayout_keep(void) {
    int aitem = -1;
    float adel = 0;
    if (nll > 0 && pany > 0) {
        float wy = pany / zoom;
        int lo = 0, hi = nll - 1, ans = 0;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (lls[mid].y <= wy) { ans = mid; lo = mid + 1; } else hi = mid - 1;
        }
        if (lls[ans].last > lls[ans].first) {
            aitem = boxes[lls[ans].first].item;
            adel = wy - lls[ans].y;
        }
    }
    layout();
    if (aitem >= 0) {
        for (int b = 0; b < nboxes; b++)
            if (boxes[b].item == aitem) { pany = (boxes[b].y + adel) * zoom; break; }
    }
}

/* ---------- 表示位置 ---------- */
static float origin_x(void) {
    float cw = W0 * zoom;
    return cw < CANVAS_W ? (CANVAS_W - cw) / 2 : -panx;
}

static void clamp_pan(void) {
    float cw = W0 * zoom, ch = (page_h + BAR_H + 4) * zoom;
    float maxx = cw > CANVAS_W ? cw - CANVAS_W : 0;
    float maxy = ch > CANVAS_H ? ch - CANVAS_H : 0;
    if (panx > maxx) panx = maxx;
    if (panx < 0) panx = 0;
    if (pany > maxy) pany = maxy;
    if (pany < 0) pany = 0;
}

static void set_zoom(float nz) {
    if (nz < 0.3f) nz = 0.3f;
    if (nz > 4.0f) nz = 4.0f;
    float wcx = (CANVAS_W / 2 - origin_x()) / zoom;
    float wcy = (pany + CANVAS_H / 2) / zoom;
    zoom = nz;
    panx = wcx * zoom - CANVAS_W / 2;
    pany = wcy * zoom - CANVAS_H / 2;
    clamp_pan();
}

static int line_at(float wy) {
    int lo = 0, hi = nll - 1, ans = nll;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (lls[mid].y + lls[mid].h >= wy) { ans = mid; hi = mid - 1; } else lo = mid + 1;
    }
    return ans;
}

static int hit_box(float cx, float cy) {
    float wx = (cx - origin_x()) / zoom, wy = (cy + pany) / zoom;
    float m = 5.0f / zoom + 2.0f;
    for (int l = line_at(wy - m); l < nll && lls[l].y <= wy + m; l++) {
        for (int b = lls[l].first; b < lls[l].last; b++) {
            const Box *bx = &boxes[b];
            const Item *it = &doc.items[bx->item];
            if (!(it->link >= 0 || bx->kind == BK_INPUT)) continue;
            if (wx >= bx->x - m && wx <= bx->x + bx->w + m && wy >= bx->y - m && wy <= bx->y + bx->h + m) return b;
        }
    }
    return -1;
}

static void focus_box(int b) {
    const Box *bx = &boxes[b];
    float cy = (bx->y + bx->h / 2) * zoom;
    float top = bx->y * zoom, bot = (bx->y + bx->h) * zoom;
    if (top - pany < 24 || bot - pany > CANVAS_H - BAR_H - 20) pany = cy - (CANVAS_H - BAR_H) / 2;
    float cx = (bx->x + bx->w / 2) * zoom;
    if (W0 * zoom > CANVAS_W) {
        float l = bx->x * zoom - panx, r = (bx->x + bx->w) * zoom - panx;
        if (l < 10 || r > CANVAS_W - 10) panx = cx - CANVAS_W / 2;
    }
    clamp_pan();
}

/* ---------- 通信 ---------- */
static char post_store[8192] __attribute__((aligned(4)));
static int engine;

typedef struct { const char *name, *label, *url; } Engine;
static const Engine engines[] = {
    {"DuckDuckGo",   "DDG",   "https://html.duckduckgo.com/html/?q="},
    {"Yahoo! JAPAN", "Yahoo", "https://search.yahoo.co.jp/search?p="},
    {"Bing",         "Bing",  "https://www.bing.com/search?q="},
    {"Brave",        "Brave", "https://search.brave.com/search?q="},
    {"Mojeek",       "MJK",   "https://www.mojeek.com/search?q="},
};
#define N_ENGINES ((int)(sizeof engines / sizeof engines[0]))

static size_t on_curl_body(void *ptr, size_t size, size_t nmemb, void *userdata) {
    size_t n = size * nmemb;
    CurlWriteCtx *c = (CurlWriteCtx *)userdata;
    if (c->out->n + n > c->limit) {
        size_t take = c->limit > c->out->n ? c->limit - c->out->n : 0;
        if (take > 0) buf_add(c->out, (const char *)ptr, take);
        return 0;
    }
    buf_add(c->out, (const char *)ptr, n);
    return n;
}

static size_t on_curl_header(char *buffer, size_t size, size_t nitems, void *userdata) {
    size_t total = size * nitems;
    CurlHdrCtx *c = (CurlHdrCtx *)userdata;
    if (total >= 5 && strncmp(buffer, "HTTP/", 5) == 0) c->ctype[0] = 0;
    if (total > 13 && strncasecmp(buffer, "Content-Type:", 13) == 0) {
        const char *v = buffer + 13;
        size_t rem = total - 13;
        while (rem > 0 && (*v == ' ' || *v == '\t')) { v++; rem--; }
        while (rem > 0 && (v[rem - 1] == '\r' || v[rem - 1] == '\n' || v[rem - 1] == ' ')) rem--;
        if (rem >= c->cts) rem = c->cts - 1;
        memcpy(c->ctype, v, rem);
        c->ctype[rem] = 0;
    }
    return total;
}

static int fetch(const char *url0, const char *post, size_t limit, Buf *out,
                 char *ctype, size_t cts, char *finalurl, size_t fsz, long *out_code) {
    ctype[0] = 0;
    if (out_code) *out_code = 0;
    if (!g_curl) g_curl = curl_easy_init();
    if (!g_curl) { snprintf(status, sizeof status, "curl初期化失敗"); return 0; }
    curl_easy_reset(g_curl);

    CurlWriteCtx wctx = { out, limit };
    CurlHdrCtx hctx = { ctype, cts };
    struct curl_slist *hdrs = curl_slist_append(NULL, "Accept-Language: ja,en-US;q=0.9,en;q=0.8");

    curl_easy_setopt(g_curl, CURLOPT_URL, url0);
    curl_easy_setopt(g_curl, CURLOPT_USERAGENT, "Mozilla/5.0 (Linux; Android 10) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Mobile Safari/537.36");
    curl_easy_setopt(g_curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(g_curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(g_curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(g_curl, CURLOPT_TIMEOUT, 25L);
    curl_easy_setopt(g_curl, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(g_curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(g_curl, CURLOPT_SSL_ENABLE_ALPN, 0L);
    curl_easy_setopt(g_curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(g_curl, CURLOPT_COOKIEFILE, "");
    curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, on_curl_body);
    curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(g_curl, CURLOPT_HEADERFUNCTION, on_curl_header);
    curl_easy_setopt(g_curl, CURLOPT_HEADERDATA, &hctx);
    if (post) {
        curl_easy_setopt(g_curl, CURLOPT_POST, 1L);
        curl_easy_setopt(g_curl, CURLOPT_POSTFIELDS, post);
    }

    CURLcode res = curl_easy_perform(g_curl);
    long code = 0;
    char *eff = NULL;
    curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(g_curl, CURLINFO_EFFECTIVE_URL, &eff);
    snprintf(finalurl, fsz, "%s", eff ? eff : url0);
    if (out_code) *out_code = code;
    curl_slist_free_all(hdrs);

    if (res != CURLE_OK && !(res == CURLE_WRITE_ERROR && out->n >= limit)) {
        snprintf(status, sizeof status, "curl失敗(%d): %s", (int)res, curl_easy_strerror(res));
        return 0;
    }
    snprintf(status, sizeof status, "HTTP %ld / %u bytes", code, (unsigned)out->n);
    return 1;
}

/* ---------- 画像の並列先読み・VRAM管理 ---------- */
static void cleanup_slot(int s) {
    if (!slots[s].active) return;
    if (g_curlm && slots[s].easy) curl_multi_remove_handle(g_curlm, slots[s].easy);
    if (slots[s].easy) { curl_easy_cleanup(slots[s].easy); slots[s].easy = NULL; }
    if (slots[s].hdrs) { curl_slist_free_all(slots[s].hdrs); slots[s].hdrs = NULL; }
    free(slots[s].raw.d);
    memset(&slots[s], 0, sizeof slots[s]);
}

static void pause_all_image_slots(void) {
    for (int s = 0; s < MAX_PARALLEL_CAP; s++) {
        if (slots[s].active) {
            int idx = slots[s].img_idx;
            if (ist && idx >= 0 && idx < nist && ist[idx].st == 3) ist[idx].st = 0;
            cleanup_slot(s);
        }
    }
}

static void free_images(void) {
    for (int s = 0; s < MAX_PARALLEL_CAP; s++) cleanup_slot(s);
    for (int i = 0; i < nist; i++)
        if (ist[i].st == 1) C3D_TexDelete(&ist[i].tex);
    free(ist);
    ist = NULL; nist = 0; tex_total = 0;
}

static unsigned pow2_ge(unsigned v) {
    unsigned p = 8;
    while (p < v) p <<= 1;
    return p;
}

static unsigned char *downscale(const unsigned char *src, int w, int h, int nw, int nh) {
    unsigned char *dst = malloc((size_t)nw * nh * 4);
    if (!dst) return NULL;
    for (int y = 0; y < nh; y++) {
        int y0 = (int)((long long)y * h / nh), y1 = (int)((long long)(y + 1) * h / nh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < nw; x++) {
            int x0 = (int)((long long)x * w / nw), x1 = (int)((long long)(x + 1) * w / nw);
            if (x1 <= x0) x1 = x0 + 1;
            unsigned r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1 && yy < h; yy++)
                for (int xx = x0; xx < x1 && xx < w; xx++) {
                    const unsigned char *p = src + ((size_t)yy * w + xx) * 4;
                    r += p[0]; g += p[1]; b += p[2]; a += p[3]; n++;
                }
            if (!n) n = 1;
            unsigned char *o = dst + ((size_t)y * nw + x) * 4;
            o[0] = (unsigned char)(r / n); o[1] = (unsigned char)(g / n);
            o[2] = (unsigned char)(b / n); o[3] = (unsigned char)(a / n);
        }
    }
    return dst;
}

static int has_ext(const char *url, const char *ext) {
    const char *q = strpbrk(url, "?#");
    size_t l = q ? (size_t)(q - url) : strlen(url);
    size_t el = strlen(ext);
    return l >= el && strncasecmp(url + l - el, ext, el) == 0;
}

static int is_webp_data(const unsigned char *d, size_t n) {
    return n >= 12 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0;
}

static void swizzle_rgba5551(const unsigned char *px, int nw, int nh, C3D_Tex *tex) {
    unsigned tw = tex->width, th = tex->height;
    u16 *dst = (u16 *)tex->data;
    memset(dst, 0, (size_t)tw * th * 2);
    for (int y = 0; y < nh; y++) {
        unsigned r = (unsigned)y;
        for (int x = 0; x < nw; x++) {
            const unsigned char *p = px + ((size_t)y * nw + x) * 4;
            unsigned xi = (unsigned)x;
            unsigned m = (xi & 1) | ((r & 1) << 1) | ((xi & 2) << 1) | ((r & 2) << 2) |
                         ((xi & 4) << 2) | ((r & 4) << 3);
            u16 r5 = (u16)(p[0] >> 3);
            u16 g5 = (u16)(p[1] >> 3);
            u16 b5 = (u16)(p[2] >> 3);
            u16 a1 = (p[3] >= 128) ? 1 : 0;
            dst[(((r >> 3) * (tw >> 3) + (xi >> 3)) << 6) + m] =
                (u16)((r5 << 11) | (g5 << 6) | (b5 << 1) | a1);
        }
    }
}

static void evict_far_images(size_t need_bytes) {
    float cy = pany + CANVAS_H * 0.5f;
    while (tex_total + need_bytes > max_tex_total) {
        int far_idx = -1;
        float far_dist = 0.0f;

        for (int i = 0; i < nist; i++) {
            if (ist[i].st != 1) continue;
            float y = imgy && imgy[i] >= 0 ? imgy[i] * zoom : 0.0f;
            float d = fabsf(y - cy);
            if (d > CANVAS_H * 0.8f && d > far_dist) {
                far_dist = d;
                far_idx = i;
            }
        }
        if (far_idx < 0) break;

        size_t freed = (size_t)ist[far_idx].tex.width * ist[far_idx].tex.height * 2;
        C3D_TexDelete(&ist[far_idx].tex);
        ist[far_idx].st = 0;
        if (tex_total >= freed) tex_total -= freed;
        else tex_total = 0;
    }
}

static void decode_downloaded_image(int i, Buf *raw, const char *ct, long code) {
    ImgSt *s = &ist[i];
    s->st = 2;

    if (code >= 400 || !raw->d || raw->n < 16) {
        snprintf(last_img_err, sizeof last_img_err, "HTTP %ld (%uB)", code, (unsigned)raw->n);
        return;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char *px = NULL;
    int is_webp = is_webp_data((const unsigned char *)raw->d, raw->n);

    if (is_webp) {
        if (!WebPGetInfo((const uint8_t *)raw->d, raw->n, &w, &h) ||
            w <= 0 || h <= 0 || (long long)w * h > max_img_pixels) {
            snprintf(last_img_err, sizeof last_img_err, "WebP不正(%dx%d)", w, h);
            return;
        }
        px = WebPDecodeRGBA((const uint8_t *)raw->d, raw->n, &w, &h);
        if (!px) {
            snprintf(last_img_err, sizeof last_img_err, "WebPデコード失敗");
            return;
        }
    } else {
        if (!stbi_info_from_memory((const unsigned char *)raw->d, (int)raw->n, &w, &h, &comp) ||
            w <= 0 || h <= 0 || (long long)w * h > max_img_pixels) {
            snprintf(last_img_err, sizeof last_img_err, "%.24s(%.24s)", stbi_failure_reason(), ct);
            return;
        }
        px = stbi_load_from_memory((const unsigned char *)raw->d, (int)raw->n, &w, &h, &comp, 4);
        if (!px) {
            snprintf(last_img_err, sizeof last_img_err, "デコード失敗");
            return;
        }
    }

    int nw = w, nh = h;
    unsigned char *use = px;
    unsigned char *scaled = NULL;
    if (nw > max_tex_side || nh > max_tex_side) {
        float f = (float)max_tex_side / (float)(nw > nh ? nw : nh);
        nw = (int)(w * f); nh = (int)(h * f);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        scaled = downscale(px, w, h, nw, nh);
        if (is_webp) WebPFree(px); else stbi_image_free(px);
        px = NULL;
        if (!scaled) {
            snprintf(last_img_err, sizeof last_img_err, "縮小メモリ不足");
            return;
        }
        use = scaled;
    }

    unsigned tw = pow2_ge((unsigned)nw), th = pow2_ge((unsigned)nh);
    size_t need_bytes = (size_t)tw * th * 2;
    evict_far_images(need_bytes);

    if (tex_total + need_bytes > max_tex_total || !C3D_TexInit(&s->tex, (u16)tw, (u16)th, GPU_RGBA5551)) {
        snprintf(last_img_err, sizeof last_img_err, "VRAM上限(%ux%u)", tw, th);
        free(scaled);
        if (px) { if (is_webp) WebPFree(px); else stbi_image_free(px); }
        return;
    }
    swizzle_rgba5551(use, nw, nh, &s->tex);
    free(scaled);
    if (px) { if (is_webp) WebPFree(px); else stbi_image_free(px); }

    GSPGPU_FlushDataCache(s->tex.data, s->tex.size);
    C3D_TexSetFilter(&s->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&s->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    s->sub.width = (u16)nw;
    s->sub.height = (u16)nh;
    s->sub.left = 0.0f;
    s->sub.top = 1.0f;
    s->sub.right = (float)nw / (float)tw;
    s->sub.bottom = 1.0f - (float)nh / (float)th;
    s->im.tex = &s->tex;
    s->im.subtex = &s->sub;
    s->ow = w; s->oh = h;
    s->st = 1;
    tex_total += need_bytes;
}

static int pick_next_prefetch_image(void) {
    if (!enable_images) return -1;
    float view_top = pany - CANVAS_H * 0.5f;
    float view_bot = pany + CANVAS_H * 2.5f;
    int best = -1;
    float best_score = 0.0f;

    for (int i = 0; i < nist; i++) {
        if (ist[i].st != 0) continue;
        if (has_ext(doc.imgs[i].url, ".svg")) {
            ist[i].st = 2;
            continue;
        }
        float y = imgy && imgy[i] >= 0 ? imgy[i] * zoom : 0.0f;
        if (y < view_top || y > view_bot) continue;

        float score = (y >= pany && y <= pany + CANVAS_H) ? (y - pany) : (CANVAS_H + fabsf(y - pany));
        if (best < 0 || score < best_score) {
            best = i;
            best_score = score;
        }
    }
    return best;
}

static int start_image_slot(int s, int img_idx) {
    if (!g_curlm) g_curlm = curl_multi_init();
    if (!g_curlm) return 0;

    CURL *eh = curl_easy_init();
    if (!eh) return 0;

    memset(&slots[s], 0, sizeof slots[s]);
    slots[s].active = 1;
    slots[s].img_idx = img_idx;
    slots[s].easy = eh;
    slots[s].wctx.out = &slots[s].raw;
    slots[s].wctx.limit = MAX_IMG_BYTES;
    slots[s].hctx.ctype = slots[s].ct;
    slots[s].hctx.cts = sizeof slots[s].ct;

    slots[s].hdrs = curl_slist_append(NULL, "Accept-Language: ja,en-US;q=0.9,en;q=0.8");
    slots[s].hdrs = curl_slist_append(slots[s].hdrs, "Accept: image/webp,image/png,image/jpeg,image/gif,*/*;q=0.8");

    curl_easy_setopt(eh, CURLOPT_URL, doc.imgs[img_idx].url);
    curl_easy_setopt(eh, CURLOPT_USERAGENT, "Mozilla/5.0 (Linux; Android 10) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Mobile Safari/537.36");
    curl_easy_setopt(eh, CURLOPT_HTTPHEADER, slots[s].hdrs);
    curl_easy_setopt(eh, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(eh, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(eh, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(eh, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(eh, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(eh, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(eh, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(eh, CURLOPT_SSL_ENABLE_ALPN, 0L);
    curl_easy_setopt(eh, CURLOPT_ACCEPT_ENCODING, "");
    if (cur_url[0]) curl_easy_setopt(eh, CURLOPT_REFERER, cur_url);
    curl_easy_setopt(eh, CURLOPT_WRITEFUNCTION, on_curl_body);
    curl_easy_setopt(eh, CURLOPT_WRITEDATA, &slots[s].wctx);
    curl_easy_setopt(eh, CURLOPT_HEADERFUNCTION, on_curl_header);
    curl_easy_setopt(eh, CURLOPT_HEADERDATA, &slots[s].hctx);

    curl_multi_add_handle(g_curlm, eh);
    ist[img_idx].st = 3;
    return 1;
}

static void pump_images(void) {
    if (!enable_images) return;
    if (nist <= 0) {
        if (!pending_msg_done && cur_url[0]) {
            pending_msg_done = 1;
            snprintf(status, sizeof status, "%s [HTML内画像: 0件]", doc.title[0] ? doc.title : "読込完了");
            ui_dirty = 1;
        }
        return;
    }

    int active_cnt = 0;
    for (int s = 0; s < max_parallel_imgs; s++) {
        if (!slots[s].active) {
            int next = pick_next_prefetch_image();
            if (next >= 0) start_image_slot(s, next);
        }
        if (slots[s].active) active_cnt++;
    }

    if (active_cnt > 0 && g_curlm) {
        int running = 0;
        curl_multi_perform(g_curlm, &running);

        CURLMsg *msg;
        int msgs_left = 0;
        while ((msg = curl_multi_info_read(g_curlm, &msgs_left))) {
            if (msg->msg != CURLMSG_DONE) continue;
            CURL *eh = msg->easy_handle;
            int s = -1;
            for (int k = 0; k < max_parallel_imgs; k++) {
                if (slots[k].active && slots[k].easy == eh) { s = k; break; }
            }
            if (s < 0) continue;

            int idx = slots[s].img_idx;
            long code = 0;
            curl_easy_getinfo(eh, CURLINFO_RESPONSE_CODE, &code);
            CURLcode res = msg->data.result;

            if (res == CURLE_OK || (res == CURLE_WRITE_ERROR && slots[s].raw.n >= MAX_IMG_BYTES)) {
                decode_downloaded_image(idx, &slots[s].raw, slots[s].ct, code);
            } else {
                ist[idx].st = 2;
                snprintf(last_img_err, sizeof last_img_err, "curl(%d)", (int)res);
            }
            cleanup_slot(s);
            need_relayout = 1;
        }
    }

    int done = 0, failed = 0, inflight = 0;
    for (int i = 0; i < nist; i++) {
        if (ist[i].st == 1) done++;
        else if (ist[i].st == 2) failed++;
        else if (ist[i].st == 3) inflight++;
    }

    if (inflight > 0) {
        pending_msg_done = 0;
        snprintf(status, sizeof status, "[T%d/%s] 読込 %d/%d (失敗%d)",
                 cur_tab + 1, is_new3ds ? "N3DS" : "O3DS", done, nist, failed);
        ui_dirty = 1;
    } else if (!pending_msg_done) {
        pending_msg_done = 1;
        if (failed > 0 && last_img_err[0])
            snprintf(status, sizeof status, "画像 %d表示/%d失敗 [%s]", done, failed, last_img_err);
        else
            snprintf(status, sizeof status, "画像 %d枚表示 / 全%d枚", done, nist);
        ui_dirty = 1;
    }
}

/* ---------- ページ・タブ管理 ---------- */
static int has_ci(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, l) == 0) return 1;
    return 0;
}

static void sync_cur_tab_state(void) {
    tabs[cur_tab].used = 1;
    snprintf(tabs[cur_tab].url, URL_MAX, "%s", cur_url);
    snprintf(tabs[cur_tab].title, TITLE_MAX, "%s", doc.title[0] ? doc.title : (cur_url[0] ? cur_url : "新しいタブ"));
    tabs[cur_tab].panx = panx;
    tabs[cur_tab].pany = pany;
    tabs[cur_tab].zoom = zoom;
    save_tabs_file();
}

static void install_doc(Doc *nd, const char *url) {
    free_images();
    doc_free(&doc);
    doc = *nd;
    snprintf(cur_url, sizeof cur_url, "%s", url);
    nist = doc.nimgs;
    pending_msg_done = 0;
    last_img_err[0] = 0;
    ist = calloc((size_t)(nist ? nist : 1), sizeof(ImgSt));
    sel = -1;
    layout();
    sync_cur_tab_state();
    ui_dirty = 1;
}

static void show_welcome_page(void) {
    char welcome[860];
    snprintf(welcome, sizeof welcome,
        "<h2>3DS Browser v1.2 (%s)</h2>"
        "<p><b>操作方法:</b> 下画面の上端から下スワイプでURL入力窓が開きます。右下の「≡」からタブ切替・SDカード履歴・設定を開けます。</p>"
        "<p>スライドパッド / 下画面ドラッグ: スクロール<br>"
        "十字キー / ZL・ZR: リンク選択、Aで開く<br>"
        "L / R: 縮小 / 拡大 | X: URL入力 | B: 戻る | Y: 更新<br>"
        "前回開いていたタブは自動保存され、次回起動時に復元されます。</p>",
        is_new3ds ? "New 3DS 高画質1024px" : "Old 3DS 省メモリ256px");
    Doc nd;
    doc_init(&nd);
    doc_parse(&nd, welcome, "http://localhost/");
    install_doc(&nd, "");
    zoom = DEFAULT_ZOOM;
    panx = 0; pany = 0;
    clamp_pan();
    sync_cur_tab_state();
}

static void default_view(void) {
    zoom = DEFAULT_ZOOM;
    panx = 0; pany = 0;
    clamp_pan();
}

static void draw_frame(void);

static int load_page(const char *url, const char *post, int keep_view) {
    snprintf(status, sizeof status, "読み込み中...");
    ui_dirty = 1;
    draw_frame();

    Buf raw = {0};
    char ctype[128], fin[URL_MAX];
    if (!fetch(url, post, MAX_BODY, &raw, ctype, sizeof ctype, fin, sizeof fin, NULL)) {
        free(raw.d);
        ui_dirty = 1;
        return 0;
    }
    const char *rd = raw.d ? raw.d : "";

    if (ctype[0] && !has_ci(ctype, "text") && !has_ci(ctype, "html") && !has_ci(ctype, "xml")) {
        char msg[300];
        snprintf(msg, sizeof msg, "<p>表示できない形式です</p><p>%s</p>", ctype);
        free(raw.d);
        Doc nd;
        doc_init(&nd);
        doc_parse(&nd, msg, fin);
        install_doc(&nd, fin);
        if (!keep_view) default_view();
        return 1;
    }
    Enc enc = charset_detect(ctype, rd, raw.n);
    size_t un = 0;
    char *utf = charset_to_utf8(rd, raw.n, enc, &un);
    free(raw.d);
    if (!utf) { snprintf(status, sizeof status, "メモリ不足"); ui_dirty = 1; return 0; }

    Doc nd;
    doc_init(&nd);
    doc_parse(&nd, utf, fin);
    free(utf);
    if (nd.nitems == 0) doc_parse(&nd, "<p>(空のページ)</p>", fin);
    install_doc(&nd, fin);
    if (!keep_view) default_view();
    clamp_pan();
    sync_cur_tab_state();
    record_saved_history(fin, doc.title);
    snprintf(status, sizeof status, "%s", doc.title[0] ? doc.title : fin);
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
    hist[hcount].panx = hist[hcount].pany = 0;
    hist[hcount].zoom = DEFAULT_ZOOM;
    hpos = hcount;
    hcount++;
}

static void save_view(void) {
    if (hpos >= 0) { hist[hpos].panx = panx; hist[hpos].pany = pany; hist[hpos].zoom = zoom; }
    sync_cur_tab_state();
}

static int navigate(const char *url, const char *post) {
    save_view();
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", url);
    char pb[sizeof post_store] __attribute__((aligned(4)));
    if (post) snprintf(pb, sizeof pb, "%s", post);
    if (!load_page(u, post ? pb : NULL, 0)) return 0;
    hist_push(cur_url);
    return 1;
}

static void switch_tab(int idx) {
    if (idx < 0 || idx >= MAX_TABS || idx == cur_tab) return;
    sync_cur_tab_state();
    cur_tab = idx;
    hcount = 0; hpos = -1;
    if (!tabs[cur_tab].used || !tabs[cur_tab].url[0]) {
        tabs[cur_tab].used = 1;
        show_welcome_page();
    } else {
        float saved_px = tabs[cur_tab].panx;
        float saved_py = tabs[cur_tab].pany;
        float saved_zm = tabs[cur_tab].zoom > 0.1f ? tabs[cur_tab].zoom : DEFAULT_ZOOM;
        char u[URL_MAX];
        snprintf(u, sizeof u, "%s", tabs[cur_tab].url);
        if (load_page(u, NULL, 1)) {
            zoom = saved_zm; panx = saved_px; pany = saved_py;
            clamp_pan();
            sync_cur_tab_state();
            hist_push(cur_url);
        }
    }
}

static void new_tab(void) {
    for (int i = 0; i < MAX_TABS; i++) {
        if (!tabs[i].used) {
            sync_cur_tab_state();
            memset(&tabs[i], 0, sizeof tabs[i]);
            tabs[i].used = 1;
            tabs[i].zoom = DEFAULT_ZOOM;
            cur_tab = i;
            hcount = 0; hpos = -1;
            show_welcome_page();
            return;
        }
    }
    snprintf(status, sizeof status, "タブは最大%d個までです", MAX_TABS);
    ui_dirty = 1;
}

static void close_tab(int idx) {
    int used_cnt = 0;
    for (int i = 0; i < MAX_TABS; i++) if (tabs[i].used) used_cnt++;
    if (used_cnt <= 1) {
        memset(&tabs[idx], 0, sizeof tabs[idx]);
        tabs[idx].used = 1;
        cur_tab = idx;
        show_welcome_page();
        return;
    }
    memset(&tabs[idx], 0, sizeof tabs[idx]);
    if (idx == cur_tab) {
        for (int i = 0; i < MAX_TABS; i++) {
            if (tabs[i].used) {
                cur_tab = i;
                if (tabs[i].url[0]) {
                    char u[URL_MAX];
                    snprintf(u, sizeof u, "%s", tabs[i].url);
                    load_page(u, NULL, 0);
                } else {
                    show_welcome_page();
                }
                break;
            }
        }
    } else {
        save_tabs_file();
    }
}

static void go_hist(int target) {
    if (target < 0 || target >= hcount) return;
    save_view();
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", hist[target].url);
    if (load_page(u, NULL, 0)) {
        hpos = target;
        zoom = hist[hpos].zoom; panx = hist[hpos].panx; pany = hist[hpos].pany;
        clamp_pan();
        sync_cur_tab_state();
    }
}

static void reload_page(void) {
    if (!cur_url[0]) return;
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", cur_url);
    load_page(u, NULL, 1);
}

static void init_ui(void);

/* ---------- 入力 (Arm11 0x1F4C7800 共有メモリ競合の完全回避) ---------- */
static int ask_text(char *out, size_t sz, const char *init, const char *hint) {
    if (!out || sz < 8) return 0;

    /* 1. 通信とGPU描画を完全停止 */
    pause_all_image_slots();
    C3D_FrameSync();
    gspWaitForVBlank();

    /* 2. システムフォントの共有メモリ(0x1F4C7800帯)を一旦アンマップしてswkbdと競合させない */
    C2D_TextBufClear(pageBuf);
    C2D_TextBufClear(uiBuf);
    C2D_TextBufClear(barBuf);
    C2D_TextBufClear(measBuf);
    C2D_TextBufClear(menuBuf);
    if (bpar && nboxes > 0) memset(bpar, 0, (size_t)nboxes);
    if (font) {
        C2D_FontFree(font);
        font = NULL;
    }

    SwkbdState s;
    int max_len = (int)(sz > 512 ? 511 : sz - 1);
    swkbdInit(&s, SWKBD_TYPE_NORMAL, 2, max_len);
    swkbdSetFeatures(&s, SWKBD_PREDICTIVE_INPUT | SWKBD_ALLOW_HOME | SWKBD_ALLOW_RESET | SWKBD_ALLOW_POWER);
    swkbdSetValidation(&s, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    if (hint && *hint) swkbdSetHintText(&s, hint);

    char init_safe[512];
    init_safe[0] = 0;
    if (init && *init) {
        snprintf(init_safe, sizeof init_safe, "%s", init);
        swkbdSetInitialText(&s, init_safe);
    }

    memset(out, 0, sz);
    SwkbdButton btn = swkbdInputText(&s, out, sz);

    /* 3. キーボード終了後にシステムフォントとUIテキストを再構築 */
    gspWaitForVBlank();
    font = C2D_FontLoadSystem(CFG_REGION_JPN);
    init_ui();
    hidScanInput();
    ui_dirty = 1;

    return btn == SWKBD_BUTTON_CONFIRM;
}

static void go_input(const char *in) {
    while (isspace((unsigned char)*in)) in++;
    if (!*in) return;

    if (strcasecmp(in, "home") == 0) {
        show_welcome_page();
        return;
    }

    char url[URL_MAX];
    if (strstr(in, "://")) { navigate(in, NULL); return; }

    int ascii = 1;
    for (const char *p = in; *p; p++)
        if ((unsigned char)*p >= 0x80) ascii = 0;

    if (ascii && !strchr(in, ' ') && strchr(in, '.')) {
        snprintf(url, sizeof url, "https://%s", in);
        if (navigate(url, NULL)) return;
        snprintf(url, sizeof url, "http://%s", in);
        if (navigate(url, NULL)) return;
    }

    char q[URL_MAX];
    size_t k = 0;
    for (const char *p = in; *p && k + 4 < sizeof q; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') q[k++] = (char)c;
        else if (c == ' ') q[k++] = '+';
        else k += (size_t)snprintf(q + k, 4, "%%%02X", c);
    }
    q[k] = 0;
    snprintf(url, sizeof url, "%s%s", engines[engine].url, q);
    navigate(url, NULL);
}

static void prompt_url(void) {
    char buf[512];
    if (ask_text(buf, sizeof buf, cur_url[0] ? cur_url : "", "URL または 検索ワード")) go_input(buf);
}

static void submit_form(int form, int submit_input) {
    if (form < 0 || form >= doc.nforms) return;
    char url[URL_MAX], body[sizeof post_store];
    int post = form_build(&doc, form, submit_input, cur_url, url, sizeof url, body, sizeof body);
    navigate(url, post ? body : NULL);
}

static void invalidate_input(int idx) {
    for (int b = 0; b < nboxes; b++)
        if (boxes[b].kind == BK_INPUT && doc.items[boxes[b].item].a == idx) bpar[b] = 0;
}

static void activate_input(int idx) {
    Input *in = &doc.inputs[idx];
    if (in->type == 'T' || in->type == 'P') {
        char buf[400];
        if (!ask_text(buf, sizeof buf, in->value, in->name && in->name[0] ? in->name : "入力")) return;
        free(in->value);
        in->value = strdup(buf);
        invalidate_input(idx);
        int cnt = 0;
        for (int i = 0; i < doc.ninputs; i++)
            if (doc.inputs[i].form == in->form && (doc.inputs[i].type == 'T' || doc.inputs[i].type == 'P')) cnt++;
        if (in->form >= 0 && cnt == 1) submit_form(in->form, -1);
    } else if (in->type == 'S' || in->type == 'I') {
        submit_form(in->form, idx);
    }
}

static void open_link(int lk) {
    if (lk < 0 || lk >= doc.nlinks) return;
    char u[URL_MAX];
    snprintf(u, sizeof u, "%s", doc.links[lk].url);
    navigate(u, NULL);
}

static void tap_at(float cx, float cy) {
    int b = hit_box(cx, cy);
    if (b < 0) { sel = -1; ui_dirty = 1; return; }
    const Box *bx = &boxes[b];
    const Item *it = &doc.items[bx->item];
    if (bx->kind == BK_INPUT) { activate_input(it->a); return; }
    if (it->link >= 0) { sel = it->link; open_link(it->link); }
}

static void select_link(int dir) {
    if (doc.nlinks == 0) return;
    int n = sel;
    if (n < 0) {
        float wy = pany / zoom;
        n = -1;
        for (int i = 0; i < doc.nlinks; i++)
            if (lfb[i] >= 0 && boxes[lfb[i]].y >= wy) { n = i; break; }
        if (n < 0) n = dir > 0 ? 0 : doc.nlinks - 1;
        if (lfb[n] >= 0) { sel = n; focus_box(lfb[n]); ui_dirty = 1; return; }
    }
    for (int k = 0; k < doc.nlinks; k++) {
        n += dir;
        if (n < 0 || n >= doc.nlinks) return;
        if (lfb[n] >= 0) { sel = n; focus_box(lfb[n]); ui_dirty = 1; return; }
    }
}

/* ---------- 描画 ---------- */
static const char *box_string(int b, char *tmp, size_t tsz) {
    const Box *bx = &boxes[b];
    if (bx->kind == BK_TEXT) {
        int len = bx->len;
        if (len > (int)tsz - 1) {
            len = (int)tsz - 1;
            while (len > 0 && ((unsigned char)doc.text.d[bx->off + len] & 0xC0) == 0x80) len--;
        }
        memcpy(tmp, doc.text.d + bx->off, (size_t)len);
        tmp[len] = 0;
        return tmp;
    }
    const Input *in = &doc.inputs[doc.items[bx->item].a];
    const char *v = in->value ? in->value : "";
    float avail = bx->w - 10.0f, sz = S0;
    size_t k = 0;
    float w = 0;
    int masked = in->type == 'P';
    for (const char *p = v; *p && k + 5 < tsz;) {
        int l;
        unsigned cp = utf8_dec(p, &l);
        if (masked) cp = '*';
        float cw = cp_width(cp) * sz;
        if (w + cw > avail) break;
        w += cw;
        if (masked) tmp[k++] = '*';
        else { memcpy(tmp + k, p, (size_t)l); k += (size_t)l; }
        p += l;
    }
    tmp[k] = 0;
    return tmp;
}

static int ensure_text(int b) {
    if (bpar[b]) return 1;
    char tmp[1024];
    const char *s = box_string(b, tmp, sizeof tmp);
    if (!parse_line(&btx[b], pageBuf, s)) {
        C2D_TextBufClear(pageBuf);
        memset(bpar, 0, (size_t)nboxes);
        if (!parse_line(&btx[b], pageBuf, s)) return 0;
    }
    C2D_TextOptimize(&btx[b]);
    bpar[b] = 1;
    return 1;
}

static void draw_page(int bottom) {
    float offx = bottom ? 40.0f : 0.0f, offy = bottom ? 240.0f : 0.0f;
    float ox = origin_x();
    float wy0 = (pany + offy) / zoom - 4, wy1 = (pany + offy + 240.0f) / zoom + 4;
    for (int l = line_at(wy0); l < nll && lls[l].y <= wy1; l++) {
        for (int b = lls[l].first; b < lls[l].last; b++) {
            const Box *bx = &boxes[b];
            const Item *it = &doc.items[bx->item];
            float sx = bx->x * zoom + ox - offx, sy = bx->y * zoom - pany - offy;
            float sw = bx->w * zoom, sh = bx->h * zoom;
            float vw = bottom ? 320.0f : 400.0f;
            if (sx > vw || sx + sw < 0 || sy > 240 || sy + sh < 0) continue;

            if (bx->kind == BK_IMG) {
                ImgSt *s = &ist[it->a];
                if (s->st == 1)
                    C2D_DrawImageAt(s->im, sx, sy, 0.0f, NULL, sw / s->sub.width, sh / s->sub.height);
                else
                    C2D_DrawRectSolid(sx, sy, 0.0f, sw, sh, COL_PH);
                if (it->link >= 0 && it->link == sel) {
                    C2D_DrawRectSolid(sx, sy, 0.0f, sw, 2, COL_LINK);
                    C2D_DrawRectSolid(sx, sy + sh - 2, 0.0f, sw, 2, COL_LINK);
                    C2D_DrawRectSolid(sx, sy, 0.0f, 2, sh, COL_LINK);
                    C2D_DrawRectSolid(sx + sw - 2, sy, 0.0f, 2, sh, COL_LINK);
                }
            } else if (bx->kind == BK_INPUT) {
                const Input *in = &doc.inputs[it->a];
                int isbtn = !(in->type == 'T' || in->type == 'P');
                C2D_DrawRectSolid(sx, sy, 0.0f, sw, sh, COL_BORD);
                C2D_DrawRectSolid(sx + 1, sy + 1, 0.0f, sw - 2, sh - 2, isbtn ? COL_BTNBG : COL_FIELD);
                if (ensure_text(b)) {
                    float tw = 0, th = 0;
                    C2D_TextGetDimensions(&btx[b], S0 * zoom, S0 * zoom, &tw, &th);
                    float tx = isbtn ? sx + (sw - tw) / 2 : sx + 5 * zoom;
                    C2D_DrawText(&btx[b], C2D_WithColor, tx, sy + (sh - th) / 2, 0.0f, S0 * zoom, S0 * zoom, COL_TEXT);
                }
            } else {
                if (!ensure_text(b)) continue;
                float scl = S0 * it->size * zoom;
                int islink = it->link >= 0;
                if (islink && it->link == sel) C2D_DrawRectSolid(sx, sy, 0.0f, sw, sh + 2 * zoom, COL_SELBG);
                C2D_DrawText(&btx[b], C2D_WithColor, sx, sy, 0.0f, scl, scl, islink ? COL_LINK : COL_TEXT);
                if (islink) C2D_DrawRectSolid(sx, sy + sh + zoom, 0.0f, sw, 1.0f, COL_LINK);
            }
        }
    }
    if (!bottom) {
        float total = (page_h + BAR_H + 4) * zoom;
        if (total > CANVAS_H) {
            float th = 240.0f * CANVAS_H / total;
            if (th < 10) th = 10;
            float ty = 240.0f * pany / total;
            C2D_DrawRectSolid(397.0f, ty, 0.0f, 3.0f, th, COL_BAR);
        }
    }
}

/* ---------- 操作バー & ハンバーガーメニュー ---------- */
enum { B_BACK, B_FWD, B_RELOAD, B_URL, B_ZOUT, B_ZIN, B_MENU, B_COUNT };
typedef struct { float x, y, w, h; C2D_Text t; float tw, th; } Btn;
static Btn btns[B_COUNT];
static const char *blabels[B_COUNT] = {"戻る", "進む", "更新", "URL", "－", "＋", "≡"};
static C2D_Text tBar;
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

static void rebuild_bar(void) {
    char b[400], u[300];
    C2D_TextBufClear(barBuf);
    if (sel >= 0 && sel < doc.nlinks) {
        shorten(u, sizeof u, doc.links[sel].url, 56);
        snprintf(b, sizeof b, "> %s", u);
    } else {
        shorten(b, sizeof b, status, 56);
    }
    parse_line(&tBar, barBuf, b);
    C2D_TextOptimize(&tBar);
    ui_dirty = 0;
}

static void init_ui(void) {
    for (int i = 0; i < B_COUNT; i++) {
        btns[i].x = 3.0f + 45.0f * i;
        btns[i].y = 240.0f - 28.0f;
        btns[i].w = 42.0f;
        btns[i].h = 24.0f;
        parse_line(&btns[i].t, uiBuf, blabels[i]);
        C2D_TextOptimize(&btns[i].t);
        C2D_TextGetDimensions(&btns[i].t, 0.5f, 0.5f, &btns[i].tw, &btns[i].th);
    }
}

static int hit_button(int px, int py) {
    if (!show_bar) return -1;
    for (int i = 0; i < B_COUNT; i++)
        if (px >= btns[i].x && px < btns[i].x + btns[i].w && py >= btns[i].y && py < btns[i].y + btns[i].h)
            return i;
    return -1;
}

static void draw_menu_text(const char *str, float x, float y, float scale, u32 color) {
    C2D_Text t;
    if (parse_line(&t, menuBuf, str)) {
        C2D_TextOptimize(&t);
        C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, scale, scale, color);
    }
}

static void draw_menu_btn(float x, float y, float w, float h, const char *label, u32 bg) {
    C2D_DrawRectSolid(x, y, 0.0f, w, h, bg);
    C2D_Text t;
    if (parse_line(&t, menuBuf, label)) {
        C2D_TextOptimize(&t);
        float tw = 0, th = 0;
        C2D_TextGetDimensions(&t, 0.45f, 0.45f, &tw, &th);
        C2D_DrawText(&t, C2D_WithColor, x + (w - tw) / 2, y + (h - th) / 2, 0.0f, 0.45f, 0.45f, COL_TBTX);
    }
}

/* ハンバーガーメニューのオーバーレイ描画 */
static void draw_menu_overlay(void) {
    if (menu_mode == MENU_NONE) return;
    C2D_TextBufClear(menuBuf);

    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 186.0f, C2D_Color32(248, 250, 254, 252));
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 24.0f, COL_TB);
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 1.0f, COL_BORD);
    C2D_DrawRectSolid(10.0f, 193.0f, 0.0f, 300.0f, 1.0f, COL_BORD);
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 1.0f, 186.0f, COL_BORD);
    C2D_DrawRectSolid(309.0f, 8.0f, 0.0f, 1.0f, 186.0f, COL_BORD);

    const char *header = "メニュー";
    if (menu_mode == MENU_TABS) header = "タブ管理 (最大4つ)";
    else if (menu_mode == MENU_HIST) header = "履歴 (SDカード保存)";
    else if (menu_mode == MENU_SETTINGS) header = "設定";
    draw_menu_text(header, 18.0f, 12.0f, 0.48f, COL_TBTX);
    draw_menu_btn(274.0f, 10.0f, 32.0f, 20.0f, "×", COL_DANGER);

    if (menu_mode == MENU_MAIN) {
        draw_menu_btn(24.0f, 44.0f, 272.0f, 32.0f, "タブ一覧 / 新規タブ", COL_TB);
        char hlabel[64];
        snprintf(hlabel, sizeof hlabel, "履歴を見る (%d件)", n_saved_hist);
        draw_menu_btn(24.0f, 84.0f, 272.0f, 32.0f, hlabel, COL_TB);
        draw_menu_btn(24.0f, 124.0f, 272.0f, 32.0f, "設定 (検索エンジン・画像表示)", COL_TB);
        draw_menu_text("ヒント: 下画面の上端から下スワイプでURL入力", 24.0f, 168.0f, 0.38f, COL_TEXT);
    } else if (menu_mode == MENU_TABS) {
        for (int i = 0; i < MAX_TABS; i++) {
            float y = 38.0f + i * 30.0f;
            u32 row_bg = (i == cur_tab) ? C2D_Color32(215, 228, 255, 255) : C2D_Color32(236, 239, 246, 255);
            C2D_DrawRectSolid(18.0f, y, 0.0f, 246.0f, 25.0f, row_bg);
            char lbl[64], short_t[44];
            if (tabs[i].used) {
                shorten(short_t, sizeof short_t, tabs[i].title, 26);
                snprintf(lbl, sizeof lbl, "%s%d: %s", (i == cur_tab) ? "●" : "  ", i + 1, short_t);
            } else {
                snprintf(lbl, sizeof lbl, "  %d: (空きタブ - タップで新規)", i + 1);
            }
            draw_menu_text(lbl, 22.0f, y + 5.0f, 0.42f, COL_TEXT);
            if (tabs[i].used) {
                draw_menu_btn(268.0f, y, 34.0f, 25.0f, "消", COL_DANGER);
            }
        }
        draw_menu_btn(18.0f, 162.0f, 136.0f, 24.0f, "+ 新規タブ", COL_TB);
        draw_menu_btn(166.0f, 162.0f, 136.0f, 24.0f, "戻る", COL_BORD);
    } else if (menu_mode == MENU_HIST) {
        if (n_saved_hist == 0) {
            draw_menu_text("保存された履歴はありません", 24.0f, 70.0f, 0.46f, COL_TEXT);
        } else {
            for (int r = 0; r < 4; r++) {
                int idx = hist_scroll + r;
                if (idx >= n_saved_hist) break;
                float y = 38.0f + r * 30.0f;
                C2D_DrawRectSolid(18.0f, y, 0.0f, 284.0f, 26.0f, C2D_Color32(236, 239, 246, 255));
                char stitle[56];
                shorten(stitle, sizeof stitle, saved_hist[idx].title, 34);
                draw_menu_text(stitle, 22.0f, y + 6.0f, 0.42f, COL_LINK);
            }
        }
        draw_menu_btn(18.0f, 162.0f, 64.0f, 24.0f, "前へ", COL_TB);
        draw_menu_btn(88.0f, 162.0f, 64.0f, 24.0f, "次へ", COL_TB);
        draw_menu_btn(162.0f, 162.0f, 84.0f, 24.0f, "履歴全削除", COL_DANGER);
        draw_menu_btn(252.0f, 162.0f, 50.0f, 24.0f, "戻る", COL_BORD);
    } else if (menu_mode == MENU_SETTINGS) {
        char elbl[64];
        snprintf(elbl, sizeof elbl, "検索エンジン: %s (タップで切替)", engines[engine].name);
        draw_menu_btn(20.0f, 40.0f, 280.0f, 30.0f, elbl, COL_TB);

        char ilbl[64];
        snprintf(ilbl, sizeof ilbl, "画像の自動読み込み: %s", enable_images ? "ON (有効)" : "OFF (テキストのみ)");
        draw_menu_btn(20.0f, 78.0f, 280.0f, 30.0f, ilbl, enable_images ? COL_TB : COL_BORD);

        char devinfo[80];
        snprintf(devinfo, sizeof devinfo, "機種判定: %s / 最大解像度: %dpx",
                 is_new3ds ? "New 3DS (804MHz)" : "Old 3DS (268MHz)", max_tex_side);
        draw_menu_text(devinfo, 22.0f, 120.0f, 0.40f, COL_TEXT);
        draw_menu_text("保存先: sdmc:/3ds/3dsbrowser/ (タブ自動保存)", 22.0f, 138.0f, 0.38f, COL_TEXT);

        draw_menu_btn(20.0f, 162.0f, 280.0f, 24.0f, "戻る", COL_BORD);
    }
}

static int handle_menu_touch(int px, int py) {
    if (menu_mode == MENU_NONE) return 0;

    if ((px >= 274 && px <= 306 && py >= 10 && py <= 30) || px < 10 || px > 310 || py < 8 || py > 194) {
        menu_mode = MENU_NONE;
        return 1;
    }

    if (menu_mode == MENU_MAIN) {
        if (px >= 24 && px <= 296) {
            if (py >= 44 && py <= 76) { menu_mode = MENU_TABS; return 1; }
            if (py >= 84 && py <= 116) { hist_scroll = 0; menu_mode = MENU_HIST; return 1; }
            if (py >= 124 && py <= 156) { menu_mode = MENU_SETTINGS; return 1; }
        }
    } else if (menu_mode == MENU_TABS) {
        for (int i = 0; i < MAX_TABS; i++) {
            float y = 38.0f + i * 30.0f;
            if (py >= y && py <= y + 25.0f) {
                if (tabs[i].used && px >= 268 && px <= 302) {
                    close_tab(i);
                    return 1;
                }
                if (px >= 18 && px <= 264) {
                    menu_mode = MENU_NONE;
                    if (tabs[i].used) switch_tab(i);
                    else new_tab();
                    return 1;
                }
            }
        }
        if (py >= 162 && py <= 186) {
            if (px >= 18 && px <= 154) { menu_mode = MENU_NONE; new_tab(); return 1; }
            if (px >= 166 && px <= 302) { menu_mode = MENU_MAIN; return 1; }
        }
    } else if (menu_mode == MENU_HIST) {
        for (int r = 0; r < 4; r++) {
            int idx = hist_scroll + r;
            if (idx >= n_saved_hist) break;
            float y = 38.0f + r * 30.0f;
            if (px >= 18 && px <= 302 && py >= y && py <= y + 26.0f) {
                char u[URL_MAX];
                snprintf(u, sizeof u, "%s", saved_hist[idx].url);
                menu_mode = MENU_NONE;
                navigate(u, NULL);
                return 1;
            }
        }
        if (py >= 162 && py <= 186) {
            if (px >= 18 && px <= 82) { if (hist_scroll >= 4) hist_scroll -= 4; return 1; }
            if (px >= 88 && px <= 152) { if (hist_scroll + 4 < n_saved_hist) hist_scroll += 4; return 1; }
            if (px >= 162 && px <= 246) { clear_saved_history(); return 1; }
            if (px >= 252 && px <= 302) { menu_mode = MENU_MAIN; return 1; }
        }
    } else if (menu_mode == MENU_SETTINGS) {
        if (px >= 20 && px <= 300) {
            if (py >= 40 && py <= 70) {
                engine = (engine + 1) % N_ENGINES;
                snprintf(status, sizeof status, "検索エンジン: %s", engines[engine].name);
                ui_dirty = 1;
                return 1;
            }
            if (py >= 78 && py <= 108) {
                enable_images = !enable_images;
                if (!enable_images) free_images();
                relayout_keep();
                snprintf(status, sizeof status, "画像表示: %s", enable_images ? "ON" : "OFF");
                ui_dirty = 1;
                return 1;
            }
            if (py >= 162 && py <= 186) {
                menu_mode = MENU_MAIN;
                return 1;
            }
        }
    }
    return 1;
}

static void draw_bar(void) {
    if (!show_bar) return;
    C2D_DrawRectSolid(0, 240.0f - BAR_H, 0.0f, 320.0f, BAR_H, C2D_Color32(235, 238, 245, 255));
    C2D_DrawRectSolid(0, 240.0f - BAR_H, 0.0f, 320.0f, 1.0f, COL_BORD);
    C2D_DrawText(&tBar, C2D_WithColor, 4.0f, 240.0f - BAR_H + 1.0f, 0.0f, 0.38f, 0.38f, COL_TEXT);
    for (int i = 0; i < B_COUNT; i++) {
        Btn *b = &btns[i];
        u32 bg = (i == B_MENU && menu_mode != MENU_NONE) ? COL_TBP : (i == pressed ? COL_TBP : COL_TB);
        C2D_DrawRectSolid(b->x, b->y, 0.0f, b->w, b->h, bg);
        C2D_DrawText(&b->t, C2D_WithColor, b->x + (b->w - b->tw) / 2, b->y + (b->h - b->th) / 2,
                     0.0f, 0.5f, 0.5f, COL_TBTX);
    }
}

static void draw_frame(void) {
    if (ui_dirty) rebuild_bar();
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TargetClear(topT, COL_BG);
    C2D_SceneBegin(topT);
    draw_page(0);
    C2D_TargetClear(botT, COL_BG);
    C2D_SceneBegin(botT);
    draw_page(1);
    draw_menu_overlay();
    draw_bar();
    C3D_FrameEnd(0);
}

static void do_action(int id) {
    switch (id) {
    case B_BACK:   menu_mode = MENU_NONE; if (hpos > 0) go_hist(hpos - 1); break;
    case B_FWD:    menu_mode = MENU_NONE; if (hpos >= 0 && hpos + 1 < hcount) go_hist(hpos + 1); break;
    case B_RELOAD: menu_mode = MENU_NONE; reload_page(); break;
    case B_URL:    menu_mode = MENU_NONE; prompt_url(); break;
    case B_ZOUT:   set_zoom(zoom * 0.8f); break;
    case B_ZIN:    set_zoom(zoom * 1.25f); break;
    case B_MENU:   menu_mode = (menu_mode == MENU_NONE) ? MENU_MAIN : MENU_NONE; break;
    }
}

/* ---------- メイン ---------- */
int main(void) {
    osSetSpeedupEnable(true);
    APT_CheckNew3DS(&is_new3ds);
    if (is_new3ds) {
        max_tex_side = 1024;
        max_tex_total = 24 * 1024 * 1024;
        max_img_pixels = 4000000LL;
        max_parallel_imgs = 3;
    } else {
        max_tex_side = 256;
        max_tex_total = 4 * 1024 * 1024;
        max_img_pixels = 1200000LL;
        max_parallel_imgs = 1;
    }

    gfxInitDefault();
    cfguInit();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(10000);
    C2D_Prepare();
    topT = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    botT = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    soc_buffer = (u32 *)memalign(SOC_ALIGN, SOC_BUFFERSIZE);
    int http_ok = soc_buffer && R_SUCCEEDED(socInit(soc_buffer, SOC_BUFFERSIZE));
    if (http_ok) curl_global_init(CURL_GLOBAL_DEFAULT);
    font = C2D_FontLoadSystem(CFG_REGION_JPN);

    pageBuf = C2D_TextBufNew(40000);
    uiBuf = C2D_TextBufNew(256);
    barBuf = C2D_TextBufNew(512);
    measBuf = C2D_TextBufNew(64);
    menuBuf = C2D_TextBufNew(2048);
    for (int i = 0; i < 0x10000; i++) cpw[i] = -1.0f;

    {
        C2D_Text t;
        float w = 0, h = 0;
        C2D_TextBufClear(measBuf);
        if (parse_line(&t, measBuf, "あ")) C2D_TextGetDimensions(&t, 1.0f, 1.0f, &w, &h);
        if (h > 1.0f) baseH = h;
    }
    S0 = 16.0f / baseH;
    init_ui();
    load_history_file();

    doc_init(&doc);
    if (load_tabs_file()) {
        if (!tabs[cur_tab].url[0]) {
            show_welcome_page();
        } else {
            float saved_px = tabs[cur_tab].panx;
            float saved_py = tabs[cur_tab].pany;
            float saved_zm = tabs[cur_tab].zoom > 0.1f ? tabs[cur_tab].zoom : DEFAULT_ZOOM;
            char u[URL_MAX];
            snprintf(u, sizeof u, "%s", tabs[cur_tab].url);
            if (http_ok && load_page(u, NULL, 1)) {
                zoom = saved_zm;
                panx = saved_px;
                pany = saved_py;
                clamp_pan();
                sync_cur_tab_state();
                hist_push(cur_url);
            } else {
                show_welcome_page();
            }
        }
    } else {
        tabs[0].used = 1;
        tabs[0].zoom = DEFAULT_ZOOM;
        cur_tab = 0;
        show_welcome_page();
    }

    if (!http_ok) snprintf(status, sizeof status, "socInit に失敗しました");

    int touching = 0, tbtn = -1, startX = 0, startY = 0, lastX = 0, lastY = 0;
    int top_edge_swipe = 0;
    float moved = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), kh = hidKeysHeld(), ku = hidKeysUp();
        if (kd & KEY_START) break;

        if (menu_mode == MENU_NONE) {
            circlePosition cp;
            hidCircleRead(&cp);
            float ax = fabsf((float)cp.dx) > 20 ? cp.dx / 156.0f : 0;
            float ay = fabsf((float)cp.dy) > 20 ? cp.dy / 156.0f : 0;
            panx += ax * 10.0f;
            pany -= ay * 10.0f;

            if (kd & (KEY_DDOWN | KEY_DRIGHT | KEY_ZR)) select_link(+1);
            if (kd & (KEY_DUP | KEY_DLEFT | KEY_ZL)) select_link(-1);

            if (kh & KEY_L) set_zoom(zoom * 0.97f);
            if (kh & KEY_R) set_zoom(zoom * 1.03f);

            if ((kd & KEY_A) && sel >= 0 && sel < doc.nlinks) open_link(sel);
            if ((kd & KEY_B) && hpos > 0) go_hist(hpos - 1);
            if (kd & KEY_X) prompt_url();
            if (kd & KEY_Y) reload_page();
        } else {
            if (kd & KEY_B) {
                if (menu_mode == MENU_MAIN) menu_mode = MENU_NONE;
                else menu_mode = MENU_MAIN;
            }
        }
        if (kd & KEY_SELECT) show_bar = !show_bar;

        if (kd & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            touching = 1;
            startX = lastX = tp.px;
            startY = lastY = tp.py;
            moved = 0;
            tbtn = hit_button(tp.px, tp.py);
            pressed = tbtn;
            top_edge_swipe = (tbtn < 0 && menu_mode == MENU_NONE && tp.py <= 28) ? 1 : 0;
        }
        if ((kh & KEY_TOUCH) && touching) {
            touchPosition tp;
            hidTouchRead(&tp);
            if (tbtn < 0 && menu_mode == MENU_NONE) {
                float dx = (float)(tp.px - lastX), dy = (float)(tp.py - lastY);
                moved += fabsf(dx) + fabsf(dy);
                if (top_edge_swipe && (tp.py - startY) >= 32 && abs(tp.px - startX) < 60) {
                    touching = 0;
                    top_edge_swipe = 0;
                    prompt_url();
                } else if (!top_edge_swipe && moved > 8.0f) {
                    panx -= dx;
                    pany -= dy;
                }
            } else if (tbtn >= 0) {
                pressed = hit_button(tp.px, tp.py) == tbtn ? tbtn : -1;
            }
            lastX = tp.px; lastY = tp.py;
        }
        if ((ku & KEY_TOUCH) && touching) {
            touching = 0;
            top_edge_swipe = 0;
            int hb = hit_button(lastX, lastY);
            pressed = -1;
            if (tbtn >= 0) {
                if (hb == tbtn) do_action(tbtn);
            } else if (menu_mode != MENU_NONE) {
                handle_menu_touch(lastX, lastY);
            } else if (moved <= 8.0f) {
                tap_at((float)lastX + 40.0f, (float)lastY + 240.0f);
            }
            tbtn = -1;
        }

        if (need_relayout) { need_relayout = 0; relayout_keep(); }
        clamp_pan();
        draw_frame();
        pump_images();
    }

    save_view();
    free_images();
    doc_free(&doc);
    C2D_TextBufDelete(pageBuf);
    C2D_TextBufDelete(uiBuf);
    C2D_TextBufDelete(barBuf);
    C2D_TextBufDelete(measBuf);
    C2D_TextBufDelete(menuBuf);
    if (font) C2D_FontFree(font);
    if (g_curlm) curl_multi_cleanup(g_curlm);
    if (g_curl) curl_easy_cleanup(g_curl);
    if (http_ok) {
        curl_global_cleanup();
        socExit();
    }
    free(soc_buffer);
    C2D_Fini();
    C3D_Fini();
    cfguExit();
    gfxExit();
    return 0;
}
