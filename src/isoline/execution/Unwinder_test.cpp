// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

// The compiled unwinder on synthetic site tables and a hand-built frame-pointer chain (P5b D15): the items it
// counts, the frames it releases, the instance it matches each frame's clauses through, what a Discarded site
// is to it, and an interrupt during an unwinding. No code is generated or executed.

using isoline::binary::CatchKind;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::ModuleBuilder;
using isoline::compiler::CompiledCode;
using isoline::compiler::ExecutionState;
using isoline::compiler::InstanceContext;
using isoline::compiler::ResumeTarget;
using isoline::compiler::SiteKind;
using isoline::compiler::machine::Architecture;
using isoline::execution::CompiledCodeIndex;
using isoline::execution::testing::FrameChain;
using isoline::execution::testing::SyntheticBodyBytes;
using isoline::execution::testing::SyntheticClause;
using isoline::execution::testing::syntheticCode;
using isoline::execution::testing::SyntheticFrame;
using isoline::execution::testing::syntheticPadOffset;
using isoline::execution::testing::syntheticSiteOffset;
using isoline::execution::testing::SyntheticTry;
using isoline::runtime::Abrupt;
using isoline::runtime::ExnAddr;
using isoline::runtime::PollSite;
using isoline::runtime::RawValue;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::TagAddr;
using isoline::runtime::Thrown;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::UnwindPollItems;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace
{

/// What an unwinding ended with.
using Unwound = std::expected<ResumeTarget, Abrupt>;

/// Where the synthetic code of the tests is "sealed": made-up addresses, never dereferenced.
constexpr auto FirstBase = std::uintptr_t { 0x1000'0000 };
constexpr auto SecondBase = std::uintptr_t { 0x2000'0000 };

/// The call depth an unwinding starts from, so that its releases show.
constexpr auto StartDepth = uint32_t { 1'000 };

/// Every architecture: the chain is laid out as each target lays a frame out.
[[nodiscard]] Architecture eachArchitecture()
{
    return GENERATE(Architecture::X64, Architecture::Arm64);
}

/// A store observed by a PollCounter, inside an invocation, its budget settled, with two tags of no params.
struct Fixture
{
    explicit Fixture(StoreLimits limits = {}):
        store { limits, isoline::runtime::StoreServices { .allocator = allocator, .pollObserver = &polls } },
        invocation { store },
        gate { store },
        tags { addTag(store), addTag(store) }
    {
        state.callDepthLeft = StartDepth;
    }

    /// Charges every frame of @p frames, as their prologues did: its stack values and a call of depth.
    void charge(std::vector<SyntheticFrame> const& frames)
    {
        for (auto const& frame: frames)
            REQUIRE(store.chargeFrame(frame.frameCost).has_value());
        state.callDepthLeft -= static_cast<uint32_t>(frames.size());
    }

    /// An exception of tag @p tag.
    [[nodiscard]] ExnAddr exceptionOf(TagAddr tag)
    {
        auto const exception = store.addException(tag, {});
        REQUIRE(exception.has_value());
        return *exception;
    }

    isoline::runtime::HeapMemoryAllocator allocator;
    PollCounter polls;
    Store store;
    isoline::runtime::InvocationScope invocation;
    isoline::runtime::PollGate gate;
    std::array<TagAddr, 2> tags;
    ExecutionState state {};

  private:
    [[nodiscard]] static TagAddr addTag(Store& store)
    {
        return store.addTag(store.internType(isoline::binary::FuncType {})).value();
    }
};

/// One module's synthetic code, sealed at @p base, its frames linked into a chain: frame i stopped at its
/// site, each frame's caller the next, the last one's an entry adapter. Every frame's context is @p context.
struct Linked
{
    CompiledCode code;       ///< The module's code.
    std::uintptr_t base = 0; ///< Where it is sealed.
    FrameChain chain;        ///< Its frames.
};

/// Links @p frames, of one module sealed at @p base, as one invocation's chain, with @p context in every
/// frame; and points @p state's exit at the newest frame.
[[nodiscard]] Linked link(Architecture architecture,
                          std::vector<SyntheticFrame> const& frames,
                          std::uintptr_t base,
                          InstanceContext const* context,
                          ExecutionState& state)
{
    auto linked = Linked { .code = syntheticCode(architecture, frames),
                           .base = base,
                           .chain = FrameChain { architecture, frames.size() } };
    auto const count = frames.size();
    for (auto const frame: std::views::iota(std::size_t { 0 }, count))
    {
        auto const caller = frame + 1;
        if (caller < count)
            linked.chain.link(frame,
                              linked.chain.framePointer(caller),
                              base + syntheticSiteOffset(static_cast<uint32_t>(caller)));
        else
            linked.chain.link(
                frame, 0x10, base + isoline::execution::testing::syntheticAdapterReturnOffset(linked.code));
        linked.chain.setContext(frame, context);
    }
    state.exitFramePointer = linked.chain.framePointer(0);
    state.exitReturnAddress = base + syntheticSiteOffset(0);
    return linked;
}

/// What an unwinding does at one frame it reaches.
enum class FramePassage : uint8_t
{
    Leaves,  ///< No clause of it catches: the frame ends.
    Catches, ///< Its outermost try_table's last clause catches: the frame stays.
};

/// The items an unwinding counts in @p frame when it reaches it: every label, every clause, and the frame
/// itself where it @p passage Leaves it; every label and clause where it Catches there.
[[nodiscard]] uint64_t itemsOf(SyntheticFrame const& frame, FramePassage passage)
{
    auto clauses = uint64_t { 0 };
    for (auto const& tried: frame.tries)
        clauses += tried.clauses.size();
    return uint64_t { frame.labelDepth } + clauses + (passage == FramePassage::Leaves ? 1U : 0U);
}

/// How an unwinding of the matching shapes ends.
enum class Ending : uint8_t
{
    Uncaught, ///< No clause catches it.
    Caught,   ///< The outermost frame's catch_all, around its every try_table, catches it.
};

/// The frames of the shape @p depth, @p handlers, @p ending, @p pad: frame 0 throws inside @p pad blocks,
/// frame i + 1 calls frame i; each in @p handlers try_tables of one catch of tag 1, never thrown; the
/// outermost in a try_table of a catch_all around them where @p ending is Caught.
[[nodiscard]] std::vector<SyntheticFrame> shapeFrames(uint32_t depth,
                                                      uint32_t handlers,
                                                      Ending ending,
                                                      uint32_t pad)
{
    auto frames = std::vector<SyntheticFrame> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, depth + 1))
    {
        auto frame = SyntheticFrame { .kind = index == 0 ? SiteKind::Throw : SiteKind::Call, .frameCost = 3 };
        auto const wrapped = ending == Ending::Caught && index == depth ? 1U : 0U;
        if (wrapped != 0)
            frame.tries.push_back(SyntheticTry {
                .labelDepth = 1, .clauses = { SyntheticClause { .kind = CatchKind::CatchAll } } });
        for (auto const level: std::views::iota(uint32_t { 1 }, handlers + 1))
            frame.tries.push_back(
                SyntheticTry { .labelDepth = wrapped + level,
                               .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 1 } } });
        frame.labelDepth = wrapped + handlers + (index == 0 ? pad : 0U);
        frames.push_back(std::move(frame));
    }
    return frames;
}

