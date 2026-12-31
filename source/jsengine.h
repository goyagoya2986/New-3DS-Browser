/* QuickJS を使った JavaScript の実行(第1段階: DOM はまだ無い) */
#ifndef JSENGINE_H
#define JSENGINE_H
#include <stddef.h>

/* code を実行し、console.log の出力と結果(またはエラー)を out に書く。
   成功で 1、エラーで 0 */
int js_run(const char *code, char *out, size_t outsz);

#endif
