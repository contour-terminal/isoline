// SPDX-License-Identifier: Apache-2.0
//
// What a C store is (plan P17a, D3): a StoreContext, owned by the wasm_store_t and reached by every handle
// into the store through a weak pointer, so that a handle outliving its store is refused, never followed.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <isoline/api/Extern.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/EngineRows.hpp>
#include <isoline/c/detail/EnumRows.hpp>
#include <isoline/c/detail/Object.hpp>
#include <isoline/c/isoline.h>

struct wasm_ref_t;
struct wasm_trap_t;

namespace isoline::c::detail
{

/// What host info is attached to: a kind of runtime object of the store, and its address there. Every handle
/// to one object, a copy included, has the same key, so copies share host info.
struct HostInfoKey
{
    /// The kinds of object host info is attached to: the extern kinds, then the C layer's own objects.
    enum class Kind : uint8_t
    {
        Func,
        Table,
        Memory,
        Global,
        Tag,
        Instance,
        Foreign,
    };
    static_assert(static_cast<std::size_t>(Kind::Tag) == std::to_underlying(binary::ExternKind::Tag)
                      && static_cast<std::size_t>(Kind::Func) == std::to_underlying(binary::ExternKind::Func),
                  "the extern kinds come first, in ExternKind's order, which is api::Extern's");

    Kind kind = Kind::Func; ///< The kind of object.
    uint64_t address = 0;   ///< Its address, unique within its kind and store.

    /// Equal when they key the same object.
    bool operator==(HostInfoKey const&) const = default;
};

/// The hash of a HostInfoKey: its address, mixed with its kind.
struct HostInfoKeyHash
{
    [[nodiscard]] auto operator()(HostInfoKey const& key) const noexcept -> std::size_t
    {
        return std::hash<uint64_t> {}(key.address ^ (uint64_t { std::to_underlying(key.kind) } << 56U));
    }
};

/// The host info of one object: the embedder's pointer, and its finalizer, which runs once, when the info is
/// replaced or the store ends.
struct HostInfo
{
    HostInfoKey key;                          ///< What it is attached to.
    void* info = nullptr;                     ///< The embedder's pointer.
    Finalizer finalizer { nullptr, nullptr }; ///< Runs once, with @c info.
};

/// One way a store's nestings meet the creating thread's stack (store.h's isoline_stack_fit_t).
struct StackFitRow
{
    isoline_stack_fit_t cFit; ///< The C constant; equal to the row's index.
    api::StackFit fit;        ///< How api::Store::create() takes it.
};

/// The fits, one row per C constant, in constant order.
inline constexpr auto StackFitRows = std::to_array<StackFitRow>({
    { ISOLINE_STACK_FIT_THREAD, api::StackFit::FitToThisThread },
    { ISOLINE_STACK_FIT_AS_GIVEN, api::StackFit::AsGiven },
});
static_assert(rowsAtTheirIndex(StackFitRows, &StackFitRow::cFit));

/// A C store: its engine, the allocator of its memories, the C++ store, and what the C layer keeps per store.
///
/// It is made with std::shared_ptr's own constructor, never std::make_shared, so that a weak handle into a
/// deleted store holds no more than the control block, not the context's storage (D3).
///
/// Destroyed, it runs its finalizers first, in the order their host info was set, and ends the C++ store
/// after them, so a finalizer that calls into the store finds it gone (STORE_DELETED), never half-destroyed.
class StoreContext: public std::enable_shared_from_this<StoreContext>
{
  public:
    /// A store of @p engine keeping to @p limits.
    /// @param engine The engine, which the store keeps alive.
    /// @param limits The limits: the engine's, with the store's own overrides.
    /// @param stackFit How its nestings meet the creating thread's stack.
    /// @return The context; or the error api::Store::create() refused it with, owned by the caller. Throws
    ///         std::bad_alloc when the host has no memory for it.
    [[nodiscard]] static auto create(std::shared_ptr<EngineState const> const& engine,
                                     LimitValues const& limits,
                                     api::StackFit stackFit)
        -> std::expected<std::shared_ptr<StoreContext>, isoline_error_t*>;

