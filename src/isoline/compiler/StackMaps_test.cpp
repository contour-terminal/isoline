// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <istream>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/StackMapBuilder.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>

using isoline::compiler::buildExceptionTables;
using isoline::compiler::CatchRecord;
using isoline::compiler::CompileLimits;
using isoline::compiler::ExceptionSite;
using isoline::compiler::ExceptionTables;
using isoline::compiler::findExceptionSite;
using isoline::compiler::FunctionSites;
using isoline::compiler::HandlerRecord;
using isoline::compiler::NoHandler;
using isoline::compiler::SiteFrame;
using isoline::compiler::SiteKind;
using isoline::compiler::siteKindRow;
using isoline::compiler::SiteKindTable;
using isoline::compiler::SiteRecord;
using isoline::compiler::StackMapEntry;

TEST_CASE("StackMaps.siteKindsNameTheirFrames")
{
    // A Discarded site is a native frame only (P5b D7, D15): popped, never counted, released or caught in; a
    // call's and a throw's frames are Wasm frames.
    auto names = std::set<std::string_view> {};
    for (auto const& row: SiteKindTable)
    {
        CHECK(&siteKindRow(row.kind) == &row);
        CHECK_FALSE(row.name.empty());
        names.insert(row.name);
    }
    CHECK(names.size() == SiteKindTable.size());
    CHECK(siteKindRow(SiteKind::Call).frame == SiteFrame::Logical);
    CHECK(siteKindRow(SiteKind::Throw).frame == SiteFrame::Logical);
    CHECK(siteKindRow(SiteKind::Discarded).frame == SiteFrame::Physical);
}

