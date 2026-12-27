// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>

#include <isoline/cli/Verbs.hpp>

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

/// How long the other two jobs may take to return once the guest's has. Longer than a stream's close() takes
/// to give a call up (HandleStream.hpp).
inline constexpr auto JobsPatience = std::chrono::milliseconds { 10'000 };

/// What became of the threads made for a server.
enum class ServerThreadsEnd : uint8_t
{
    Joined, ///< Each is over.
    Stuck,  ///< One is in a call that nothing ends, and still uses what its job refers to.
};

/// How a server's jobs ended.
struct ServerJobsEnd
{
    /// Stuck: nothing the jobs refer to may be destroyed, so the process is to end by endProcessAtOnce().
    ServerThreadsEnd threads = ServerThreadsEnd::Joined;
    /// What a job threw, the first one's, or std::system_error where the system gave no thread; null:
    /// nothing.
    std::exception_ptr failure = nullptr;
};

/// Runs @p jobs to their end, on two threads made here and the calling one. A job that throws, or a thread
/// the system refuses, ends the others.
/// @param jobs The jobs; a stuck thread keeps them.
/// @param patience How long the threads may take once the guest's job returned.
/// @return How they ended.
[[nodiscard]] ServerJobsEnd runServerJobs(ServerJobs jobs, std::chrono::milliseconds patience = JobsPatience);

/// Ends the process under a stuck thread: flushes the verb's streams, and runs no destructor and no exit
/// handler, since that thread still uses what they destroy.
/// @param context The verb's streams.
/// @param code What the process exits with: the session's.
[[noreturn]] void endProcessAtOnce(VerbContext const& context, ExitCode code);

} // namespace isoline::cli
