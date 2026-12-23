// SPDX-License-Identifier: Apache-2.0
// A server whose client's read never ends, not by close() either: what a Windows device that takes no
// cancellation gives. ExpectStuckServer.cmake runs this and expects the process to end by itself, with the
// session's exit code and what was printed, and no destructor run under the thread that is stuck.
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <iostream>
#include <latch>
#include <mutex>
#include <span>

#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/ServerThreads.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/dap/ByteStream.hpp>

namespace
{

using isoline::cli::ExitCode;
using isoline::cli::ServerThreadsEnd;
using isoline::dap::StreamError;

/// What the process exits with where a step is not as it should be: no code of a session here.
constexpr auto Broken = 99;

/// Ends the process as broken.
[[noreturn]] void broken(char const* why)
{
    std::fputs(why, stderr);
    std::_Exit(Broken);
}

/// A stream whose read() waits for ever. It must not be destroyed.
class StuckStream final: public isoline::dap::IByteStream
{
  public:
    StuckStream() = default;
    StuckStream(StuckStream const&) = delete;
    StuckStream(StuckStream&&) = delete;
    StuckStream& operator=(StuckStream const&) = delete;
    StuckStream& operator=(StuckStream&&) = delete;
    ~StuckStream() override { broken("the stream was destroyed under a read\n"); }

    [[nodiscard]] std::expected<std::size_t, StreamError> read(std::span<std::byte> /*into*/) override
    {
        _isRead.count_down();
        auto lock = std::unique_lock { _mutex };
        _never.wait(lock, [] { return false; });
        return std::unexpected { StreamError::Failed };
    }

    [[nodiscard]] std::expected<void, StreamError> write(std::span<std::byte const> /*from*/) override
    {
        return std::unexpected { StreamError::Closed };
    }

    void close() noexcept override {}

    /// Waits until read() was called.
    void waitForRead() { _isRead.wait(); }

  private:
    std::latch _isRead { 1 };
    std::mutex _mutex;
    std::condition_variable _never;
};

} // namespace

int main()
{
    auto files = isoline::cli::testing::MemoryFiles {};
    auto tool = isoline::cli::testing::ToolEnvironmentFixture {};
    auto const context = isoline::cli::VerbContext { .files = files,
                                                     .output = std::cout,
                                                     .diagnostics = std::cerr,
                                                     .environment = tool.environment,
                                                     .features = isoline::cli::FeatureChoice::All,
                                                     .limits = {},
                                                     .objects = {} };
    auto stream = StuckStream {};
    auto const end = isoline::cli::runServerJobs(
        isoline::cli::ServerJobs { .read =
                                       [&stream] {
                                           auto byte = std::byte {};
                                           if (!stream.read(std::span { &byte, 1 }))
                                               broken("the read ended\n");
                                       },
                                   .serve = [&stream] { stream.close(); },
                                   .run = [&stream] { stream.waitForRead(); },
                                   .end = [&stream] { stream.close(); } },
        std::chrono::milliseconds { 200 });
    if (end.threads != ServerThreadsEnd::Stuck)
        broken("no thread is told to be stuck\n");
    std::cout << "the session's last line";
    isoline::cli::endProcessAtOnce(context, ExitCode { 7 });
}
