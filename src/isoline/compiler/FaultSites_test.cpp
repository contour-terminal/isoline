// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/FoldRules.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/testing/AssignmentChecker.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/compiler/translation/MemoryTranslation.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::binary::FuncType;
using isoline::binary::testing::brIf;
using isoline::binary::testing::code;
using isoline::binary::testing::localGet;
using isoline::binary::testing::loop;
using isoline::binary::testing::memoryAccess;
using isoline::compiler::BoundsMode;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::Compiler;
using isoline::compiler::FaultMode;
using isoline::compiler::FaultSite;
using isoline::compiler::intermediate::Effect;
using isoline::compiler::machine::canFoldLoadAcross;
using isoline::compiler::machine::FaultSiteLocationKind;
using isoline::compiler::machine::FoldRuleTable;
using isoline::compiler::translation::testing::everyCompiledOpcode;
using isoline::compiler::translation::testing::Placement;
using isoline::compiler::x86_64::encodingRow;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::TraceEntry;
using isoline::compiler::x86_64::testing::Encoding;
using isoline::compiler::x86_64::testing::encodingOf;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::runtime::TrapCode;

namespace
{

/// Wasmtime's layout: every access of a 32-bit memory relies on the guard (Elided).
constexpr auto ParityLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// Selection under Wasmtime's layout.
SelectionOptions guardPages()
{
    auto options = SelectionOptions {};
    options.translation.guardLayout = ParityLayout;
    return options;
}

/// A module of one function (param i32 i32 i32) with @p body and one memory.
isoline::compiler::translation::testing::ModuleBuilder moduleOf(isoline::binary::testing::Bytes const& body)
{
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    auto const i32 = isoline::binary::I32;
    builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
    builder.function(0, {}, body);
    builder.memory(isoline::compiler::translation::testing::memoryOf(isoline::binary::AddressType::I32));
    return builder;
}

/// The rows of @p encoding named @p name, by their offsets.
std::vector<uint64_t> offsetsOf(Encoding const& encoding, std::string_view name)
{
    auto offsets = std::vector<uint64_t> {};
    for (auto const& entry: encoding.trace)
        if (encodingRow(entry.mnemonic).name == name)
            offsets.push_back(entry.offset);
    return offsets;
}

/// The offsets of @p encoding's fault sites.
std::vector<uint64_t> siteOffsetsOf(Encoding const& encoding)
{
    auto offsets = std::vector<uint64_t> {};
    for (auto const& site: encoding.faultSites)
        offsets.push_back(site.codeOffset);
    return offsets;
}

/// Whether @p opcode is a plain load or store of linear memory: a scalar one, or a vector one (a lane's
/// included).
bool isPlainAccess(isoline::binary::Opcode opcode)
{
    return std::ranges::contains(
        isoline::binary::MemoryAccessTable, opcode, &isoline::binary::MemoryAccess::opcode);
}

/// The guest accesses translation emits for @p opcode, each a fault site under Wasmtime's layout: one for a
/// scalar or vector load or store; for an atomic access of the samples' unshared memory, lowered plain, one
/// for a load or a store and two for a read-modify-write or a compare-exchange (a load and a store); none
/// else.
uint64_t accessesOf(isoline::binary::Opcode opcode)
{
    if (isPlainAccess(opcode))
        return 1;
    auto const* atomic = isoline::binary::atomicAccessOf(opcode);
    if (atomic == nullptr)
        return 0;
    return atomic->operation == isoline::binary::AtomicOperation::Load
                   || atomic->operation == isoline::binary::AtomicOperation::Store
               ? 1
               : 2;
}

/// Whether row @p mnemonic accesses memory: one of its operands is in memory (lea's address is not).
bool accessesMemory(isoline::compiler::x86_64::Mnemonic mnemonic)
{
    using isoline::compiler::x86_64::OperandKind;
    return std::ranges::any_of(encodingRow(mnemonic).slots, [](auto const& slot) {
        return slot.kind == OperandKind::Memory8 || slot.kind == OperandKind::Memory16
               || slot.kind == OperandKind::Memory32 || slot.kind == OperandKind::Memory64
               || slot.kind == OperandKind::Memory128 || slot.kind == OperandKind::Memory128Aligned;
    });
}

/// The add of an i32.load of local 1 to local 0, with @p between in the middle, dropped.
isoline::binary::testing::Bytes addOfALoad(isoline::binary::testing::Bytes const& between)
{
    return code({ localGet(0), localGet(1), memoryAccess(0x28, 0, 0), between, { 0x6A, 0x1A } });
}

/// A compile of @p wat in @p mode under @p layout (std::nullopt: explicit), for x86-64 under @p abi
/// (std::nullopt: the host's).
std::expected<CompiledCode, isoline::compiler::CompileError> compiled(
    std::string_view wat,
    std::optional<isoline::runtime::MemoryLayout> layout,
    isoline::compiler::CompileLimits limits = {},
    std::optional<isoline::compiler::machine::OperatingSystemAbi> abi = std::nullopt)
{
    // x86-64's target on any host: the sites are compiled, never run.
    auto const host = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    auto target = host.target;
    target.abi = abi.value_or(target.abi);
    auto const config = CompileConfig { target,
                                        host.mode,
                                        host.spectre,
                                        limits,
                                        layout ? BoundsMode::GuardPages : BoundsMode::Explicit,
                                        layout.value_or(isoline::runtime::MemoryLayout {}) };
    auto const backend = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(backend.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    return Compiler { config, *backend, arena, cancellation }.compile(
        *isoline::execution::testing::moduleOf(wat), {});
}

/// A module of loads and stores of every width, in a loop and out of one.
constexpr auto Accesses = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32) (local i32)
    (i32.store8 (local.get 0) (i32.const 1))
    (i64.store (i32.add (local.get 0) (i32.const 8)) (i64.const 2))
    (loop $l
      (local.set 1 (i32.add (local.get 1) (i32.load16_u offset=4 (local.get 0))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (f64.store offset=16 (local.get 0) (f64.load offset=24 (local.get 0)))
    (i32.add (local.get 1) (i32.load (local.get 1)))))
)" };

} // namespace