/// A try_table of no result with @p clauses, as its immediate spells them, each to label 0.
[[nodiscard]] Bytes tryTable(std::vector<SyntheticClause> const& clauses)
{
    auto bytes = Bytes { 0x1F, 0x40 };
    bytes = code({ bytes, encodeU32(static_cast<uint32_t>(clauses.size())) });
    for (auto const& clause: clauses)
    {
        bytes.push_back(static_cast<uint8_t>(clause.kind));
        if (isoline::binary::catchesByTag(clause.kind))
            bytes = code({ bytes, encodeU32(clause.tag) });
        bytes = code({ bytes, encodeU32(0) });
    }
    return bytes;
}

/// The module of the shape shapeFrames() describes, for the fast interpreter: tag 0 of [i32], thrown with 5,
/// and tag 1 of []; function i of the frames' frame i.
[[nodiscard]] ModuleBuilder shapeModule(std::vector<SyntheticFrame> const& frames, uint32_t pad)
{
    auto module = ModuleBuilder {};
    module.type(isoline::binary::FuncType {});
    module.type(isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} });
    module.tag(1);
    module.tag(0);
    for (auto const [index, frame]: core::views::enumerate(frames))
    {
        auto body = Bytes {};
        for (auto const& tried: frame.tries)
            body = code({ body, tryTable(tried.clauses) });
        auto inner = index == 0 ? code({ i32Const(5), { 0x08, 0x00 } }) // throw 0
                                : isoline::binary::testing::call(static_cast<uint32_t>(index - 1));
        auto const blocks = index == 0 ? pad : 0U;
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, blocks))
            body.insert(body.end(), { 0x02, 0x40 });
        body = code({ body, inner });
        body.insert(body.end(), blocks + frame.tries.size(), 0x0B);
        module.function(0, {}, body);
    }
    return module;
}

