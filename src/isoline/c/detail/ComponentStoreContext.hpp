// SPDX-License-Identifier: Apache-2.0
//
// What component.h's stores, instances and functions are (plan P17b, Task 3): a ComponentStoreContext, owned
// by the isoline_component_store_t and reached by every handle into the store through a weak pointer, as
// P17a's StoreContext is (D3): a handle outliving its store is refused, and every entry holds the context for
// the whole call, so a store deleted inside one of its calls ends when the outermost call returns, never
// while it is busy.
#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/c/async.h>
#include <isoline/c/component.h>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>

namespace isoline::c::detail
{

class WasiHostState;

/// A component store of the C API: its engine, the allocator of its memories and the C++ store.
///
/// Made with std::shared_ptr's own constructor, never std::make_shared, so that a weak handle into a deleted
/// store holds no more than the control block. A host function's callee reaches its weak handle through
/// weak_from_this(): an asynchronous host call's completion is weak to its store.
class ComponentStoreContext: public std::enable_shared_from_this<ComponentStoreContext>
{
  public:
    /// A store of @p engine keeping to @p limits, telling @p waker when its loop has work.
    /// @param waker The embedder's wake callback; none when null.
    /// @return The context; or INVALID_ARGUMENT for limits that would refuse every thread the store makes.
    ///         Throws std::bad_alloc.
    [[nodiscard]] static auto create(std::shared_ptr<EngineState const> engine,
                                     component::ComponentLimits const& limits,
                                     std::shared_ptr<component::api::IStoreWaker> waker)
        -> std::expected<std::shared_ptr<ComponentStoreContext>, isoline_error_t*>;

    /// A store of @p engine served by the WASI host @p host (wasi.h), as create() above.
    /// @param host The host; the store holds it.
    /// @param wasiContext The store's WasiContext, which the store's own state wraps for WASI's host
    /// functions.
    [[nodiscard]] static auto create(std::shared_ptr<EngineState const> engine,
                                     component::ComponentLimits const& limits,
                                     std::shared_ptr<component::api::IStoreWaker> waker,
                                     std::shared_ptr<WasiHostState> host,
                                     std::unique_ptr<component::api::IEmbedderState> wasiContext)
        -> std::expected<std::shared_ptr<ComponentStoreContext>, isoline_error_t*>;

    ComponentStoreContext(ComponentStoreContext const&) = delete;
    ComponentStoreContext(ComponentStoreContext&&) = delete;
    ComponentStoreContext& operator=(ComponentStoreContext const&) = delete;
    ComponentStoreContext& operator=(ComponentStoreContext&&) = delete;
    ~ComponentStoreContext() = default;

    /// The C++ store.
    [[nodiscard]] auto store() noexcept -> component::api::ComponentStore& { return *_store; }

    /// The engine.
    [[nodiscard]] auto engine() const noexcept -> EngineState const& { return *_engine; }

    /// Whether isoline_component_store_delete() ended the store for every later entry.
    [[nodiscard]] auto isDeleted() const noexcept -> bool
    {
        return _isDeleted.load(std::memory_order_acquire);
    }

    /// Ends the store for every later entry.
    void markDeleted() noexcept { _isDeleted.store(true, std::memory_order_release); }

    /// Whether a call into the store from C is in progress: a host function runs inside one.
    [[nodiscard]] auto isRunning() const noexcept -> bool { return _entries != 0; }

    /// The WASI host serving the store; null for a plain store.
    [[nodiscard]] auto wasiHost() const noexcept -> std::shared_ptr<WasiHostState> const&
    {
        return _wasiHost;
    }

    /// Whether the store's WASI host is driven by another thread now, which every entry into the store
    /// refuses (wasi.h: a WASI store is driven on its host's loop thread only). Never for a plain store.
    [[nodiscard]] auto isDrivenElsewhere() const noexcept -> bool;

    /// The context of the store a host function runs in: what its callee finds the C store by.
    /// @return It; null for a store the C API did not make.
    [[nodiscard]] static auto of(component::api::ComponentStore& store) noexcept -> ComponentStoreContext*;

    /// Keeps @p error, a C host function's, until the call it ended takes it (takeHostError()): the host
    /// failure carries the returned token as its code. Throws std::bad_alloc.
    /// @return Its token; never 0.
    [[nodiscard]] auto parkHostError(ErrorPtr error) -> uint32_t;

    /// The error parked under @p token, which is consumed.
    /// @return It; null when none is parked under @p token.
    [[nodiscard]] auto takeHostError(uint32_t token) noexcept -> ErrorPtr;

    /// What argument values built for @p function are stamped with: equal for every handle of one function of
    /// the store, so a builder made through one handle is accepted by another.
    /// @return Its owner, never NoValuesOwner. Throws std::bad_alloc.
    [[nodiscard]] auto ownerOf(component::api::ComponentFunction const& function) -> ValuesOwner;

