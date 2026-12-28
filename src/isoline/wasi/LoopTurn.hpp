// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>

// How a drive of a component's store (CommandRun.hpp, http/HostService.hpp) that has no reason to wait lets
// the event loop work all the same.
namespace isoline::wasi
{

/// Suspends the calling flow for one turn of the loop: what was posted to it runs, and what is due or ready
/// is taken. EventLoop::delay() of zero does not do that: its deadline has passed already, and it does not
/// suspend.
/// @param loop The loop, on whose thread this is called; outlives the task.
[[nodiscard]] core::async::Task<void> turnOf(core::net::EventLoop* loop);

} // namespace isoline::wasi
