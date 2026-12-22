// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/Call.hpp>

#include <format>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/EnumRows.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/TrapRows.hpp>
#include <isoline/c/detail/Values.hpp>
#include <isoline/c/detail/Vector.hpp>
#include <isoline/runtime/HostRoots.hpp>

namespace isoline::c::detail
{

namespace
{
    /// An INVALID_ARGUMENT saying @p message.
    [[nodiscard]] auto invalid(std::string const& message) noexcept -> isoline_error_t*
    {
        return newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
    }

    /// The error of a call that ran to its end and could not hand over a result: RESULT_UNAVAILABLE, whose
    /// cause is @p cause, why the result could not be converted.
    [[nodiscard]] auto resultUnavailable(isoline_error_t* cause) noexcept -> isoline_error_t*
    {
        return withCause(newError(ISOLINE_ERROR_RESULT_UNAVAILABLE,
                                  0,
                                  "the call returned, and a result could not be handed to the caller"),
                         cause);
    }

    /// Deletes the references @p values own.
    template <typename CValue>
    void destroyAll(std::span<CValue> values) noexcept
    {
        for (auto& value: values)
            destroyElement<ElementOwnership::Value>(value);
    }

    /// What a trap of @p error says, and what it carries beyond its message, written to @p state.
    struct TrapDescription
    {
        TrapState& state;

        void operator()(runtime::Trap const& trap) const
        {
            state.trap = trap;
            state.message = runtime::specMessage(trap);
        }
        void operator()(runtime::HostFailure const& failure) const
        {
            auto const text = HostFailureTexts[static_cast<std::size_t>(failure.kind)];
            state.message = failure.kind == runtime::HostFailureKind::Embedder
                                ? std::format("{} (code {})", text, failure.code)
                                : std::string { text };
        }
        void operator()(api::UncaughtException const& exception) const
        {
            state.exception = exception;
            state.message = callFailureRow(api::CallFailure::UncaughtException).text;
        }
        void operator()(runtime::ValueMismatch const& mismatch) const
        {
            state.message = std::format(
                "{} (value {})", MismatchTexts[static_cast<std::size_t>(mismatch.kind)], mismatch.index);
        }
        void operator()(api::ForeignHandle const& /*handle*/) const
        {
            state.message = callFailureRow(api::CallFailure::ForeignHandle).text;
        }
        void operator()(api::StoreDeleted const& /*deleted*/) const
        {
            state.message = callFailureRow(api::CallFailure::StoreDeleted).text;
        }
    };

