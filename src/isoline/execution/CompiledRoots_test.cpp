// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <tuple>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

// The compiled roots (P5b D16, a garbagecollection::IRootSource since P20) on synthetic stack maps and a
// hand-built frame-pointer chain: every root cell of every frame of the invocation, dead ones included, and
// nothing past its entry adapter. Each invocation's roots walk from the exit frame it parked on its stack
// while it waits in a host call that may yield, and from the execution state's otherwise, only while it is
// the innermost (an outer one's, under a nested one and with no exit frame parked, is an invariant
// violation).

using isoline::compiler::ExecutionState;
using isoline::compiler::SiteKind;
using isoline::compiler::machine::Architecture;
using isoline::execution::CompiledCodeIndex;
using isoline::execution::CompiledRoots;
using isoline::execution::encodeReferenceWord;
using isoline::execution::testing::FrameChain;
using isoline::execution::testing::syntheticAdapterReturnOffset;
using isoline::execution::testing::syntheticCode;
using isoline::execution::testing::SyntheticFrame;
using isoline::execution::testing::syntheticSiteOffset;
using isoline::runtime::ExitFrame;
using isoline::runtime::ExnAddr;
using isoline::runtime::NativeStackState;
using isoline::runtime::ParkedExit;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::Value;

namespace
{

/// The root cell every synthetic frame of these tests keeps, below its frame pointer on both targets.
constexpr auto RootSlot = int32_t { -32 };

/// A stack with @p entries compiled invocations in progress on it, and no exit frame parked.
[[nodiscard]] NativeStackState stackOf(uint32_t entries)
{
    return NativeStackState { .entries = entries };
}

/// The exnref of @p exception.
[[nodiscard]] Ref exnref(ExnAddr exception)
{
    return Ref { .kind = RefKind::Exn,
                 .heap = { .kind = isoline::binary::AbstractHeapType::Exn },
                 .address = exception };
}

/// A store of @p maxExceptions live exceptions, inside an invocation, with a tag of no params.
struct Fixture
{
    explicit Fixture(uint32_t maxExceptions):
        store { limitsOf(maxExceptions), isoline::runtime::StoreServices { .allocator = allocator } },
        invocation { store },
        tag { store.addTag(store.internType(isoline::binary::FuncType {})).value() }
    {
    }

    /// An exception of the tag.
    [[nodiscard]] ExnAddr exception()
    {
        auto const allocated = store.addException(tag, {});
        REQUIRE(allocated.has_value());
        return *allocated;
    }

    isoline::runtime::HeapMemoryAllocator allocator;
    Store store;
    isoline::runtime::InvocationScope invocation;
    isoline::runtime::TagAddr tag;

  private:
    [[nodiscard]] static StoreLimits limitsOf(uint32_t maxExceptions)
    {
        auto limits = StoreLimits {};
        limits.maxExceptions = maxExceptions;
        return limits;
    }
};

/// A collection's poll that never stops it.
class NeverStops final: public isoline::garbagecollection::ICollectionPoll
{
  public:
    [[nodiscard]] std::expected<void, isoline::garbagecollection::CollectionStop> poll() override
    {
        return {};
    }
};

/// A tracer that records every exception a root reaches; compiled code holds no GC object to forward.
class ExceptionRecorder final: public isoline::garbagecollection::IRootTracer
{
  public:
    [[nodiscard]] isoline::garbagecollection::HeapOffset forward(
        isoline::garbagecollection::HeapOffset offset) noexcept override
    {
        return offset;
    }

    void reachException(uint32_t address) override { reached.emplace_back(exnref(address)); }

    std::vector<Value> reached; ///< The exnrefs reached, in order.
};

/// What a walk of @p roots visits.
struct VisitedRoots
{
    std::vector<Value> reached; ///< The exnrefs its cells hold, in order; a null reaches nothing.
    uint64_t logicalRoots = 0;  ///< Every root counted: each cell, and each opaque item.
};

/// Walks @p roots as a collection does, over an empty heap.
[[nodiscard]] VisitedRoots rootsOf(CompiledRoots& roots)
{
    auto memory = isoline::garbagecollection::HostHeapMemory {};
    auto heap = isoline::garbagecollection::Heap { memory, 4 * isoline::garbagecollection::MinimumHalfBytes };
    auto poll = NeverStops {};
    auto pacer = isoline::garbagecollection::CollectionPacer { poll };
    auto tracer = ExceptionRecorder {};
    auto visitor = isoline::garbagecollection::RootVisitor { heap, tracer, pacer };
    REQUIRE(roots.visitRoots(visitor) == isoline::garbagecollection::RootWalk::Continue);
    return VisitedRoots { .reached = std::move(tracer.reached), .logicalRoots = visitor.logicalRoots() };
}

/// The exnrefs @p roots' cells reached, in order.
[[nodiscard]] std::vector<Value> valuesOf(VisitedRoots const& roots)
{
    return roots.reached;
}

} // namespace

