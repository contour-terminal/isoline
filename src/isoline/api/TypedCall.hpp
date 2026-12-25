// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/Inline.hpp>
#include <isoline/api/CallError.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/TypedValue.hpp>

/// Typed calls: a guest function as a C++ signature, checked once where the handle is made and then called
/// without converting or looking anything up again (docs/embedding.md, docs/design/typed-host-calls.md).
namespace isoline::api
{

namespace detail
{
    using runtime::typed::TypedNumber;
    using runtime::typed::TypedResults;
    using runtime::typed::TypedValue;
} // namespace detail

/// Why a typed call could not be made.
enum class TypedCallFailure : uint8_t
{
    NotExported,       ///< The instance exports no function of that name.
    ForeignHandle,     ///< The function is another store's.
    StoreDeleted,      ///< The instance's store is gone.
    SignatureMismatch, ///< The function's type is not the C++ signature's.
};

/// A typed call that could not be made.
struct TypedCallError
{
    TypedCallFailure failure = TypedCallFailure::NotExported; ///< Why.
    std::optional<FuncType> found {}; ///< SignatureMismatch: the type the function has.
};

/// A guest function called as a C++ function of @p Signature, a function type R(Args...): only the
/// specialization below is defined.
template <typename Signature>
class TypedCall;

/// A guest function called as a C++ function of the signature @p R(@p Args...), made by Store::typed() and
/// Instance::typed(), which check the function's type once.
///
/// A parameter or result is int32_t or uint32_t for an i32, int64_t or uint64_t for an i64, float, double,
/// V128, or Ref for any reference. No result is void, several are a std::tuple.
///
/// The outermost call of a thread runs straight into compiled code, its arguments in registers; its first
/// call of a store, and every call with something unusual (a nested one, one with a reference, a host
/// rounding otherwise, an interpreter), takes Store::call()'s path. Which one it takes shows in nothing but
/// the time.
///
/// Small and freely copied. It names its store as a Function does: calling it with another is refused, and
/// the store it is called with must be alive.
template <typename R, typename... Args>
class TypedCall<R(Args...)>
{
  public:
    /// Calls the function. noexcept, as Store::call() is and for its reason.
    /// @param store The store it was made in.
    /// @param args The arguments.
    /// @return The result; or how it failed, as Store::call() says it: ForeignHandle for another store; an
    ///         ArgumentMismatch only for a reference not of its parameter's type; or how the call ended.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<R, CallError> call(Store& store,
                                                                         Args... args) const noexcept
    {
        if constexpr (HasReference)
            return callChecked(store, args...);
        else
        {
            if (_target == nullptr || !_function.isOf(store.id())) [[unlikely]]
                return callChecked(store, args...);
            auto const stack = execution::stackPointerNow();
            auto& lane = *_target->lane;
            if (!lane.admits(stack)) [[unlikely]]
                return callAndPrepare(store, stack, args...);
            return callThroughLane(store, lane, stack, args...);
        }
    }

  private:
    friend class Store;

    using Results = detail::TypedResults<R>::List;
    static constexpr auto ResultCount = std::tuple_size_v<Results>;

    /// Whether the types of @p List (a std::tuple) include a reference. A trait, not a lambda called in a
    /// constant expression: no code of it is left for a run to reach.
    template <typename List>
    struct HoldsReference: std::false_type
    {
    };
    template <typename... Ts>
    struct HoldsReference<std::tuple<Ts...>>: std::bool_constant<(std::is_same_v<Ts, Ref> || ...)>
    {
    };

    /// Whether the signature has a reference, which only the checked path takes.
    static constexpr auto HasReference =
        HoldsReference<std::tuple<Args...>>::value || HoldsReference<Results>::value;

    /// The one result of a function that has one, else void.
    template <typename List>
    struct FirstOf
    {
        using Type = void;
    };
    template <typename First, typename... Rest>
    struct FirstOf<std::tuple<First, Rest...>>
    {
        using Type = First;
    };

    /// Whether the results come back in cells (compiler::TypedEntryResult::Cells).
    static constexpr auto InCells = ResultCount > 1 || std::is_same_v<typename FirstOf<Results>::Type, V128>;

    /// A handle of @p function, whose type was checked, reached through @p target; null for the checked path
    /// alone.
    TypedCall(Function function, execution::TypedTarget const* target) noexcept:
        _function { std::move(function) }, _target { target }
    {
    }

    /// Whether @p type is the signature's.
    [[nodiscard]] static bool matches(FuncType const& type) noexcept
    {
        if (type.params.size() != sizeof...(Args) || type.results.size() != ResultCount)
            return false;
        return [&]<std::size_t... Ps, std::size_t... Rs>(std::index_sequence<Ps...>,
                                                         std::index_sequence<Rs...>) {
            return (detail::TypedValue<Args>::matches(type.params[Ps]) && ...)
                   && (detail::TypedValue<std::tuple_element_t<Rs, Results>>::matches(type.results[Rs])
                       && ...);
        }(std::index_sequence_for<Args...> {}, std::make_index_sequence<ResultCount> {});
    }

