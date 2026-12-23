// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/IExecutor.hpp>
#include <core/async/Task.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/net/PlatformLoop.hpp>

#include <cstddef>
#include <utility>

// Where the tool's coroutines run (D13): the loop a verb's task runs on, and the one thread its blocking
// file system calls are offloaded to.
namespace isoline::cli
{

/// The tool's executors: a core::net::PlatformLoop, the home every task resumes on, and a one-thread
/// core::async::ThreadPoolExecutor, where a file system made over them (core::fs's native one) makes
/// its blocking calls. Isoline's library creates no threads; this is the embedder's.
///
/// It is the composition root's, not IsolineApp's: the file system the tool reads through is made over
/// these executors before the app that runs verbs on them, and must be destroyed before them.
/// Teardown is in member order: the blocking executor is drained and joined first, so what it still
/// holds resumes onto a loop that is alive, then the loop.
class ToolRuntime
{
  public:
    /// The loop of this platform's default backend, and one blocking thread.
    ToolRuntime();

    ToolRuntime(ToolRuntime const&) = delete;
    ToolRuntime(ToolRuntime&&) = delete;
    ToolRuntime& operator=(ToolRuntime const&) = delete;
    ToolRuntime& operator=(ToolRuntime&&) = delete;
    ~ToolRuntime() = default;

    /// @return The loop: the home executor of the file system, where every task resumes.
    [[nodiscard]] core::async::IExecutor& home() noexcept { return _loop; }

    /// @return The loop itself, where `run` drives a component's store (P14a).
    [[nodiscard]] core::net::EventLoop& loop() noexcept { return _loop; }

    /// @return The executor blocking calls run on.
    [[nodiscard]] core::async::IExecutor& blocking() noexcept { return _blocking; }

    /// Runs @p task on the loop to completion, on the calling thread.
    /// @param task The task.
    /// @return Its result; what its body threw is rethrown.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return _loop.blockOn(std::move(task));
    }

  private:
    core::net::PlatformLoop _loop;             ///< Where tasks run and resume.
    core::async::ThreadPoolExecutor _blocking; ///< Where blocking calls run; destroyed first.
};

} // namespace isoline::cli
