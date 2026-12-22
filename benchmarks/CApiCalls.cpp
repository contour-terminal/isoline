// SPDX-License-Identifier: Apache-2.0
// The C API's cost over the C++ API (plan P17a, Task 24): one guest, `(func (result i32) i32.const 1)` and a
// mutable i32 global, on the interpreter, called and read through each API. Each row runs its operations
// after a warm-up, five times; its median nanoseconds per operation print as `c-api-calls <row> <ns>`. Rows:
//
// - cpp-call: Instance::call() with value spans, the C++ API's dynamic call.
// - c-wasm-func-call: wasm_func_call(), wasm.h's call: the store's lock, its entry guard, the values
// converted.
// - c-isoline-func-call: isoline_func_call(), the same over isoline_val_t.
// - cpp-global-get: Store::globalValue().
// - c-wasm-global-get: wasm_global_get(), an accessor: the store's lock and the value converted.
//
// Usage: isoline-benchmark-c-calls [--iterations <operations>] [--row <row>]
// (default 1 000 000 operations, every row; one row alone is for a counter tool such as callgrind or `perf
// stat`).
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/c/isoline.h>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

namespace api = isoline::api;

/// The guest every row runs.
constexpr auto Guest = R"(
    (module
      (func (export "one") (result i32) (i32.const 1))
      (global (export "counter") (mut i32) (i32.const 7)))
)";

