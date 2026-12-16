// SPDX-License-Identifier: Apache-2.0
//
// wasmtime-calls-runner <checked|unchecked> <calls>
//
// Wasmtime's side of the host call benchmark (docs/design/typed-host-calls.md): the time of one call of
// IdentityModule through the pinned prebuilt C API, by wasmtime_func_call() (checked) or by
// wasmtime_func_call_unchecked() (unchecked), what its typed calls make. Epoch interruption is on, with a
// deadline no run reaches, as every call of Isoline's can be interrupted. Prints `<kind> <ns> <checksum>`.
//
// Built beside wasmtime-threads-runner, under its conditions (cmake/IsolineWasmtimeThreadsRunner.cmake).
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <print>
#include <span>
#include <string_view>

#include <wasmtime.h>

#include <CallGuest.hpp>

namespace
{

/// Deletes a Wasmtime object by its own function.
template <auto Delete>
struct Deleter
{
    template <typename T>
    void operator()(T* object) const noexcept
    {
        Delete(object);
    }
};

using Engine = std::unique_ptr<wasm_engine_t, Deleter<&wasm_engine_delete>>;
using Module = std::unique_ptr<wasmtime_module_t, Deleter<&wasmtime_module_delete>>;
using Store = std::unique_ptr<wasmtime_store_t, Deleter<&wasmtime_store_delete>>;

/// Ends the process with @p step named when @p failed is set: a benchmark has nothing to recover.
void requireNone(void const* failed, std::string_view step)
{
    if (failed == nullptr)
        return;
    std::println(stderr, "wasmtime-calls-runner: {} failed", step);
    std::_Exit(EXIT_FAILURE);
}

/// wasmtime_func_call(): every argument and result a tagged value, checked against the function's type.
isoline::benchmarks::CallTime timeChecked(wasmtime_context_t* context,
                                          wasmtime_func_t const& function,
                                          uint32_t calls)
{
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto argument = wasmtime_val_t {};
        argument.kind = WASMTIME_I32;
        argument.of.i32 = static_cast<int32_t>(value);
        auto result = wasmtime_val_t {};
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call(context, &function, &argument, 1, &result, 1, &trap),
                    "a checked call");
        requireNone(trap, "a checked call");
        return static_cast<uint32_t>(result.of.i32);
    });
}

/// wasmtime_func_call_unchecked(): raw values in one array, the arguments in and the results out.
isoline::benchmarks::CallTime timeUnchecked(wasmtime_context_t* context,
                                            wasmtime_func_t const& function,
                                            uint32_t calls)
{
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto raw = wasmtime_val_raw_t {};
        raw.i32 = static_cast<int32_t>(value);
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call_unchecked(context, &function, &raw, 1, &trap), "an unchecked call");
        requireNone(trap, "an unchecked call");
        return static_cast<uint32_t>(raw.i32);
    });
}

/// A kind of call this runner times.
struct KindRow
{
    std::string_view name; ///< As the command line names it.
    /// Times it.
    isoline::benchmarks::CallTime (*time)(wasmtime_context_t*, wasmtime_func_t const&, uint32_t);
};

constexpr auto KindTable = std::to_array<KindRow>({
    { .name = "checked", .time = &timeChecked },
    { .name = "unchecked", .time = &timeUnchecked },
});

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments =
        isoline::benchmarks::callArgumentsOf(std::span { argv, static_cast<std::size_t>(argc) });
    auto const* const kind =
        arguments ? std::ranges::find(KindTable, arguments->kind, &KindRow::name) : KindTable.end();
    if (kind == KindTable.end())
    {
        std::println(stderr, "usage: wasmtime-calls-runner <checked|unchecked> <calls>");
        return EXIT_FAILURE;
    }
    auto* const config = wasm_config_new();
    wasmtime_config_epoch_interruption_set(config, true);
    auto const engine = Engine { wasm_engine_new_with_config(config) };
    wasmtime_module_t* rawModule = nullptr;
    requireNone(wasmtime_module_new(engine.get(),
                                    isoline::benchmarks::IdentityModule.data(),
                                    isoline::benchmarks::IdentityModule.size(),
                                    &rawModule),
                "compiling the guest");
    auto const module = Module { rawModule };
    auto const store = Store { wasmtime_store_new(engine.get(), nullptr, nullptr) };
    auto* const context = wasmtime_store_context(store.get());
    wasmtime_context_set_epoch_deadline(context, 1);
    auto instance = wasmtime_instance_t {};
    wasm_trap_t* trap = nullptr;
    requireNone(wasmtime_instance_new(context, module.get(), nullptr, 0, &instance, &trap),
                "instantiating the guest");
    requireNone(trap, "instantiating the guest");
    auto item = wasmtime_extern_t {};
    if (!wasmtime_instance_export_get(context,
                                      &instance,
                                      isoline::benchmarks::IdentityExport.data(),
                                      isoline::benchmarks::IdentityExport.size(),
                                      &item)
        || item.kind != WASMTIME_EXTERN_FUNC)
    {
        std::println(stderr, "wasmtime-calls-runner: the guest exports no function run");
        return EXIT_FAILURE;
    }
    auto const measured = kind->time(context, item.of.func, arguments->calls);
    std::println("{} {:.4f} {}", kind->name, measured.nanoseconds, measured.checksum);
    return EXIT_SUCCESS;
}
