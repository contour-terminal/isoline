// SPDX-License-Identifier: Apache-2.0
// arm64's guard-page rows (P6 Task 16, P7's seams): the guard-page guards' sequences, the fault sites every
// access that may fault records, and the target row's register roles the fault handler reads.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/FoldRules.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::compiler::FaultMode;
using isoline::compiler::FaultSite;
using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
using isoline::compiler::arm64::ConditionCode;
using isoline::compiler::arm64::SelectionRowId;
using isoline::compiler::arm64::testing::SelectionOptions;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::FaultSiteLocationKind;
using isoline::compiler::machine::IndexExtension;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::RegisterKind;
using isoline::compiler::machine::RegisterName;
using isoline::runtime::MemoryLayout;
using isoline::runtime::TrapCode;

namespace
{

/// A layout whose reservation holds every i32 index: no access is checked (Elided).
constexpr auto WholeLayout =
    MemoryLayout { .reservationBytes = uint64_t { 4 } << 30, .guardBytes = uint64_t { 32 } << 20 };

/// A capped layout: every index is checked, its offset left to the guard (IndexOnly).
constexpr auto CappedLayout =
    MemoryLayout { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = uint64_t { 32 } << 20 };

/// Selection under @p layout with arm64's straddling stores, which may tear
/// (runtime::StoreFaultAtomicityTable).
[[nodiscard]] SelectionOptions guardPages(MemoryLayout layout)
{
    auto options = SelectionOptions { .frame = isoline::compiler::arm64::testing::FrameRewrite::None };
    options.translation.guardLayout = layout;
    options.translation.storeAtomicity =
        isoline::runtime::storeFaultAtomicityOf(isoline::platform::Architecture::Arm64);
    return options;
}

/// A function selected, allocated and encoded alone: its machine function, its code and its fault sites.
struct Encoded
{
    std::unique_ptr<isoline::compiler::arm64::testing::Selected> selected; ///< The allocated function.
    std::vector<uint8_t> code;                                             ///< Its code.
    std::vector<FaultSite> sites;                                          ///< Its fault sites.
};

/// The module @p wat's function 0 under @p options, encoded.
[[nodiscard]] Encoded encodedOf(std::string_view wat, SelectionOptions const& options)
{
    auto selected =
        isoline::compiler::arm64::testing::selectOf(isoline::compiler::arm64::testing::bytesOf(wat), options);
    auto& function = *selected->function;
    auto& memory = selected->translated->memory;
    auto const target = isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(options.features));
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame =
        isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        }.allocate(function,
                   target,
                   selected->translated->module->frameCost(0),
                   isoline::compiler::arm64::testing::neverInterrupted,
                   *allocationArena);
    REQUIRE(frame.has_value());
    auto buffer = isoline::compiler::machine::CodeBuffer { memory };
    auto const labels = std::vector { buffer.createLabel(), buffer.createLabel() };
    auto const encoded =
        target.encode(function,
                      *frame,
                      isoline::compiler::machine::ModuleLabels { .functions = std::span { labels }.first(1),
                                                                 .trapExit = labels[1] },
                      buffer,
                      isoline::compiler::arm64::testing::neverInterrupted);
    REQUIRE(encoded.has_value());
    return Encoded { .selected = std::move(selected),
                     .code = std::vector<uint8_t>(buffer.bytes().begin(), buffer.bytes().end()),
                     .sites =
                         std::vector<FaultSite>(buffer.faultSites().begin(), buffer.faultSites().end()) };
}

/// The instruction word at @p offset of @p code.
[[nodiscard]] uint32_t wordAt(std::span<uint8_t const> code, uint32_t offset)
{
    REQUIRE(offset + 4 <= code.size());
    auto word = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        word |= uint32_t { code[offset + index] } << (8 * index);
    return word;
}

/// Whether @p word is a load or a store of a general or SIMD register (A64's load/store class: op0 x1x0).
[[nodiscard]] constexpr bool isLoadOrStore(uint32_t word) noexcept
{
    return (word & 0x0A00'0000U) == 0x0800'0000U;
}

/// Whether load or store @p word reads (its opc's low bit, or a signed load's high one).
[[nodiscard]] constexpr bool isLoad(uint32_t word) noexcept
{
    return ((word >> 22) & 0b11U) != 0;
}

/// Every memory operand of @p function that may fault, in instruction order.
[[nodiscard]] std::vector<MemoryOperand> faultingOperandsOf(
    isoline::compiler::machine::MachineFunction const& function)
{
    auto operands = std::vector<MemoryOperand> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& operand: function.operands(index))
            if (auto const* address = std::get_if<MemoryOperand>(&operand);
                address != nullptr && address->faultMode == FaultMode::MayFault)
                operands.push_back(*address);
    return operands;
}