TEST_CASE("FaultSites.foldRuleTableIsComplete")
{
    // One row per FaultMode; CannotFault is P5's rule (a load passes what writes nothing and moves no
    // memory), MayFault passes Pure only.
    REQUIRE(FoldRuleTable.size() == 2);
    for (auto const effect: { Effect::Pure,
                              Effect::MayTrap,
                              Effect::ReadsMemory,
                              Effect::WritesMemory,
                              Effect::ReadsContext,
                              Effect::Call,
                              Effect::Poll,
                              Effect::Control })
    {
        INFO("effect " << static_cast<int>(effect));
        CHECK(canFoldLoadAcross(effect, FaultMode::CannotFault)
              == (effect == Effect::Pure || effect == Effect::MayTrap));
        CHECK(canFoldLoadAcross(effect, FaultMode::MayFault) == (effect == Effect::Pure));
    }
}

TEST_CASE("FaultSites.foldedLoadRecordsTheUser")
{
    // add(x, load[MayFault](p)) with nothing between: the load is the add's memory operand, and the one fault
    // site is the add's first byte, its REX prefix included.
    auto selected = selectOf(moduleOf(addOfALoad({})), guardPages());
    CHECK(selected->statistics.hitsOf(SelectionRowId::I32AddMemory) == 1);
    auto const encoding = encodingOf(*selected);
    auto const adds = offsetsOf(encoding, "Add32RM");
    REQUIRE(adds.size() == 1);
    CHECK(siteOffsetsOf(encoding) == adds);
    REQUIRE(encoding.faultSites.size() == 1);
    CHECK(encoding.faultSites[0].memory == 0);
    CHECK(encoding.faultSites[0].trap == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(encoding.faultSites[0].stepCountdown.kind == FaultSiteLocationKind::ExecutionState);
}

TEST_CASE("FaultSites.faultingLoadsFoldOnlyAcrossPure")
{
    // A faulting load passes a Pure instruction (i32.mul of the locals) into its user, but not a division,
    // which may trap: it stays a load of its own, the site at its first byte. An explicitly checked load
    // folds across both.
    auto const multiply = code({ localGet(0), localGet(2), { 0x6C, 0x1A } }); // i32.mul, drop
    auto const divide = code({ localGet(0), localGet(2), { 0x6D, 0x1A } });   // i32.div_s, drop
    auto acrossPure = selectOf(moduleOf(addOfALoad(multiply)), guardPages());
    CHECK(acrossPure->statistics.hitsOf(SelectionRowId::I32AddMemory) == 1);
    auto acrossTrap = selectOf(moduleOf(addOfALoad(divide)), guardPages());
    CHECK(acrossTrap->statistics.hitsOf(SelectionRowId::I32AddMemory) == 0);
    auto const encoding = encodingOf(*acrossTrap);
    auto const loads = offsetsOf(encoding, "Mov32RM");
    REQUIRE_FALSE(encoding.faultSites.empty());
    CHECK(std::ranges::contains(loads, encoding.faultSites.front().codeOffset));
    auto explicitly = selectOf(moduleOf(addOfALoad(divide)));
    CHECK(explicitly->statistics.hitsOf(SelectionRowId::I32AddMemory) == 1);
}

TEST_CASE("FaultSites.everyFaultingAccessHasASite")
{
    // Under Wasmtime's layout every guest access is one fault site and every site one guest access: in each
    // sample of every compiled instruction, in a body and in a loop, the sites are exactly as many as the
    // function's loads and stores, an atomic access's among them, each at the first byte of its own
    // instruction, one with a memory operand; a load and a store an unshared read-modify-write folds into one
    // instruction in memory are one site, which faults before it writes. No other instruction records one (a
    // bulk operation's stub call, a wait's and a notify's, access memory in the host).
    for (auto const placement: { Placement::Body, Placement::InLoop })
        for (auto const& sample:
             everyCompiledOpcode(placement, isoline::compiler::x86_64::testing::sampledFeatures()))
        {
            INFO(sample.info->text << (placement == Placement::InLoop ? " in a loop" : ""));
            auto selected = selectOf(sample.module, guardPages());
            auto const accesses =
                isoline::compiler::translation::memoryAccessesOf(*selected->translated->function);
            CHECK(accesses == accessesOf(sample.info->opcode));
            auto const folded = selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWrite)
                                + selected->statistics.hitsOf(SelectionRowId::StoreReadModifyWriteImmediate);
            auto const encoding = encodingOf(*selected);
            REQUIRE(encoding.faultSites.size() == accesses - folded);
            for (auto const& site: encoding.faultSites)
            {
                auto const entry =
                    std::ranges::find(encoding.trace, uint64_t { site.codeOffset }, &TraceEntry::offset);
                REQUIRE(entry != encoding.trace.end());
                CHECK(accessesMemory(entry->mnemonic));
            }
        }
}