TEST_CASE("StackMaps.recordsDefaultToNothing")
{
    // A default site is a call outside every try_table, and a default handler the outermost: what the
    // unwinder reads as "no handler" is one sentinel, NoHandler.
    CHECK(ExceptionSite {}.innermostHandler == NoHandler);
    CHECK(ExceptionSite {}.kind == SiteKind::Call);
    CHECK(HandlerRecord {}.parent == NoHandler);
    CHECK(CatchRecord {}.kind == isoline::binary::CatchKind::Catch);
    CHECK(StackMapEntry {}
          == StackMapEntry { .codeOffset = 0, .firstSlot = 0, .slotCount = 0, .opaqueCount = 0 });
    CHECK_FALSE(ExceptionSite {} == ExceptionSite { .kind = SiteKind::Discarded });
    CHECK_FALSE(HandlerRecord {} == HandlerRecord { .clausesCount = 1 });
    CHECK_FALSE(CatchRecord {} == CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
}

namespace
{
/// The text of @p stream, read line by line: slurped through an istreambuf_iterator instead, GCC 14's
/// release build reports a potential null dereference of the stream buffer (-Werror=null-dereference).
/// @param stream The open stream.
/// @return Its text, each line ending in a line feed.
std::string textOf(std::istream& stream)
{
    auto text = std::string {};
    auto line = std::string {};
    while (std::getline(stream, line))
    {
        text += line;
        text += '\n';
    }
    return text;
}

/// Synthetic records of two functions, as their encodings might place them: a function's in-line sites, a
/// site of an out-of-line path past its body, the second function's sites between.
struct Synthetic
{
    std::vector<int32_t> slotsA = { -24, -32, -24 };
    std::vector<int32_t> slotsB = { -16 };
    std::vector<uint32_t> padsA = { 400, 416 };
    std::vector<HandlerRecord> handlersA = {
        HandlerRecord { .labelDepth = 1, .parent = NoHandler, .clausesBegin = 0, .clausesCount = 1 },
        HandlerRecord { .labelDepth = 3, .parent = 0, .clausesBegin = 1, .clausesCount = 1 },
    };
    std::vector<CatchRecord> catchesA = { CatchRecord { .kind = isoline::binary::CatchKind::Catch, .tag = 2 },
                                          CatchRecord { .kind = isoline::binary::CatchKind::CatchAll } };
    std::vector<SiteRecord> sitesA = {
        // An out-of-line path's call, past the function's body and the second function's sites.
        SiteRecord { .returnOffset = 900,
                     .labelDepth = 3,
                     .handler = 1,
                     .opaqueCount = 2,
                     .slots = slotsA,
                     .landingPads = padsA },
        SiteRecord { .returnOffset = 100, .opaqueCount = 5 },
        SiteRecord { .returnOffset = 200,
                     .kind = SiteKind::Throw,
                     .labelDepth = 1,
                     .handler = 0,
                     .opaqueCount = 1,
                     .slots = std::span { slotsA }.first(1),
                     .landingPads = std::span { padsA }.last(1) },
    };
    std::vector<SiteRecord> sitesB = {
        SiteRecord { .returnOffset = 600, .opaqueCount = 1, .slots = slotsB },
        // A host tail call's out-of-line call (P5b Decision D7): a native frame, whatever its record says.
        SiteRecord { .returnOffset = 500,
                     .kind = SiteKind::Discarded,
                     .labelDepth = 4,
                     .opaqueCount = 9,
                     .slots = slotsB,
                     .landingPads = padsA },
    };

    [[nodiscard]] std::vector<FunctionSites> functions() const
    {
        return { FunctionSites {
                     .codeIndex = 0, .handlers = handlersA, .catches = catchesA, .sites = sitesA },
                 FunctionSites { .codeIndex = 1, .sites = sitesB } };
    }
};

} // namespace

TEST_CASE("StackMaps.sortedAndDeterministic")
{
    // The records come out sorted by return address over the whole module, one map per site and so sorted by
    // codeOffset too, each index in bounds; and equal for equal input whatever order a function lists its
    // sites in and whatever the heap held (the two-process check, determinism-two-processes, digests every
    // record of compiled code: CodeDigest covers these sections).
    auto const synthetic = Synthetic {};
    auto const built = buildExceptionTables(synthetic.functions(), CompileLimits {});
    REQUIRE(built.has_value());
    auto const& tables = *built;
    REQUIRE(tables.exceptionSites.size() == 5);
    CHECK(std::ranges::is_sorted(tables.exceptionSites, std::ranges::less {}, &ExceptionSite::returnOffset));
    CHECK(std::ranges::adjacent_find(tables.exceptionSites, {}, &ExceptionSite::returnOffset)
          == tables.exceptionSites.end());
    REQUIRE(tables.stackMaps.size() == tables.exceptionSites.size());
    for (auto const& site: tables.exceptionSites)
    {
        REQUIRE(site.stackMap < tables.stackMaps.size());
        auto const& map = tables.stackMaps[site.stackMap];
        CHECK(map.codeOffset == site.returnOffset);
        CHECK(uint64_t { map.firstSlot } + map.slotCount <= tables.stackMapSlots.size());
        CHECK(site.firstLandingPad <= tables.landingPads.size());
        CHECK((site.innermostHandler == NoHandler || site.innermostHandler < tables.handlers.size()));
    }
    CHECK(std::ranges::is_sorted(tables.stackMaps, std::ranges::less {}, &StackMapEntry::codeOffset));
    // Every handler after its parent, its clauses in bounds.
    for (auto const [index, handler]: core::views::enumerate(tables.handlers))
    {
        CHECK((handler.parent == NoHandler || handler.parent < static_cast<uint32_t>(index)));
        CHECK(uint64_t { handler.clausesBegin } + handler.clausesCount <= tables.catches.size());
    }

    // Built again, every function's sites reversed and the heap stirred between: the same records.
    auto reversed = synthetic;
    std::ranges::reverse(reversed.sitesA);
    std::ranges::reverse(reversed.sitesB);
    auto stirred = std::vector<std::unique_ptr<std::byte[]>> {};
    for (auto const size: { 24, 1'000, 7, 4'096, 333 })
        stirred.push_back(std::make_unique<std::byte[]>(static_cast<std::size_t>(size)));
    auto const again = buildExceptionTables(reversed.functions(), CompileLimits {});
    REQUIRE(again.has_value());
    CHECK(*again == tables);
    CHECK(buildExceptionTables(synthetic.functions(), CompileLimits {}) == built);

    // A function's slots over all its sites past the cap: refused, naming it.
    auto limits = CompileLimits {};
    limits.maxStackMapSlots = 3;
    auto const refused = buildExceptionTables(synthetic.functions(), limits);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::TooManyStackMapSlots);
    CHECK(refused.error().function == 0);
    CHECK(refused.error().requested == 4);
    // At the cap exactly: built.
    limits.maxStackMapSlots = 4;
    CHECK(buildExceptionTables(synthetic.functions(), limits).has_value());
}

