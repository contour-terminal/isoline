// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <concepts>
#include <cstdint>
#include <expected>
#include <optional>
#include <tuple>
#include <type_traits>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::TableType;
using isoline::runtime::BudgetState;
using isoline::runtime::ExecutionContext;
using isoline::runtime::ExecutionContextSwitch;
using isoline::runtime::GrowthRecord;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::InvocationScope;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Refusal;
using isoline::runtime::RefusalScope;
using isoline::runtime::SharedInvocationScope;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;

namespace
{

/// A bare store and a fiber stack's context: no fiber runs, since the store's rules hold whoever switches.
struct ContextFixture
{
    explicit ContextFixture(StoreLimits limits = {}):
        store { limits, StoreServices { .allocator = allocator } },
        stack { stacks.stack(uint64_t { 64 } * 1024) },
        fiberContext { ExecutionContext::ofFiberStack(store, stack, std::nullopt) }
    {
    }

    HeapMemoryAllocator allocator;
    Store store;
    isoline::fiber::testing::SystemFiberStacks stacks;
    isoline::fiber::FiberStack stack;
    ExecutionContext fiberContext;
};

/// The trap @p outcome failed with, if any.
[[nodiscard]] std::optional<TrapCode> trapOf(std::expected<void, Trap> const& outcome)
{
    if (outcome)
        return std::nullopt;
    return outcome.error().code;
}

constexpr auto NullFunction = Ref { .kind = RefKind::Null, .heap = FuncRef.heap, .address = 0 };

/// Whether code outside the store may switch @p S's current context by hand, without a scope.
template <typename S>
concept SwitchesContextByHand = requires(S& store, ExecutionContext& context) {
    { store.switchExecutionContext(context) } -> std::same_as<ExecutionContext&>;
};

/// A store-shaped type whose switch is public: the concept's positive control.
struct PublicSwitch
{
    ExecutionContext& switchExecutionContext(ExecutionContext& next) noexcept { return next; }
};

} // namespace

TEST_CASE("ExecutionContext.switchIsReachableOnlyThroughTheScope")
{
    // Every switch onto a fiber's context carries the switching thread's floating-point scope (P12 D7), so
    // Store::switchExecutionContext() is private and ExecutionContextSwitch is the one way in.
    STATIC_CHECK(SwitchesContextByHand<PublicSwitch>);
    STATIC_CHECK_FALSE(SwitchesContextByHand<Store>);
    STATIC_CHECK(std::is_constructible_v<ExecutionContextSwitch, Store&, ExecutionContext&>);
}

TEST_CASE("ExecutionContext.storeStartsOnTheThreadContext")
{
    auto fixture = ContextFixture {};
    auto& store = fixture.store;
    CHECK(&store.executionContext() == &store.threadExecutionContext());
    CHECK_FALSE(store.executionContext().stackRange().has_value());
}

TEST_CASE("ExecutionContext.ofFiberStackTakesItsRange")
{
    // An Isoline-placed stack (the Switch backend's row), whatever the host's backend places: the range is
    // its usable part.
    auto stacks = isoline::fiber::testing::SystemFiberStacks { isoline::fiber::FiberBackend::Switch };
    auto const stack = stacks.stack(uint64_t { 64 } * 1024);
    REQUIRE(stack.placement() == isoline::fiber::StackPlacement::Isoline);
    auto allocator = HeapMemoryAllocator {};
    auto const store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const range = ExecutionContext::ofFiberStack(store, stack, std::nullopt).stackRange();
    REQUIRE(range.has_value());
    CHECK(range->lowest == stack.lowest());
    CHECK(range->top == stack.top());
    CHECK(range->contains(stack.lowest()));
    CHECK_FALSE(range->contains(stack.top()));
}

TEST_CASE("ExecutionContext.ofSystemPlacedStackHasNoRange")
{
    // A stack the OS places (WindowsFiber's CreateFiberEx) keeps its address to itself: the context has no
    // range, and the compiled engine asks the thread's stack bounds, which SwitchToFiber keeps the fiber's.
    auto stacks = isoline::fiber::testing::SystemFiberStacks { isoline::fiber::FiberBackend::WindowsFiber };
    auto const stack = stacks.stack(uint64_t { 64 } * 1024);
    REQUIRE(stack.placement() == isoline::fiber::StackPlacement::System);
    auto allocator = HeapMemoryAllocator {};
    auto const store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    CHECK_FALSE(ExecutionContext::ofFiberStack(store, stack, std::nullopt).stackRange().has_value());
}

