// SPDX-License-Identifier: Apache-2.0
// The pumps' queue: what core::async::AsyncQueue promises a coroutine that waits, without its allocation
// (which WasiMemory.slotQueuesAllocateNothing measures).
#include <core/async/Cancellation.hpp>
#include <core/async/StopToken.hpp>
#include <core/async/Task.hpp>
#include <core/async/testing/ManualExecutor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/wasi/SlotQueue.hpp>

using core::async::testing::ManualExecutor;
using isoline::wasi::SlotQueue;

namespace
{

/// How a consumer ended.
enum class End : uint8_t
{
    Running,   ///< It has not.
    Closed,    ///< It found the queue closed.
    Cancelled, ///< It was stopped.
};

/// What a consumer saw.
struct Seen
{
    std::vector<int> items; ///< What it took, in order.
    End end = End::Running; ///< How it ended.
};

/// Takes every item of @p queue until it is closed, or the coroutine is stopped.
template <std::size_t Slots>
core::async::Task<void> consume(SlotQueue<std::unique_ptr<int>, Slots>* queue, Seen* seen)
{
    try
    {
        while (auto item = co_await queue->pop())
            seen->items.push_back(**item);
        seen->end = End::Closed;
    }
    catch (core::async::OperationCancelled const&)
    {
        seen->end = End::Cancelled;
    }
}

/// Runs @p task on @p executor until it waits or ends.
void start(ManualExecutor& executor, core::async::Task<void>& task)
{
    executor.submit(task.handle());
    CHECK(executor.drain() == 1);
}

} // namespace

TEST_CASE("SlotQueue.resumesThroughTheExecutor")
{
    auto executor = ManualExecutor {};
    auto queue = SlotQueue<std::unique_ptr<int>> { executor };
    auto seen = Seen {};
    auto task = consume(&queue, &seen);
    start(executor, task);
    CHECK(seen.items.empty());
    // Not inside the push: whoever pushes may hold a lock the coroutine wants.
    queue.push(std::make_unique<int>(1));
    CHECK(seen.items.empty());
    CHECK(executor.drain() == 1);
    CHECK(seen.items == std::vector { 1 });
    // One that is there already is taken without waiting, and an end as well.
    queue.close();
    CHECK(seen.end == End::Running);
    CHECK(executor.drain() == 1);
    CHECK(seen.end == End::Closed);
    CHECK(task.done());
}

TEST_CASE("SlotQueue.keepsOrderAndTheNewest")
{
    auto executor = ManualExecutor {};
    auto queue = SlotQueue<std::unique_ptr<int>, 2> { executor };
    auto seen = Seen {};
    for (auto const item: { 1, 2, 3 })
        queue.push(std::make_unique<int>(item));
    auto task = consume(&queue, &seen);
    start(executor, task);
    CHECK(seen.items == std::vector { 2, 3 });
    for (auto const item: { 4, 5 })
        queue.push(std::make_unique<int>(item));
    CHECK(executor.drain() == 1);
    CHECK(seen.items == std::vector { 2, 3, 4, 5 });
    queue.close();
    std::ignore = executor.drain();
    CHECK(seen.end == End::Closed);
}

TEST_CASE("SlotQueue.closeDropsWhatIsHeld")
{
    auto executor = ManualExecutor {};
    auto queue = SlotQueue<std::shared_ptr<int>, 2> { executor };
    auto const item = std::make_shared<int>(1);
    queue.push(item);
    CHECK(item.use_count() == 2);
    CHECK_FALSE(queue.isClosed());
    queue.close();
    CHECK(queue.isClosed());
    CHECK(item.use_count() == 1);
    queue.push(item);
    CHECK(item.use_count() == 1);
}

TEST_CASE("SlotQueue.stopEndsAWait")
{
    auto executor = ManualExecutor {};
    auto queue = SlotQueue<std::unique_ptr<int>> { executor };
    auto stop = core::async::StopSource {};
    auto seen = Seen {};
    auto task = consume(&queue, &seen);
    task.handle().promise().setStopToken(stop.get_token());
    start(executor, task);
    stop.request_stop();
    CHECK(seen.end == End::Running);
    CHECK(executor.drain() == 1);
    CHECK(seen.end == End::Cancelled);

    // Stopped before it waits, it does not; an item that is there comes first.
    auto late = Seen {};
    auto stopped = consume(&queue, &late);
    stopped.handle().promise().setStopToken(stop.get_token());
    queue.push(std::make_unique<int>(7));
    start(executor, stopped);
    CHECK(late.items == std::vector { 7 });
    CHECK(late.end == End::Cancelled);
    CHECK(executor.drain() == 0);
}

TEST_CASE("SlotQueue.takesFromAnotherThread")
{
    constexpr auto Items = 1'000;
    auto executor = ManualExecutor {};
    auto queue = SlotQueue<std::unique_ptr<int>, Items> { executor };
    auto seen = Seen {};
    auto task = consume(&queue, &seen);
    start(executor, task);
    auto producer = std::thread { [&queue] {
        for (auto item = 0; auto& slot: std::vector<std::unique_ptr<int>>(Items))
        {
            slot = std::make_unique<int>(item++);
            queue.push(std::move(slot));
        }
        queue.close();
    } };
    while (seen.end == End::Running)
        std::ignore = executor.drain();
    producer.join();
    // The end drops what was not taken yet; what was taken is in order.
    CHECK(seen.items.size() <= Items);
    for (auto expected = 0; auto const item: seen.items)
        CHECK(item == expected++);
}