TEST_CASE("StackMaps.handlersRebasedAcrossManyFunctions")
{
    // Each function's handlers and clauses are rebased onto the module's by what the functions before it
    // hold: a parent's index and a run of clauses alike. Fifty functions, each a chain of three try_tables (a
    // root, its child, and a grandchild whose parent is 1, not 0) and one site in the innermost: every chain
    // comes out its own function's, linked as it was.
    constexpr auto Functions = std::size_t { 50 };
    constexpr auto Chain = uint32_t { 3 };
    auto const handlers = std::vector<HandlerRecord> {
        HandlerRecord { .labelDepth = 1, .parent = NoHandler, .clausesBegin = 0, .clausesCount = 1 },
        HandlerRecord { .labelDepth = 2, .parent = 0, .clausesBegin = 1, .clausesCount = 1 },
        HandlerRecord { .labelDepth = 3, .parent = 1, .clausesBegin = 2, .clausesCount = 1 },
    };
    auto const catches =
        std::vector<CatchRecord>(Chain, CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
    auto const pads = std::vector<uint32_t> { 40, 50, 60 };
    auto sites = std::vector<SiteRecord> {};
    for (auto const function: std::views::iota(std::size_t { 0 }, Functions))
        sites.push_back(SiteRecord { .returnOffset = static_cast<uint32_t>(100 * (function + 1)),
                                     .labelDepth = Chain,
                                     .handler = Chain - 1,
                                     .landingPads = pads });
    auto functions = std::vector<FunctionSites> {};
    for (auto const function: std::views::iota(std::size_t { 0 }, Functions))
        functions.push_back(FunctionSites { .codeIndex = static_cast<uint32_t>(function),
                                            .handlers = handlers,
                                            .catches = catches,
                                            .sites = std::span { sites }.subspan(function, 1) });
    auto const tables = buildExceptionTables(functions, CompileLimits {});
    REQUIRE(tables.has_value());
    REQUIRE(tables->handlers.size() == Functions * Chain);
    for (auto const function: std::views::iota(std::size_t { 0 }, Functions))
    {
        auto const base = static_cast<uint32_t>(function) * Chain;
        auto const* site =
            findExceptionSite(tables->exceptionSites, static_cast<uint32_t>(100 * (function + 1)));
        REQUIRE(site != nullptr);
        CHECK(site->codeIndex == function);
        CHECK(site->innermostHandler == base + 2);
        CHECK(site->landingPadCount == Chain);
        CHECK(tables->handlers[base].parent == NoHandler);
        CHECK(tables->handlers[base + 1].parent == base);
        CHECK(tables->handlers[base + 2].parent == base + 1);
        CHECK(tables->handlers[base + 2].clausesBegin == base + 2);
    }
}

TEST_CASE("StackMaps.everyDispatchedCallIsMapped")
{
    // x86-64: a call of an import goes through its dispatch row (CallDispatched), whose compiled callee
    // returns to the call's in-line return address; the host path's inner CallHost stub call, out of line,
    // returns elsewhere. The encoder records the first as the safepoint's and never the second, and a host
    // tail call's site (Discarded, P5b Decision D7) keeps no roots, no handler and no pads in the records.
    namespace x64 = isoline::compiler::x86_64;
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder
        .type(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                          .results = { isoline::binary::I32 } })
        .importFunction("m", "f", 0)
        .function(0, {}, { 0x20, 0x00, 0x10, 0x00, 0x20, 0x00, 0x10, 0x00, 0x6A });
    auto selected = x64::testing::selectOf(builder);
    auto& function = *selected->function;
    auto dispatched = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (x64::testing::opcodeName(function.instruction(index).opcode) == "call-dispatched")
            dispatched.push_back(index);
    REQUIRE(dispatched.size() == 2);
    // Selection records a call's safepoint itself where the compile's roots move (garbage collection,
    // compiled since P20b Task 26); one it left out is added here.
    for (auto const instruction: dispatched)
        if (std::ranges::none_of(function.safepoints(),
                                 [&](isoline::compiler::machine::MachineSafepoint const& at) {
                                     return at.instruction == instruction;
                                 }))
            function.addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = instruction },
                                  {});
    auto const encoding = x64::testing::encodingOf(*selected);
    REQUIRE(encoding.returnAddresses.size() == dispatched.size());
    // Each the byte after a `call r11`, never after a call through the stub table (CallHost's).
    auto const after = [&](x64::Mnemonic mnemonic) {
        auto ends = std::set<uint64_t> {};
        for (auto const [index, entry]: core::views::enumerate(encoding.trace))
            if (entry.mnemonic == mnemonic && static_cast<std::size_t>(index) + 1 < encoding.trace.size())
                ends.insert(encoding.trace[static_cast<std::size_t>(index) + 1].offset);
        return ends;
    };
    auto const compiled = after(x64::Mnemonic::Call64R);
    auto const stubs = after(x64::Mnemonic::Call64M);
    REQUIRE_FALSE(stubs.empty());
    for (auto const [position, recorded]: core::views::enumerate(encoding.returnAddresses))
    {
        CHECK(recorded.instruction == dispatched[static_cast<std::size_t>(position)]);
        CHECK(compiled.contains(recorded.offset));
        CHECK_FALSE(stubs.contains(recorded.offset));
    }

    auto const synthetic = Synthetic {};
    auto const tables = buildExceptionTables(synthetic.functions(), CompileLimits {});
    REQUIRE(tables.has_value());
    auto const* discarded = findExceptionSite(tables->exceptionSites, 500);
    REQUIRE(discarded != nullptr);
    CHECK(discarded->kind == SiteKind::Discarded);
    CHECK(discarded->innermostHandler == NoHandler);
    CHECK(discarded->labelDepth == 0);
    auto const& map = tables->stackMaps[discarded->stackMap];
    CHECK(map.slotCount == 0);
    CHECK(map.opaqueCount == 0);
    auto const next = std::ranges::find(tables->exceptionSites, 600u, &ExceptionSite::returnOffset);
    REQUIRE(next != tables->exceptionSites.end());
    CHECK(next->firstLandingPad == discarded->firstLandingPad);
}