/// The instructions of @p function whose first operand defines @p name.
[[nodiscard]] std::vector<isoline::compiler::arm64::testing::SelectedInstruction> definitionsOf(
    isoline::compiler::machine::MachineFunction const& function, RegisterName name)
{
    auto found = std::vector<isoline::compiler::arm64::testing::SelectedInstruction> {};
    for (auto const& instruction: isoline::compiler::arm64::testing::instructionsOf(function))
        if (auto const* reg =
                instruction.operands.empty()
                    ? nullptr
                    : std::get_if<isoline::compiler::machine::RegisterOperand>(instruction.operands.data());
            reg != nullptr && reg->name == name && reg->role != isoline::compiler::machine::OperandRole::Use)
            found.push_back(instruction);
    return found;
}

/// The immediate operand @p position of @p instruction.
[[nodiscard]] int64_t immediateAt(isoline::compiler::arm64::testing::SelectedInstruction const& instruction,
                                  std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* value = std::get_if<isoline::compiler::machine::Immediate>(&instruction.operands[position]);
    REQUIRE(value != nullptr);
    return value->value;
}

/// The register operand @p position of @p instruction.
[[nodiscard]] RegisterName registerAt(
    isoline::compiler::arm64::testing::SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* reg =
        std::get_if<isoline::compiler::machine::RegisterOperand>(&instruction.operands[position]);
    REQUIRE(reg != nullptr);
    return reg->name;
}

/// A compile of @p wat through the Compiler for arm64 (compiled, never run), guard-page code under @p layout.
[[nodiscard]] isoline::compiler::CompiledCode compiledFor(std::string_view wat, MemoryLayout layout)
{
    auto const host = isoline::execution::testing::configFor(
        Architecture::Arm64, isoline::runtime::ExecutionMode::Production, {});
    auto const config = isoline::compiler::CompileConfig {
        host.target, host.mode, host.spectre, {}, isoline::compiler::BoundsMode::GuardPages, layout
    };
    auto const target = isoline::compiler::arm64::Arm64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto compiled = isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(
        *isoline::execution::testing::moduleOf(wat), {});
    REQUIRE(compiled.has_value());
    return std::move(*compiled);
}

/// Loads and stores of every width, in a loop and out of one: a byte store and three loads may fault, the two
/// wider stores are checked explicitly (arm64's straddling stores may tear).
constexpr auto Accesses = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32) (local i32)
    (i32.store8 (local.get 0) (i32.const 1))
    (i64.store (i32.add (local.get 0) (i32.const 8)) (i64.const 2))
    (loop $l
      (local.set 1 (i32.add (local.get 1) (i32.load16_u offset=4 (local.get 0))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (f64.store offset=16 (local.get 0) (f64.load offset=24 (local.get 0)))
    (i32.add (local.get 1) (i32.load offset=4000 (local.get 1)))))
)" };

} // namespace

