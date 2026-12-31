#include "jsengine.h"
#include "quickjs.h"
#include <stdio.h>
#include <string.h>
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
