// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/BlockingExecutor.hpp>

#include <core/async/ExecutorContext.hpp>

#include <memory>
#include <utility>

namespace isoline::wasi
{

static_assert(DefaultBlockingThreads >= MinimumBlockingThreads);

std::unique_ptr<BlockingExecutor> BlockingExecutor::defaultPool()
{
    auto pool = std::make_unique<core::async::ThreadPoolExecutor>(DefaultBlockingThreads);
    auto& executor = *pool;
    return std::make_unique<BlockingExecutor>(Key {}, std::move(pool), executor);
}

std::expected<std::unique_ptr<BlockingExecutor>, TooFewBlockingThreads> BlockingExecutor::create(
    BlockingChoice choice)
{
    if (auto const* const embedder = std::get_if<std::reference_wrapper<core::async::IExecutor>>(&choice))
        return std::make_unique<BlockingExecutor>(Key {}, nullptr, embedder->get());
    auto const threads = std::get<BlockingPool>(choice).threads;
    if (threads < MinimumBlockingThreads)
        return std::unexpected { TooFewBlockingThreads { .given = threads } };
    auto pool = std::make_unique<core::async::ThreadPoolExecutor>(threads);
    auto& executor = *pool;
    return std::make_unique<BlockingExecutor>(Key {}, std::move(pool), executor);
}

void BlockingExecutor::PoolFront::submit(std::coroutine_handle<> handle)
{
    submit(core::async::ParkedWork { .resume = handle });
}

void BlockingExecutor::PoolFront::submit(core::async::ParkedWork work)
{
    if (!_isFinished.load(std::memory_order_acquire))
    {
        // While the pool joins, it runs work submitted to it inline: it is stopped, never yet gone. It names
        // itself, not this front, the executor current then (core-cpp's ThreadPoolExecutor), which is safe:
        // only work it resumes sees it current, for as long as it runs inline, while the pool lives; a chain
        // that parks reaches its blocking executor again through the services, which name this front.
        _pool->submit(std::move(work));
        return;
    }
    runInline(core::async::detail::Parked { std::move(work) });
}

ISOLINE_FIBER_SWITCH_SITE void BlockingExecutor::PoolFront::runInline(core::async::detail::Parked parked)
{
    // The pool is gone: the work runs here, with this executor current, as a stopped pool runs it.
    auto const scope = core::async::ExecutorScope { *this };
    parked.resume();
}

void BlockingExecutor::finish() noexcept
{
    if (_pool == nullptr)
        return;
    // Joined first, the pool's work done (each thread of it may still submit to it while it joins), and only
    // then does the front stop naming it.
    _pool.reset();
    _front.finish();
}

} // namespace isoline::wasi
