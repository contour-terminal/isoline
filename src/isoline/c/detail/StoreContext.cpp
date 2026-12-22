// SPDX-License-Identifier: Apache-2.0
#include <isoline/c/detail/StoreContext.hpp>

#include <algorithm>
#include <tuple>
#include <utility>
#include <variant>

#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Trap.hpp>

namespace isoline::c::detail
{

auto StoreContext::create(std::shared_ptr<EngineState const> const& engine,
                          LimitValues const& limits,
                          api::StackFit stackFit)
    -> std::expected<std::shared_ptr<StoreContext>, isoline_error_t*>
{
    auto allocator = engine->engine.defaultMemoryAllocator();
    // Never std::make_shared: a weak handle must not keep the context's storage (D3).
    auto context =
        std::shared_ptr<StoreContext> { new StoreContext { engine, std::move(allocator), limits } };
    auto store = api::Store::create(engine->engine,
                                    *context->_allocator,
                                    api::StoreOptions { .limits = limits.store, .stackFit = stackFit });
    if (!store)
        return std::unexpected { makeError(store.error()) };
    context->_store = std::move(*store);
    return context;
}

StoreContext::StoreContext(std::shared_ptr<EngineState const> engine,
                           std::unique_ptr<api::IMemoryAllocator> allocator,
                           LimitValues const& limits) noexcept:
    _engine { std::move(engine) }, _allocator { std::move(allocator) }, _limits { limits }
{
}

StoreContext::~StoreContext()
{
    // The finalizers first, in the order their host info was set, while the store still stands; a finalizer
    // reaching the store through a handle finds it gone all the same, as no handle can lock a context being
    // destroyed.
    for (auto& entry: _hostInfo)
        entry.finalizer = Finalizer { nullptr, nullptr };
    // What the C layer holds of the store goes with it, before it: taken out of the store first, so that a
    // finalizer they run finds the store's own containers whole.
    std::ignore = std::exchange(_resolving, {});
    std::ignore = std::exchange(_parkedTraps, {});
    _store.reset();
}

auto StoreContext::hostInfo(HostInfoKey key) const noexcept -> void*
{
    auto const found = _hostInfoIndex.find(key);
    return found == _hostInfoIndex.end() ? nullptr : _hostInfo[found->second].info;
}

void StoreContext::setHostInfo(HostInfoKey key, void* info, Finalizer finalizer)
{
    if (auto const found = _hostInfoIndex.find(key); found != _hostInfoIndex.end())
    {
        auto& entry = _hostInfo[found->second];
        entry.info = info;
        // The finalizer it replaces runs once the table is whole again, as `replaced` ends: it may set host
        // info itself, this key's (which it then replaces in turn) or another's (which may move the table).
        auto const replaced = std::exchange(entry.finalizer, std::move(finalizer));
        return;
    }
    _hostInfo.push_back(HostInfo { .key = key, .info = info, .finalizer = std::move(finalizer) });
    try
    {
        _hostInfoIndex.emplace(key, _hostInfo.size() - 1);
    }
    catch (...)
    {
        // Out of memory for its index: the host info is not kept, and its finalizer runs now, as host info's
        // does where nothing can keep it, once its row is gone from the table.
        auto const dropped = std::move(_hostInfo.back().finalizer);
        _hostInfo.pop_back();
        throw;
    }
}

StoreContext::EntryScope::~EntryScope()
{
    if (--_context->_entries != 0)
        return;
    // A trap no call claimed (its failure absorbed on the way) and a result the guest resolved are done with.
    // Each is taken out of the store before it ends: a trap's or a reference's finalizer may call into the
    // store, parking or holding anew, and must find the store's containers whole.
    std::ignore = std::exchange(_context->_parkedTraps, {});
    std::ignore = std::exchange(_context->_resolving, {});
}

auto StoreContext::parkTrap(TrapPtr trap) -> uint32_t
{
    auto const token = _nextTrapToken;
    // Unique while parked: the counter skips 0, and a token is consumed by its claim.
    _nextTrapToken = _nextTrapToken == UINT32_MAX ? 1 : _nextTrapToken + 1;
    _parkedTraps.push_back(ParkedTrap { .token = token, .trap = std::move(trap) });
    return token;
}

auto StoreContext::claimTrap(uint32_t token) noexcept -> TrapPtr
{
    auto const found = std::ranges::find(_parkedTraps, token, &ParkedTrap::token);
    if (token == 0 || found == _parkedTraps.end())
        return nullptr;
    auto trap = std::move(found->trap);
    _parkedTraps.erase(found);
    return trap;
}

void StoreContext::releaseResolved() noexcept
{
    // Taken out first: a reference's finalizer may call into the store, which holds results anew.
    std::ignore = std::exchange(_resolving, {});
}

void StoreContext::holdUntilResolved(std::unique_ptr<wasm_ref_t> reference)
{
    _resolving.push_back(std::move(reference));
}

auto hostInfoKeyOf(api::Extern const& value) noexcept -> HostInfoKey
{
    // The first kinds of HostInfoKey are the extern kinds, in api::Extern's order (StoreContext.hpp).
    return HostInfoKey { .kind = static_cast<HostInfoKey::Kind>(value.index()),
                         .address = std::visit(
                             [](auto const& handle) { return uint64_t { handle.address() }; }, value) };
}

} // namespace isoline::c::detail
