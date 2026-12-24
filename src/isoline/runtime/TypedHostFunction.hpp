// SPDX-License-Identifier: Apache-2.0
#pragma once

// Typed host functions (docs/design/typed-host-functions.md): a C++ callable of a static signature, which
// compiled code calls natively through its thunk, and every other engine through IHostFunction::call().

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/TypedValue.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::execution
{
class ReentryContext;
/// The call of a re-entry callable from compiled code (TypedHostKind::Reentry), defined beside
/// ReentryContext (execution/ReentryLane.hpp), which every translation unit that makes one includes.
template <typename Function>
struct ReentryBracket;
} // namespace isoline::execution

namespace isoline::runtime
{

/// What a typed host function's callable may reach, which decides what its call must do around it.
enum class TypedHostKind : uint8_t
{
    Leaf,    ///< It takes no HostContext: it cannot reach the store, so its call settles nothing.
    Context, ///< It takes a HostContext& first: its call settles the budget and opens a host call's scope.
    /// It takes an execution::ReentryContext& first: it reaches only typed calls back into its store and its
    /// caller's memory, so its call, like a leaf's, settles nothing (docs/design/typed-host-functions.md,
    /// "Milestone 2: nested calls").
    Reentry,
};

/// What a typed host function's dispatch row points at (runtime::FunctionDispatch::context).
struct TypedHostRecord
{
    /// The thunk's address: `TypedHostResult thunk(void const* callable, TypedHostFrame* frame, uint64_t
    /// words...)`, one word per number argument (its bits, zero-extended) and two per V128 (the low 64 bits
    /// first).
    std::uintptr_t thunk = 0;
    void const* callable = nullptr;           ///< What the thunk calls, its first argument.
    TypedHostKind kind = TypedHostKind::Leaf; ///< What its call must do around it.
};

namespace typed
{
    /// Whether @p T stands for a WebAssembly value a typed host function may take or return: a number or a
    /// V128. A reference needs the store to be escaped, so a signature with one is made by makeHostFunction()
    /// alone.
    template <typename T>
    concept HostValue = requires(uint64_t const* words) {
        { TypedValue<T>::Words } -> std::convertible_to<std::size_t>;
        { TypedValue<T>::fromWords(words) } -> std::same_as<T>;
    };

    /// Whether every element of tuple @p List is a HostValue.
    template <typename List>
    inline constexpr bool AllHostValues = false;
    template <typename... Ts>
    inline constexpr bool AllHostValues<std::tuple<Ts...>> = (HostValue<Ts> && ...);

    /// The words that @p Args take, in all.
    template <typename... Args>
    inline constexpr auto WordsOf = (std::size_t { 0 } + ... + TypedValue<Args>::Words);

