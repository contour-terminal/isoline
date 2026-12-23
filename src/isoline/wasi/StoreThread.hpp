// SPDX-License-Identifier: Apache-2.0
#pragma once
// Which thread drives a store the WASI host serves (P14a, Task 17 ruling): a host call that suspends
// (open-at's adopt after `co_await ResumeOn{loop}`) comes back to the store on the event loop's thread, so
// the store must be driven there. P12 has no store-thread hop yet; until it has, this is a checked
// precondition.

#include <core/net/EventLoop.hpp>

#include <cstdint>

namespace isoline::wasi
{

/// Whether the calling thread may drive a store whose WASI host runs on a given loop.
enum class StoreThread : uint8_t
{
    OffLoopThread, ///< The loop runs on another thread: a host call's resumption would race the store.
    LoopThread,    ///< The loop runs on this thread, or runs nowhere (the thread drives both in turn).
};

/// Where the calling thread stands to @p loop.
/// @param loop The loop of the WASI services.
/// @return LoopThread when @p loop is not running or runs on the calling thread; else OffLoopThread.
[[nodiscard]] inline StoreThread storeThreadOf(core::net::EventLoop const& loop) noexcept
{
    return !loop.running() || loop.isOnWorkerThread() ? StoreThread::LoopThread : StoreThread::OffLoopThread;
}

/// Ends the process unless the calling thread may drive a store over @p loop (storeThreadOf()): a store
/// driven from another thread fails loudly, not as a data race.
/// @param loop The loop of the WASI services.
void requireStoreOnLoopThread(core::net::EventLoop const& loop) noexcept;

} // namespace isoline::wasi