/// The Unwind polls the fast interpreter takes for @p frames, of @p pad, called from its outermost frame.
[[nodiscard]] uint64_t interpreterUnwindPolls(std::vector<SyntheticFrame> const& frames, uint32_t pad)
{
    auto counter = PollCounter {};
    auto const engine =
        isoline::interpreter::testing::interpreterUnder(isoline::interpreter::availableDispatches().front());
    auto harness =
        isoline::interpreter::testing::Harness { shapeModule(frames, pad), engine, StoreLimits {}, &counter };
    [[maybe_unused]] auto const outcome = harness.outcome(static_cast<uint32_t>(frames.size() - 1), {});
    return counter.count(PollSite::Unwind);
}

/// What the compiled unwinder does with @p frames, linked on @p architecture: its outcome and its Unwind
/// polls.
struct CompiledRun
{
    Unwound unwound {}; ///< How the unwinding ended.
    uint64_t polls = 0; ///< The Unwind polls it took.
};

[[nodiscard]] CompiledRun compiledUnwind(Architecture architecture, std::vector<SyntheticFrame> const& frames)
{
    auto fixture = Fixture {};
    fixture.charge(frames);
    auto const tags = fixture.tags;
    auto const context = InstanceContext { .tags = tags.data() };
    auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
    auto index = CompiledCodeIndex {};
    index.add(linked.code, linked.base);
    auto const exception = fixture.exceptionOf(tags[0]);
    auto unwound = isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
    return CompiledRun { .unwound = unwound, .polls = fixture.polls.count(PollSite::Unwind) };
}

} // namespace