TEST_CASE("ExecutionContext.nestingIsCountedPerStack")
{
    auto fixture = ContextFixture { StoreLimits { .maxNestedInvocations = 2 } };
    auto& store = fixture.store;
    auto const a = InvocationScope { store };
    auto const b = InvocationScope { store };
    CHECK_FALSE(store.checkInvocationNesting().has_value());
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        CHECK(&store.executionContext() == &fixture.fiberContext);
        CHECK(store.invocationDepth() == 0);
        CHECK(store.checkInvocationNesting().has_value());
        auto const c = InvocationScope { store };
        auto const d = InvocationScope { store };
        CHECK_FALSE(store.checkInvocationNesting().has_value());
        CHECK(store.used(Limit::NestedInvocations) == 2);
    }
    CHECK(&store.executionContext() == &store.threadExecutionContext());
    CHECK(store.invocationDepth() == 2);
}

TEST_CASE("ExecutionContext.nestingCapBoundsItsStackOnly")
{
    auto fixture = ContextFixture { StoreLimits { .maxNestedInvocations = 3 } };
    auto& store = fixture.store;
    auto capped = ExecutionContext::ofFiberStack(store, fixture.stack, 1);
    CHECK(capped.nestingCap() == 1U);
    CHECK_FALSE(store.threadExecutionContext().nestingCap().has_value());
    auto const a = InvocationScope { store };
    {
        auto const on = ExecutionContextSwitch { store, capped };
        CHECK(store.checkInvocationNesting().has_value());
        auto const b = InvocationScope { store };
        CHECK(trapOf(store.checkInvocationNesting()) == TrapCode::CallStackExhausted);
    }
    auto const c = InvocationScope { store };
    CHECK(store.checkInvocationNesting().has_value()); // The thread's own limit: 2 of 3.
}

TEST_CASE("ExecutionContext.storeFoldsItsLimitInWhenItMakesAContextCurrent")
{
    auto fixture = ContextFixture { StoreLimits { .maxNestedInvocations = 2 } };
    auto& store = fixture.store;
    // A context no store made current has no limit folded in yet: it admits nothing.
    auto roomy = ExecutionContext::ofFiberStack(store, fixture.stack, 5);
    CHECK_FALSE(roomy.admitsInvocation());
    CHECK(store.threadExecutionContext().admitsInvocation());
    // A fiber's invocations charge the running budget of the host entry that resumed it.
    auto const entry = InvocationScope { store };
    {
        auto const on = ExecutionContextSwitch { store, roomy };
        // Its cap of 5 is above the store's limit of 2: the store's holds.
        auto const a = InvocationScope { store };
        CHECK(roomy.admitsInvocation());
        auto const b = InvocationScope { store };
        CHECK_FALSE(roomy.admitsInvocation());
    }
}

TEST_CASE("ExecutionContext.fittedNestingFitsTheReserve")
{
    using isoline::runtime::ExecutionMode;
    using isoline::runtime::fittedNesting;
    using isoline::runtime::FittedNesting;
    using isoline::runtime::HopCost;
    constexpr auto Cost = HopCost { .bytesPerHop = 1000, .base = 4000 };
    struct Row
    {
        ExecutionMode mode;
        uint64_t reserve;
        uint32_t maxNestedCalls;
        uint32_t maxNestedInvocations;
        FittedNesting expected;
    };
    // Production fits the nesting to (reserve - base) / hop, within both limits; Deterministic never fits it,
    // and raises the host part to hold the limit instead.
    constexpr auto Rows = std::to_array<Row>({
        { ExecutionMode::Production, 14'000, 100, 100, { .nesting = 10, .hostBytes = 14'000 } },
        { ExecutionMode::Production, 14'000, 5, 100, { .nesting = 5, .hostBytes = 14'000 } },
        { ExecutionMode::Production, 14'000, 100, 3, { .nesting = 3, .hostBytes = 14'000 } },
        { ExecutionMode::Production, 3'000, 100, 100, { .nesting = 0, .hostBytes = 3'000 } },
        { ExecutionMode::Deterministic, 14'000, 100, 50, { .nesting = 50, .hostBytes = 54'000 } },
        { ExecutionMode::Deterministic, 100'000, 100, 50, { .nesting = 50, .hostBytes = 100'000 } },
    });
    for (auto const& row: Rows)
    {
        auto const fitted =
            fittedNesting(row.mode, row.reserve, row.maxNestedCalls, row.maxNestedInvocations, Cost);
        CHECK(fitted.nesting == row.expected.nesting);
        CHECK(fitted.hostBytes == row.expected.hostBytes);
    }
    auto const cost = isoline::runtime::buildHopCost();
    CHECK(cost.bytesPerHop > 0);
    CHECK(cost.base > 0);
}

