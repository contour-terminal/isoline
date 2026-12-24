// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <variant>
#include <vector>

#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/runtime/Waitables.hpp>

using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::Event;
using isoline::component::runtime::EventCode;
using isoline::component::runtime::HandleBudget;
using isoline::component::runtime::InstanceTables;
using isoline::component::runtime::SyncWaiter;
using isoline::component::runtime::Waitable;
using isoline::component::runtime::waitableAt;
using isoline::component::runtime::WaitableEntry;
using isoline::component::runtime::WaitableKind;
using isoline::component::runtime::WaitableSet;
using isoline::component::runtime::WaitableStore;

namespace
{

/// The least a waitable is: what the reference's Waitable base holds.
struct TestWaitable: Waitable
{
    TestWaitable() = default;
};

/// A waitable that counts its destructions in @p destroyed.
struct CountingWaitable: Waitable
{
    explicit CountingWaitable(int& destroyed) noexcept: _destroyed { &destroyed } {}
    CountingWaitable(CountingWaitable const&) = delete;
    CountingWaitable& operator=(CountingWaitable const&) = delete;
    CountingWaitable(CountingWaitable&&) = delete;
    CountingWaitable& operator=(CountingWaitable&&) = delete;
    ~CountingWaitable() override { ++*_destroyed; }

  private:
    int* _destroyed;
};

/// A subtask event of @p index with payload @p payload.
[[nodiscard]] Event subtaskEvent(uint32_t index, uint32_t payload = 2)
{
    return Event { .code = EventCode::Subtask, .p1 = index, .p2 = payload };
}

} // namespace

TEST_CASE("Waitables.setReturnsEventsInJoinOrder")
{
    auto set = WaitableSet {};
    auto a = TestWaitable {};
    auto b = TestWaitable {};
    a.join(&set);
    b.join(&set);
    CHECK(set.members() == 2);
    CHECK_FALSE(set.hasPendingEvent());
    b.setPendingEvent([] { return subtaskEvent(2); });
    a.setPendingEvent([] { return subtaskEvent(1); });
    CHECK(set.hasPendingEvent());
    // D9: join order, not the order the events became pending.
    CHECK(set.takePendingEvent() == subtaskEvent(1));
    CHECK_FALSE(a.hasPendingEvent());
    CHECK(set.poll() == subtaskEvent(2));
    CHECK(set.poll() == Event {}); // (NONE, 0, 0)
    CHECK_FALSE(set.hasPendingEvent());

    // Rejoining moves a member to the end of the join order.
    a.join(&set);
    a.setPendingEvent([] { return subtaskEvent(1); });
    b.setPendingEvent([] { return subtaskEvent(2); });
    CHECK(set.poll() == subtaskEvent(2));
    CHECK(set.poll() == subtaskEvent(1));

    // A pending member that leaves takes its event along; one that joins brings it.
    auto other = WaitableSet {};
    b.setPendingEvent([] { return subtaskEvent(2, 3); });
    b.join(&other);
    CHECK_FALSE(set.hasPendingEvent());
    CHECK(other.poll() == subtaskEvent(2, 3));
    a.setPendingEvent([] { return subtaskEvent(1); });
    a.join(nullptr);
    CHECK(a.waitableSet() == nullptr);
    CHECK(set.members() == 0);
    CHECK_FALSE(set.hasPendingEvent());
    CHECK(a.hasPendingEvent());
    a.join(&other);
    CHECK(other.poll() == subtaskEvent(1));

    // The producer runs when the event is taken, after the event stopped being pending, so it may set the
    // next one.
    auto counter = uint32_t { 0 };
    b.setPendingEvent([&] {
        ++counter;
        b.setPendingEvent([] { return subtaskEvent(2, 9); });
        return subtaskEvent(2, counter);
    });
    CHECK(other.poll() == subtaskEvent(2, 1));
    CHECK(other.poll() == subtaskEvent(2, 9));
    CHECK(other.poll() == Event {});
}