TEST_CASE("FaultSites.prefixedFormsRecordTheirFirstByte")
{
    // The site is the instruction's first byte, its prefix included: the operand-size prefix of a 16-bit
    // store, the F2 of movsd, the REX.W of a 64-bit load.
    struct PrefixedSite
    {
        isoline::binary::Opcode opcode; ///< The access.
        std::string_view row;           ///< The row it encodes to.
        uint8_t mask;                   ///< The bits of the first byte that name the prefix.
        uint8_t prefix;                 ///< Those bits.
    };
    constexpr auto PrefixedSites = std::to_array<PrefixedSite>({
        { .opcode = isoline::binary::Opcode::I32Store16, .row = "Mov16MR", .mask = 0xFF, .prefix = 0x66 },
        { .opcode = isoline::binary::Opcode::F64Load, .row = "MovsdRM", .mask = 0xFF, .prefix = 0xF2 },
        { .opcode = isoline::binary::Opcode::I64Load, .row = "Mov64RM", .mask = 0xF8, .prefix = 0x48 },
    });
    auto const samples =
        everyCompiledOpcode(Placement::Body, isoline::compiler::x86_64::testing::sampledFeatures());
    for (auto const& expected: PrefixedSites)
    {
        auto const sample = std::ranges::find_if(
            samples, [&](auto const& candidate) { return candidate.info->opcode == expected.opcode; });
        REQUIRE(sample != samples.end());
        INFO(sample->info->text);
        auto selected = selectOf(sample->module, guardPages());
        auto const encoding = encodingOf(*selected);
        REQUIRE(encoding.faultSites.size() == 1);
        auto const offset = encoding.faultSites[0].codeOffset;
        CHECK(std::ranges::contains(offsetsOf(encoding, expected.row), uint64_t { offset }));
        REQUIRE(offset < encoding.bytes.size());
        CHECK((encoding.bytes[offset] & expected.mask) == expected.prefix);
    }
}

TEST_CASE("FaultSites.explicitModeRecordsNone")
{
    auto selected = selectOf(moduleOf(addOfALoad({})));
    CHECK(encodingOf(*selected).faultSites.empty());
    auto const code = compiled(Accesses, std::nullopt);
    REQUIRE(code.has_value());
    CHECK(code->faultSites.empty());
}