    /// Where each of @p Args starts among the words.
    template <typename... Args>
    [[nodiscard]] consteval std::array<std::size_t, sizeof...(Args)> wordOffsetsOf() noexcept
    {
        // A loop, not a fold over the pack: GCC 14 calls the fold's running total set but unused for an
        // empty pack (-Wunused-but-set-variable).
        constexpr auto Words = std::array<std::size_t, sizeof...(Args)> { TypedValue<Args>::Words... };
        auto offsets = std::array<std::size_t, sizeof...(Args)> {};
        auto next = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, Words.size()))
        {
            offsets[index] = next;
            next += Words[index];
        }
        return offsets;
    }

    /// The result type @p Returned stands for: itself, or what a std::expected of an Abrupt holds.
    template <typename Returned>
    struct ResultOf
    {
        using Type = Returned;
        static constexpr bool Fallible = false;
    };
    template <typename R>
    struct ResultOf<std::expected<R, Abrupt>>
    {
        using Type = R;
        static constexpr bool Fallible = true;
    };

    /// The results of @p R as a tuple (TypedResults).
    template <typename R>
    using ResultsOf = TypedResults<R>::List;

    /// A word of the thunk's, by index: what expands `uint64_t` once per word.
    template <std::size_t>
    using Word = uint64_t;

    /// What the callable @p F returns when called as @p Kind says it takes its arguments @p Args: after a
    /// HostContext& for a context callable, alone for a leaf. A specialization each, so that only the form
    /// the kind names is ever formed.
    template <TypedHostKind Kind, typename F, typename... Args>
    struct ReturnedBy
    {
        using Type = std::invoke_result_t<F const&, Args...>; ///< What a leaf returns.
    };
    template <typename F, typename... Args>
    struct ReturnedBy<TypedHostKind::Context, F, Args...>
    {
        using Type =
            std::invoke_result_t<F const&, HostContext&, Args...>; ///< What a context callable returns.
    };
    template <typename F, typename... Args>
    struct ReturnedBy<TypedHostKind::Reentry, F, Args...>
    {
        /// What a re-entry callable returns.
        using Type = std::invoke_result_t<F const&, execution::ReentryContext&, Args...>;
    };

    /// The kind of a callable @p F of the arguments @p Args: a leaf where it takes them alone, even where it
    /// would take a context too (a variadic one), the leaf's call being the cheapest; else a context callable
    /// where it takes a HostContext& first, which keeps a generic lambda what it was before re-entry
    /// callables; else a re-entry callable.
    template <typename F, typename... Args>
    [[nodiscard]] consteval TypedHostKind kindOf() noexcept
    {
        if constexpr (std::is_invocable_v<F const&, Args...>)
            return TypedHostKind::Leaf;
        else if constexpr (std::is_invocable_v<F const&, HostContext&, Args...>)
            return TypedHostKind::Context;
        else
            return TypedHostKind::Reentry;
    }
} // namespace typed

/// Whether the C++ signature @p Signature is one a typed host function may have: `R(Args...)`, every argument
/// a number or a V128, R void, one of those, or a std::tuple of them.
template <typename Signature>
inline constexpr bool IsTypedHostSignature = false;
template <typename R, typename... Args>
inline constexpr bool IsTypedHostSignature<R(Args...)> =
    (typed::HostValue<Args> && ...) && typed::AllHostValues<typed::ResultsOf<R>>;

/// A typed host function of the C++ signature @p Signature, `R(Args...)`, calling @p F: a leaf when F takes
/// `(Args...)`, a context callable when it takes `(HostContext&, Args...)`, a re-entry callable when it takes
/// `(execution::ReentryContext&, Args...)`; F returns R, or a `std::expected<R, Abrupt>` to end the call
/// abruptly. F must be `noexcept`.
template <typename Signature, typename F>
class TypedHostFunction;

template <typename R, typename... Args, typename F>
class TypedHostFunction<R(Args...), F> final: public IHostFunction
{
  public:
    static_assert(
        IsTypedHostSignature<R(Args...)>,
        "a typed host function takes and returns numbers and V128s; one with a reference is made by "
        "makeHostFunction()");

    /// What F takes first, if anything (typed::kindOf()).
    static constexpr auto Kind = typed::kindOf<F, Args...>();
    static_assert(
        std::disjunction_v<std::is_invocable<F const&, Args...>,
                           std::is_invocable<F const&, HostContext&, Args...>,
                           std::is_invocable<F const&, execution::ReentryContext&, Args...>>,
        "the callable takes the signature's arguments, a HostContext& or a ReentryContext& first or "
        "not");

    /// @param function The callable.
    explicit TypedHostFunction(F function): _function { std::move(function) } {}

    [[nodiscard]] std::expected<void, Abrupt> call(HostContext& context,
                                                   std::span<Value const> args,
                                                   std::span<Value> results) noexcept override
    {
        auto const arguments = [&]<std::size_t... I>(std::index_sequence<I...>) {
            return std::tuple<Args...> { typed::TypedValue<Args>::fromValue(args[I])... };
        }(std::index_sequence_for<Args...> {});
        return outcomeThrough(context, arguments).transform([&](Stored const& value) {
            visitResults(value, [&](std::size_t index, auto const& element) {
                results[index] = typed::TypedValue<std::remove_cvref_t<decltype(element)>>::toValue(element);
            });
        });
    }

