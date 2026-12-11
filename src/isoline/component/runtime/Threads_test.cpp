// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <ranges>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Threads.hpp>

using isoline::component::canonical::TrapCode;
using isoline::component::runtime::Task;
using isoline::component::runtime::TaskExclusivity;
using isoline::component::runtime::TaskId;
using isoline::component::runtime::TaskTable;

TEST_CASE("Threads.tasksEndInAnyOrder")
{
    auto tasks = TaskTable {};
    auto const a = tasks.begin(1, TaskExclusivity::Exclusive).id();
    auto const b = tasks.begin(2, TaskExclusivity::Shared).id();
    auto const c = tasks.begin(3, TaskExclusivity::Exclusive).id();
    CHECK(a < b);
    CHECK(b < c);
    tasks.end(b);
    CHECK(tasks.find(b) == nullptr);
    REQUIRE(tasks.find(a) != nullptr);
    REQUIRE(tasks.find(c) != nullptr);
    CHECK(tasks.find(a)->instance() == 1);
    CHECK(tasks.find(c)->needsExclusive());
    CHECK(tasks.find(TaskId {}) == nullptr);
    tasks.end(a);
    tasks.end(c);
    CHECK(tasks.size() == 0);
}

TEST_CASE("Threads.taskTableRecyclesRecords")
{
    auto tasks = TaskTable {};
    auto ids = std::vector<TaskId> {};
    for ([[maybe_unused]] auto const i: std::views::iota(0, 20))
        ids.push_back(tasks.begin(0, TaskExclusivity::Exclusive).id());
    for (auto const id: ids)
        tasks.end(id);
    CHECK(tasks.recycled() == TaskTable::RecycledRecords);
    // A recycled record starts afresh, with a new id.
    auto& reused = tasks.begin(0, TaskExclusivity::Shared);
    CHECK(tasks.recycled() == TaskTable::RecycledRecords - 1);
    CHECK(reused.id() > ids.back());
    CHECK(reused.state() == Task::State::Initial);
    CHECK(reused.borrowCount == 0);
    CHECK_FALSE(reused.needsExclusive());
    CHECK(reused.implicitThread() == nullptr);
    tasks.end(reused.id());
}

TEST_CASE("Threads.secondResolveTrapsTaskResolved")
{
    auto tasks = TaskTable {};
    auto& task = tasks.begin(0, TaskExclusivity::Exclusive);
    task.borrowCount = 1;
    auto const outstanding = tasks.resolve(task.id());
    REQUIRE_FALSE(outstanding.has_value());
    CHECK(outstanding.error().code == TrapCode::BorrowOutstanding);
    CHECK(task.state() == Task::State::Initial);
    task.borrowCount = 0;
    REQUIRE(tasks.resolve(task.id()));
    CHECK(task.state() == Task::State::Resolved);
    auto const again = tasks.resolve(task.id());
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().code == TrapCode::TaskResolved);
    tasks.end(task.id());
}