TEST_CASE("FaultSites.sortedUniqueAndDeterministic")
{
    // A module's sites: sorted, unique, each within the code and a function's range; the same compile twice
    // gives equal code, sites included.
    auto const first = compiled(Accesses, ParityLayout);
    auto const second = compiled(Accesses, ParityLayout);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(*first == *second);
    REQUIRE(first->faultSites.size() >= 6);
    for (auto const position: std::views::iota(std::size_t { 1 }, first->faultSites.size()))
        CHECK(first->faultSites[position - 1].codeOffset < first->faultSites[position].codeOffset);
    // The two stores at entry find the countdown the execution state holds; every access from the loop on
    // finds it in the register the allocator keeps it in (never a frame slot: a spilled one is reloaded).
    for (auto const& [position, site]: core::views::enumerate(first->faultSites))
    {
        CHECK(site.codeOffset >= first->functionOffsets.front());
        CHECK(site.codeOffset < first->trampolineOffset);
        CHECK(site.trap == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(site.stepCountdown.kind
              == (position < 2 ? FaultSiteLocationKind::ExecutionState : FaultSiteLocationKind::Register));
    }
}

namespace
{

/// The guest memory accesses of Accesses: what the artifact cap allows a site for.
constexpr auto AccessesAccesses = uint64_t { 6 };

/// The bytes of @p code's one function's frame ranges: its code, and the pad before the trampoline after it
/// (the ranges cover every byte, CompiledCode::frames).
[[nodiscard]] uint64_t functionBytesOf(CompiledCode const& code)
{
    REQUIRE(code.functionOffsets.size() == 1);
    auto bytes = uint64_t { 0 };
    for (auto const& frame: code.frames)
        if (frame.functionOffset >= code.functionOffsets[0] && frame.functionOffset < code.trampolineOffset)
            bytes += frame.functionBytes;
    return bytes;
}

/// Whether @p requested, the function's code the cap counted, is what its frame ranges' @p rangeBytes hold
/// but the pad before the trampoline: its zero prefix and its alignment pad, less than EntryPrefixBytes and a
/// CallTargetAlignment short of them.
[[nodiscard]] bool isItsCode(uint64_t requested, uint64_t rangeBytes)
{
    return requested <= rangeBytes
           && rangeBytes - requested
                  < isoline::compiler::EntryPrefixBytes + isoline::compiler::CallTargetAlignment;
}

/// The largest check the cap makes of the compile of @p wat under @p layout for @p abi (Compiler::compile()):
/// the smallest cap, nothing allowed per access, that it fits, measured by compiling under each candidate
/// rather than read off its layout, whose pads and Windows unwind table no check counts.
[[nodiscard]] uint64_t largestCheckOf(std::string_view wat,
                                      std::optional<isoline::runtime::MemoryLayout> layout,
                                      isoline::compiler::machine::OperatingSystemAbi abi)
{
    auto const fits = [&](uint64_t cap) {
        auto limits = isoline::compiler::CompileLimits {};
        limits.artifactBytesFloor = cap;
        limits.artifactBytesCeiling = cap;
        limits.artifactBytesPerMemoryAccess = 0;
        auto const code = compiled(wat, layout, limits, abi);
        if (!code)
            REQUIRE(code.error().code == isoline::compiler::CompileErrorCode::ArtifactTooLarge);
        return code.has_value();
    };
    // Every check is a part of the code, with the sites it holds: their sum bounds it.
    auto const uncapped = compiled(wat, layout, {}, abi);
    REQUIRE(uncapped.has_value());
    auto const bound = uint64_t { uncapped->codeBytes } + (uncapped->faultSites.size() * sizeof(FaultSite));
    REQUIRE(fits(bound));
    auto const caps = std::views::iota(uint64_t { 1 }, bound + 1);
    return *std::ranges::partition_point(caps, [&](uint64_t cap) { return !fits(cap); });
}

} // namespace

TEST_CASE("FaultSites.countAgainstTheArtifactCap")
{
    // A function's cap holds its code and the sites CompiledCode keeps of it: with a cap of one byte and no
    // allowance per access, the explicit compile is refused at its code, the guard-page compile at its code
    // and its sites; the allowance raises the cap by a site per access translated.
    auto const explicitly = compiled(Accesses, std::nullopt);
    REQUIRE(explicitly.has_value());
    auto const guarded = compiled(Accesses, ParityLayout);
    REQUIRE(guarded.has_value());
    REQUIRE_FALSE(guarded->faultSites.empty());
    auto limits = isoline::compiler::CompileLimits {};
    limits.artifactBytesFloor = 1;
    limits.artifactBytesCeiling = 1;
    limits.artifactBytesPerMemoryAccess = 0;
    auto const explicitRefused = compiled(Accesses, std::nullopt, limits);
    REQUIRE_FALSE(explicitRefused.has_value());
    CHECK(explicitRefused.error().code == isoline::compiler::CompileErrorCode::ArtifactTooLarge);
    CHECK(explicitRefused.error().function == 0U);
    CHECK(isItsCode(explicitRefused.error().requested, functionBytesOf(*explicitly)));
    auto const guardRefused = compiled(Accesses, ParityLayout, limits);
    REQUIRE_FALSE(guardRefused.has_value());
    CHECK(isItsCode(guardRefused.error().requested - (guarded->faultSites.size() * sizeof(FaultSite)),
                    functionBytesOf(*guarded)));
    CHECK(guardRefused.error().limit == 1);
    limits.artifactBytesPerMemoryAccess = sizeof(FaultSite);
    auto const allowed = compiled(Accesses, ParityLayout, limits);
    REQUIRE_FALSE(allowed.has_value());
    CHECK(allowed.error().limit == 1 + (AccessesAccesses * sizeof(FaultSite)));
}

TEST_CASE("FaultSites.denseAccessesFitInBothModes")
{
    // A module of little but accesses, under a cap of exactly what its explicit compile's largest check
    // needs: the allowance per access holds the guard-page compile's sites where the layout elides every
    // check (Wasmtime's), so it compiles in both modes. IndexOnly keeps a checkMemoryIndex per access, which
    // closes a widening window where the explicit compile's checkMemory widens one over several: its code
    // outgrows the explicit one's, so it is held to the default caps; and without the allowance it is
    // refused.
    constexpr auto Dense = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32)
    (i32.store (local.get 0) (i32.load offset=4 (local.get 0)))
    (i32.store offset=8 (local.get 0) (i32.load offset=12 (local.get 0)))
    (i32.store offset=16 (local.get 0) (i32.load offset=20 (local.get 0)))
    (i32.store offset=24 (local.get 0) (i32.load offset=28 (local.get 0)))
    (i32.store offset=32 (local.get 0) (i32.load offset=36 (local.get 0)))
    (i32.store offset=40 (local.get 0) (i32.load offset=44 (local.get 0)))
    (i32.store offset=48 (local.get 0) (i32.load offset=52 (local.get 0)))
    (i32.store offset=56 (local.get 0) (i32.load offset=60 (local.get 0)))
    (i32.load offset=64 (local.get 0))))
)" };
    constexpr auto DenseAccesses = uint64_t { 17 };
    constexpr auto IndexOnly = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 32 } << 20,
                                                                .guardBytes = uint64_t { 32 } << 20 };
    // Both x86-64 ABIs, whatever the host: Windows' prologues and unwind table shift the pads.
    auto const abi = GENERATE(isoline::compiler::machine::OperatingSystemAbi::SystemV,
                              isoline::compiler::machine::OperatingSystemAbi::Windows);
    CAPTURE(std::to_underlying(abi));
    auto const explicitCheck = largestCheckOf(Dense, std::nullopt, abi);
    auto limits = isoline::compiler::CompileLimits {};
    limits.artifactBytesFloor = explicitCheck;
    limits.artifactBytesCeiling = limits.artifactBytesFloor;
    REQUIRE(compiled(Dense, std::nullopt, limits, abi).has_value());
    auto const guarded = compiled(Dense, ParityLayout, limits, abi);
    REQUIRE(guarded.has_value());
    CHECK(guarded->faultSites.size() == DenseAccesses);
    CHECK(largestCheckOf(Dense, ParityLayout, abi) <= explicitCheck + (DenseAccesses * sizeof(FaultSite)));
    auto const indexOnly = compiled(Dense, IndexOnly, {}, abi);
    REQUIRE(indexOnly.has_value());
    CHECK(indexOnly->faultSites.size() == DenseAccesses);
    // Under the explicit compile's exact cap without the allowance, IndexOnly is refused.
    auto withoutAllowance = limits;
    withoutAllowance.artifactBytesPerMemoryAccess = 0;
    auto const refused = compiled(Dense, IndexOnly, withoutAllowance, abi);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::ArtifactTooLarge);
}

