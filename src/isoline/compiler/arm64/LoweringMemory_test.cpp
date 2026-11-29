// SPDX-License-Identifier: Apache-2.0
// arm64's memory, table and reference sequences by their shape (P6 Task 11): what each bounds check, its
// Spectre clamp and each access select, read off the machine function under both SpectreGuard modes; and the
// guards executed past their traps on every edge row of the guards' contract (intermediate/testing/
// GuardEdges.hpp) by testing/Evaluator.hpp, as a mispredicted branch would run them. Their executed half
// is LoweringExecuted_test.cpp's.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/testing/Evaluator.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

namespace
{

namespace arm64 = isoline::compiler::arm64;

using arm64::ConditionCode;
using arm64::testing::bytesOf;
using arm64::testing::evaluate;
using arm64::testing::instructionsOf;
using arm64::testing::namesOf;
using arm64::testing::SelectedInstruction;
using arm64::testing::SelectionOptions;
using arm64::testing::selectOf;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::testing::EdgeOutcome;
using isoline::compiler::machine::BlockId;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::IndexExtension;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::OperandRole;
using isoline::compiler::machine::RegisterKind;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::runtime::TrapCode;

/// Both Spectre modes.
constexpr auto SpectreModes = std::to_array({ SpectreGuard::Enabled, SpectreGuard::Disabled });

/// A scratch function one sequence is written into.
struct Scratch
{
    std::pmr::monotonic_buffer_resource memory {};
    MachineFunction function { memory };
    BlockId block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    arm64::Writer writer { function, block };
};

/// @p names joined by spaces, for a failure's message.
std::string joined(std::vector<std::string_view> const& names)
{
    auto text = std::string {};
    for (auto const name: names)
        text += std::string { name } + ' ';
    return text;
}

/// Function 0 of the module @p wat selected for @p options, its instructions in order.
struct Selection
{
    std::unique_ptr<arm64::testing::Selected> selected; ///< What was selected.
    std::vector<SelectedInstruction> instructions;      ///< Its instructions, block by block.
};

Selection selectionOf(std::string_view wat, SelectionOptions const& options = {})
{
    auto selected = selectOf(bytesOf(wat), options);
    auto instructions = instructionsOf(*selected->function);
    return Selection { .selected = std::move(selected), .instructions = std::move(instructions) };
}

/// The register of operand @p position of @p instruction (Require: a register).
RegisterName registerAt(SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* reg = std::get_if<RegisterOperand>(&instruction.operands[position]);
    REQUIRE(reg != nullptr);
    return reg->name;
}

/// The value of immediate operand @p position of @p instruction.
int64_t immediateAt(SelectedInstruction const& instruction, std::size_t position)
{
    REQUIRE(position < instruction.operands.size());
    auto const* value = std::get_if<Immediate>(&instruction.operands[position]);
    REQUIRE(value != nullptr);
    return value->value;
}

/// The memory operand of @p instruction (Require: one).
MemoryOperand memoryOf(SelectedInstruction const& instruction)
{
    for (auto const& operand: instruction.operands)
        if (auto const* memory = std::get_if<MemoryOperand>(&operand))
            return *memory;
    FAIL("no memory operand in " << instruction.name);
    return {};
}

/// Whether @p name is the zero register.
bool isZero(RegisterName const& name)
{
    return name == RegisterName::of(arm64::physical(arm64::GeneralRegister::Zero));
}

/// The register the function's first parameter is copied into from x0 at entry: the index of every module
/// here.
RegisterName indexRegisterOf(std::vector<SelectedInstruction> const& instructions)
{
    auto const x0 = RegisterName::of(arm64::physical(arm64::GeneralRegister::X0));
    for (auto const& instruction: instructions)
        if (instruction.name == "OrrX" && instruction.operands.size() == 3
            && registerAt(instruction, 2) == x0)
            return registerAt(instruction, 0);
    FAIL("no copy of x0");
    return {};
}

/// The position of the first instruction named @p name at or after @p from; fails when there is none.
std::size_t positionOf(std::vector<SelectedInstruction> const& instructions,
                       std::string_view name,
                       std::size_t from = 0)
{
    for (auto const index: std::views::iota(from, instructions.size()))
        if (instructions[index].name == name)
            return index;
    FAIL("no " << name << " after " << from);
    return 0;
}

/// A function of one memory of @p addressType taking an index of it, whose body is @p body.
std::string moduleOf(std::string_view addressType, std::string_view indexType, std::string_view body)
{
    return std::format("(module (memory {} 2) (func (param {}) {}))", addressType, indexType, body);
}

/// Every load and store at @p offset of the function's index.
std::string everyAccessAt(uint64_t offset)
{
    auto const constant = [&](std::string_view type) {
        return std::format("({}.const 1)", type);
    };
    auto body = std::string {};
    for (auto const load: { "i32.load8_u",
                            "i32.load8_s",
                            "i32.load16_u",
                            "i32.load16_s",
                            "i32.load",
                            "i64.load8_u",
                            "i64.load8_s",
                            "i64.load16_u",
                            "i64.load16_s",
                            "i64.load32_u",
                            "i64.load32_s",
                            "i64.load",
                            "f32.load",
                            "f64.load" })
        body += std::format(" (drop ({} offset={} (local.get 0)))", load, offset);
    for (auto const& [store, type]: { std::pair { "i32.store8", "i32" },
                                      std::pair { "i32.store16", "i32" },
                                      std::pair { "i32.store", "i32" },
                                      std::pair { "i64.store8", "i64" },
                                      std::pair { "i64.store16", "i64" },
                                      std::pair { "i64.store32", "i64" },
                                      std::pair { "i64.store", "i64" },
                                      std::pair { "f32.store", "f32" },
                                      std::pair { "f64.store", "f64" } })
        body += std::format(" ({} offset={} (local.get 0) {})", store, offset, constant(type));
    return body;
}

/// The memory32 and memory64 modules every access sequence is checked over: each offset that takes another
/// form (0, an immediate, past imm12, past 2^32 − 16), and the passes' guards (guardAddress,
/// inBoundsAddress).
std::vector<std::pair<std::string, SelectionOptions>> memoryModules(SpectreGuard spectre)
{
    auto const plain = SelectionOptions { .spectre = spectre };
    auto modules = std::vector<std::pair<std::string, SelectionOptions>> {};
    for (auto const offset:
         { uint64_t { 0 }, uint64_t { 8 }, uint64_t { 0x1'0000 }, uint64_t { 0xFFFF'FFF0 } })
    {
        modules.emplace_back(moduleOf("i32", "i32", everyAccessAt(offset)), plain);
        modules.emplace_back(moduleOf("i64", "i64", everyAccessAt(offset)), plain);
    }
    auto optimized = plain;
    optimized.optimization = arm64::testing::Optimization::Passes;
    modules.emplace_back(
        moduleOf("i32",
                 "i32",
                 "(drop (i32.load offset=4 (local.get 0))) (drop (i32.load8_u offset=6 (local.get 0)))"
                 " (drop (i64.load offset=40000 (local.get 0)))"
                 " (drop (i64.load offset=40008 (local.get 0))) (drop (i32.load (i32.const 16)))"),
        optimized);
    return modules;
}

} // namespace

