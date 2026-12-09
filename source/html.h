#ifndef HTML_H
#define HTML_H
#include <stddef.h>

#define HTML_URL_MAX 1100
#define HTML_MAX_LINKS 4000

typedef struct { char *d; size_t n, cap; } Buf;
typedef struct { int s, e; char *url; } Link;
typedef struct { Link *v; int n, cap; } LinkList;

int buf_add(Buf *b, const char *p, size_t n);
void links_free(LinkList *l);
void resolve_url(const char *base, const char *href, char *out, size_t sz);
/* html(UTF-8) -> 表示用テキスト(UTF-8)。リンク位置は text 内のバイトオフセット */
void html_parse(const char *html, const char *base, Buf *text, LinkList *links,
                char *title, size_t title_sz);

#endif
