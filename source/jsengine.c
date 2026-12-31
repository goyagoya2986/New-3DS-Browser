#include "jsengine.h"
#include "quickjs.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "dom_js.h"
#ifdef __3DS__
#include <3ds.h>
static unsigned long long now_ms(void) { return osGetTime(); }
#else
#include <time.h>
static unsigned long long now_ms(void) { return (unsigned long long)clock() * 1000 / CLOCKS_PER_SEC; }
#endif

#define JS_MEM_LIMIT   (16 * 1024 * 1024)
#define JS_STACK_LIMIT (160 * 1024)  /* main.c の __stacksize__ より小さくする */
#define JS_TIME_LIMIT  5000          /* ms。無限ループで固まらないように打ち切る */

typedef struct { char *out; size_t size, len; unsigned long long deadline; } JsRun;

static void put(JsRun *r, const char *s) {
    if (r->len + 1 >= r->size) return;
    int n = snprintf(r->out + r->len, r->size - r->len, "%s", s);
    if (n > 0) r->len += (size_t)n;
    if (r->len >= r->size) r->len = r->size - 1;
}

static JSValue js_log(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    JsRun *r = JS_GetContextOpaque(ctx);
    for (int i = 0; i < argc; i++) {
        const char *s = JS_ToCString(ctx, argv[i]);
        if (!s) return JS_EXCEPTION;
        if (i) put(r, " ");
        put(r, s);
        JS_FreeCString(ctx, s);
    }
    put(r, "\n");
    return JS_UNDEFINED;
}

static int on_interrupt(JSRuntime *rt, void *opaque) {
    return now_ms() > ((JsRun *)opaque)->deadline;
}

int js_run(const char *code, char *out, size_t outsz) {
    if (!out || !outsz) return 0;
    out[0] = 0;
    JsRun r = { out, outsz, 0, now_ms() + JS_TIME_LIMIT };

    JSRuntime *rt = JS_NewRuntime();
    if (!rt) { put(&r, "JS を起動できません(メモリ不足)"); return 0; }
    JS_SetMemoryLimit(rt, JS_MEM_LIMIT);
    JS_SetMaxStackSize(rt, JS_STACK_LIMIT);
    JS_SetInterruptHandler(rt, on_interrupt, &r);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) { put(&r, "JS を起動できません(メモリ不足)"); JS_FreeRuntime(rt); return 0; }
    JS_SetContextOpaque(ctx, &r);

    JSValue g = JS_GetGlobalObject(ctx);
    JSValue console = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console, "log", JS_NewCFunction(ctx, js_log, "log", 1));
    JS_SetPropertyStr(ctx, g, "console", console);
    JS_FreeValue(ctx, g);

    JSValue v = JS_Eval(ctx, code, strlen(code), "<input>", JS_EVAL_TYPE_GLOBAL);
    int ok = !JS_IsException(v);
    if (!ok) {
        v = JS_GetException(ctx);
        put(&r, "エラー: ");
    }
    if (!ok || !JS_IsUndefined(v)) {
        const char *s = JS_ToCString(ctx, v);
        put(&r, s ? s : "(表示できない値)");
        if (s) JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

/* ---------- ページ ---------- */
static JSRuntime *page_rt;
static JSContext *page_ctx;
static JsRun page_run; /* 時間切れの判定に deadline だけ使う */

int js_page_active(void) { return page_ctx != NULL; }

void js_page_close(void) {
    if (page_ctx) JS_FreeContext(page_ctx);
    if (page_rt) JS_FreeRuntime(page_rt);
    page_ctx = NULL;
    page_rt = NULL;
}

/* DOM_JS の関数を文字列の引数で呼ぶ(値をコードに埋め込まないので引用符で壊れない) */
static JSValue page_call(const char *name, const char *a, const char *b) {
    page_run.deadline = now_ms() + JS_TIME_LIMIT;
    JSValue g = JS_GetGlobalObject(page_ctx);
    JSValue f = JS_GetPropertyStr(page_ctx, g, name);
    JSValue args[2];
    int n = 0;
    if (a) args[n++] = JS_NewString(page_ctx, a);
    if (b) args[n++] = JS_NewString(page_ctx, b);
    JSValue r = JS_Call(page_ctx, f, g, n, args);
    while (n) JS_FreeValue(page_ctx, args[--n]);
    JS_FreeValue(page_ctx, f);
    JS_FreeValue(page_ctx, g);
    if (JS_IsException(r)) JS_FreeValue(page_ctx, JS_GetException(page_ctx));
    return r;
}

int js_page_open(const char *html) {
    js_page_close();
    page_rt = JS_NewRuntime();
    if (!page_rt) return 0;
    JS_SetMemoryLimit(page_rt, JS_MEM_LIMIT);
    JS_SetMaxStackSize(page_rt, JS_STACK_LIMIT);
    JS_SetInterruptHandler(page_rt, on_interrupt, &page_run);
    page_ctx = JS_NewContext(page_rt);
    if (!page_ctx) { js_page_close(); return 0; }
    page_run.deadline = now_ms() + JS_TIME_LIMIT;
    JSValue v = JS_Eval(page_ctx, DOM_JS, strlen(DOM_JS), "<dom>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) { js_page_close(); return 0; }
    JS_FreeValue(page_ctx, v);
    JS_FreeValue(page_ctx, page_call("__load", html, NULL));
    return 1;
}

void js_page_set_value(const char *id, const char *value) {
    if (page_ctx) JS_FreeValue(page_ctx, page_call("__setValue", id, value));
}

void js_page_event(const char *id, const char *type) {
    if (page_ctx) JS_FreeValue(page_ctx, page_call("__event", id, type));
}

char *js_page_render(void) {
    if (!page_ctx) return NULL;
    JSValue r = page_call("__render", NULL, NULL);
    char *out = NULL;
    if (JS_IsString(r)) {
        const char *s = JS_ToCString(page_ctx, r);
        if (s) { out = strdup(s); JS_FreeCString(page_ctx, s); }
    }
    JS_FreeValue(page_ctx, r);
    return out;
}
