#include "html.h"
#include "charset.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

int buf_add(Buf *b, const char *p, size_t n) {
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

void doc_init(Doc *d) { memset(d, 0, sizeof *d); }

void doc_free(Doc *d) {
    free(d->text.d);
    free(d->items);
    for (int i = 0; i < d->nlinks; i++) free(d->links[i].url);
    free(d->links);
    for (int i = 0; i < d->nimgs; i++) free(d->imgs[i].url);
    free(d->imgs);
    for (int i = 0; i < d->nforms; i++) free(d->forms[i].action);
    free(d->forms);
    for (int i = 0; i < d->ninputs; i++) { free(d->inputs[i].name); free(d->inputs[i].value); }
    free(d->inputs);
    memset(d, 0, sizeof *d);
}

/* ---------- 配列の拡張 ---------- */
#define GROW(arr, n, cap, T) \
    do { if ((n) >= (cap)) { int nc_ = (cap) ? (cap) * 2 : 64; \
        T *t_ = realloc((arr), (size_t)nc_ * sizeof(T)); if (!t_) return NULL; \
        (arr) = t_; (cap) = nc_; } } while (0)

/* ---------- 文字参照 ---------- */
static const struct { const char *n; unsigned c; } ents[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '},
    {"copy", 0xA9}, {"reg", 0xAE}, {"laquo", 0xAB}, {"raquo", 0xBB}, {"hellip", 0x2026},
    {"mdash", 0x2014}, {"ndash", 0x2013}, {"middot", 0xB7}, {"yen", 0xA5}, {"times", 0xD7},
    {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201C}, {"rdquo", 0x201D},
    {"bull", 0x2022}, {"larr", 0x2190}, {"rarr", 0x2192}, {"trade", 0x2122},
};

static int entity(const char *p, const char **next, unsigned *cp) {
    const char *semi = NULL;
    for (int i = 1; i <= 10 && p[i]; i++)
        if (p[i] == ';') { semi = p + i; break; }
    if (!semi || semi - p < 2) return 0;
    if (p[1] == '#') {
        long v;
        if (p[2] == 'x' || p[2] == 'X') v = strtol(p + 3, NULL, 16);
        else v = strtol(p + 2, NULL, 10);
        if (v <= 0 || v > 0x10FFFF) v = '?';
        *cp = (unsigned)v; *next = semi + 1;
        return 1;
    }
    size_t l = (size_t)(semi - p - 1);
    for (size_t k = 0; k < sizeof ents / sizeof ents[0]; k++) {
        if (strlen(ents[k].n) == l && strncmp(p + 1, ents[k].n, l) == 0) {
            *cp = ents[k].c; *next = semi + 1;
            return 1;
        }
    }
    return 0;
}

static void decode_entities(char *s) {
    char *w = s;
    const char *r = s;
    while (*r) {
        if (*r == '&') {
            const char *nx; unsigned cp;
            if (entity(r, &nx, &cp)) { w += utf8_encode(cp, w); r = nx; continue; }
        }
        *w++ = *r++;
    }
    *w = 0;
}

/* ---------- 属性 ---------- */
static int get_attr(const char *p, const char *end, const char *name, char *out, size_t sz) {
    size_t nl = strlen(name);
    while (p < end && !isspace((unsigned char)*p) && *p != '/') p++;
    while (p < end) {
        const char *prev = p;
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *ns = p;
        while (p < end && !isspace((unsigned char)*p) && *p != '=' && *p != '/') p++;
        size_t l = (size_t)(p - ns);
        while (p < end && isspace((unsigned char)*p)) p++;
        const char *vs = NULL, *ve = NULL;
        int has_eq = 0;
        if (p < end && *p == '=') {
            has_eq = 1;
            p++;
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                vs = p;
                while (p < end && *p != q) p++;
                ve = p;
                if (p < end) p++;
            } else {
                vs = p;
                while (p < end && !isspace((unsigned char)*p)) p++;
                ve = p;
            }
        }
        if (l == nl && strncasecmp(ns, name, nl) == 0) {
            if (has_eq) {
                size_t vl = (size_t)(ve - vs);
                if (vl >= sz) vl = sz - 1;
                memcpy(out, vs, vl);
                out[vl] = 0;
                decode_entities(out);
            } else out[0] = 0;
            return 1;
        }
        if (p == prev) p++;
    }
    return 0;
}

