#ifndef HTML_H
#define HTML_H
#include <stddef.h>

#define HTML_URL_MAX 1100

typedef struct { char *d; size_t n, cap; } Buf;
int buf_add(Buf *b, const char *p, size_t n);

enum { IT_TEXT = 0, IT_IMG, IT_INPUT, IT_BREAK };
/* TEXT : a=text内オフセット b=長さ
   IMG  : a=imgs番号
   INPUT: a=inputs番号
   BREAK: a=種類(0=ブロック,1=<br>) b=余白(0/1) */
typedef struct {
    unsigned char type, align; /* align: 0左 1中央 2右 */
    float size;                /* 文字サイズ倍率 */
    int link;                  /* links番号 or -1 */
    int a, b;
} Item;

typedef struct { char *url; } Link;
typedef struct { char *url; int w, h; int alt_off, alt_len; } Img;
typedef struct { char *action; int post; } Form;
/* type: T=text P=password H=hidden S=submit B=button C=checkbox R=radio I=imagesubmit */
typedef struct { int form; char type; char *name; char *value; int size; unsigned char checked; } Input;

typedef struct {
    Buf text;
    Item *items;  int nitems, icap;
    Link *links;  int nlinks, lcap;
    Img *imgs;    int nimgs, imcap;
    Form *forms;  int nforms, fcap;
    Input *inputs; int ninputs, incap;
    char title[128];
} Doc;

void doc_init(Doc *d);
void doc_free(Doc *d);
void doc_parse(Doc *d, const char *html, const char *base);
void resolve_url(const char *base, const char *href, char *out, size_t sz);
/* フォーム送信。戻り値: 1=POST 0=GET。url/body に結果。submit=押されたボタンのinput番号(なければ-1) */
int form_build(const Doc *d, int form, int submit, const char *base,
               char *url, size_t usz, char *body, size_t bsz);

#endif