TEST_CASE("FaultSites.digestCoversEverySite")
{
    // The determinism digest hashes each site's every field and the trap exit they resume at: moving one
    // site, or changing anything it records, or the trap exit, changes the digest.
    auto const code = compiled(Accesses, ParityLayout);
    REQUIRE(code.has_value());
    REQUIRE_FALSE(code->faultSites.empty());
    auto const digest = isoline::compiler::testing::digestOf(*code);
    auto const changed = [&](auto change) {
        auto copy = *code;
        change(copy.faultSites.back());
        return isoline::compiler::testing::digestOf(copy) != digest;
    };
    CHECK(changed([](FaultSite& site) { ++site.codeOffset; }));
    CHECK(changed([](FaultSite& site) { ++site.memory; }));
    CHECK(changed([](FaultSite& site) { site.trap = TrapCode::Unreachable; }));
    CHECK(changed([](FaultSite& site) { site.stepCountdown.kind = FaultSiteLocationKind::FrameSlot; }));
    CHECK(changed([](FaultSite& site) { ++site.stepCountdown.registerNumber; }));
    CHECK(changed([](FaultSite& site) { site.stepCountdown.frameDisplacement = -8; }));
    auto fewer = *code;
    fewer.faultSites.pop_back();
    CHECK(isoline::compiler::testing::digestOf(fewer) != digest);
    // And where every site resumes: the trap exit.
    auto moved = *code;
    ++moved.trapExitOffset;
    CHECK(isoline::compiler::testing::digestOf(moved) != digest);
}

namespace
{

/// Whether a function stores the polled countdown before or after its one access through a guard-page guard.
enum class CountdownStore : uint8_t
{
    AfterTheAccess,  ///< The access finds the countdown unstored.
    BeforeTheAccess, ///< The access finds it stored.
    NamedToTraps,    ///< The access finds it named to the block's trap paths (trapCountdown), not stored.
};

/// What a test function's load takes its address from.
enum class LoadAddress : uint8_t
{
    Guarded,    ///< unguardedAddress: a guard-page guard, so the load may fault.
    MemoryBase, ///< Memory 0's base itself: no guard's, which the verifier refuses.
};

/// A function that polls, then loads through unguardedAddress (or @p from), the polled countdown stored per
/// @p store.
struct GuardedLoad
{
    std::pmr::monotonic_buffer_resource memory {};
    isoline::compiler::intermediate::Function function { memory };
    uint32_t load = 0; ///< The load's instruction index.

