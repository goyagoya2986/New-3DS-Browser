#include <3ds.h>
#include "video/player.h"
#include "video/video_gfx.h"
#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <malloc.h>
#include <sys/stat.h>
#include <time.h>
#include <curl/curl.h>
#include <webp/decode.h>
#define STBI_NO_STDIO
#include "stb_image.h"
#include "html.h"
#include "charset.h"
#include "jsengine.h"

u32 __ctru_heap_size = 48 * 1024 * 1024;
u32 __stacksize__ = 256 * 1024; /* 標準の 32KB では JavaScript エンジンに足りない */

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
#define SAVED_HIST_MAX 5000
#define MAX_TABS 5
#define SOC_ALIGN      0x1000
#define SOC_BUFFERSIZE 0x100000

#define DATA_DIR  "sdmc:/3ds/3dsbrowser"
#define HIST_FILE "sdmc:/3ds/3dsbrowser/history.txt"
#define TABS_FILE "sdmc:/3ds/3dsbrowser/tabs.txt"
#define COOKIE_FILE "sdmc:/3ds/3dsbrowser/cookies.txt"
#define BOOK_FILE "sdmc:/3ds/3dsbrowser/bookmarks.txt"

static int dark_theme = 0; /* 1: ダークテーマ */
#define COL_CARD (dark_theme ? C2D_Color32(40, 43, 50, 255) : C2D_Color32(255, 255, 255, 255))
#define COL_PAGE (dark_theme ? C2D_Color32(28, 30, 36, 255) : C2D_Color32(236, 239, 246, 255))
#define COL_BG     (dark_theme ? C2D_Color32(24,26,30, 255) : C2D_Color32(255,255,255, 255))
#define COL_TEXT   (dark_theme ? C2D_Color32(222,224,228, 255) : C2D_Color32(20,20,20, 255))
#define COL_LINK   (dark_theme ? C2D_Color32(120,175,255, 255) : C2D_Color32(0,70,200, 255))
#define COL_SELBG  (dark_theme ? C2D_Color32(96,80,20, 255) : C2D_Color32(255,235,140, 255))
#define COL_BAR    (dark_theme ? C2D_Color32(110,112,120, 255) : C2D_Color32(150,150,150, 255))
#define COL_PH     (dark_theme ? C2D_Color32(52,55,62, 255) : C2D_Color32(225,225,225, 255))
#define COL_BORD   (dark_theme ? C2D_Color32(90,94,104, 255) : C2D_Color32(110,110,110, 255))
#define COL_FIELD  (dark_theme ? C2D_Color32(40,43,50, 255) : C2D_Color32(255,255,255, 255))
#define COL_BTNBG  (dark_theme ? C2D_Color32(52,57,68, 255) : C2D_Color32(228,232,240, 255))
#define COL_TB    C2D_Color32(55, 70, 110, 255)
#define COL_TBP   C2D_Color32(30, 40, 75, 255)
#define COL_TBTX  C2D_Color32(255, 255, 255, 255)
#define COL_DANGER C2D_Color32(185, 50, 50, 255)
#define COL_KBBG   (dark_theme ? C2D_Color32(30,32,38, 255) : C2D_Color32(209,213,222, 255))
#define COL_KBKEY  (dark_theme ? C2D_Color32(70,74,84, 255) : C2D_Color32(255,255,255, 255))
#define COL_KBSUB  (dark_theme ? C2D_Color32(52,56,66, 255) : C2D_Color32(172,179,193, 255))
#define COL_KBDARK (dark_theme ? C2D_Color32(100,105,118, 255) : C2D_Color32(135,140,152, 255))
#define COL_KBINK  (dark_theme ? C2D_Color32(235,237,242, 255) : C2D_Color32(24,27,34, 255))
#define COL_KBACC  C2D_Color32(10, 110, 240, 255)
#define COL_KBDIM  C2D_Color32(15, 20, 30, 140)
#define COL_OK    C2D_Color32(35, 130, 70, 255)

/* ---------- 機種別ハードウェア上限設定 ---------- */
static bool is_new3ds = false;
static int max_tex_side = 256;
static size_t max_tex_total = 4 * 1024 * 1024;
static long long max_img_pixels = 1200000LL;
static int max_parallel_imgs = 1;

/* ---------- 拡張メモリモード (スマブラForなどと同じ「システム再起動」方式) ----------
 * CIA の ExHeader の SystemMode(app.rsf)で拡張メモリを要求し、
 * NS(ns:s) の RebootToTitle で本体を再起動して、そのモードで自分自身を起動し直す。 */
#define SELF_TITLE_ID   0x000400000F432100ULL   /* app.rsf: UniqueId 0x0F4321 */
/* NS_RebootToTitle の appmemtype。app.rsf の SystemMode と合わせること
 * 0=64MB 2=96MB 3=80MB 4=72MB */
#define EXT_MEM_TYPE    3
#define EXT_MEM_MIN     (80u * 1024u * 1024u)   /* これ以上なら拡張モードで動作中とみなす */
static unsigned app_mem_bytes = 0;
static bool ext_mem_active = false;
static void reboot_into_extended_mode(void);
static int enable_images = 1;

/* ---------- グローバル ---------- */
static u32 *soc_buffer;
static CURL *g_curl;
static CURLM *g_curlm;
static C2D_Font font;
static C2D_TextBuf pageBuf, uiBuf, barBuf, measBuf, menuBuf, kbdBuf;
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
enum { MENU_NONE = 0, MENU_MAIN = 1, MENU_TABS = 2, MENU_HIST = 3, MENU_SETTINGS = 4, MENU_BOOK = 5 };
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
static SavedHistItem *saved_hist = NULL; /* 件数に合わせて拡張する */
static int saved_hist_cap = 0;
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

/* 前方宣言 */
static void draw_page(int bottom);
static void shorten(char *dst, size_t dsz, const char *src, int maxchars);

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

/* need 件分の場所を確保する。失敗したら 0(今ある分はそのまま) */
static int hist_reserve(int need) {
    if (need <= saved_hist_cap) return 1;
    int cap = saved_hist_cap ? saved_hist_cap * 2 : 128;
    if (cap > SAVED_HIST_MAX) cap = SAVED_HIST_MAX;
    if (need > cap) return 0;
    SavedHistItem *n = realloc(saved_hist, (size_t)cap * sizeof *n);
    if (!n) return 0;
    saved_hist = n;
    saved_hist_cap = cap;
    return 1;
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
    while (fgets(line, sizeof line, fp) && hist_reserve(n_saved_hist + 1)) {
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
        /* 上限かメモリ不足なら一番古いものを捨てる */
        if (hist_reserve(n_saved_hist + 1)) n_saved_hist++;
        if (n_saved_hist == 0) return;
        int move_cnt = n_saved_hist - 1;
        if (move_cnt > 0)
            memmove(&saved_hist[1], &saved_hist[0], (size_t)move_cnt * sizeof(SavedHistItem));
    }
    snprintf(saved_hist[0].url, URL_MAX, "%s", url);
    snprintf(saved_hist[0].title, TITLE_MAX, "%s", clean_title);
    save_history_file();
}

