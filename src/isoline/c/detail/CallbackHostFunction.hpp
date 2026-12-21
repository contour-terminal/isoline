// SPDX-License-Identifier: Apache-2.0
//
// A host function whose body is a wasm.h callback (wasm_func_new()): the guest's arguments become a
// wasm_val_vec_t, the callback's results values again, and a trap it returns ends the call as a host failure.
//
// The minimal form (plan P17a, Task 13): number values alone, no environment, and the callback's trap is
// deleted rather than handed back to the caller. Task 15 completes it: references, the environment and its
// finalizer, the caller, and traps that keep their identity.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/c/detail/Instance.hpp>
#include <isoline/c/isoline.h>

namespace isoline::c::detail
{

/// The wasm_val_t of the number @p value; nullopt for a value that is no number (a vector, a reference).
[[nodiscard]] inline auto toCNumber(api::Value const& value) noexcept -> std::optional<wasm_val_t>
{
    auto result = wasm_val_t {};
    if (auto const* const i32 = std::get_if<api::I32>(&value))
        result = wasm_val_t { .kind = WASM_I32, .of = { .i32 = std::bit_cast<int32_t>(i32->bits) } };
    else if (auto const* const i64 = std::get_if<api::I64>(&value))
        result = wasm_val_t { .kind = WASM_I64, .of = { .i64 = std::bit_cast<int64_t>(i64->bits) } };
    else if (auto const* const f32 = std::get_if<api::F32>(&value))
        result = wasm_val_t { .kind = WASM_F32, .of = { .f32 = std::bit_cast<float>(f32->bits) } };
    else if (auto const* const f64 = std::get_if<api::F64>(&value))
        result = wasm_val_t { .kind = WASM_F64, .of = { .f64 = std::bit_cast<double>(f64->bits) } };
    else
        return std::nullopt;
    return result;
}

/// The number value of @p value, of the type @p type; nullopt when it is not of that number type.
[[nodiscard]] inline auto fromCNumber(wasm_val_t const& value, binary::ValueType const& type) noexcept
    -> std::optional<api::Value>
{
    if (type == binary::I32 && value.kind == WASM_I32)
        return api::Value { api::I32 { std::bit_cast<uint32_t>(value.of.i32) } };
    if (type == binary::I64 && value.kind == WASM_I64)
        return api::Value { api::I64 { std::bit_cast<uint64_t>(value.of.i64) } };
    if (type == binary::F32 && value.kind == WASM_F32)
        return api::Value { api::F32 { std::bit_cast<uint32_t>(value.of.f32) } };
    if (type == binary::F64 && value.kind == WASM_F64)
        return api::Value { api::F64 { std::bit_cast<uint64_t>(value.of.f64) } };
    return std::nullopt;
}

/// A host function that calls a wasm.h callback.
class CallbackHostFunction final: public api::IHostFunction
{
  public:
    /// @param callback The embedder's callback, not null.
    /// @param results The types of its results.
    CallbackHostFunction(wasm_func_callback_t callback, std::vector<binary::ValueType> results) noexcept:
        _callback { callback }, _results { std::move(results) }
    {
    }

    [[nodiscard]] auto call(api::HostContext& /*context*/,
                            std::span<api::Value const> args,
                            std::span<api::Value> results) noexcept
        -> std::expected<void, api::Abrupt> override
    {
        return boundary(
            [&]() -> std::expected<void, api::Abrupt> {
                auto cArgs = std::vector<wasm_val_t>(args.size());
                for (auto const& [cArg, arg]: std::views::zip(cArgs, args))
                {
                    auto const number = toCNumber(arg);
                    if (!number)
                        return failure(api::HostFailureKind::ArgumentMismatch);
                    cArg = *number;
                }
                auto cResults = std::vector<wasm_val_t>(results.size());
                auto const argVector = wasm_val_vec_t { .size = cArgs.size(), .data = cArgs.data() };
                auto resultVector = wasm_val_vec_t { .size = cResults.size(), .data = cResults.data() };
                if (auto* const trap = _callback(&argVector, &resultVector); trap != nullptr)
                {
                    // Task 15 hands the trap back to the caller; until then it is the embedder's failure.
                    wasm_trap_delete(trap);
                    return failure(api::HostFailureKind::Embedder);
                }
                for (auto const& [result, cResult, type]: std::views::zip(results, cResults, _results))
                {
                    auto value = fromCNumber(cResult, type);
                    if (!value)
                        return failure(api::HostFailureKind::ResultMismatch);
                    result = *value;
                }
                return {};
            },
            [] { return failure(api::HostFailureKind::Embedder); });
    }

  private:
    /// A host failure of @p kind.
    [[nodiscard]] static auto failure(api::HostFailureKind kind) noexcept -> std::expected<void, api::Abrupt>
    {
        return std::unexpected { api::Abrupt {
            api::HostFailure { .kind = kind, .code = 0, .mismatch = std::nullopt } } };
    }

    wasm_func_callback_t _callback;          ///< The embedder's callback.
    std::vector<binary::ValueType> _results; ///< Its results' types.
};

} // namespace isoline::c::detail