TEST_CASE("Arm64GuardMode.faultSitesCoverEveryMayFaultAccess")
{
    // Every access that may fault records one site, at its load or store, out of bounds in memory 0; nothing
    // else records one. Under both strategies: the index checked (IndexOnly) and nothing checked (Elided).
    auto const layout = GENERATE(CappedLayout, WholeLayout);
    CAPTURE(layout.reservationBytes);
    auto const encoded = encodedOf(Accesses, guardPages(layout));
    auto const faulting = faultingOperandsOf(*encoded.selected->function);
    CHECK(faulting.size() == 4);
    REQUIRE(encoded.sites.size() == faulting.size());
    CHECK(std::ranges::is_sorted(encoded.sites, {}, &FaultSite::codeOffset));
    for (auto const& site: encoded.sites)
    {
        CAPTURE(site.codeOffset);
        CHECK(site.codeOffset % 4 == 0);
        CHECK(isLoadOrStore(wordAt(encoded.code, site.codeOffset)));
        CHECK(site.trap == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(site.memory == 0);
    }
    // The same through the Compiler, whose arm64 row asks the same of translation.
    CHECK(compiledFor(Accesses, layout).faultSites.size() == faulting.size());
}

TEST_CASE("Arm64GuardMode.countdownLocationIsTheAccessRegisterOrTheState")
{
    // The access at entry finds the countdown in the execution state; the loop's finds it in the register the
    // allocator gave its countdown operand, exactly: no pinned register, never sp. No site records a frame
    // slot (machine::memoryAccessFault(): the allocator reloads a spilled countdown into a register), so no
    // sp-relative displacement can reach the handler, which reads a FrameSlot through x29
    // (RegisterRoles::framePointer).
    constexpr auto Loop = std::string_view { R"((module (memory 1)
  (func (param i32 i32)
    (drop (i32.load offset=2 (local.get 0)))
    (loop $l (drop (i32.load offset=2 (local.get 0))) (br_if $l (local.get 1)))))
)" };
    auto const encoded = encodedOf(Loop, guardPages(WholeLayout));
    REQUIRE(encoded.sites.size() == 2);
    CHECK(encoded.sites[0].stepCountdown.kind == FaultSiteLocationKind::ExecutionState);
    auto const& looped = encoded.sites[1].stepCountdown;
    REQUIRE(looped.kind == FaultSiteLocationKind::Register);
    auto const roles = isoline::compiler::arm64::Arm64RegisterRoles;
    CHECK(looped.registerNumber != roles.executionState);
    CHECK(looped.registerNumber != roles.instanceContext);
    CHECK(looped.registerNumber != roles.framePointer);
    CHECK(looped.registerNumber < 31); // x0–x30: 31 would be sp or xzr
    auto countdowns = std::vector<uint32_t> {};
    for (auto const& operand: faultingOperandsOf(*encoded.selected->function))
        if (operand.countdown.kind == RegisterKind::Physical)
            countdowns.push_back(operand.countdown.number);
    REQUIRE(countdowns.size() == 1);
    CHECK(looped.registerNumber == countdowns.front());
    for (auto const& site: encodedOf(Accesses, guardPages(CappedLayout)).sites)
        CHECK(site.stepCountdown.kind != FaultSiteLocationKind::FrameSlot);
    CHECK(isoline::compiler::machine::targetRows()[std::to_underlying(Architecture::Arm64)]
              .registerRoles.framePointer
          == std::to_underlying(isoline::compiler::arm64::GeneralRegister::FramePointer));
}