static int confirm_clear = 0; /* 履歴全削除の確認中 */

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
    int first = !g_curl; /* 保存した Cookie は最初の1回だけ読む */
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
    curl_easy_setopt(g_curl, CURLOPT_COOKIEFILE, first ? COOKIE_FILE : "");
    curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, on_curl_body);
    curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(g_curl, CURLOPT_HEADERFUNCTION, on_curl_header);
    curl_easy_setopt(g_curl, CURLOPT_HEADERDATA, &hctx);
    if (post) {
        curl_easy_setopt(g_curl, CURLOPT_POST, 1L);
        curl_easy_setopt(g_curl, CURLOPT_POSTFIELDS, post);
    }

    CURLcode res = curl_easy_perform(g_curl);
    /* Cookie を SD に書き出す */
    ensure_data_dir();
    curl_easy_setopt(g_curl, CURLOPT_COOKIEJAR, COOKIE_FILE);
    curl_easy_setopt(g_curl, CURLOPT_COOKIELIST, "FLUSH");
    curl_easy_setopt(g_curl, CURLOPT_COOKIEJAR, NULL);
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
        float far_dist = -1.0f;

        for (int i = 0; i < nist; i++) {
            if (ist[i].st != 1) continue;
            float y = imgy && imgy[i] >= 0 ? imgy[i] * zoom : 0.0f;
            float d = fabsf(y - cy);
            if (d > far_dist) {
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
        s->st = 0;
        snprintf(last_img_err, sizeof last_img_err, "VRAM待機(%ux%u)", tw, th);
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

static int js_reinstall; /* 1: JavaScript の書き換えによる読み直し(状態を残す) */

static void install_doc(Doc *nd, const char *url) {
    if (!js_reinstall) js_page_close(); /* 別のページに移ったら JS の状態を捨てる */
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
        "<h2>3DS Browser v1.4 (%s)</h2>"
        "<p><b>操作方法:</b> 下画面の上端から下スワイプ、または「URL」ボタンで予測変換・ローマ字対応キーボードが開きます。右下の「≡」からタブ切替・SDカード履歴・設定を開けます。</p>"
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

/* 本文が無いページから、JavaScript / meta refresh の転送先を拾う */
static int find_jump(const char *body, char *out, size_t sz) {
    static const char *keys[] = { "location.replace(", "location.assign(", "location.href=",
                                  "location.href =", "location=", "location =", "url=" };
    for (int i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++) {
        const char *p = strstr(body, keys[i]);
        if (!p) continue;
        p += strlen(keys[i]);
        while (*p == ' ' || *p == '"' || *p == '\'') p++;
        size_t n = strcspn(p, "\"'<> );\r\n");
        if (n == 0 || n >= sz) continue;
        if (strncmp(p, "http", 4) != 0 && *p != '/') continue;
        memcpy(out, p, n);
        out[n] = 0;
        return 1;
    }
    return 0;
}

/* ---------- 動画再生(New 3DS / New 2DS LL, MP4直リンクのみ, 音声なし) ---------- */
static int is_mp4_url(const char *u) {
    size_t n = strcspn(u, "?#");
    return n > 4 && u[n-4] == '.' && tolower((unsigned char)u[n-3]) == 'm' &&
           tolower((unsigned char)u[n-2]) == 'p' && u[n-1] == '4';
}

static void video_text(C2D_TextBuf tb, const char *s, float x, float y) {
    C2D_Text t;
    parse_line(&t, tb, s);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, 0.45f, 0.45f, C2D_Color32(255, 255, 255, 255));
}

/* ---------- 動画の続き再生: URL ごとに位置を覚える(新しい順に50件) ---------- */
#define RESUME_FILE DATA_DIR "/resume.txt"
#define RESUME_MAX 50

/* set_ms < 0: 読むだけ。0: 消す。正: 保存。戻り値は保存されていた位置 */
static u32 resume_access(const char *url, long set_ms) {
    static char lines[RESUME_MAX][URL_MAX + 16];
    int n = 0;
    u32 found = 0;
    size_t ul = strlen(url);
    FILE *fp = fopen(RESUME_FILE, "r");
    if (fp) {
        while (n < RESUME_MAX && fgets(lines[n], sizeof lines[0], fp)) {
            char *tab = strchr(lines[n], '\t');
            if (!tab) continue;
            if ((size_t)(tab - lines[n]) == ul && !memcmp(lines[n], url, ul))
                found = (u32)strtoul(tab + 1, NULL, 10);
            else
                n++;
        }
        fclose(fp);
    }
    if (set_ms < 0) return found;
    ensure_data_dir();
    fp = fopen(RESUME_FILE, "w");
    if (!fp) return found;
    if (set_ms > 0) fprintf(fp, "%s\t%ld\n", url, set_ms);
    for (int i = 0; i < n && i < RESUME_MAX - 1; i++) fputs(lines[i], fp);
    fclose(fp);
    return found;
}

static void play_video(const char *url) {
    if (!is_new3ds) { snprintf(status, sizeof status, "動画はNew 3DS/New 2DS専用です"); return; }
    if (linearSpaceFree() < (13u << 20)) {
        snprintf(status, sizeof status, "動画用メモリ不足 (linear %uKB)", (unsigned)(linearSpaceFree() >> 10));
        return;
    }
    C2D_TextBuf tb = C2D_TextBufNew(1024);
    if (!tb) { snprintf(status, sizeof status, "メモリ不足"); return; }

    PlayerConfig cfg;
    player_config_default(&cfg, &vdec_mvd_ops);
    cfg.stream.ring_bytes = 2u << 20;
    cfg.audio = &audio_ndsp_ops;
    cfg.stream.verify_tls = false; /* 本体の通信と同じ設定 */
    Player *pl = player_open(url, &cfg);
    if (!pl) { C2D_TextBufDelete(tb); snprintf(status, sizeof status, "動画を開けません"); return; }

    VideoTex vt;
    memset(&vt, 0, sizeof vt);
    vdbg_in = vdbg_out = vdbg_res = 0;
    bool tex_failed = false;
    u32 resume = resume_access(url, -1); /* 0 でなければ開いたあとに移動する */
    bool resumed = false;

    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown();
        if (kd & KEY_B) break;
        if (kd & KEY_X) adbg_tone = !adbg_tone;
        if ((kd & KEY_DUP) && audio_gain < 8) audio_gain++;
        if ((kd & KEY_DDOWN) && audio_gain > 1) audio_gain--;
        u32 pos = player_position_ms(pl), dur = player_duration_ms(pl);
        if (resume && dur) {
            if (resume < dur) { player_seek_ms(pl, resume); resumed = true; }
            resume = 0;
        }
        if ((kd & KEY_Y) && dur) { player_seek_ms(pl, 0); resumed = false; }
        if (kd & KEY_A) player_set_paused(pl, !player_paused(pl));
        if (dur) {
            if (kd & KEY_DLEFT) player_seek_ms(pl, pos > 10000 ? pos - 10000 : 0);
            if (kd & KEY_DRIGHT) player_seek_ms(pl, pos + 10000 < dur ? pos + 10000 : dur);
            if (kd & KEY_TOUCH) {
                touchPosition tp;
                hidTouchRead(&tp);
                if (tp.py >= 90 && tp.py <= 150) {
                    int x = tp.px < 20 ? 0 : tp.px > 300 ? 280 : tp.px - 20;
                    player_seek_ms(pl, (u32)((u64)dur * (u32)x / 280));
                }
            }
        }

        bool changed = false;
        const VFrame *f = player_tick(pl, (u32)osGetTime(), &changed);
        u32 w = 0, h = 0;
        if (!vt.ok && !tex_failed && player_video_size(pl, &w, &h)) tex_failed = !vtex_init(&vt, w, h);
        if (vt.ok && f && changed) vtex_upload(&vt, f);

        PlState st = player_state(pl);
        static const char *names[] = { "接続中...", "読み込み中...", "再生中", "一時停止", "再生終了", "エラー" };
        char line[64], err[160] = "";
        snprintf(line, sizeof line, "%s  %u:%02u / %u:%02u  受信%d%%", names[st],
                 (unsigned)(pos / 60000), (unsigned)(pos / 1000 % 60),
                 (unsigned)(dur / 60000), (unsigned)(dur / 1000 % 60), player_buffer_percent(pl));
        if (st == PL_ERROR) player_error_text(pl, err, sizeof err);
        if (tex_failed && !err[0]) snprintf(err, sizeof err, "映像テクスチャを作れません");

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TextBufClear(tb);
        C2D_TargetClear(topT, C2D_Color32(0, 0, 0, 255));
        C2D_SceneBegin(topT);
        if (vt.ok && f) {
            float k = 400.0f / vt.w;
            if (vt.h * k > 240.0f) k = 240.0f / vt.h;
            vtex_draw(&vt, (400.0f - vt.w * k) / 2, (240.0f - vt.h * k) / 2, vt.w * k, vt.h * k);
        }
        C2D_TargetClear(botT, C2D_Color32(20, 22, 30, 255));
        C2D_SceneBegin(botT);
        video_text(tb, line, 20.0f, 60.0f);
        char dbg[96];
        snprintf(dbg, sizeof dbg, "工程%lu 入力%lu 出力%lu 結果%05lX", (unsigned long)vdbg_stage,
                 (unsigned long)vdbg_in, (unsigned long)vdbg_out, (unsigned long)vdbg_res);
        video_text(tb, dbg, 20.0f, 82.0f);
        u32 vw = 0, vh = 0;
        char amsg[96];
        player_audio_text(pl, amsg, sizeof amsg);
        video_text(tb, amsg, 20.0f, 134.0f);
        snprintf(dbg, sizeof dbg, "音 %luHz %luch 最大%lu 数%lu 誤%lu(%lu)%s", (unsigned long)adbg_rate,
                 (unsigned long)adbg_ch, (unsigned long)adbg_peak, (unsigned long)adbg_frames,
                 (unsigned long)adbg_errors, (unsigned long)adbg_rc, adbg_tone ? " テスト音" : "");
        video_text(tb, dbg, 8.0f, 200.0f);
        if (player_video_size(pl, &vw, &vh)) {
            snprintf(dbg, sizeof dbg, "動画サイズ %lux%lu", (unsigned long)vw, (unsigned long)vh);
            video_text(tb, dbg, 20.0f, 14.0f);
        }
        snprintf(dbg, sizeof dbg, "linear空き %uKB  アプリ領域 %uMB", (unsigned)(linearSpaceFree() >> 10),
                 (unsigned)(osGetMemRegionSize(MEMREGION_APPLICATION) >> 20));
        video_text(tb, dbg, 20.0f, 38.0f);
        C2D_DrawRectSolid(20.0f, 114.0f, 0.0f, 280.0f, 12.0f, C2D_Color32(80, 80, 90, 255));
        if (dur) C2D_DrawRectSolid(20.0f, 114.0f, 0.0f, 280.0f * (pos > dur ? dur : pos) / dur, 12.0f,
                                   C2D_Color32(80, 170, 255, 255));
        video_text(tb, "A: 再生/停止  十字左右: 10秒  B: 戻る", 20.0f, 160.0f);
        snprintf(dbg, sizeof dbg, "十字上下: 音量 x%lu   Y: 最初から%s", (unsigned long)audio_gain,
                 resumed ? " (続きから再生中)" : "");
        video_text(tb, dbg, 20.0f, 176.0f);
        for (size_t i = 0, row = 0, len = strlen(err); i < len && row < 3; row++) {
            size_t n = len - i > 45 ? 45 : len - i;
            while (i + n < len && ((unsigned char)err[i + n] & 0xC0) == 0x80) n--;
            char part[48];
            memcpy(part, err + i, n);
            part[n] = 0;
            video_text(tb, part, 8.0f, 185.0f + 16.0f * row);
            i += n;
        }
        C3D_FrameEnd(0);
    }

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW); /* GPUがテクスチャを使い終わるのを待つ */
    C3D_FrameEnd(0);
    /* 10秒以上見て、終わりまで10秒以上あれば覚える。開けなかった時は前の記録を残す */
    u32 end_pos = player_position_ms(pl), end_dur = player_duration_ms(pl);
    if (end_dur && !resume && player_state(pl) != PL_ERROR)
        resume_access(url, (end_pos > 10000 && end_pos + 10000 < end_dur) ? (long)end_pos : 0);
    player_close(pl);
    vtex_free(&vt);
    C2D_TextBufDelete(tb);
    snprintf(status, sizeof status, "動画を閉じました");
}

