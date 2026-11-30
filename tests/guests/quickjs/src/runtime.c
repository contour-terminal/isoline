/* SPDX-License-Identifier: Apache-2.0 */
#include "runtime.h"

#include <string.h>

#include "quickjs.h"

/* The 64-bit FNV-1a parameters. */
#define FNV_OFFSET_BASIS 0xcbf29ce484222325ULL
#define FNV_PRIME        0x100000001b3ULL

/* The run in progress: its hash so far and where its lines go. A guest runs one script at a time. */
static uint64_t output_hash;
static guest_sink output_sink;

static void emit(char const* bytes, size_t length)
{
    for (size_t i = 0; i < length; ++i)
        output_hash = (output_hash ^ (uint8_t) bytes[i]) * FNV_PRIME;
    output_hash = (output_hash ^ '\n') * FNV_PRIME;
    output_sink(bytes, length);
}

/* Appends value's string form to line (capacity bytes, used of them taken); false if it threw. */
static int append(JSContext* context, char* line, size_t capacity, size_t* used, JSValueConst value)
{
    size_t length = 0;
    char const* text = JS_ToCStringLen(context, &length, value);
    if (!text)
        return 0;
    size_t const room = capacity - *used;
    size_t const taken = length < room ? length : room;
    memcpy(line + *used, text, taken);
    *used += taken;
    JS_FreeCString(context, text);
    return 1;
}

static JSValue js_print(JSContext* context, JSValueConst self, int argc, JSValueConst* argv)
{
    (void) self;
    char line[4096];
    size_t used = 0;
    for (int i = 0; i < argc; ++i)
    {
        if (i > 0 && used < sizeof line)
            line[used++] = ' ';
        if (!append(context, line, sizeof line, &used, argv[i]))
            return JS_EXCEPTION;
    }
    emit(line, used);
    return JS_UNDEFINED;
}

static void emit_exception(JSContext* context)
{
    static char const prefix[] = "uncaught: ";
    char line[1024];
    size_t used = sizeof prefix - 1;
    memcpy(line, prefix, used);
    JSValue const exception = JS_GetException(context);
    if (!append(context, line, sizeof line, &used, exception))
        JS_FreeValue(context, JS_GetException(context));
    JS_FreeValue(context, exception);
    emit(line, used);
}

int64_t guest_evaluate(struct guest_script const* script, int32_t iterations, guest_sink sink)
{
    output_hash = FNV_OFFSET_BASIS;
    output_sink = sink;

    JSRuntime* const runtime = JS_NewRuntime();
    if (!runtime)
        return -2;
    JS_SetMaxStackSize(runtime, GUEST_JS_STACK_BYTES);
    JSContext* const context = JS_NewContext(runtime);
    if (!context)
    {
        JS_FreeRuntime(runtime);
        return -3;
    }

    JSValue const global = JS_GetGlobalObject(context);
    JS_SetPropertyStr(context, global, "print", JS_NewCFunction(context, js_print, "print", 1));
    JS_SetPropertyStr(context, global, "ITERATIONS", JS_NewInt32(context, iterations));
    JS_FreeValue(context, global);

    JSValue result = JS_Eval(context, script->source, script->length, script->name, JS_EVAL_TYPE_GLOBAL);
    for (JSContext* jobContext = NULL; !JS_IsException(result);)
    {
        int const ran = JS_ExecutePendingJob(runtime, &jobContext);
        if (ran > 0)
            continue;
        if (ran < 0)
        {
            JS_FreeValue(context, result);
            result = JS_EXCEPTION;
        }
        break;
    }
    int const threw = JS_IsException(result);
    if (threw)
        emit_exception(context);
    JS_FreeValue(context, result);
    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    static char const ok[] = "status: ok";
    static char const exception[] = "status: exception";
    if (threw)
        emit(exception, sizeof exception - 1);
    else
        emit(ok, sizeof ok - 1);
    return (int64_t) (output_hash & 0x7fffffffffffffffULL);
}
