// SPDX-License-Identifier: Apache-2.0
//
// wasmtime-calls-runner <kind> <calls>, a kind of KindTable
//
// Wasmtime's side of the host call benchmark (docs/design/typed-host-calls.md): the time of one call of
// IdentityModule through the pinned prebuilt C API, by wasmtime_func_call() (checked) or by
// wasmtime_func_call_unchecked() (unchecked), what its typed calls make. Epoch interruption is on, with a
// deadline no run reaches, as every call of Isoline's can be interrupted. The unchecked calls of
// ShapesModule's signatures are published beside them. And the other direction (guest-unchecked,
// docs/design/typed-host-functions.md): GuestCallsModule's calls of its import, a host function made by
// wasmtime_func_new_unchecked(), the fastest a C or C++ embedder can make. And nested calls (#416, milestone
// 2): NestedCallsModule's hops at depth 1 and 32, its import such a host function calling down back, fetched
// ahead, through wasmtime_func_call_unchecked() on its caller's context (nested-unchecked-1,
// nested-unchecked-32). Prints `<kind> <ns> <checksum>`, a nested kind's per hop.
//
// Built beside wasmtime-threads-runner, under its conditions (cmake/IsolineWasmtimeThreadsRunner.cmake).
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <print>
#include <ranges>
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
                                          uint32_t calls,
                                          uint32_t /*depth*/)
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
                                            uint32_t calls,
                                            uint32_t /*depth*/)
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

/// timeUnchecked() of a function that takes and gives back @p Values raw values at the most: @p before writes
/// the arguments into them, @p after reads what the call gave back.
template <std::size_t Values, typename Before, typename After>
isoline::benchmarks::CallTime timeRaw(wasmtime_context_t* context,
                                      wasmtime_func_t const& function,
                                      uint32_t calls,
                                      Before const& before,
                                      After const& after)
{
    return isoline::benchmarks::timeCalls(calls, [&](uint32_t value) {
        auto raw = std::array<wasmtime_val_raw_t, Values> {};
        before(raw, value);
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call_unchecked(context, &function, raw.data(), raw.size(), &trap),
                    "an unchecked call");
        requireNone(trap, "an unchecked call");
        return after(raw, value);
    });
}

isoline::benchmarks::CallTime timeNone(wasmtime_context_t* context,
                                       wasmtime_func_t const& function,
                                       uint32_t calls,
                                       uint32_t /*depth*/)
{
    return timeRaw<1>(
        context, function, calls, [](auto&, uint32_t) {}, [](auto const&, uint32_t value) { return value; });
}

isoline::benchmarks::CallTime timeMixed(wasmtime_context_t* context,
                                        wasmtime_func_t const& function,
                                        uint32_t calls,
                                        uint32_t /*depth*/)
{
    return timeRaw<8>(
        context,
        function,
        calls,
        [](auto& raw, uint32_t value) {
            raw[0].i32 = 1;
            raw[1].i64 = 2;
            raw[2].f32 = std::bit_cast<float32_t>(3.0F);
            raw[3].f64 = std::bit_cast<float64_t>(4.0);
            raw[4].i32 = static_cast<int32_t>(value);
            raw[5].i64 = 6;
            raw[6].f32 = std::bit_cast<float32_t>(7.0F);
            raw[7].f64 = std::bit_cast<float64_t>(8.0);
        },
        [](auto const& raw, uint32_t) { return static_cast<uint32_t>(raw[0].i32); });
}

isoline::benchmarks::CallTime timeSwap(wasmtime_context_t* context,
                                       wasmtime_func_t const& function,
                                       uint32_t calls,
                                       uint32_t /*depth*/)
{
    return timeRaw<2>(
        context,
        function,
        calls,
        [](auto& raw, uint32_t value) {
            raw[0].i32 = static_cast<int32_t>(value);
            raw[1].i64 = 2;
        },
        [](auto const& raw, uint32_t) { return static_cast<uint32_t>(raw[1].i32); });
}

isoline::benchmarks::CallTime timeVector(wasmtime_context_t* context,
                                         wasmtime_func_t const& function,
                                         uint32_t calls,
                                         uint32_t /*depth*/)
{
    return timeRaw<1>(
        context,
        function,
        calls,
        [](auto& raw, uint32_t value) { std::memcpy(raw[0].v128, &value, sizeof(value)); },
        [](auto const& raw, uint32_t) {
            auto value = uint32_t {};
            std::memcpy(&value, raw[0].v128, sizeof(value));
            return value;
        });
}

