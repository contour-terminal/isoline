// SPDX-License-Identifier: Apache-2.0
#pragma once
// Where the WASI host's blocking calls run (WasiServices::blocking; the P17b amendment, owner decision 3): by
// default a pool the library owns, of a size the embedder may set, or else the embedder's own executor, which
// replaces the pool so that no thread of the library's is made.

#include <core/async/IExecutor.hpp>
#include <core/async/ThreadPoolExecutor.hpp>

#include <atomic>
#include <coroutine>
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
    /// @param pool The library's pool; null for the embedder's executor.
    /// @param embedder The embedder's executor; ignored when @p pool is given.
    BlockingExecutor(Key /*key*/,
                     std::unique_ptr<core::async::ThreadPoolExecutor> pool,
                     core::async::IExecutor& embedder) noexcept:
        _front { pool.get() },
        _executor { pool != nullptr ? static_cast<core::async::IExecutor*>(&_front) : &embedder },
        _pool { std::move(pool) }
    {
    }

    BlockingExecutor(BlockingExecutor const&) = delete;
    BlockingExecutor& operator=(BlockingExecutor const&) = delete;
    BlockingExecutor(BlockingExecutor&&) = delete;
    BlockingExecutor& operator=(BlockingExecutor&&) = delete;
    /// Stops and joins its pool, if it owns one, after running what is queued.
    ~BlockingExecutor() = default;

    /// Stops and joins its pool, if it owns one, after running what is queued; blocking work submitted
    /// afterwards runs at once on the submitting thread, as a stopped pool's does. What a host's end calls
    /// before it runs its loop dry, so that the chains the pool's work resumes end while the services they
    /// use still live. Idempotent; the host's thread only.
    void finish() noexcept;

    /// Where the blocking calls run: what WasiServices::blocking and makeNativeWasiServices() are given.
    [[nodiscard]] core::async::IExecutor& executor() const noexcept { return *_executor; }

  private:
    /// The pool as the services see it: the pool until finish(), and then the submitting thread.
    class PoolFront final: public core::async::IExecutor
    {
      public:
        /// @param pool The pool; null for none.
        explicit PoolFront(core::async::ThreadPoolExecutor* pool) noexcept: _pool { pool } {}

        void submit(std::coroutine_handle<> handle) override;
        void submit(core::async::ParkedWork work) override;

        /// From now on, work runs on the submitting thread: the pool is gone.
        void finish() noexcept { _isFinished.store(true, std::memory_order_release); }

      private:
        /// Resumes @p parked on the calling thread, this executor current: a switch site
        /// (scripts/check-thread-local.py), as the coroutine may go on on another thread.
        void runInline(core::async::detail::Parked parked);

        core::async::ThreadPoolExecutor* _pool;  ///< Until finish(); stopped work runs inline there too.
        std::atomic<bool> _isFinished { false }; ///< Whether the pool is gone.
    };

    PoolFront _front;                  ///< The pool, as executor() names it; outlives the pool's threads.
    core::async::IExecutor* _executor; ///< _front, or the embedder's executor.
    /// The library's pool; null for the embedder's. Last, so that it joins first, while _front, which its
    /// threads submit to, lives.
    std::unique_ptr<core::async::ThreadPoolExecutor> _pool;
};

} // namespace isoline::wasi