TEST_CASE("StackMaps.slotsInsideTheSpillRange")
{
    // Every slot a safepoint's map lists, frame-pointer relative, lies inside its frame's spill range, which
    // FrameDescription carries and P8's loader checks every slot against (P5b Decision D16).
    using isoline::compiler::machine::ClobberOperand;
    using isoline::compiler::machine::Hotness;
    using isoline::compiler::machine::Immediate;
    using isoline::compiler::machine::MachineFunction;
    using isoline::compiler::machine::MachineOperand;
    using isoline::compiler::machine::MachineSafepoint;
    using isoline::compiler::machine::RegisterClass;
    using isoline::compiler::machine::testing::def;
    using isoline::compiler::machine::testing::FakeOpcode;
    using isoline::compiler::machine::testing::FakeTarget;
    using isoline::compiler::machine::testing::opcodeOf;
    using isoline::compiler::machine::testing::terminate;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(Hotness::Normal);
    auto roots = std::vector<isoline::compiler::machine::VirtualRegister> {};
    for (auto const value: std::views::iota(0, 5))
    {
        roots.push_back(function.createVirtualRegister(RegisterClass::General));
        std::ignore = function.append(
            block,
            opcodeOf(FakeOpcode::Constant),
            std::to_array<MachineOperand>({ def(function, roots.back()), Immediate { value } }));
    }
    auto const call = function.append(
        block, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ ClobberOperand {} }));
    function.addSafepoint(MachineSafepoint { .instruction = call }, roots);
    terminate(function, block, {}, roots.front());
    auto const target = FakeTarget {};
    auto arena = isoline::compiler::testing::AllocationArena { memory };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator { CompileLimits {} }.allocate(
            function, target, 64, isoline::compiler::CancellationInterruption { cancellation }, *arena);
    if (!frame)
        UNSCOPED_INFO(isoline::compiler::describe(frame.error()));
    REQUIRE(frame.has_value());
    auto slots = std::vector<int32_t> {};
    isoline::compiler::appendRootSlots(
        function, function.safepoints().front(), *frame, target.stackRule(), slots);
    REQUIRE(slots.size() == roots.size());
    auto const range = isoline::compiler::spillRangeOf(*frame, target.stackRule());
    CHECK(range.bytes >= slots.size() * 8);
    CHECK(std::set<int32_t>(slots.begin(), slots.end()).size() == slots.size());
    for (auto const slot: slots)
    {
        CHECK(slot >= range.offset);
        CHECK(int64_t { slot } + 8 <= int64_t { range.offset } + range.bytes);
        CHECK(slot < 0); // below the frame pointer, in the frame
    }
}

TEST_CASE("StackMaps.outOfLineSlowPathFindsItsMap")
{
    // A safepoint whose call an out-of-line path makes returns past its function's body, past the next
    // function's sites even: the unwinder finds its site and map by its return address all the same.
    auto const synthetic = Synthetic {};
    auto const tables = buildExceptionTables(synthetic.functions(), CompileLimits {});
    REQUIRE(tables.has_value());
    auto const* site = findExceptionSite(tables->exceptionSites, 900);
    REQUIRE(site != nullptr);
    CHECK(site->codeIndex == 0);
    CHECK(site->labelDepth == 3);
    CHECK(site->kind == SiteKind::Call);
    REQUIRE(site->innermostHandler != NoHandler);
    CHECK(tables->handlers[site->innermostHandler].labelDepth == 3);
    auto const& map = tables->stackMaps[site->stackMap];
    CHECK(map.codeOffset == 900);
    CHECK(map.opaqueCount == 2);
    auto const slots = std::span { tables->stackMapSlots }.subspan(map.firstSlot, map.slotCount);
    CHECK(std::vector<int32_t>(slots.begin(), slots.end()) == synthetic.slotsA);
    auto const pads = std::span { tables->landingPads }.subspan(site->firstLandingPad, 2);
    CHECK(std::vector<uint32_t>(pads.begin(), pads.end()) == synthetic.padsA);
    // An address no site returns to has none.
    CHECK(findExceptionSite(tables->exceptionSites, 901) == nullptr);
    CHECK(findExceptionSite(tables->exceptionSites, 0) == nullptr);
    CHECK(findExceptionSite(tables->exceptionSites, 100) == &tables->exceptionSites.front());
    // Past the last site of the span searched, though the memory after it holds a site of that address: none.
    auto const both =
        std::array { ExceptionSite { .returnOffset = 100 }, ExceptionSite { .returnOffset = 200 } };
    CHECK(findExceptionSite(std::span { both }.first(1), 200) == nullptr);
}