TEST_CASE("Unwind.countsItemsAsTheInterpreter")
{
    // Depths 0 to 200, each frame in 0 or 2 try_tables whose clause does not match, uncaught or caught by a
    // catch_all around the outermost frame's: the thrower's blocks pad each unwinding's items to a multiple
    // of UnwindPollItems, and one fewer. The fast interpreter's Unwind polls on the matching module take one
    // poll more at the multiple than one below it, so its items are exactly the multiple; the compiled
    // unwinder's polls on the synthetic tables of the shape must be the same at both.
    for (auto const depth: std::views::iota(uint32_t { 0 }, uint32_t { 201 }))
    {
        for (auto const handlers: { uint32_t { 0 }, uint32_t { 2 } })
        {
            for (auto const ending: { Ending::Uncaught, Ending::Caught })
            {
                INFO("depth " << depth << ", " << handlers << " handlers, "
                              << (ending == Ending::Caught ? "caught" : "uncaught"));
                auto const unpadded = shapeFrames(depth, handlers, ending, 0);
                auto items = uint64_t { 0 };
                for (auto const [index, frame]: core::views::enumerate(unpadded))
                    items += itemsOf(frame,
                                     ending == Ending::Caught && static_cast<uint32_t>(index) == depth
                                         ? FramePassage::Catches
                                         : FramePassage::Leaves);
                auto const polls = (items / UnwindPollItems) + 1;
                auto const pad = static_cast<uint32_t>((polls * UnwindPollItems) - items);
                for (auto const& [padding, expected]:
                     { std::pair { pad, polls }, std::pair { pad - 1, polls - 1 } })
                {
                    INFO("padded by " << padding);
                    auto const frames = shapeFrames(depth, handlers, ending, padding);
                    REQUIRE(interpreterUnwindPolls(frames, padding) == expected);
                    // The interpreter's count once, the chain laid out as each target lays a frame out.
                    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
                    {
                        INFO("architecture " << static_cast<int>(architecture));
                        auto const compiled = compiledUnwind(architecture, frames);
                        CHECK(compiled.polls == expected);
                        if (ending == Ending::Uncaught)
                        {
                            REQUIRE_FALSE(compiled.unwound.has_value());
                            CHECK(std::holds_alternative<Thrown>(compiled.unwound.error()));
                        }
                        else
                        {
                            REQUIRE(compiled.unwound.has_value());
                            CHECK(compiled.unwound->logicalFrames == depth);
                            CHECK(compiled.unwound->physicalFrames == depth);
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("Unwind.releasesEveryLogicalFrame")
{
    // Five frames of distinct stack charges, each charged and counted in the call depth: an uncaught
    // unwinding gives every frame's charge and depth back, as the interpreter's leaveFrame() does; one caught
    // in the fourth frame gives back the three frames it leaves, and the catching frame keeps its own.
    auto const architecture = eachArchitecture();
    auto frames = std::vector<SyntheticFrame> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
        frames.push_back(SyntheticFrame { .kind = index == 0 ? SiteKind::Throw : SiteKind::Call,
                                          .labelDepth = index,
                                          .frameCost = uint64_t { 10 } << index });
    SECTION("uncaught: every frame")
    {
        auto fixture = Fixture {};
        fixture.charge(frames);
        auto const context = InstanceContext { .tags = fixture.tags.data() };
        auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        auto const unwound = isoline::execution::unwind(
            fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Thrown { .exception = 0 } });
        CHECK(fixture.store.chargedStackValues() == 0);
        CHECK(fixture.state.callDepthLeft == StartDepth);
    }
    SECTION("caught in the fourth frame: the three it leaves")
    {
        frames[3].tries.push_back(
            SyntheticTry { .labelDepth = 1, .clauses = { SyntheticClause { .kind = CatchKind::CatchAll } } });
        frames[3].labelDepth = 3;
        auto fixture = Fixture {};
        fixture.charge(frames);
        auto const context = InstanceContext { .tags = fixture.tags.data() };
        auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        auto const unwound = isoline::execution::unwind(
            fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
        REQUIRE(unwound.has_value());
        CHECK(unwound->logicalFrames == 3);
        CHECK(unwound->physicalFrames == 3);
        CHECK(unwound->framePointer == linked.chain.framePointer(3));
        CHECK(unwound->stackPointer == linked.chain.framePointer(3) - SyntheticBodyBytes);
        CHECK(unwound->landingPad == FirstBase + syntheticPadOffset(3, 0));
        CHECK(fixture.store.chargedStackValues() == frames[3].frameCost + frames[4].frameCost);
        CHECK(fixture.state.callDepthLeft == StartDepth - 2);
    }
}

TEST_CASE("Unwind.discardedSiteIsPhysicalOnly")
{
    // The thrower, a host tail call's Discarded frame in 6 labels and a try_table of a catch_all, and a
    // caller that catches with a catch_all. The Discarded frame is popped: one more physical frame, and no
    // label, no frame item, no release and no catch of it; the thrower's labels pad the items to one below
    // UnwindPollItems, so that one item of the Discarded frame counted would poll.
    auto const architecture = eachArchitecture();
    auto const catchAll =
        SyntheticTry { .labelDepth = 1, .clauses = { SyntheticClause { .kind = CatchKind::CatchAll } } };
    auto const callerItems = uint64_t { 2 }; // its try_table's label and its clause
    auto const throwerLabels = static_cast<uint32_t>(UnwindPollItems - callerItems - 2);
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw, .labelDepth = throwerLabels, .frameCost = 7 },
        { .kind = SiteKind::Discarded, .labelDepth = 6, .tries = { catchAll }, .frameCost = 100 },
        { .kind = SiteKind::Call, .labelDepth = 1, .tries = { catchAll }, .frameCost = 11 },
    };
    auto fixture = Fixture {};
    fixture.charge({ frames[0], frames[2] }); // the Discarded frame is no Wasm frame: nothing charged it
    auto const context = InstanceContext { .tags = fixture.tags.data() };
    auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
    auto index = CompiledCodeIndex {};
    index.add(linked.code, linked.base);
    auto const unwound = isoline::execution::unwind(
        fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
    REQUIRE(unwound.has_value());
    CHECK(unwound->physicalFrames == 2);
    CHECK(unwound->logicalFrames == 1);
    CHECK(unwound->framePointer == linked.chain.framePointer(2));
    CHECK(unwound->landingPad == FirstBase + syntheticPadOffset(2, 0));
    CHECK(fixture.polls.count(PollSite::Unwind) == 0);
    CHECK(fixture.store.chargedStackValues() == frames[2].frameCost);
    CHECK(fixture.state.callDepthLeft == StartDepth - 1);
}

TEST_CASE("Unwind.matchesTagsThroughEachFramesInstance")
{
    // Two frames of two modules' instances, whose tag index spaces name the store's two tags in opposite
    // orders; the exception is of the store's first tag. The thrower's catch of its tag 1 names the store's
    // second tag: no match, though the caller's instance's tag 1 would be the thrown one. The caller's catch
    // of its tag 0 names the store's second: no match, though the thrower's tag 0 would be; its next clause,
    // a catch of its tag 1, names the thrown tag and catches.
    auto const architecture = eachArchitecture();
    auto fixture = Fixture {};
    auto const throwerTags = std::array { fixture.tags[0], fixture.tags[1] };
    auto const callerTags = std::array { fixture.tags[1], fixture.tags[0] };
    auto const throwerContext = InstanceContext { .tags = throwerTags.data() };
    auto const callerContext = InstanceContext { .tags = callerTags.data() };
    auto const catchOf = [](uint32_t tag) {
        return SyntheticClause { .kind = CatchKind::Catch, .tag = tag };
    };
    auto const thrower = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1, .clauses = { catchOf(1) } } },
          .frameCost = 4 },
    };
    auto const caller = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Call,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1, .clauses = { catchOf(0), catchOf(1) } } },
          .frameCost = 9 },
    };
    auto callerLinked = link(architecture, caller, SecondBase, &callerContext, fixture.state);
    auto throwerLinked = link(architecture, thrower, FirstBase, &throwerContext, fixture.state);
    // The thrower's frame returns into the caller's site, the caller's into its adapter.
    throwerLinked.chain.link(0, callerLinked.chain.framePointer(0), SecondBase + syntheticSiteOffset(0));
    fixture.charge({ thrower[0], caller[0] });
    auto index = CompiledCodeIndex {};
    index.add(callerLinked.code, callerLinked.base);
    index.add(throwerLinked.code, throwerLinked.base);
    auto const unwound = isoline::execution::unwind(
        fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
    REQUIRE(unwound.has_value());
    CHECK(unwound->framePointer == callerLinked.chain.framePointer(0));
    CHECK(unwound->landingPad == SecondBase + syntheticPadOffset(0, 1));
    CHECK(unwound->logicalFrames == 1);
    CHECK(unwound->physicalFrames == 1);
    CHECK(fixture.store.chargedStackValues() == caller[0].frameCost);
}

