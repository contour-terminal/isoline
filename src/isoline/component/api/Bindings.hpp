// SPDX-License-Identifier: Apache-2.0
#pragma once
// The runtime support every generated binding includes (P14a D4, D6, D11): what a host function's body is
// given (HostCall: the store's embedder state, and host objects as the typed Own and Borrow handles), and the
// manifest rows the generator emits per bound function, which a call observer sees.

#include <core/Assert.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostObjects.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/runtime/Abrupt.hpp>

namespace isoline::component::api::typed
{

/// A host function's result, or its failure, which ends the call and locks the store down.
template <typename T>
using HostResult = std::expected<T, isoline::api::HostFailure>;

/// The HostFailure codes (kind Embedder) the bindings fail a call with, one row each.
enum class BindingFailureCode : uint8_t
{
    NoObject = 0xB1,     ///< A handle names no live host object of its type in the store.
    AdoptRefused = 0xB2, ///< The store refused a new host object (ComponentStore::newObject()).
    ReleaseRefused =
        0xB3, ///< The store refused to hand an own's object to the host (ComponentStore::release()).
};

/// The failure of a call for @p code.
[[nodiscard]] inline isoline::api::HostFailure bindingFailure(BindingFailureCode code) noexcept
{
    return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                       .code = static_cast<uint32_t>(code),
                                       .mismatch = std::nullopt };
}

/// Whether the world imports a function (the host implements it) or exports it (the host calls it).
enum class BindingDirection : uint8_t
{
    Import,
    Export,
};

/// Whether a bound function is `async` in its WIT.
enum class BindingAsyncness : uint8_t
{
    Sync,
    Async,
};

/// One function a generated binding binds: a row of its BoundFunctions manifest (P14a D11).
struct BoundFunction
{
    std::string_view path; ///< `namespace:package/interface#[resource.]function`, the P13 map's spelling.
    BindingDirection direction = BindingDirection::Import; ///< Imported or exported.
    BindingAsyncness asyncness = BindingAsyncness::Sync;   ///< Sync or async.
};

/// Sees each call of a bound function, before it runs (`--wasi-call-log`, D11).
class ICallObserver
{
  public:
    virtual ~ICallObserver() = default;

    /// @p function is called now. Any thread a call runs on; it must not throw.
    virtual void reached(BoundFunction const& function) noexcept = 0;

  protected:
    ICallObserver() = default;
    ICallObserver(ICallObserver const&) = default;
    ICallObserver& operator=(ICallObserver const&) = default;
    ICallObserver(ICallObserver&&) = default;
    ICallObserver& operator=(ICallObserver&&) = default;
};

/// What a generated host function's body is given (P14a D4): the call's store, its embedder state, and the
/// host objects its handles stand for. Only for the call's start, on the store's thread, as
/// HostComponentContext is.
class HostCall
{
  public:
    /// @param context The call's context; outlives the HostCall.
    explicit HostCall(HostComponentContext& context) noexcept: _context { &context } {}

    /// The call's context.
    [[nodiscard]] HostComponentContext& context() noexcept { return *_context; }

    /// The store's embedder state as @p State: the state itself, or the first state it wraps that is one
    /// (IEmbedderState::wrapped()). Checked: there is one, as the embedder that defined the bindings made its
    /// stores; anything else is a programmer error.
    template <typename State>
    [[nodiscard]] State& state() noexcept
    {
        auto* found = _context->store().embedderState();
        while (found != nullptr && dynamic_cast<State*>(found) == nullptr)
            found = found->wrapped();
        auto* const state = dynamic_cast<State*>(found);
        Require(state != nullptr);
        return *state;
    }

    /// Hands @p object to the store as a resource of the object-backed @p type: the own the guest gets.
    /// @return The own; or AdoptRefused, the object destroyed.
    template <typename R>
        requires std::is_base_of_v<IHostObject, R>
    [[nodiscard]] HostResult<Own<R>> adopt(HostResourceType const& type, std::unique_ptr<R> object)
    {
        auto own = _context->store().newObject(type, std::move(object));
        if (!own)
            return std::unexpected { bindingFailure(BindingFailureCode::AdoptRefused) };
        return detail::HandleAccess::own<R>(*own);
    }

    /// The object @p handle names, of the object-backed @p type.
    /// @return It; or null when it names no live object of the store (the caller fails the call: NoObject).
    template <typename R, typename Handle>
        requires std::is_base_of_v<IHostObject, R>
    [[nodiscard]] R* object(HostResourceType const& type, Handle const& handle) noexcept
    {
        return dynamic_cast<R*>(_context->store().object(type, handle.hostRep()));
    }

    /// Takes the object of @p own, an own parameter the guest moved to the host: the store holds it no more.
    /// @return The object; or ReleaseRefused, @p own left as it was.
    template <typename R>
        requires std::is_base_of_v<IHostObject, R>
    [[nodiscard]] HostResult<std::unique_ptr<R>> release(HostResourceType const& type, Own<R>& own)
    {
        if (own.isEmpty())
            return std::unexpected { bindingFailure(BindingFailureCode::ReleaseRefused) };
        auto released = _context->store().release(type, own.hostRep());
        if (!released)
            return std::unexpected { bindingFailure(BindingFailureCode::ReleaseRefused) };
        detail::HandleAccess::consume(own);
        Require(dynamic_cast<R*>(released->get()) != nullptr);
        return std::unique_ptr<R> { static_cast<R*>(released->release()) };
    }

  private:
    HostComponentContext* _context;
};

} // namespace isoline::component::api::typed