    /// A call into the store from C, for as long as it lives.
    class EntryScope
    {
      public:
        /// Enters @p context's store.
        explicit EntryScope(ComponentStoreContext& context) noexcept: _context { &context }
        {
            ++context._entries;
        }
        /// Leaves the store; the outermost entry drops the host errors no call took.
        ~EntryScope()
        {
            if (--_context->_entries == 0)
                _context->_parkedErrors.clear();
        }
        EntryScope(EntryScope const&) = delete;
        EntryScope(EntryScope&&) = delete;
        EntryScope& operator=(EntryScope const&) = delete;
        EntryScope& operator=(EntryScope&&) = delete;

      private:
        ComponentStoreContext* _context; ///< The store entered.
    };

  private:
    ComponentStoreContext(std::shared_ptr<EngineState const> engine,
                          std::unique_ptr<api::IMemoryAllocator> allocator) noexcept:
        _engine { std::move(engine) }, _allocator { std::move(allocator) }
    {
    }

    std::shared_ptr<EngineState const> _engine;        ///< The engine; destroyed last.
    std::unique_ptr<api::IMemoryAllocator> _allocator; ///< Allocates the store's memories.
    std::shared_ptr<WasiHostState> _wasiHost {}; ///< The WASI host serving the store; outlives the store.
    std::unique_ptr<component::api::ComponentStore> _store {};    ///< The C++ store; destroyed first.
    std::vector<component::api::ComponentFunction> _functions {}; ///< The functions handed out, by owner - 1.
    std::vector<std::pair<uint32_t, ErrorPtr>> _parkedErrors {};  ///< Host errors no call took yet, by token.
    uint32_t _nextErrorToken = 1;                                 ///< The next parked error's token; never 0.
    uint32_t _entries = 0;                                        ///< The calls into the store in progress.
    /// Whether isoline_component_store_delete() ended it. Atomic: a handle's state (isoline_call_state()) may
    /// be asked on another thread than the one deleting the store.
    std::atomic<bool> _isDeleted { false };
};

/// A store's wake callback (async.h): the embedder's C callback, its context finalized when the last store
/// and options holding it let go, which is after the last wake that can come.
class CallbackStoreWaker final: public component::api::IStoreWaker
{
  public:
    /// @param wake The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackStoreWaker(isoline_store_wake_callback_t wake, void* context, Finalizer finalizer) noexcept:
        _wake { wake }, _context { context }, _finalizer { std::move(finalizer) }
    {
    }

    /// Calls the C callback.
    void wake() noexcept override { _wake(_context); }

  private:
    isoline_store_wake_callback_t _wake; ///< The C callback.
    void* _context;                      ///< What it is called with.
    Finalizer _finalizer;                ///< Finalizes the context last.
};

/// The C end of @p error, a call's in @p context's store: an error, or a trap written to @p outTrap (an error
/// of code CALL holding it when @p outTrap is null). A C host function's error, which @p context parked,
/// gives the trap its message. Throws std::bad_alloc.
[[nodiscard]] auto endOfCall(ComponentStoreContext& context,
                             component::api::ComponentCallError const& error,
                             wasm_trap_t** outTrap) -> isoline_error_t*;

/// The REENTRANT_CALL error of entering a WASI store while another thread drives its host.
[[nodiscard]] auto drivenElsewhereError() noexcept -> isoline_error_t*;

/// The context @p context refers to, when its store is alive and not deleted; null otherwise.
[[nodiscard]] inline auto lockContext(std::weak_ptr<ComponentStoreContext> const& context) noexcept
    -> std::shared_ptr<ComponentStoreContext>
{
    auto locked = context.lock();
    return locked && !locked->isDeleted() ? locked : nullptr;
}

} // namespace isoline::c::detail

/// A linker (component.h).
struct isoline_component_linker_t
{
    isoline::component::api::Linker linker; ///< The definitions.
    /// The WASI host whose interfaces the linker defines (isoline_wasi_host_define()); null for none. Only
    /// that host's stores instantiate with it: their WasiContext is what the definitions serve.
    std::shared_ptr<isoline::c::detail::WasiHostState> wasiHost {};
};

/// A component store's options (component.h): its caps and its wake callback.
struct isoline_component_store_options_t
{
    isoline::component::ComponentLimits limits {};                    ///< The caps.
    std::shared_ptr<isoline::c::detail::CallbackStoreWaker> waker {}; ///< The wake callback; none when null.
};

/// A component store (component.h): the one strong owner of its context.
struct isoline_component_store_t
{
    std::shared_ptr<isoline::c::detail::ComponentStoreContext> context; ///< The store; never null.
};

/// An instance (component.h): weak to its store.
struct isoline_component_instance_t
{
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> context; ///< Its store.
    isoline::component::api::ComponentInstance instance;              ///< The instance.
};

/// A function an instance exports (component.h): weak to its store.
struct isoline_component_func_t
{
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> context; ///< Its store.
    isoline::component::api::ComponentInstance instance;              ///< The instance it is called through.
    isoline::component::api::ComponentFunction function;              ///< The function.
    isoline::c::detail::ValuesOwner owner; ///< What its arguments are stamped with.
};

/// A call started by isoline_component_func_call_async() (async.h): weak to its store.
struct isoline_call_t
{
    std::weak_ptr<isoline::c::detail::ComponentStoreContext> context; ///< Its store.
    isoline::component::api::PendingCall pending;                     ///< The call.
};