TEST_CASE("StackMaps.noTablesWithoutExceptionHandling")
{
    // Safepoints are keyed on the compile's features, not on what a module uses (P5b Decisions D6, D15): an
    // exception may unwind through any frame of a store whose engine runs exception handling. Without the
    // feature in the set, no site, handler, clause, pad, map or slot, and no frame with a spill range:
    // P5b-a's output. With it, every call of compiled code is a site with an empty map (no roots, nothing to
    // catch), and a module that uses no exception handling compiles to the same code bytes on a target that
    // does not lower the feature yet; on one that does (x86-64 since P5b Task 14), its host-call paths record
    // the exit frame and take Resume too (P5b Decision D17), since an exception may cross them, so the code
    // grows there, and only there the records alone do not.
    constexpr auto Wat = R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (type $t (func (param i32) (result i32)))
  (table 1 funcref) (elem (i32.const 0) $f)
  (func (param i32) (result i32)
    (call_indirect (type $t) (call $f (local.get 0)) (i32.const 0))))
)";
    auto const module = isoline::execution::testing::moduleOf(Wat);
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        INFO(static_cast<int>(architecture));
        auto const compile = [&](isoline::FeatureSet features) {
            auto config = isoline::execution::testing::configFor(
                architecture, isoline::runtime::ExecutionMode::Production, {});
            config.features = features;
            auto const target = isoline::compiler::machine::createTarget(config.target);
            REQUIRE(target.has_value());
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto compiled =
                isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
            REQUIRE(compiled.has_value());
            return std::move(*compiled);
        };
        // Without garbage collection too, since P20b compiles it: with it, every externref is a root.
        auto const without = compile(isoline::compiler::compiledFeatures()
                                         .without(isoline::Feature::ExceptionHandling)
                                         .without(isoline::Feature::GarbageCollection));
        CHECK(without.exceptionSites.empty());
        CHECK(without.handlers.empty());
        CHECK(without.catches.empty());
        CHECK(without.landingPads.empty());
        CHECK(without.stackMaps.empty());
        CHECK(without.stackMapSlots.empty());
        CHECK(std::ranges::all_of(without.frames, [](isoline::compiler::FrameDescription const& frame) {
            return frame.spillOffset == 0 && frame.spillBytes == 0;
        }));

        auto const with = compile(isoline::compiler::plannedFeatures());
        REQUIRE(isoline::compiler::plannedFeatures().has(isoline::Feature::ExceptionHandling));
        // Where a target lowers exception handling (arm64 since P5b Task 15), the import's host path records
        // its exit and takes Resume (D17): its code grows there, out of line. Where none does yet, not a
        // byte.
        auto const lowers =
            !isoline::compiler::refusesModules(isoline::Feature::ExceptionHandling, architecture);
        if (!lowers)
            CHECK(with.code == without.code);
        else
            CHECK(with.code.size() > without.code.size());
        // Two calls of compiled code (the import's, through its row, and call_indirect's): two sites.
        REQUIRE(with.exceptionSites.size() == 2);
        CHECK(with.stackMaps.size() == 2);
        CHECK(with.stackMapSlots.empty());
        CHECK(with.handlers.empty());
        CHECK(with.landingPads.empty());
        for (auto const& site: with.exceptionSites)
        {
            CHECK(site.kind == SiteKind::Call);
            CHECK(site.innermostHandler == NoHandler);
            CHECK(site.codeIndex == 0);
            auto const& map = with.stackMaps[site.stackMap];
            CHECK(map.slotCount == 0);
            CHECK(map.opaqueCount == 1); // the one local, an i32
        }
        // Equal but for the records and the spill ranges: what grew is metadata only.
        auto stripped = with;
        stripped.config = without.config;
        stripped.exceptionSites.clear();
        stripped.stackMaps.clear();
        for (auto& frame: stripped.frames)
        {
            frame.spillOffset = 0;
            frame.spillBytes = 0;
        }
        if (!lowers)
            CHECK(stripped == without);
    }
}