    /// Roots the GC objects of @p exception's payload in @p context's store, each value then holding its
    /// root's handle, which outlives the call's: what isoline_trap_exception() reads them through later. A
    /// value the store refuses a root (ISOLINE_LIMIT_HOST_ROOTS) keeps the call's handle, and reads back
    /// null.
    void rootPayload(StoreContext& context,
                     api::UncaughtException& exception,
                     std::vector<api::OwnedRoot>& roots)
    {
        for (auto& value: exception.payload)
        {
            auto* const reference = std::get_if<runtime::Ref>(&value);
            if (reference == nullptr || !runtime::isObjectReference(*reference))
                continue;
            auto root = context.store().own(*reference);
            if (!root)
                continue;
            *reference = root->ref();
            roots.push_back(*std::move(root));
        }
    }
} // namespace

auto trapOf(StoreContext& context, api::CallError const& error) -> TrapPtr
{
    // A host function's own trap, parked under the token its failure carries: the same object (D4).
    if (auto const* const failure = std::get_if<runtime::HostFailure>(&error.detail);
        failure != nullptr && failure->kind == runtime::HostFailureKind::Embedder)
        if (auto claimed = context.claimTrap(failure->code); claimed != nullptr)
            return claimed;
    auto const failure = error.failure();
    auto state = TrapState { .message = {},
                             .callFailure = failure,
                             .failure = callFailureRow(failure).cFailure,
                             .refusedGrowth = error.refusedGrowth,
                             .context = context.weak_from_this() };
    std::visit(TrapDescription { .state = state }, error.detail);
    state.message = terminated(state.message);
    if (state.exception)
        rootPayload(context, *state.exception, state.payloadRoots);
    return TrapPtr { new wasm_trap_t { std::make_shared<TrapState const>(std::move(state)) } };
}

auto trapOfRefusal(isoline_error_t* refusal) noexcept -> wasm_trap_t*
{
    auto const owned = ErrorPtr { refusal };
    return boundary(
        [&] {
            auto state = TrapState { .message = terminated(owned->message),
                                     .callFailure = api::CallFailure::ArgumentMismatch,
                                     .failure = ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH };
            return std::make_unique<wasm_trap_t>(std::make_shared<TrapState const>(std::move(state)))
                .release();
        },
        [] { return static_cast<wasm_trap_t*>(nullptr); });
}

auto errorOfTrap(TrapPtr trap) noexcept -> isoline_error_t*
{
    return boundary(
        [&] {
            auto const& state = trap->state();
            auto const message = std::string_view { state.message }.substr(0, state.message.size() - 1);
            auto const detail = static_cast<uint32_t>(state.callFailure) + 1;
            return newError(
                ISOLINE_ERROR_CALL, detail, message, std::shared_ptr<wasm_trap_t const> { std::move(trap) });
        },
        [] { return hostMemoryExhaustedError(); });
}

auto refuseReentry(StoreContext const& context, Reentry entry) noexcept -> isoline_error_t*
{
    if (reentryOutcome(entry) != ReentryOutcome::Refused || !context.isRunning())
        return nullptr;
    return newError(ISOLINE_ERROR_REENTRANT_CALL,
                    0,
                    "the store is running a call: instantiating and defining wait until it returns");
}

auto typeOfValue(api::Value const& value) noexcept -> binary::ValueType
{
    struct Visitor
    {
        auto operator()(api::I32 const&) const noexcept { return binary::I32; }
        auto operator()(api::I64 const&) const noexcept { return binary::I64; }
        auto operator()(api::F32 const&) const noexcept { return binary::F32; }
        auto operator()(api::F64 const&) const noexcept { return binary::F64; }
        auto operator()(api::V128 const&) const noexcept { return binary::V128; }
        auto operator()(runtime::Ref const& reference) const noexcept
        {
            // A reference's heap is the top of the hierarchy that views it; a null's, its bottom. Both are of
            // the hierarchy whose kind the value takes.
            auto const* const row = findRow(HeapRows, &HeapRow::heap, reference.heap.kind);
            auto const top = row == nullptr ? binary::AbstractHeapType::Any : row->top;
            return binary::ValueType { .kind = binary::ValueKind::Ref,
                                       .nullable = binary::Nullable::Yes,
                                       .heap = { .kind = top } };
        }
    };
    return std::visit(Visitor {}, value);
}

template <typename CValue>
auto callFunction(StoreContext& context,
                  wasm_func_t const& function,
                  std::span<CValue const> arguments,
                  std::span<CValue> results) -> CallOutcome
{
    auto const& type = function.handle().type();
    if (arguments.size() != type.params.size())
        return { .refusal = invalid(std::format("the function has {} parameters, and {} arguments were given",
                                                type.params.size(),
                                                arguments.size())),
                 .trap = nullptr };
    if (results.size() != type.results.size())
        return { .refusal = invalid(std::format("the function has {} results, and room for {} was given",
                                                type.results.size(),
                                                results.size())),
                 .trap = nullptr };
    auto values = std::vector<api::Value> {};
    values.reserve(arguments.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
    {
        auto value = toValue(context, arguments[index], type.params[index]);
        if (!value)
            return { .refusal = value.error(), .trap = nullptr };
        values.push_back(*std::move(value));
    }
    auto const entry = StoreContext::EntryScope { context };
    // The handles the call's results come as live in this scope; a C reference roots its own.
    auto const scope = api::RootScope { context.store() };
    auto resultValues = std::vector<api::Value>(results.size());
    auto const called = context.store().call(function.handle(), values, resultValues);
    if (!called)
        return { .refusal = nullptr, .trap = trapOf(context, called.error()) };
    auto converted = std::vector<CValue> {};
    converted.reserve(results.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, results.size()))
    {
        auto value = toCValue<CValue>(context, resultValues[index], type.results[index]);
        if (!value)
        {
            destroyAll(std::span { converted });
            return { .refusal = resultUnavailable(value.error()), .trap = nullptr };
        }
        converted.push_back(*value);
    }
    std::ranges::copy(converted, results.begin());
    return {};
}

template auto callFunction<wasm_val_t>(StoreContext&,
                                       wasm_func_t const&,
                                       std::span<wasm_val_t const>,
                                       std::span<wasm_val_t>) -> CallOutcome;
template auto callFunction<isoline_val_t>(StoreContext&,
                                          wasm_func_t const&,
                                          std::span<isoline_val_t const>,
                                          std::span<isoline_val_t>) -> CallOutcome;

} // namespace isoline::c::detail
