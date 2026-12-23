// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>

#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppingHandler.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/ModuleAccess.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/testing/DebuggerAccess.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::spectest
{

/// What an agent under @p engine does at a stop before it reads the guest: it collects where the run is
/// under the stress collector, so that a pause is a safepoint too.
[[nodiscard]] inline AtStop atStopOf(SpecEngine const& engine) noexcept
{
    return engine.collector == garbagecollection::testing::makeStressCollector ? AtStop::Collect
                                                                               : AtStop::Read;
}

/// An agent's store under a debugger that steps through its guest (ScriptOptions::stepping): one of the
/// api, which alone has a debugger. The agent works on the runtime store and the executor in it.
class SteppedStore
{
  public:
    /// @param config The configuration of the agent's engine, the interpreter's with debug code.
    /// @param limits The store's.
    /// @param allocator Allocates its memories; must outlive it.
    /// @param engine The agent's engine, for its collector.
    /// @param options What the debugger's client does.
    SteppedStore(isoline::api::EngineConfig const& config,
                 runtime::StoreLimits const& limits,
                 runtime::IMemoryAllocator& allocator,
                 SpecEngine const& engine,
                 SteppingOptions const& options = {}):
        _handler { atStopOf(engine), options },
        _debugger { _handler, SteppingHandler::Options },
        _engine { config },
        _store { api::testing::RuntimeAccess::storeWithCollector(
            _engine,
            allocator,
            engine.collector,
            isoline::api::StoreOptions { .limits = limits, .debugger = &_debugger }) }
    {
    }

    /// The store the agent uses.
    [[nodiscard]] runtime::Store& runtimeStore() noexcept { return api::testing::runtimeOf(*_store); }

    /// What runs its code.
    [[nodiscard]] runtime::ICodeExecutor& executor() noexcept
    {
        return api::testing::RuntimeAccess::executorOf(*_store);
    }

    /// Tells the debugger of the module of @p validated and @p code, about to be instantiated.
    void prepare(std::shared_ptr<validate::ValidatedModule const> const& validated,
                 std::shared_ptr<runtime::ModuleCode const> const& code)
    {
        debug::testing::DebuggerAccess::prepare(
            _debugger,
            *_store,
            api::testing::ModuleAccess::moduleOf(validated, _engine.config().identity(), code));
    }

    /// What the debugger's client saw.
    [[nodiscard]] SteppingHandler const& handler() const noexcept { return _handler; }

  private:
    SteppingHandler _handler;
    debug::Debugger _debugger;
    isoline::api::Engine _engine;
    std::unique_ptr<isoline::api::Store> _store;
};

} // namespace isoline::spectest
