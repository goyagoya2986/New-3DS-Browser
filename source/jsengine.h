/* QuickJS を使った JavaScript の実行(第1段階: DOM はまだ無い) */
#ifndef JSENGINE_H
#define JSENGINE_H
#include <stddef.h>

/* code を実行し、console.log の出力と結果(またはエラー)を out に書く。
   成功で 1、エラーで 0 */
int js_run(const char *code, char *out, size_t outsz);

/* ---------- ページ(JavaScript の状態を持ち続ける) ---------- */
int  js_page_open(const char *html);                 /* <script> を実行する */
int  js_page_active(void);
void js_page_set_value(const char *id, const char *value);
void js_page_event(const char *id, const char *type);
char *js_page_render(void);                          /* 今の HTML。呼んだ側で free */
void js_page_close(void);

#endif