TEST_CASE("Arm64Memory.checkShapeUnderSpectre")
{
    // add (uxtw) into the end, cmp, b.hi, add of the base, csel ls, csdb, ldur [pointer, #−size].
    auto const selection =
        selectionOf(moduleOf("i32", "i32", "(drop (i32.load offset=16 (local.get 0)))"), SelectionOptions {});
    auto const& instructions = selection.instructions;
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    auto const sequence = std::vector<std::string_view> { "MoveConstant", "AddExtendedX", "SubsX", "TrapIf",
                                                          "AddX",         "CselX",        "Csdb",  "LdurW" };
    auto const found = std::ranges::search(names, sequence);
    REQUIRE_FALSE(found.empty());
    auto const at = static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
    auto const& reach = instructions[at];
    auto const& end = instructions[at + 1];
    auto const& compare = instructions[at + 2];
    auto const& trap = instructions[at + 3];
    auto const& pointer = instructions[at + 4];
    auto const& clamp = instructions[at + 5];
    auto const& load = instructions[at + 7];
    // The end constant is offset + size, the index read as uxtw.
    CHECK(immediateAt(reach, 1) == 16 + 4);
    CHECK(registerAt(end, 1) == registerAt(reach, 0));
    CHECK(registerAt(end, 2) == indexRegisterOf(instructions));
    CHECK(immediateAt(end, 3) == 0b010);
    // The end is what is compared, what the trap is taken on, and what the base is added to.
    CHECK(isZero(registerAt(compare, 0)));
    CHECK(registerAt(compare, 1) == registerAt(end, 0));
    CHECK(immediateAt(trap, 0) == std::to_underlying(ConditionCode::Higher));
    CHECK(immediateAt(trap, 1) == std::to_underlying(TrapCode::OutOfBoundsMemoryAccess));
    CHECK(registerAt(pointer, 2) == registerAt(end, 0));
    // The clamp keeps the pointer exactly where the trap is not taken, and zeroes it everywhere else.
    CHECK(registerAt(clamp, 1) == registerAt(pointer, 0));
    CHECK(isZero(registerAt(clamp, 2)));
    CHECK(immediateAt(clamp, 3) == std::to_underlying(*arm64::inverse(ConditionCode::Higher)));
    // The access reaches back by its size from the clamped end.
    auto const address = memoryOf(load);
    CHECK(address.base == registerAt(clamp, 0));
    CHECK(address.index.kind == RegisterKind::None);
    CHECK(address.displacement == -4);
}

