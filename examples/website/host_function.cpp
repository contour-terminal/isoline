// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a host function: the guest asks the host to print a line from its memory.

#include <cstdint>
#include <expected>
#include <iostream>
#include <span>
#include <variant>

#include "Guest.hpp"

namespace api = isoline::api;

namespace
{

// --8<-- [start:guest]
constexpr auto Guest = R"(
    (module
      (import "host" "print" (func $print (param $at i32) (param $length i32)))
      (memory (export "memory") 1)
      (data (i32.const 0) "Hello from the guest!")
      (func (export "greet")
        (call $print (i32.const 0) (i32.const 21))))
)";
// --8<-- [end:guest]

// --8<-- [start:function]
/// Prints `length` bytes of the guest's memory, starting at `at`.
std::expected<void, api::Abrupt> print(api::HostContext& context,
                                       std::span<api::Value const> arguments,
                                       std::span<api::Value> /*results*/) noexcept
{
    auto const at = uint64_t { std::get<api::I32>(arguments[0]).bits };
    auto const length = uint64_t { std::get<api::I32>(arguments[1]).bits };
    auto const memory = context.callerMemory(0);
    if (!memory || at + length > memory->size()) // Never trust a guest's numbers.
        return std::unexpected { api::Abrupt { api::HostFailure {
            .kind = api::HostFailureKind::Embedder, .code = 1, .mismatch = std::nullopt } } };
    for (auto const byte: memory->subspan(at, length))
        std::cout << static_cast<char>(byte);
    std::cout << '\n';
    return {};
}
// --8<-- [end:function]

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, Guest);
    auto const store = website::makeStore(engine, memory);

    // --8<-- [start:define]
    auto const i32 = api::ValueType { .kind = api::ValueKind::I32 };
    auto imports = api::Imports {};
    imports.define("host",
                   "print",
                   api::FuncType { .params = { i32, i32 }, .results = {} },
                   api::makeHostFunction(&print));
    auto const instance = website::start(*store, module, imports);
    // --8<-- [end:define]

    auto const greet = instance.function("greet");
    if (!greet || !instance.call(*greet, {}, {}))
        website::fail("greet() failed");
    return EXIT_SUCCESS;
}