static int attr_int(const char *t, const char *e, const char *name) {
    char b[32];
    if (!get_attr(t, e, name, b, sizeof b)) return 0;
    if (strchr(b, '%')) return 0;
    int v = atoi(b);
    return v > 0 && v < 5000 ? v : 0;
}

static const char *ci_find(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, l) == 0) return h;
    return NULL;
}

/* ---------- URL ---------- */
void resolve_url(const char *base, const char *href, char *out, size_t sz) {
    while (isspace((unsigned char)*href)) href++;
    const char *p = href;
    while (isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.') p++;
    if (p > href && *p == ':') { snprintf(out, sz, "%s", href); return; }

    char b[HTML_URL_MAX];
    snprintf(b, sizeof b, "%s", base);
    char *hash = strchr(b, '#');
    if (hash) *hash = 0;
    char *sch = strstr(b, "://");
    if (!sch) { snprintf(out, sz, "%s", href); return; }

    if (href[0] == '/' && href[1] == '/') {
        *sch = 0;
        snprintf(out, sz, "%s:%s", b, href);
        return;
    }
    char *host = sch + 3;
    char *pathstart = strchr(host, '/');
    size_t originlen = pathstart ? (size_t)(pathstart - b) : strlen(b);

    if (href[0] == '/') { snprintf(out, sz, "%.*s%s", (int)originlen, b, href); return; }
    if (href[0] == '#' || href[0] == 0) { snprintf(out, sz, "%s%s", b, href); return; }
    if (href[0] == '?') {
        char *q = strchr(host, '?');
        if (q) *q = 0;
        snprintf(out, sz, "%s%s", b, href);
        return;
    }
    char *q = strchr(host, '?');
    if (q) *q = 0;
    pathstart = strchr(host, '/');
    if (pathstart) {
        char *ls = strrchr(pathstart, '/');
        ls[1] = 0;
    } else {
        size_t l = strlen(b);
        if (l + 2 < sizeof b) { b[l] = '/'; b[l + 1] = 0; }
    }
    char *root = strchr(host, '/');
    const char *h = href;
    for (;;) {
        if (!strncmp(h, "./", 2)) h += 2;
        else if (!strncmp(h, "../", 3)) {
            h += 3;
            size_t l = strlen(b);
            if (l > 0 && b[l - 1] == '/') b[l - 1] = 0;
            char *ls = strrchr(b, '/');
            if (root && ls && ls >= root) ls[1] = 0;
            else if (root) { root[0] = '/'; root[1] = 0; }
        } else break;
    }
    snprintf(out, sz, "%s%s", b, h);
}

/* ---------- 解析状態 ---------- */
static Doc *D;
static int g_link, g_ws, g_form;

typedef struct { char name[8]; unsigned char align; float size; } St;
static St stk[64];
static int sp;

static void st_reset(void) { sp = 0; stk[0].name[0] = 0; stk[0].align = 0; stk[0].size = 1.0f; }
static void st_push(const char *nm, int align, float size) {
    if (sp >= 63) return;
    sp++;
    snprintf(stk[sp].name, sizeof stk[sp].name, "%s", nm);
    stk[sp].align = (unsigned char)(align >= 0 ? align : stk[sp - 1].align);
    stk[sp].size = size > 0 ? size : stk[sp - 1].size;
}
static void st_pop(const char *nm) {
    for (int i = sp; i > 0; i--)
        if (!strcmp(stk[i].name, nm)) { sp = i - 1; return; }
}

static Item dummy_item;
static Item *push_item(int type) {
    if (D->nitems >= 200000) return &dummy_item;
    GROW(D->items, D->nitems, D->icap, Item);
    Item *it = &D->items[D->nitems++];
    memset(it, 0, sizeof *it);
    it->type = (unsigned char)type;
    it->size = stk[sp].size;
    it->align = stk[sp].align;
    it->link = g_link;
    return it;
}
/* GROW は失敗時 NULL を返すので、push_item 用の安全版 */
#undef GROW
#define GROW(arr, n, cap, T) \
    do { if ((n) >= (cap)) { int nc_ = (cap) ? (cap) * 2 : 64; \
        T *t_ = realloc((arr), (size_t)nc_ * sizeof(T)); if (!t_) return; \
        (arr) = t_; (cap) = nc_; } } while (0)

static void text_bytes(const char *s, int n) {
    Item *last = D->nitems ? &D->items[D->nitems - 1] : NULL;
    if (last && last->type == IT_TEXT && last->link == g_link && last->size == stk[sp].size &&
        last->align == stk[sp].align && last->a + last->b == (int)D->text.n) {
        buf_add(&D->text, s, (size_t)n);
        last->b += n;
    } else {
        int off = (int)D->text.n;
        Item *it = push_item(IT_TEXT);
        it->a = off;
        it->b = n;
        buf_add(&D->text, s, (size_t)n);
    }
}

static void put_cp(unsigned cp) {
    if (cp == ' ' || cp == 0xA0) {
        if (!g_ws) { text_bytes(" ", 1); g_ws = 1; }
        return;
    }
    if (cp < 0x20) return;
    char b[4];
    int n = utf8_encode(cp, b);
    text_bytes(b, n);
    g_ws = 0;
}

static void put_str(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80) { text_bytes(s, 1); g_ws = 0; }
        else if (isspace(c)) put_cp(' ');
        else put_cp(c);
    }
}

