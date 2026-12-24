// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a host function that calls back into its guest: each call back nests one
// invocation deeper, and the store's limit on nesting ends the recursion with a trap rather than with the
// host's stack.

#include <array>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <iostream>
#include <optional>
#include <variant>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

int main()
{
    // --8<-- [start:guest]
    // depth(n) asks the host to go one level deeper.
    constexpr auto Guest = R"(
        (module
          (import "host" "deeper" (func $deeper (param i32) (result i32)))
          (func (export "depth") (param $n i32) (result i32)
            (call $deeper (local.get $n))))
    )";
    // --8<-- [end:guest]
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, Guest);

    // --8<-- [start:limit]
    // At most four invocations in progress at once: the call from main() and three calls back. The fourth
    // call back is one too many.
    auto limits = engine.config().store;
    limits.maxNestedInvocations = 4;
    auto const store = website::makeStore(engine, memory, limits);
    // --8<-- [end:limit]

    // --8<-- [start:host]
    // The host calls depth(n + 1) back through its context, which counts the nesting; a failure of the
    // nested call becomes the host function's own, and so ends the call that called it.
    auto depth = std::optional<api::Function> {};
    auto entered = 0;
    auto imports = api::Imports {};
    imports.define(
        "host",
        "deeper",
        api::FuncType { .params = { api::ValueType { .kind = api::ValueKind::I32 } },
                        .results = { api::ValueType { .kind = api::ValueKind::I32 } } },
        api::makeTypedHostFunction<int32_t(int32_t)>(
            [&](api::HostContext& context, int32_t n) noexcept -> std::expected<int32_t, api::Abrupt> {
                ++entered;
                auto const arguments =
                    std::array { api::Value { api::I32 { static_cast<uint32_t>(n + 1) } } };
                auto results = std::array { api::Value { api::I32 {} } };
                if (auto const nested = context.invoke(depth->address(), arguments, results); !nested)
                    return std::unexpected { nested.error() };
                return static_cast<int32_t>(std::get<api::I32>(results[0]).bits);
            }));
    // --8<-- [end:host]
    auto const instance = website::start(*store, module, imports);
    depth = instance.function("depth");
    auto const call = instance.typed<int32_t(int32_t)>("depth");
    if (!depth || !call)
        website::fail("the guest has no function depth(i32) -> i32");

    // --8<-- [start:call]
    auto const result = call->call(*store, 1);
    if (auto const* trap = result ? nullptr : std::get_if<api::Trap>(&result.error().detail))
        std::cout << std::format(
            "the host was entered {} times, then: {}\n", entered, api::specMessage(*trap));
    // --8<-- [end:call]
    return EXIT_SUCCESS;
}
