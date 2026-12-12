// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

// The compiled exception roots (P5b D16) on synthetic stack maps and a hand-built frame-pointer chain: every
// root cell of every frame of the invocation, dead ones included, and nothing past its entry adapter. Each
// invocation's roots are appended only while it is the innermost (an outer one's, under a nested one, is an
// invariant violation).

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
using isoline::runtime::ExceptionRoots;
using isoline::runtime::ExnAddr;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::Value;

namespace
{

/// The root cell every synthetic frame of these tests keeps, below its frame pointer on both targets.
constexpr auto RootSlot = int32_t { -32 };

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

/// What @p roots appends.
[[nodiscard]] ExceptionRoots rootsOf(CompiledRoots const& roots)
{
    auto appended = ExceptionRoots {};
    roots.appendExceptionRoots(appended);
    return appended;
}

/// The values of @p roots' ranges, in order.
[[nodiscard]] std::vector<Value> valuesOf(ExceptionRoots const& roots)
{
    auto values = std::vector<Value> {};
    for (auto const range: roots.ranges)
        values.insert(values.end(), range.begin(), range.end());
    return values;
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
    auto const invocations = uint32_t { 1 };
    auto const roots = CompiledRoots { index, state, invocations };
    auto const appended = rootsOf(roots);
    CHECK(valuesOf(appended) == std::vector<Value> { exnref(held), null });
    CHECK(appended.opaqueItems == 4);
    auto const registration = isoline::runtime::ExceptionRootsRegistration { fixture.store, roots };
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
    auto invocations = uint32_t { 1 };
    auto const roots = CompiledRoots { index, state, invocations };
    state.exitFramePointer = chain.framePointer(1);
    state.exitReturnAddress = OuterBase + syntheticSiteOffset(0);
    auto const outer = rootsOf(roots);
    CHECK(valuesOf(outer) == std::vector<Value> { exnref(outerException) });
    CHECK(outer.opaqueItems == 5);
    {
        // The nested invocation, counted before its roots are made, as the executor's enter() does.
        auto const nested = isoline::execution::ExitFrameScope { state };
        ++invocations;
        auto const nestedRoots = CompiledRoots { index, state, invocations };
        state.exitFramePointer = chain.framePointer(0);
        state.exitReturnAddress = InnerBase + syntheticSiteOffset(0);
        auto const inner = rootsOf(nestedRoots);
        CHECK(valuesOf(inner) == std::vector<Value> { exnref(innerException) });
        CHECK(inner.opaqueItems == 3);
        --invocations;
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
    auto const invocations = uint32_t { 1 };
    auto const roots = CompiledRoots { index, state, invocations };
    auto const appended = rootsOf(roots);
    CHECK(valuesOf(appended) == std::vector<Value> { exnref(held) });
    CHECK(appended.opaqueItems == 2);
}

TEST_CASE("Contract.CompiledRoots.appendedOnlyWhileInnermost", "[.contract]")
{
    // An outer invocation's roots appended while a nested one is in progress would walk the nested one's
    // frames from its exit frame: its roots counted twice, the outer's never.
    isoline::runtime::testing::endAtContractViolation();
    auto const index = CompiledCodeIndex {};
    auto const state = ExecutionState {};
    auto invocations = uint32_t { 1 };
    auto const outer = CompiledRoots { index, state, invocations };
    ++invocations;
    std::ignore = rootsOf(outer);
    FAIL("SURVIVED");
}