static int load_page(const char *url, const char *post, int keep_view) {
    if (!post && is_mp4_url(url)) {
        play_video(url);
        ui_dirty = 1;
        return 0;
    }
    snprintf(status, sizeof status, "読み込み中...");
    ui_dirty = 1;
    draw_frame();

    Buf raw = {0};
    char ctype[128], fin[URL_MAX];
    long http_code = 0;
    if (!fetch(url, post, MAX_BODY, &raw, ctype, sizeof ctype, fin, sizeof fin, &http_code)) {
        free(raw.d);
        ui_dirty = 1;
        return 0;
    }
    const char *rd = raw.d ? raw.d : "";

    /* URLが .mp4 で終わらなくても、中身や転送先がMP4なら再生する */
    if (!post && (has_ci(ctype, "video/mp4") || is_mp4_url(fin))) {
        free(raw.d);
        play_video(fin);
        ui_dirty = 1;
        return 0;
    }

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
    /* 空ページ診断用: 受信サイズと先頭部分を控える(タグは記号を置き換えて文字として表示) */
    size_t raw_n = raw.n;
    char head[161];
    size_t hn = 0;
    for (; hn < sizeof head - 1 && hn < raw_n; hn++) {
        unsigned char c = (unsigned char)rd[hn];
        head[hn] = (c < 0x20 || c >= 0x7F || c == '&') ? '.' : c == '<' ? '[' : c == '>' ? ']' : (char)c;
    }
    head[hn] = 0;
    free(raw.d);
    if (!utf) { snprintf(status, sizeof status, "メモリ不足"); ui_dirty = 1; return 0; }

    Doc nd;
    doc_init(&nd);
    doc_parse(&nd, utf, fin);
    static int jumps = 0; /* 転送のくり返しは3回まで */
    char jump[URL_MAX];
    if (nd.nitems == 0 && jumps < 3 && find_jump(utf, jump, sizeof jump)) {
        char next[URL_MAX];
        resolve_url(fin, jump, next, sizeof next);
        if (strcmp(next, fin) != 0) {
            free(utf);
            doc_free(&nd);
            jumps++;
            int ok = load_page(next, NULL, keep_view);
            jumps--;
            return ok;
        }
    }
    free(utf);
    if (nd.nitems == 0) {
        char diag[600];
        snprintf(diag, sizeof diag,
                 "<p>(空のページ)</p><p>HTTP %ld</p><p>受信 %u bytes / 変換後 %u bytes</p>"
                 "<p>形式: %.80s</p><p>先頭: %s</p>",
                 http_code, (unsigned)raw_n, (unsigned)un, ctype[0] ? ctype : "(なし)", head);
        doc_parse(&nd, diag, fin);
    }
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

/* ---------- 自前タッチキーボード (予測変換・ローマ字日本語入力対応) ---------- */
/* ページ: 0 英小, 1 英大, 2 数字, 3 記号。段の文字数は 10, 10, 7 */
static const char *kbd_pages[4][3] = {
    { "qwertyuiop", "asdfghjkl-",      "zxcvbnm" },
    { "QWERTYUIOP", "ASDFGHJKL_",      "ZXCVBNM" },
    { "1234567890", "-/:;()_&@=",      ".,?!'%#" },
    { "[]{}#%^*+=", "_\\|~<>$\"`:",    ".,?!'-@" },
};

static const char *builtin_dict[] = {
    "google.com", "youtube.com", "ja.wikipedia.org", "yahoo.co.jp",
    "x.com", "github.com", "nicovideo.jp", "amazon.co.jp",
    "rakuten.co.jp", "nhk.or.jp", "weather.yahoo.co.jp", "gbatemp.net",
    "https://", "http://", ".co.jp", ".ne.jp", ".org"
};
#define N_BUILTIN_DICT ((int)(sizeof builtin_dict / sizeof builtin_dict[0]))

/* ローマ字→ひらがな変換テーブル */
typedef struct { const char *rom; const char *hira; } RomajiMap;
static const RomajiMap romaji_table[] = {
    {"ltsu","っ"},{"xtsu","っ"},{"lya","ゃ"},{"lyu","ゅ"},{"lyo","ょ"},{"xya","ゃ"},{"xyu","ゅ"},{"xyo","ょ"},
    {"kya","きゃ"},{"kyu","きゅ"},{"kyo","きょ"},{"sha","しゃ"},{"shu","しゅ"},{"sho","しょ"},
    {"sya","しゃ"},{"syu","しゅ"},{"syo","しょ"},{"cha","ちゃ"},{"chu","ちゅ"},{"cho","ちょ"},
    {"tya","ちゃ"},{"tyu","ちゅ"},{"tyo","ちょ"},{"nya","にゃ"},{"nyu","にゅ"},{"nyo","にょ"},
    {"hya","ひゃ"},{"hyu","ひゅ"},{"hyo","ひょ"},{"mya","みゃ"},{"myu","みゅ"},{"myo","みょ"},
    {"rya","りゃ"},{"ryu","りゅ"},{"ryo","りょ"},{"gya","ぎゃ"},{"gyu","ぎゅ"},{"gyo","ぎょ"},
    {"ja","じゃ"},{"ju","じゅ"},{"jo","じょ"},{"jya","じゃ"},{"jyu","じゅ"},{"jyo","じょ"},
    {"bya","びゃ"},{"byu","びゅ"},{"byo","びょ"},{"pya","ぴゃ"},{"pyu","ぴゅ"},{"pyo","ぴょ"},
    {"shi","し"},{"chi","ち"},{"tsu","つ"},{"fu","ふ"},{"ji","じ"},
    {"ka","か"},{"ki","き"},{"ku","く"},{"ke","け"},{"ko","こ"},
    {"sa","さ"},{"si","し"},{"su","す"},{"se","せ"},{"so","そ"},
    {"ta","た"},{"ti","ち"},{"tu","つ"},{"te","て"},{"to","と"},
    {"na","な"},{"ni","に"},{"nu","ぬ"},{"ne","ね"},{"no","の"},
    {"ha","は"},{"hi","ひ"},{"hu","ふ"},{"he","へ"},{"ho","ほ"},
    {"ma","ま"},{"mi","み"},{"mu","む"},{"me","め"},{"mo","も"},
    {"ya","や"},{"yu","ゆ"},{"yo","よ"},
    {"ra","ら"},{"ri","り"},{"ru","る"},{"re","れ"},{"ro","ろ"},
    {"wa","わ"},{"wo","を"},{"nn","ん"},
    {"ga","が"},{"gi","ぎ"},{"gu","ぐ"},{"ge","げ"},{"go","ご"},
    {"za","ざ"},{"zi","じ"},{"zu","ず"},{"ze","ぜ"},{"zo","ぞ"},
    {"da","だ"},{"di","ぢ"},{"du","づ"},{"de","で"},{"do","ど"},
    {"ba","ば"},{"bi","び"},{"bu","ぶ"},{"be","べ"},{"bo","ぼ"},
    {"pa","ぱ"},{"pi","ぴ"},{"pu","ぷ"},{"pe","ぺ"},{"po","ぽ"},
    {"la","ぁ"},{"li","ぃ"},{"lu","ぅ"},{"le","ぇ"},{"lo","ぉ"},
    {"xa","ぁ"},{"xi","ぃ"},{"xu","ぅ"},{"xe","ぇ"},{"xo","ぉ"},
    {"a","あ"},{"i","い"},{"u","う"},{"e","え"},{"o","お"},
    {"-","ー"},{".","。"},{",","、"}
};
#define N_ROMAJI ((int)(sizeof romaji_table / sizeof romaji_table[0]))

static void kbd_append_str(char *buf, size_t sz, const char *add) {
    size_t cur = strlen(buf);
    size_t alen = strlen(add);
    if (cur + alen < sz) memcpy(buf + cur, add, alen + 1);
}

static void kbd_backspace(char *buf) {
    size_t l = strlen(buf);
    while (l > 0) {
        unsigned char c = (unsigned char)buf[l - 1];
        buf[--l] = 0;
        if ((c & 0xC0) != 0x80) break;
    }
}

/* 末尾のローマ字をひらがなに逐次変換 */
static void kbd_apply_romaji(char *buf, size_t sz) {
    size_t l = strlen(buf);
    if (l == 0) return;

    size_t start = l;
    while (start > 0) {
        unsigned char c = (unsigned char)buf[start - 1];
        if ((c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == ',') start--;
        else break;
    }
    const char *tail = buf + start;
    size_t tlen = l - start;
    if (tlen == 0) return;

    /* 促音「っ」判定 (子音2連続, nn以外) */
    if (tlen >= 2 && tail[0] == tail[1] && tail[0] >= 'a' && tail[0] <= 'z' &&
        tail[0] != 'a' && tail[0] != 'i' && tail[0] != 'u' && tail[0] != 'e' && tail[0] != 'o' && tail[0] != 'n') {
        char rest[32];
        snprintf(rest, sizeof rest, "%s", tail + 1);
        buf[start] = 0;
        kbd_append_str(buf, sz, "っ");
        kbd_append_str(buf, sz, rest);
        return;
    }

    /* 単独 'n' の次が母音・y・n以外なら「ん」に確定 */
    if (tlen >= 2 && tail[0] == 'n' && tail[1] != 'a' && tail[1] != 'i' &&
        tail[1] != 'u' && tail[1] != 'e' && tail[1] != 'o' && tail[1] != 'y' && tail[1] != 'n') {
        char rest[32];
        snprintf(rest, sizeof rest, "%s", tail + 1);
        buf[start] = 0;
        kbd_append_str(buf, sz, "ん");
        kbd_append_str(buf, sz, rest);
        start = strlen(buf) - strlen(rest);
        tail = buf + start;
        tlen = strlen(tail);
    }

    for (int i = 0; i < N_ROMAJI; i++) {
        if (strcmp(tail, romaji_table[i].rom) == 0) {
            buf[start] = 0;
            kbd_append_str(buf, sz, romaji_table[i].hira);
            return;
        }
    }
}

#define CAND_SZ 384

/* ローカル履歴＆辞書から最大3件の予測候補を生成 */
static int build_local_candidates(const char *query, char cands[3][CAND_SZ]) {
    int count = 0;
    if (!query || !query[0]) {
        strcpy(cands[0], "google.com");
        strcpy(cands[1], "youtube.com");
        strcpy(cands[2], "yahoo.co.jp");
        return 3;
    }

    /* 1. 保存された閲覧履歴から一致するURL/タイトルを優先検索 */
    for (int i = 0; i < n_saved_hist && count < 3; i++) {
        const char *u = saved_hist[i].url;
        if (strncmp(u, "https://", 8) == 0) u += 8;
        else if (strncmp(u, "http://", 7) == 0) u += 7;
        if (strncasecmp(u, query, strlen(query)) == 0 || has_ci(saved_hist[i].title, query)) {
            int dup = 0;
            for (int k = 0; k < count; k++) if (strcmp(cands[k], u) == 0) dup = 1;
            if (!dup) {
                snprintf(cands[count++], CAND_SZ, "%s", u);
            }
        }
    }

    /* 2. 内蔵辞書から前方一致補完 */
    for (int i = 0; i < N_BUILTIN_DICT && count < 3; i++) {
        if (strncasecmp(builtin_dict[i], query, strlen(query)) == 0) {
            int dup = 0;
            for (int k = 0; k < count; k++) if (strcmp(cands[k], builtin_dict[i]) == 0) dup = 1;
            if (!dup) {
                snprintf(cands[count++], CAND_SZ, "%s", builtin_dict[i]);
            }
        }
    }
    return count;
}

/* JSON文字列を1つ読む。out が NULL なら読み飛ばすだけ */
static const char *json_str(const char *p, char *out, size_t sz) {
    size_t n = 0;
    for (p++; *p && *p != '"'; p++) {
        if (*p == '\\' && p[1]) p++;
        if (out && n + 1 < sz) out[n++] = *p;
    }
    if (out) out[n] = 0;
    return *p ? p + 1 : p;
}

/* 応答 [["よみ",["候補",...]],...] の全文節をつなげて、候補を最大3件作る */
static int parse_translit(const char *p, char cands[3][CAND_SZ]) {
    int depth = 0, max = 0;
    char seg[3][CAND_SZ];
    int nseg = 0;
    for (int i = 0; i < 3; i++) cands[i][0] = 0;
    while (*p) {
        if (*p == '"') {
            if (depth == 3) {
                if (nseg < 3) p = json_str(p, seg[nseg++], CAND_SZ);
                else p = json_str(p, NULL, 0);
            } else p = json_str(p, NULL, 0);
            continue;
        }
        if (*p == '[') {
            depth++;
            if (depth == 3) nseg = 0;
        } else if (*p == ']') {
            if (depth == 3 && nseg > 0) {
                for (int i = 0; i < 3; i++) {
                    const char *w = seg[i < nseg ? i : 0];
                    size_t l = strlen(cands[i]);
                    if (l + strlen(w) < CAND_SZ) strcpy(cands[i] + l, w);
                }
                if (nseg > max) max = nseg;
            }
            depth--;
        }
        p++;
    }
    return max;
}

/* 末尾の「まだ変換していないかな」の開始位置。fixed より前は確定済み */
static size_t kana_tail_start(const char *buf, size_t fixed) {
    size_t i = strlen(buf);
    while (i >= fixed + 3) {
        const unsigned char *c = (const unsigned char *)buf + i - 3;
        if (c[0] != 0xE3) break;
        unsigned cp = 0x3000u | ((c[1] & 0x3Fu) << 6) | (c[2] & 0x3Fu);
        if (!((cp >= 0x3041 && cp <= 0x3096) || cp == 0x30FC || cp == 0x3001 || cp == 0x3002)) break;
        i -= 3;
    }
    return i;
}

/* Google日本語変換APIから変換候補を最大3件取得 (オンライン時) */
static int fetch_jp_candidates(const char *hiragana, char cands[3][CAND_SZ]) {
    if (!hiragana || !hiragana[0] || !g_curl) return 0;

    char q[1536];
    size_t k = 0;
    for (const char *p = hiragana; *p && k + 4 < sizeof q; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.') q[k++] = (char)c;
        else k += (size_t)snprintf(q + k, 4, "%%%02X", c);
    }
    q[k] = 0;

    char url[1700];
    snprintf(url, sizeof url, "http://www.google.com/transliterate?langpair=ja-Hira%%7Cja&text=%s", q);

    Buf raw = {0};
    char ctype[64], fin[1700];
    if (!fetch(url, NULL, 16384, &raw, ctype, sizeof ctype, fin, sizeof fin, NULL) || !raw.d) {
        free(raw.d);
        return 0;
    }
    int cnt = parse_translit(raw.d, cands);
    free(raw.d);
    return cnt;
}

/* ---------- ソフトキーボード ---------- */
/* 0..26 は文字キー、以降は専用ボタン */
#define KB_NKEYS 27
enum { KB_CAND0 = KB_NKEYS, KB_CANCEL = KB_NKEYS + 3, KB_LEFT, KB_RIGHT, KB_HTTPS, KB_COM, KB_JP,
       KB_SHIFT, KB_DEL, KB_NUM, KB_MODE, KB_SLASH, KB_SPACE, KB_DOT, KB_CONV, KB_OK, KB_COUNT };

#define KB_KEY_Y 82
#define KB_KEY_H 40
#define KB_REPEAT_WAIT 18 /* 長押しで連続入力が始まるまでのフレーム数 */
#define KB_REPEAT_STEP 3

/* 長押しで繰り返すボタン(触れた瞬間に効く) */
static int kbd_repeats(int id) { return id == KB_DEL || id == KB_LEFT || id == KB_RIGHT; }

static char kbd_char(int i, int page) {
    return i < 20 ? kbd_pages[page][i / 10][i % 10] : kbd_pages[page][2][i - 20];
}

/* ボタンの位置。描画と当たり判定で同じものを使う(すき間なく敷き詰める) */
static void kbd_rect(int id, float *x, float *y, float *w, float *h) {
    if (id < KB_NKEYS) {
        *x = id < 20 ? (id % 10) * 32.0f : 48.0f + (id - 20) * 32.0f;
        *y = KB_KEY_Y + (id / 10) * KB_KEY_H; *w = 32; *h = KB_KEY_H;
    } else if (id < KB_CANCEL) {
        int c = id - KB_CAND0;
        *x = c * 107.0f; *y = 32; *w = c == 2 ? 106 : 107; *h = 24;
    } else if (id < KB_SHIFT) {
        static const short tx[] = { 0, 44, 88, 132, 216, 272, 320 };
        int c = id - KB_CANCEL;
        *x = tx[c]; *y = 56; *w = tx[c + 1] - tx[c]; *h = 26;
    } else if (id == KB_SHIFT || id == KB_DEL) {
        *x = id == KB_SHIFT ? 0 : 272; *y = KB_KEY_Y + 2 * KB_KEY_H; *w = 48; *h = KB_KEY_H;
    } else {
        static const short bx[] = { 0, 48, 96, 128, 176, 208, 272, 320 };
        int c = id - KB_NUM;
        *x = bx[c]; *y = 202; *w = bx[c + 1] - bx[c]; *h = 38;
    }
}

static int kbd_hit(int px, int py) {
    for (int i = 0; i < KB_COUNT; i++) {
        float x, y, w, h;
        kbd_rect(i, &x, &y, &w, &h);
        if (px >= x && px < x + w && py >= y && py < y + h) return i;
    }
    return -1;
}

/* 角丸の四角 */
static void kbd_round(float x, float y, float w, float h, float r, u32 c) {
    C2D_DrawRectSolid(x + r, y, 0.0f, w - 2 * r, h, c);
    C2D_DrawRectSolid(x, y + r, 0.0f, r, h - 2 * r, c);
    C2D_DrawRectSolid(x + w - r, y + r, 0.0f, r, h - 2 * r, c);
    C2D_DrawCircleSolid(x + r, y + r, 0.0f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.0f, r, c);
    C2D_DrawCircleSolid(x + r, y + h - r, 0.0f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.0f, r, c);
}

static void kbd_label(float x, float y, float w, float h, const char *s, u32 fg, float scale) {
    C2D_Text t;
    if (!s[0] || !parse_line(&t, kbdBuf, s)) return;
    C2D_TextOptimize(&t);
    float tw = 0, th = 0;
    C2D_TextGetDimensions(&t, scale, scale, &tw, &th);
    if (tw > w - 4) { scale *= (w - 4) / tw; C2D_TextGetDimensions(&t, scale, scale, &tw, &th); }
    C2D_DrawText(&t, C2D_WithColor, x + (w - tw) / 2.0f, y + (h - th) / 2.0f, 0.0f, scale, scale, fg);
}

static void kbd_button(int id, const char *label, u32 bg, u32 fg, float scale, int lit) {
    float x, y, w, h;
    kbd_rect(id, &x, &y, &w, &h);
    kbd_round(x + 2, y + 3, w - 4, h - 4, 4, COL_KBDARK); /* 影 */
    kbd_round(x + 2, y + 2, w - 4, h - 5, 4, lit ? COL_KBACC : bg);
    kbd_label(x, y, w, h - 1, label, lit ? COL_KBKEY : fg, scale);
}

/* s を幅 maxw で折り返し、末尾の最大 maxl 行を描く。戻り値は描いた行数。
   draw が 0 のときは行数を数えるだけ */
static int kbd_wrapped(const char *s, float x, float y, float maxw, float sz, float lh, int maxl, int draw, int cur) {
    int start[600], n = 1, len = (int)strlen(s);
    float w = 0;
    start[0] = 0;
    for (int i = 0; i < len;) {
        int l;
        unsigned cp = utf8_dec(s + i, &l);
        float cw = cp_width(cp) * sz;
        if (w + cw > maxw && w > 0 && n < 599) { start[n++] = i; w = 0; }
        w += cw;
        i += l;
    }
    start[n] = len;
    int cl = 0;
    while (cl + 1 < n && start[cl + 1] <= cur) cl++;
    int first = cl >= maxl ? cl - maxl + 1 : 0;
    int last = first + maxl < n ? first + maxl : n;
    for (int k = first; draw && k < last; k++) {
        char line[520];
        snprintf(line, sizeof line, "%.*s", start[k + 1] - start[k], s + start[k]);
        C2D_Text t;
        if (parse_line(&t, kbdBuf, line)) {
            C2D_TextOptimize(&t);
            C2D_DrawText(&t, C2D_WithColor, x, y + (k - first) * lh, 0.0f, sz, sz, COL_KBINK);
        }
    }
    return last - first;
}

/* 1行だけの欄: カーソルの手前が必ず見えるように左右をずらして描く */
static void kbd_line(const char *s, int cur, float x, float y, float maxw, float sz) {
    int from = 0, to, len = (int)strlen(s), l;
    float w = text_w(s, cur < len ? cur + 1 : len, sz);
    while (w > maxw && from < cur) {
        w -= cp_width(utf8_dec(s + from, &l)) * sz;
        from += l;
    }
    w = 0;
    for (to = from; to < len; to += l) {
        w += cp_width(utf8_dec(s + to, &l)) * sz;
        if (w > maxw) break;
    }
    char line[520];
    snprintf(line, sizeof line, "%.*s", to - from, s + from);
    C2D_Text t;
    if (parse_line(&t, kbdBuf, line)) {
        C2D_TextOptimize(&t);
        C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, sz, sz, COL_KBINK);
    }
}

/* ---------- ページの入力欄とのリアルタイム同期 ---------- */
static int live_idx = -1; /* 入力中の doc.inputs の番号。-1: URL 欄など */

/* 入力欄の値を差し替え、次の描画で文字を作り直させる */
static void set_input_value(int idx, const char *v) {
    Input *in = &doc.inputs[idx];
    if (in->value && strcmp(in->value, v) == 0) return;
    char *nv = strdup(v);
    if (!nv) return;
    free(in->value);
    in->value = nv;
    for (int b = 0; b < nboxes; b++)
        if (boxes[b].kind == BK_INPUT && doc.items[boxes[b].item].a == idx) bpar[b] = 0;
    /* 将来 JavaScript を載せる場合は、ここが input イベントを送る場所 */
}

static int live_box(void) {
    for (int b = 0; b < nboxes; b++)
        if (boxes[b].kind == BK_INPUT && doc.items[boxes[b].item].a == live_idx) return b;
    return -1;
}

/* 入力中の欄が上画面の上寄りに来るようにする(下に余白を残す) */
static void live_scroll(void) {
    int b = live_box();
    if (b < 0) return;
    float cw = W0 * zoom;
    pany = boxes[b].y * zoom - 60.0f;
    if (cw > CANVAS_W) panx = boxes[b].x * zoom - 40.0f; /* 上画面の左端は下画面より外側 */
    clamp_pan();
}

static void live_highlight(void) {
    int b = live_box();
    if (b < 0) return;
    float x = boxes[b].x * zoom + origin_x(), y = boxes[b].y * zoom - pany;
    float w = boxes[b].w * zoom, h = boxes[b].h * zoom;
    C2D_DrawRectSolid(x - 2, y - 2, 0.0f, w + 4, 2, COL_KBACC);
    C2D_DrawRectSolid(x - 2, y + h, 0.0f, w + 4, 2, COL_KBACC);
    C2D_DrawRectSolid(x - 2, y, 0.0f, 2, h, COL_KBACC);
    C2D_DrawRectSolid(x + w, y, 0.0f, 2, h, COL_KBACC);
}

static int ask_text(char *out, size_t sz, const char *init, const char *hint) {
    if (!out || sz < 8) return 0;

    char buf[512];
    buf[0] = 0;
    if (init && *init) snprintf(buf, sizeof buf, "%s", init);

    /* 0:英数, 1:かな(ローマ字入力) */
    int input_mode = 0;
    int shift = 0;            /* 英字の大文字 0:なし, 1:次の1文字だけ, 2:固定 */
    int num = 0;              /* 0:英字, 1:数字, 2:記号 */
    char tail[512] = "";      /* カーソルより右の文字列。buf はカーソルより左 */
    int result = 0, done = 0;
    int blocked = 1;          /* 開いた時点で触れている指(スワイプ)は離すまで無視 */
    int touching = 0;
    int press = -1;           /* 指が乗っているボタン */
    int flash = -1, flash_t = 0; /* 離した直後もしばらく光らせる */
    int del_t = 0, y_t = 0;
    char cands[3][CAND_SZ];
    int n_cands = build_local_candidates(buf, cands);
    size_t fixed_len = strlen(buf); /* ここまでは確定済み(再変換しない) */
    size_t conv_start = 0;          /* 変換候補が置き換える位置 */
    int conv_mode = 0;              /* 1: 候補欄は変換結果 */
    int do_convert = 0;
    const char *msg = NULL;   /* 変換できない理由(候補欄に出す) */

    char last_buf[512];
    snprintf(last_buf, sizeof last_buf, "%s", buf);

    while (!done && aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown();
        u32 kh = hidKeysHeld();
        int del = 0, move = 0, act = -1;
        size_t cap = sizeof buf - strlen(tail); /* buf に使える長さ */

        if (kd & KEY_A) { result = 1; break; }
        if (kd & KEY_B) { result = 0; break; }
        if (kd & KEY_X) input_mode = !input_mode;
        if (kd & KEY_DLEFT) move = -1;
        if (kd & KEY_DRIGHT) move = 1;
        if (kd & KEY_R) do_convert = 1;
        if (kh & KEY_Y) {
            if ((kd & KEY_Y) || (++y_t >= KB_REPEAT_WAIT && y_t % KB_REPEAT_STEP == 0)) del = 1;
        } else y_t = 0;

        if (flash_t > 0) flash_t--;

        /* 文字は指を離した時に入力する(ずれたら離す前に指を動かして直せる)。
           削除と左右は触れた瞬間に効き、押し続けると繰り返す */
        if (!(kh & KEY_TOUCH)) {
            if (touching && press >= 0) {
                if (!kbd_repeats(press)) act = press;
                flash = press;
                flash_t = 8;
            }
            touching = 0;
            blocked = 0;
            press = -1;
        } else if (!blocked) {
            touchPosition tp;
            hidTouchRead(&tp);
            int h = kbd_hit(tp.px, tp.py);
            int fire = 0;
            if (!touching) {
                touching = 1;
                press = h;
                del_t = 0;
                fire = kbd_repeats(press);
            } else if (!kbd_repeats(press)) {
                press = kbd_repeats(h) ? -1 : h;
            } else if (h == press) {
                if (++del_t >= KB_REPEAT_WAIT && del_t % KB_REPEAT_STEP == 0) fire = 1;
            }
            if (fire && press == KB_DEL) del = 1;
            if (fire && press == KB_LEFT) move = -1;
            if (fire && press == KB_RIGHT) move = 1;
        }

        if (move) {
            size_t l = strlen(buf), t = strlen(tail);
            if (move < 0 && l) { /* 左の1文字を tail の先頭へ */
                size_t i = l - 1;
                while (i && ((unsigned char)buf[i] & 0xC0) == 0x80) i--;
                memmove(tail + (l - i), tail, t + 1);
                memcpy(tail, buf + i, l - i);
                buf[i] = 0;
            } else if (move > 0 && t) {
                size_t n = 1;
                while (((unsigned char)tail[n] & 0xC0) == 0x80) n++;
                memcpy(buf + l, tail, n);
                buf[l + n] = 0;
                memmove(tail, tail + n, t - n + 1);
            }
            fixed_len = strlen(buf);
            conv_mode = 0;
            snprintf(last_buf, sizeof last_buf, "%s", buf);
            n_cands = build_local_candidates(buf, cands);
            cap = sizeof buf - strlen(tail);
        }

        if (del) {
            kbd_backspace(buf);
            n_cands = build_local_candidates(buf, cands);
        }

        int page = num ? num + 1 : (shift ? 1 : 0);
        char typed = 0;
        if (act >= 0 && act < KB_NKEYS) typed = kbd_char(act, page);
        else if (act == KB_SLASH) typed = '/';
        else if (act == KB_DOT) typed = '.';

        if (typed) {
            char ch[2] = { typed, 0 };
            kbd_append_str(buf, cap, ch);
            if (input_mode == 1) kbd_apply_romaji(buf, cap);
            if (!num && shift == 1 && act < KB_NKEYS) shift = 0;
            n_cands = build_local_candidates(buf, cands);
        } else if (act == KB_SHIFT) {
            if (num) num = 3 - num; /* 数字 ⇔ 記号 */
            else shift = (shift + 1) % 3;
        } else if (act == KB_NUM) {
            num = num ? 0 : 1;
        } else if (act == KB_LEFT) {
            /* 長押し側で処理済み */
        } else if (act >= KB_CAND0 && act < KB_CANCEL) {
            int idx = act - KB_CAND0;
            if (idx < n_cands) {
                if (conv_mode) {
                    buf[conv_start] = 0;
                    kbd_append_str(buf, cap, cands[idx]);
                } else {
                    tail[0] = 0; /* 予測候補は入力全体を置き換える */
                    snprintf(buf, sizeof buf, "%s", cands[idx]);
                }
                fixed_len = strlen(buf);
                n_cands = build_local_candidates(buf, cands);
            }
        } else if (act == KB_HTTPS || act == KB_COM || act == KB_JP || act == KB_SPACE) {
            kbd_append_str(buf, cap, act == KB_HTTPS ? "https://" : act == KB_COM ? ".com" : act == KB_JP ? ".jp" : " ");
            n_cands = build_local_candidates(buf, cands);
        } else if (act == KB_CONV) {
            do_convert = 1;
        } else if (act == KB_MODE) {
            input_mode = !input_mode;
        } else if (act == KB_OK || act == KB_CANCEL) {
            result = (act == KB_OK);
            done = 1;
        }

        /* 入力が変わったら候補欄は通常の予測に戻る */
        if (strcmp(buf, last_buf) != 0) {
            conv_mode = 0;
            msg = NULL;
            snprintf(last_buf, sizeof last_buf, "%s", buf);
        }
        if (strlen(buf) < fixed_len) fixed_len = strlen(buf);
        if (do_convert) {
            do_convert = 0;
            size_t l = strlen(buf);
            if (input_mode == 1 && l && buf[l - 1] == 'n') { /* 末尾の n は「ん」 */
                buf[l - 1] = 0;
                kbd_append_str(buf, cap, "ん");
                snprintf(last_buf, sizeof last_buf, "%s", buf);
            }
            size_t st = kana_tail_start(buf, fixed_len);
            char found[3][CAND_SZ];
            int got = buf[st] ? fetch_jp_candidates(buf + st, found) : 0;
            if (got > 0) {
                memcpy(cands, found, sizeof found);
                n_cands = got;
                conv_start = st;
                conv_mode = 1;
                msg = NULL;
            } else if (buf[st]) {
                msg = "変換できませんでした(通信を確認)";
            } else {
                msg = input_mode ? "変換するかながありません" : "下の「英数」を「かな」にして入力";
                n_cands = 0;
            }
        }

        if (live_idx >= 0) {
            char now[512];
            snprintf(now, sizeof now, "%s%s", buf, tail);
            set_input_value(live_idx, now);
        }

        /* 描画フレーム */
        char disp[520];
        snprintf(disp, sizeof disp, "%s|%s", buf, tail);
        int cur = (int)strlen(buf);

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

        C2D_TargetClear(topT, COL_BG);
        C2D_SceneBegin(topT);
        draw_page(0);
        C2D_TextBufClear(kbdBuf);
        page = num ? num + 1 : (shift ? 1 : 0);

        /* 上画面はページをそのまま表示する。URL 欄などは長くても確認できるよう、
           上端に細いアドレスバーを重ねる(最大3行) */
        if (live_idx >= 0) {
            live_highlight();
        } else {
            int lines = kbd_wrapped(disp, 0, 0, 376.0f, 0.55f, 17.0f, 3, 0, cur);
            float bh = 8.0f + lines * 17.0f;
            C2D_DrawRectSolid(0.0f, 0.0f, 0.0f, 400.0f, bh + 4.0f, COL_KBBG);
            kbd_round(4.0f, 2.0f, 392.0f, bh, 6, COL_KBKEY);
            kbd_wrapped(disp, 12.0f, 6.0f, 376.0f, 0.55f, 17.0f, 3, 1, cur);
        }

        C2D_TargetClear(botT, COL_KBBG);
        C2D_SceneBegin(botT);

        /* 下画面の入力欄 */
        kbd_round(3.0f, 3.0f, 314.0f, 27.0f, 6, COL_KBKEY);
        kbd_line(disp, cur, 10.0f, 7.0f, 298.0f, 0.6f);

        int lit = touching ? press : (flash_t > 0 ? flash : -1);

        for (int c = 0; c < 3; c++) {
            char short_c[48] = "";
            /* カーソルが途中にある時は、全体を置き換える予測候補を出さない */
            if (c < n_cands && (conv_mode || !tail[0])) shorten(short_c, sizeof short_c, cands[c], conv_mode ? 8 : 11);
            if (short_c[0]) kbd_button(KB_CAND0 + c, short_c, COL_KBKEY, COL_KBACC, 0.48f, lit == KB_CAND0 + c);
        }

        if (msg) {
            kbd_round(2.0f, 34.0f, 316.0f, 21.0f, 4, COL_KBKEY);
            kbd_label(0.0f, 32.0f, 320.0f, 24.0f, msg, COL_KBACC, 0.48f);
        }

        static const struct { int id; const char *label; } tools[] = {
            { KB_CANCEL, "中止" }, { KB_LEFT, "←" }, { KB_RIGHT, "→" },
            { KB_HTTPS, "https://" }, { KB_COM, ".com" }, { KB_JP, ".jp" },
        };
        for (int i = 0; i < 6; i++)
            kbd_button(tools[i].id, tools[i].label, COL_KBSUB, COL_KBINK, 0.5f, lit == tools[i].id);

        for (int i = 0; i < KB_NKEYS; i++) {
            char klabel[2] = { kbd_char(i, page), 0 };
            kbd_button(i, klabel, COL_KBKEY, COL_KBINK, 0.85f, lit == i);
        }
        kbd_button(KB_SHIFT, num == 1 ? "#+=" : num == 2 ? "123" : shift == 2 ? "固定" : "↑",
                   (!num && shift) ? COL_KBKEY : COL_KBSUB, (!num && shift) ? COL_KBACC : COL_KBINK,
                   num || shift == 2 ? 0.5f : 0.8f, lit == KB_SHIFT);
        kbd_button(KB_DEL,   "削除", COL_KBSUB, COL_KBINK, 0.52f, lit == KB_DEL);
        kbd_button(KB_NUM,   num ? "ABC" : "123", COL_KBSUB, COL_KBINK, 0.55f, lit == KB_NUM);
        kbd_button(KB_MODE,  input_mode ? "かな" : "英数", COL_KBSUB, COL_KBINK, 0.52f, lit == KB_MODE);
        kbd_button(KB_SLASH, "/",    COL_KBKEY, COL_KBINK, 0.75f, lit == KB_SLASH);
        kbd_button(KB_SPACE, "空白", COL_KBKEY, COL_KBINK, 0.5f,  lit == KB_SPACE);
        kbd_button(KB_DOT,   ".",    COL_KBKEY, COL_KBINK, 0.85f, lit == KB_DOT);
        kbd_button(KB_CONV,  "漢字変換", COL_KBSUB, COL_KBINK, 0.52f, lit == KB_CONV);
        kbd_button(KB_OK,    "確定", COL_KBACC, COL_KBKEY, 0.55f, lit == KB_OK);

        /* 指で隠れる文字キーは、上に大きく出して見せる */
        if (touching && press >= 0 && press < KB_NKEYS) {
            char klabel[2] = { kbd_char(press, page), 0 };
            float x, y, w, h;
            kbd_rect(press, &x, &y, &w, &h);
            float bx = x - 10;
            if (bx < 0) bx = 0;
            if (bx > 268) bx = 268;
            kbd_round(bx, y - 48, 52.0f, 48.0f, 8, COL_KBACC);
            kbd_label(bx, y - 48, 52.0f, 48.0f, klabel, COL_KBKEY, 1.2f);
        }

        C3D_FrameEnd(0);
    }

    /* カーソルより右の文字列を戻す */
    kbd_append_str(buf, sizeof buf, tail);

    hidScanInput();
    ui_dirty = 1;

    /* ページの入力欄は、空にして確定することもできる */
    if (result && (buf[0] || live_idx >= 0)) {
        snprintf(out, sz, "%s", buf);
        return 1;
    }
    return 0;
}

/* ---------- JavaScript の動作確認 ----------
   URL 欄に jstest で自己診断、js:コード で1行実行 */
static void html_escape(char *dst, size_t dsz, const char *src) {
    size_t k = 0;
    for (; *src && k + 8 < dsz; src++) {
        const char *e = *src == '<' ? "&lt;" : *src == '>' ? "&gt;" : *src == '&' ? "&amp;" : *src == '\n' ? "<br>" : NULL;
        if (e) k += (size_t)snprintf(dst + k, dsz - k, "%s", e);
        else dst[k++] = *src;
    }
    dst[k] = 0;
}

static void show_js_page(const char *code) {
    static const char *tests[] = {
        "1+2*3",
        "[1,2,3].map(x=>x*x).join(',')",
        "console.log('こんにちは'); 'ok'",
        "/a(\\d+)/.exec('a42')[1]",
        "function f(){f()} f()",
        "let s=0; for(let i=0;i<300000;i++) s+=i; s",
    };
    static char page[4000];
    char out[300], esc_in[200], esc_out[500];
    int n = code ? 1 : (int)(sizeof tests / sizeof tests[0]);
    size_t k = (size_t)snprintf(page, sizeof page, "<h2>JavaScript テスト</h2>");
    for (int i = 0; i < n && k + 800 < sizeof page; i++) {
        const char *c = code ? code : tests[i];
        u64 t0 = osGetTime();
        js_run(c, out, sizeof out);
        unsigned ms = (unsigned)(osGetTime() - t0);
        html_escape(esc_in, sizeof esc_in, c);
        html_escape(esc_out, sizeof esc_out, out);
        k += (size_t)snprintf(page + k, sizeof page - k, "<p><b>%s</b><br>→ %s (%u ms)</p>", esc_in, esc_out, ms);
    }
    Doc nd;
    doc_init(&nd);
    doc_parse(&nd, page, "http://localhost/");
    install_doc(&nd, "");
    default_view();
    sync_cur_tab_state();
}

static void show_js_test_page(void);

static void go_input(const char *in) {
    while (isspace((unsigned char)*in)) in++;
    if (!*in) return;

    if (strcasecmp(in, "home") == 0) {
        show_welcome_page();
        return;
    }
    if (strcasecmp(in, "jstest") == 0) { show_js_page(NULL); return; }
    if (strncasecmp(in, "js:", 3) == 0) { show_js_page(in + 3); return; }
    if (strcasecmp(in, "jspage") == 0) { show_js_test_page(); return; }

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

/* ---------- JavaScript テストページ(URL 欄に jspage) ---------- */
static const char JS_TEST_PAGE[] =
    "<h2>JSページテスト</h2>"
    "<p id=\"msg\">まだ押していません</p>"
    "<p><input type=\"text\" id=\"who\" name=\"who\" size=\"16\"> "
    "<input type=\"button\" id=\"hello\" name=\"hello\" value=\"あいさつ\"></p>"
    "<p><input type=\"button\" id=\"add\" name=\"add\" value=\"数える\" onclick=\"count()\"></p>"
    "<p id=\"num\">0</p>"
    "<script>"
    "var n = 0;"
    "function count() { n++; document.getElementById('num').textContent = n; }"
    "document.getElementById('hello').addEventListener('click', function () {"
    "  var w = document.getElementById('who').value;"
    "  document.getElementById('msg').textContent = 'こんにちは、' + (w || '名無し') + 'さん';"
    "  console.log('click: ' + w);"
    "});"
    "console.log('読み込みOK');"
    "</script>";

/* JavaScript 側の HTML を読み直して表示する。表示位置はそのまま */
static void js_page_refresh(void) {
    char *html = js_page_render();
    if (!html) return;
    float z = zoom, x = panx, y = pany;
    Doc nd;
    doc_init(&nd);
    doc_parse(&nd, html, "http://localhost/");
    js_reinstall = 1;
    install_doc(&nd, "");
    js_reinstall = 0;
    zoom = z; panx = x; pany = y;
    clamp_pan();
    sync_cur_tab_state();
    free(html);
}

static void show_js_test_page(void) {
    if (!js_page_open(JS_TEST_PAGE)) return;
    default_view();
    js_page_refresh();
}

/* ボタンが押された: 入力欄の中身を渡してから click を発火する */
static void js_click(const char *id) {
    for (int i = 0; i < doc.ninputs; i++) {
        const Input *in = &doc.inputs[i];
        if ((in->type == 'T' || in->type == 'P') && in->name && in->name[0])
            js_page_set_value(in->name, in->value ? in->value : "");
    }
    js_page_event(id, "click");
    js_page_refresh();
}

static void activate_input(int idx) {
    Input *in = &doc.inputs[idx];
    if (in->type == 'T' || in->type == 'P') {
        char buf[512];
        char *before = strdup(in->value ? in->value : ""); /* 中止したら戻す */
        if (!before) return;
        live_idx = idx;
        live_scroll();
        int ok = ask_text(buf, sizeof buf, before, in->name && in->name[0] ? in->name : "入力");
        live_idx = -1;
        set_input_value(idx, ""); /* 値を一度変えて、通常の表示で作り直させる */
        set_input_value(idx, ok ? buf : before);
        free(before);
        if (!ok || !buf[0]) return;
        int cnt = 0;
        for (int i = 0; i < doc.ninputs; i++)
            if (doc.inputs[i].form == in->form && (doc.inputs[i].type == 'T' || doc.inputs[i].type == 'P')) cnt++;
        if (in->form >= 0 && cnt == 1) submit_form(in->form, -1);
    } else if (in->type == 'B' && js_page_active() && in->name && in->name[0]) {
        js_click(in->name); /* 今は name と id が同じボタンだけ */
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
    if ((int)doc.items[bx->item].a == live_idx) {
        float total = 0;
        int l;
        for (const char *p = v; *p; p += l) {
            unsigned cp = utf8_dec(p, &l);
            total += cp_width(masked ? '*' : cp) * sz;
        }
        while (*v && total > avail) {
            unsigned cp = utf8_dec(v, &l);
            total -= cp_width(masked ? '*' : cp) * sz;
            v += l;
        }
    }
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

/* ---------- お気に入り ---------- */
#define BOOK_MAX 100
static SavedHistItem books[BOOK_MAX];
static int n_books = 0, book_scroll = 0, book_delete = 0;

static void clear_cookies(void) {
    if (g_curl) curl_easy_setopt(g_curl, CURLOPT_COOKIELIST, "ALL");
    remove(COOKIE_FILE);
    snprintf(status, sizeof status, "Cookieをすべて削除しました");
    ui_dirty = 1;
}

static void save_books(void) {
    ensure_data_dir();
    FILE *fp = fopen(BOOK_FILE, "w");
    if (!fp) { snprintf(status, sizeof status, "お気に入りを保存できません"); return; }
    for (int i = 0; i < n_books; i++) fprintf(fp, "%s\t%s\n", books[i].title, books[i].url);
    fclose(fp);
}

static void load_books(void) {
    FILE *fp = fopen(BOOK_FILE, "r");
    if (!fp) return;
    static char line[TITLE_MAX + URL_MAX + 8];
    while (n_books < BOOK_MAX && fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        if (!tab || !tab[1]) continue;
        *tab = 0;
        snprintf(books[n_books].title, TITLE_MAX, "%.*s", TITLE_MAX - 1, line);
        snprintf(books[n_books].url, URL_MAX, "%.*s", URL_MAX - 1, tab + 1);
        n_books++;
    }
    fclose(fp);
}

static void add_book(void) {
    if (!cur_url[0]) { snprintf(status, sizeof status, "登録するページがありません"); return; }
    for (int i = 0; i < n_books; i++)
        if (!strcmp(books[i].url, cur_url)) { snprintf(status, sizeof status, "登録済みです"); return; }
    if (n_books >= BOOK_MAX) { snprintf(status, sizeof status, "お気に入りは100件までです"); return; }
    snprintf(books[n_books].url, URL_MAX, "%.*s", URL_MAX - 1, cur_url);
    snprintf(books[n_books].title, TITLE_MAX, "%.*s", TITLE_MAX - 1, doc.title[0] ? doc.title : cur_url);
    for (char *c = books[n_books].title; *c; c++)
        if (*c == '\t' || *c == '\r' || *c == '\n') *c = ' ';
    n_books++;
    save_books();
    snprintf(status, sizeof status, "お気に入りに登録しました");
}

static void remove_book(int i) {
    memmove(&books[i], &books[i + 1], (size_t)(n_books - i - 1) * sizeof books[0]);
    n_books--;
    if (book_scroll >= n_books && book_scroll >= 4) book_scroll -= 4;
    save_books();
}

/* ---------- 履歴画面(上下の画面をつなげた1本の一覧) ---------- */
#define HV_ROW 34
#define HV_TOP_Y 22   /* 上画面の見出しの下 */
#define HV_TOP_H (240 - HV_TOP_Y)
#define HV_BOT_H 204  /* 下画面の操作バーより上 */

static void hv_text(C2D_TextBuf tb, const char *s, float x, float y, float sz, u32 c) {
    C2D_Text t;
    if (!parse_line(&t, tb, s)) return;
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, sz, sz, c);
}

/* 一覧のうち scroll から height 分を、画面の (ox, oy) に描く */
static void hv_rows(C2D_TextBuf tb, int scroll, int height, float ox, float oy, int sel) {
    int i = scroll > 0 ? scroll / HV_ROW : 0;
    for (; i < n_saved_hist && i * HV_ROW < scroll + height; i++) {
        float y = oy + i * HV_ROW - scroll;
        C2D_DrawRectSolid(ox + 4, y + 1, 0.0f, 312, HV_ROW - 2,
                          i == sel ? (dark_theme ? C2D_Color32(50, 70, 110, 255) : C2D_Color32(200, 220, 255, 255)) : COL_CARD);
        char title[64], url[64];
        shorten(title, sizeof title, saved_hist[i].title, 30);
        shorten(url, sizeof url, saved_hist[i].url, 44);
        hv_text(tb, title, ox + 10, y + 3, 0.45f, COL_TEXT);
        hv_text(tb, url, ox + 10, y + 19, 0.34f, COL_LINK);
        hv_text(tb, "×", ox + 296, y + 8, 0.55f, COL_DANGER);
    }
}

static void hv_delete(int i) {
    memmove(&saved_hist[i], &saved_hist[i + 1], (size_t)(n_saved_hist - i - 1) * sizeof saved_hist[0]);
    n_saved_hist--;
    save_history_file();
}

/* 開くURLが選ばれたら 1 を返す */
static int show_history(char *out, size_t outsz) {
    C2D_TextBuf tb = C2D_TextBufNew(4096);
    if (!tb) return 0;
    int scroll = 0, sel = 0, confirm = 0, result = 0;
    int touching = 0, moved = 0, sx = 0, sy = 0, ly = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), rep_ = hidKeysDownRepeat(), kh = hidKeysHeld(), ku = hidKeysUp();
        int open = -1, del = -1;

        if (confirm) {
            if (kd & KEY_A) { clear_saved_history(); confirm = 0; scroll = sel = 0; }
            else if (kd & KEY_B) confirm = 0;
            touching = 0;
        } else {
            if (kd & KEY_B) break;
            int old = sel;
            if (rep_ & KEY_DUP) sel--;
            if (rep_ & KEY_DDOWN) sel++;
            if (rep_ & KEY_DLEFT) sel -= 6;
            if (rep_ & KEY_DRIGHT) sel += 6;
            if (sel >= n_saved_hist) sel = n_saved_hist - 1;
            if (sel < 0) sel = 0;
            if (sel != old) { /* 選んだ行が見えるようにする(下画面まで使う) */
                if (sel * HV_ROW < scroll) scroll = sel * HV_ROW;
                if ((sel + 1) * HV_ROW > scroll + HV_TOP_H + HV_BOT_H)
                    scroll = (sel + 1) * HV_ROW - HV_TOP_H - HV_BOT_H;
            }
            circlePosition cp;
            hidCircleRead(&cp);
            if (cp.dy > 25 || cp.dy < -25) scroll -= cp.dy / 12;
            if (n_saved_hist && (kd & KEY_A)) open = sel;
            if (n_saved_hist && (kd & KEY_X)) del = sel;

            touchPosition tp;
            if (kd & KEY_TOUCH) {
                hidTouchRead(&tp);
                touching = 1; moved = 0; sx = tp.px; sy = ly = tp.py;
            } else if (touching && (kh & KEY_TOUCH)) {
                hidTouchRead(&tp);
                if (abs(tp.py - sy) > 6 || abs(tp.px - sx) > 6) moved = 1;
                if (moved && sy < HV_BOT_H) scroll -= tp.py - ly; /* 指で引っぱってスクロール */
                ly = tp.py;
            } else if (touching && (ku & KEY_TOUCH)) {
                touching = 0;
                if (!moved) {
                    if (sy >= HV_BOT_H) {
                        if (sx < 160) { if (n_saved_hist) confirm = 1; }
                        else break;
                    } else {
                        int y = scroll + HV_TOP_H + sy;
                        int i = y >= 0 ? y / HV_ROW : -1;
                        if (i >= 0 && i < n_saved_hist) {
                            sel = i;
                            if (sx >= 284) del = i; else open = i;
                        }
                    }
                }
            }
        }
        if (open >= 0) { snprintf(out, outsz, "%s", saved_hist[open].url); result = 1; break; }
        if (del >= 0) {
            hv_delete(del);
            if (sel >= n_saved_hist) sel = n_saved_hist ? n_saved_hist - 1 : 0;
        }
        /* 少ない件数でも下画面まで引き下ろして触れるようにする */
        int max = n_saved_hist * HV_ROW - HV_TOP_H - HV_BOT_H;
        if (max < 0) max = 0;
        if (scroll > max) scroll = max;
        if (scroll < -HV_TOP_H) scroll = -HV_TOP_H;

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TextBufClear(tb);
        u32 bg = COL_PAGE;
        C2D_TargetClear(topT, bg);
        C2D_SceneBegin(topT);
        hv_rows(tb, scroll, HV_TOP_H, 40.0f, HV_TOP_Y, sel);
        C2D_DrawRectSolid(0, 0, 0.0f, 400, HV_TOP_Y, COL_TB);
        char head[96];
        snprintf(head, sizeof head, "履歴 %d件   A:開く  X:削除  B:戻る", n_saved_hist);
        hv_text(tb, head, 10, 3, 0.45f, COL_TBTX);

        C2D_TargetClear(botT, bg);
        C2D_SceneBegin(botT);
        hv_rows(tb, scroll + HV_TOP_H, HV_BOT_H, 0.0f, 0.0f, sel);
        if (!n_saved_hist) hv_text(tb, "履歴はありません", 100, 90, 0.5f, COL_TEXT);
        C2D_DrawRectSolid(0, HV_BOT_H, 0.0f, 320, 240 - HV_BOT_H, COL_TB);
        C2D_DrawRectSolid(8, HV_BOT_H + 5, 0.0f, 144, 26, COL_DANGER);
        C2D_DrawRectSolid(168, HV_BOT_H + 5, 0.0f, 144, 26, COL_BORD);
        hv_text(tb, "すべて削除", 46, HV_BOT_H + 10, 0.48f, COL_TBTX);
        hv_text(tb, "戻る", 224, HV_BOT_H + 10, 0.48f, COL_TBTX);
        if (confirm) {
            C2D_DrawRectSolid(20, 50, 0.0f, 280, 110, COL_CARD);
            hv_text(tb, "履歴をすべて削除しますか？", 40, 64, 0.55f, COL_TEXT);
            hv_text(tb, "元に戻せません", 40, 92, 0.45f, COL_DANGER);
            hv_text(tb, "A: 削除    B: 撤回", 40, 128, 0.55f, COL_TEXT);
        }
        C3D_FrameEnd(0);
    }
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C3D_FrameEnd(0);
    C2D_TextBufDelete(tb);
    ui_dirty = 1;
    return result;
}

/* ---------- 画像メニュー / 拡大表示 / 保存 ---------- */
#define IMG_FULL_BYTES (8 * 1024 * 1024)
#define DL_DIR DATA_DIR "/downloads"

static void iv_text(C2D_TextBuf tb, const char *s, float x, float y, float sz, u32 c) {
    C2D_Text t;
    if (!parse_line(&t, tb, s)) return;
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.0f, sz, sz, c);
}