TEST_CASE("Arm64GuardMode.vectorAccessesFaultAtABaseAlone")
{
    // ld1r, ld1 and st1 of a lane take a base register alone, and ldur of a zero-extended single or double
    // takes it too (vectorAccessBaseOf()); a byte's st1, which cannot straddle, may fault as the loads (a
    // wider store keeps its explicit check, Arm64GuardMode.wideStoresKeepTheExplicitCheck). A guard-page
    // address of a register index (the checked index's [base, index, uxtw] summed into one register first) or
    // of an offset (added to the base first) faults at that base, its operand still one that may fault, so
    // that each access records its site. Under both strategies: the index checked (IndexOnly) and nothing
    // checked (Elided).
    auto const layout = GENERATE(CappedLayout, WholeLayout);
    CAPTURE(layout.reservationBytes);
    for (auto const access: std::to_array<std::string_view>({
             "(drop (v128.load8_splat (local.get 0)))",
             "(drop (v128.load32_splat offset=32 (local.get 0)))",
             "(drop (v128.load16_lane 3 (local.get 0) (v128.const i64x2 0 0)))",
             "(v128.store8_lane offset=48 1 (local.get 0) (v128.const i64x2 0 0))",
             "(drop (v128.load32_zero (local.get 0)))",
             "(drop (v128.load64_zero offset=64 (local.get 0)))",
         }))
    {
        CAPTURE(access);
        auto const encoded =
            encodedOf(std::format("(module (memory 1) (func (param i32) {}))", access), guardPages(layout));
        auto const faulting = faultingOperandsOf(*encoded.selected->function);
        REQUIRE(faulting.size() == 1);
        CHECK(faulting[0].index.kind == RegisterKind::None);
        CHECK(faulting[0].displacement == 0);
        REQUIRE(encoded.sites.size() == 1);
        CHECK(isLoadOrStore(wordAt(encoded.code, encoded.sites[0].codeOffset)));
        CHECK(encoded.sites[0].trap == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("Arm64GuardMode.faultingLoadsFoldOnlyIntoTheirAccess")
{
    // arm64 folds no load into another instruction: a faulting load is a load of its own, its site at it, and
    // stays ahead of a division that may trap (machine::FoldRuleTable: a faulting load passes Pure only).
    CHECK_FALSE(isoline::compiler::machine::canFoldLoadAcross(
        isoline::compiler::intermediate::Effect::MayTrap, FaultMode::MayFault));
    constexpr auto Divided = std::string_view { R"((module (memory 1)
  (func (param i32 i32 i32) (result i32)
    (i32.add (i32.load (local.get 1)) (i32.div_s (local.get 0) (local.get 2)))))
)" };
    auto const encoded = encodedOf(Divided, guardPages(WholeLayout));
    REQUIRE(encoded.sites.size() == 1);
    auto const load = encoded.sites.front().codeOffset;
    CHECK(isLoad(wordAt(encoded.code, load)));
    auto const names = isoline::compiler::arm64::testing::namesOf(*encoded.selected->function);
    auto const loadAt = std::ranges::find(names, std::string_view { "LdrWRegister" });
    auto const divideAt = std::ranges::find(names, std::string_view { "SdivW" });
    REQUIRE(loadAt != names.end());
    REQUIRE(divideAt != names.end());
    CHECK(loadAt < divideAt);
}

TEST_CASE("Arm64GuardMode.wideStoresKeepTheExplicitCheck")
{
    // arm64's straddling stores may tear (runtime::StoreFaultAtomicity::MayTear): a store wider than a byte
    // keeps its explicit check under both strategies, so it records no site; a byte store relies on the
    // guard.
    auto const layout = GENERATE(CappedLayout, WholeLayout);
    CAPTURE(layout.reservationBytes);
    constexpr auto Wide = std::string_view { R"((module (memory 1)
  (func (param i32) (i32.store (local.get 0) (i32.const 1))))
)" };
    constexpr auto Narrow = std::string_view { R"((module (memory 1)
  (func (param i32) (i32.store8 (local.get 0) (i32.const 1))))
)" };
    CHECK(compiledFor(Wide, layout).faultSites.empty());
    CHECK(compiledFor(Narrow, layout).faultSites.size() == 1);
    auto const wide = encodedOf(Wide, guardPages(layout));
    CHECK(wide.selected->statistics.hitsOf(SelectionRowId::CheckMemory)
              + wide.selected->statistics.hitsOf(SelectionRowId::CheckMemoryContained)
          == 1);
    CHECK(wide.sites.empty());
    CHECK(encodedOf(Narrow, guardPages(layout)).sites.size() == 1);
}

TEST_CASE("Arm64GuardMode.aWideStoreCheckServesTheAccessesAfterIt")
{
    // A counter in memory, bumped twice (nestedloop's loop body): the first store's explicit check covers the
    // second load, which takes its pointer, so that the load is forwarded from the store and the second store
    // shares the check. One check and one access left to the guard, the first load: the shape explicit mode
    // has, but for the first load's own address.
    auto const layout = GENERATE(CappedLayout, WholeLayout);
    CAPTURE(layout.reservationBytes);
    constexpr auto Counter = std::string_view { R"((module (memory 1)
  (func (param i32)
    (i32.store offset=8 (local.get 0) (i32.add (i32.load offset=8 (local.get 0)) (i32.const 1)))
    (i32.store offset=8 (local.get 0) (i32.add (i32.load offset=8 (local.get 0)) (i32.const 1)))))
)" };
    auto options = guardPages(layout);
    options.optimization = isoline::compiler::arm64::testing::Optimization::Passes;
    auto const counter = encodedOf(Counter, options);
    CHECK(counter.selected->statistics.hitsOf(SelectionRowId::CheckMemory)
              + counter.selected->statistics.hitsOf(SelectionRowId::CheckMemoryContained)
          == 1);
    CHECK(counter.selected->statistics.hitsOf(SelectionRowId::Store) == 2);
    CHECK(counter.sites.size() == 1);
}