static void emit_break(int kind, int margin) {
    Item *last = D->nitems ? &D->items[D->nitems - 1] : NULL;
    if (kind == 0) {
        if (!last) { g_ws = 1; return; }
        if (last->type == IT_BREAK) { if (margin > last->b) last->b = margin; g_ws = 1; return; }
    }
    Item *it = push_item(IT_BREAK);
    it->a = kind;
    it->b = margin;
    g_ws = 1;
}

static int in_list(const char *nm, const char *list) {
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

static char *dupstr(const char *s) {
    char *r = strdup(s ? s : "");
    return r;
}

/* GoogleのリダイレクトURL(/url?q=実URL)を実URLに直す */
static void unwrap_redirect(char *u) {
    const char *h = strstr(u, "://");
    if (!h) return;
    h += 3;
    const char *pe = strchr(h, '/');
    if (!pe) return;
    const char *g = strstr(h, "google.");
    if (!g || g > pe) return;
    if (strncmp(pe, "/url?", 5)) return;
    const char *p = pe + 5;
    while (*p) {
        const char *val = NULL;
        if (!strncmp(p, "q=", 2)) val = p + 2;
        else if (!strncmp(p, "url=", 4)) val = p + 4;
        if (val) {
            char out[HTML_URL_MAX];
            size_t k = 0;
            for (const char *v = val; *v && *v != '&' && k + 1 < sizeof out; v++) {
                if (*v == '%' && isxdigit((unsigned char)v[1]) && isxdigit((unsigned char)v[2])) {
                    char hx[3] = {v[1], v[2], 0};
                    long cv = strtol(hx, NULL, 16);
                    if (cv >= 0x21 && cv < 0x7F && cv != '%' && cv != '&' && cv != '#' && cv != '?') {
                        out[k++] = (char)cv;                 /* 通常の文字は戻す */
                    } else if (k + 3 < sizeof out) {         /* 日本語などは %XX のまま */
                        out[k++] = '%'; out[k++] = v[1]; out[k++] = v[2];
                    }
                    v += 2;
                } else out[k++] = *v == '+' ? ' ' : *v;
            }
            out[k] = 0;
            if (!strncmp(out, "http://", 7) || !strncmp(out, "https://", 8)) {
                for (char *c = out; *c; c++) if (*c == ' ') *c = '+';
                size_t ol = strlen(out);
                if (ol <= strlen(u)) memcpy(u, out, ol + 1);
            }
            return;
        }
        const char *amp = strchr(p, '&');
        if (!amp) return;
        p = amp + 1;
    }
}

static int add_link(const char *base, const char *href) {
    while (isspace((unsigned char)*href)) href++;
    if (!*href || href[0] == '#') return -1;
    char u[HTML_URL_MAX];
    resolve_url(base, href, u, sizeof u);
    unwrap_redirect(u);
    if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return -1;
    if (D->nlinks >= 5000) return -1;
    if (D->nlinks >= D->lcap) {
        int nc = D->lcap ? D->lcap * 2 : 64;
        Link *t = realloc(D->links, (size_t)nc * sizeof(Link));
        if (!t) return -1;
        D->links = t; D->lcap = nc;
    }
    D->links[D->nlinks].url = dupstr(u);
    return D->nlinks++;
}

static int align_attr(const char *t, const char *e) {
    char v[160];
    if (get_attr(t, e, "align", v, sizeof v)) {
        if (!strcasecmp(v, "center") || !strcasecmp(v, "middle")) return 1;
        if (!strcasecmp(v, "right")) return 2;
        if (!strcasecmp(v, "left")) return 0;
    }
    if (get_attr(t, e, "style", v, sizeof v)) {
        const char *p = ci_find(v, "text-align");
        if (p) {
            p += 10;
            while (*p == ' ' || *p == ':') p++;
            if (!strncasecmp(p, "center", 6)) return 1;
            if (!strncasecmp(p, "right", 5)) return 2;
            if (!strncasecmp(p, "left", 4)) return 0;
        }
    }
    return -1;
}

static int block_margin(const char *nm) {
    if (in_list(nm, "p,h1,h2,h3,h4,h5,h6,table,ul,ol,dl,blockquote,pre,fieldset")) return 1;
    if (in_list(nm, "div,tr,section,article,header,footer,nav,main,dd,dt,center,li")) return 0;
    return -1;
}

static float heading_size(const char *nm) {
    static const float hs[6] = {1.7f, 1.45f, 1.25f, 1.1f, 1.0f, 0.9f};
    if (nm[0] == 'h' && nm[1] >= '1' && nm[1] <= '6' && !nm[2]) return hs[nm[1] - '1'];
    return 0;
}

static void add_input(const char *t, const char *e, char type, const char *dflt_value, int emit) {
    if (D->ninputs >= 600) return;
    if (D->ninputs >= D->incap) {
        int nc = D->incap ? D->incap * 2 : 16;
        Input *tt = realloc(D->inputs, (size_t)nc * sizeof(Input));
        if (!tt) return;
        D->inputs = tt; D->incap = nc;
    }
    char nmv[200] = "", val[400] = "", chk[8];
    get_attr(t, e, "name", nmv, sizeof nmv);
    int has_val = get_attr(t, e, "value", val, sizeof val);
    Input *in = &D->inputs[D->ninputs];
    memset(in, 0, sizeof *in);
    in->form = g_form;
    in->type = type;
    in->name = dupstr(nmv);
    in->value = dupstr(has_val ? val : (dflt_value ? dflt_value : ""));
    in->size = attr_int(t, e, "size");
    in->checked = get_attr(t, e, "checked", chk, sizeof chk) ? 1 : 0;
    int idx = D->ninputs++;
    if (emit) {
        Item *it = push_item(IT_INPUT);
        it->a = idx;
        g_ws = 0;
    }
}

/* ---------- 本体 ---------- */
void doc_parse(Doc *d, const char *h, const char *base) {
    D = d;
    g_link = -1; g_ws = 1; g_form = -1;
    st_reset();
    d->title[0] = 0;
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

            if (!cl && in_list(nm, "script,style,noscript,svg,template,iframe,select,textarea,object")) {
                char et[20];
                snprintf(et, sizeof et, "</%s", nm);
                const char *q = ci_find(p, et);
                if (!q) break;
                p = q;
            } else if (!cl && !strcmp(nm, "title")) {
                const char *q = ci_find(p, "</title");
                if (q) {
                    size_t l = (size_t)(q - p);
                    if (l >= sizeof d->title) l = sizeof d->title - 1;
                    while (l > 0 && ((unsigned char)p[l] & 0xC0) == 0x80) l--;
                    char *w = d->title;
                    int sp2 = 1;
                    for (size_t k = 0; k < l; k++) {
                        if (isspace((unsigned char)p[k])) { if (!sp2) { *w++ = ' '; sp2 = 1; } }
                        else { *w++ = p[k]; sp2 = 0; }
                    }
                    *w = 0;
                    decode_entities(d->title);
                    p = q;
                }
            } else if (!strcmp(nm, "a")) {
                g_link = -1;
                if (!cl) {
                    char href[HTML_URL_MAX];
                    if (get_attr(t, e, "href", href, sizeof href)) g_link = add_link(base, href);
                }
            } else if (!cl && !strcmp(nm, "img")) {
                char src[HTML_URL_MAX], alt[256];
                int w = attr_int(t, e, "width"), hh = attr_int(t, e, "height");
                int has_alt = get_attr(t, e, "alt", alt, sizeof alt) && alt[0];
                int got_src = get_attr(t, e, "src", src, sizeof src) && src[0] && strncmp(src, "data:", 5) != 0;
                if (!got_src) {
                    /* 遅延読み込み用の属性、次に srcset の先頭を探す */
                    static const char *alts[] = {"data-src", "data-original", "data-lazy-src", "data-lazy", "data-url"};
                    for (size_t ai = 0; ai < sizeof alts / sizeof alts[0] && !got_src; ai++)
                        if (get_attr(t, e, alts[ai], src, sizeof src) && src[0] && strncmp(src, "data:", 5) != 0)
                            got_src = 1;
                    char ss[HTML_URL_MAX];
                    if (!got_src && (get_attr(t, e, "srcset", ss, sizeof ss) ||
                                     get_attr(t, e, "data-srcset", ss, sizeof ss)) && ss[0]) {
                        const char *q = ss;
                        while (isspace((unsigned char)*q)) q++;
                        size_t k = 0;
                        while (*q && !isspace((unsigned char)*q) && *q != ',' && k + 1 < sizeof src) src[k++] = *q++;
                        src[k] = 0;
                        if (k && strncmp(src, "data:", 5) != 0) got_src = 1;
                    }
                }
                if (!got_src || w == 1 || hh == 1) {
                    if (has_alt) { put_str("["); put_str(alt); put_str("]"); }
                } else if (d->nimgs < 200) {
                    if (d->nimgs >= d->imcap) {
                        int nc = d->imcap ? d->imcap * 2 : 16;
                        Img *tt = realloc(d->imgs, (size_t)nc * sizeof(Img));
                        if (!tt) continue;
                        d->imgs = tt; d->imcap = nc;
                    }
                    char u[HTML_URL_MAX];
                    resolve_url(base, src, u, sizeof u);
                    Img *im = &d->imgs[d->nimgs];
                    memset(im, 0, sizeof *im);
                    im->url = dupstr(u);
                    im->w = w; im->h = hh;
                    if (has_alt) {
                        im->alt_off = (int)d->text.n;
                        im->alt_len = (int)strlen(alt);
                        buf_add(&d->text, alt, (size_t)im->alt_len);
                    }
                    Item *it = push_item(IT_IMG);
                    it->a = d->nimgs++;
                    g_ws = 0;
                }
            } else if (!cl && !strcmp(nm, "input")) {
                char ty[24] = "text";
                get_attr(t, e, "type", ty, sizeof ty);
                if (!strcasecmp(ty, "hidden")) add_input(t, e, 'H', "", 0);
                else if (!strcasecmp(ty, "submit")) add_input(t, e, 'S', "Submit", 1);
                else if (!strcasecmp(ty, "button") || !strcasecmp(ty, "reset")) add_input(t, e, 'B', "", 1);
                else if (!strcasecmp(ty, "image")) add_input(t, e, 'I', "Go", 1);
                else if (!strcasecmp(ty, "checkbox")) add_input(t, e, 'C', "on", 0);
                else if (!strcasecmp(ty, "radio")) add_input(t, e, 'R', "on", 0);
                else if (!strcasecmp(ty, "password")) add_input(t, e, 'P', "", 1);
                else add_input(t, e, 'T', "", 1);
            } else if (!cl && !strcmp(nm, "button")) {
                const char *q = ci_find(p, "</button");
                char label[120] = "";
                if (q) {
                    size_t k = 0;
                    int intag = 0;
                    for (const char *s = p; s < q && k < sizeof label - 4; s++) {
                        if (*s == '<') intag = 1;
                        else if (*s == '>') intag = 0;
                        else if (!intag) label[k++] = isspace((unsigned char)*s) ? ' ' : *s;
                    }
                    label[k] = 0;
                    decode_entities(label);
                    p = q;
                }
                char ty[24] = "submit";
                get_attr(t, e, "type", ty, sizeof ty);
                add_input(t, e, !strcasecmp(ty, "button") || !strcasecmp(ty, "reset") ? 'B' : 'S',
                          label[0] ? label : "OK", 1);
                /* value属性がある場合でも表示はラベル優先 */
                Input *bi = &d->inputs[d->ninputs - 1];
                if (label[0]) { free(bi->value); bi->value = dupstr(label); }
            } else if (!strcmp(nm, "form")) {
                if (!cl) {
                    if (d->nforms < 40) {
                        if (d->nforms >= d->fcap) {
                            int nc = d->fcap ? d->fcap * 2 : 4;
                            Form *tt = realloc(d->forms, (size_t)nc * sizeof(Form));
                            if (!tt) continue;
                            d->forms = tt; d->fcap = nc;
                        }
                        char act[HTML_URL_MAX] = "", meth[16] = "";
                        get_attr(t, e, "action", act, sizeof act);
                        get_attr(t, e, "method", meth, sizeof meth);
                        d->forms[d->nforms].action = dupstr(act);
                        d->forms[d->nforms].post = !strcasecmp(meth, "post");
                        g_form = d->nforms++;
                    }
                } else g_form = -1;
                emit_break(0, 0);
            } else if (!strcmp(nm, "br")) {
                emit_break(1, 0);
            } else if (!strcmp(nm, "hr")) {
                emit_break(0, 1);
            } else if (!strcmp(nm, "li")) {
                if (!cl) {
                    emit_break(0, 0);
                    st_push("li", -1, 0);
                    put_str("\xE3\x83\xBB"); /* ・ */
                    g_ws = 1;
                } else { st_pop("li"); emit_break(0, 0); }
            } else {
                int bm = block_margin(nm);
                int styled = bm >= 0 || in_list(nm, "td,th,tbody,thead,tfoot,small,big,font,sub,sup");
                if (styled) {
                    if (!cl) {
                        if (bm >= 0) emit_break(0, bm);
                        int al = !strcmp(nm, "center") ? 1 : align_attr(t, e);
                        float sz = heading_size(nm);
                        if (sz == 0) {
                            if (!strcmp(nm, "small")) sz = stk[sp].size * 0.85f;
                            else if (!strcmp(nm, "big")) sz = stk[sp].size * 1.2f;
                            else if (!strcmp(nm, "sub") || !strcmp(nm, "sup")) sz = stk[sp].size * 0.8f;
                            else if (!strcmp(nm, "font")) {
                                int fs = attr_int(t, e, "size");
                                static const float fz[8] = {1, 0.7f, 0.85f, 1.0f, 1.15f, 1.3f, 1.6f, 2.0f};
                                if (fs >= 1 && fs <= 7) sz = fz[fs];
                            }
                        }
                        st_push(nm, al, sz);
                        if (!strcmp(nm, "td") || !strcmp(nm, "th")) put_cp(' ');
                    } else {
                        st_pop(nm);
                        if (bm >= 0) emit_break(0, bm);
                    }
                }
            }
            continue;
        }

        if (c == '&') {
            const char *nx; unsigned cp;
            if (entity(p, &nx, &cp)) { put_cp(cp); p = nx; }
            else { put_cp('&'); p++; }
            continue;
        }
        if (c == '\n' || c == '\r') {
            const char *q = p;
            while (*q && isspace((unsigned char)*q)) q++;
            if (d->text.n && (unsigned char)d->text.d[d->text.n - 1] >= 0x80 && (unsigned char)*q >= 0x80 &&
                g_ws == 0) { p = q; continue; }
            put_cp(' ');
            p++;
            continue;
        }
        if (isspace(c)) { put_cp(' '); p++; continue; }
        if (c < 0x20) { p++; continue; }
        if (c < 0x80) { put_cp(c); p++; continue; }

        int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        int k = 1;
        while (k < len && p[k]) k++;
        text_bytes(p, k);
        g_ws = 0;
        p += k;
    }
    D = NULL;
}