TEST_CASE("Waitables.syncWaitOutsideASet")
{
    auto set = WaitableSet {};
    auto a = TestWaitable {};
    {
        auto wait = a.beginSyncWait();
        REQUIRE(wait.has_value());
        CHECK(a.syncWaiter() == SyncWaiter::Waiting);
    }
    CHECK(a.syncWaiter() == SyncWaiter::None);

    // A waitable in a set is never waited on synchronously (Wasmtime's trap_if_in_waitable_set).
    a.join(&set);
    auto refused = a.beginSyncWait();
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == TrapCode::WaitableSyncAndAsync);
    CHECK(refused.error().message() == "waitable cannot be used synchronously while added to a waitable set");
    CHECK(a.syncWaiter() == SyncWaiter::None);
    a.drop();
    CHECK(a.waitableSet() == nullptr);
    CHECK(a.beginSyncWait().has_value());
}

TEST_CASE("Waitables.dropWithWaitersTraps")
{
    auto set = WaitableSet {};
    CHECK(set.drop().has_value());
    {
        auto const waiter = set.beginWaiting();
        CHECK(set.waiting() == 1);
        auto const dropped = set.drop();
        REQUIRE_FALSE(dropped.has_value());
        CHECK(dropped.error().code == TrapCode::DropSetWithWaiters);
        CHECK(dropped.error().message() == "cannot drop waitable set with waiters");
        {
            auto const second = set.beginWaiting();
            CHECK(set.waiting() == 2);
        }
        CHECK(set.waiting() == 1);
    }
    CHECK(set.waiting() == 0);
    CHECK(set.drop().has_value());
}

TEST_CASE("Waitables.dropWithMembersTraps")
{
    // definitions.py's WaitableSet.drop: trap_if(len(self.elems) > 0), before its waiters' check.
    auto set = WaitableSet {};
    auto a = TestWaitable {};
    a.join(&set);
    auto const dropped = set.drop();
    REQUIRE_FALSE(dropped.has_value());
    CHECK(dropped.error().code == TrapCode::DropSetWithMembers);
    CHECK(dropped.error().message() == "cannot drop waitable set with members");
    {
        auto const waiter = set.beginWaiting();
        CHECK(set.drop().error().code == TrapCode::DropSetWithMembers);
    }
    a.join(nullptr);
    CHECK(set.drop().has_value());
}

TEST_CASE("Waitables.subtaskKeepsItsFlatResults")
{
    auto subtask = isoline::component::runtime::Subtask {};
    CHECK(subtask.flatResults().empty());
    auto const results = std::array<isoline::api::Value, 1> { isoline::api::I32 { .bits = 7 } };
    subtask.resolve(isoline::component::runtime::Subtask::State::Returned, results);
    REQUIRE(subtask.flatResults().size() == 1);
    CHECK(std::get<isoline::api::I32>(subtask.flatResults()[0]).bits == 7);
}

TEST_CASE("Waitables.storeChargesLiveBytes")
{
    SECTION("a refused charge allocates nothing")
    {
        auto budget = LiveBytesBudget { sizeof(TestWaitable) - 1 };
        auto store = WaitableStore { budget };
        auto const refused = store.create<TestWaitable>();
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == TrapCode::LiveValueBytes);
        CHECK(refused.error().message()
              == std::format("live value bytes exceed the limit of {}", sizeof(TestWaitable) - 1));
        CHECK(store.waitables() == 0);
        CHECK(budget.live() == 0);

        // A set's size depends on the standard library (libc++'s is smaller than a TestWaitable's), so it
        // is refused by a budget of its own.
        auto setBudget = LiveBytesBudget { sizeof(WaitableSet) - 1 };
        auto setStore = WaitableStore { setBudget };
        auto const setRefused = setStore.createSet();
        REQUIRE_FALSE(setRefused.has_value());
        CHECK(setRefused.error().code == TrapCode::LiveValueBytes);
        CHECK(setStore.sets() == 0);
        CHECK(setBudget.live() == 0);
    }

    SECTION("each waitable and set is charged until it is destroyed")
    {
        auto budget = LiveBytesBudget { 1U << 20U };
        auto destroyed = 0;
        {
            auto store = WaitableStore { budget };
            auto& a = store.create<TestWaitable>()->get();
            auto& b = store.create<CountingWaitable>(destroyed)->get();
            auto& set = store.createSet()->get();
            CHECK(budget.live() == sizeof(TestWaitable) + sizeof(CountingWaitable) + sizeof(WaitableSet));
            CHECK(store.waitables() == 2);
            CHECK(store.sets() == 1);
            a.join(&set);
            b.join(&set);

            // A destroyed waitable leaves its set; a destroyed set detaches its members.
            store.destroy(a);
            CHECK(set.members() == 1);
            CHECK(budget.live() == sizeof(CountingWaitable) + sizeof(WaitableSet));
            store.destroy(set);
            CHECK(b.waitableSet() == nullptr);
            CHECK(budget.live() == sizeof(CountingWaitable));
            CHECK(store.sets() == 0);
            CHECK(destroyed == 0);

            // The store's end destroys what is left, sets with members included.
            auto& kept = store.createSet()->get();
            b.join(&kept);
        }
        CHECK(destroyed == 1);
        CHECK(budget.live() == 0);
    }
}