TEST_CASE("Arm64GuardMode.aContainedStoreCheckSelectsNothing")
{
    // Under Wasmtime parity a wide store keeps its check (it may tear) but not its clamp: the reservation and
    // its guard contain every address it can form (runtime::BoundsStrategy::Contained), so it compares and
    // traps, `cmp end, bound; b.hi trap`, with no csel. Capped contains nothing past its reservation, and
    // keeps its csel (no csdb: SpeculationBarrier::None, the default). The store still records no fault site:
    // it traps before it writes.
    constexpr auto Wide = std::string_view { R"((module (memory 1)
  (func (param i32) (i64.store offset=16 (local.get 0) (i64.const 1))))
)" };
    for (auto const layout: { WholeLayout, CappedLayout })
    {
        CAPTURE(layout.reservationBytes);
        auto const contained = layout == WholeLayout;
        auto const selected = isoline::compiler::arm64::testing::selectOf(
            isoline::compiler::arm64::testing::bytesOf(Wide), guardPages(layout));
        CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryContained) == (contained ? 1U : 0U));
        CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemory) == (contained ? 0U : 1U));
        auto const names = isoline::compiler::arm64::testing::namesOf(*selected->function);
        CHECK(std::ranges::count(names, std::string_view { "CselX" }) == (contained ? 0 : 1));
        CHECK(std::ranges::count(names, std::string_view { "Csdb" }) == 0);
        CHECK(std::ranges::count(names, std::string_view { "TrapIf" }) == 1);
        auto const wide = encodedOf(Wide, guardPages(layout));
        CHECK(wide.sites.empty());
    }
    // At offset 0 the unclamped check leaves its address to the store, [base, wIndex, uxtw], as explicit mode
    // does with the Spectre guard off.
    constexpr auto AtZero = std::string_view { R"((module (memory 1)
  (func (param i32) (i64.store (local.get 0) (i64.const 1))))
)" };
    auto const atZero = isoline::compiler::arm64::testing::selectOf(
        isoline::compiler::arm64::testing::bytesOf(AtZero), guardPages(WholeLayout));
    CHECK(atZero->statistics.hitsOf(SelectionRowId::StoreRegisterOffset) == 1);
}

TEST_CASE("Arm64GuardMode.loadsServedByAContainedStoreCheckStayUnclamped")
{
    // nestedloop's counter under Wasmtime parity: the first load keeps its own unguarded address, the second
    // takes the first store's checked pointer (bounds-check elimination), and nothing in the function clamps.
    // That is safe under misspeculation: the store's check covers the second load's bytes, of the same index
    // and an end no further, so the reservation and its guard contain the load's address by the same proof
    // that elided its own guard. A byte read further on moves on from the pointer by guardAddress, which
    // keeps no select of a check that has none. Capped clamps the store's pointer, and its guardAddress too.
    constexpr auto Counter = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32)
    (i32.store offset=8 (local.get 0) (i32.add (i32.load offset=8 (local.get 0)) (i32.const 1)))
    (i32.store offset=8 (local.get 0) (i32.add (i32.load offset=8 (local.get 0)) (i32.const 1)))
    (i32.load8_u offset=10 (local.get 0))))
)" };
    for (auto const layout: { WholeLayout, CappedLayout })
    {
        CAPTURE(layout.reservationBytes);
        auto const contained = layout == WholeLayout;
        auto options = guardPages(layout);
        options.optimization = isoline::compiler::arm64::testing::Optimization::Passes;
        auto const selected = isoline::compiler::arm64::testing::selectOf(
            isoline::compiler::arm64::testing::bytesOf(Counter), options);
        CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryContained) == (contained ? 1U : 0U));
        CHECK(selected->statistics.hitsOf(SelectionRowId::GuardAddress) == 1);
        auto const names = isoline::compiler::arm64::testing::namesOf(*selected->function);
        auto const clamps = std::ranges::count(names, std::string_view { "CselX" });
        if (contained)
            CHECK(clamps == 0);
        else
            CHECK(clamps >= 2); // the store's pointer, and guardAddress's
        // The first load alone may fault: every other access goes through the store's check.
        CHECK(encodedOf(Counter, options).sites.size() == 1);
    }
}

