// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>

#include <isoline/execution/FaultHandler.hpp>

namespace isoline::api
{

/// What a handler install answers: the handler, or why there is none.
using FaultHandlerResult =
    std::expected<std::shared_ptr<execution::FaultHandler>, execution::FaultHandlerError>;

/// Where an embedder gets the process's guest-fault handler from: one per process (P7), installed only when
/// a guard-page engine is first chosen (chooseEngine()), so that an embedder that never asks installs
/// nothing and touches no signal disposition.
class IFaultHandlerProvider
{
  public:
    IFaultHandlerProvider() = default;
    IFaultHandlerProvider(IFaultHandlerProvider const&) = delete;
    IFaultHandlerProvider(IFaultHandlerProvider&&) = delete;
    IFaultHandlerProvider& operator=(IFaultHandlerProvider const&) = delete;
    IFaultHandlerProvider& operator=(IFaultHandlerProvider&&) = delete;
    virtual ~IFaultHandlerProvider() = default;

    /// The process's one handler, installed on first request (P7: one per process).
    /// @return The handler; or why it could not be installed, the same answer on every request.
    [[nodiscard]] virtual FaultHandlerResult handler() = 0;
};

} // namespace isoline::api
