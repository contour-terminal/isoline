// SPDX-License-Identifier: Apache-2.0
#pragma once

// Spike (#416, docs/design/typed-host-functions.md): a typed leaf host function of type (i32) -> i32, which
// generated code calls natively through its record. Throwaway: never merged.

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/HostFunction.hpp>

namespace isoline::runtime
{

/// What a typed host function's dispatch row points at (FunctionDispatch::context): its thunk and its callable.
/// The thunk returns the result in the low word, and 0, or its trap's code plus one, in the high word.
struct TypedHostRecord
{
    uint64_t (*thunk)(void const* callable, uint64_t argument) noexcept = nullptr; ///< The native entry.
    void const* callable = nullptr;                                               ///< What it calls.
};

/// The spike's typed leaf host function: @p F is `uint32_t(uint32_t) noexcept`, or returns
/// `std::expected<uint32_t, TrapCode>` to trap.
template <typename F>
class TypedLeafPrototype final: public IHostFunction
{
  public:
    explicit TypedLeafPrototype(F function): _function { std::move(function) } {}

    [[nodiscard]] std::expected<void, Abrupt> call(HostContext& /*context*/,
                                                   std::span<Value const> args,
                                                   std::span<Value> results) noexcept override
    {
        auto const outcome = invoke(&_function, std::get<I32>(args[0]).bits);
        if (auto const trap = outcome >> 32; trap != 0)
            return std::unexpected { Abrupt { Trap { static_cast<TrapCode>(trap - 1) } } };
        results[0] = Value { I32 { static_cast<uint32_t>(outcome) } };
        return {};
    }

    [[nodiscard]] TypedHostRecord const* typedRecord(binary::FuncType const& type) const noexcept override
    {
        auto const identity = binary::FuncType { .params = { binary::I32 }, .results = { binary::I32 } };
        return type == identity ? &_record : nullptr;
    }

  private:
    static uint64_t invoke(void const* callable, uint64_t argument) noexcept
    {
        auto const& function = *static_cast<F const*>(callable);
        auto const result = function(static_cast<uint32_t>(argument));
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(result)>, uint32_t>)
            return result;
        else
        {
            if (!result)
                return (uint64_t { std::to_underlying(result.error()) } + 1) << 32;
            return *result;
        }
    }

    F _function;
    TypedHostRecord _record { .thunk = &invoke, .callable = &_function };
};

/// The spike's typed leaf host function of @p function.
template <typename F>
[[nodiscard]] std::shared_ptr<IHostFunction> makeTypedLeafPrototype(F function)
{
    return std::make_shared<TypedLeafPrototype<F>>(std::move(function));
}

} // namespace isoline::runtime