TEST_CASE("ExecutionContext.stepsHaveOneBudgetPerOutermostHostEntry")
{
    auto fixture = ContextFixture {};
    auto& store = fixture.store;
    auto held = SharedInvocationScope { store }; // Depth 0 on the thread: the budget.
    REQUIRE(store.isStepBudgetRunning());
    REQUIRE(store.poll(PollSite::FunctionEntry));
    REQUIRE(store.poll(PollSite::FunctionEntry));
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        auto const c = InvocationScope { store };
        CHECK(store.used(Limit::Steps) == 2);
        REQUIRE(store.poll(PollSite::FunctionEntry));
    }
    CHECK(store.used(Limit::Steps) == 3);
}

TEST_CASE("ExecutionContext.sharedScopesAreLifoPerStack")
{
    auto fixture = ContextFixture {};
    auto& store = fixture.store;
    auto& thread = store.threadExecutionContext();
    auto onFiber = std::optional<SharedInvocationScope> {};
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        onFiber.emplace(store);
        CHECK(store.heldInvocationDepth() == 0U);
    }
    CHECK_FALSE(store.isInvocationHeld());
    {
        auto const onThread = SharedInvocationScope { store };
        CHECK(thread.heldInvocationDepth() == 0U);
    }
    CHECK_FALSE(thread.heldInvocationDepth().has_value());
    CHECK(fixture.fiberContext.heldInvocationDepth() == 0U);
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        onFiber.reset();
    }
    CHECK_FALSE(fixture.fiberContext.heldInvocationDepth().has_value());
}

TEST_CASE("ExecutionContext.growthRecordsArePerStack")
{
    auto fixture = ContextFixture { StoreLimits { .maxTableElements = 1 } };
    auto& store = fixture.store;
    auto const table =
        store.addTable(TableType { .element = FuncRef, .limits = { .min = 1, .max = 2 } }, NullFunction);
    REQUIRE(table.has_value());
    auto const threadScope = RefusalScope { store };
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        auto const fiberScope = RefusalScope { store };
        CHECK(store.growTable(*table, 1, NullFunction) == std::unexpected { Refusal::Limit });
        CHECK(fiberScope.record().table() == Refusal::Limit);
    }
    CHECK(threadScope.record() == GrowthRecord {});
    CHECK(store.growthRecord() == GrowthRecord {});
}

TEST_CASE("ExecutionContext.stackValuesAreStoreWide")
{
    auto fixture = ContextFixture {};
    auto& store = fixture.store;
    auto const held = SharedInvocationScope { store };
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        auto const c = InvocationScope { store };
        REQUIRE(store.chargeFrame(7));
    }
    CHECK(store.chargedStackValues() == 7);
    store.releaseFrame(7);
}

TEST_CASE("ExecutionContext.sweepRunsWithCompiledFramesOnAnotherStack")
{
    // One exception of room: the second allocation sweeps the first, unreachable, away; compiled frames
    // waiting on another stack hold no sweep off, since their roots walk from the exit frame their stack
    // parked (execution::CompiledRoots; P12 D6, #238). Here they register none: nothing holds the first.
    auto fixture = ContextFixture { StoreLimits { .maxExceptions = 1 } };
    auto& store = fixture.store;
    auto const tag = store.addTag(store.internType(FuncType {})).value();
    auto const held = SharedInvocationScope { store };
    REQUIRE(store.addException(tag, {}).has_value());
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        fixture.fiberContext.nativeStack().entries = 1; // As CompiledExecutor::enter() counts one.
    }
    CHECK(store.addException(tag, {}).has_value());
    {
        auto const on = ExecutionContextSwitch { store, fixture.fiberContext };
        fixture.fiberContext.nativeStack().entries = 0;
    }
}