/* ---------- フォーム送信 ---------- */
static size_t urlenc(char *dst, size_t dsz, size_t k, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (k + 4 >= dsz) break;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') dst[k++] = (char)c;
        else if (c == ' ') dst[k++] = '+';
        else { dst[k++] = '%'; dst[k++] = hex[c >> 4]; dst[k++] = hex[c & 15]; }
    }
    dst[k] = 0;
    return k;
}

int form_build(const Doc *d, int form, int submit, const char *base,
               char *url, size_t usz, char *body, size_t bsz) {
    size_t k = 0;
    body[0] = 0;
    for (int i = 0; i < d->ninputs; i++) {
        const Input *in = &d->inputs[i];
        if (in->form != form || !in->name || !in->name[0]) continue;
        int inc = 0;
        switch (in->type) {
        case 'T': case 'P': case 'H': inc = 1; break;
        case 'C': case 'R': inc = in->checked; break;
        case 'S': case 'I': inc = (i == submit); break;
        default: inc = 0;
        }
        if (!inc) continue;
        if (k && k + 2 < bsz) body[k++] = '&';
        k = urlenc(body, bsz, k, in->name);
        if (k + 2 < bsz) body[k++] = '=';
        k = urlenc(body, bsz, k, in->value ? in->value : "");
    }
    const Form *f = &d->forms[form];
    char act[HTML_URL_MAX];
    if (f->action && f->action[0]) resolve_url(base, f->action, act, sizeof act);
    else snprintf(act, sizeof act, "%s", base);
    char *hash = strchr(act, '#');
    if (hash) *hash = 0;
    if (f->post) { snprintf(url, usz, "%s", act); return 1; }
    char *q = strchr(act, '?');
    if (q) *q = 0;
    snprintf(url, usz, "%s%s%s", act, body[0] ? "?" : "", body);
    return 0;
}
