// SPDX-License-Identifier: Apache-2.0
// arm64's lowering of garbage collection (P20b Task 24): its selection rows, read on every host (Arm64Gc):
// each selected, each instruction an encoding row, the module encoded; an array element's address formed
// from its clamped index, csdb between them where the barrier is asked for; and the displays read anew from
// the heap's view after a call. The code they make runs against the reference interpreter in
// execution/CompiledGc_test.cpp on an arm64 host (natively, or under qemu-user: scripts/arm64-cross.sh).
// Garbage collection was out of compiledFeatures() until Task 26, so selection lowers it through
// SelectionOptions::lowered, which now names what CompilerFeatureTable does.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/execution/testing/CompileOne.hpp>

using isoline::Feature;
using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
using isoline::compiler::arm64::SelectionRowId;
using isoline::compiler::arm64::SelectionTable;
using isoline::compiler::arm64::testing::bytesOf;
using isoline::compiler::arm64::testing::instructionsOf;
using isoline::compiler::arm64::testing::namesOf;
using isoline::compiler::arm64::testing::SelectedInstruction;
using isoline::compiler::arm64::testing::SelectionOptions;
using isoline::compiler::arm64::testing::selectOf;
using isoline::compiler::machine::Architecture;
using isoline::compiler::testing::GcFunctions;
using isoline::compiler::testing::GcModule;

namespace
{

/// Every garbage-collection row: what Arm64Gc.everySelectionRowExercised holds each to a hit.
constexpr auto GcRows = std::to_array<SelectionRowId>({
    SelectionRowId::HeapBase,
    SelectionRowId::AllocateStruct,
    SelectionRowId::AllocateArray,
    SelectionRowId::ReserveObject,
    SelectionRowId::ReserveArray,
    SelectionRowId::LoadField,
    SelectionRowId::StoreField,
    SelectionRowId::WriteBarrier,
    SelectionRowId::ArrayLength,
    SelectionRowId::CheckArrayIndex,
    SelectionRowId::TestCast,
    SelectionRowId::BulkArray,
    SelectionRowId::RefEq,
    SelectionRowId::RefI31,
    SelectionRowId::I31Get,
    SelectionRowId::ConvertView,
});

/// The features arm64 lowers, garbage collection with them.
[[nodiscard]] isoline::FeatureSet loweredWithGarbageCollection()
{
    return isoline::compiler::moduleFeatures(Architecture::Arm64).with(Feature::GarbageCollection);
}

/// Selection options of function @p codeIndex under @p spectre and @p barrier, garbage collection lowered
/// and translated, the function's frame kept (its calls, its returns).
[[nodiscard]] SelectionOptions gcSelection(uint32_t codeIndex,
                                           SpectreGuard spectre = SpectreGuard::Enabled,
                                           SpeculationBarrier barrier = SpeculationBarrier::None)
{
    auto options = SelectionOptions {};
    options.frame = isoline::compiler::arm64::testing::FrameRewrite::None;
    options.spectre = spectre;
    options.speculationBarrier = barrier;
    options.translation.codeIndex = codeIndex;
    options.translation.features = isoline::compiler::translatedFeatures().with(Feature::GarbageCollection);
    options.lowered = loweredWithGarbageCollection();
    return options;
}

/// @p names joined by spaces, for a failure's message.
[[nodiscard]] std::string joined(std::span<std::string_view const> names)
{
    auto text = std::string {};
    for (auto const name: names)
        text.append(text.empty() ? "" : " ").append(name);
    return text;
}

/// The register @p operand names, if it is a register.
[[nodiscard]] std::optional<isoline::compiler::machine::RegisterName> registerOf(
    isoline::compiler::machine::MachineOperand const& operand)
{
    auto const* const reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&operand);
    if (reg == nullptr)
        return std::nullopt;
    return reg->name;
}

/// Whether @p instruction reads @p name, as a register or as a memory operand's base or index.
[[nodiscard]] bool reads(SelectedInstruction const& instruction,
                         isoline::compiler::machine::RegisterName name)
{
    return std::ranges::any_of(
        instruction.operands, [name](isoline::compiler::machine::MachineOperand const& operand) {
            if (auto const* const reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&operand))
                return reg->name == name && reg->role != isoline::compiler::machine::OperandRole::Def;
            if (auto const* const memory = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand))
                return memory->base == name || memory->index == name;
            return false;
        });
}