    [[nodiscard]] TypedHostRecord const* typedRecord(binary::FuncType const& type) const noexcept override
    {
        return type == ownType() ? &_record : nullptr;
    }

  private:
    /// What F returns, given what Kind says it takes.
    using Returned = typed::ReturnedBy<Kind, F, Args...>::Type;
    static constexpr bool Fallible = typed::ResultOf<Returned>::Fallible;
    static_assert(Fallible ? std::is_same_v<Returned, std::expected<R, Abrupt>>
                           : (std::is_void_v<R> || std::is_convertible_v<Returned, R>),
                  "the callable returns the signature's result, or a std::expected<Result, Abrupt>");

    using ResultList = typed::TypedResults<R>::List;
    /// A call's results as one value: R, or an empty tuple for none.
    using Stored = std::conditional_t<std::is_void_v<R>, std::tuple<>, R>;

    /// Whether the one result comes back in TypedHostResult::value; else every result goes to the frame's
    /// cells.
    static constexpr bool InValue = std::tuple_size_v<ResultList> == 1 && !std::is_same_v<R, V128>;

    /// The function's WebAssembly type.
    [[nodiscard]] static binary::FuncType ownType()
    {
        auto type = binary::FuncType {};
        (type.params.push_back(binary::ValueType { .kind = kindOf<Args>() }), ...);
        [&]<typename... Rs>(std::tuple<Rs...>*) {
            (type.results.push_back(binary::ValueType { .kind = kindOf<Rs>() }), ...);
        }(static_cast<ResultList*>(nullptr));
        return type;
    }

    /// The value kind @p T stands for.
    template <typename T>
    [[nodiscard]] static constexpr binary::ValueKind kindOf() noexcept
    {
        if constexpr (std::is_same_v<T, V128>)
            return binary::ValueKind::V128;
        else if constexpr (std::is_same_v<T, float>)
            return binary::ValueKind::F32;
        else if constexpr (std::is_same_v<T, double>)
            return binary::ValueKind::F64;
        else if constexpr (sizeof(T) == sizeof(uint32_t))
            return binary::ValueKind::I32;
        else
            return binary::ValueKind::I64;
    }

    /// The generic call's outcome (call()): the callable called with @p context first for a context
    /// callable, and with a ReentryContext of it, whose calls back take the checked path, for a re-entry
    /// callable. A leaf or a re-entry callable runs with the store closed to calls (CallsInScope): its call
    /// settles nothing where the compiled engine calls it, so a call it makes into the store other than
    /// through its context is refused on every path, as the compiled engine refuses it (owner ruling 1 of
    /// #416 milestone 2).
    [[nodiscard]] std::expected<Stored, Abrupt> outcomeThrough(
        HostContext& context, std::tuple<Args...> const& arguments) const noexcept
    {
        if constexpr (Kind == TypedHostKind::Context)
            return outcomeOf(&context, arguments);
        else
        {
            auto const closed = CallsInScope { context, CallsIn::Closed };
            if constexpr (Kind == TypedHostKind::Reentry)
                return outcomeThroughChecked(context, arguments);
            else
                return outcomeOf(&context, arguments);
        }
    }

    /// outcomeThrough() of a re-entry callable, a dependent call: ReentryContext is complete only where the
    /// call is made.
    template <typename Context = execution::ReentryContext>
    [[nodiscard]] std::expected<Stored, Abrupt> outcomeThroughChecked(
        HostContext& context, std::tuple<Args...> const& arguments) const noexcept
    {
        auto reentry = Context { context };
        return outcomeOf(&reentry, arguments);
    }