TEST_CASE("Arm64Memory.clampCoversTheStaticOffset")
{
    // Review Focus 3: after a csel and csdb, an access adds no positive displacement and no register to the
    // clamped register; the one other use of it is guardAddress's add, which is clamped again.
    for (auto const& [wat, options]: memoryModules(SpectreGuard::Enabled))
    {
        INFO(wat);
        auto const selection = selectionOf(wat, options);
        auto const& instructions = selection.instructions;
        auto clamped = std::set<uint32_t> {};
        auto guarded = std::set<uint32_t> {};
        auto accesses = 0;
        for (auto const [position, instruction]: core::views::enumerate(instructions))
        {
            auto const at = static_cast<std::size_t>(position);
            INFO(at << ' ' << instruction.name);
            if (instruction.name == "CselX" && at + 1 < instructions.size()
                && instructions[at + 1].name == "Csdb")
            {
                guarded.erase(registerAt(instruction, 1).number);
                clamped.insert(registerAt(instruction, 0).number);
                continue;
            }
            for (auto const [slot, operand]: core::views::enumerate(instruction.operands))
            {
                if (auto const* memory = std::get_if<MemoryOperand>(&operand))
                {
                    if (memory->base.kind != RegisterKind::Virtual || !clamped.contains(memory->base.number))
                        continue;
                    ++accesses;
                    CHECK(memory->index.kind == RegisterKind::None);
                    CHECK(memory->displacement <= 0);
                    continue;
                }
                auto const* reg = std::get_if<RegisterOperand>(&operand);
                if (reg == nullptr || reg->role != OperandRole::Use || reg->name.kind != RegisterKind::Virtual
                    || !clamped.contains(reg->name.number))
                    continue;
                // guardAddress: its compare with 0, and its add, whose sum must be clamped before any use.
                if (instruction.name == "SubsImmediateX")
                {
                    CHECK(immediateAt(instruction, 2) == 0);
                    continue;
                }
                CHECK((instruction.name == "AddImmediateX" || instruction.name == "AddX"));
                CHECK(slot == 1);
                guarded.insert(registerAt(instruction, 0).number);
            }
        }
        CHECK(accesses > 0);
        // Every guardAddress sum met its own clamp.
        CHECK(guarded.empty());
    }
}

