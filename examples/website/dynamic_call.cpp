// SPDX-License-Identifier: Apache-2.0
//
// The website's example of the generic calls, for a signature the host learns only at run time: one host
// function serves every import of the guest's "log" module, whatever its parameters, and prints how it was
// called.

#include <array>
#include <bit>
#include <cstdint>
#include <expected>
#include <format>
#include <iostream>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include "Guest.hpp"

namespace api = isoline::api;

namespace
{

// --8<-- [start:guest]
constexpr auto Guest = R"(
    (module
      (import "log" "number" (func $number (param i32)))
      (import "log" "point" (func $point (param f64 f64)))
      (func (export "run") (param $n i32)
        (call $number (local.get $n))
        (call $point (f64.const 1.5) (f64.const -2))))
)";
// --8<-- [end:guest]

/// Visits a variant with one lambda per alternative.
template <typename... Lambdas>
struct Overloaded: Lambdas...
{
    using Lambdas::operator()...;
};

/// A value as text.
/// @param value The value.
/// @return Its text: a number, or what kind of value it is.
std::string textOf(api::Value const& value)
{
    return std::visit(
        Overloaded {
            [](api::I32 const& number) { return std::format("{}", std::bit_cast<int32_t>(number.bits)); },
            [](api::I64 const& number) { return std::format("{}", std::bit_cast<int64_t>(number.bits)); },
            [](api::F32 const& number) { return std::format("{}", std::bit_cast<float>(number.bits)); },
            [](api::F64 const& number) { return std::format("{}", std::bit_cast<double>(number.bits)); },
            [](api::V128 const&) { return std::string { "v128" }; },
            [](api::Ref const&) { return std::string { "ref" }; },
        },
        value);
}

} // namespace

int main()
{
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, Guest);
    auto const store = website::makeStore(engine, memory);

    // --8<-- [start:define]
    auto imports = api::Imports {};
    for (auto const& import: module.imports())
    {
        auto const* type = std::get_if<api::FuncType const*>(&import.type);
        if (import.module != "log" || type == nullptr)
            continue;
        // The arguments arrive as a span of Values, as many and of the types the import says.
        auto log = [name = std::string { import.name }](
                       api::HostContext& /*context*/,
                       std::span<api::Value const> arguments,
                       std::span<api::Value> /*results*/) noexcept -> std::expected<void, api::Abrupt> {
            auto line = std::format("log.{}(", name);
            auto separator = "";
            for (auto const& argument: arguments)
            {
                line += std::format("{}{}", separator, textOf(argument));
                separator = ", ";
            }
            std::cout << line << ")\n";
            return {};
        };
        imports.define("log", std::string { import.name }, **type, api::makeHostFunction(std::move(log)));
    }
    auto const instance = website::start(*store, module, imports);
    // --8<-- [end:define]

    // --8<-- [start:call]
    auto const run = instance.function("run");
    auto const arguments = std::to_array<api::Value>({ api::I32 { 42 } });
    if (!run || !instance.call(*run, arguments, {}))
        website::fail("run() failed");
    // --8<-- [end:call]
    return EXIT_SUCCESS;
}