    StoreContext(StoreContext const&) = delete;
    StoreContext(StoreContext&&) = delete;
    StoreContext& operator=(StoreContext const&) = delete;
    StoreContext& operator=(StoreContext&&) = delete;
    ~StoreContext();

    /// The C++ store.
    [[nodiscard]] auto store() noexcept -> api::Store& { return *_store; }
    /// The C++ store.
    [[nodiscard]] auto store() const noexcept -> api::Store const& { return *_store; }
    /// The engine.
    [[nodiscard]] auto engine() const noexcept -> EngineState const& { return *_engine; }

    /// The engine, shared: what a module loaded with it keeps alive.
    [[nodiscard]] auto sharedEngine() const noexcept -> std::shared_ptr<EngineState const> const&
    {
        return _engine;
    }
    /// The limits it keeps to, the C layer's included.
    [[nodiscard]] auto limits() const noexcept -> LimitValues const& { return _limits; }

    /// The host info set for @p key; null when none is.
    [[nodiscard]] auto hostInfo(HostInfoKey key) const noexcept -> void*;

    /// Sets the host info of @p key to @p info, finalized by @p finalizer; the host info it replaces is
    /// finalized now. Throws std::bad_alloc when the host has no memory to record it, @p finalizer then
    /// having run.
    void setHostInfo(HostInfoKey key, void* info, Finalizer finalizer);

    /// Whether wasm_store_delete() ended the store: every later entry is refused, though the context lives on
    /// while a call in progress holds it.
    [[nodiscard]] auto isDeleted() const noexcept -> bool { return _isDeleted; }

    /// Ends the store for every later entry (wasm_store_delete()).
    void markDeleted() noexcept { _isDeleted = true; }

    /// A serial for the next instance, unique within the store: what its host info is keyed by.
    [[nodiscard]] auto nextInstanceSerial() noexcept -> uint64_t { return _nextInstanceSerial++; }

    /// Takes the next slot of the store's foreign table: a foreign object's address, which lives as long as
    /// the store. Checked against the limit before anything is allocated.
    /// @return The slot; nullopt once limits().maxForeignObjects slots are taken.
    [[nodiscard]] auto newForeignSlot() noexcept -> std::optional<uint32_t>
    {
        if (_foreignCount >= _limits.maxForeignObjects || _foreignCount == UINT32_MAX)
            return std::nullopt;
        return _foreignCount++;
    }

    /// The foreign objects made so far: every slot below it is one.
    [[nodiscard]] auto foreignCount() const noexcept -> uint32_t { return _foreignCount; }

    /// A call into the store from C, for as long as it lives: what tells a host function's re-entry from a
    /// call of the embedder's own (isRunning()), and what ends the outermost one. Its caller holds the
    /// context for the whole call, so a store deleted meanwhile lives on until the outermost call returns
    /// (D3, D7).
    class EntryScope
    {
      public:
        /// Enters @p context's store.
        explicit EntryScope(StoreContext& context) noexcept: _context { &context } { ++context._entries; }

        /// Leaves it: the outermost call's end discards the traps no call claimed and the results the guest
        /// resolved.
        ~EntryScope();

        EntryScope(EntryScope const&) = delete;
        EntryScope(EntryScope&&) = delete;
        EntryScope& operator=(EntryScope const&) = delete;
        EntryScope& operator=(EntryScope&&) = delete;

      private:
        StoreContext* _context; ///< The store entered.
    };

    /// Whether a call into the store is in progress: a host function runs inside one.
    [[nodiscard]] auto isRunning() const noexcept -> bool { return _entries != 0; }

    /// Parks a host function's trap until the call it ends claims it (D4).
    /// @param trap The trap, which the store owns until claimTrap() hands it back.
    /// @return Its token: what the host function's failure carries, never 0, unique among the store's tokens.
    ///         Throws std::bad_alloc when the host has no memory to park it, @p trap then deleted.
    [[nodiscard]] auto parkTrap(TrapPtr trap) -> uint32_t;

    /// The trap parked under @p token, which is consumed: a token claims its trap once.
    /// @return The trap, owned by the caller; null when no trap is parked under @p token.
    [[nodiscard]] auto claimTrap(uint32_t token) noexcept -> TrapPtr;