TEST_CASE("Arm64Memory.checkShapeWithoutSpectre")
{
    auto const unclamped = SelectionOptions { .spectre = SpectreGuard::Disabled };
    SECTION("offset 0: the register-offset load [base, wIndex, uxtw], no pointer formed")
    {
        auto const selection =
            selectionOf(moduleOf("i32", "i32", "(drop (i32.load (local.get 0)))"), unclamped);
        auto const names = namesOf(*selection.selected->function);
        INFO(joined(names));
        CHECK_FALSE(std::ranges::contains(names, "CselX"));
        CHECK_FALSE(std::ranges::contains(names, "Csdb"));
        CHECK_FALSE(std::ranges::contains(names, "AddX"));
        CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::LoadRegisterOffset) == 1);
        auto const load = selection.instructions[positionOf(selection.instructions, "LdrWRegister")];
        auto const address = memoryOf(load);
        CHECK(address.index == indexRegisterOf(selection.instructions));
        CHECK(address.extension == IndexExtension::ZeroExtend32);
        CHECK(address.displacement == 0);
        // The check still runs where it stands, before the access.
        CHECK(positionOf(selection.instructions, "TrapIf")
              < positionOf(selection.instructions, "LdrWRegister"));
    }
    SECTION("offset 0 of a 64-bit memory: [base, xIndex]")
    {
        auto const selection =
            selectionOf(moduleOf("i64", "i64", "(i64.store (local.get 0) (i64.const 1))"), unclamped);
        auto const store = selection.instructions[positionOf(selection.instructions, "StrXRegister")];
        CHECK(memoryOf(store).index == indexRegisterOf(selection.instructions));
        CHECK(memoryOf(store).extension == IndexExtension::None);
    }
    SECTION("an offset: add of the base, ldur [pointer, #−size]")
    {
        auto const selection =
            selectionOf(moduleOf("i32", "i32", "(drop (i64.load offset=8 (local.get 0)))"), unclamped);
        auto const names = namesOf(*selection.selected->function);
        INFO(joined(names));
        CHECK_FALSE(std::ranges::contains(names, "CselX"));
        CHECK_FALSE(std::ranges::contains(names, "Csdb"));
        auto const pointer = selection.instructions[positionOf(selection.instructions, "AddX")];
        auto const load = selection.instructions[positionOf(selection.instructions, "LdurX")];
        CHECK(memoryOf(load).base == registerAt(pointer, 0));
        CHECK(memoryOf(load).displacement == -8);
    }
    SECTION("offset 0 of a check of two uses keeps the pointer")
    {
        // Two accesses of one address, which the passes merge into one check.
        auto options = unclamped;
        options.optimization = arm64::testing::Optimization::Passes;
        auto const selection = selectionOf(
            moduleOf("i32", "i32", "(drop (i32.load (local.get 0))) (drop (i32.load (local.get 0)))"),
            options);
        CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::LoadRegisterOffset) == 0);
        CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::Load) == 2);
    }
}

TEST_CASE("Arm64Memory.memory32NeverUsesTheRawXIndex")
{
    // Review Focus 2: every memory32 address computation reads its index through uxtw, an extended-register
    // add's or a register offset's.
    for (auto const spectre: SpectreModes)
        for (auto const& [wat, options]: memoryModules(spectre))
        {
            if (!wat.contains("(param i32)"))
                continue;
            INFO(wat << " spectre " << static_cast<int>(spectre));
            auto const selection = selectionOf(wat, options);
            auto const index = indexRegisterOf(selection.instructions);
            auto uses = 0;
            for (auto const& instruction: selection.instructions)
            {
                INFO(instruction.name);
                for (auto const [slot, operand]: core::views::enumerate(instruction.operands))
                {
                    if (auto const* memory = std::get_if<MemoryOperand>(&operand))
                    {
                        CHECK(memory->base != index);
                        if (memory->index == index)
                        {
                            ++uses;
                            CHECK(memory->extension == IndexExtension::ZeroExtend32);
                        }
                        continue;
                    }
                    auto const* reg = std::get_if<RegisterOperand>(&operand);
                    if (reg == nullptr || reg->name != index || reg->role == OperandRole::Def)
                        continue;
                    ++uses;
                    CHECK(instruction.name == "AddExtendedX");
                    CHECK(slot == 2);
                    CHECK(immediateAt(instruction, 3) == 0b010);
                }
            }
            CHECK(uses > 0);
        }
}

