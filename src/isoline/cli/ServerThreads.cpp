// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServerThreads.hpp>

#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace isoline::cli
{

namespace
{
    /// Runs jobs on the threads that call it, and keeps the first exception.
    class GuardedJobs
    {
      public:
        /// @param end Has the jobs return soon; outlives this.
        explicit GuardedJobs(std::function<void()> const& end) noexcept: _end { &end } {}

        /// Runs @p job. What it throws is kept, and ends the others.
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
                (*_end)();
            }
        }

        /// Throws what a job threw, once every job is over.
        void rethrow()
        {
            if (_failure != nullptr)
                std::rethrow_exception(std::exchange(_failure, nullptr));
        }

      private:
        std::function<void()> const* _end;
        std::mutex _mutex;                     ///< Guards what follows while jobs run.
        std::exception_ptr _failure = nullptr; ///< The first exception; null: none.
    };

    /// A thread that is joined at the end of its scope: Apple's libc++ has no std::jthread.
    class JoinedThread
    {
      public:
        explicit JoinedThread(std::thread thread) noexcept: _thread { std::move(thread) } {}
        JoinedThread(JoinedThread const&) = delete;
        JoinedThread(JoinedThread&&) = delete;
        JoinedThread& operator=(JoinedThread const&) = delete;
        JoinedThread& operator=(JoinedThread&&) = delete;
        ~JoinedThread() { _thread.join(); }

      private:
        std::thread _thread;
    };
} // namespace

void runServerJobs(ServerJobs const& jobs)
{
    auto guarded = GuardedJobs { jobs.end };
    // The jobs that run on the calling thread: a thread the system refuses, in here, ends the one that was
    // made.
    guarded.run([&] {
        auto const reader = JoinedThread { std::thread { [&] { guarded.run(jobs.read); } } };
        guarded.run([&] {
            auto const server = JoinedThread { std::thread { [&] { guarded.run(jobs.serve); } } };
            guarded.run(jobs.run);
        });
    });
    guarded.rethrow();
}

} // namespace isoline::cli