/// GuestCallsModule's import, made by wasmtime_func_new_unchecked(): returns its argument, in place.
wasm_trap_t* guestIdentity(void* /*environment*/,
                           wasmtime_caller_t* /*caller*/,
                           wasmtime_val_raw_t* /*argumentsAndResults*/,
                           size_t /*count*/)
{
    return nullptr;
}

/// A guest's calls of its import: n per run of GuestCallsModule's export, timed by timeGuestCalls().
isoline::benchmarks::CallTime timeGuest(wasmtime_context_t* context,
                                        wasmtime_func_t const& function,
                                        uint32_t calls,
                                        uint32_t /*depth*/)
{
    return isoline::benchmarks::timeGuestCalls(calls, [&](uint32_t count) {
        auto raw = wasmtime_val_raw_t {};
        raw.i32 = static_cast<int32_t>(count);
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call_unchecked(context, &function, &raw, 1, &trap), "a run of the guest");
        requireNone(trap, "a run of the guest");
        return static_cast<uint32_t>(raw.i32);
    });
}

/// What NestedCallsModule's import, nestedH(), calls down back with: fetched ahead, as a C embedder would.
struct NestedState
{
    isoline::benchmarks::NestedHops hops; ///< h's side.
    wasmtime_func_t down {};              ///< The guest's export down, once it is instantiated.
};

/// NestedCallsModule's import, made by wasmtime_func_new_unchecked(): calls down back through
/// wasmtime_func_call_unchecked() on its caller's context.
wasm_trap_t* nestedH(void* environment, wasmtime_caller_t* caller, wasmtime_val_raw_t* values, size_t)
{
    auto& state = *static_cast<NestedState*>(environment);
    auto* const context = wasmtime_caller_context(caller);
    auto const result = state.hops(static_cast<uint32_t>(values[0].i32), [&](uint32_t k) {
        auto raw = wasmtime_val_raw_t {};
        raw.i32 = static_cast<int32_t>(k);
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call_unchecked(context, &state.down, &raw, 1, &trap), "a nested call");
        requireNone(trap, "a nested call");
        return static_cast<uint32_t>(raw.i32);
    });
    values[0].i32 = static_cast<int32_t>(result);
    return nullptr;
}

/// NestedCallsModule's hops at @p depth: n calls of run's per run, timed by timeNestedCalls().
isoline::benchmarks::CallTime timeNested(wasmtime_context_t* context,
                                         wasmtime_func_t const& function,
                                         uint32_t hops,
                                         uint32_t depth)
{
    if (!isoline::benchmarks::isNestedHopCount(hops, depth))
        requireNone(context, "taking a hop count that is a multiple of 10 times the depth");
    return isoline::benchmarks::timeNestedCalls(hops, depth, [&](uint32_t count) {
        auto raw = wasmtime_val_raw_t {};
        raw.i32 = static_cast<int32_t>(count);
        wasm_trap_t* trap = nullptr;
        requireNone(wasmtime_func_call_unchecked(context, &function, &raw, 1, &trap), "a run of the guest");
        requireNone(trap, "a run of the guest");
        return static_cast<uint32_t>(raw.i32);
    });
}

/// GuestShapesText's imports, made by wasmtime_func_new_unchecked() as GuestCallsModule's is: each returns
/// what Isoline's typed host functions of the same signatures return.
wasm_trap_t* shapeNone(void*, wasmtime_caller_t*, wasmtime_val_raw_t*, size_t)
{
    return nullptr;
}

wasm_trap_t* shapeMixed(void*, wasmtime_caller_t*, wasmtime_val_raw_t* values, size_t)
{
    values[0].i32 = values[4].i32;
    return nullptr;
}

wasm_trap_t* shapeSwap(void*, wasmtime_caller_t*, wasmtime_val_raw_t* values, size_t)
{
    auto const first = values[0].i32;
    auto const second = values[1].i64;
    values[0].i64 = second;
    values[1].i32 = first;
    return nullptr;
}

wasm_trap_t* shapeVector(void*, wasmtime_caller_t*, wasmtime_val_raw_t*, size_t)
{
    return nullptr;
}