TEST_CASE("Unwind.interruptDuringUnwindTraps")
{
    // An interrupted store: the unwinding's first Unwind poll, once its items reach UnwindPollItems in the
    // second frame, traps Interrupted, as the interpreter's does. The first frame was left and released; the
    // second, whose items the poll ended, was not. Below UnwindPollItems items no poll comes, and the
    // exception goes uncaught past the interrupt.
    auto const architecture = eachArchitecture();
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw, .labelDepth = 9, .frameCost = 5 },
        { .kind = SiteKind::Call, .labelDepth = static_cast<uint32_t>(UnwindPollItems), .frameCost = 6 },
        { .kind = SiteKind::Call, .labelDepth = 0, .frameCost = 7 },
    };
    SECTION("past UnwindPollItems: Interrupted")
    {
        auto fixture = Fixture {};
        fixture.charge(frames);
        auto const context = InstanceContext { .tags = fixture.tags.data() };
        auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        auto const exception = fixture.exceptionOf(fixture.tags[0]);
        fixture.store.interrupter()->interrupt();
        auto const unwound =
            isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Trap { TrapCode::Interrupted } });
        CHECK(fixture.polls.count(PollSite::Unwind) == 1);
        CHECK(fixture.store.chargedStackValues() == frames[1].frameCost + frames[2].frameCost);
        CHECK(fixture.state.callDepthLeft == StartDepth - 2);
    }
    SECTION("below UnwindPollItems: no poll, uncaught")
    {
        auto brief = frames;
        brief[1].labelDepth = 0;
        auto fixture = Fixture {};
        fixture.charge(brief);
        auto const context = InstanceContext { .tags = fixture.tags.data() };
        auto linked = link(architecture, brief, FirstBase, &context, fixture.state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        auto const exception = fixture.exceptionOf(fixture.tags[0]);
        fixture.store.interrupter()->interrupt();
        auto const unwound =
            isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Thrown { .exception = exception } });
        CHECK(fixture.polls.count(PollSite::Unwind) == 0);
        CHECK(fixture.store.chargedStackValues() == 0);
        CHECK(fixture.state.callDepthLeft == StartDepth);
    }
}

TEST_CASE("Unwind.interruptWhileMatchingTraps")
{
    // An interrupted store, its first Unwind poll inside a try_table of the thrower rather than after a
    // frame: the labels out to the try_table reach UnwindPollItems, or its clause, which does not match,
    // does. Either poll traps Interrupted before the clause catches or the frame is left: nothing released.
    auto const architecture = eachArchitecture();
    auto const labelsToTheClause = GENERATE(
        as<uint32_t> {}, static_cast<uint32_t>(UnwindPollItems), static_cast<uint32_t>(UnwindPollItems - 1));
    INFO(labelsToTheClause << " labels before the clause");
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw,
          .labelDepth = labelsToTheClause,
          .tries = { { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 1 } } } },
          .frameCost = 5 },
        { .kind = SiteKind::Call, .labelDepth = 0, .frameCost = 6 },
    };
    auto fixture = Fixture {};
    fixture.charge(frames);
    auto const context = InstanceContext { .tags = fixture.tags.data() };
    auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
    auto index = CompiledCodeIndex {};
    index.add(linked.code, linked.base);
    auto const exception = fixture.exceptionOf(fixture.tags[0]);
    fixture.store.interrupter()->interrupt();
    auto const unwound =
        isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
    REQUIRE_FALSE(unwound.has_value());
    CHECK(unwound.error() == Abrupt { Trap { TrapCode::Interrupted } });
    CHECK(fixture.polls.count(PollSite::Unwind) == 1);
    CHECK(fixture.store.chargedStackValues() == frames[0].frameCost + frames[1].frameCost);
    CHECK(fixture.state.callDepthLeft == StartDepth - 2);
}

