// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>

#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/runtime/DebugHook.hpp>

namespace isoline::debug::testing
{

/// Test-only access to what a debugger keeps from its client. Not part of the public API.
struct DebuggerAccess
{
    /// The invocations @p guest shows, as their engine gives them: what its own values are checked against.
    /// @param guest The paused guest.
    /// @return Them, the stopped one first, valid as long as @p guest.
    [[nodiscard]] static std::span<runtime::IDebuggedInvocation* const> invocationsOf(
        PausedGuest const& guest) noexcept
    {
        return guest._invocations;
    }

    /// Tells @p debugger of a module its store is about to instantiate, as api::Store::instantiate() does:
    /// for a test that instantiates in the runtime store below.
    /// @param debugger The debugger, attached to @p store.
    /// @param store The store.
    /// @param module The module, of the store's engine.
    static void prepare(Debugger& debugger, api::Store& store, api::Module const& module)
    {
        debugger.prepare(store, module);
    }
};

} // namespace isoline::debug::testing
