// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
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

    /// The executor that runs @p store's code.
    /// @param store The store.
    /// @return Its executor.
    [[nodiscard]] static runtime::ICodeExecutor& executorOf(Store& store) noexcept
    {
        return *store._executor;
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