TEST_CASE("Unwind.deliversTheCaughtValuesThroughTheScratch")
{
    // A clause that catches hands its label the payload and, for a _ref clause, the exnref: the unwinder
    // writes them to the host-call scratch before generated code resumes at the landing pad, which reads them
    // there (caughtValue, P5b D15): the payload one value per cell, as the stubs encode values, then the
    // exnref in the next cell; a catch_all_ref's exnref in the first. Every other cell keeps what it held,
    // and an exception no clause catches writes none.
    auto const architecture = eachArchitecture();
    auto const kind =
        GENERATE(CatchKind::Catch, CatchKind::CatchRef, CatchKind::CatchAll, CatchKind::CatchAllRef);
    INFO("clause kind " << static_cast<int>(kind));
    auto fixture = Fixture {};
    auto const pair = fixture.store.internType(isoline::binary::FuncType {
        .params = { isoline::binary::I32, isoline::binary::I64 }, .results = {} });
    auto const pairTag = fixture.store.addTag(pair).value();
    auto const tags = std::array { fixture.tags[0], fixture.tags[1], pairTag };
    auto const context = InstanceContext { .tags = tags.data() };
    auto const payload =
        std::vector<Value> { isoline::runtime::I32 { .bits = 7 }, isoline::runtime::I64 { .bits = 9 } };
    auto const exception = fixture.store.addException(pairTag, payload).value();
    auto const untouched = isoline::runtime::encodeValue(isoline::runtime::I64 { .bits = 0xDEAD });
    auto scratch = std::vector<RawValue>(4, untouched);
    fixture.state.hostScratch = scratch.data();
    fixture.state.hostScratchCapacity = static_cast<uint32_t>(scratch.size());
    auto const run = [&](uint32_t tag) {
        auto const frames = std::vector<SyntheticFrame> {
            { .kind = SiteKind::Throw,
              .labelDepth = 1,
              .tries = { { .labelDepth = 1, .clauses = { SyntheticClause { .kind = kind, .tag = tag } } } },
              .frameCost = 3 },
        };
        fixture.charge(frames);
        auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        return isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
    };
    SECTION("caught: the payload, then the exnref")
    {
        auto const unwound = run(2);
        REQUIRE(unwound.has_value());
        auto expected = std::vector<RawValue>(4, untouched);
        auto cell = std::size_t { 0 };
        if (isoline::binary::catchesByTag(kind))
            for (auto const& value: payload)
                expected[cell++] = isoline::runtime::encodeValue(value);
        if (isoline::binary::handsReference(kind))
            expected[cell] = isoline::runtime::encodeValue(
                isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Exn,
                                        .heap = { .kind = isoline::binary::AbstractHeapType::Exn },
                                        .address = exception });
        CHECK(scratch == expected);
    }
    // A catch_all catches every exception: only a clause by tag can miss it.
    if (isoline::binary::catchesByTag(kind))
    {
        SECTION("uncaught: nothing written")
        {
            auto const unwound = run(0);
            REQUIRE_FALSE(unwound.has_value());
            CHECK(scratch == std::vector<RawValue>(4, untouched));
        }
    }
}

