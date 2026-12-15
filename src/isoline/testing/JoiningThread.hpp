// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// `testing::JoiningThread` — the tests' std::thread joined on destruction, as std::jthread would be. Not a
/// std::jthread: the libc++ of Apple's older toolchains (the macos-15 runner's among them) lacks it.

#include <concepts>
#include <thread>
#include <type_traits>
#include <utility>

namespace isoline::testing
{

/// A std::thread joined on destruction, and before it takes another's on move-assignment, so that a thread
/// is never left running unjoined. Whatever it runs must end on its own (bounded waits only), so the join is
/// bounded too; a body that must be told to stop is told through state of its own (a flag the test sets
/// before the join), as there is no stop token.
class JoiningThread
{
  public:
    /// No thread; one may be moved in later.
    JoiningThread() noexcept = default;

    /// Starts @p body on a thread of its own.
    /// @param body What the thread runs; it may be move-only.
    template <typename Body>
        requires(!std::same_as<std::remove_cvref_t<Body>, JoiningThread> && std::invocable<Body&>)
    explicit JoiningThread(Body body): _thread { std::move(body) }
    {
    }

    JoiningThread(JoiningThread const&) = delete;
    JoiningThread& operator=(JoiningThread const&) = delete;
    JoiningThread(JoiningThread&& other) noexcept = default;

    /// Joins this thread, then takes @p other's.
    JoiningThread& operator=(JoiningThread&& other) noexcept
    {
        if (this != &other)
        {
            join();
            _thread = std::move(other._thread);
        }
        return *this;
    }

    ~JoiningThread() { join(); }

    /// Waits for the thread to end; without one, or again, does nothing.
    void join()
    {
        if (_thread.joinable())
            _thread.join();
    }

  private:
    std::thread _thread;
};

} // namespace isoline::testing
