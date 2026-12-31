// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::api::testing
{

/// Test-only access to what an api::Store keeps from the embedder: the runtime::Store it checks every
/// access to. Not part of the embedding API: raw access bypasses every check the api makes.
struct RuntimeAccess
{
    /// The runtime store @p store wraps.
    /// @param store The store.
    /// @return Its runtime store.
    [[nodiscard]] static runtime::Store& runtimeOf(Store& store) noexcept { return store._runtime; }

    /// A store of @p engine whose collector @p collector builds (the stress collector, say), as Store's
    /// constructor makes one otherwise.
    /// @param engine Its engine.
    /// @param allocator Allocates its memories; outlives it.
    /// @param collector Builds its collector.
    /// @return The store.
    [[nodiscard]] static std::unique_ptr<Store> storeWithCollector(
        Engine const& engine,
        IMemoryAllocator& allocator,
        std::unique_ptr<garbagecollection::ICollector> (*collector)())
    {
        return storeWithCollector(engine, allocator, collector, StoreOptions {});
    }

    /// A store of @p engine and @p options whose collector @p collector builds.
    /// @param engine Its engine.
    /// @param allocator Allocates its memories; outlives it.
    /// @param collector Builds its collector.
    /// @param options Its limits, its poll observer and the rest.
    /// @return The store.
    [[nodiscard]] static std::unique_ptr<Store> storeWithCollector(
        Engine const& engine,
        IMemoryAllocator& allocator,
        std::unique_ptr<garbagecollection::ICollector> (*collector)(),
        StoreOptions const& options)
    {
        return std::unique_ptr<Store> { new Store { engine, allocator, options, collector } };
    }

    /// The executor that runs @p store's code.
    /// @param store The store.
    /// @return Its executor.
    [[nodiscard]] static runtime::ICodeExecutor& executorOf(Store& store) noexcept
    {
        return *store._executor;
    }

    /// The object @p handle names now, as every use of a handle resolves it.
    /// @param store The store.
    /// @param handle A struct's or an array's handle.
    /// @return The reference the guest's frames hold; or why the handle names none.
    [[nodiscard]] static std::expected<Ref, RefError> objectOf(Store& store, Ref const& handle) noexcept
    {
        return store.objectOf(handle, handle.kind);
    }

    /// How a typed call of @p function reaches its code (Store::typedTarget()).
    /// @param store The store.
    /// @param function A function of it.
    /// @return The target; null where the checked path alone does.
    [[nodiscard]] static execution::TypedTarget const* typedTargetOf(Store& store, Function const& function)
    {
        return store.typedTarget(function);
    }

    /// The module instance address @p instance is a handle of.
    /// @param instance The instance.
    /// @return Its address in its store.
    [[nodiscard]] static uint32_t addressOf(Instance const& instance) noexcept { return instance._address; }

    /// A key to Store::openBoundInvocation(), which only the component runtime makes otherwise.
    /// @return The key.
    [[nodiscard]] static BoundInvocationKey boundInvocationKey() noexcept { return {}; }

    /// A key to Store::bindForwarder(), which only the component runtime makes otherwise.
    /// @return The key.
    [[nodiscard]] static ForwarderKey forwarderKey() noexcept { return {}; }

    /// A key to Store::chargeInstanceBytes(), which only the component runtime makes otherwise.
    /// @return The key.
    [[nodiscard]] static InstanceBytesKey instanceBytesKey() noexcept { return {}; }

    /// A key to what the component runtime's scheduler and event loops alone do to a store
    /// (Store::waitEnvironment(), Store::fiberContext()), which only the component runtime makes otherwise.
    /// @return The key.
    [[nodiscard]] static ExecutionContextKey executionContextKey() noexcept { return {}; }
    /// The futex wait environment @p store made for itself.
    /// @param store The store.
    /// @return It; null where the store made none.
    [[nodiscard]] static runtime::SystemWaitEnvironment const* futexWaitEnvironmentOf(
        Store const& store) noexcept
    {
        return store._futexWaitEnvironment.get();
    }
    /// The runtime memory @p memory is a handle of.
    /// @param memory The handle.
    /// @return Its memory; never null.
    [[nodiscard]] static std::shared_ptr<runtime::SharedLinearMemory> const& linearMemoryOf(
        SharedMemory const& memory) noexcept
    {
        return memory.linearMemory();
    }
};

/// The runtime store @p store wraps (RuntimeAccess::runtimeOf()).
/// @param store The store.
/// @return Its runtime store.
[[nodiscard]] inline runtime::Store& runtimeOf(Store& store) noexcept
{
    return RuntimeAccess::runtimeOf(store);
}

} // namespace isoline::api::testing