static void iv_message(C2D_TextBuf tb, const char *msg) {
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C2D_TextBufClear(tb);
    C2D_TargetClear(botT, C2D_Color32(20, 22, 30, 255));
    C2D_SceneBegin(botT);
    iv_text(tb, msg, 20, 110, 0.5f, C2D_Color32(255, 255, 255, 255));
    C3D_FrameEnd(0);
}

/* 元の画像を受信する。失敗したら 0 (msg に理由) */
static int iv_fetch(int idx, Buf *raw, char *msg, size_t msz) {
    char ct[64] = "", fin[URL_MAX];
    long code = 0;
    if (!fetch(doc.imgs[idx].url, NULL, IMG_FULL_BYTES, raw, ct, sizeof ct, fin, sizeof fin, &code) ||
        !raw->d || code >= 400) {
        snprintf(msg, msz, "受信に失敗しました (HTTP %ld)", code);
    } else if (raw->n >= IMG_FULL_BYTES) {
        snprintf(msg, msz, "画像が大きすぎます (8MBまで)");
    } else {
        return 1;
    }
    free(raw->d);
    memset(raw, 0, sizeof *raw);
    return 0;
}

static void iv_download(C2D_TextBuf tb, int idx, char *msg, size_t msz) {
    iv_message(tb, "ダウンロード中...");
    Buf raw = {0};
    if (!iv_fetch(idx, &raw, msg, msz)) return;
    const unsigned char *d = (const unsigned char *)raw.d;
    const char *ext = "bin";
    if (raw.n > 12) {
        if (!memcmp(d, "\x89PNG", 4)) ext = "png";
        else if (d[0] == 0xFF && d[1] == 0xD8) ext = "jpg";
        else if (!memcmp(d, "GIF8", 4)) ext = "gif";
        else if (is_webp_data(d, raw.n)) ext = "webp";
    }
    if (!strcmp(ext, "bin")) {
        snprintf(msg, msz, "対応していない形式です");
        free(raw.d);
        return;
    }
    ensure_data_dir();
    mkdir(DL_DIR, 0777);
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char name[80], path[160];
    strftime(name, sizeof name, "img_%Y%m%d_%H%M%S", tm);
    snprintf(path, sizeof path, DL_DIR "/%s.%s", name, ext);
    FILE *fp = fopen(path, "wb");
    int ok = fp && fwrite(raw.d, 1, raw.n, fp) == raw.n;
    if (fp) ok = fclose(fp) == 0 && ok;
    free(raw.d);
    if (ok) snprintf(msg, msz, "保存: downloads/%s.%s", name, ext);
    else { remove(path); snprintf(msg, msz, "保存に失敗しました"); }
}