TEST_CASE("Waitables.handleNamesItsWaitable")
{
    // waitableAt returns the waitable a handle names, for the kind it was added as.
    auto budget = HandleBudget { 16 };
    auto instances = InstanceTables { budget, 1 };
    auto const instance = instances.add();
    auto waitable = TestWaitable {};
    auto const index = instances[instance].handles.add(
        WaitableEntry { .kind = WaitableKind::Subtask, .waitable = &waitable });
    REQUIRE(index.has_value());
    auto const found = waitableAt(instances, instance, *index, WaitableKind::Subtask);
    REQUIRE(found.has_value());
    CHECK(*found == &waitable);
    CHECK(waitableAt(instances, instance, *index, WaitableKind::ReadableFuture).error().code
          == TrapCode::WrongHandleType);
}

TEST_CASE("Waitables.millionMembersStayLogarithmic", "[memory]")
{
    // Section B Review Focus 4: a hostile guest's waitable sets stay sub-quadratic. Joining, leaving,
    // becoming pending and delivering each compare O(log n) keys: at 200 000 members, at most 40 per
    // operation (log2 of 200 000 is under 18).
    constexpr auto Members = std::size_t { 200'000 };
    auto set = WaitableSet {};
    auto members = std::vector<std::unique_ptr<TestWaitable>> {};
    members.reserve(Members);
    auto operations = uint64_t { 0 };
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, Members))
    {
        members.push_back(std::make_unique<TestWaitable>());
        members.back()->join(&set);
        ++operations;
    }
    // Every other member pending, so the index is as large as a guest can make half the set.
    for (auto const index: std::views::iota(std::size_t { 0 }, Members / 2))
    {
        members[2 * index]->setPendingEvent([] { return subtaskEvent(1); });
        ++operations;
    }
    // Alternating set and take of the member that joined last: the far end of the index each time.
    auto& last = *members.back();
    for ([[maybe_unused]] auto const round: std::views::iota(std::size_t { 0 }, Members))
    {
        last.setPendingEvent([] { return subtaskEvent(2); });
        CHECK(last.takePendingEvent() == subtaskEvent(2));
        operations += 2;
    }
    // A leaving and rejoining pending member, at the front of the join order.
    for ([[maybe_unused]] auto const round: std::views::iota(std::size_t { 0 }, Members / 4))
    {
        members.front()->join(&set);
        operations += 1;
    }
    // Delivering every pending event in join order.
    auto delivered = std::size_t { 0 };
    while (set.hasPendingEvent())
    {
        (void) set.takePendingEvent();
        ++delivered;
        ++operations;
    }
    CHECK(delivered == Members / 2);
    for (auto& member: members)
    {
        member->join(nullptr);
        ++operations;
    }
    CHECK(set.members() == 0);
    INFO("comparisons " << set.comparisons() << " for " << operations << " operations");
    CHECK(set.comparisons() <= 40 * operations);
}