TEST_CASE("StackMaps.deadCallResultIsStoredToItsRootCell")
{
    // A call's exnref result that nothing reads is still a root of every later safepoint (the reference's
    // root set holds dead operands too), so it takes a root cell. Its live range ends at its definition, and
    // the copy out of the call's fixed result register trims it away: its store into the cell runs from that
    // register, in the copy's gap. The ModuleGenerator found the shape once exception handling was offered
    // (P5b Task 17), refused as ill-formed after register allocation; on both targets.
    constexpr auto Wat = R"((module
  (type $r (func (result i32 exnref)))
  (table 1 funcref)
  (func (param i32)
    (call_indirect (type $r) (i32.const 0))
    (if (result i64) (local.get 0)
      (then (throw_ref (ref.null exn)))
      (else (i64.const 24)))
    (return))
))";
    auto const module = isoline::execution::testing::moduleOf(Wat);
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        if (isoline::compiler::refusesModules(isoline::Feature::ExceptionHandling, architecture))
            continue;
        INFO(static_cast<int>(architecture));
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
        {
            auto const config = isoline::execution::testing::configFor(architecture, mode, {});
            REQUIRE(config.features.has(isoline::Feature::ExceptionHandling));
            auto const target = isoline::compiler::machine::createTarget(config.target);
            REQUIRE(target.has_value());
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const compiled =
                isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
            INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            REQUIRE(compiled.has_value());
            // The throw's map holds the dead result, one slot, in Deterministic mode; Production code roots
            // the live references alone (RootPolicy::Live, P20 D6), and keeps no slot of it.
            if (mode == isoline::runtime::ExecutionMode::Deterministic)
                CHECK(std::ranges::any_of(compiled->stackMaps,
                                          [](StackMapEntry const& map) { return map.slotCount == 1; }));
            else
                CHECK(std::ranges::all_of(compiled->stackMaps,
                                          [](StackMapEntry const& map) { return map.slotCount == 0; }));
        }
    }
}

TEST_CASE("StackMaps.rootLiveIntoACallBlockIsStoredAtItsDefinitionAlone")
{
    // Exnref parameters live across a loop whose body calls with them: the allocator keeps a root in a
    // register up to an edge and in its root cell past it, where the target block starts with a call, a
    // safepoint. The edge moves nothing into the cell, which holds the root from its definition's store on
    // (P5b Decision D16): a store there would be one before the safepoint, which the root-cell check refuses
    // as ill-formed. The live fuzzer's finding (run 49141987994,
    // tests/differential/regressions/773094113281.wasm), refused on every x86-64 tier; on both targets.
    auto file = std::ifstream { std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "differential"
                                / "exceptions" / "root-live-into-a-call-block.wat" };
    REQUIRE(file.good());
    auto const wat = textOf(file);
    auto const module = isoline::execution::testing::moduleOf(wat);
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        if (isoline::compiler::refusesModules(isoline::Feature::ExceptionHandling, architecture))
            continue;
        INFO(static_cast<int>(architecture));
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
        {
            auto const config = isoline::execution::testing::configFor(architecture, mode, {});
            auto const target = isoline::compiler::machine::createTarget(config.target);
            REQUIRE(target.has_value());
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const compiled =
                isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
            INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            CHECK(compiled.has_value());
        }
    }
}

