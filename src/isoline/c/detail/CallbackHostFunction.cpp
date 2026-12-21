// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/CallbackHostFunction.hpp>

#include <ranges>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Convert.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/detail/Values.hpp>
#include <isoline/c/detail/Vector.hpp>

namespace isoline::c::detail
{

namespace
{
    /// A host failure of @p kind, of code @p code.
    [[nodiscard]] auto failure(runtime::HostFailureKind kind, uint32_t code = 0) noexcept
        -> std::expected<void, api::Abrupt>
    {
        return std::unexpected { api::Abrupt {
            runtime::HostFailure { .kind = kind, .code = code, .mismatch = std::nullopt } } };
    }

    /// Ends the host function with @p trap, parked in @p context's store so that its caller receives it.
    [[nodiscard]] auto endWith(StoreContext& context, std::unique_ptr<wasm_trap_t> trap)
        -> std::expected<void, api::Abrupt>
    {
        return failure(runtime::HostFailureKind::Embedder, context.parkTrap(std::move(trap)));
    }

    /// Ends the host function with a trap that says why @p error refused a value, which it deletes.
    [[nodiscard]] auto endWith(StoreContext& context, isoline_error_t* error)
        -> std::expected<void, api::Abrupt>
    {
        auto const owned = ErrorPtr { error };
        return endWith(context, std::make_unique<wasm_trap_t>(owned->message));
    }

    /// The C values the callback is handed, each the library's: deleted when the call ends.
    template <typename CValue>
    class OwnedValues
    {
      public:
        explicit OwnedValues(std::size_t count): _values(count) {}
        OwnedValues(OwnedValues const&) = delete;
        OwnedValues(OwnedValues&&) = delete;
        OwnedValues& operator=(OwnedValues const&) = delete;
        OwnedValues& operator=(OwnedValues&&) = delete;
        ~OwnedValues()
        {
            for (auto& value: _values)
                destroyElement<ElementOwnership::Value>(value);
        }

        [[nodiscard]] auto values() noexcept -> std::span<CValue> { return _values; }

      private:
        std::vector<CValue> _values;
    };
    /// Runs wasm.h's callback of @p body over @p args and @p results.
    [[nodiscard]] auto runCallback(CallbackHostFunction::Body const& body,
                                   api::HostContext& /*host*/,
                                   StoreContext& /*context*/,
                                   std::span<wasm_val_t> args,
                                   std::span<wasm_val_t> results) -> wasm_trap_t*
    {
        auto const argVector = wasm_val_vec_t { .size = args.size(), .data = args.data() };
        auto resultVector = wasm_val_vec_t { .size = results.size(), .data = results.data() };
        if (auto const* const withEnv = std::get_if<CallbackHostFunction::WasmEnvCallback>(&body))
            return withEnv->function(withEnv->env, &argVector, &resultVector);
        if (auto const* const plain = std::get_if<CallbackHostFunction::WasmCallback>(&body))
            return plain->function(&argVector, &resultVector);
        return nullptr; // call() picks wasm_val_t for wasm.h's shapes alone.
    }

    /// Runs func.h's callback of @p body over @p args and @p results, its caller @p host's.
    [[nodiscard]] auto runCallback(CallbackHostFunction::Body const& body,
                                   api::HostContext& host,
                                   StoreContext& context,
                                   std::span<isoline_val_t> args,
                                   std::span<isoline_val_t> results) -> wasm_trap_t*
    {
        auto const* const callback = std::get_if<CallbackHostFunction::IsolineCallback>(&body);
        if (callback == nullptr)
            return nullptr; // call() picks isoline_val_t for func.h's shape alone.
        auto caller = isoline_caller_t { .host = &host, .context = &context };
        return callback->function(
            callback->context, &caller, args.data(), args.size(), results.data(), results.size());
    }
} // namespace

auto CallbackHostFunction::call(api::HostContext& host,
                                std::span<api::Value const> args,
                                std::span<api::Value> results) noexcept -> std::expected<void, api::Abrupt>
{
    return boundary(
        [&]() -> std::expected<void, api::Abrupt> {
            // A host function runs inside a call into its store, which holds the store for the whole call.
            auto const context = _store.lock();
            if (context == nullptr)
                return failure(runtime::HostFailureKind::Embedder);
            if (std::holds_alternative<IsolineCallback>(_body))
                return callWith<isoline_val_t>(*context, host, args, results);
            return callWith<wasm_val_t>(*context, host, args, results);
        },
        [] { return failure(runtime::HostFailureKind::Embedder); });
}

template <typename CValue>
auto CallbackHostFunction::callWith(StoreContext& context,
                                    api::HostContext& host,
                                    std::span<api::Value const> args,
                                    std::span<api::Value> results) const -> std::expected<void, api::Abrupt>
{
    // The guest resolved the results of the host function before this one: their roots may go.
    context.releaseResolved();
    auto cArgs = OwnedValues<CValue>(args.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, args.size()))
    {
        auto value = toCValue<CValue>(context, args[index], _type.params[index]);
        if (!value)
            return endWith(context, value.error());
        cArgs.values()[index] = *value;
    }
    // Each result of its kind and zero, a null of its hierarchy for a reference, until the callback writes
    // it.
    auto cResults = OwnedValues<CValue>(results.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, results.size()))
        cResults.values()[index].kind = toCKind(_type.results[index]);
    auto* const trap = runCallback(_body, host, context, cArgs.values(), cResults.values());
    if (trap != nullptr)
        return endWith(context, std::unique_ptr<wasm_trap_t> { trap });
    for (auto const index: std::views::iota(std::size_t { 0 }, results.size()))
    {
        auto value = toValue(context, cResults.values()[index], _type.results[index]);
        if (!value)
        {
            isoline_error_delete(value.error());
            return failure(runtime::HostFailureKind::ResultMismatch);
        }
        results[index] = *value;
    }
    // A reference result's handle stays valid until the guest has resolved it: the references are kept so
    // long.
    for (auto& result: cResults.values())
        if (holdsReference(result.kind) && result.of.ref != nullptr)
            context.holdUntilResolved(std::unique_ptr<wasm_ref_t> { std::exchange(result.of.ref, nullptr) });
    return {};
}

} // namespace isoline::c::detail
