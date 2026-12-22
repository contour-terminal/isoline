// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/BlockingExecutor.hpp>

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

} // namespace isoline::wasi
