// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace isoline::runtime
{
class ExecutionContext;
} // namespace isoline::runtime

namespace isoline::api
{

/// Names a stack that guest code of a store runs on: the host's, or that of a component's thread. A
/// debugger's client compares it, to tell which thread of component::api::ComponentStore::threads() a stack
/// is of (debug::PausedGuest::stack(), debug::SuspendedStack::id()).
///
/// It is good for one stop of the guest, or between two turns of a component store's loop: a stack that ended
/// may leave its name to another.
class StackId
{
  public:
    /// The name of the stack @p context is of.
    explicit StackId(runtime::ExecutionContext const& context) noexcept: _context { &context } {}

    /// Equal when they name one stack.
    [[nodiscard]] bool operator==(StackId const&) const = default;

  private:
    runtime::ExecutionContext const* _context;
};

} // namespace isoline::api
