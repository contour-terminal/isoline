// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/GuestDrive.hpp>

#include <isoline/api/Engine.hpp>
#include <isoline/runtime/DebugCode.hpp>

namespace isoline::cli
{

ITurnHook::~ITurnHook() = default;

void ITurnHook::storeBegins(GuestStore const& /*store*/)
{
}

void ITurnHook::storeEnds() noexcept
{
}

void ITurnHook::streamsGivenUp()
{
}

void applyDebugSetup(DebugSetup const* setup, api::EngineConfig& config)
{
    if (setup == nullptr)
        return;
    config.debugCode = runtime::DebugCode::Emitted;
    config.dispatch = setup->dispatch.value_or(config.dispatch);
    config.store.maxSteps = setup->maxSteps.value_or(config.store.maxSteps);
    config.load.maxCompileBytes = setup->maxCompileBytes.value_or(config.load.maxCompileBytes);
}

} // namespace isoline::cli