TEST_CASE("Arm64Memory.memory64OverflowUsesCarry")
{
    // adds of the index and offset + size, its carry folded into all ones (csinv on lo), so the one compare
    // and its b.hi trap a wrapped end, and the clamp on ls zeroes it: no b.cs whose misprediction would let a
    // wrapped end pass the clamp.
    auto const selection = selectionOf(moduleOf("i64", "i64", "(drop (i32.load offset=8 (local.get 0)))"));
    auto const& instructions = selection.instructions;
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    auto const sequence =
        std::vector<std::string_view> { "MoveConstant", "AddsX", "CsinvX", "SubsX", "TrapIf" };
    auto const found = std::ranges::search(names, sequence);
    REQUIRE_FALSE(found.empty());
    auto const at = static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
    CHECK(immediateAt(instructions[at], 1) == 8 + 4);
    CHECK(registerAt(instructions[at + 1], 1) == indexRegisterOf(instructions));
    CHECK(registerAt(instructions[at + 2], 1) == registerAt(instructions[at + 1], 0));
    CHECK(isZero(registerAt(instructions[at + 2], 2)));
    CHECK(immediateAt(instructions[at + 2], 3) == std::to_underlying(ConditionCode::CarryClear));
    CHECK(registerAt(instructions[at + 3], 1) == registerAt(instructions[at + 2], 0));
    CHECK(immediateAt(instructions[at + 4], 0) == std::to_underlying(ConditionCode::Higher));
    CHECK_FALSE(std::ranges::contains(names, "AddExtendedX"));
    // One trap branch: the carry has no branch of its own.
    CHECK(std::ranges::count(names, "TrapIf") == 1);
}