TEST_CASE("Unwind.interruptOnEveryKindOfItemTraps")
{
    // An Unwind poll's trap ends the walk wherever the item that reaches UnwindPollItems lies: among a
    // try_table's labels, at one of its clauses, or at a frame of code without sites. The thrower's frame
    // is the one the poll ends in (none released) in the first two; in the third, the thrower was left and
    // released, and the frame without sites, whose item the poll ended, was not. Never past it: each would go
    // on to leave the exception uncaught.
    auto const architecture = eachArchitecture();
    auto const tryOfNoCatch =
        SyntheticTry { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 1 } } };
    auto const caller = SyntheticFrame { .kind = SiteKind::Call, .frameCost = 6 };
    auto const unwindLinked = [&](std::vector<SyntheticFrame> const& frames) {
        auto fixture = std::make_unique<Fixture>();
        fixture->charge(frames);
        auto const context = InstanceContext { .tags = fixture->tags.data() };
        auto linked = link(architecture, frames, FirstBase, &context, fixture->state);
        auto index = CompiledCodeIndex {};
        index.add(linked.code, linked.base);
        auto const exception = fixture->exceptionOf(fixture->tags[0]);
        fixture->store.interrupter()->interrupt();
        auto const unwound =
            isoline::execution::unwind(fixture->store, fixture->gate, fixture->state, index, exception);
        return std::pair { unwound, std::move(fixture) };
    };
    SECTION("among a try_table's labels")
    {
        // The handler's labels, from the site's depth to its own, are UnwindPollItems + 1 items.
        auto const frames = std::vector<SyntheticFrame> {
            { .kind = SiteKind::Throw,
              .labelDepth = static_cast<uint32_t>(UnwindPollItems) + 1,
              .tries = { tryOfNoCatch },
              .frameCost = 5 },
            caller,
        };
        auto const [unwound, fixture] = unwindLinked(frames);
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Trap { TrapCode::Interrupted } });
        CHECK(fixture->polls.count(PollSite::Unwind) == 1);
        CHECK(fixture->store.chargedStackValues() == frames[0].frameCost + frames[1].frameCost);
        CHECK(fixture->state.callDepthLeft == StartDepth - 2);
    }
    SECTION("at a clause")
    {
        // The labels are one item short of UnwindPollItems; the clause is the item that reaches it.
        auto const frames = std::vector<SyntheticFrame> {
            { .kind = SiteKind::Throw,
              .labelDepth = static_cast<uint32_t>(UnwindPollItems) - 1,
              .tries = { tryOfNoCatch },
              .frameCost = 5 },
            caller,
        };
        auto const [unwound, fixture] = unwindLinked(frames);
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Trap { TrapCode::Interrupted } });
        CHECK(fixture->polls.count(PollSite::Unwind) == 1);
        CHECK(fixture->store.chargedStackValues() == frames[0].frameCost + frames[1].frameCost);
        CHECK(fixture->state.callDepthLeft == StartDepth - 2);
    }
    SECTION("at a frame without sites")
    {
        // The thrower's labels and frame are two items short; the frame without sites is the item that
        // reaches it. The thrower's module and the outer one have sites; the middle one does not.
        constexpr auto ThirdBase = std::uintptr_t { 0x3000'0000 };
        auto fixture = Fixture {};
        auto const context = InstanceContext { .tags = fixture.tags.data() };
        auto const thrower =
            std::vector<SyntheticFrame> { { .kind = SiteKind::Throw,
                                            .labelDepth = static_cast<uint32_t>(UnwindPollItems) - 2,
                                            .frameCost = 5 } };
        auto const middle = std::vector<SyntheticFrame> { { .kind = SiteKind::Call, .frameCost = 20 } };
        auto const outer = std::vector<SyntheticFrame> { { .kind = SiteKind::Call, .frameCost = 9 } };
        auto const throwerCode = syntheticCode(architecture, thrower);
        auto const middleCode =
            isoline::execution::testing::withoutExceptionHandling(syntheticCode(architecture, middle));
        auto const outerCode = syntheticCode(architecture, outer);
        auto chain = FrameChain { architecture, 3 };
        chain.link(0, chain.framePointer(1), SecondBase + syntheticSiteOffset(0));
        chain.link(1, chain.framePointer(2), ThirdBase + syntheticSiteOffset(0));
        chain.link(2, 0x10, ThirdBase + isoline::execution::testing::syntheticAdapterReturnOffset(outerCode));
        chain.setContext(0, &context);
        chain.setContext(2, &context);
        fixture.state.exitFramePointer = chain.framePointer(0);
        fixture.state.exitReturnAddress = FirstBase + syntheticSiteOffset(0);
        fixture.charge({ thrower[0], middle[0], outer[0] });
        auto index = CompiledCodeIndex {};
        index.add(throwerCode, FirstBase);
        index.add(middleCode, SecondBase);
        index.add(outerCode, ThirdBase);
        auto const exception = fixture.exceptionOf(fixture.tags[0]);
        fixture.store.interrupter()->interrupt();
        auto const unwound =
            isoline::execution::unwind(fixture.store, fixture.gate, fixture.state, index, exception);
        REQUIRE_FALSE(unwound.has_value());
        CHECK(unwound.error() == Abrupt { Trap { TrapCode::Interrupted } });
        CHECK(fixture.polls.count(PollSite::Unwind) == 1);
        CHECK(fixture.store.chargedStackValues() == middle[0].frameCost + outer[0].frameCost);
        CHECK(fixture.state.callDepthLeft == StartDepth - 2);
    }
}

