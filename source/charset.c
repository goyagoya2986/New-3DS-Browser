#include "charset.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <strings.h>

extern const unsigned short jis0208_table[94 * 94];

int utf8_encode(unsigned cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* UTF-8として正しいか(1バイトずつ検査) */
static int utf8_seqlen(const unsigned char *s, size_t n) {
    unsigned char c = s[0];
    size_t len;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) len = 2;
    else if (c >= 0xE0 && c <= 0xEF) len = 3;
    else if (c >= 0xF0 && c <= 0xF4) len = 4;
    else return 0;
    if (n < len) return 0;
    for (size_t i = 1; i < len; i++)
        if ((s[i] & 0xC0) != 0x80) return 0;
    return (int)len;
}

static int is_utf8(const char *b, size_t n) {
    const unsigned char *s = (const unsigned char *)b;
    size_t i = 0;
    while (i < n) {
        int l = utf8_seqlen(s + i, n - i);
        if (!l) return 0;
        i += l;
    }
    return 1;
}

static const char *ci_find_n(const char *h, size_t hn, const char *needle) {
    size_t l = strlen(needle);
    if (hn < l) return NULL;
    for (size_t i = 0; i + l <= hn; i++)
        if (strncasecmp(h + i, needle, l) == 0) return h + i;
    return NULL;
}

/* "charset=xxx" の xxx を取り出して判定。見つからなければ -1 */
static int enc_from_text(const char *h, size_t hn) {
    const char *p = ci_find_n(h, hn, "charset=");
    if (!p) return -1;
    p += 8;
    const char *end = h + hn;
    while (p < end && (*p == '"' || *p == '\'' || *p == ' ')) p++;
    char name[32];
    size_t i = 0;
    while (p < end && i < 31 && (isalnum((unsigned char)*p) || *p == '-' || *p == '_')) {
        name[i++] = (char)tolower((unsigned char)*p);
        p++;
    }
    name[i] = 0;
    if (strstr(name, "shift") || strstr(name, "sjis") || strstr(name, "31j") || strstr(name, "cp932") || strstr(name, "ms932"))
        return ENC_SJIS;
    if (strstr(name, "euc")) return ENC_EUCJP;
    if (strstr(name, "utf")) return ENC_UTF8;
    return -1;
}

Enc charset_detect(const char *ctype, const char *body, size_t n) {
    int e = -1;
    if (ctype && ctype[0]) e = enc_from_text(ctype, strlen(ctype));
    if (e < 0) e = enc_from_text(body, n < 4096 ? n : 4096);
    if (e >= 0) return (Enc)e;
    return is_utf8(body, n) ? ENC_UTF8 : ENC_SJIS;
}

static char *conv_utf8(const unsigned char *s, size_t n, size_t *on) {
    char *o = malloc(n + 1);
    if (!o) return NULL;
    size_t k = 0, i = 0;
    while (i < n) {
        int l = utf8_seqlen(s + i, n - i);
        if (!l) { o[k++] = '?'; i++; continue; }
        memcpy(o + k, s + i, l);
        k += l; i += l;
    }
    o[k] = 0;
    *on = k;
    return o;
}

static char *conv_sjis(const unsigned char *s, size_t n, size_t *on) {
    char *o = malloc(n * 3 + 1);
    if (!o) return NULL;
    size_t k = 0, i = 0;
    while (i < n) {
        unsigned c = s[i];
        if (c < 0x80) { o[k++] = (char)c; i++; }
        else if (c >= 0xA1 && c <= 0xDF) { k += utf8_encode(0xFF61 + c - 0xA1, o + k); i++; }
        else if (((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xEF)) && i + 1 < n) {
            unsigned d = s[i + 1];
            int row = (int)(c <= 0x9F ? c - 0x81 : c - 0xC1) * 2;
            int col;
            if (d >= 0x9F && d <= 0xFC) { row++; col = (int)d - 0x9F; }
            else if (d >= 0x40 && d <= 0xFC && d != 0x7F) { col = (int)d - (d >= 0x80 ? 0x41 : 0x40); }
            else { o[k++] = '?'; i++; continue; }
            unsigned u = (row < 94 && col < 94) ? jis0208_table[row * 94 + col] : 0;
            if (!u) u = '?';
            k += utf8_encode(u, o + k);
            i += 2;
        } else { o[k++] = '?'; i++; }
    }
    o[k] = 0;
    *on = k;
    return o;
}

static char *conv_eucjp(const unsigned char *s, size_t n, size_t *on) {
    char *o = malloc(n * 3 + 1);
    if (!o) return NULL;
    size_t k = 0, i = 0;
    while (i < n) {
        unsigned c = s[i];
        if (c < 0x80) { o[k++] = (char)c; i++; }
        else if (c == 0x8E && i + 1 < n && s[i + 1] >= 0xA1 && s[i + 1] <= 0xDF) {
            k += utf8_encode(0xFF61 + s[i + 1] - 0xA1, o + k);
            i += 2;
        } else if (c == 0x8F) { o[k++] = '?'; i += (i + 2 < n) ? 3 : 1; }
        else if (c >= 0xA1 && c <= 0xFE && i + 1 < n && s[i + 1] >= 0xA1 && s[i + 1] <= 0xFE) {
            unsigned u = jis0208_table[(c - 0xA1) * 94 + (s[i + 1] - 0xA1)];
            if (!u) u = '?';
            k += utf8_encode(u, o + k);
            i += 2;
        } else { o[k++] = '?'; i++; }
    }
    o[k] = 0;
    *on = k;
    return o;
}

char *charset_to_utf8(const char *in, size_t n, Enc enc, size_t *outn) {
    const unsigned char *s = (const unsigned char *)in;
    size_t dummy;
    if (!outn) outn = &dummy;
    switch (enc) {
    case ENC_SJIS: return conv_sjis(s, n, outn);
    case ENC_EUCJP: return conv_eucjp(s, n, outn);
    default: return conv_utf8(s, n, outn);
    }
}
