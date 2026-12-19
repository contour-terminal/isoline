// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/BuiltinCalls.hpp>

#include <core/Assert.hpp>

#include <limits>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

using canonical::TrapCode;
using canonical::trapOf;

namespace
{

    /// The core function of an async-half built-in: runs its operation and writes its result as its core
    /// type says.
    class AsyncBuiltin final: public isoline::api::IHostFunction
    {
      public:
        AsyncBuiltin(IBuiltinHost& host, isoline::api::ValueKind result, AsyncOperation operation) noexcept:
            _host { &host }, _result { result }, _operation { std::move(operation) }
        {
        }

        [[nodiscard]] std::expected<void, isoline::api::Abrupt> call(
            isoline::api::HostContext& /*context*/,
            std::span<isoline::api::Value const> args,
            std::span<isoline::api::Value> results) noexcept override
        {
            auto outcome = _operation(args);
            if (!outcome)
                return std::unexpected { abruptOf(*_host, std::move(outcome.error())) };
            // The store checked the results' count against the function's type.
            auto const produced = outcome->has_value();
            ISOLINE_PRECONDITION(results.size() == (produced ? 1U : 0U));
            if (!*outcome)
                return {};
            if (_result == isoline::api::ValueKind::I64)
                results[0] = isoline::api::I64 { .bits = **outcome };
            else
                results[0] = isoline::api::I32 { .bits = static_cast<uint32_t>(**outcome) };
            return {};
        }

      private:
        IBuiltinHost* _host;
        isoline::api::ValueKind _result; ///< The core type of its result, if it has one.
        AsyncOperation _operation;
    };

} // namespace

isoline::api::ValueType pointerValueType(canonical::PointerType pointer) noexcept
{
    return pointer == canonical::PointerType::I64
               ? isoline::api::ValueType { .kind = isoline::api::ValueKind::I64 }
               : CoreI32;
}

isoline::api::FuncType i32Type(std::size_t params, std::size_t results)
{
    return isoline::api::FuncType { .params = std::vector(params, CoreI32),
                                    .results = std::vector(results, CoreI32) };
}

BuiltinFunction asyncBuiltin(BuiltinBinding const& binding,
                             isoline::api::FuncType type,
                             AsyncOperation operation)
{
    auto const result = type.results.empty() ? isoline::api::ValueKind::I32 : type.results.front().kind;
    return BuiltinFunction { .type = std::move(type),
                             .function =
                                 std::make_shared<AsyncBuiltin>(binding.host, result, std::move(operation)) };
}

uint64_t bitsOf(isoline::api::Value const& value) noexcept
{
    if (auto const* const wide = std::get_if<isoline::api::I64>(&value))
        return wide->bits;
    ISOLINE_PRECONDITION(std::holds_alternative<isoline::api::I32>(value));
    // std::get, not a dereferenced get_if: GCC's -Wnull-dereference reads no contract into the pointer.
    return std::get<isoline::api::I32>(value).bits;
}

uint32_t indexArgument(isoline::api::Value const& value) noexcept
{
    auto const bits = bitsOf(value);
    ISOLINE_PRECONDITION(bits <= std::numeric_limits<uint32_t>::max());
    return static_cast<uint32_t>(bits);
}

ComponentStore& storeOf(BuiltinBinding const& binding) noexcept
{
    ISOLINE_PRECONDITION(binding.store != nullptr);
    return *binding.store;
}

std::expected<std::optional<uint64_t>, CallError> noResult(std::expected<void, Trap> outcome)
{
    if (!outcome)
        return std::unexpected { CallError { std::move(outcome.error()) } };
    return std::optional<uint64_t> {};
}

std::expected<void, Trap> checkMayLeave(IBuiltinHost& host, uint32_t instance)
{
    if (host.resources().instances()[instance].mayLeave == MayLeave::No)
        return std::unexpected { trapOf(TrapCode::CannotLeave) };
    return {};
}

Thread& currentThreadOf(IBuiltinHost& host) noexcept
{
    auto* const thread = host.currentThread();
    ISOLINE_PRECONDITION(thread != nullptr);
    return *thread;
}

isoline::api::Abrupt abruptOf(IBuiltinHost& host, CallError error)
{
    if (auto* trap = std::get_if<Trap>(&error))
    {
        host.pendingTrap().raise(std::move(*trap));
        return isoline::api::Abrupt { canonical::carrierTrap() };
    }
    return isoline::api::Abrupt { std::get<isoline::api::HostFailure>(std::move(error)) };
}

} // namespace isoline::component::runtime
