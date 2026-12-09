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

void links_free(LinkList *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i].url);
    free(l->v);
    l->v = NULL; l->n = l->cap = 0;
}

/* ---------- 解析中の状態 ---------- */
static LinkList *gl;
static int gcur;

static const char *ci_find(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (strncasecmp(h, n, l) == 0) return h;
    return NULL;
}

static void brk(Buf *o, int n) {
    while (o->n && o->d[o->n - 1] == ' ') o->d[--o->n] = 0;
    if (gcur >= 0 && gl->v[gcur].s > (int)o->n) gl->v[gcur].s = (int)o->n;
    if (o->n == 0) return;
    int c = 0;
    size_t i = o->n;
    while (i > 0 && o->d[i - 1] == '\n') { c++; i--; }
    for (; c < n; c++) buf_add(o, "\n", 1);
}

static void put_cp(Buf *o, int *ws, unsigned cp) {
    if (cp == ' ' || cp == 0xA0) {
        if (!*ws) { buf_add(o, " ", 1); *ws = 1; }
        return;
    }
    if (cp < 0x20) return;
    char b[4];
    int n = utf8_encode(cp, b);
    buf_add(o, b, n);
    *ws = 0;
}

static void put_str(Buf *o, int *ws, const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80) { buf_add(o, s, 1); *ws = 0; }
        else if (isspace(c)) put_cp(o, ws, ' ');
        else put_cp(o, ws, c);
    }
}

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
            if (entity(r, &nx, &cp)) {
                w += utf8_encode(cp, w);
                r = nx;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = 0;
}