    explicit GuardedLoad(CountdownStore store, LoadAddress from = LoadAddress::Guarded)
    {
        using isoline::compiler::intermediate::ContextValue;
        using isoline::compiler::intermediate::Operation;
        using isoline::compiler::intermediate::Type;
        auto builder = isoline::compiler::intermediate::Builder { function };
        auto const entry = builder.createBlock();
        builder.switchTo(entry);
        auto const index = builder.addParameter(entry, Type::I32);
        auto const countdown =
            builder.emit(Operation::LoadContext,
                         std::array { Type::I64 },
                         {},
                         std::array<uint64_t, 2> { std::to_underlying(ContextValue::StepCountdown),
                                                   std::to_underlying(Type::I64) })[0];
        auto const flag = builder.emit(Operation::InterruptFlagAddress, std::array { Type::Pointer }, {})[0];
        auto const polled = builder.emit(Operation::Poll,
                                         std::array { Type::I64 },
                                         std::array { countdown, flag },
                                         std::array { uint64_t { 1 } })[0];
        auto const storeCountdown = [&] {
            std::ignore =
                builder.emit(Operation::StoreContext,
                             {},
                             std::array { polled },
                             std::array { uint64_t { std::to_underlying(ContextValue::StepCountdown) } });
        };
        if (store == CountdownStore::BeforeTheAccess)
            storeCountdown();
        if (store == CountdownStore::NamedToTraps)
            std::ignore = builder.emit(Operation::TrapCountdown, {}, std::array { polled }, {});
        auto const base =
            builder.emit(Operation::LoadContext,
                         std::array { Type::Pointer },
                         {},
                         std::array<uint64_t, 2> { std::to_underlying(ContextValue::Memory0Base),
                                                   std::to_underlying(Type::Pointer) })[0];
        auto const guarded = builder.emit(Operation::UnguardedAddress,
                                          std::array { Type::Pointer },
                                          std::array { index, base },
                                          std::array<uint64_t, 3> { 0, 0, 4 })[0];
        auto const address = from == LoadAddress::Guarded ? guarded : base;
        load = function.instructionCount();
        std::ignore = builder.emit(Operation::Load,
                                   std::array { Type::I32 },
                                   std::array { address },
                                   std::array<uint64_t, 4> { 0, 4, 0, std::to_underlying(Type::I32) });
        if (store == CountdownStore::AfterTheAccess)
            storeCountdown();
        builder.ret({});
    }
};

} // namespace

TEST_CASE("FaultSites.countdownIsStoredAtEverySite")
{
    // The handler reads the step countdown from the execution state (FaultSiteLocationKind::ExecutionState):
    // translation stores it before every access that may fault, and the verifier holds every pass to it,
    // an access through a guard-page guard being a trap site like any check. The same function with the
    // store before the access verifies.
    auto const pageSizes = std::array { isoline::binary::DefaultPageSizeLog2 };
    auto const unstored = GuardedLoad { CountdownStore::AfterTheAccess };
    auto const refused = isoline::compiler::intermediate::verify(unstored.function, {}, pageSizes);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::intermediate::VerifierErrorCode::CountdownNotStored);
    CHECK(refused.error().instruction == unstored.load);
    auto const stored = GuardedLoad { CountdownStore::BeforeTheAccess };
    CHECK(isoline::compiler::intermediate::verify(stored.function, {}, pageSizes).has_value());
}

TEST_CASE("FaultSites.aCountdownNamedToTheAccessServesIt")
{
    // A faulting access is a trap site like any check: a countdown named to the block's trap sites
    // (trapCountdown) serves it, since the fault handler reads it from the register its site records.
    auto const pageSizes = std::array { isoline::binary::DefaultPageSizeLog2 };
    auto const named = GuardedLoad { CountdownStore::NamedToTraps };
    CHECK(isoline::compiler::intermediate::verify(named.function, {}, pageSizes).has_value());
}

TEST_CASE("FaultSites.translationNamesTheCountdownToAFaultingAccess")
{
    // In a loop the countdown is the header's parameter: an access the guard pages guard follows a
    // trapCountdown of it, and nothing in the loop stores it to the execution state; only the return after
    // the loop's last poll does.
    auto const selected = selectOf(
        moduleOf(loop(code({ localGet(0), memoryAccess(0x28, 2, 0), { 0x1A }, localGet(1), brIf(0) }))),
        guardPages());
    auto const& function = *selected->translated->function;
    auto loads = std::size_t { 0 };
    auto lastPoll = uint32_t { 0 };
    auto stores = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto const operation = function.instruction(index).operation;
        if (operation == isoline::compiler::intermediate::Operation::Poll)
            lastPoll = index;
        if (operation == isoline::compiler::intermediate::Operation::StoreContext)
            stores.push_back(index);
        if (operation != isoline::compiler::intermediate::Operation::Load)
            continue;
        ++loads;
        auto named = false;
        for (auto const before: std::views::iota(uint32_t { 0 }, index) | std::views::reverse)
        {
            auto const earlier = function.instruction(before).operation;
            if (earlier == isoline::compiler::intermediate::Operation::TrapCountdown)
            {
                named = true;
                break;
            }
            if (earlier == isoline::compiler::intermediate::Operation::Poll)
                break;
        }
        CHECK(named);
    }
    CHECK(loads == 1);
    REQUIRE(lastPoll != 0);
    CHECK(std::ranges::all_of(stores, [&](uint32_t store) { return store > lastPoll; }));
}

