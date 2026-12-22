// SPDX-License-Identifier: Apache-2.0
#pragma once
// Where the WASI host's blocking calls run (WasiServices::blocking; the P17b amendment, owner decision 3): by
// default a pool the library owns, of a size the embedder may set, or else the embedder's own executor, which
// replaces the pool so that no thread of the library's is made.

#include <core/async/IExecutor.hpp>
#include <core/async/ThreadPoolExecutor.hpp>

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <variant>

namespace isoline::wasi
{

/// The threads a WASI host's blocking pool has unless its embedder says otherwise.
inline constexpr auto DefaultBlockingThreads = std::size_t { 2 };

/// The fewest a blocking pool may have: a blocking read of standard input holds one for as long as nobody
/// types (core::net::openStandardStreams() asks for two at least).
inline constexpr auto MinimumBlockingThreads = std::size_t { 2 };

/// A pool of the library's own for the blocking calls.
struct BlockingPool
{
    std::size_t threads = DefaultBlockingThreads; ///< How many run at once; at least MinimumBlockingThreads.
};

/// Where the blocking calls run: a pool of the library's, or the embedder's executor, which outlives every
/// BlockingExecutor made over it.
using BlockingChoice = std::variant<BlockingPool, std::reference_wrapper<core::async::IExecutor>>;

/// A pool asked for with fewer threads than the WASI host needs.
struct TooFewBlockingThreads
{
    std::size_t given = 0;                        ///< The threads asked for.
    std::size_t minimum = MinimumBlockingThreads; ///< The fewest allowed.

    /// Two refusals are equal when their fields are.
    bool operator==(TooFewBlockingThreads const&) const = default;
};

/// The executor of a WASI host's blocking calls, as chosen (BlockingChoice): the pool it owns, which it stops
/// and joins at its end, or the embedder's.
class BlockingExecutor
{
    struct Key
    {
        explicit Key() = default;
    };

  public:
    /// The executor @p choice names.
    /// @param choice A pool, or the embedder's executor.
    /// @return It; or TooFewBlockingThreads for a pool of fewer than MinimumBlockingThreads.
    /// @throws std::system_error When a pool thread cannot be made.
    [[nodiscard]] static std::expected<std::unique_ptr<BlockingExecutor>, TooFewBlockingThreads> create(
        BlockingChoice choice);

    /// The default: a pool of DefaultBlockingThreads, which no check can refuse.
    /// @return It.
    /// @throws std::system_error When a pool thread cannot be made.
    [[nodiscard]] static std::unique_ptr<BlockingExecutor> defaultPool();

    /// For create() only.
    BlockingExecutor(Key /*key*/,
                     std::unique_ptr<core::async::ThreadPoolExecutor> pool,
                     core::async::IExecutor& executor) noexcept:
        _pool { std::move(pool) }, _executor { &executor }
    {
    }

    BlockingExecutor(BlockingExecutor const&) = delete;
    BlockingExecutor& operator=(BlockingExecutor const&) = delete;
    BlockingExecutor(BlockingExecutor&&) = delete;
    BlockingExecutor& operator=(BlockingExecutor&&) = delete;
    /// Stops and joins its pool, if it owns one, after running what is queued.
    ~BlockingExecutor() = default;

    /// Where the blocking calls run: what WasiServices::blocking and makeNativeWasiServices() are given.
    [[nodiscard]] core::async::IExecutor& executor() const noexcept { return *_executor; }

  private:
    std::unique_ptr<core::async::ThreadPoolExecutor> _pool; ///< The library's pool; null for the embedder's.
    core::async::IExecutor* _executor;                      ///< The pool, or the embedder's executor.
};

} // namespace isoline::wasi