/// Adds the caller's memory's first word, as a C embedder reaches the caller's memory.
wasm_trap_t* shapeContext(void*, wasmtime_caller_t* caller, wasmtime_val_raw_t* values, size_t)
{
    auto memory = wasmtime_extern_t {};
    if (!wasmtime_caller_export_get(caller, "memory", 6, &memory) || memory.kind != WASMTIME_EXTERN_MEMORY)
        return wasmtime_trap_new("no memory", 9);
    auto word = uint32_t { 0 };
    std::memcpy(
        &word, wasmtime_memory_data(wasmtime_caller_context(caller), &memory.of.memory), sizeof(word));
    values[0].i32 = static_cast<int32_t>(static_cast<uint32_t>(values[0].i32) + word);
    return nullptr;
}

/// GuestShapesText's imports' callbacks, in its order.
constexpr auto ShapeImports = std::to_array<wasmtime_func_unchecked_callback_t>({
    &shapeNone,
    &shapeMixed,
    &shapeSwap,
    &shapeVector,
    &shapeContext,
});

/// A kind of call this runner times.
struct KindRow
{
    std::string_view name;          ///< As the command line names it.
    std::span<uint8_t const> guest; ///< The guest's bytes.
    std::string_view exportName;    ///< The export it calls.
    /// The guest's one import, a host function of type (i32) -> i32, or null where it imports nothing.
    wasmtime_func_unchecked_callback_t import = nullptr;
    /// The guest as text, which replaces guest where it is not empty: GuestShapesText, its imports
    /// ShapeImports.
    std::string_view text {};
    /// Times it, given the calls to make and depth.
    isoline::benchmarks::CallTime (*time)(wasmtime_context_t*, wasmtime_func_t const&, uint32_t, uint32_t);
    /// NestedCallsModule's hops per call of run's, its import nestedH, which calls down back; 0 for every
    /// other guest.
    uint32_t depth = 0;
};

