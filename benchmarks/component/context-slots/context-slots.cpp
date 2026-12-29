// SPDX-License-Identifier: Apache-2.0
//
// The guest of measure.py's context-slots benchmark (issue #576). wasi-sdk 34 keeps the C stack pointer of
// wasm32-wasip3 in context slot 0, so a function with a stack frame calls the component model's context.get
// once and context.set about twice. loop_sin and loop_malloc call such functions, loop_sqrt calls none, and
// loop_get and loop_getset are the bare accesses. README.md has the commands that build it, for C++17, the
// compiler's default.
//
//   component.wasm <phase> <n>    runs the phase's loop once and prints "checksum <its result>"
//
// NO_MAIN builds the loops over libc alone, as a core module, which has no context slots.

#include <cmath>
#include <cstdlib>

extern "C" double loop_sqrt(int n)
{
    double x = n;
    for (int i = 0; i < n; ++i)
        x = std::sqrt(x + i);
    return x;
}

extern "C" double loop_sin(int n)
{
    double x = 0;
    for (int i = 0; i < n; ++i)
        x += std::sin(i * 0.001);
    return x;
}

extern "C" double loop_malloc(int n)
{
    double x = 0;
    for (int i = 0; i < n; ++i)
    {
        auto* p = static_cast<int*>(std::malloc(16 + (i & 31) * 4));
        __asm__ volatile("" ::"r"(p) : "memory"); // keeps the allocation, which is otherwise optimized away
        *p = i;
        x += *p;
        std::free(p);
    }
    return x;
}

#ifndef NO_MAIN

    #include <cerrno>
    #include <climits>
    #include <cstdint>
    #include <cstdio>
    #include <cstring>

extern "C" void* __wasm_get_stack_pointer();
extern "C" void __wasm_set_stack_pointer(void*);

/// The sum of n reads of the stack pointer, modulo 2^32.
extern "C" double loop_get(int n)
{
    std::uint32_t sum = 0;
    for (int i = 0; i < n; ++i)
        sum += reinterpret_cast<std::uintptr_t>(__wasm_get_stack_pointer());
    return sum;
}

/// The stack pointer after n times reading it and writing it back changed, which the end undoes. The value
/// has to change: Wasmtime removes a write of the value just read, which would leave an empty loop to
/// measure. Nothing in the loop uses the stack, so nothing sees the changed value.
extern "C" double loop_getset(int n)
{
    void* const original = __wasm_get_stack_pointer();
    for (int i = 0; i < n; ++i)
        __wasm_set_stack_pointer(
            reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(__wasm_get_stack_pointer()) ^ 16U));
    auto const last = reinterpret_cast<std::uintptr_t>(__wasm_get_stack_pointer());
    __wasm_set_stack_pointer(original);
    return static_cast<double>(last);
}

namespace
{

struct Phase
{
    char const* name;
    double (*loop)(int);
};

constexpr Phase Phases[] = {
    { "get", loop_get }, { "getset", loop_getset }, { "sqrt", loop_sqrt },
    { "sin", loop_sin }, { "malloc", loop_malloc },
};

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3)
    {
        char* end = nullptr;
        errno = 0;
        long const n = std::strtol(argv[2], &end, 10);
        bool const isCount = errno == 0 && end != argv[2] && *end == '\0' && n >= 0 && n <= INT_MAX;
        for (auto const& phase: Phases)
        {
            if (isCount && std::strcmp(argv[1], phase.name) == 0)
            {
                std::printf("checksum %.17g\n", phase.loop(static_cast<int>(n)));
                return 0;
            }
        }
    }
    std::fputs("usage: component.wasm get|getset|sqrt|sin|malloc <n>\n", stderr);
    return 2;
}

#endif