    /// The signature's result made of element @p element(index) of each.
    template <typename Element>
    [[nodiscard]] static R resultOf(Element const& element)
    {
        return [&]<std::size_t... Rs>(std::index_sequence<Rs...>) {
            return R { element(std::integral_constant<std::size_t, Rs> {})... };
        }(std::make_index_sequence<ResultCount> {});
    }

    /// The call through @p lane, which admits it.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<R, CallError> callThroughLane(
        Store& store, execution::TypedLane& lane, std::uintptr_t stack, Args const&... args) const noexcept
    {
        if constexpr (InCells)
        {
            auto cells = std::array<runtime::RawValue, ResultCount> {};
            auto record = _target->record;
            record.results = cells.data();
            lane.begin(stack);
            entryAs<void>()(&record, detail::TypedValue<Args>::toHost(args)...);
            if (!lane.end()) [[unlikely]]
                if (auto failed = store.abandonTypedCall(lane))
                    return std::unexpected { *std::move(failed) };
            return resultOf([&](auto index) {
                return detail::TypedValue<std::tuple_element_t<index, Results>>::fromCell(cells[index]);
            });
        }
        else if constexpr (std::is_void_v<R>)
        {
            lane.begin(stack);
            entryAs<void>()(&_target->record, detail::TypedValue<Args>::toHost(args)...);
            if (!lane.end()) [[unlikely]]
                if (auto failed = store.abandonTypedCall(lane))
                    return std::unexpected { *std::move(failed) };
            return {};
        }
        else
            return callReturningOne<typename FirstOf<Results>::Type>(store, lane, stack, args...);
    }

    /// callThroughLane() of a function whose one result, of @p Only, comes back in a register. A function
    /// template of its own, so that no compiler forms the type of a first result where there is none.
    template <typename Only>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<R, CallError> callReturningOne(
        Store& store, execution::TypedLane& lane, std::uintptr_t stack, Args const&... args) const noexcept
    {
        using OnlyResult = detail::TypedValue<Only>;
        lane.begin(stack);
        auto const returned =
            entryAs<typename OnlyResult::Host>()(&_target->record, detail::TypedValue<Args>::toHost(args)...);
        if (!lane.end()) [[unlikely]]
            if (auto failed = store.abandonTypedCall(lane))
                return std::unexpected { *std::move(failed) };
        return R { OnlyResult::fromHost(returned) };
    }

    /// The entry as the C function it is, in a register for the call that follows (execution::inRegister()).
    template <typename Returned>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE auto entryAs() const noexcept
    {
        using Entry =
            Returned (*)(compiler::TypedEntryRecord const*, typename detail::TypedValue<Args>::Host...);
        return execution::inRegister(
            reinterpret_cast<Entry>(reinterpret_cast<std::uintptr_t>(_target->entry)));
    }

    /// Store::call(), the arguments and results through values.
    [[nodiscard]] ISOLINE_COLD std::expected<R, CallError> callChecked(Store& store,
                                                                       Args const&... args) const noexcept
    {
        auto const arguments =
            std::array<Value, sizeof...(Args)> { detail::TypedValue<Args>::toValue(args)... };
        auto results = std::array<Value, ResultCount> {};
        if (auto called = store.call(_function, arguments, results); !called)
            return std::unexpected { std::move(called.error()) };
        if constexpr (std::is_void_v<R>)
            return {};
        else
            return resultOf([&](auto index) {
                return detail::TypedValue<std::tuple_element_t<index, Results>>::fromValue(results[index]);
            });
    }

    /// callChecked(), then the lane readied for the calling thread's next call from @p stack.
    [[nodiscard]] ISOLINE_COLD std::expected<R, CallError> callAndPrepare(Store& store,
                                                                          std::uintptr_t stack,
                                                                          Args const&... args) const noexcept
    {
        auto result = callChecked(store, args...);
        _target->lane->prepare(stack, *_target->code);
        return result;
    }

    Function _function; ///< The function; also the checked path's.
    execution::TypedTarget const*
        _target; ///< How its code is reached; null where only the checked path does.
};

template <typename Signature>
std::expected<TypedCall<Signature>, TypedCallError> Store::typed(Function const& function)
{
    if (!function.isOf(*_id))
        return std::unexpected { TypedCallError { .failure = TypedCallFailure::ForeignHandle } };
    if (!TypedCall<Signature>::matches(function.type()))
        return std::unexpected { TypedCallError { .failure = TypedCallFailure::SignatureMismatch,
                                                  .found = function.type() } };
    return TypedCall<Signature> { function, typedTarget(function) };
}

template <typename Signature>
std::expected<TypedCall<Signature>, TypedCallError> Instance::typed(std::string_view name) const
{
    if (!isAlive())
        return std::unexpected { TypedCallError { .failure = TypedCallFailure::StoreDeleted } };
    auto const exported = function(name);
    if (!exported)
        return std::unexpected { TypedCallError { .failure = TypedCallFailure::NotExported } };
    return _store->typed<Signature>(*exported);
}

} // namespace isoline::api