TEST_CASE("FaultSites.aLoopsFaultingAccessFindsTheCountdownInARegister")
{
    // The access after a loop's poll records the register the allocator keeps the countdown in there
    // (machine::MemoryOperand::countdown), never the execution state, which holds a stale one; the access
    // at entry, where the state holds the live countdown, records the state. The register recorded is the
    // one the allocator gave the access's countdown operand; whether it holds the countdown is the
    // AssignmentChecker's, and GuardPages.guardTrapMatchesTheReferenceExactly's (exact steps after a loop).
    auto const access = code({ localGet(0), memoryAccess(0x28, 2, 0), { 0x1A } });
    auto selected =
        selectOf(moduleOf(code({ access, loop(code({ access, localGet(1), brIf(0) })) })), guardPages());
    auto const encoding = encodingOf(*selected);
    REQUIRE(encoding.faultSites.size() == 2);
    CHECK(encoding.faultSites[0].stepCountdown.kind == FaultSiteLocationKind::ExecutionState);
    auto const& looped = encoding.faultSites[1].stepCountdown;
    CHECK(looped.kind == FaultSiteLocationKind::Register);
    auto const roles = isoline::compiler::x86_64::X64RegisterRoles;
    CHECK(looped.registerNumber != roles.executionState);
    CHECK(looped.registerNumber != roles.instanceContext);
    CHECK(looped.registerNumber < 16);
    // The one access naming an allocated countdown is the loop's, and its register is the one recorded.
    auto const& function = *selected->function;
    auto countdowns = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& operand: function.operands(index))
            if (auto const* address = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand);
                address && address->faultMode == FaultMode::MayFault
                && address->countdown.kind == isoline::compiler::machine::RegisterKind::Physical)
                countdowns.push_back(address->countdown.number);
    REQUIRE(countdowns.size() == 1);
    CHECK(looped.registerNumber == countdowns.front());
}

TEST_CASE("FaultSites.theCheckerHoldsTheCountdownRegisterToTheCountdown")
{
    // The register an access names for its countdown is a read like its base and index: the allocation
    // checker holds it to the countdown's value there, and refuses the loop's access naming another register.
    auto const access = code({ localGet(0), memoryAccess(0x28, 2, 0), { 0x1A } });
    auto const module = moduleOf(code({ access, loop(code({ access, localGet(1), brIf(0) })) }));
    auto const before = selectOf(module, guardPages());
    auto after = selectOf(module, guardPages());
    auto& memory = after->translated->memory;
    auto const frameCost = after->translated->module->frameCost(0);
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = allocator.allocate(*after->function,
                                          *after->target,
                                          frameCost,
                                          isoline::compiler::x86_64::testing::neverInterrupted,
                                          *allocationArena);
    REQUIRE(frame.has_value());
    auto const check = [&] {
        return isoline::compiler::registerallocation::testing::checkAssignment(
            *before->function, *after->function, *after->target, *frame, frameCost, memory);
    };
    REQUIRE(check().has_value());
    auto& function = *after->function;
    auto tampered = false;
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto& operand: function.operands(index))
            if (auto* address = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand);
                address && address->faultMode == FaultMode::MayFault
                && address->countdown.kind == isoline::compiler::machine::RegisterKind::Physical)
            {
                address->countdown.number ^= 1U;
                tampered = true;
            }
    REQUIRE(tampered);
    auto const checked = check();
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().kind
          == isoline::compiler::registerallocation::testing::AssignmentFaultKind::WrongValue);
}

TEST_CASE("FaultSites.anUnguardedAccessIsNoTrapSite")
{
    // A load of a pointer no guard defined is no trap site for the countdown (it finds the countdown unstored
    // and passes that check); the guards' check refuses it.
    auto const pageSizes = std::array { isoline::binary::DefaultPageSizeLog2 };
    auto const unguarded = GuardedLoad { CountdownStore::AfterTheAccess, LoadAddress::MemoryBase };
    auto const refused = isoline::compiler::intermediate::verify(unguarded.function, {}, pageSizes);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::intermediate::VerifierErrorCode::UnguardedAddress);
}

namespace
{

/// A module of one function (param i32) with @p body and one memory, (memory 1 1), shared as @p sharing
/// says.
isoline::compiler::translation::testing::ModuleBuilder sharedModuleOf(
    isoline::binary::testing::Bytes const& body,
    isoline::binary::Sharing sharing = isoline::binary::Sharing::Shared)
{
    auto builder = isoline::compiler::translation::testing::ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I32 }, .results = {} });
    builder.function(0, {}, body);
    builder.memory(isoline::binary::MemoryType { .limits = { .min = 1, .max = 1 }, .sharing = sharing });
    return builder;
}

/// How many compares @p encoding holds: rows named Cmp….
std::size_t comparesOf(Encoding const& encoding)
{
    return static_cast<std::size_t>(std::ranges::count_if(encoding.trace, [](TraceEntry const& entry) {
        return encodingRow(entry.mnemonic).name.starts_with("Cmp");
    }));
}

/// Whether an atomic access's result is read: an unused read-modify-write may take a form without a result.
enum class AtomicResult : uint8_t
{
    Unused,
    Used,
};

/// The fault sites x86-64 records for atomic access @p row of a shared memory, its result @p result: one per
/// access, two for a read-modify-write lowered as a lock cmpxchg loop, which loads first.
uint64_t x64SitesOf(isoline::binary::AtomicAccessRow const& row, AtomicResult result)
{
    using isoline::binary::AtomicOperation;
    if (row.operation == AtomicOperation::Load || row.operation == AtomicOperation::Store
        || row.operation == AtomicOperation::CompareExchange)
        return 1;
    auto const& lowering = isoline::compiler::x86_64::atomicReadModifyWriteRowOf(row.operation);
    auto const widthIndex = static_cast<std::size_t>(std::countr_zero(row.widthBytes));
    if (result == AtomicResult::Unused
        && lowering.unused[widthIndex] != isoline::compiler::x86_64::Mnemonic::Ud2)
        return 1;
    return lowering.lowering == isoline::compiler::x86_64::AtomicLowering::CompareExchangeLoop ? 2 : 1;
}