TEST_CASE("Arm64GuardMode.indexOnlyClampsTheIndex")
{
    // P7's clamp of the index, not the address: `cmp bound, wIndex, uxtw; b.ls trap; csel wOwn, wIndex, wzr,
    // hi`, and csdb under SpeculationBarrier::AfterClamp, then the access [base + uxtw(own) + offset]; a
    // misspeculated access reads base + offset, which the guard holds. A dominated access of the same index
    // reuses the clamped index: no compare of its own.
    constexpr auto Two = std::string_view { R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0)))))
)" };
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    INFO("barrier " << int { std::to_underlying(barrier) });
    auto options = guardPages(CappedLayout);
    options.speculationBarrier = barrier;
    options.optimization =
        isoline::compiler::arm64::testing::Optimization::Passes; // bounds-check elimination
    // Read before allocation, while every virtual register has its one definition.
    auto const selected =
        isoline::compiler::arm64::testing::selectOf(isoline::compiler::arm64::testing::bytesOf(Two), options);
    auto const& function = *selected->function;
    CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryIndex) == 1);
    CHECK(selected->statistics.hitsOf(SelectionRowId::ClampAddress) == 1);
    auto const names = isoline::compiler::arm64::testing::namesOf(function);
    CHECK(std::ranges::count(names, std::string_view { "SubsExtendedX" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "CselW" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "Csdb" })
          == (barrier == SpeculationBarrier::AfterClamp ? 1 : 0));
    auto const instructions = isoline::compiler::arm64::testing::instructionsOf(function);
    auto const compare = std::ranges::find(instructions,
                                           std::string_view { "SubsExtendedX" },
                                           &isoline::compiler::arm64::testing::SelectedInstruction::name);
    auto const clamp = std::ranges::find(instructions,
                                         std::string_view { "CselW" },
                                         &isoline::compiler::arm64::testing::SelectedInstruction::name);
    REQUIRE(compare != instructions.end());
    REQUIRE(clamp != instructions.end());
    REQUIRE(compare < clamp);
    // The compare reads the index through uxtw; the select keeps it where the trap is not taken (hi), 0 else.
    CHECK(immediateAt(*compare, 3) == isoline::compiler::arm64::UnsignedExtendWord);
    CHECK(registerAt(*clamp, 1) == registerAt(*compare, 2));
    CHECK(immediateAt(*clamp, 3) == std::to_underlying(ConditionCode::Higher));
    CHECK((std::ranges::next(clamp)->name == "Csdb") == (barrier == SpeculationBarrier::AfterClamp));
    // Both accesses read the clamped index: the first at [base, wOwn, uxtw], the second through its add.
    auto const own = registerAt(*clamp, 0);
    auto const faulting = faultingOperandsOf(function);
    REQUIRE(faulting.size() == 2);
    CHECK(faulting[0].index == own);
    CHECK(faulting[0].extension == IndexExtension::ZeroExtend32);
    CHECK(faulting[0].displacement == 0);
    auto const sums = definitionsOf(function, faulting[1].base);
    REQUIRE(sums.size() == 1);
    CHECK(sums.front().name == "AddExtendedX");
    CHECK(registerAt(sums.front(), 2) == own);
    CHECK(faulting[1].displacement == 8);
    CHECK(encodedOf(Two, options).sites.size() == 2);
}

TEST_CASE("Arm64GuardMode.indexOnlyWithoutSpectreLeavesTheIndex")
{
    // With the Spectre guard off, IndexOnly compares and traps, and the access reads the index itself: no
    // select, no csdb.
    auto options = guardPages(CappedLayout);
    options.spectre = SpectreGuard::Disabled;
    auto const selected = isoline::compiler::arm64::testing::selectOf(
        isoline::compiler::arm64::testing::bytesOf(Accesses), options);
    CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryIndex) > 0);
    auto const names = isoline::compiler::arm64::testing::namesOf(*selected->function);
    CHECK(std::ranges::count(names, std::string_view { "SubsExtendedX" }) > 0);
    CHECK(std::ranges::count(names, std::string_view { "CselW" }) == 0);
    CHECK(std::ranges::count(names, std::string_view { "Csdb" }) == 0);
    for (auto const& operand: faultingOperandsOf(*selected->function))
        if (operand.index.kind != RegisterKind::None)
            CHECK(operand.extension == IndexExtension::ZeroExtend32);
}