/// The operations before the timed runs.
constexpr auto WarmUpOperations = uint64_t { 100'000 };

/// The timed runs, of which the median is reported.
constexpr auto TimedRuns = std::size_t { 5 };

/// The operations of one timed run, unless --iterations says otherwise.
constexpr auto DefaultOperations = uint64_t { 1'000'000 };

/// Whether a row's operations all went as expected.
enum class Outcome : uint8_t
{
    Failed,    ///< One went wrong: the row's number would be meaningless.
    Succeeded, ///< Every one did.
};

/// One row: its name, and the operations it times.
struct Row
{
    std::string_view name;                      ///< Its name, as --row selects it.
    std::function<Outcome(uint64_t count)> run; ///< Runs @p count operations.
};

/// The median nanoseconds per operation of @p run, after a warm-up; nothing where an operation went wrong.
[[nodiscard]] std::optional<double> medianOf(std::function<Outcome(uint64_t)> const& run, uint64_t count)
{
    if (run(WarmUpOperations) == Outcome::Failed)
        return std::nullopt;
    auto samples = std::array<double, TimedRuns> {};
    for (auto& sample: samples)
    {
        auto const start = std::chrono::steady_clock::now();
        if (run(count) == Outcome::Failed)
            return std::nullopt;
        auto const elapsed =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
        sample = elapsed.count() / static_cast<double>(count);
    }
    std::ranges::sort(samples);
    return samples[TimedRuns / 2];
}

/// The C side's objects, deleted in order.
struct CSide
{
    wasm_engine_t* engine = nullptr;     ///< The interpreter.
    wasm_store_t* store = nullptr;       ///< Its store.
    wasm_module_t* module = nullptr;     ///< The guest.
    wasm_instance_t* instance = nullptr; ///< Its instance.
    wasm_extern_vec_t exports {};        ///< Its exports: "one", "counter".

    CSide() = default;
    CSide(CSide const&) = delete;
    CSide& operator=(CSide const&) = delete;
    CSide(CSide&&) = delete;
    CSide& operator=(CSide&&) = delete;

    ~CSide()
    {
        wasm_extern_vec_delete(&exports);
        wasm_instance_delete(instance);
        wasm_module_delete(module);
        wasm_store_delete(store);
        wasm_engine_delete(engine);
    }
};

/// Sets up @p side on the interpreter from @p wasm.
/// @return Nothing; or why a step was refused.
[[nodiscard]] std::expected<void, std::string> setUp(CSide& side, std::span<std::byte const> wasm)
{
    isoline_engine_options_t* options = nullptr;
    auto* error = isoline_engine_options_new(&options);
    if (error == nullptr)
        error = isoline_engine_options_set_engine(options, ISOLINE_EXECUTION_ENGINE_INTERPRETER);
    if (error == nullptr)
        error = isoline_engine_new(options, &side.engine);
    isoline_engine_options_delete(options);
    if (error == nullptr)
    {
        side.store = wasm_store_new(side.engine);
        error = isoline_module_new(
            side.engine, reinterpret_cast<uint8_t const*>(wasm.data()), wasm.size(), &side.module);
    }
    if (error == nullptr)
        error = isoline_instance_new(side.store, side.module, nullptr, 0, &side.instance, nullptr);
    if (error != nullptr)
    {
        auto message = std::string { isoline_error_message(error) };
        isoline_error_delete(error);
        return std::unexpected { std::move(message) };
    }
    wasm_instance_exports(side.instance, &side.exports);
    if (side.exports.size != 2)
        return std::unexpected { std::string { "the guest's exports are not its two" } };
    return {};
}

/// The rows, over the C++ API's @p store and @p instance and the C API's @p side.
[[nodiscard]] std::vector<Row> rowsOf(api::Store& store, api::Instance const& instance, CSide const& side)
{
    auto const function = *instance.function("one");
    auto const global = *instance.global("counter");
    auto const* cFunction = wasm_extern_as_func_const(side.exports.data[0]);
    auto const* cGlobal = wasm_extern_as_global_const(side.exports.data[1]);
    return {
        { "cpp-call",
          [&instance, function](uint64_t count) {
              auto results = std::array<api::Value, 1> {};
              for ([[maybe_unused]] auto const operation: std::views::iota(uint64_t { 0 }, count))
                  if (!instance.call(function, {}, results))
                      return Outcome::Failed;
              return Outcome::Succeeded;
          } },
        { "c-wasm-func-call",
          [cFunction](uint64_t count) {
              auto results = std::array<wasm_val_t, 1> {};
              auto arguments = wasm_val_vec_t { 0, nullptr };
              auto resultVector = wasm_val_vec_t { results.size(), results.data() };
              for ([[maybe_unused]] auto const operation: std::views::iota(uint64_t { 0 }, count))
                  if (auto* trap = wasm_func_call(cFunction, &arguments, &resultVector))
                  {
                      wasm_trap_delete(trap);
                      return Outcome::Failed;
                  }
              return results[0].of.i32 == 1 ? Outcome::Succeeded : Outcome::Failed;
          } },
        { "c-isoline-func-call",
          [cFunction](uint64_t count) {
              auto results = std::array<isoline_val_t, 1> {};
              for ([[maybe_unused]] auto const operation: std::views::iota(uint64_t { 0 }, count))
                  if (auto* error =
                          isoline_func_call(cFunction, nullptr, 0, results.data(), results.size(), nullptr))
                  {
                      isoline_error_delete(error);
                      return Outcome::Failed;
                  }
              return results[0].of.i32 == 1 ? Outcome::Succeeded : Outcome::Failed;
          } },
        { "cpp-global-get",
          [&store, global](uint64_t count) {
              for ([[maybe_unused]] auto const operation: std::views::iota(uint64_t { 0 }, count))
                  if (!store.globalValue(global))
                      return Outcome::Failed;
              return Outcome::Succeeded;
          } },
        { "c-wasm-global-get",
          [cGlobal](uint64_t count) {
              auto value = wasm_val_t {};
              for ([[maybe_unused]] auto const operation: std::views::iota(uint64_t { 0 }, count))
                  wasm_global_get(cGlobal, &value);
              return value.kind == WASM_I32 && value.of.i32 == 7 ? Outcome::Succeeded : Outcome::Failed;
          } },
    };
}

/// The value of option @p name among @p arguments, if given.
[[nodiscard]] std::optional<std::string_view> optionOf(std::span<char const* const> arguments,
                                                       std::string_view name)
{
    for (auto const index: std::views::iota(std::size_t { 1 }, arguments.size()))
        if (arguments[index - 1] == name)
            return std::string_view { arguments[index] };
    return std::nullopt;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span<char const* const> { argv, static_cast<std::size_t>(argc) };
    auto count = DefaultOperations;
    if (auto const text = optionOf(arguments, "--iterations"))
    {
        auto const [end, status] = std::from_chars(text->data(), text->data() + text->size(), count);
        if (status != std::errc {} || end != text->data() + text->size() || count == 0)
        {
            std::cerr << "c-api-calls: --iterations takes a positive count\n";
            return EXIT_FAILURE;
        }
    }
    auto const only = optionOf(arguments, "--row");

    auto const wasm = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    if (!wasm)
        return EXIT_FAILURE;
    auto const engine = api::Engine { api::EngineConfig {} };
    auto const module = engine.load(*wasm);
    if (!module)
        return EXIT_FAILURE;
    auto memory = api::HeapMemoryAllocator {};
    auto const store = api::Store::create(engine, memory, api::StoreOptions {});
    if (!store)
        return EXIT_FAILURE;
    auto const instance = (*store)->instantiate(*module, api::Imports {});
    if (!instance)
        return EXIT_FAILURE;
    auto side = CSide {};
    if (auto const ready = setUp(side, *wasm); !ready)
    {
        std::cerr << std::format("c-api-calls: {}\n", ready.error());
        return EXIT_FAILURE;
    }

    auto ranAny = false;
    for (auto const& row: rowsOf(**store, *instance, side))
    {
        if (only && *only != row.name)
            continue;
        ranAny = true;
        auto const median = medianOf(row.run, count);
        if (!median)
        {
            std::cerr << std::format("c-api-calls: {} failed\n", row.name);
            return EXIT_FAILURE;
        }
        std::cout << std::format("c-api-calls {} {:.2f}\n", row.name, *median);
    }
    if (!ranAny)
    {
        std::cerr << "c-api-calls: no such row\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