/// @p opcode's sample (translation::testing::atomicSampleOf()), its result, if any, read @p result: dropped,
/// or tested by a br_if out of the function, so that no pass removes its use.
std::optional<isoline::binary::testing::Bytes> atomicSampleWith(isoline::binary::Opcode opcode,
                                                                AtomicResult result)
{
    auto sample = isoline::compiler::translation::testing::atomicSampleOf(opcode, 0);
    auto const operands = isoline::binary::atomicMemoryOperandsOf(opcode);
    if (!sample || !operands || !operands->result || result == AtomicResult::Unused)
        return sample;
    sample->pop_back(); // its drop
    auto const eqz =
        *operands->result == isoline::binary::ValueKind::I64 ? uint8_t { 0x50 } : uint8_t { 0x45 };
    return code({ *sample, { eqz, 0x0D, 0x00 } });
}

} // namespace

TEST_CASE("GuardMode.sharedIndexCheckElided")
{
    // A shared memory reserves the memory32 index range and the guard in guard mode, whatever the layout's
    // reservation (D4): its accesses elide the index check where an unshared memory's keep it (IndexOnly
    // under a reservation short of 4 GiB), and the store must provide that reach.
    using isoline::runtime::BoundsStrategy;
    auto const capped = std::optional { isoline::runtime::MemoryLayout {
        .reservationBytes = uint64_t { 32 } << 20, .guardBytes = uint64_t { 32 } << 20 } };
    auto const unshared = isoline::binary::MemoryType { .limits = { .min = 1, .max = 2 } };
    auto shared = unshared;
    shared.sharing = isoline::binary::Sharing::Shared;
    auto const load = isoline::runtime::MemoryAccess { .offset = 0, .size = 4 };
    using isoline::runtime::StoreFaultAtomicity;
    CHECK(isoline::runtime::boundsStrategyFor(capped, unshared, load, StoreFaultAtomicity::MayTear)
          == BoundsStrategy::IndexOnly);
    CHECK(isoline::runtime::boundsStrategyFor(capped, shared, load, StoreFaultAtomicity::MayTear)
          == BoundsStrategy::Elided);
    CHECK(isoline::runtime::strategyRuleFor(capped, shared, load, StoreFaultAtomicity::MayTear)
          == isoline::runtime::StrategyRule::WholeIndexRange);
    CHECK(isoline::runtime::memoryRequirementsFor(capped, shared).reachBytes
          == (uint64_t { 1 } << 32) + capped->guardBytes);
    // In explicit mode, and for a memory64, nothing changes.
    CHECK(isoline::runtime::boundsStrategyFor(std::nullopt, shared, load, StoreFaultAtomicity::MayTear)
          == BoundsStrategy::Explicit);
    // Compiled: the shared memory's load is its own fault site, its index never compared; the unshared one's
    // is compared first, one compare more (the prologue's and the poll's are both functions' alike).
    auto options = guardPages();
    options.translation.guardLayout = *capped;
    auto const body = code({ localGet(0), memoryAccess(0x28, 2, 0), isoline::binary::testing::drop() });
    auto selected = selectOf(sharedModuleOf(body), options);
    auto const encoding = encodingOf(*selected);
    CHECK(encoding.faultSites.size() == 1);
    auto unsharedSelected = selectOf(sharedModuleOf(body, isoline::binary::Sharing::Unshared), options);
    CHECK(comparesOf(encodingOf(*unsharedSelected)) == comparesOf(encoding) + 1);
}

TEST_CASE("GuardMode.everyAtomicIsAFaultSite")
{
    // Under guard pages every atomic access of a shared memory is checked by its fault, not by a compare:
    // each instruction that reaches its bytes records a site of memory 0, a loop's load and its lock cmpxchg
    // both, each at an instruction with a memory operand (Arm64GuardMode.everyAtomicIsAFaultSite: the LL/SC
    // halves).
    // Each with its result unused and used: a used and, or or xor is the loop, an unused one a lock and, or
    // or xor.
    for (auto const result: { AtomicResult::Unused, AtomicResult::Used })
        for (auto const& row: isoline::binary::AtomicAccessTable)
        {
            auto const& info = isoline::binary::OpcodeTable[std::to_underlying(row.opcode)];
            INFO(info.text << (result == AtomicResult::Used ? ", used" : ", unused"));
            auto const body = atomicSampleWith(row.opcode, result);
            REQUIRE(body.has_value());
            auto selected = selectOf(sharedModuleOf(*body), guardPages());
            auto const encoding = encodingOf(*selected);
            CHECK(encoding.faultSites.size() == x64SitesOf(row, result));
            for (auto const& site: encoding.faultSites)
            {
                CHECK(site.memory == 0);
                CHECK(site.trap == TrapCode::OutOfBoundsMemoryAccess);
                auto const entry =
                    std::ranges::find(encoding.trace, uint64_t { site.codeOffset }, &TraceEntry::offset);
                REQUIRE(entry != encoding.trace.end());
                CHECK(accessesMemory(entry->mnemonic));
            }
        }
}
