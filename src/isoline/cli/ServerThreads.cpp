// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServerThreads.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <ostream>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

namespace
{
    /// The jobs and how far they are. The threads share it, so that it outlives the caller of a stuck one.
    class RunningJobs
    {
      public:
        /// @param jobs The jobs.
        explicit RunningJobs(ServerJobs jobs) noexcept: _jobs { std::move(jobs) } {}

        /// @return The jobs.
        [[nodiscard]] ServerJobs const& jobs() const noexcept { return _jobs; }

        /// Runs @p job on this thread. What it throws is kept, and ends the others.
        void run(std::function<void()> const& job) noexcept
        {
            try
            {
                job();
            }
            catch (...)
            {
                {
                    auto const lock = std::scoped_lock { _mutex };
                    if (_failure == nullptr)
                        _failure = std::current_exception();
                }
                _jobs.end();
            }
        }

        /// Runs @p job on a thread made for it, which has nothing left to do afterwards.
        void runOnThread(std::function<void()> const& job) noexcept
        {
            run(job);
            auto const lock = std::scoped_lock { _mutex };
            ++_over;
            _changed.notify_all();
        }

        /// Waits for the threads.
        /// @param count How many were made.
        /// @param patience How long to wait.
        /// @return How the jobs ended.
        [[nodiscard]] ServerJobsEnd wait(std::size_t count, std::chrono::milliseconds patience)
        {
            auto lock = std::unique_lock { _mutex };
            auto const areOver = _changed.wait_for(lock, patience, [&] { return _over == count; });
            return ServerJobsEnd { .threads = areOver ? ServerThreadsEnd::Joined : ServerThreadsEnd::Stuck,
                                   .failure = _failure };
        }

      private:
        ServerJobs _jobs;
        std::mutex _mutex;                     ///< Guards what follows.
        std::condition_variable _changed;      ///< Notified when a thread is over.
        std::size_t _over = 0;                 ///< The threads that are over.
        std::exception_ptr _failure = nullptr; ///< The first exception; null: none.
    };
} // namespace

ServerJobsEnd runServerJobs(ServerJobs jobs, std::chrono::milliseconds patience)
{
    auto const running = std::make_shared<RunningJobs>(std::move(jobs));
    auto threads = std::vector<std::thread> {};
    // A thread the system refuses, in here, ends the one that was made.
    running->run([&] {
        threads.reserve(2);
        threads.emplace_back([running] { running->runOnThread(running->jobs().read); });
        threads.emplace_back([running] { running->runOnThread(running->jobs().serve); });
        running->jobs().run();
    });
    auto end = running->wait(threads.size(), patience);
    for (auto& thread: threads)
    {
        if (end.threads == ServerThreadsEnd::Joined)
            thread.join();
        else
            thread.detach();
    }
    return end;
}

// uncovered-begin(process-ends)
void endProcessAtOnce(VerbContext const& context, ExitCode code)
{
    context.output.flush();
    context.diagnostics.flush();
    std::_Exit(static_cast<int>(code));
}
// uncovered-end(process-ends)

} // namespace isoline::cli