/// Whether @p instruction is a load of the execution state's field @p field: ldr x, [x28, #offset].
[[nodiscard]] bool loadsState(SelectedInstruction const& instruction,
                              isoline::compiler::ExecutionStateField field)
{
    if (instruction.name != "LdrX" || instruction.operands.size() < 2)
        return false;
    auto const* const memory =
        std::get_if<isoline::compiler::machine::MemoryOperand>(&instruction.operands[1]);
    return memory != nullptr
           && memory->base
                  == isoline::compiler::machine::RegisterName::of(
                      isoline::compiler::arm64::physical(isoline::compiler::arm64::ExecutionStateRegister))
           && std::cmp_equal(memory->displacement, isoline::compiler::layoutOf(field).offset);
}

} // namespace

TEST_CASE("Arm64Gc.everySelectionRowExercised")
{
    // Every GC row is selected by one of GcModule's functions, each of which passes the machine verifier.
    auto const bytes = bytesOf(GcModule);
    auto hits = std::vector<uint64_t>(GcRows.size(), 0);
    for (auto const codeIndex: GcFunctions)
    {
        INFO("function " << codeIndex);
        auto const selected = selectOf(bytes, gcSelection(codeIndex));
        for (auto const [position, row]: core::views::enumerate(GcRows))
            hits[static_cast<std::size_t>(position)] += selected->statistics.hitsOf(row);
    }
    for (auto const [position, row]: core::views::enumerate(GcRows))
    {
        INFO("row never selected: " << SelectionTable[static_cast<std::size_t>(row)].name);
        CHECK(hits[static_cast<std::size_t>(position)] != 0);
    }
}

TEST_CASE("Arm64Gc.encodingsMatchLlvmMc")
{
    // The GC lowering adds no encoding: every instruction it selects is a row of Encodings.def, which
    // scripts/check-encodings.py --architecture arm64 holds to llvm-mc's bytes (EncodingSamples), or a
    // pseudo-instruction. Each function's machine code names only such rows, and the module encodes for
    // arm64, under both of the clamp's barriers.
    auto const bytes = bytesOf(GcModule);
    for (auto const codeIndex: GcFunctions)
    {
        INFO("function " << codeIndex);
        auto const selected = selectOf(bytes, gcSelection(codeIndex));
        auto const& function = *selected->function;
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.instructions(isoline::compiler::machine::BlockId { block }))
            {
                auto const opcode = function.instruction(instruction).opcode;
                INFO("opcode " << opcode);
                CHECK((isoline::compiler::arm64::mnemonicOf(opcode).has_value()
                       || isoline::compiler::arm64::pseudoOf(opcode).has_value()));
            }
    }
    for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
    {
        auto config = isoline::execution::testing::configFor(
            Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
        config.features = isoline::compiler::compiledFeatures().with(Feature::GarbageCollection);
        config.speculationBarrier = barrier;
        auto const compiled =
            isoline::execution::testing::compileModule(*isoline::execution::testing::moduleOf(GcModule),
                                                       config,
                                                       nullptr,
                                                       nullptr,
                                                       {},
                                                       loweredWithGarbageCollection());
        if (!compiled)
            UNSCOPED_INFO("refused: " << isoline::compiler::describe(compiled.error()));
        CHECK(compiled.has_value());
    }
}

TEST_CASE("Arm64Gc.clampCoversTheElementAddress")
{
    // array.get's index is compared with the length and trapped on past it; under SpectreGuard::Enabled
    // `csel wIndex', wIndex, wzr, lo` replaces it by 0 under misspeculation, csdb follows under
    // SpeculationBarrier::AfterClamp, and the element's address is formed from that clamped index alone, so
    // that no access reads past the array on a mispredicted check (D12). Without the guard the index is only
    // zero-extended.
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut i32)))
      (func (param (ref $a) i32) (result i32) (array.get $a (local.get 0) (local.get 1))))
    )" };
    auto const bytes = bytesOf(Wat);
    for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
    {
        INFO("barrier " << (barrier == SpeculationBarrier::AfterClamp ? "csdb" : "none"));
        auto const selected = selectOf(bytes, gcSelection(0, SpectreGuard::Enabled, barrier));
        auto const instructions = instructionsOf(*selected->function);
        INFO(joined(namesOf(*selected->function)));
        // The clamp: a W csel of the index and the zero register on lo, the trap's condition inverted.
        auto const clamp = std::ranges::find_if(
            instructions, [](SelectedInstruction const& instruction) { return instruction.name == "CselW"; });
        REQUIRE(clamp != instructions.end());
        auto const clamped = registerOf(clamp->operands[0]);
        REQUIRE(clamped.has_value());
        auto const next = std::next(clamp);
        REQUIRE(next != instructions.end());
        CHECK((next->name == "Csdb") == (barrier == SpeculationBarrier::AfterClamp));
        // The element's address, base + index << 2, from the clamped index, and the load through it: nothing
        // reads the index the guest passed past the clamp.
        auto const address =
            std::ranges::find_if(next, instructions.end(), [&](SelectedInstruction const& instruction) {
                return instruction.name == "AddShiftedX" && instruction.operands.size() > 2
                       && registerOf(instruction.operands[2]) == clamped;
            });
        CHECK(address != instructions.end());
        auto const unclamped = registerOf(clamp->operands[1]);
        REQUIRE(unclamped.has_value());
        CHECK(std::ranges::none_of(next, instructions.end(), [&](SelectedInstruction const& instruction) {
            return instruction.name != "Csdb" && reads(instruction, *unclamped);
        }));
    }
    auto const unguarded = namesOf(*selectOf(bytes, gcSelection(0, SpectreGuard::Disabled))->function);
    CHECK_FALSE(std::ranges::contains(unguarded, std::string_view { "CselW" }));
    CHECK_FALSE(std::ranges::contains(unguarded, std::string_view { "Csdb" }));
}

