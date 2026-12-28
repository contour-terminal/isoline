// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/LoopTurn.hpp>

#include <core/async/ParkedWork.hpp>

#include <coroutine>

namespace isoline::wasi
{

namespace
{
    /// Resumes the awaiting flow in the loop's next turn. The loop as an executor, asked on its own thread,
    /// would do it in the turn in progress, before anything that was posted. A deadline that is due fires at
    /// the end of a turn, and what it resumes comes behind the next turn's posts.
    ///
    /// It is no IExecutor for core::async::ResumeOn: nothing but this wait may use it, and as one it would
    /// count as what any queue may resume its reader on (scripts/c-api-require-reach.py).
    struct NextTurn
    {
        core::net::EventLoop* loop; ///< Outlives the wait.

        // The awaitable's members are named by the language, which calls them by these spellings.
        // NOLINTNEXTLINE(readability-identifier-naming)
        [[nodiscard]] constexpr bool await_ready() const noexcept { return false; }

        template <typename Promise>
        // NOLINTNEXTLINE(readability-identifier-naming)
        void await_suspend(std::coroutine_handle<Promise> awaiting) const
        {
            loop->schedule(loop->clock().now(), core::async::detail::parkedWorkFor(awaiting));
        }

        constexpr void await_resume() const noexcept {} // NOLINT(readability-identifier-naming)
    };
} // namespace

core::async::Task<void> turnOf(core::net::EventLoop* loop)
{
    co_await NextTurn { .loop = loop };
}

} // namespace isoline::wasi