/* その画像だけを表示する。ページの状態には触らないので、戻っても再読込しない */
static void iv_view(C2D_TextBuf tb, int idx, char *msg, size_t msz) {
    iv_message(tb, "画像を読み込み中...");
    Buf raw = {0};
    if (!iv_fetch(idx, &raw, msg, msz)) return;
    const unsigned char *d = (const unsigned char *)raw.d;
    int w = 0, h = 0, comp = 0, webp = is_webp_data(d, raw.n);
    unsigned char *px = NULL, *small = NULL;
    int ok = webp ? WebPGetInfo(d, raw.n, &w, &h) : stbi_info_from_memory(d, (int)raw.n, &w, &h, &comp);
    if (ok && w > 0 && h > 0 && (long long)w * h <= max_img_pixels)
        px = webp ? WebPDecodeRGBA(d, raw.n, &w, &h) : stbi_load_from_memory(d, (int)raw.n, &w, &h, &comp, 4);
    free(raw.d);
    if (!px) { snprintf(msg, msz, "この画像は表示できません (%dx%d)", w, h); return; }

    int nw = w, nh = h;
    if (w > 1024 || h > 1024) {
        float f = 1024.0f / (float)(w > h ? w : h);
        nw = (int)(w * f); nh = (int)(h * f);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        small = downscale(px, w, h, nw, nh);
    }
    C3D_Tex tex;
    int made = (nw == w && nh == h) || small;
    if (made) made = C3D_TexInit(&tex, (u16)pow2_ge((unsigned)nw), (u16)pow2_ge((unsigned)nh), GPU_RGBA5551);
    if (made) swizzle_rgba5551(small ? small : px, nw, nh, &tex);
    free(small);
    if (webp) WebPFree(px); else stbi_image_free(px);
    if (!made) { snprintf(msg, msz, "メモリが足りません"); return; }
    GSPGPU_FlushDataCache(tex.data, tex.size);
    C3D_TexSetFilter(&tex, GPU_LINEAR, GPU_LINEAR);
    Tex3DS_SubTexture sub = { (u16)nw, (u16)nh, 0.0f, 1.0f,
                              (float)nw / tex.width, 1.0f - (float)nh / tex.height };
    C2D_Image im = { &tex, &sub };

    float zf = 1.0f, cx = nw / 2.0f, cy = nh / 2.0f;
    int both = 0, lx = 0, ly = 0, touching = 0;
    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), kh = hidKeysHeld();
        if (kd & KEY_B) break;
        if (kd & KEY_Y) both = !both;
        if (kd & KEY_A) { zf = 1.0f; cx = nw / 2.0f; cy = nh / 2.0f; }
        if (kh & KEY_R) zf *= 1.04f;
        if (kh & KEY_L) zf /= 1.04f;
        if (zf > 10.0f) zf = 10.0f;
        if (zf < 0.5f) zf = 0.5f;

        float H = both ? 480.0f : 240.0f;
        float fit = 400.0f / nw;
        if (nh * fit > H) fit = H / nh;
        float sc = fit * zf;

        circlePosition cp;
        hidCircleRead(&cp);
        if (cp.dx > 25 || cp.dx < -25) cx += cp.dx / 20.0f / sc;
        if (cp.dy > 25 || cp.dy < -25) cy -= cp.dy / 20.0f / sc;
        if (kh & KEY_DLEFT) cx -= 6 / sc;
        if (kh & KEY_DRIGHT) cx += 6 / sc;
        if (kh & KEY_DUP) cy -= 6 / sc;
        if (kh & KEY_DDOWN) cy += 6 / sc;
        touchPosition tp;
        if (kh & KEY_TOUCH) {
            hidTouchRead(&tp);
            if (touching) { cx -= (tp.px - lx) / sc; cy -= (tp.py - ly) / sc; }
            lx = tp.px; ly = tp.py; touching = 1;
        } else {
            touching = 0;
        }
        /* 画面より小さい向きは中央、大きい向きは端まで */
        if (nw * sc <= 400.0f) cx = nw / 2.0f;
        else { float m = 200.0f / sc; cx = cx < m ? m : cx > nw - m ? nw - m : cx; }
        if (nh * sc <= H) cy = nh / 2.0f;
        else { float m = H / 2 / sc; cy = cy < m ? m : cy > nh - m ? nh - m : cy; }

        float x = 200.0f - cx * sc, y = H / 2 - cy * sc;
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TextBufClear(tb);
        C2D_TargetClear(topT, C2D_Color32(0, 0, 0, 255));
        C2D_SceneBegin(topT);
        C2D_DrawImageAt(im, x, y, 0.0f, NULL, sc, sc);
        C2D_TargetClear(botT, C2D_Color32(0, 0, 0, 255));
        C2D_SceneBegin(botT);
        if (both) C2D_DrawImageAt(im, x - 40.0f, y - 240.0f, 0.0f, NULL, sc, sc);
        iv_text(tb, "L/R:縮小拡大  A:全体  Y:上下画面  B:戻る", 8, 220, 0.42f, C2D_Color32(255, 255, 255, 255));
        C3D_FrameEnd(0);
    }
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW); /* GPU がテクスチャを使い終わるのを待つ */
    C3D_FrameEnd(0);
    C3D_TexDelete(&tex);
}

