// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>
#include <mutex>
#include <optional>

#include <isoline/api/FaultHandlers.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/FaultInterception.hpp>

// The tool's guest-fault handler: one per process (P7), installed only when a verb first needs one.
namespace isoline::cli
{

/// Installs the handler through execution::FaultHandler::install() on the first handler() call, and
/// answers every later call with that first outcome: a refused install is not retried, as the process's
/// dispositions do not change between verbs. A tool that never asks installs nothing, so no signal
/// disposition is touched by `compile` or `disassemble`. handler() may be called from any thread.
class FaultHandlerProvider final: public api::IFaultHandlerProvider
{
  public:
    /// @param config The handler's capacity and pinned registers.
    /// @param interception Where faults reach it (platform::systemFaultInterception()); borrowed, it
    ///        outlives the provider.
    FaultHandlerProvider(execution::FaultHandlerConfig config, platform::IFaultInterception& interception);

    [[nodiscard]] api::FaultHandlerResult handler() override;

  private:
    execution::FaultHandlerConfig _config;             ///< What the handler is installed with.
    platform::IFaultInterception& _interception;       ///< Where it is installed.
    std::mutex _lock;                                  ///< Guards _installed.
    std::optional<api::FaultHandlerResult> _installed; ///< The first install's outcome; empty until then.
};

} // namespace isoline::cli
