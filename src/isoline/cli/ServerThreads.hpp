// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>

// The threads of a server that Isoline's library serves but makes no thread for (ToolRuntime.hpp).
namespace isoline::cli
{

/// The jobs of a server of one client, each of which runs until the session ends: those of a dap::Session.
struct ServerJobs
{
    std::function<void()> read;  ///< Reads what the client sends. On a thread of its own.
    std::function<void()> serve; ///< Answers it. On a thread of its own.
    std::function<void()> run;   ///< Runs the guest. On the calling thread, the event loop's.
    /// Has each job return soon, as the client's going does: the stream's close(). From any of the threads,
    /// more than once, and it throws nothing.
    std::function<void()> end;
};

/// Runs @p jobs to their end, on two threads made here and the calling one; the two are joined. A job that
/// throws, or a thread the system refuses, ends the others.
/// @param jobs The jobs.
/// @throws Whatever a job threw, the first one's; std::system_error where the system gives no thread.
void runServerJobs(ServerJobs const& jobs);

} // namespace isoline::cli