static void image_menu(int idx) {
    if (idx < 0 || idx >= nist) return;
    C2D_TextBuf tb = C2D_TextBufNew(1024);
    if (!tb) return;
    static const char *labels[] = { "拡大表示", "ダウンロード", "とじる" };
    int cur = 0;
    char msg[128] = "";
    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown();
        int act = -1;
        if (kd & KEY_B) break;
        if (kd & KEY_DUP) cur = (cur + 2) % 3;
        if (kd & KEY_DDOWN) cur = (cur + 1) % 3;
        if (kd & KEY_A) act = cur;
        if (kd & KEY_TOUCH) {
            touchPosition tp;
            hidTouchRead(&tp);
            for (int i = 0; i < 3; i++)
                if (tp.px >= 40 && tp.px <= 280 && tp.py >= 40 + i * 50 && tp.py <= 80 + i * 50) act = cur = i;
        }
        if (act == 2) break;
        if (act == 0) { msg[0] = 0; iv_view(tb, idx, msg, sizeof msg); continue; }
        if (act == 1) { iv_download(tb, idx, msg, sizeof msg); continue; }

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TextBufClear(tb);
        C2D_TargetClear(topT, C2D_Color32(20, 22, 30, 255));
        C2D_SceneBegin(topT);
        if (ist[idx].st == 1) {
            float sc = 380.0f / ist[idx].sub.width;
            if (ist[idx].sub.height * sc > 220.0f) sc = 220.0f / ist[idx].sub.height;
            C2D_DrawImageAt(ist[idx].im, 200 - ist[idx].sub.width * sc / 2, 120 - ist[idx].sub.height * sc / 2,
                            0.0f, NULL, sc, sc);
        }
        C2D_TargetClear(botT, COL_PAGE);
        C2D_SceneBegin(botT);
        for (int i = 0; i < 3; i++) {
            C2D_DrawRectSolid(40, 40 + i * 50, 0.0f, 240, 40, i == cur ? COL_TB : COL_BORD);
            iv_text(tb, labels[i], 110, 50 + i * 50, 0.55f, COL_TBTX);
        }
        iv_text(tb, msg, 12, 200, 0.42f, COL_TEXT);
        C3D_FrameEnd(0);
    }
    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    C3D_FrameEnd(0);
    C2D_TextBufDelete(tb);
    ui_dirty = 1;
}