/* ---------- 属性 ---------- */
static int get_attr(const char *p, const char *end, const char *name, char *out, size_t sz) {
    size_t nl = strlen(name);
    while (p < end && !isspace((unsigned char)*p) && *p != '/') p++; /* タグ名を飛ばす */
    while (p < end) {
        const char *prev = p;
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *ns = p;
        while (p < end && !isspace((unsigned char)*p) && *p != '=' && *p != '/') p++;
        size_t l = (size_t)(p - ns);
        while (p < end && isspace((unsigned char)*p)) p++;
        const char *vs = NULL, *ve = NULL;
        if (p < end && *p == '=') {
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
        if (l == nl && strncasecmp(ns, name, nl) == 0 && vs) {
            size_t vl = (size_t)(ve - vs);
            if (vl >= sz) vl = sz - 1;
            memcpy(out, vs, vl);
            out[vl] = 0;
            decode_entities(out);
            return 1;
        }
        if (p == prev) p++;
    }
    return 0;
}

/* ---------- URL解決 ---------- */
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

    /* 相対パス: クエリを落として最後の/まで残す */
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

/* ---------- リンク ---------- */
static void close_link(Buf *o) {
    if (gcur < 0) return;
    Link *l = &gl->v[gcur];
    int e = (int)o->n;
    while (e > l->s && o->d[e - 1] == ' ') e--;
    l->e = e;
    while (l->s < l->e && o->d[l->s] == ' ') l->s++;
    if (l->e <= l->s) {
        free(l->url);
        gl->n--;
    }
    gcur = -1;
}

static void open_link(Buf *o, const char *base, const char *href) {
    while (isspace((unsigned char)*href)) href++;
    if (!*href || href[0] == '#') return;
    char u[HTML_URL_MAX];
    resolve_url(base, href, u, sizeof u);
    if (strncmp(u, "http://", 7) && strncmp(u, "https://", 8)) return;
    if (gl->n >= HTML_MAX_LINKS) return;
    if (gl->n >= gl->cap) {
        int nc = gl->cap ? gl->cap * 2 : 64;
        Link *t = realloc(gl->v, (size_t)nc * sizeof(Link));
        if (!t) return;
        gl->v = t; gl->cap = nc;
    }
    char *dup = strdup(u);
    if (!dup) return;
    gl->v[gl->n].s = (int)o->n;
    gl->v[gl->n].e = -1;
    gl->v[gl->n].url = dup;
    gcur = gl->n;
    gl->n++;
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

/* ---------- 本体 ---------- */
void html_parse(const char *h, const char *base, Buf *o, LinkList *L, char *title, size_t tsz) {
    gl = L;
    gcur = -1;
    int ws = 1;
    if (title && tsz) title[0] = 0;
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

            if (!cl && (!strcmp(nm, "script") || !strcmp(nm, "style") || !strcmp(nm, "noscript") ||
                        !strcmp(nm, "svg") || !strcmp(nm, "template"))) {
                char et[20];
                snprintf(et, sizeof et, "</%s", nm);
                const char *q = ci_find(p, et);
                if (!q) break;
                p = q;
            } else if (!cl && !strcmp(nm, "title")) {
                const char *q = ci_find(p, "</title");
                if (q && title && tsz) {
                    size_t l = (size_t)(q - p);
                    if (l >= tsz) l = tsz - 1;
                    while (l > 0 && ((unsigned char)p[l] & 0xC0) == 0x80) l--;
                    char *w = title;
                    int sp = 1;
                    for (size_t k = 0; k < l; k++) {
                        if (isspace((unsigned char)p[k])) { if (!sp) { *w++ = ' '; sp = 1; } }
                        else { *w++ = p[k]; sp = 0; }
                    }
                    *w = 0;
                    decode_entities(title);
                }
                if (q) p = q;
            } else if (!strcmp(nm, "a")) {
                close_link(o);
                if (!cl) {
                    char href[HTML_URL_MAX];
                    if (get_attr(t, e, "href", href, sizeof href)) open_link(o, base, href);
                }
            } else if (!cl && !strcmp(nm, "img")) {
                char alt[256];
                if (get_attr(t, e, "alt", alt, sizeof alt) && alt[0]) {
                    put_str(o, &ws, "[");
                    put_str(o, &ws, alt);
                    put_str(o, &ws, "]");
                } else if (gcur >= 0) {
                    put_str(o, &ws, "[画像]");
                }
            } else if (!strcmp(nm, "br")) {
                brk(o, 1); ws = 1;
            } else if (!strcmp(nm, "li")) {
                if (!cl) { brk(o, 1); buf_add(o, "\xE3\x83\xBB", 3); ws = 1; } /* ・ */
            } else if (!strcmp(nm, "td") || !strcmp(nm, "th")) {
                put_cp(o, &ws, ' ');
            } else if (in_list(nm, "p,h1,h2,h3,h4,h5,h6,table,ul,ol,blockquote,pre,hr")) {
                brk(o, 2); ws = 1;
            } else if (in_list(nm, "div,tr,section,article,header,footer,nav,main,dd,dt,form,center")) {
                brk(o, 1); ws = 1;
            }
            continue;
        }

        if (c == '&') {
            const char *nx; unsigned cp;
            if (entity(p, &nx, &cp)) { put_cp(o, &ws, cp); p = nx; }
            else { put_cp(o, &ws, '&'); p++; }
            continue;
        }

        if (c == '\n' || c == '\r') {
            const char *q = p;
            while (*q && isspace((unsigned char)*q)) q++;
            if (o->n && (unsigned char)o->d[o->n - 1] >= 0x80 && (unsigned char)*q >= 0x80) { p = q; continue; }
            put_cp(o, &ws, ' ');
            p++;
            continue;
        }
        if (isspace(c)) { put_cp(o, &ws, ' '); p++; continue; }
        if (c < 0x20) { p++; continue; }
        if (c < 0x80) { put_cp(o, &ws, c); p++; continue; }

        int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
        int k = 1;
        while (k < len && p[k]) k++;
        buf_add(o, p, (size_t)k);
        ws = 0;
        p += k;
    }
    close_link(o);
    gl = NULL;
}