    /// Calls the callable with @p arguments, @p context first for a context or re-entry callable: its
    /// results, or how it ended abruptly.
    /// @param context What a context callable takes (HostContext), or a re-entry callable
    ///                (execution::ReentryContext); null for a leaf.
    template <typename Context>
    [[nodiscard]] std::expected<Stored, Abrupt> outcomeOf(Context* context,
                                                          std::tuple<Args...> const& arguments) const noexcept
    {
        auto const invoke = [&]() -> Returned {
            return std::apply(
                [&](Args const&... values) -> Returned {
                    if constexpr (Kind == TypedHostKind::Leaf)
                        return std::invoke(_function, values...);
                    else
                        return std::invoke(_function, *context, values...);
                },
                arguments);
        };
        if constexpr (Fallible)
        {
            auto returned = invoke();
            if (!returned)
                return std::unexpected { std::move(returned.error()) };
            if constexpr (std::is_void_v<R>)
                return Stored {};
            else
                return std::move(*returned);
        }
        else if constexpr (std::is_void_v<R>)
        {
            invoke();
            return Stored {};
        }
        else
            return Stored(invoke());
    }

    /// Visits each result of @p value with its index.
    template <typename Visit>
    static void visitResults(Stored const& value, Visit const& visit)
    {
        if constexpr (std::is_same_v<Stored, ResultList>)
            [&]<std::size_t... I>(std::index_sequence<I...>) {
                (visit(I, std::get<I>(value)), ...);
            }(std::make_index_sequence<std::tuple_size_v<ResultList>> {});
        else
            visit(0, value);
    }

    /// The frame's static cost: hostFrameCost() of its type.
    static constexpr auto Cost = uint64_t { sizeof...(Args) + std::tuple_size_v<ResultList> + 1 };

    /// Whether the one result is a V128, which comes back whole in the result's two words, the status apart
    /// in the frame (TypedHostFrame::vectorStatus).
    static constexpr bool VectorResult = std::is_same_v<R, V128>;

    /// @p value's results under @p status: one in the result's value, a V128 in both its words (the status in
    /// the frame), or each in the frame's cells.
    [[nodiscard]] static TypedHostResult encoded(Stored const& value,
                                                 TypedHostFrame& frame,
                                                 uint64_t status) noexcept
    {
        if constexpr (VectorResult)
        {
            if (status != TypedHostSucceeded)
                frame.vectorStatus = status;
            return TypedHostResult { .status = value.lanes[0], .value = value.lanes[1] };
        }
        else if constexpr (InValue)
            return TypedHostResult { .status = status, .value = typed::TypedValue<R>::toWord(value) };
        else
        {
            visitResults(value, [&](std::size_t index, auto const& element) {
                frame.results[index] =
                    typed::TypedValue<std::remove_cvref_t<decltype(element)>>::toCell(element);
            });
            return TypedHostResult { .status = status, .value = 0 };
        }
    }

    /// A call that did not return its results, under @p status: in the result, or in the frame for a V128
    /// result.
    [[nodiscard]] static TypedHostResult failed(TypedHostFrame& frame, uint64_t status) noexcept
    {
        if constexpr (VectorResult)
        {
            frame.vectorStatus = status;
            return TypedHostResult {};
        }
        else
            return TypedHostResult { .status = status, .value = 0 };
    }

    /// What a context callable's call keeps across the executor's frame (TypedHostFrame::runContext).
    struct ContextCall
    {
        TypedHostFunction const* self = nullptr;        ///< The function.
        std::tuple<Args...> const* arguments = nullptr; ///< Its arguments.
        std::optional<Stored> results {};               ///< Its results, once it returned.
    };

    /// Calls a context callable with the HostContext the executor's frame gives it (runtime::TypedHostBody).
    static std::expected<void, Abrupt> contextBody(HostContext& context, void* data) noexcept
    {
        auto& call = *static_cast<ContextCall*>(data);
        auto outcome = call.self->outcomeOf(&context, *call.arguments);
        if (!outcome)
            return std::unexpected { std::move(outcome.error()) };
        call.results.emplace(std::move(*outcome));
        return {};
    }