TEST_CASE("Arm64GuardMode.elidedUsesTheLowWord")
{
    // Every Elided access reads its index's low word alone (uxtw), whatever the register's high half holds:
    // [base, wIndex, uxtw], or an add of the base and the index through uxtw.
    // GuardPages.wrappedIndexUsesTheLowWord runs it: a wrapped 0x1'0000'0010 reads address 16.
    // Read before allocation, while every virtual register has its one definition.
    auto const selected = isoline::compiler::arm64::testing::selectOf(
        isoline::compiler::arm64::testing::bytesOf(Accesses), guardPages(WholeLayout));
    auto const& function = *selected->function;
    CHECK(selected->statistics.hitsOf(SelectionRowId::UnguardedAddress) > 0);
    CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryIndex) == 0);
    auto const faulting = faultingOperandsOf(function);
    REQUIRE_FALSE(faulting.empty());
    for (auto const& operand: faulting)
    {
        if (operand.index.kind != RegisterKind::None)
        {
            CHECK(operand.extension == IndexExtension::ZeroExtend32);
            continue;
        }
        // An offset past ldur's reach adds to the sum once more: follow it back to the add of the index.
        auto base = operand.base;
        auto definitions = definitionsOf(function, base);
        REQUIRE(definitions.size() == 1);
        if (definitions.front().name == "AddImmediateX" || definitions.front().name == "AddX")
        {
            base = registerAt(definitions.front(), 1);
            definitions = definitionsOf(function, base);
            REQUIRE(definitions.size() == 1);
        }
        CHECK(definitions.front().name == "AddExtendedX");
        CHECK(immediateAt(definitions.front(), 3) == isoline::compiler::arm64::UnsignedExtendWord);
    }
}

TEST_CASE("Arm64GuardMode.faultRowMatchesTheRegisterFile")
{
    // The target row's register roles, which the fault handler reads a faulting context by, are the register
    // file's: x28 the execution state, x27 the instance context, x29 the frame pointer.
    auto const& row = isoline::compiler::machine::targetRows()[std::to_underlying(Architecture::Arm64)];
    REQUIRE(row.architecture == Architecture::Arm64);
    CHECK(row.guardPages == isoline::compiler::machine::GuardPageOffer::Offered);
    using isoline::compiler::arm64::GeneralRegister;
    using isoline::compiler::arm64::RegisterRole;
    auto const roleOf = [](GeneralRegister reg) {
        return isoline::compiler::arm64::GeneralRegisterTable[std::to_underlying(reg)].role;
    };
    CHECK(roleOf(static_cast<GeneralRegister>(row.registerRoles.executionState))
          == RegisterRole::ExecutionState);
    CHECK(roleOf(static_cast<GeneralRegister>(row.registerRoles.instanceContext))
          == RegisterRole::InstanceContext);
    CHECK(row.registerRoles.executionState == 28);
    CHECK(row.registerRoles.instanceContext == 27);
    CHECK(row.registerRoles.framePointer == 29);
    CHECK(row.registerRoles.framePointer == std::to_underlying(GeneralRegister::FramePointer));
}