#define LONG_PRESS_MS 500

/* 画面上の位置(cx, cy)にある画像の番号。無ければ -1 */
static int image_at(float cx, float cy) {
    float wx = (cx - origin_x()) / zoom, wy = (cy + pany) / zoom;
    for (int l = line_at(wy); l < nll && lls[l].y <= wy; l++)
        for (int b = lls[l].first; b < lls[l].last; b++) {
            const Box *bx = &boxes[b];
            if (bx->kind == BK_IMG && wx >= bx->x && wx <= bx->x + bx->w && wy >= bx->y && wy <= bx->y + bx->h)
                return doc.items[bx->item].a;
        }
    return -1;
}

/* ---------- テーマ ---------- */
#define THEME_FILE DATA_DIR "/theme.txt"
static void load_theme(void) {
    FILE *fp = fopen(THEME_FILE, "r");
    if (!fp) return;
    dark_theme = fgetc(fp) == '1';
    fclose(fp);
}

static void toggle_theme(void) {
    dark_theme = !dark_theme;
    ensure_data_dir();
    FILE *fp = fopen(THEME_FILE, "w");
    if (fp) { fputc(dark_theme ? '1' : '0', fp); fclose(fp); }
    ui_dirty = 1;
}

/* ハンバーガーメニューのオーバーレイ描画 */
static void draw_menu_overlay(void) {
    if (menu_mode == MENU_NONE) return;
    C2D_TextBufClear(menuBuf);

    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 186.0f, (dark_theme ? C2D_Color32(34, 36, 43, 252) : C2D_Color32(248, 250, 254, 252)));
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 24.0f, COL_TB);
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 300.0f, 1.0f, COL_BORD);
    C2D_DrawRectSolid(10.0f, 193.0f, 0.0f, 300.0f, 1.0f, COL_BORD);
    C2D_DrawRectSolid(10.0f, 8.0f, 0.0f, 1.0f, 186.0f, COL_BORD);
    C2D_DrawRectSolid(309.0f, 8.0f, 0.0f, 1.0f, 186.0f, COL_BORD);

    const char *header = "メニュー";
    if (menu_mode == MENU_TABS) header = "タブ管理 (最大5つ)";
    else if (menu_mode == MENU_SETTINGS) header = "設定";
    else if (menu_mode == MENU_BOOK) header = book_delete ? "お気に入り(タップで削除)" : "お気に入り";
    draw_menu_text(header, 18.0f, 12.0f, 0.48f, COL_TBTX);
    draw_menu_btn(274.0f, 10.0f, 32.0f, 20.0f, "×", COL_DANGER);

    if (menu_mode == MENU_MAIN) {
        draw_menu_btn(24.0f, 38.0f, 272.0f, 30.0f, "タブ一覧 / 新規タブ", COL_TB);
        char hlabel[64];
        snprintf(hlabel, sizeof hlabel, "お気に入り (%d件)", n_books);
        draw_menu_btn(24.0f, 72.0f, 272.0f, 30.0f, hlabel, COL_TB);
        snprintf(hlabel, sizeof hlabel, "履歴を見る (%d件)", n_saved_hist);
        draw_menu_btn(24.0f, 106.0f, 272.0f, 30.0f, hlabel, COL_TB);
        draw_menu_btn(24.0f, 140.0f, 272.0f, 30.0f, "設定 (検索エンジン・画像・Cookie)", COL_TB);
        draw_menu_text("ヒント: 下画面の上端から下スワイプでURL入力", 24.0f, 176.0f, 0.38f, COL_TEXT);
    } else if (menu_mode == MENU_TABS) {
        for (int i = 0; i < MAX_TABS; i++) {
            float y = 36.0f + i * 25.0f;
            u32 row_bg = (i == cur_tab) ? (dark_theme ? C2D_Color32(50, 70, 110, 255) : C2D_Color32(215, 228, 255, 255)) : COL_PAGE;
            C2D_DrawRectSolid(18.0f, y, 0.0f, 246.0f, 22.0f, row_bg);
            char lbl[64], short_t[44];
            if (tabs[i].used) {
                shorten(short_t, sizeof short_t, tabs[i].title, 26);
                snprintf(lbl, sizeof lbl, "%s%d: %s", (i == cur_tab) ? "●" : "  ", i + 1, short_t);
            } else {
                snprintf(lbl, sizeof lbl, "  %d: (空きタブ - タップで新規)", i + 1);
            }
            draw_menu_text(lbl, 22.0f, y + 4.0f, 0.42f, COL_TEXT);
            if (tabs[i].used) {
                draw_menu_btn(268.0f, y, 34.0f, 22.0f, "消", COL_DANGER);
            }
        }
        draw_menu_btn(18.0f, 162.0f, 136.0f, 24.0f, "+ 新規タブ", COL_TB);
        draw_menu_btn(166.0f, 162.0f, 136.0f, 24.0f, "戻る", COL_BORD);
    } else if (confirm_clear) {
        draw_menu_text(confirm_clear == 2 ? "Cookieをすべて削除しますか？" : "履歴をすべて削除しますか？", 40.0f, 60.0f, 0.55f, COL_TEXT);
        draw_menu_text(confirm_clear == 2 ? "ログイン状態も消えます" : "元に戻せません", 40.0f, 88.0f, 0.45f, COL_DANGER);
        draw_menu_text("A: 削除    B: 撤回", 40.0f, 130.0f, 0.55f, COL_TEXT);
    } else if (menu_mode == MENU_BOOK) {
        if (n_books == 0) draw_menu_text("まだ登録がありません", 24.0f, 70.0f, 0.46f, COL_TEXT);
        for (int r = 0; r < 4 && book_scroll + r < n_books; r++) {
            float y = 38.0f + r * 30.0f;
            C2D_DrawRectSolid(18.0f, y, 0.0f, 284.0f, 26.0f,
                              book_delete ? (dark_theme ? C2D_Color32(90, 40, 40, 255) : C2D_Color32(255, 225, 225, 255)) : COL_PAGE);
            char stitle[56];
            shorten(stitle, sizeof stitle, books[book_scroll + r].title, 34);
            draw_menu_text(stitle, 22.0f, y + 6.0f, 0.42f, COL_LINK);
        }
        draw_menu_btn(18.0f, 162.0f, 50.0f, 24.0f, "前へ", COL_TB);
        draw_menu_btn(72.0f, 162.0f, 50.0f, 24.0f, "次へ", COL_TB);
        draw_menu_btn(128.0f, 162.0f, 62.0f, 24.0f, "登録", COL_OK);
        draw_menu_btn(194.0f, 162.0f, 54.0f, 24.0f, book_delete ? "完了" : "削除", COL_DANGER);
        draw_menu_btn(252.0f, 162.0f, 50.0f, 24.0f, "戻る", COL_BORD);
    } else if (menu_mode == MENU_SETTINGS) {
        char elbl[64];
        snprintf(elbl, sizeof elbl, "検索エンジン: %s (タップで切替)", engines[engine].name);
        draw_menu_btn(20.0f, 38.0f, 280.0f, 24.0f, elbl, COL_TB);

        char ilbl[64];
        snprintf(ilbl, sizeof ilbl, "画像の自動読み込み: %s", enable_images ? "ON (有効)" : "OFF (テキストのみ)");
        draw_menu_btn(20.0f, 64.0f, 280.0f, 24.0f, ilbl, enable_images ? COL_TB : COL_BORD);

        char mlbl[64];
        if (is_new3ds) snprintf(mlbl, sizeof mlbl, "拡張メモリ再起動: New 3DS では不要");
        else if (ext_mem_active) snprintf(mlbl, sizeof mlbl, "拡張メモリ: 有効 (%uMB)", app_mem_bytes >> 20);
        else snprintf(mlbl, sizeof mlbl, "拡張メモリモードで再起動 (今 %uMB)", app_mem_bytes >> 20);
        draw_menu_btn(20.0f, 90.0f, 280.0f, 24.0f, mlbl, (is_new3ds || ext_mem_active) ? COL_BORD : COL_OK);

        draw_menu_btn(20.0f, 116.0f, 138.0f, 24.0f, "Cookie削除", COL_DANGER);
        draw_menu_btn(162.0f, 116.0f, 138.0f, 24.0f, dark_theme ? "テーマ: ダーク" : "テーマ: ライト", COL_TB);

        char devinfo[80];
        snprintf(devinfo, sizeof devinfo, "機種判定: %s / 最大解像度: %dpx",
                 is_new3ds ? "New 3DS (804MHz)" : "Old 3DS (268MHz)", max_tex_side);
        draw_menu_text(devinfo, 22.0f, 141.0f, 0.38f, COL_TEXT);
        draw_menu_text("保存先: sdmc:/3ds/3dsbrowser/ (タブ自動保存)", 22.0f, 153.0f, 0.38f, COL_TEXT);

        draw_menu_btn(20.0f, 166.0f, 280.0f, 22.0f, "戻る", COL_BORD);
    }
}

