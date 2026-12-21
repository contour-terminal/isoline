// SPDX-License-Identifier: Apache-2.0
//
// The embedding contract's life cycle (docs/embedding.md, "Life cycle"): an engine, a module, a store, the
// imports, an instance and a typed call, each step checked.

#include <cstdint>
#include <cstdlib>
#include <print>
#include <span>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline::api;

namespace
{

/// Reports @p message.
/// @param message What went wrong.
/// @return The program's exit status.
int fail(std::string_view message)
{
    std::println(stderr, "{}", message);
    return EXIT_FAILURE;
}

/// The host function the guest imports as env.log: prints its argument.
/// @param value What the guest logs.
void logValue(int32_t value) noexcept
{
    std::println("the guest logs {}", value);
}

/// Runs the guest @p bytes through every step of the life cycle.
/// @param bytes The guest's binary.
/// @return The program's exit status.
int lifeCycle(std::span<std::byte const> bytes)
{
    // --8<-- [start:life-cycle]
    auto const engine = Engine { EngineConfig { .features = FeatureSet::wasm3() } };
    auto const module = engine.load(bytes); // std::expected<Module, LoadError>
    if (!module)
        return fail(describe(module.error()));
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator }; // the limits of engine.config().store
    auto imports = Imports {};
    auto const i32 = ValueType { .kind = ValueKind::I32 };
    imports.define("env",
                   "log",
                   FuncType { .params = { i32 }, .results = {} },
                   makeTypedHostFunction<void(int32_t)>(&logValue)); // logValue: void(int32_t) noexcept
    auto const instance = store.instantiate(*module, imports); // std::expected<Instance, InstantiateError>
    if (!instance)
        return fail("cannot instantiate the guest");
    // std::expected<TypedCall<int32_t(int32_t)>, TypedCallError>: the signature checked once
    auto const run = instance->typed<int32_t(int32_t)>("run");
    if (!run)
        return fail("the guest has no run(i32) -> i32");
    auto const result = run->call(store, 42); // std::expected<int32_t, CallError>
    // --8<-- [end:life-cycle]
    if (!result)
        return fail("run(42) failed");
    std::println("run(42) = {}", *result);
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    // The guest logs its argument and returns it plus one.
    constexpr auto Guest = R"(
        (module
          (import "env" "log" (func $log (param i32)))
          (func (export "run") (param $x i32) (result i32)
            (call $log (local.get $x))
            (i32.add (local.get $x) (i32.const 1))))
    )";
    auto const wasm = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    if (!wasm)
        return fail(isoline::text::specMessage(wasm.error()));
    return lifeCycle(*wasm);
}