TEST_CASE("CompiledRoots.deadExnrefIsARoot")
{
    // A frame whose stack map lists two root cells, one holding the exnref of the second of two exceptions
    // and one a null exnref, and four opaque items. The map lists every exnref of the reference's root set,
    // dead ones included (D16): the cell is read whether or not the code reads it again. The roots are both
    // cells' values and the opaque count; with the arena full, the next allocation's sweep reclaims the
    // first exception, which nothing holds, keeps the second, and reuses the first's address.
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    constexpr auto Base = std::uintptr_t { 0x1000'0000 };
    auto fixture = Fixture { 2 };
    auto const unheld = fixture.exception();
    auto const held = fixture.exception();
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Call, .rootSlots = { RootSlot, RootSlot - 8 }, .opaqueCount = 4 },
    };
    auto const code = syntheticCode(architecture, frames);
    auto index = CompiledCodeIndex {};
    index.add(code, Base);
    auto chain = FrameChain { architecture, 1 };
    chain.link(0, 0x10, Base + syntheticAdapterReturnOffset(code));
    chain.setCell(0, RootSlot, encodeReferenceWord(exnref(held)));
    auto const null =
        Ref { .kind = RefKind::Null, .heap = { .kind = isoline::binary::AbstractHeapType::NoExn } };
    chain.setCell(0, RootSlot - 8, encodeReferenceWord(null));
    auto state = ExecutionState {};
    state.exitFramePointer = chain.framePointer(0);
    state.exitReturnAddress = Base + syntheticSiteOffset(0);
    auto const stack = stackOf(1);
    auto roots = CompiledRoots { index, state, stack };
    auto const appended = rootsOf(roots);
    CHECK(valuesOf(appended) == std::vector<Value> { exnref(held) }); // the null reaches nothing
    CHECK(appended.logicalRoots == 2 + 4);
    auto const registration =
        isoline::garbagecollection::RootSourceRegistration { fixture.store.rootSources(), roots };
    auto const next = fixture.store.addException(fixture.tag, {});
    REQUIRE(next.has_value());
    CHECK(*next == unheld);
    CHECK(fixture.store.isLiveException(held));
}