static int handle_menu_touch(int px, int py) {
    if (confirm_clear) return 1; /* 確認中は A / B だけ受け付ける */
    if (menu_mode == MENU_NONE) return 0;

    if ((px >= 274 && px <= 306 && py >= 10 && py <= 30) || px < 10 || px > 310 || py < 8 || py > 194) {
        menu_mode = MENU_NONE;
        return 1;
    }

    if (menu_mode == MENU_MAIN) {
        if (px >= 24 && px <= 296) {
            if (py >= 38 && py <= 68) { menu_mode = MENU_TABS; return 1; }
            if (py >= 72 && py <= 102) { book_scroll = book_delete = 0; menu_mode = MENU_BOOK; return 1; }
            if (py >= 106 && py <= 136) {
                menu_mode = MENU_NONE;
                char u[URL_MAX];
                if (show_history(u, sizeof u)) navigate(u, NULL);
                return 1;
            }
            if (py >= 140 && py <= 170) { menu_mode = MENU_SETTINGS; return 1; }
        }
    } else if (menu_mode == MENU_TABS) {
        for (int i = 0; i < MAX_TABS; i++) {
            float y = 36.0f + i * 25.0f;
            if (py >= y && py <= y + 22.0f) {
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
    } else if (menu_mode == MENU_BOOK) {
        for (int r = 0; r < 4 && book_scroll + r < n_books; r++) {
            float y = 38.0f + r * 30.0f;
            if (px >= 18 && px <= 302 && py >= y && py <= y + 26.0f) {
                if (book_delete) { remove_book(book_scroll + r); return 1; }
                char u[URL_MAX];
                snprintf(u, sizeof u, "%s", books[book_scroll + r].url);
                menu_mode = MENU_NONE;
                navigate(u, NULL);
                return 1;
            }
        }
        if (py >= 162 && py <= 186) {
            if (px >= 18 && px <= 68) { if (book_scroll >= 4) book_scroll -= 4; }
            else if (px >= 72 && px <= 122) { if (book_scroll + 4 < n_books) book_scroll += 4; }
            else if (px >= 128 && px <= 190) { add_book(); ui_dirty = 1; }
            else if (px >= 194 && px <= 248) { book_delete = !book_delete; }
            else if (px >= 252 && px <= 302) { menu_mode = MENU_MAIN; }
        }
    } else if (menu_mode == MENU_SETTINGS) {
        if (px >= 20 && px <= 300) {
            if (py >= 38 && py <= 62) {
                engine = (engine + 1) % N_ENGINES;
                snprintf(status, sizeof status, "検索エンジン: %s", engines[engine].name);
                ui_dirty = 1;
                return 1;
            }
            if (py >= 64 && py <= 88) {
                enable_images = !enable_images;
                if (!enable_images) free_images();
                relayout_keep();
                snprintf(status, sizeof status, "画像表示: %s", enable_images ? "ON" : "OFF");
                ui_dirty = 1;
                return 1;
            }
            if (py >= 90 && py <= 114) {
                menu_mode = MENU_NONE;
                reboot_into_extended_mode();
                return 1;
            }
            if (py >= 116 && py <= 140) { if (px < 160) confirm_clear = 2; else toggle_theme(); return 1; }
            if (py >= 166 && py <= 188) {
                menu_mode = MENU_MAIN;
                return 1;
            }
        }
    }
    return 1;
}

static void draw_bar(void) {
    if (!show_bar) return;
    C2D_DrawRectSolid(0, 240.0f - BAR_H, 0.0f, 320.0f, BAR_H, COL_PAGE);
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

/* ---------- 拡張メモリ再起動 ---------- */
static void detect_memory_mode(void) {
    app_mem_bytes = (unsigned)osGetMemRegionSize(MEMREGION_APPLICATION);
    ext_mem_active = app_mem_bytes >= EXT_MEM_MIN;
}

/* SDにCIAとして自分がインストールされているか */
static bool self_installed_on_sd(void) {
    bool ok = false;
    if (R_FAILED(amInit())) return false;
    AM_TitleEntry te;
    u64 tid = SELF_TITLE_ID;
    if (R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &tid, &te))) ok = true;
    amExit();
    return ok;
}

/* 本体を再起動して拡張メモリモードで自分を起動する。成功すれば戻らない */
static void reboot_into_extended_mode(void) {
    if (is_new3ds) { snprintf(status, sizeof status, "New 3DS では不要です"); ui_dirty = 1; return; }
    if (ext_mem_active) { snprintf(status, sizeof status, "すでに拡張メモリモードです"); ui_dirty = 1; return; }
    if (!self_installed_on_sd()) {
        snprintf(status, sizeof status, "CIAとして未インストールです(.3dsxでは再起動不可)");
        ui_dirty = 1;
        return;
    }
    save_view();
    save_tabs_file();
    if (R_FAILED(nsInit())) {
        snprintf(status, sizeof status, "ns:s に接続できません");
        ui_dirty = 1;
        return;
    }
    Result rc = NS_RebootToTitle(MEDIATYPE_SD, SELF_TITLE_ID, EXT_MEM_TYPE);
    nsExit();
    /* 成功時はここに戻らず本体が再起動する */
    snprintf(status, sizeof status, "再起動に失敗しました (0x%08lX)", (unsigned long)rc);
    ui_dirty = 1;
}

/* ---------- メイン ---------- */
int main(void) {
    osSetSpeedupEnable(true);
    APT_CheckNew3DS(&is_new3ds);
    if (is_new3ds) {
        max_tex_side = 513;
        max_tex_total = 4 * 1024 * 1024;
        max_img_pixels = 4000000LL;
        max_parallel_imgs = 3;
    } else {
        max_tex_side = 256;
        max_tex_total = 3 * 1024 * 1024;
        max_img_pixels = 1200000LL;
        max_parallel_imgs = 1;
    }
    detect_memory_mode();
    if (!is_new3ds && ext_mem_active) {
        /* Old 3DS 拡張メモリモード: 余った分をテクスチャ/並列読み込みに回す */
        max_tex_side = 512;
        max_tex_total = 8 * 1024 * 1024;
        max_img_pixels = 2500000LL;
        max_parallel_imgs = 2;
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
    kbdBuf = C2D_TextBufNew(2048);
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
    load_books();
    load_theme();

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
    u64 touch_start = 0;
    float moved = 0;

    while (aptMainLoop()) {
        hidScanInput();
        u32 kd = hidKeysDown(), kh = hidKeysHeld(), ku = hidKeysUp();
        if (kd & KEY_START) break;

        if (confirm_clear) {
            if (kd & KEY_A) {
                if (confirm_clear == 2) clear_cookies(); else clear_saved_history();
                confirm_clear = 0;
            }
            else if (kd & KEY_B) { confirm_clear = 0; ui_dirty = 1; }
        } else if (menu_mode == MENU_NONE) {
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
            touch_start = osGetTime();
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

            /* 動かさずに押し続けたら画像メニュー */
            if (touching && tbtn < 0 && menu_mode == MENU_NONE && moved <= 8.0f &&
                osGetTime() - touch_start >= LONG_PRESS_MS) {
                int img = image_at((float)lastX + 40.0f, (float)lastY + 240.0f);
                touch_start = ~0ULL >> 1; /* 同じ指では一度だけ */
                if (img >= 0) {
                    touching = 0;
                    top_edge_swipe = 0;
                    image_menu(img);
                }
            }
        }
        if ((ku & KEY_TOUCH) && touching) {
            touching = 0;
            top_edge_swipe = 0;
            int hb = hit_button(lastX, lastY);
            pressed = -1;
            if (tbtn >= 0) {
                if (hb == tbtn) { confirm_clear = 0; do_action(tbtn); }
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
    C2D_TextBufDelete(kbdBuf);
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