TEST_CASE("Unwind.leavesAFrameWithoutSitesAsAFrameWithoutHandlers")
{
    // A frame of code compiled without exception handling has no site table (P5b D15): an exception thrown
    // in another module's code unwinds through it as through a frame without handlers. It is a Wasm frame, so
    // it is left: its frame item counted, its depth and its stack charge given back, by its own function's
    // cost. Its context slot is never read: its code keeps none (here it holds 0, which a read would trip
    // on). The thrower's module and the catching module have sites; the middle one, stopped in its second
    // function, does not.
    auto const architecture = eachArchitecture();
    constexpr auto ThirdBase = std::uintptr_t { 0x3000'0000 };
    auto fixture = Fixture {};
    auto const context = InstanceContext { .tags = fixture.tags.data() };
    auto const thrower =
        std::vector<SyntheticFrame> { { .kind = SiteKind::Throw, .labelDepth = 2, .frameCost = 5 } };
    auto const middle =
        std::vector<SyntheticFrame> { { .kind = SiteKind::Call, .frameCost = 100 },
                                      { .kind = SiteKind::Call, .labelDepth = 4, .frameCost = 20 } };
    auto const outer = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Call,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 0 } } } },
          .frameCost = 9 },
    };
    auto const throwerCode = syntheticCode(architecture, thrower);
    auto const middleCode =
        isoline::execution::testing::withoutExceptionHandling(syntheticCode(architecture, middle));
    auto const outerCode = syntheticCode(architecture, outer);
    auto chain = FrameChain { architecture, 3 };
    chain.link(0, chain.framePointer(1), SecondBase + syntheticSiteOffset(1));
    chain.link(1, chain.framePointer(2), ThirdBase + syntheticSiteOffset(0));
    chain.link(2, 0x10, ThirdBase + isoline::execution::testing::syntheticAdapterReturnOffset(outerCode));
    chain.setContext(0, &context);
    chain.setContext(2, &context);
    fixture.state.exitFramePointer = chain.framePointer(0);
    fixture.state.exitReturnAddress = FirstBase + syntheticSiteOffset(0);
    fixture.charge({ thrower[0], middle[1], outer[0] });
    auto index = CompiledCodeIndex {};
    index.add(throwerCode, FirstBase);
    index.add(middleCode, SecondBase);
    index.add(outerCode, ThirdBase);
    auto const unwound = isoline::execution::unwind(
        fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
    REQUIRE(unwound.has_value());
    CHECK(unwound->framePointer == chain.framePointer(2));
    CHECK(unwound->landingPad == ThirdBase + syntheticPadOffset(0, 0));
    CHECK(unwound->logicalFrames == 2);
    CHECK(unwound->physicalFrames == 2);
    CHECK(fixture.store.chargedStackValues() == outer[0].frameCost);
    CHECK(fixture.state.callDepthLeft == StartDepth - 1);
}

// The contract checks: each ends the process on purpose, so the unit run skips them and CTest runs each alone
// (tests/CMakeLists.txt).

TEST_CASE("Contract.Unwind.contextSlotOnlyWhereTheCodeKeepsIt", "[.contract]")
{
    // A clause that catches by tag is matched through its frame's instance, read from the frame's context
    // slot; code that does not reload its context has no such slot there, but a saved register.
    isoline::runtime::testing::endAtContractViolation();
    auto const architecture = Architecture::X64;
    auto fixture = Fixture {};
    auto const context = InstanceContext { .tags = fixture.tags.data() };
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 0 } } } },
          .frameCost = 1 },
    };
    fixture.charge(frames);
    auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
    linked.code.contextReload = isoline::compiler::machine::ContextReload::None;
    auto index = CompiledCodeIndex {};
    index.add(linked.code, linked.base);
    std::ignore = isoline::execution::unwind(
        fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
    FAIL("SURVIVED: a context slot read from code that keeps none");
}

TEST_CASE("Contract.Unwind.landingPadWithinItsSite", "[.contract]")
{
    // A catching clause resumes at a pad of its own site: one per clause along the site's handler chain
    // (ExceptionSite::landingPadCount), never a pad of the next site in the table.
    isoline::runtime::testing::endAtContractViolation();
    auto const architecture = Architecture::X64;
    auto fixture = Fixture {};
    auto const context = InstanceContext { .tags = fixture.tags.data() };
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::Catch, .tag = 0 } } } },
          .frameCost = 1 },
    };
    fixture.charge(frames);
    auto linked = link(architecture, frames, FirstBase, &context, fixture.state);
    REQUIRE(linked.code.exceptionSites.front().landingPadCount == 1);
    linked.code.exceptionSites.front().landingPadCount = 0;
    auto index = CompiledCodeIndex {};
    index.add(linked.code, linked.base);
    std::ignore = isoline::execution::unwind(
        fixture.store, fixture.gate, fixture.state, index, fixture.exceptionOf(fixture.tags[0]));
    FAIL("SURVIVED: a landing pad past its site's own");
}