constexpr auto KindTable = std::to_array<KindRow>({
    { .name = "checked",
      .guest = isoline::benchmarks::IdentityModule,
      .exportName = isoline::benchmarks::IdentityExport,
      .time = &timeChecked },
    { .name = "unchecked",
      .guest = isoline::benchmarks::IdentityModule,
      .exportName = isoline::benchmarks::IdentityExport,
      .time = &timeUnchecked },
    { .name = "unchecked-none",
      .guest = isoline::benchmarks::ShapesModule,
      .exportName = "none",
      .time = &timeNone },
    { .name = "unchecked-mixed",
      .guest = isoline::benchmarks::ShapesModule,
      .exportName = "mixed",
      .time = &timeMixed },
    { .name = "unchecked-swap",
      .guest = isoline::benchmarks::ShapesModule,
      .exportName = "swap",
      .time = &timeSwap },
    { .name = "unchecked-vector",
      .guest = isoline::benchmarks::ShapesModule,
      .exportName = "vector",
      .time = &timeVector },
    { .name = "guest-unchecked",
      .guest = isoline::benchmarks::GuestCallsModule,
      .exportName = isoline::benchmarks::GuestCallsExport,
      .import = &guestIdentity,
      .time = &timeGuest },
    { .name = "guest-unchecked-none",
      .guest = {},
      .exportName = "run_none",
      .import = nullptr,
      .text = isoline::benchmarks::GuestShapesText,
      .time = &timeGuest },
    { .name = "guest-unchecked-mixed",
      .guest = {},
      .exportName = "run_mixed",
      .import = nullptr,
      .text = isoline::benchmarks::GuestShapesText,
      .time = &timeGuest },
    { .name = "guest-unchecked-swap",
      .guest = {},
      .exportName = "run_swap",
      .import = nullptr,
      .text = isoline::benchmarks::GuestShapesText,
      .time = &timeGuest },
    { .name = "guest-unchecked-vector",
      .guest = {},
      .exportName = "run_vector",
      .import = nullptr,
      .text = isoline::benchmarks::GuestShapesText,
      .time = &timeGuest },
    { .name = "guest-unchecked-context",
      .guest = {},
      .exportName = "run_context",
      .import = nullptr,
      .text = isoline::benchmarks::GuestShapesText,
      .time = &timeGuest },
    { .name = "nested-unchecked-1",
      .guest = isoline::benchmarks::NestedCallsModule,
      .exportName = isoline::benchmarks::NestedCallsRunExport,
      .import = &nestedH,
      .time = &timeNested,
      .depth = 1 },
    { .name = "nested-unchecked-32",
      .guest = isoline::benchmarks::NestedCallsModule,
      .exportName = isoline::benchmarks::NestedCallsRunExport,
      .import = &nestedH,
      .time = &timeNested,
      .depth = isoline::benchmarks::NestedCallsDeepDepth },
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
        std::print(stderr, "usage: wasmtime-calls-runner <kind> <calls>; the kinds:");
        for (auto const& row: KindTable)
            std::print(stderr, " {}", row.name);
        std::println(stderr);
        return EXIT_FAILURE;
    }
    auto* const config = wasm_config_new();
    wasmtime_config_epoch_interruption_set(config, true);
    auto const engine = Engine { wasm_engine_new_with_config(config) };
    wasmtime_module_t* rawModule = nullptr;
    auto text = wasm_byte_vec_t {};
    if (!kind->text.empty())
        requireNone(wasmtime_wat2wasm(kind->text.data(), kind->text.size(), &text),
                    "compiling the guest's text");
    auto const guest = kind->text.empty()
                           ? kind->guest
                           : std::span { reinterpret_cast<uint8_t const*>(text.data), text.size };
    requireNone(wasmtime_module_new(engine.get(), guest.data(), guest.size(), &rawModule),
                "compiling the guest");
    auto const module = Module { rawModule };
    wasm_byte_vec_delete(&text);
    auto const store = Store { wasmtime_store_new(engine.get(), nullptr, nullptr) };
    auto* const context = wasmtime_store_context(store.get());
    wasmtime_context_set_epoch_deadline(context, 1);
    auto instance = wasmtime_instance_t {};
    wasm_trap_t* trap = nullptr;
    auto imported = wasmtime_extern_t {};
    // A nested kind's import calls down back, which it finds here once the guest is instantiated.
    auto nested = NestedState { .hops = isoline::benchmarks::NestedHops { kind->depth } };
    if (kind->import != nullptr)
    {
        auto* const type = wasm_functype_new_1_1(wasm_valtype_new_i32(), wasm_valtype_new_i32());
        imported.kind = WASMTIME_EXTERN_FUNC;
        wasmtime_func_new_unchecked(context, type, kind->import, &nested, nullptr, &imported.of.func);
        wasm_functype_delete(type);
    }
    // Each import's type is the module's own: the C API has no V128 value kind to build one with.
    auto shapes = std::array<wasmtime_extern_t, ShapeImports.size()> {};
    if (!kind->text.empty())
    {
        auto types = wasm_importtype_vec_t {};
        wasmtime_module_imports(module.get(), &types);
        if (types.size != ShapeImports.size())
            requireNone(module.get(), "matching the guest's imports");
        for (auto const index: std::views::iota(std::size_t { 0 }, ShapeImports.size()))
        {
            auto const* const type =
                wasm_externtype_as_functype_const(wasm_importtype_type(types.data[index]));
            shapes[index].kind = WASMTIME_EXTERN_FUNC;
            wasmtime_func_new_unchecked(
                context, type, ShapeImports[index], nullptr, nullptr, &shapes[index].of.func);
        }
        wasm_importtype_vec_delete(&types);
    }
    // A shape module's imports, else the one import a host-call kind takes, else none.
    auto const imports =
        !kind->text.empty()
            ? std::span<wasmtime_extern_t const> { shapes }
            : std::span<wasmtime_extern_t const> { &imported, kind->import != nullptr ? 1U : 0U };
    auto const* const importData = imports.empty() ? nullptr : imports.data();
    auto const importCount = imports.size();
    requireNone(wasmtime_instance_new(context, module.get(), importData, importCount, &instance, &trap),
                "instantiating the guest");
    requireNone(trap, "instantiating the guest");
    auto item = wasmtime_extern_t {};
    if (!wasmtime_instance_export_get(
            context, &instance, kind->exportName.data(), kind->exportName.size(), &item)
        || item.kind != WASMTIME_EXTERN_FUNC)
    {
        std::println(stderr, "wasmtime-calls-runner: the guest exports no function {}", kind->exportName);
        return EXIT_FAILURE;
    }
    if (kind->depth != 0)
    {
        auto down = wasmtime_extern_t {};
        auto const name = isoline::benchmarks::NestedCallsDownExport;
        if (!wasmtime_instance_export_get(context, &instance, name.data(), name.size(), &down)
            || down.kind != WASMTIME_EXTERN_FUNC)
        {
            std::println(stderr, "wasmtime-calls-runner: the guest exports no function {}", name);
            return EXIT_FAILURE;
        }
        nested.down = down.of.func;
    }
    auto const measured = kind->time(context, item.of.func, arguments->calls, kind->depth);
    std::println("{} {:.4f} {}", kind->name, measured.nanoseconds, measured.checksum);
    return EXIT_SUCCESS;
}