TEST_CASE("StackMaps.landingPadsToALoopStayWithinTheirCap")
{
    // Forty calls inside a try_table whose four clauses catch to the loop around it: 160 landing pads, each a
    // back edge. They share one poll of the loop (Translator.landingPadsToALoopShareOneBackEdgePoll); with a
    // poll and its slow path each, the code outgrew its cap on every target and x86-64 tier, the AVX-512 ones
    // furthest, as the slow path keeps xmm16 to xmm31 there too: the live fuzzer's AVX-512 finding, refused
    // ArtifactTooLarge where the reference lowered it. On x86-64 at every SIMD tier, and on arm64.
    auto file = std::ifstream { std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "differential"
                                / "exceptions" / "landing-pads-to-a-loop.wat" };
    REQUIRE(file.good());
    auto const wat = textOf(file);
    auto const module = isoline::execution::testing::moduleOf(wat);
    // arm64's baseline, then every x86-64 tier.
    auto targets = std::vector<isoline::compiler::x86_64::SimdTierRow> { { "arm64", {} } };
    targets.insert(targets.end(),
                   isoline::compiler::x86_64::SimdTierTable.begin(),
                   isoline::compiler::x86_64::SimdTierTable.end());
    for (auto const& [name, features]: targets)
    {
        auto const architecture = name == "arm64" ? isoline::compiler::machine::Architecture::Arm64
                                                  : isoline::compiler::machine::Architecture::X64;
        if (isoline::compiler::refusesModules(isoline::Feature::ExceptionHandling, architecture))
            continue;
        INFO(name);
        for (auto const mode:
             { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
        {
            auto const config = isoline::execution::testing::configFor(architecture, mode, features);
            auto const target = isoline::compiler::machine::createTarget(config.target);
            REQUIRE(target.has_value());
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const compiled =
                isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
            INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            CHECK(compiled.has_value());
        }
    }
}

TEST_CASE("StackMaps.landingPadsToALoopGrowAsForwardEdges")
{
    // N calls inside a try_table of K catch_all clauses: N·K landing pads. Catching to the loop around it,
    // each pad is a back edge, which shares the loop's one poll; catching to a block, a forward edge. Both
    // grow by N·K pads: the loop's code stays within the block's by its one poll and slow path, and a few
    // bytes per pad (its jump passes the context values on, some 4 on x86-64), whatever N and K. A poll per
    // pad made each pad cost the slow path's size too (some 480 bytes on x86-64, 740 on its AVX-512
    // tiers). On arm64 and every x86-64 SIMD tier.
    constexpr auto OnePoll = std::ptrdiff_t { 1'024 };
    constexpr auto PerPad = std::ptrdiff_t { 8 };
    auto const moduleText = [](int calls, int clauses, std::string_view label) {
        auto text = std::string { "(module (tag) (func $f) (func (loop $l (block $b (try_table" };
        for ([[maybe_unused]] auto const clause: std::views::iota(0, clauses))
            text += std::format(" (catch_all ${})", label);
        for ([[maybe_unused]] auto const call: std::views::iota(0, calls))
            text += " (call $f)";
        return text + ")))))";
    };
    auto targets = std::vector<isoline::compiler::x86_64::SimdTierRow> { { "arm64", {} } };
    targets.insert(targets.end(),
                   isoline::compiler::x86_64::SimdTierTable.begin(),
                   isoline::compiler::x86_64::SimdTierTable.end());
    for (auto const& [name, features]: targets)
    {
        auto const architecture = name == "arm64" ? isoline::compiler::machine::Architecture::Arm64
                                                  : isoline::compiler::machine::Architecture::X64;
        if (isoline::compiler::refusesModules(isoline::Feature::ExceptionHandling, architecture))
            continue;
        INFO(name);
        auto const config = isoline::execution::testing::configFor(
            architecture, isoline::runtime::ExecutionMode::Production, features);
        auto const target = isoline::compiler::machine::createTarget(config.target);
        REQUIRE(target.has_value());
        // The code bytes of the second function of @p wat, its entry adapter excluded.
        auto const bytesOf = [&](std::string const& wat) {
            auto const module = isoline::execution::testing::moduleOf(wat);
            auto arena =
                isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
            auto const cancellation = isoline::compiler::CompileCancellation {};
            auto const compiled =
                isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
            INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
            REQUIRE(compiled.has_value());
            return static_cast<std::ptrdiff_t>(compiled->adapterOffsets[1])
                   - static_cast<std::ptrdiff_t>(compiled->functionOffsets[1]);
        };
        for (auto const& [calls, clauses]: { std::pair { 10, 2 }, std::pair { 40, 4 }, std::pair { 80, 8 } })
        {
            INFO(calls << " calls, " << clauses << " clauses");
            auto const toLoop = bytesOf(moduleText(calls, clauses, "l"));
            auto const toBlock = bytesOf(moduleText(calls, clauses, "b"));
            INFO(toLoop << " bytes to the loop, " << toBlock << " to the block");
            CHECK(toLoop - toBlock <= OnePoll + (PerPad * calls * clauses));
        }
    }
}

TEST_CASE("StackMaps.artifactCapGrowsByTheRecords")
{
    // P5b Decision D22: a function's artifact cap gains StackMapEntryBytes per stack-map entry and
    // StackMapSlotBytes per slot, past the floor and the ceiling, as its fault sites' allowance does.
    auto const limits = CompileLimits {};
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        auto const plain = isoline::compiler::ArtifactShape { .bodyUnits = 100, .locals = 3 };
        auto withRecords = plain;
        withRecords.stackMapEntries = 7;
        withRecords.stackMapSlots = 11;
        CHECK(isoline::compiler::artifactCapOf(limits, architecture, withRecords)
              == isoline::compiler::artifactCapOf(limits, architecture, plain) + (uint64_t { 7 } * 16)
                     + (uint64_t { 11 } * 4));
        // At the ceiling too.
        auto huge = isoline::compiler::ArtifactShape { .bodyUnits = uint64_t { 1 } << 32 };
        auto const ceiling = isoline::compiler::artifactCapOf(limits, architecture, huge);
        huge.stackMapEntries = 1;
        CHECK(isoline::compiler::artifactCapOf(limits, architecture, huge) == ceiling + 16);
    }
}

TEST_CASE("StackMaps.arm64SlotsAreMeasuredFromTheFrameRecord")
{
    // arm64's prologue pushes its frame record and the saves with one stp, x29 at the record, the saves above
    // it: x29 stands at the frame's bottom plus its body, below the save area (frameShapeOf()), where #173's
    // walker reads it. A slot or a spill range measured from the frame's top, as x86-64's rbp stands, would
    // be off by the saves. Every count of saved registers, an edge call's function saving them all.
    namespace arm64 = isoline::compiler::arm64;
    using isoline::compiler::machine::PhysicalRegister;
    using isoline::compiler::machine::RegisterClass;
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const saves: std::views::iota(uint8_t { 0 }, uint8_t { 11 }))
    {
        INFO(int { saves } << " callee-saved registers");
        auto frame = isoline::compiler::machine::FrameLayout {};
        for (auto const number: std::views::iota(uint8_t { 19 }, static_cast<uint8_t>(19 + saves)))
            frame.calleeSaved = frame.calleeSaved.with(
                PhysicalRegister { .registerClass = RegisterClass::General, .number = number });
        constexpr auto BodyBytes = uint64_t { 48 };
        frame.spillOffset = 16;
        frame.spillBytes = 24;
        frame.totalBytes = BodyBytes + 16 + ((((uint64_t { saves } * 8) + 15) / 16) * 16);
        auto const shape = arm64::frameShapeOf(frame, memory);
        REQUIRE(shape.bodyBytes == BodyBytes);
        CHECK(isoline::compiler::framePointerOffset(frame, arm64::StackRuleRow)
              == static_cast<int64_t>(shape.bodyBytes));
        // The spill range below x29, as the prologue left it: from fp - body + spillOffset.
        auto const range = isoline::compiler::spillRangeOf(frame, arm64::StackRuleRow);
        CHECK(range.offset == static_cast<int32_t>(frame.spillOffset) - static_cast<int32_t>(BodyBytes));
        CHECK(range.bytes == frame.spillBytes);
    }
}

namespace
{

/// A function whose two externref parameters are in the root set of its import's call, the first dead past it
/// and the second returned after it, and whose i32 local is an opaque item: three items, two of them
/// references (P20b Task 22).
constexpr auto DeadAndLiveExternrefs = R"((module
  (import "m" "f" (func $f))
  (func (param externref externref) (result externref) (local i32)
    (call $f)
    (local.get 1)))
)";