TEST_CASE("CompiledRoots.walksOnlyTheCurrentInvocation")
{
    // An outer invocation's frame of module A holds one exception's exnref and five opaque items; a nested
    // invocation's frame of module B, below it on the stack, holds another's and three, its record leading
    // on past B's entry adapter into A's frame. The nested invocation's roots are its own frame's only; once
    // the exit is the outer frame's again, the outer invocation's roots are that frame's.
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    constexpr auto OuterBase = std::uintptr_t { 0x1000'0000 };
    constexpr auto InnerBase = std::uintptr_t { 0x3000'0000 };
    auto fixture = Fixture { 4 };
    auto const outerException = fixture.exception();
    auto const innerException = fixture.exception();
    auto const outerCode = syntheticCode(
        architecture, std::vector<SyntheticFrame> { { .rootSlots = { RootSlot }, .opaqueCount = 5 } });
    auto const innerCode = syntheticCode(
        architecture, std::vector<SyntheticFrame> { { .rootSlots = { RootSlot }, .opaqueCount = 3 } });
    auto index = CompiledCodeIndex {};
    index.add(outerCode, OuterBase);
    index.add(innerCode, InnerBase);
    auto chain = FrameChain { architecture, 2 };
    chain.link(0, chain.framePointer(1), InnerBase + syntheticAdapterReturnOffset(innerCode));
    chain.link(1, 0x10, OuterBase + syntheticAdapterReturnOffset(outerCode));
    chain.setCell(0, RootSlot, encodeReferenceWord(exnref(innerException)));
    chain.setCell(1, RootSlot, encodeReferenceWord(exnref(outerException)));
    auto state = ExecutionState {};
    auto stack = stackOf(1);
    auto roots = CompiledRoots { index, state, stack };
    state.exitFramePointer = chain.framePointer(1);
    state.exitReturnAddress = OuterBase + syntheticSiteOffset(0);
    auto const outer = rootsOf(roots);
    CHECK(valuesOf(outer) == std::vector<Value> { exnref(outerException) });
    CHECK(outer.logicalRoots == 1 + 5);
    {
        // The nested invocation, counted before its roots are made, as the executor's enter() does, under the
        // outer one's host call, which parked the outer exit frame on the stack.
        auto const outerParked = ParkedExit { .exit = { .framePointer = state.exitFramePointer,
                                                        .returnAddress = state.exitReturnAddress },
                                              .depth = stack.entries,
                                              .outer = nullptr };
        stack.parked = &outerParked;
        auto const nested = isoline::execution::ExitFrameScope { state };
        ++stack.entries;
        auto nestedRoots = CompiledRoots { index, state, stack };
        state.exitFramePointer = chain.framePointer(0);
        state.exitReturnAddress = InnerBase + syntheticSiteOffset(0);
        auto const inner = rootsOf(nestedRoots);
        CHECK(valuesOf(inner) == std::vector<Value> { exnref(innerException) });
        CHECK(inner.logicalRoots == 1 + 3);
        // The outer invocation's roots, appended meanwhile, walk from the exit frame it parked: its own
        // frame, not the nested one's, whose exit frame the state's is. So do they with the nested one
        // waiting too, parked above it, the state's exit frame then another stack's.
        CHECK(valuesOf(rootsOf(roots)) == std::vector<Value> { exnref(outerException) });
        auto const innerParked = ParkedExit { .exit = { .framePointer = state.exitFramePointer,
                                                        .returnAddress = state.exitReturnAddress },
                                              .depth = stack.entries,
                                              .outer = &outerParked };
        stack.parked = &innerParked;
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        CHECK(valuesOf(rootsOf(roots)) == std::vector<Value> { exnref(outerException) });
        CHECK(valuesOf(rootsOf(nestedRoots)) == std::vector<Value> { exnref(innerException) });
        stack.parked = nullptr;
        --stack.entries;
    }
    CHECK(valuesOf(rootsOf(roots)) == std::vector<Value> { exnref(outerException) });
}

TEST_CASE("CompiledRoots.frameWithoutSitesHoldsNoRoot")
{
    // A frame of code compiled without exception handling has no site table, hence no stack map (P5b D15,
    // D16): it holds no exnref, since validation refuses the type without the feature, so it adds no root
    // and no opaque item, and the walk goes on to its caller. Here a frame with a root, called by such a
    // frame of another module.
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    constexpr auto InnerBase = std::uintptr_t { 0x1000'0000 };
    constexpr auto OuterBase = std::uintptr_t { 0x2000'0000 };
    auto fixture = Fixture { 1 };
    auto const held = fixture.exception();
    auto const inner = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Call, .rootSlots = { RootSlot }, .opaqueCount = 2 },
    };
    auto const outer = std::vector<SyntheticFrame> { { .kind = SiteKind::Call, .opaqueCount = 7 } };
    auto const innerCode = syntheticCode(architecture, inner);
    auto const outerCode =
        isoline::execution::testing::withoutExceptionHandling(syntheticCode(architecture, outer));
    auto index = CompiledCodeIndex {};
    index.add(innerCode, InnerBase);
    index.add(outerCode, OuterBase);
    auto chain = FrameChain { architecture, 2 };
    chain.link(0, chain.framePointer(1), OuterBase + syntheticSiteOffset(0));
    chain.link(1, 0x10, OuterBase + syntheticAdapterReturnOffset(outerCode));
    chain.setCell(0, RootSlot, encodeReferenceWord(exnref(held)));
    auto state = ExecutionState {};
    state.exitFramePointer = chain.framePointer(0);
    state.exitReturnAddress = InnerBase + syntheticSiteOffset(0);
    auto const stack = stackOf(1);
    auto roots = CompiledRoots { index, state, stack };
    auto const appended = rootsOf(roots);
    CHECK(valuesOf(appended) == std::vector<Value> { exnref(held) });
    CHECK(appended.logicalRoots == 1 + 2);
}

TEST_CASE("CompiledRoots.parkedInvocationWalksFromItsOwnExitFrame")
{
    // Two stacks' invocations, each with one frame holding one exception's exnref: the first waits in a host
    // call that may yield, its exit frame parked on its stack (runtime::ParkedExit), while the second runs
    // and its exit frame is the execution state's (P12 D6, #238). Each invocation's roots are its own
    // frame's: the waiting one's walked from its parked exit, never from the state's, which would read the
    // running one's frames for its own, and leave the waiting one's exception to the sweep. Once it runs
    // again, nothing parked, its roots walk from the state's exit frame, its own again.
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    constexpr auto WaitingBase = std::uintptr_t { 0x1000'0000 };
    constexpr auto RunningBase = std::uintptr_t { 0x3000'0000 };
    auto fixture = Fixture { 3 };
    auto const unheld = fixture.exception();
    auto const waitingException = fixture.exception();
    auto const runningException = fixture.exception();
    auto const waitingCode = syntheticCode(
        architecture, std::vector<SyntheticFrame> { { .rootSlots = { RootSlot }, .opaqueCount = 5 } });
    auto const runningCode = syntheticCode(
        architecture, std::vector<SyntheticFrame> { { .rootSlots = { RootSlot }, .opaqueCount = 3 } });
    auto index = CompiledCodeIndex {};
    index.add(waitingCode, WaitingBase);
    index.add(runningCode, RunningBase);
    // Each its own stack's: neither chain leads into the other.
    auto waitingChain = FrameChain { architecture, 1 };
    waitingChain.link(0, 0x10, WaitingBase + syntheticAdapterReturnOffset(waitingCode));
    waitingChain.setCell(0, RootSlot, encodeReferenceWord(exnref(waitingException)));
    auto runningChain = FrameChain { architecture, 1 };
    runningChain.link(0, 0x10, RunningBase + syntheticAdapterReturnOffset(runningCode));
    runningChain.setCell(0, RootSlot, encodeReferenceWord(exnref(runningException)));
    auto const waitingExit = ExitFrame { .framePointer = waitingChain.framePointer(0),
                                         .returnAddress = WaitingBase + syntheticSiteOffset(0) };
    auto state = ExecutionState {};
    state.exitFramePointer = runningChain.framePointer(0);
    state.exitReturnAddress = RunningBase + syntheticSiteOffset(0);
    auto waitingStack = stackOf(1);
    auto const runningStack = stackOf(1);
    auto waiting = CompiledRoots { index, state, waitingStack };
    auto running = CompiledRoots { index, state, runningStack };
    // Its host call parks the exit frame on its stack, as the CallHost stub's StackState does.
    auto const parked = ParkedExit { .exit = waitingExit, .depth = 1, .outer = nullptr };
    waitingStack.parked = &parked;
    auto const waitingRoots = rootsOf(waiting);
    CHECK(valuesOf(waitingRoots) == std::vector<Value> { exnref(waitingException) });
    CHECK(waitingRoots.logicalRoots == 1 + 5);
    CHECK(valuesOf(rootsOf(running)) == std::vector<Value> { exnref(runningException) });
    {
        // A sweep with both registered keeps both exceptions, and reuses the unheld one's address.
        auto const waitingRegistration =
            isoline::garbagecollection::RootSourceRegistration { fixture.store.rootSources(), waiting };
        auto const runningRegistration =
            isoline::garbagecollection::RootSourceRegistration { fixture.store.rootSources(), running };
        auto const next = fixture.store.addException(fixture.tag, {});
        REQUIRE(next.has_value());
        CHECK(*next == unheld);
        CHECK(fixture.store.isLiveException(waitingException));
        CHECK(fixture.store.isLiveException(runningException));
    }
    // Back from its host call, on its own stack: the state's exit frame is its own again.
    waitingStack.parked = nullptr;
    state.exitFramePointer = waitingExit.framePointer;
    state.exitReturnAddress = waitingExit.returnAddress;
    CHECK(valuesOf(rootsOf(waiting)) == std::vector<Value> { exnref(waitingException) });
}

TEST_CASE("Contract.CompiledRoots.appendedOnlyWhileInnermost", "[.contract]")
{
    // An outer invocation's roots appended while a nested one is in progress would walk the nested one's
    // frames from its exit frame: its roots counted twice, the outer's never.
    isoline::runtime::testing::endAtContractViolation();
    auto const index = CompiledCodeIndex {};
    auto const state = ExecutionState {};
    auto stack = stackOf(1);
    auto outer = CompiledRoots { index, state, stack };
    ++stack.entries;
    std::ignore = rootsOf(outer);
    FAIL("SURVIVED");
}
