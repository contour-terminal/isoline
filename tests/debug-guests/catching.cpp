// SPDX-License-Identifier: Apache-2.0
//
// A debug guest (guests.txt): a function that throws, and its handler in the caller, for steps that an
// exception ends. The comments `stop:`, `shows:`, `may show:` and
// `returns:` are read by tests: guests.txt says how.
//
// returns: 12

// The tag of C++'s exceptions, which the SDK has in its libraries.
__asm__(".tagtype __cpp_exception i32\n"
        ".globl __cpp_exception\n"
        "__cpp_exception:\n");

static int volatile source = 5;
static int volatile sink;

// What the compiler calls around a handler. Nothing is allocated, so there is nothing for them to do.
// As those of a library, they have no debug information.
extern "C" __attribute__((nodebug)) void* __cxa_begin_catch(void* object) noexcept
{
    return object;
}

extern "C" __attribute__((nodebug)) void __cxa_end_catch()
{
}

__attribute__((noinline)) static int leave(int value)
{
    // shows: value = 5
    sink = value; // stop: leave
    if (value > 3)
        __builtin_wasm_throw(0, nullptr);
    return value;
}

__attribute__((noinline)) static int guarded(int value)
{
    // may show: value = 5
    // may show: result = 1
    int result = 1;
    try
    {
        result = leave(value);
        sink = result;
    }
    catch (...)
    {
        sink = 7; // stop: handler
        result = sink;
    }
    return result + value;
}

extern "C" __attribute__((export_name("run"))) int run()
{
    int const thrown = guarded(source);
    if (thrown != 12)
        return -__LINE__;
    int const returned = guarded(2);
    if (returned != 4)
        return -__LINE__;
    return thrown;
}