    /// The traps parked and not yet claimed.
    [[nodiscard]] auto parkedTrapCount() const noexcept -> std::size_t { return _parkedTraps.size(); }

    /// Keeps @p reference, a host function's result, until the guest has resolved it: the next host
    /// function's call, or the outermost call's end, releases it (a GC object's root is what keeps its handle
    /// valid). Throws std::bad_alloc when the host has no memory to keep it, @p reference then deleted.
    void holdUntilResolved(std::unique_ptr<wasm_ref_t> reference);

    /// Releases the results held for the guest to resolve, which it has.
    void releaseResolved() noexcept;

  private:
    /// A trap parked under its token.
    struct ParkedTrap
    {
        uint32_t token; ///< Its token.
        TrapPtr trap;   ///< The trap.
    };

    StoreContext(std::shared_ptr<EngineState const> engine,
                 std::unique_ptr<api::IMemoryAllocator> allocator,
                 LimitValues const& limits) noexcept;

    std::shared_ptr<EngineState const> _engine;        ///< The engine; destroyed last.
    std::unique_ptr<api::IMemoryAllocator> _allocator; ///< Allocates the store's memories.
    std::unique_ptr<api::Store> _store;                ///< The C++ store; ended after the finalizers.
    LimitValues _limits;                               ///< The limits it keeps to.
    std::vector<HostInfo> _hostInfo;                   ///< Host info, in the order it was set.
    /// Where each key's host info lies in _hostInfo: a lookup in constant time, so that a store of many
    /// objects with host info (the upstream finalize example's 200002 instances) is not quadratic.
    std::unordered_map<HostInfoKey, std::size_t, HostInfoKeyHash> _hostInfoIndex;
    uint64_t _nextInstanceSerial = 0;                    ///< The serial of the next instance.
    uint32_t _foreignCount = 0;                          ///< The foreign objects made so far.
    uint32_t _entries = 0;                               ///< The calls into the store in progress.
    uint32_t _nextTrapToken = 1;                         ///< The token of the next parked trap; never 0.
    std::vector<ParkedTrap> _parkedTraps;                ///< The traps parked, unclaimed.
    std::vector<std::unique_ptr<wasm_ref_t>> _resolving; ///< Host functions' results the guest resolves.
    bool _isDeleted = false;                             ///< Whether wasm_store_delete() ended it.
};

/// The context @p context refers to, when its store is alive and not deleted; null otherwise. What every
/// entry into a store holds for the whole call, so that the store outlives the call (D3).
[[nodiscard]] inline auto lockContext(std::weak_ptr<StoreContext> const& context) noexcept
    -> std::shared_ptr<StoreContext>
{
    auto const locked = context.lock();
    return locked && !locked->isDeleted() ? locked : nullptr;
}

/// The key of the host info of @p value, an extern of a store.
[[nodiscard]] auto hostInfoKeyOf(api::Extern const& value) noexcept -> HostInfoKey;

} // namespace isoline::c::detail

/// wasm.h's store: the one strong owner of its context.
struct wasm_store_t
{
    std::shared_ptr<isoline::c::detail::StoreContext> context; ///< The store; never null.
};

/// A store's options (store.h): the limits it overrides, each key at most once, and how its nestings meet
/// the creating thread's stack.
struct isoline_store_options_t
{
    /// The overrides, one per limit key, in key order; none where the engine's limit holds.
    std::array<std::optional<uint64_t>, isoline::c::detail::CLimitRows.size()> limits {};
    /// How the store's nestings meet the creating thread's stack: fitted to it unless set.
    isoline::api::StackFit stackFit = isoline::api::StackFit::FitToThisThread;
};

/// A handle to a store's interrupter (store.h): a share of it, and the raw pointer an interrupt goes through,
/// which a signal handler may follow.
struct isoline_interrupt_handle_t
{
    std::shared_ptr<isoline::api::Interrupter> owner; ///< Keeps the interrupter alive.
    isoline::api::Interrupter* interrupter = nullptr; ///< The interrupter; never null.
};