TEST_CASE("Arm64Memory.largeOffsetsAreSynthesized")
{
    // An offset past 2^32 − 16: its end constant takes more than one instruction, and the check still
    // precedes the access.
    auto const selection =
        selectionOf(moduleOf("i32", "i32", "(drop (i32.load offset=4294967280 (local.get 0)))"));
    auto const& instructions = selection.instructions;
    auto const constant = positionOf(instructions, "MoveConstant");
    CHECK(static_cast<uint64_t>(immediateAt(instructions[constant], 1)) == uint64_t { 0xFFFF'FFF0 } + 4);
    // No add immediate holds it: it is synthesized, not folded into an add.
    CHECK_FALSE(arm64::encodeArithmeticImmediate(int64_t { 0xFFFF'FFF4 }).has_value());
    auto const end = positionOf(instructions, "AddExtendedX", constant);
    auto const trap = positionOf(instructions, "TrapIf", end);
    CHECK(trap < positionOf(instructions, "LdurW", trap));
}

TEST_CASE("Arm64Memory.tableElementsByField")
{
    // table.get and table.set: the element pointer clamped (csel lo, csdb), then its fields one by one at
    // their RefLayout offsets; never a 16-byte copy.
    using isoline::compiler::RefField;
    auto const offsetOf = [](RefField field) {
        return static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
    };
    auto const selection = selectionOf(R"((module (table 4 funcref)
  (func (param i32) (table.set (local.get 0) (table.get (local.get 0))))))");
    auto const& instructions = selection.instructions;
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    auto clamps = std::vector<RegisterName> {};
    for (auto const [position, instruction]: core::views::enumerate(instructions))
        if (instruction.name == "CselX")
        {
            CHECK(immediateAt(instruction, 3) == std::to_underlying(ConditionCode::CarryClear));
            CHECK(instructions[static_cast<std::size_t>(position) + 1].name == "Csdb");
            clamps.push_back(registerAt(instruction, 0));
        }
    REQUIRE(clamps.size() == 2);
    // The element's address: data + index << log2(sizeof(Ref)), the index a W move's.
    auto const element = instructions[positionOf(instructions, "AddShiftedX")];
    CHECK(immediateAt(element, 4) == std::countr_zero(isoline::compiler::RefBytes));
    auto fields = std::vector<std::pair<std::string_view, int64_t>> {};
    for (auto const& instruction: instructions)
        for (auto const& operand: instruction.operands)
            if (auto const* memory = std::get_if<MemoryOperand>(&operand);
                memory != nullptr && std::ranges::contains(clamps, memory->base))
                fields.emplace_back(instruction.name, memory->displacement);
    auto const expected = std::vector<std::pair<std::string_view, int64_t>> {
        { "LdurB", offsetOf(RefField::Kind) },     { "LdurB", offsetOf(RefField::HeapKind) },
        { "LdurW", offsetOf(RefField::Address) },  { "SturB", offsetOf(RefField::Kind) },
        { "SturB", offsetOf(RefField::HeapKind) }, { "SturW", offsetOf(RefField::HeapTypeIndex) },
        { "SturW", offsetOf(RefField::Address) },
    };
    CHECK(fields == expected);
    // The heap type index written is 0, from the zero register.
    auto const heapTypeIndex =
        std::ranges::find_if(instructions, [&](SelectedInstruction const& instruction) {
            return instruction.name == "SturW"
                   && memoryOf(instruction).displacement == offsetOf(RefField::HeapTypeIndex);
        });
    REQUIRE(heapTypeIndex != instructions.end());
    CHECK(isZero(registerAt(*heapTypeIndex, 0)));
}

TEST_CASE("Arm64Memory.callIndirectChecksInTheReferenceOrder")
{
    // P5's order: the table check, the null check, the dispatch rows, the type; the element traps naming the
    // index, the dispatch row clamped twice (its address before the chunk walk, its row after).
    auto const selection = selectionOf(R"((module (type $t (func (param i32))) (table 2 funcref)
  (func (param i32) (call_indirect (type $t) (local.get 0) (local.get 0)))))");
    auto traps = std::vector<std::pair<std::string_view, TrapCode>> {};
    for (auto const& instruction: selection.instructions)
        if (instruction.name == "TrapIf" || instruction.name == "TrapIfSubject")
            traps.emplace_back(instruction.name, static_cast<TrapCode>(immediateAt(instruction, 1)));
    auto const expected = std::vector<std::pair<std::string_view, TrapCode>> {
        { "TrapIfSubject", TrapCode::UndefinedElement },
        { "TrapIfSubject", TrapCode::UninitializedElement },
        { "TrapIfSubject", TrapCode::UndefinedElement },
        { "TrapIf", TrapCode::IndirectCallTypeMismatch },
    };
    CHECK(traps == expected);
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    CHECK(std::ranges::count(names, "Csdb") == 3);
    CHECK(positionOf(selection.instructions, "CallDispatched")
          > positionOf(selection.instructions, "TrapIf"));
}

TEST_CASE("Arm64Memory.guardsHoldOnEveryEdgeRow")
{
    // Every guard's lowering executed on every edge row of intermediate/testing/GuardEdges.hpp, past its trap
    // as a mispredicted branch would run: the trap where the contract traps, and under SpectreGuard::Enabled
    // the pointer its csel leaves, 0 there, so that the access reaches −size and nothing the guest chose.
    constexpr auto Base = uint64_t { 0x10'0000 };
    SECTION("checkMemory")
    {
        for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
            for (auto const spectre: SpectreModes)
            {
                INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                              << edge.bound << " spectre " << static_cast<int>(spectre));
                auto scratch = Scratch {};
                auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const bound = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const check = arm64::MemoryCheck { .index = index,
                                                        .base = base,
                                                        .bound = bound,
                                                        .offset = edge.offset,
                                                        .size = edge.size,
                                                        .spectre = spectre };
                auto const pointer = edge.indexType == Type::I32
                                         ? arm64::checkMemory32(scratch.writer, check)
                                         : arm64::checkMemory64(scratch.writer, check);
                REQUIRE(pointer.has_value());
                auto const evaluation = evaluate(scratch.function,
                                                 scratch.block,
                                                 { { std::to_underlying(index), edge.index },
                                                   { std::to_underlying(base), Base },
                                                   { std::to_underlying(bound), edge.bound } });
                CHECK(evaluation.misunderstood == 0);
                CHECK(evaluation.barriers == (spectre == SpectreGuard::Enabled ? 1U : 0U));
                if (edge.outcome == EdgeOutcome::Traps)
                {
                    CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
                    if (spectre == SpectreGuard::Enabled)
                        CHECK(evaluation.valueOf(*pointer) == 0);
                }
                else
                {
                    CHECK_FALSE(evaluation.trap.has_value());
                    // The pointer is the access's end: the access reaches its address at −size.
                    CHECK(evaluation.valueOf(*pointer) - edge.size == Base + edge.fits);
                }
            }
    }
    SECTION("guardAddress: 0 stays 0")
    {
        for (auto const address: { uint64_t { 0 }, Base })
            for (auto const offset: { uint64_t { 4 }, uint64_t { 0x9000'0000 } })
            {
                auto scratch = Scratch {};
                auto const input = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const moved = arm64::guardAddress(scratch.writer, input, offset, SpectreGuard::Enabled);
                auto const evaluation =
                    evaluate(scratch.function, scratch.block, { { std::to_underlying(input), address } });
                CHECK(evaluation.misunderstood == 0);
                CHECK(evaluation.barriers == 1);
                CHECK(evaluation.valueOf(moved) == (address == 0 ? 0 : address + offset));
            }
    }
    SECTION("checkTable")
    {
        constexpr auto Data = uint64_t { 0x2000'0000 };
        for (auto const& edge: isoline::compiler::intermediate::testing::TableGuardEdges)
            for (auto const code: { TrapCode::UndefinedElement, TrapCode::OutOfBoundsTableAccess })
                for (auto const spectre: SpectreModes)
                {
                    INFO("index " << edge.index << " size " << edge.size);
                    auto scratch = Scratch {};
                    auto const index =
                        scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                    auto const data =
                        scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                    auto const size =
                        scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                    auto const pointer = arm64::checkTable(scratch.writer,
                                                           arm64::TableCheck { .index = index,
                                                                               .indexType = edge.indexType,
                                                                               .data = data,
                                                                               .size = size,
                                                                               .code = code,
                                                                               .spectre = spectre });
                    auto const evaluation = evaluate(scratch.function,
                                                     scratch.block,
                                                     { { std::to_underlying(index), edge.index },
                                                       { std::to_underlying(data), Data },
                                                       { std::to_underlying(size), edge.size } });
                    CHECK(evaluation.misunderstood == 0);
                    if (edge.outcome == EdgeOutcome::Traps)
                    {
                        CHECK(evaluation.trap == code);
                        if (spectre == SpectreGuard::Enabled)
                            CHECK(evaluation.valueOf(pointer) == 0);
                        // UndefinedElement names the guarded index: an I32's low 32 bits.
                        if (code == TrapCode::UndefinedElement)
                            CHECK(evaluation.subject
                                  == isoline::compiler::intermediate::guardedIndexOf(edge.indexType,
                                                                                     edge.index));
                        else
                            CHECK_FALSE(evaluation.subject.has_value());
                    }
                    else
                    {
                        CHECK_FALSE(evaluation.trap.has_value());
                        CHECK(evaluation.valueOf(pointer)
                              == Data + (edge.fits * isoline::compiler::RefBytes));
                    }
                }
    }
    SECTION("checkDispatch")
    {
        constexpr auto View = uint64_t { 0x3000'0000 };
        constexpr auto Chunks = uint64_t { 0x4000'0000 };
        auto const chunkOf = [](uint64_t chunk) {
            return uint64_t { 0x5000'0000 } + (chunk << 24U);
        };
        for (auto const& edge: isoline::compiler::intermediate::testing::DispatchGuardEdges)
            for (auto const spectre: SpectreModes)
            {
                INFO("reference " << edge.reference << " rows " << edge.rows);
                auto scratch = Scratch {};
                auto const reference =
                    scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const view = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const pointer =
                    arm64::checkDispatch(scratch.writer,
                                         arm64::DispatchCheck { .reference = reference,
                                                                .index = index,
                                                                .indexType = Type::I32,
                                                                .view = view,
                                                                .code = TrapCode::UndefinedElement,
                                                                .spectre = spectre });
                auto const rowsAt =
                    View + isoline::compiler::layoutOf(isoline::compiler::DispatchViewField::Rows).offset;
                auto const chunksAt =
                    View + isoline::compiler::layoutOf(isoline::compiler::DispatchViewField::Chunks).offset;
                auto const read = [&](uint64_t address, uint32_t /*bytes*/) -> uint64_t {
                    if (address == rowsAt)
                        return edge.rows;
                    if (address == chunksAt)
                        return Chunks;
                    REQUIRE(address >= Chunks);
                    REQUIRE((address - Chunks) % 8 == 0);
                    return chunkOf((address - Chunks) / 8);
                };
                auto const evaluation = evaluate(scratch.function,
                                                 scratch.block,
                                                 { { std::to_underlying(reference), edge.reference },
                                                   { std::to_underlying(index), 0xFFFF'FFFF'0000'0007U },
                                                   { std::to_underlying(view), View } },
                                                 read);
                CHECK(evaluation.misunderstood == 0);
                if (edge.outcome == EdgeOutcome::Traps)
                {
                    CHECK(evaluation.trap == TrapCode::UndefinedElement);
                    CHECK(evaluation.subject == 7);
                    if (spectre == SpectreGuard::Enabled)
                        CHECK(evaluation.valueOf(pointer) == 0);
                }
                else
                {
                    CHECK_FALSE(evaluation.trap.has_value());
                    auto const row = edge.fits % isoline::runtime::DispatchChunkRows;
                    CHECK(evaluation.valueOf(pointer)
                          == chunkOf(edge.fits / isoline::runtime::DispatchChunkRows)
                                 + (row * sizeof(isoline::runtime::FunctionDispatch)));
                }
            }
    }
}

TEST_CASE("Arm64Memory.fieldsPastTheScaledReach")
{
    // A field whose offset no scaled immediate reaches (a global past the 4'095th, a function's address past
    // the 4'095th) is loaded through its offset synthesized into a register.
    for (auto const& [offset, bytes]: { std::pair { uint64_t { 4095 } * 8, std::size_t { 8 } },
                                        std::pair { uint64_t { 4096 } * 8, std::size_t { 8 } },
                                        std::pair { uint64_t { 4096 } * 4, std::size_t { 4 } },
                                        std::pair { uint64_t { 6 }, std::size_t { 4 } } })
    {
        INFO(offset << ' ' << bytes);
        auto scratch = Scratch {};
        auto const record = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const field = arm64::loadField(scratch.writer, record, offset, bytes);
        constexpr auto Record = uint64_t { 0x7000'0000 };
        auto const evaluation = evaluate(scratch.function,
                                         scratch.block,
                                         { { std::to_underlying(record), Record } },
                                         [&](uint64_t address, uint32_t width) -> uint64_t {
                                             CHECK(width == bytes);
                                             return address;
                                         });
        CHECK(evaluation.misunderstood == 0);
        CHECK(evaluation.valueOf(field) == Record + offset);
        auto const names = std::vector { arm64::opcodeName(scratch.function.instruction(0).opcode) };
        auto const scaled = offset % bytes == 0 && offset / bytes <= 4095;
        CHECK((names[0] == "MoveConstant") == !scaled);
    }
}