/// The stack map of the one call of DeadAndLiveExternrefs, compiled for @p architecture in @p mode with
/// @p features.
[[nodiscard]] StackMapEntry callMapOf(isoline::compiler::machine::Architecture architecture,
                                      isoline::runtime::ExecutionMode mode,
                                      isoline::FeatureSet features)
{
    auto const module = isoline::execution::testing::moduleOf(DeadAndLiveExternrefs);
    auto config = isoline::execution::testing::configFor(architecture, mode, {});
    config.features = features;
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const compiled =
        isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(*module, {});
    INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
    REQUIRE(compiled.has_value());
    REQUIRE(compiled->stackMaps.size() == 1);
    return compiled->stackMaps.front();
}

/// The compile's features without garbage collection: P5b's maps, in which no externref is a root. With it,
/// as compiledFeatures() holds it since P20b Task 26, every externref is one.
[[nodiscard]] isoline::FeatureSet withoutGarbageCollection()
{
    return isoline::compiler::compiledFeatures().without(isoline::Feature::GarbageCollection);
}

} // namespace

TEST_CASE("StackMaps.deterministicPolicyKeepsDeadLocals")
{
    // Deterministic mode keeps the abstract stack (RootPolicy::AbstractStack, P20 Decision D6): both
    // externrefs are slots of the call's map, the dead one too, so a deterministic run keeps what the
    // interpreters keep. Without garbage collection no externref is a root: P5b's map, every item opaque.
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        INFO(static_cast<int>(architecture));
        auto const mode = isoline::runtime::ExecutionMode::Deterministic;
        auto const untraced = callMapOf(architecture, mode, withoutGarbageCollection());
        CHECK(untraced.slotCount == 0);
        CHECK(untraced.opaqueCount == 3);
        auto const traced = callMapOf(architecture, mode, isoline::compiler::compiledFeatures());
        CHECK(traced.slotCount == 2);
        CHECK(traced.opaqueCount == 1);
    }
}

TEST_CASE("StackMaps.productionPolicyOnlyLive")
{
    // Production mode keeps only the references live past the call (RootPolicy::Live, P20 Decision D6): the
    // returned externref is the map's one slot, and the dead one is counted among the opaque items, so the
    // logical root count is the abstract stack's still. Without garbage collection, P5b's map.
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        INFO(static_cast<int>(architecture));
        auto const mode = isoline::runtime::ExecutionMode::Production;
        auto const untraced = callMapOf(architecture, mode, withoutGarbageCollection());
        CHECK(untraced.slotCount == 0);
        CHECK(untraced.opaqueCount == 3);
        auto const traced = callMapOf(architecture, mode, isoline::compiler::compiledFeatures());
        CHECK(traced.slotCount == 1);
        CHECK(traced.opaqueCount == 2);
    }
}