    /// The thunk of @p Indices words: decodes the arguments, calls, and returns or stores the results. A leaf
    /// it calls itself, its abrupt end left in the frame; a context callable through the executor's frame.
    /// Decodes nothing more: calls with @p arguments, and returns or stores the results. A leaf it calls
    /// itself, its abrupt end left in the frame; a context callable through the executor's frame.
    static TypedHostResult run(void const* callable,
                               TypedHostFrame* frame,
                               std::tuple<Args...> const& arguments) noexcept
    {
        auto const& self = *static_cast<TypedHostFunction const*>(callable);
        if constexpr (Kind == TypedHostKind::Leaf)
        {
            auto const outcome = self.outcomeOf(static_cast<HostContext*>(nullptr), arguments);
            if (!outcome)
            {
                *frame->abrupt = outcome.error();
                return failed(*frame, TypedHostAbrupt);
            }
            return encoded(*outcome, *frame, TypedHostSucceeded);
        }
        else if constexpr (Kind == TypedHostKind::Reentry)
            return execution::ReentryBracket<TypedHostFunction>::run(
                frame,
                Cost,
                [&](execution::ReentryContext& context) { return self.outcomeOf(&context, arguments); },
                [frame](Stored const& value, uint64_t status) { return encoded(value, *frame, status); },
                [frame](uint64_t status) { return failed(*frame, status); });
        else
        {
            auto context = ContextCall { .self = &self, .arguments = &arguments, .results = std::nullopt };
            auto const ran = frame->runContext(frame, Cost, &contextBody, &context);
            if (ran.status != TypedHostContextReturned)
                return failed(*frame, ran.status);
            return encoded(*context.results, *frame, TypedHostContextReturned);
        }
    }

    /// The thunk of @p Indices words: each number argument one word, each V128 two.
    template <typename Indices>
    struct Thunk;
    template <std::size_t... W>
    struct Thunk<std::index_sequence<W...>>
    {
        static TypedHostResult call(void const* callable,
                                    TypedHostFrame* frame,
                                    typed::Word<W>... words) noexcept
        {
            auto const all = std::array<uint64_t, sizeof...(W) + 1> { words..., 0 };
            constexpr auto Offsets = typed::wordOffsetsOf<Args...>();
            auto const arguments = [&]<std::size_t... I>(std::index_sequence<I...>) {
                return std::tuple<Args...> { typed::TypedValue<Args>::fromWords(all.data() + Offsets[I])... };
            }(std::index_sequence_for<Args...> {});
            return run(callable, frame, arguments);
        }
    };

#if ISOLINE_TYPED_HOST_NATIVE_VECTORS
    /// The thunk with each V128 a native vector, in a vector register of the host's convention, and a V128
    /// result returned as one (its status in the frame): no move between the register files on the way.
    struct NativeThunk
    {
        static typed::NativeResultOf<VectorResult, TypedHostResult>::Type call(
            void const* callable, TypedHostFrame* frame, typed::NativeParameter<Args>... parameters) noexcept
        {
            auto const result =
                run(callable, frame, std::tuple<Args...> { typed::fromNative<Args>(parameters)... });
            if constexpr (VectorResult)
                return typed::nativeVectorOf(result.status, result.value);
            else
                return result;
        }
    };

    /// The thunk the record holds: the native one.
    static constexpr auto ThunkEntry = &NativeThunk::call;
#else
    /// The thunk the record holds: the one of words.
    static constexpr auto ThunkEntry = &Thunk<std::make_index_sequence<typed::WordsOf<Args...>>>::call;
#endif

    F _function;
    TypedHostRecord _record { .thunk = std::bit_cast<std::uintptr_t>(ThunkEntry),
                              .callable = this,
                              .kind = Kind };
};

/// A typed host function of the C++ signature @p Signature calling @p function (TypedHostFunction).
/// @param function The callable: `(Args...)` or `(HostContext&, Args...)`, returning R or
///        `std::expected<R, Abrupt>`, `noexcept`.
/// @return The function, which imports as a host function of its signature's type.
template <typename Signature, typename F>
[[nodiscard]] std::shared_ptr<IHostFunction> makeTypedHostFunction(F function)
{
    return std::make_shared<TypedHostFunction<Signature, F>>(std::move(function));
}

} // namespace isoline::runtime