TEST_CASE("Arm64GuardMode.offsetsFoldIntoTheScaledForm")
{
    // An Elided access adds the base and the index (uxtw), then reaches its offset from the sum in the access
    // itself: ldur's ±255, else the scaled ldr/str's unsigned 12 bits in units of the access's size, where
    // the offset is a multiple of it; only past both is the offset added first. At each boundary and just
    // past it: the access word (its registers masked) and what computes its base.
    struct Case
    {
        std::string_view access; ///< The access, the index in local 0.
        uint32_t word;           ///< Its word, Rn and Rt cleared.
        bool folded;             ///< Whether its base is the add of the index itself.
    };
    auto const [access, word, folded] = GENERATE(
        Case { .access = "(i64.load offset=255 (local.get 0)) drop",
               .word = 0xf840'0000U | (255U << 12),
               .folded = true },
        Case { .access = "(i64.load offset=256 (local.get 0)) drop",
               .word = 0xf940'0000U | (32U << 10),
               .folded = true },
        Case { .access = "(i64.load offset=32760 (local.get 0)) drop",
               .word = 0xf940'0000U | (4095U << 10),
               .folded = true },
        Case {
            .access = "(i64.load offset=32768 (local.get 0)) drop", .word = 0xf840'0000U, .folded = false },
        Case { .access = "(i64.load offset=260 (local.get 0)) drop", .word = 0xf840'0000U, .folded = false },
        Case { .access = "(i32.load8_u offset=4095 (local.get 0)) drop",
               .word = 0x3940'0000U | (4095U << 10),
               .folded = true },
        Case {
            .access = "(i32.load8_u offset=4096 (local.get 0)) drop", .word = 0x3840'0000U, .folded = false },
        Case { .access = "(f64.load offset=4096 (local.get 0)) drop",
               .word = 0xfd40'0000U | (512U << 10),
               .folded = true },
        Case { .access = "(i32.store8 offset=4095 (local.get 0) (local.get 1))",
               .word = 0x3900'0000U | (4095U << 10),
               .folded = true },
        Case { .access = "(i32.store8 offset=4096 (local.get 0) (local.get 1))",
               .word = 0x3800'0000U,
               .folded = false });
    CAPTURE(access);
    auto const wat = std::format("(module (memory 1) (func (param i32 i32) {}))", access);
    auto const encoded = encodedOf(wat, guardPages(WholeLayout));
    REQUIRE(encoded.sites.size() == 1);
    auto const offset = encoded.sites.front().codeOffset;
    REQUIRE(offset >= 4);
    auto const accessWord = wordAt(encoded.code, offset);
    CHECK((accessWord & ~0x3ffU) == word);
    auto const before = wordAt(encoded.code, offset - 4);
    auto const addsTheIndex = (before & 0xffe0'fc00U) == 0x8b20'4000U; // add xd, xn, wm, uxtw
    CHECK(addsTheIndex == folded);
    if (!folded) // the offset added to the sum: add (immediate) or add (shifted register)
        CHECK(((before & 0xff00'0000U) == 0x9100'0000U || (before & 0xff20'0000U) == 0x8b00'0000U));
}

namespace
{

/// A module of one function that runs threads instruction @p opcode once on a shared memory, at address 0,
/// its operands zero, its result dropped.
[[nodiscard]] std::string sharedAtomicWat(isoline::binary::Opcode opcode)
{
    auto const operands = isoline::binary::atomicMemoryOperandsOf(opcode);
    REQUIRE(operands.has_value());
    auto access =
        std::format("({} (i32.const 0)", isoline::binary::OpcodeTable[std::to_underlying(opcode)].text);
    for (auto const kind: std::span { operands->operands }.first(operands->operandCount))
        access += kind == isoline::binary::ValueKind::I64 ? " (i64.const 0)" : " (i32.const 0)";
    access += ")";
    if (operands->result)
        access = std::format("(drop {})", access);
    return std::format("(module (memory 1 1 shared) (func {}))", access);
}

} // namespace

TEST_CASE("Arm64GuardMode.everyAtomicIsAFaultSite")
{
    // Under guard pages every atomic access of a shared memory is checked by its fault: each instruction that
    // reaches its bytes records a site of memory 0, an LL/SC loop's ldaxr and stlxr both (two sites, a load
    // and a store), FEAT_LSE's single instruction once, ldar and stlr once. Under both strategies, and with
    // and without FEAT_LSE.
    using isoline::binary::AtomicOperation;
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto const layout = GENERATE(CappedLayout, WholeLayout);
    auto const features = GENERATE(CpuFeatures {}, CpuFeatures {}.with(CpuFeature::Lse));
    CAPTURE(layout.reservationBytes, features.contains(CpuFeature::Lse));
    for (auto const& row: isoline::binary::AtomicAccessTable)
    {
        INFO(isoline::binary::OpcodeTable[std::to_underlying(row.opcode)].text);
        auto options = guardPages(layout);
        options.features = features;
        auto const encoded = encodedOf(sharedAtomicWat(row.opcode), options);
        auto const isPlain =
            row.operation == AtomicOperation::Load || row.operation == AtomicOperation::Store;
        auto const isExclusive = !isPlain && !features.contains(CpuFeature::Lse);
        REQUIRE(encoded.sites.size() == (isExclusive ? 2U : 1U));
        auto loads = 0;
        for (auto const& site: encoded.sites)
        {
            CHECK(site.memory == 0);
            CHECK(site.trap == TrapCode::OutOfBoundsMemoryAccess);
            auto const word = wordAt(encoded.code, site.codeOffset);
            CHECK(isLoadOrStore(word));
            loads += isLoad(word) ? 1 : 0;
        }
        if (isExclusive)
            CHECK(loads == 1);
    }
}