TEST_CASE("Arm64Gc.displayIndexReloadedAfterCall")
{
    // A cast after a call reads the displays' address from the heap's view again, the view's address through
    // x28 after the call: the call may have interned types, which moves the display entries (D11's
    // safepoint-reload field). Executed in CompiledGc.displayIndexReloadedAfterCall on an arm64 host.
    constexpr auto Wat = std::string_view { R"((module
      (type $s (sub (struct (field i32))))
      (type $t (sub $s (struct (field i32) (field i32))))
      (import "host" "intern" (func $intern))
      (func (result i32)
        (local $o anyref)
        (local.set $o (struct.new $t (i32.const 1) (i32.const 2)))
        (call $intern)
        (ref.test (ref $s) (local.get $o))))
    )" };
    auto const selected = selectOf(bytesOf(Wat), gcSelection(0));
    auto const instructions = instructionsOf(*selected->function);
    INFO(joined(namesOf(*selected->function)));
    auto const call = std::ranges::find_if(instructions, [](SelectedInstruction const& instruction) {
        return instruction.name == "CallDispatched";
    });
    REQUIRE(call != instructions.end());
    auto const view =
        std::ranges::find_if(std::next(call), instructions.end(), [](SelectedInstruction const& instruction) {
            return loadsState(instruction, isoline::compiler::ExecutionStateField::GcHeap);
        });
    REQUIRE(view != instructions.end());
    auto const viewRegister = registerOf(view->operands[0]);
    REQUIRE(viewRegister.has_value());
    auto const displays = static_cast<int64_t>(
        isoline::compiler::layoutOf(isoline::compiler::GcHeapViewField::Displays).offset);
    CHECK(
        std::ranges::any_of(std::next(view), instructions.end(), [&](SelectedInstruction const& instruction) {
            if (instruction.name != "LdrX" || instruction.operands.size() < 2)
                return false;
            auto const* const memory =
                std::get_if<isoline::compiler::machine::MemoryOperand>(&instruction.operands[1]);
            return memory != nullptr && memory->base == *viewRegister && memory->displacement == displays;
        }));
}

TEST_CASE("Arm64Gc.objectCheckedOncePerBlock")
{
    // Two array.get and an array.len of one array in one block check its header against the heap's bound
    // and load its length once: its offset is formed once (one lsr of its Ref word, ubfm), each index still
    // checked against the length (subs) and each element's end against the bound (D12). Two struct.get of
    // one struct form its offset and pointer once, the further field's reach checked once more.
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut i32)))
      (type $s (struct (field i32) (field i64)))
      (func (param (ref $a) i32 i32) (result i32)
        (i32.add (i32.add (array.get $a (local.get 0) (local.get 1)) (array.get $a (local.get 0) (local.get 2)))
                 (array.len (local.get 0))))
      (func (param (ref $s)) (result i64)
        (i64.add (i64.extend_i32_u (struct.get $s 0 (local.get 0))) (struct.get $s 1 (local.get 0)))))
    )" };
    auto const bytes = bytesOf(Wat);
    auto const array = namesOf(*selectOf(bytes, gcSelection(0))->function);
    INFO(joined(array));
    CHECK(std::ranges::count(array, std::string_view { "UbfmX" }) == 1);
    CHECK(std::ranges::count(array, std::string_view { "SubsW" }) == 2);
    auto const structure = namesOf(*selectOf(bytes, gcSelection(1))->function);
    INFO(joined(structure));
    CHECK(std::ranges::count(structure, std::string_view { "UbfmX" }) == 1);
    CHECK(std::ranges::count(structure, std::string_view { "AddExtendedX" }) == 1);
}