// The contract checks: each ends the process on purpose, so the unit run skips them and CTest runs each alone
// (tests/CMakeLists.txt).

TEST_CASE("Contract.ExecutionContext.fiberInvocationNeedsARunningBudget", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto fixture = ContextFixture {};
    // The switch is held, never ended: the scope below ends the process first.
    auto heldSwitch = std::optional<ExecutionContextSwitch> {};
    heldSwitch.emplace(fixture.store, fixture.fiberContext);
    std::ignore = InvocationScope { fixture.store };
    FAIL("SURVIVED: an invocation on a fiber's context with no budget running");
}

TEST_CASE("Contract.ExecutionContext.switchRequiresASettledBudget", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto fixture = ContextFixture {};
    auto invocation = std::optional<InvocationScope> {};
    invocation.emplace(fixture.store);
    REQUIRE(invocation.has_value());
    auto gate = isoline::runtime::PollGate { fixture.store };
    std::ignore = gate.lend();
    REQUIRE(fixture.store.budgetState() != BudgetState::Settled);
    std::ignore = ExecutionContextSwitch { fixture.store, fixture.fiberContext };
    FAIL("SURVIVED: a switch with the budget lent");
}

TEST_CASE("Contract.ExecutionContext.resumeMidInvocationNeedsARunningBudget", "[.contract]")
{
    // The review's case: a host entry's budget took most of the steps and ended; a fiber suspended inside a
    // guest call is resumed outside any entry, where it would charge its steps to the finished one.
    isoline::runtime::testing::endAtContractViolation();
    auto fixture = ContextFixture {};
    // An invocation left in progress on the fiber's context, as a fiber suspended in it leaves one.
    auto invocation = std::optional<InvocationScope> {};
    {
        auto const held = SharedInvocationScope { fixture.store };
        auto const on = ExecutionContextSwitch { fixture.store, fixture.fiberContext };
        invocation.emplace(fixture.store);
    }
    REQUIRE_FALSE(fixture.store.isStepBudgetRunning());
    std::ignore = ExecutionContextSwitch { fixture.store, fixture.fiberContext };
    FAIL("SURVIVED: a fiber resumed mid-invocation with no budget running");
}

TEST_CASE("Contract.ExecutionContext.switchIntoAnotherStore", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto fixture = ContextFixture {};
    auto other = Store { StoreLimits {}, StoreServices { .allocator = fixture.allocator } };
    // The fiber's context belongs to the fixture's store, and holds an invocation in progress there: the
    // other store would count it as its own on the way out.
    auto invocation = std::optional<InvocationScope> {};
    {
        auto const held = SharedInvocationScope { fixture.store };
        auto const on = ExecutionContextSwitch { fixture.store, fixture.fiberContext };
        invocation.emplace(fixture.store);
    }
    std::ignore = ExecutionContextSwitch { other, fixture.fiberContext };
    FAIL("SURVIVED: a context switched into a store it does not belong to");
}

TEST_CASE("Contract.ExecutionContext.storeDestroyedWithAnInvocationOnAnotherStack", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto allocator = HeapMemoryAllocator {};
    auto stacks = isoline::fiber::testing::SystemFiberStacks {};
    auto const stack = stacks.stack(uint64_t { 64 } * 1024);
    auto store = std::optional<Store> {};
    store.emplace(StoreLimits {}, StoreServices { .allocator = allocator });
    auto fiberContext = ExecutionContext::ofFiberStack(*store, stack, std::nullopt);
    // An invocation left in progress on the fiber's context, as a fiber suspended in it leaves one.
    auto invocation = std::optional<InvocationScope> {};
    {
        auto const held = SharedInvocationScope { *store };
        auto const on = ExecutionContextSwitch { *store, fiberContext };
        invocation.emplace(*store);
    }
    store.reset();
    FAIL("SURVIVED: a store destroyed with an invocation in progress on another stack");
}
