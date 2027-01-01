// SPDX-License-Identifier: Apache-2.0
// arm64's memory, table and reference sequences by their shape (P6 Task 11): what each bounds check, its
// Spectre clamp and each access select, read off the machine function under both SpectreGuard modes; and the
// guards executed past their traps on every edge row of the guards' contract (intermediate/testing/
// GuardEdges.hpp) by testing/Evaluator.hpp, as a mispredicted branch would run them. Their executed half
// is LoweringExecuted_test.cpp's.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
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
#include <isoline/compiler/arm64/StepInterpreter.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/testing/Evaluator.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/intermediate/testing/GuardMeanings.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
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
using isoline::compiler::InstanceContextField;
using isoline::compiler::layoutOf;
using isoline::compiler::MemoryViewField;
using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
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
using isoline::compiler::machine::VirtualRegister;
using isoline::runtime::TrapCode;

/// Both Spectre modes.
constexpr auto SpectreModes = std::to_array({ SpectreGuard::Enabled, SpectreGuard::Disabled });

/// Where an evaluation (Evaluator.hpp, which takes a pinned register for 0) reads table 0's view from: its
/// entry in the instance context, which CheckTable's row loads first (Fact::TableIsZero).
constexpr auto TableViewAt =
    uint64_t { isoline::compiler::layoutOf(isoline::compiler::InstanceContextField::Table0).offset };

/// Where it reads the store's dispatch rows and their capacity from: their execution state's fields, which
/// CheckFunctionReference's row loads first.
constexpr auto DispatchRowsAt =
    uint64_t { isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::DispatchRows).offset };
constexpr auto DispatchCapacityAt =
    uint64_t { isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::DispatchCapacity).offset };

/// A scratch function one sequence is written into.
struct Scratch
{
    std::pmr::monotonic_buffer_resource memory {};
    MachineFunction function { memory };
    BlockId block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    arm64::Writer writer { function, block };
};

/// The registers a row's Derive steps read that the selector passes (StepInputs), given by the test: a memory
/// check's limit and widened index, the heap's base and bound, a checked array's length and relative offset.
class GivenProviders final: public arm64::StepProviders
{
  public:
    /// Gives @p derivation the register @p reg.
    void give(arm64::Derivation derivation, VirtualRegister reg) { _registers[derivation] = reg; }

    /// The register given @p derivation, if any.
    [[nodiscard]] std::optional<VirtualRegister> given(arm64::Derivation derivation) const
    {
        auto const found = _registers.find(derivation);
        return found == _registers.end() ? std::nullopt : std::optional { found->second };
    }

    [[nodiscard]] VirtualRegister callStub(isoline::compiler::RuntimeStub,
                                           std::span<VirtualRegister const>) override
    {
        FAIL("no memory row calls a stub");
        return {};
    }

    void setEntryOperand(std::size_t, isoline::compiler::machine::MachineOperand const&) override
    {
        FAIL("no memory row writes the Entry pseudo-instruction");
    }

    void trapsStore(VirtualRegister) override { FAIL("no memory row names the countdown to its trap sites"); }

    void addPollCallSite() override { FAIL("no memory row polls"); }

    void addCallSite(uint32_t /*outgoingBytes*/) override { FAIL("no memory row polls"); }

    void addDiscardedSite() override { FAIL("no memory row calls"); }

    void setExceptionEdges() override { FAIL("no memory row throws"); }

    /// The heap the given base and bound are of.
    arm64::HeapRegisters heap {};
    /// The block's check of an array the given length and relative offset are of.
    arm64::CheckedObject checked {};

    [[nodiscard]] VirtualRegister operandRegisterOf(std::size_t) override
    {
        FAIL("no memory row reads an operand past the four slots");
        return {};
    }

  private:
    std::map<arm64::Derivation, VirtualRegister> _registers;
};

/// The row @p row's steps (StepRows.def) emitted into @p scratch, under @p facts, of the instruction whose
/// operands' registers are @p operands and whose immediates are @p immediates, its result of @p resultType,
/// the selector's registers from @p providers.
arm64::StepBindings emitRow(Scratch const& scratch,
                            arm64::StepRowId row,
                            isoline::compiler::machine::Facts facts,
                            std::span<std::optional<VirtualRegister> const> operands,
                            std::span<uint64_t const> immediates,
                            GivenProviders* providers = nullptr,
                            Type resultType = Type::Pointer)
{
    auto* const given = providers;
    auto const registerOf = [&](arm64::Derivation derivation) {
        return given == nullptr ? std::nullopt : given->given(derivation);
    };
    if (given != nullptr)
    {
        given->heap.base = registerOf(arm64::Derivation::HeapBase).value_or(VirtualRegister {});
        given->heap.bound = registerOf(arm64::Derivation::HeapBound).value_or(VirtualRegister {});
        given->checked.relative = registerOf(arm64::Derivation::ArrayRelative).value_or(VirtualRegister {});
        given->checked.length = registerOf(arm64::Derivation::ArrayLength);
    }
    return arm64::emitSteps(scratch.writer,
                            arm64::stepRow(row).used(),
                            facts,
                            arm64::StepInputs { .operands = operands,
                                                .immediates = immediates,
                                                .constants = {},
                                                .folded = {},
                                                .foldedOperation = std::nullopt,
                                                .foldedCondition = std::nullopt,
                                                .guarded = {},
                                                .resultType = resultType,
                                                .providers = providers,
                                                .heap = given == nullptr ? nullptr : &given->heap,
                                                .checked = given == nullptr ? nullptr : &given->checked,
                                                .limit = registerOf(arm64::Derivation::BoundLess),
                                                .widened = registerOf(arm64::Derivation::WidenedIndex) });
}

/// The register the row's steps bound the result to (emitRow()).
VirtualRegister resultOf(arm64::StepBindings const& bindings)
{
    REQUIRE(bindings.resultCount == 1);
    return bindings.results[0];
}

/// Checks that the row @p row's clamps, under @p facts, keep their value exactly where its traps ahead of
/// them are not taken: each csel's condition false wherever each such trap's holds and true wherever it does
/// not, on every value of the flags.
void checkClampIsTheTrapCondition(arm64::StepRowId row, isoline::compiler::machine::Facts facts)
{
    auto traps = std::vector<ConditionCode> {};
    auto keeps = std::vector<ConditionCode> {};
    for (auto const& step: arm64::stepRow(row).used())
    {
        if (!isoline::compiler::machine::appliesUnder(step, facts))
            continue;
        // The traps ahead of the clamp: a later one guards something else (checkArrayIndex's heap bound).
        if (step.kind == isoline::compiler::machine::StepKind::Trap
            && step.operands[0].slot == isoline::compiler::machine::Slot::Condition && keeps.empty())
            traps.push_back(static_cast<ConditionCode>(step.operands[0].value));
        if (step.kind == isoline::compiler::machine::StepKind::Instruction
            && (step.form == std::to_underlying(arm64::Mnemonic::CselX)
                || step.form == std::to_underlying(arm64::Mnemonic::CselW)))
            keeps.push_back(static_cast<ConditionCode>(step.operands[3].value));
    }
    REQUIRE_FALSE(traps.empty());
    REQUIRE_FALSE(keeps.empty());
    for (auto const nzcv: std::views::iota(0U, 16U))
    {
        auto const flags = arm64::testing::EvaluatedFlags { .isNegative = (nzcv & 8U) != 0,
                                                            .isZero = (nzcv & 4U) != 0,
                                                            .hasCarry = (nzcv & 2U) != 0,
                                                            .hasOverflow = (nzcv & 1U) != 0 };
        for (auto const trap: traps)
            for (auto const keep: keeps)
                CHECK(arm64::testing::conditionHolds(trap, flags)
                      != arm64::testing::conditionHolds(keep, flags));
    }
}

/// The CheckMemory row's steps (StepRows.def) for @p check of an index of @p indexType, emitted into
/// @p scratch: its limit and widened index the ones @p check holds, if any (the selector's).
/// @return The pointer; none where the address is folded into its user.
std::optional<VirtualRegister> checkMemoryRow(Scratch const& scratch,
                                              Type indexType,
                                              arm64::MemoryCheck const& check)
{
    auto providers = GivenProviders {};
    if (check.limit)
        providers.give(arm64::Derivation::BoundLess, *check.limit);
    if (check.widenedIndex)
        providers.give(arm64::Derivation::WidenedIndex, *check.widenedIndex);
    auto const facts = arm64::memoryCheckFactsOf(
        check, indexType, check.widenedIndex ? arm64::IndexWidening::Widened : arm64::IndexWidening::None);
    auto const operands = std::array { std::optional { check.index },
                                       std::optional { check.base },
                                       std::optional { check.bound } };
    auto const immediates = std::array { uint64_t { 0 }, check.offset, check.size };
    auto const bindings =
        emitRow(scratch, arm64::StepRowId::CheckMemory, facts, operands, immediates, &providers);
    if (bindings.resultCount == 0)
        return std::nullopt;
    return bindings.results[0];
}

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

/// The offset of every inBoundsAddress operation of @p function, the IR @p selection was selected from.
[[nodiscard]] std::multiset<uint64_t> inBoundsOffsetsOf(
    isoline::compiler::intermediate::Function const& function)
{
    auto offsets = std::multiset<uint64_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (auto const& instruction = function.instruction(index);
            instruction.operation == isoline::compiler::intermediate::Operation::InBoundsAddress)
            offsets.insert(function.immediates(instruction.immediates)[1]);
    return offsets;
}

/// Where guest-memory addresses flow through a selected function, instruction by instruction, checking each
/// access against the clamp (Arm64Memory.clampCoversTheStaticOffset).
class GuestAccessTrace
{
  public:
    /// A trace of @p instructions that knows every memory's base first: the blocks are listed by number, not
    /// in dominance order, so the base may be loaded in a block listed after its uses. The x27 chain is three
    /// loads deep, so three passes find it. @p inBoundsOffsets are the IR's inBoundsAddress operations, by
    /// offset: the only base-plus-constant pointers the trace excuses from the clamp, each once. A clamp is a
    /// csel of the zero register, followed by csdb where @p barrier is SpeculationBarrier::AfterClamp.
    GuestAccessTrace(std::vector<SelectedInstruction> const& instructions,
                     std::multiset<uint64_t> inBoundsOffsets,
                     SpeculationBarrier barrier):
        _inBoundsOffsets { std::move(inBoundsOffsets) }, _barrier { barrier }
    {
        for ([[maybe_unused]] auto const pass: std::views::iota(0, 3))
            for (auto const& instruction: instructions)
                if (auto const uses = usesOf(instruction); uses.memory)
                    metadata(*uses.memory, uses.defined);
    }

    /// Follows instruction @p at of @p instructions.
    void step(std::vector<SelectedInstruction> const& instructions, std::size_t at)
    {
        auto const& instruction = instructions[at];
        auto const uses = usesOf(instruction);
        if (instruction.name == "MoveConstant")
            for (auto const defined: uses.defined)
                _constants.emplace(defined, static_cast<uint64_t>(immediateAt(instruction, 1)));
        if (uses.memory)
        {
            access(*uses.memory, uses.defined);
            return;
        }
        // inBoundsAddress: the base plus the constant of one of the IR's inBoundsAddress operations; anything
        // else the base reaches is derived, its shape notwithstanding.
        if (uses.base && !uses.derived && !uses.other && consumeInBounds(instruction))
            _inBounds.insert(uses.defined.begin(), uses.defined.end());
        else if (uses.base || uses.derived)
            _derived.insert(uses.defined.begin(), uses.defined.end());
        if (instruction.name == "CselX" && isZero(registerAt(instruction, 2))
            && (_barrier == SpeculationBarrier::None
                || (at + 1 < instructions.size() && instructions[at + 1].name == "Csdb")))
        {
            _guarded.erase(registerAt(instruction, 1).number);
            _clamped.insert(registerAt(instruction, 0).number);
            return;
        }
        checkClampedUses(instruction);
    }

    [[nodiscard]] bool foundBase() const noexcept { return !_bases.empty(); }
    [[nodiscard]] int accesses() const noexcept { return _accesses; }
    [[nodiscard]] bool everyGuardClamped() const noexcept { return _guarded.empty(); }
    /// Whether every inBoundsAddress operation of the IR met its add.
    [[nodiscard]] bool everyInBoundsAddressMet() const noexcept { return _inBoundsOffsets.empty(); }

  private:
    /// What one instruction defines and reads.
    struct Uses
    {
        std::vector<uint32_t> defined;       ///< The virtual registers it defines.
        std::optional<MemoryOperand> memory; ///< Its memory operand.
        bool base = false;                   ///< It reads a memory's base.
        bool derived = false;                ///< It reads an address derived from one.
        bool other = false;                  ///< It reads another register, no constant.
    };

    [[nodiscard]] static bool isIn(std::set<uint32_t> const& set, RegisterName const& name)
    {
        return name.kind == RegisterKind::Virtual && set.contains(name.number);
    }

    /// The constant @p instruction adds to the base: add (immediate)'s imm12 shifted, or the value of add
    /// (register)'s MoveConstant; none for anything else.
    [[nodiscard]] std::optional<uint64_t> addedConstantOf(SelectedInstruction const& instruction) const
    {
        if (instruction.name == "AddImmediateX")
            return static_cast<uint64_t>(immediateAt(instruction, 2))
                   << (immediateAt(instruction, 3) == 1 ? 12U : 0U);
        if (instruction.name != "AddX")
            return std::nullopt;
        auto const added = registerAt(instruction, 2);
        if (added.kind != RegisterKind::Virtual)
            return std::nullopt;
        auto const constant = _constants.find(added.number);
        if (constant == _constants.end())
            return std::nullopt;
        return constant->second;
    }

    /// Whether @p instruction, which adds to a memory's base, is an inBoundsAddress operation's add: its
    /// constant one the IR's operations still hold, which it then takes.
    bool consumeInBounds(SelectedInstruction const& instruction)
    {
        auto const constant = addedConstantOf(instruction);
        if (!constant)
            return false;
        auto const offset = _inBoundsOffsets.find(*constant);
        if (offset == _inBoundsOffsets.end())
            return false;
        _inBoundsOffsets.erase(offset);
        return true;
    }

    [[nodiscard]] Uses usesOf(SelectedInstruction const& instruction) const
    {
        auto uses = Uses {};
        for (auto const& operand: instruction.operands)
        {
            if (auto const* access = std::get_if<MemoryOperand>(&operand))
            {
                uses.memory = *access;
                continue;
            }
            auto const* reg = std::get_if<RegisterOperand>(&operand);
            if (reg == nullptr || reg->name.kind != RegisterKind::Virtual)
                continue;
            auto const number = reg->name.number;
            if (reg->role == OperandRole::Def)
                uses.defined.push_back(number);
            else if (_bases.contains(number))
                uses.base = true;
            else if (_derived.contains(number) || _inBounds.contains(number))
                uses.derived = true;
            else if (!_constants.contains(number))
                uses.other = true;
        }
        return uses;
    }

    /// Whether @p memory reads a memory's metadata: its view, through x27, or the view's Base field. Records
    /// what @p defined then holds.
    bool metadata(MemoryOperand const& memory, std::vector<uint32_t> const& defined)
    {
        auto const x27 = RegisterName::of(arm64::physical(arm64::InstanceContextRegister));
        auto const memoriesOffset = static_cast<int64_t>(layoutOf(InstanceContextField::Memories).offset);
        auto const memory0Offset = static_cast<int64_t>(layoutOf(InstanceContextField::Memory0).offset);
        auto const baseOffset = static_cast<int64_t>(layoutOf(MemoryViewField::Base).offset);
        if (memory.base == x27 && memory.displacement == memoriesOffset)
            _arrays.insert(defined.begin(), defined.end());
        else if ((memory.base == x27 && memory.displacement == memory0Offset) || isIn(_arrays, memory.base))
            _views.insert(defined.begin(), defined.end());
        else if (isIn(_views, memory.base) && memory.displacement == baseOffset)
            _bases.insert(defined.begin(), defined.end());
        else
            return false;
        return true;
    }

    void access(MemoryOperand const& memory, std::vector<uint32_t> const& defined)
    {
        if (metadata(memory, defined))
            return;
        if (isIn(_inBounds, memory.base) && memory.index.kind == RegisterKind::None)
        {
            ++_accesses;
            CHECK(memory.displacement <= 0);
        }
        else if (reachesGuestMemory(memory.base) || reachesGuestMemory(memory.index))
        {
            // A guest-memory access: only ever through a clamped register, reaching back from it.
            ++_accesses;
            CHECK(isIn(_clamped, memory.base));
            CHECK(memory.index.kind == RegisterKind::None);
            CHECK(memory.displacement <= 0);
        }
    }

    [[nodiscard]] bool reachesGuestMemory(RegisterName const& name) const
    {
        return isIn(_bases, name) || isIn(_derived, name) || isIn(_inBounds, name);
    }

    void checkClampedUses(SelectedInstruction const& instruction)
    {
        for (auto const [slot, operand]: core::views::enumerate(instruction.operands))
        {
            auto const* reg = std::get_if<RegisterOperand>(&operand);
            if (reg == nullptr || reg->role != OperandRole::Use || !isIn(_clamped, reg->name))
                continue;
            // guardAddress: its compare with 0, and its add, whose sum must be clamped before any use.
            if (instruction.name == "SubsImmediateX")
            {
                CHECK(immediateAt(instruction, 2) == 0);
                continue;
            }
            CHECK((instruction.name == "AddImmediateX" || instruction.name == "AddX"));
            CHECK(slot == 1);
            _guarded.insert(registerAt(instruction, 0).number);
        }
    }

    std::set<uint32_t> _arrays;
    std::set<uint32_t> _views;
    std::set<uint32_t> _bases;
    std::map<uint32_t, uint64_t> _constants; ///< Each MoveConstant's register, and its value.
    std::set<uint32_t> _inBounds;
    std::set<uint32_t> _derived;
    std::set<uint32_t> _clamped;
    std::set<uint32_t> _guarded;
    std::multiset<uint64_t> _inBoundsOffsets;
    SpeculationBarrier _barrier;
    int _accesses = 0;
};

} // namespace

TEST_CASE("Arm64Memory.checkShapeUnderSpectre")
{
    // The index zero-extended by a W move, the encodable offset + size added into the end (a plain add, no
    // extended register), cmp, b.hi, add of the base, csel ls, ldur [pointer, #−size]; csdb after the csel
    // under SpeculationBarrier::AfterClamp alone.
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    INFO("barrier " << int { std::to_underlying(barrier) });
    auto const selection = selectionOf(moduleOf("i32", "i32", "(drop (i32.load offset=16 (local.get 0)))"),
                                       SelectionOptions { .speculationBarrier = barrier });
    auto const& instructions = selection.instructions;
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    auto sequence = std::vector<std::string_view> { "OrrW", "AddImmediateX", "SubsX", "TrapIf",
                                                    "AddX", "CselX",         "LdurW" };
    if (barrier == SpeculationBarrier::AfterClamp)
        sequence.insert(sequence.end() - 1, "Csdb");
    CHECK(std::ranges::count(names, std::string_view { "Csdb" })
          == (barrier == SpeculationBarrier::AfterClamp ? 1 : 0));
    auto const found = std::ranges::search(names, sequence);
    REQUIRE_FALSE(found.empty());
    auto const at = static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
    auto const& widened = instructions[at];
    auto const& end = instructions[at + 1];
    auto const& compare = instructions[at + 2];
    auto const& trap = instructions[at + 3];
    auto const& pointer = instructions[at + 4];
    auto const& clamp = instructions[at + 5];
    auto const& load = instructions[at + sequence.size() - 1];
    // The end is the index's low word, zero-extended, plus offset + size.
    CHECK(registerAt(widened, 2) == indexRegisterOf(instructions));
    CHECK(registerAt(end, 1) == registerAt(widened, 0));
    CHECK(immediateAt(end, 2) == 16 + 4);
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
    // Review Focus 3: every guest-memory access goes through a register a csel clamped, adding no
    // positive displacement and no register to it; the one other use of a clamped register is guardAddress's
    // add, which is clamped again. A guest-memory access is one whose address derives from a memory's base:
    // the Base field of a memory's view, which is x27's Memory0 or an entry of x27's Memories. The one
    // exception is inBoundsAddress's pointer, the base plus a constant (no index the guest chose reaches it),
    // which an access may use as it is, reaching back from it: the exception is keyed on the IR's
    // inBoundsAddress operations, each excusing one add of its own constant, so that an unclamped base plus a
    // constant of any other origin is still caught.
    // Under SpeculationBarrier::AfterClamp a clamp is the csel and its csdb.
    auto inBoundsOperations = std::size_t { 0 };
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    INFO("barrier " << int { std::to_underlying(barrier) });
    for (auto const& [wat, plain]: memoryModules(SpectreGuard::Enabled))
    {
        INFO(wat);
        // The frame's operations kept, so that memory 0's base is loaded where the function reads it.
        auto options = plain;
        options.frame = arm64::testing::FrameRewrite::None;
        options.speculationBarrier = barrier;
        auto const selection = selectionOf(wat, options);
        auto offsets = inBoundsOffsetsOf(*selection.selected->translated->function);
        inBoundsOperations += offsets.size();
        auto trace = GuestAccessTrace { selection.instructions, std::move(offsets), barrier };
        for (auto const index: std::views::iota(std::size_t { 0 }, selection.instructions.size()))
        {
            INFO(index << ' ' << selection.instructions[index].name);
            trace.step(selection.instructions, index);
        }
        // The memory's base was found, and every access the module makes reached through it.
        CHECK(trace.foundBase());
        CHECK(trace.accesses() > 0);
        // Every guardAddress sum met its own clamp, and every inBoundsAddress its add.
        CHECK(trace.everyGuardClamped());
        CHECK(trace.everyInBoundsAddressMet());
    }
    // The optimized module's constant address made one at least: the exception is exercised.
    CHECK(inBoundsOperations > 0);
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
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "CselX" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Csdb" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddX" }));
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
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "CselX" }));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Csdb" }));
        auto const pointer = selection.instructions[positionOf(selection.instructions, "AddX")];
        auto const load = selection.instructions[positionOf(selection.instructions, "LdurX")];
        CHECK(memoryOf(load).base == registerAt(pointer, 0));
        CHECK(memoryOf(load).displacement == -8);
    }
    SECTION("offset 0 of a check of two uses keeps the pointer")
    {
        // Two live accesses of one index, which the passes widen into one check: the second reaches its
        // address from the first's pointer (guardAddress), so the check's pointer has two uses. (Two loads of
        // one address would be one load, and two dropped ones none.)
        auto options = unclamped;
        options.optimization = arm64::testing::Optimization::Passes;
        auto const selection = selectionOf(
            moduleOf(
                "i32", "i32", "(drop (i32.add (i32.load (local.get 0)) (i32.load offset=4 (local.get 0))))"),
            options);
        CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::LoadRegisterOffset) == 0);
        CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::Load) == 2);
    }
}

TEST_CASE("Arm64Memory.memory32NeverUsesTheRawXIndex")
{
    // Review Focus 2: every memory32 address computation reads its index through uxtw, an extended-register
    // add's or a register offset's, or through a W move that zero-extends it.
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
                    // An extended-register add's uxtw, or the W move that widens it for the block's checks
                    // (MemoryCheck::widenedIndex).
                    if (instruction.name == "OrrW")
                    {
                        CHECK(slot == 2);
                        CHECK(isZero(registerAt(instruction, 1)));
                        continue;
                    }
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
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddExtendedX" }));
    // One trap branch: the carry has no branch of its own.
    CHECK(std::ranges::count(names, std::string_view { "TrapIf" }) == 1);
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
    auto const end = positionOf(instructions, "AddX", constant);
    auto const trap = positionOf(instructions, "TrapIf", end);
    CHECK(trap < positionOf(instructions, "LdurW", trap));
}

TEST_CASE("Arm64Memory.widenedChecksReachPastTheUnscaledRange")
{
    // A window of accesses 600 bytes apart, widened into one check: its pointer's bias (604) lies past ldur's
    // reach (−256), so the access subtracts it first and loads at [start, #0]; every unscaled access stays
    // within its field. (shootout-ed25519 compiled to an unencodable ldur here.)
    for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
    {
        INFO("spectre " << std::to_underlying(spectre));
        auto options = SelectionOptions { .spectre = spectre };
        options.optimization = arm64::testing::Optimization::Passes;
        auto const selection = selectionOf(
            moduleOf("i32",
                     "i32",
                     "(drop (i32.add (i32.load (local.get 0)) (i32.load offset=600 (local.get 0))))"),
            options);
        auto const& instructions = selection.instructions;
        auto const subtract = positionOf(instructions, "SubImmediateX");
        CHECK(immediateAt(instructions[subtract], 2) == 604);
        auto const load = positionOf(instructions, "LdurW", subtract);
        CHECK(memoryOf(instructions[load]).base == registerAt(instructions[subtract], 0));
        CHECK(memoryOf(instructions[load]).displacement == 0);
        for (auto const& instruction: instructions)
            if (instruction.name.starts_with("Ldur") || instruction.name.starts_with("Stur"))
                CHECK(memoryOf(instruction).displacement >= -256);
    }
}

TEST_CASE("Arm64Memory.tableSlotsByField")
{
    // table.get and table.set: the slot pointer clamped (csel lo), then the slot's word read whole, and
    // written whole with its row beside it (RefSlot's offsets): the row the kind's select left (csel eq), the
    // address of which was clamped against the rows' capacity (csel lo) first; never a 16-byte copy.
    using isoline::compiler::RefSlotField;
    auto const offsetOf = [](RefSlotField field) {
        return static_cast<int64_t>(isoline::compiler::layoutOf(field).offset);
    };
    auto const selection = selectionOf(R"((module (table 4 funcref)
  (func (param i32) (table.set (local.get 0) (table.get (local.get 0))))))");
    auto const& instructions = selection.instructions;
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    auto clamps = std::vector<RegisterName> {};
    auto kinds = std::vector<RegisterName> {};
    for (auto const& instruction: instructions)
        if (instruction.name == "CselX")
        {
            CHECK(isZero(registerAt(instruction, 2)));
            if (immediateAt(instruction, 3) == std::to_underlying(ConditionCode::Equal))
                kinds.push_back(registerAt(instruction, 0));
            else
            {
                CHECK(immediateAt(instruction, 3) == std::to_underlying(ConditionCode::CarryClear));
                clamps.push_back(registerAt(instruction, 0));
            }
        }
    // Two slot pointers, and the row's address.
    REQUIRE(clamps.size() == 3);
    REQUIRE(kinds.size() == 1);
    // The slot's address: data + index << log2(sizeof(RefSlot)), the index a W move's.
    auto const element = instructions[positionOf(instructions, "AddShiftedX")];
    CHECK(immediateAt(element, 4) == std::countr_zero(isoline::compiler::RefSlotBytes));
    auto fields = std::vector<std::pair<std::string_view, int64_t>> {};
    for (auto const& instruction: instructions)
        for (auto const& operand: instruction.operands)
            if (auto const* memory = std::get_if<MemoryOperand>(&operand);
                memory != nullptr && std::ranges::contains(clamps, memory->base))
                fields.emplace_back(instruction.name, memory->displacement);
    auto const expected = std::vector<std::pair<std::string_view, int64_t>> {
        { "LdurX", offsetOf(RefSlotField::Word) },
        { "SturX", offsetOf(RefSlotField::Word) },
        { "SturX", offsetOf(RefSlotField::Row) },
    };
    CHECK(fields == expected);
    // The row written is the kind's select.
    auto const row = std::ranges::find_if(instructions, [&](SelectedInstruction const& instruction) {
        return instruction.name == "SturX"
               && memoryOf(instruction).displacement == offsetOf(RefSlotField::Row);
    });
    REQUIRE(row != instructions.end());
    CHECK(registerAt(*row, 0) == kinds.front());
}

TEST_CASE("Arm64Memory.callIndirectChecksInTheReferenceOrder")
{
    // P5's order: the table check, the null check, the type; the slot traps naming the index, its pointer
    // clamped, and its row read from it (loadTableRow) null-checked by one cbz, naming the index, and clamped
    // nowhere:
    // the store formed it within its rows. The function address is no operand of the call: its host-call path
    // reads it from the row.
    auto const selection = selectionOf(R"((module (type $t (func (param i32))) (table 2 funcref)
  (func (param i32) (call_indirect (type $t) (local.get 0) (local.get 0)))))");
    auto traps = std::vector<std::pair<std::string_view, TrapCode>> {};
    for (auto const& instruction: selection.instructions)
        if (instruction.name == "TrapIf" || instruction.name == "TrapIfSubject"
            || instruction.name == "TrapIfZeroSubject")
            traps.emplace_back(instruction.name, static_cast<TrapCode>(immediateAt(instruction, 1)));
    auto const expected = std::vector<std::pair<std::string_view, TrapCode>> {
        { "TrapIfSubject", TrapCode::UndefinedElement },
        { "TrapIfZeroSubject", TrapCode::UninitializedElement },
        { "TrapIf", TrapCode::IndirectCallTypeMismatch },
    };
    CHECK(traps == expected);
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    CHECK(std::ranges::count(names, std::string_view { "CselX" }) == 1);
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "Csdb" }));
    CHECK(positionOf(selection.instructions, "CallDispatched")
          > positionOf(selection.instructions, "TrapIf"));
}

TEST_CASE("Arm64Memory.tableTrapsNameTheCountdownAfterTheirOwnOperands")
{
    // A trap_countdown before the table's checks, in place of the store translation makes before the call:
    // each of their trap sites names the countdown last, a null slot's after its index's width.
    namespace intermediate = isoline::compiler::intermediate;
    using isoline::compiler::arm64::OperandWidth;
    auto options = SelectionOptions {};
    options.frame = isoline::compiler::arm64::testing::FrameRewrite::None;
    options.rewrite = [](intermediate::Function& function) {
        auto builder = intermediate::Builder { function };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            if (auto& instruction = function.instruction(index);
                instruction.operation == intermediate::Operation::StoreContext)
            {
                instruction.operation = intermediate::Operation::TrapCountdown;
                builder.replaceImmediates(index, {});
            }
    };
    for (auto const& [index, width]: { std::pair { std::string_view { "i32" }, OperandWidth::W32 },
                                       std::pair { std::string_view { "i64" }, OperandWidth::X64 } })
    {
        CAPTURE(index);
        auto const selection = selectionOf(std::format(R"((module (type $t (func)) (table {0} 2 funcref)
  (func (param {0} i32)
    (loop $l (call_indirect (type $t) (local.get 0)) (br_if $l (local.get 1))))))",
                                                       index),
                                           options);
        auto const& instructions = selection.instructions;
        INFO(joined(namesOf(*selection.selected->function)));
        auto const& ofSize = instructions[positionOf(instructions, "TrapIfSubject")];
        auto const& ofNull = instructions[positionOf(instructions, "TrapIfZeroSubject")];
        REQUIRE(ofSize.operands.size() == 4);
        REQUIRE(ofNull.operands.size() == 5);
        CHECK(immediateAt(ofNull, 3) == std::to_underlying(width));
        CHECK(registerAt(ofNull, 4) == registerAt(ofSize, 3));
        CHECK(registerAt(ofNull, 4) != registerAt(ofNull, 2));
    }
}

TEST_CASE("Arm64Memory.speculationBarrierOnlyWhereAskedFor")
{
    // Ruling 2026-12-12 (arm64's clamp without csdb): every Spectre clamp is a csel of the zero register; by
    // default no csdb follows it, and under SpeculationBarrier::AfterClamp a csdb follows each one. Over the
    // kinds of clamp: a checked memory access, a table slot (call_indirect's too, which reads the slot's row
    // and clamps no address), and the row table.set writes (its address's clamp and its kind's select).
    // br_table's is Arm64Lowering.switchTableClampsTheIndex.
    struct Site
    {
        std::string_view name; ///< What is clamped.
        std::string_view wat;  ///< A module that clamps it.
        std::size_t clamps;    ///< Its clamps.
    };
    for (auto const& [name, wat, clamps]: std::to_array<Site>({
             { "memory",
               "(module (memory 1) (func (param i32) (drop (i32.load offset=16 (local.get 0)))))",
               1 },
             { "table", "(module (table 4 funcref) (func (param i32) (drop (table.get (local.get 0)))))", 1 },
             { "dispatch",
               "(module (type $t (func)) (table 2 funcref)"
               " (func (param i32) (call_indirect (type $t) (local.get 0))))",
               1 },
             { "slot row",
               "(module (table 2 funcref) (func (param i32) (table.set (local.get 0) (ref.null func))))",
               3 },
         }))
        for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
        {
            INFO(name << " barrier " << int { std::to_underlying(barrier) });
            auto const selection = selectionOf(wat, SelectionOptions { .speculationBarrier = barrier });
            auto const& instructions = selection.instructions;
            INFO(joined(namesOf(*selection.selected->function)));
            auto selects = std::size_t { 0 };
            auto barriers = std::size_t { 0 };
            for (auto const [position, instruction]: core::views::enumerate(instructions))
            {
                if (instruction.name == "Csdb")
                    ++barriers;
                if (instruction.name != "CselX" || !isZero(registerAt(instruction, 2)))
                    continue;
                ++selects;
                auto const next = static_cast<std::size_t>(position) + 1;
                CHECK((next < instructions.size() && instructions[next].name == "Csdb")
                      == (barrier == SpeculationBarrier::AfterClamp));
            }
            CHECK(selects == clamps);
            CHECK(barriers == (barrier == SpeculationBarrier::AfterClamp ? clamps : 0));
        }
}

TEST_CASE("Arm64Memory.aBoundedIndexEndsWithOneWAdd")
{
    // checkMemory32 of an index whose bound keeps index + offset + size below 2^32 forms the end with one W
    // add of the encodable span: no reach in a register (no MoveConstant, no extended add). The W add reads
    // the index's low 32 bits alone and zero-extends, so every edge row keeps its outcome with its register's
    // high bits set. A bound the sum may wrap past, or a span no add immediate encodes, zero-extends the
    // index by a W move first and adds to it: never an extended-register add.
    constexpr auto Base = uint64_t { 0x10'0000 };
    constexpr auto Ones32 = uint64_t { std::numeric_limits<uint32_t>::max() };
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
    {
        if (edge.indexType != Type::I32)
            continue;
        auto const low = edge.index & Ones32;
        auto const span = edge.offset + edge.size;
        for (auto const maximum: { low, Ones32 - span + 1, Ones32 })
        {
            INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " maximum "
                          << maximum);
            if (maximum < low)
                continue; // no bound of this index
            auto scratch = Scratch {};
            auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            auto const bound = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            auto const pointer = checkMemoryRow(scratch,
                                                Type::I32,
                                                arm64::MemoryCheck { .index = index,
                                                                     .base = base,
                                                                     .bound = bound,
                                                                     .offset = edge.offset,
                                                                     .size = edge.size,
                                                                     .spectre = SpectreGuard::Enabled,
                                                                     .indexMaximum = maximum });
            REQUIRE(pointer.has_value());
            auto const names = namesOf(scratch.function);
            INFO(joined(names));
            auto const wAdd = span <= 0xFF'F000 && maximum + span <= Ones32;
            CHECK(std::ranges::contains(names, std::string_view { "AddImmediateW" }) == wAdd);
            CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddExtendedX" }));
            CHECK(std::ranges::contains(names, std::string_view { "OrrW" }) == !wAdd);
            auto const evaluation = evaluate(scratch.function,
                                             scratch.block,
                                             { { std::to_underlying(index), edge.index | (Ones32 << 32) },
                                               { std::to_underlying(base), Base },
                                               { std::to_underlying(bound), edge.bound } });
            CHECK(evaluation.misunderstood == 0);
            if (edge.outcome == EdgeOutcome::Traps)
            {
                CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
                CHECK(evaluation.valueOf(*pointer) == 0);
            }
            else
            {
                CHECK_FALSE(evaluation.trap.has_value());
                CHECK(evaluation.valueOf(*pointer) - edge.size == Base + edge.fits);
            }
        }
    }
}

TEST_CASE("Arm64Memory.withinTheMinimumTheIndexIsClamped")
{
    // A 32-bit memory's check of offset 0 whose size its declared minimum holds clamps the index, not the
    // pointer (intermediate::MemoryClamp::Index): the index zero-extended by a W move; base + it beside
    // `cmp limit, index` (limit = bound − size, one sub for the block's checks of one bound and size); b.lo
    // to the trap; `csel pointer, base, hs`, so that a misspeculated access reads the memory's first bytes;
    // the access at [pointer], bias 0. No extended-register operation is on the access's path. A check of an
    // offset keeps the pointer clamp, and a selection that knows no minimum keeps it for every check.
    constexpr auto Wat = std::string_view {
        R"((module (memory 1)
  (func (param i32 i32) (result i64)
    (i64.add (i64.add (i64.load (local.get 0)) (i64.load (local.get 1))) (i64.load offset=16 (local.get 0))))))"
    };
    auto const declared =
        selectionOf(Wat, SelectionOptions { .minimums = arm64::testing::MemoryMinimums::Declared });
    auto const names = namesOf(*declared.selected->function);
    INFO(joined(names));
    auto const sequence =
        std::vector<std::string_view> { "OrrW", "AddX", "SubsX", "TrapIf", "CselX", "LdurX" };
    auto const& instructions = declared.instructions;
    auto clamped = std::size_t { 0 };
    for (auto found = std::ranges::search(names, sequence); !found.empty();
         found = std::ranges::search(std::ranges::subrange(found.end(), names.end()), sequence))
    {
        ++clamped;
        auto const at = static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
        auto const& widened = instructions[at];
        auto const& pointer = instructions[at + 1];
        auto const& compare = instructions[at + 2];
        auto const& trap = instructions[at + 3];
        auto const& clamp = instructions[at + 4];
        auto const& load = instructions[at + 5];
        CHECK(registerAt(pointer, 2) == registerAt(widened, 0));
        CHECK(isZero(registerAt(compare, 0)));
        CHECK(registerAt(compare, 2) == registerAt(widened, 0));
        CHECK(immediateAt(trap, 0) == std::to_underlying(ConditionCode::CarryClear));
        CHECK(registerAt(clamp, 1) == registerAt(pointer, 0));
        CHECK(registerAt(clamp, 2) == registerAt(pointer, 1)); // the base
        CHECK(immediateAt(clamp, 3) == std::to_underlying(ConditionCode::CarrySet));
        CHECK(memoryOf(load).base == registerAt(clamp, 0));
        CHECK(memoryOf(load).displacement == 0);
    }
    CHECK(clamped == 2);
    CHECK(std::ranges::count(names, std::string_view { "SubImmediateX" }) == 1); // one limit, bound − 8
    CHECK(std::ranges::count(names, std::string_view { "CselX" }) == 3); // offset 16 clamps its pointer
    auto const unknown = selectionOf(Wat);
    auto const unknownNames = namesOf(*unknown.selected->function);
    INFO(joined(unknownNames));
    CHECK(std::ranges::count(unknownNames, std::string_view { "SubImmediateX" }) == 0);
    CHECK(std::ranges::count(unknownNames, std::string_view { "CselX" }) == 3);
    CHECK(std::ranges::search(unknownNames, sequence).empty());
}

TEST_CASE("Arm64Memory.theIndexClampNeedsTheSpanWithinTheMinimum")
{
    // A span equal to the declared minimum takes the index clamp (one limit, bound − 8); one byte more, or
    // a static offset, keeps the pointer clamp; a 64-bit memory keeps it too.
    struct Row
    {
        std::string_view wat;
        bool indexClamped;
    };
    for (auto const& row: std::to_array<Row>({
             { "(module (memory 8 (pagesize 1)) (func (param i32) (result i64) (i64.load (local.get 0))))",
               true },
             { "(module (memory 7 (pagesize 1)) (func (param i32) (result i64) (i64.load (local.get 0))))",
               false },
             { "(module (memory 1) (func (param i32) (result i64) (i64.load offset=0xFFFFFFF8 (local.get "
               "0))))",
               false },
             { "(module (memory i64 1) (func (param i64) (result i64) (i64.load (local.get 0))))", false },
         }))
    {
        CAPTURE(row.wat);
        auto const selection =
            selectionOf(row.wat, SelectionOptions { .minimums = arm64::testing::MemoryMinimums::Declared });
        auto const names = namesOf(*selection.selected->function);
        INFO(joined(names));
        CHECK((std::ranges::count(names, std::string_view { "SubImmediateX" }) == 1) == row.indexClamped);
    }
}

TEST_CASE("Arm64Memory.anIndexClampedCheckHoldsOnEveryEdgeRow")
{
    // checkMemory32's index-clamped form (indexClampsOf()) on every edge row of offset 0 whose size the
    // bound holds (as a declared minimum does): it traps exactly where the row does, and a trapped check's
    // pointer is the base, a fitting one's base + the index's low 32 bits, whatever its high bits hold.
    constexpr auto Base = uint64_t { 0x10'0000 };
    constexpr auto Ones32 = uint64_t { std::numeric_limits<uint32_t>::max() };
    auto rows = 0;
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
    {
        if (edge.indexType != Type::I32 || edge.offset != 0 || edge.size > edge.bound)
            continue;
        ++rows;
        INFO("index " << edge.index << " size " << edge.size << " bound " << edge.bound);
        for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
        {
            auto scratch = Scratch {};
            auto const create = [&] {
                return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            };
            auto const index = create();
            auto const base = create();
            auto const bound = create();
            auto const limit = create();
            auto const pointer = checkMemoryRow(
                scratch,
                Type::I32,
                arm64::MemoryCheck { .index = index,
                                     .base = base,
                                     .bound = bound,
                                     .offset = 0,
                                     .size = edge.size,
                                     .spectre = spectre,
                                     .clamp = isoline::compiler::intermediate::MemoryClamp::Index,
                                     .limit = limit });
            REQUIRE(pointer.has_value());
            auto const evaluation = evaluate(scratch.function,
                                             scratch.block,
                                             { { std::to_underlying(index), edge.index | (Ones32 << 32) },
                                               { std::to_underlying(base), Base },
                                               { std::to_underlying(bound), edge.bound },
                                               { std::to_underlying(limit), edge.bound - edge.size } });
            CHECK(evaluation.misunderstood == 0);
            if (edge.outcome == EdgeOutcome::Traps)
            {
                CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
                if (spectre == SpectreGuard::Enabled)
                    CHECK(evaluation.valueOf(*pointer) == Base);
            }
            else
            {
                CHECK_FALSE(evaluation.trap.has_value());
                CHECK(evaluation.valueOf(*pointer) == Base + edge.fits);
            }
        }
    }
    CHECK(rows > 0);
}

TEST_CASE("Arm64Memory.aWidenedIndexEndsWithOneXAdd")
{
    // checkMemory32 given its index widened (a W move's, the high half 0): where no W add forms the end and
    // offset + size encodes as an add immediate (0 … 4095, or a multiple of 4096 up to 0xFFF000), one X add
    // of the span to it, no reach in a register; any other span keeps the reach and the extended add of the
    // raw index. Either way the end is uxtw(index) + offset + size, never wrapped, compared, trapped and
    // clamped as before, with the index's register's high bits set.
    constexpr auto Base = uint64_t { 0x10'0000 };
    constexpr auto Ones32 = uint64_t { std::numeric_limits<uint32_t>::max() };
    constexpr auto Page = uint64_t { 0x1'0000 };
    struct Edge
    {
        uint64_t index;  ///< The index register's low 32 bits.
        uint64_t offset; ///< The static offset.
        uint64_t size;   ///< The access's bytes.
        uint64_t bound;  ///< The memory's bytes.
        bool isWidened;  ///< Whether the end is an X add of the widened index.
    };
    auto edges = std::vector<Edge> {
        { 0, 0, 4, Page, true },
        { Page - 4, 0, 4, Page, true },
        { Page - 3, 0, 4, Page, true },
        // A span of 4095, the largest unshifted immediate, and of 4096, the smallest shifted one.
        { Page - 4095, 4091, 4, Page, true },
        { Page - 4094, 4091, 4, Page, true },
        { Page - 4096, 4092, 4, Page, true },
        { Page - 4095, 4092, 4, Page, true },
        // 4097 encodes as no add immediate: the reach.
        { Page - 4097, 4093, 4, Page, false },
        { Page - 4096, 4093, 4, Page, false },
        // 0xFFF000, the largest shifted immediate, and one past it.
        { 0, 0xFFF000 - 8, 8, 0x100'0000, true },
        { 0x1000, 0xFFF000 - 8, 8, 0x100'0000, true },
        { 0x1001, 0xFFF000 - 8, 8, 0x100'0000, true },
        { 0, 0xFFF001 - 8, 8, 0x100'0000, false },
        // The largest offset, with the largest index: an end past 2^32 that never wraps.
        { 0, Ones32, 8, Page, false },
        { Ones32, Ones32, 8, uint64_t { 1 } << 34, false },
        { Ones32, 0, 1, uint64_t { 1 } << 32, true },
        { Ones32, 0, 1, Ones32, true },
    };
    auto const encodes = [](uint64_t span) {
        return span <= 0xFFF || (span % 0x1000 == 0 && span <= 0xFFF000);
    };
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
        if (edge.indexType == Type::I32)
            edges.push_back({ edge.index & Ones32,
                              edge.offset,
                              edge.size,
                              edge.bound,
                              encodes(edge.offset + edge.size) });
    for (auto const& edge: edges)
    {
        INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                      << edge.bound);
        auto scratch = Scratch {};
        auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const bound = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const widened = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        scratch.writer.emit(
            arm64::Mnemonic::OrrW,
            { scratch.writer.def(widened),
              RegisterOperand { .name = RegisterName::of(arm64::physical(arm64::GeneralRegister::Zero)),
                                .role = OperandRole::Use },
              scratch.writer.use(index) });
        auto const check = arm64::MemoryCheck { .index = index,
                                                .base = base,
                                                .bound = bound,
                                                .offset = edge.offset,
                                                .size = edge.size,
                                                .spectre = SpectreGuard::Enabled,
                                                .widenedIndex = widened };
        CHECK(arm64::takesAWidenedIndex(check) == edge.isWidened);
        auto const pointer = checkMemoryRow(scratch, Type::I32, check);
        REQUIRE(pointer.has_value());
        auto const names = namesOf(scratch.function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "AddImmediateX" }) == (edge.isWidened ? 1 : 0));
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddExtendedX" }));
        CHECK(std::ranges::contains(names, std::string_view { "CselX" }));
        auto const evaluation = evaluate(scratch.function,
                                         scratch.block,
                                         { { std::to_underlying(index), edge.index | (Ones32 << 32) },
                                           { std::to_underlying(base), Base },
                                           { std::to_underlying(bound), edge.bound } });
        CHECK(evaluation.misunderstood == 0);
        auto const end = edge.index + edge.offset + edge.size;
        if (end > edge.bound)
        {
            CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
            CHECK(evaluation.valueOf(*pointer) == 0);
        }
        else
        {
            CHECK_FALSE(evaluation.trap.has_value());
            CHECK(evaluation.valueOf(*pointer) - edge.size == Base + edge.index + edge.offset);
        }
    }
}

TEST_CASE("Arm64Memory.checksOfOneIndexShareItsWidening")
{
    // Four accesses of one unbounded index in a block: the index zero-extended once (a W move), each end an
    // X add of its span to it; a single access zero-extends it for itself.
    auto const shared = selectionOf(moduleOf("i32",
                                             "i32",
                                             "(drop (i32.load offset=16 (local.get 0))) "
                                             "(drop (i32.load offset=256 (local.get 0))) "
                                             "(i32.store offset=512 (local.get 0) (i32.const 0)) "
                                             "(drop (i64.load offset=1024 (local.get 0)))"));
    auto const names = namesOf(*shared.selected->function);
    INFO(joined(names));
    CHECK(std::ranges::count(names, std::string_view { "OrrW" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "AddImmediateX" }) == 4);
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "AddExtendedX" }));
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "MoveConstant" }));
    SECTION("a 64-bit memory's index, and a guard-page layout's, are never widened")
    {
        auto const memory64 =
            selectionOf("(module (memory i64 1) (func (param i64) (drop (i32.load offset=16 (local.get 0))) "
                        "(drop (i32.load offset=256 (local.get 0)))))");
        auto const wide = namesOf(*memory64.selected->function);
        INFO(joined(wide));
        CHECK_FALSE(std::ranges::contains(wide, std::string_view { "OrrW" }));
        CHECK(std::ranges::count(wide, std::string_view { "AddsX" }) == 2);
        auto options = SelectionOptions {};
        options.translation.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                             .guardBytes = uint64_t { 32 } << 20 };
        auto const guarded = selectionOf(moduleOf("i32",
                                                  "i32",
                                                  "(drop (i32.load offset=16 (local.get 0))) "
                                                  "(drop (i32.load offset=256 (local.get 0)))"),
                                         options);
        auto const paged = namesOf(*guarded.selected->function);
        INFO(joined(paged));
        CHECK_FALSE(std::ranges::contains(paged, std::string_view { "OrrW" }));
        CHECK_FALSE(std::ranges::contains(paged, std::string_view { "AddImmediateX" }));
    }
    auto const single = selectionOf(moduleOf("i32", "i32", "(drop (i32.load offset=16 (local.get 0)))"));
    auto const alone = namesOf(*single.selected->function);
    INFO(joined(alone));
    // A single check widens its index for itself: the same W move and add, never an extended-register add.
    CHECK_FALSE(std::ranges::contains(alone, std::string_view { "AddExtendedX" }));
    CHECK(std::ranges::count(alone, std::string_view { "OrrW" }) == 1);
}

TEST_CASE("Arm64Memory.anIndexClampedWindowAddsItsOffsets")
{
    // The passes widen a window's loads of one index into its first check, of offset 0, which the memory's
    // minimum holds: index-clamped (its select leaves the base, never 0). The loads it covers then take their
    // addresses by one add each, without the 0-keeping compare and select, which an access past a pointer
    // clamped to 0 needs and one past the base does not: every byte they reach lies within the widened span,
    // which the minimum holds. The window's index is widened once, for the check and nothing else.
    auto options = SelectionOptions { .minimums = arm64::testing::MemoryMinimums::Declared };
    options.optimization = arm64::testing::Optimization::Passes;
    auto const selection = selectionOf(
        "(module (memory 1) (func (param i32) (result v128) (v128.xor (v128.xor (v128.load (local.get 0)) "
        "(v128.load offset=256 (local.get 0))) (v128.load offset=768 (local.get 0)))))",
        options);
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    CHECK(selection.selected->statistics.hitsOf(arm64::SelectionRowId::CheckMemory) == 1);
    CHECK(std::ranges::count(names, std::string_view { "TrapIf" }) == 1);
    CHECK(std::ranges::count(names, std::string_view { "CselX" }) == 1);
    CHECK_FALSE(std::ranges::contains(names, std::string_view { "SubsImmediateX" }));
    CHECK(std::ranges::count(names, std::string_view { "AddImmediateX" }) == 2);
    CHECK(std::ranges::count(names, std::string_view { "OrrW" }) == 1);
    SECTION("a window past the declared minimum keeps its 0")
    {
        // Explicit bounds, a memory of minimum 0: the widened check's bytes lie beyond what the minimum
        // holds, so it clamps its pointer to 0, and each later access keeps that 0 by its compare and select.
        auto const beyond = selectionOf(
            "(module (memory 0 2) (func (param i32) (result v128) (v128.xor (v128.load (local.get 0)) "
            "(v128.load offset=256 (local.get 0)))))",
            options);
        auto const kept = namesOf(*beyond.selected->function);
        INFO(joined(kept));
        CHECK(std::ranges::count(kept, std::string_view { "SubsImmediateX" }) == 1);
        CHECK(std::ranges::count(kept, std::string_view { "CselX" }) == 2);
    }
    SECTION("a window of a pointer clamped to 0 keeps its 0")
    {
        // The same loads at offsets past the window's first: its check is not of offset 0, so it clamps the
        // pointer to 0, and each later access keeps that 0 by its compare and select.
        auto const offset = selectionOf("(module (memory 1) (func (param i32) (result v128) (v128.xor "
                                        "(v128.load offset=16 (local.get 0)) "
                                        "(v128.load offset=256 (local.get 0)))))",
                                        options);
        auto const kept = namesOf(*offset.selected->function);
        INFO(joined(kept));
        CHECK(std::ranges::count(kept, std::string_view { "SubsImmediateX" }) == 1);
        CHECK(std::ranges::count(kept, std::string_view { "CselX" }) == 2);
    }
}

TEST_CASE("Arm64Memory.indexClampedChecksShareTheWidening")
{
    // Index-clamped checks of one index in a block, a store between them (no window): each compares the one
    // widened index with its limit and adds it to the base, the index zero-extended once.
    auto const selection =
        selectionOf(moduleOf("i32",
                             "i32",
                             "(v128.store (local.get 0) (v128.const i64x2 0 0)) "
                             "(v128.store offset=0 (local.get 0) (v128.const i64x2 1 1))"));
    auto const names = namesOf(*selection.selected->function);
    INFO(joined(names));
    CHECK(std::ranges::count(names, std::string_view { "OrrW" }) == 1);
}

TEST_CASE("Arm64Memory.guardsHoldOnEveryEdgeRow")
{
    // Every guard's lowering executed on every edge row of intermediate/testing/GuardEdges.hpp, past its trap
    // as a mispredicted branch would run: the trap where the contract traps, and under SpectreGuard::Enabled
    // the pointer its csel leaves, 0 there, so that the access reaches −size and nothing the guest chose.
    constexpr auto Base = uint64_t { 0x10'0000 };
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    INFO("barrier " << int { std::to_underlying(barrier) });
    SECTION("checkMemory")
    {
        for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
            for (auto const spectre: SpectreModes)
            {
                INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                              << edge.bound << " spectre " << static_cast<int>(spectre) << " barrier "
                              << static_cast<int>(barrier));
                auto scratch = Scratch {};
                auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const bound = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto const check = arm64::MemoryCheck { .index = index,
                                                        .base = base,
                                                        .bound = bound,
                                                        .offset = edge.offset,
                                                        .size = edge.size,
                                                        .spectre = spectre,
                                                        .barrier = barrier };
                auto const pointer = edge.indexType == Type::I32 ? checkMemoryRow(scratch, Type::I32, check)
                                                                 : checkMemoryRow(scratch, Type::I64, check);
                REQUIRE(pointer.has_value());
                auto const evaluation = evaluate(scratch.function,
                                                 scratch.block,
                                                 { { std::to_underlying(index), edge.index },
                                                   { std::to_underlying(base), Base },
                                                   { std::to_underlying(bound), edge.bound } });
                CHECK(evaluation.misunderstood == 0);
                // What intermediate/Guards.hpp says checkMemory computes.
                auto const computed = isoline::compiler::intermediate::guardMemoryAccess(
                    edge.indexType, edge.index, edge.offset, edge.size, edge.bound);
                CHECK(computed.has_value() == !evaluation.trap.has_value());
                if (computed.has_value() && !evaluation.trap.has_value())
                    CHECK(evaluation.valueOf(*pointer) - edge.size == Base + *computed);
                // The csdb follows the clamp where both are asked for, and nowhere else.
                CHECK(evaluation.barriers
                      == (spectre == SpectreGuard::Enabled && barrier == SpeculationBarrier::AfterClamp
                              ? 1U
                              : 0U));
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
        // The GuardAddress row's steps (StepRows.def), clamped: its offset an add immediate and not.
        for (auto const address: { uint64_t { 0 }, Base })
            for (auto const offset: { uint64_t { 4 }, uint64_t { 0x9000'0000 } })
            {
                auto scratch = Scratch {};
                auto const input = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto facts =
                    isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard };
                if (offset == 4)
                    facts = facts.with(isoline::compiler::machine::Fact::OffsetEncodes);
                if (barrier == SpeculationBarrier::AfterClamp)
                    facts = facts.with(isoline::compiler::machine::Fact::SpeculationBarrier);
                auto const operands = std::array { std::optional { input } };
                auto const immediates = std::array { offset };
                auto const bindings = arm64::emitSteps(
                    scratch.writer,
                    arm64::stepRow(arm64::StepRowId::GuardAddress).used(),
                    facts,
                    arm64::StepInputs { .operands = operands,
                                        .immediates = immediates,
                                        .constants = {},
                                        .folded = {},
                                        .foldedOperation = std::nullopt,
                                        .foldedCondition = std::nullopt,
                                        .guarded = {},
                                        .resultType = isoline::compiler::intermediate::Type::Pointer });
                REQUIRE(bindings.resultCount == 1);
                auto const moved = bindings.results[0];
                auto const evaluation =
                    evaluate(scratch.function, scratch.block, { { std::to_underlying(input), address } });
                CHECK(evaluation.misunderstood == 0);
                CHECK(evaluation.barriers == (barrier == SpeculationBarrier::AfterClamp ? 1U : 0U));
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
                    // The CheckTable row's steps (StepRows.def), table 0's view at View (read from the
                    // instance context, the evaluator taking x27 for 0), its data and size read from it.
                    constexpr auto View = uint64_t { 0x1000'0000 };
                    auto providers = GivenProviders {};
                    auto facts =
                        isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::TableIsZero };
                    if (edge.indexType == Type::I64)
                        facts = facts.with(isoline::compiler::machine::Fact::Index64);
                    if (arm64::trapNamesASubject(code))
                        facts = facts.with(isoline::compiler::machine::Fact::TrapNamesSubject);
                    if (spectre == SpectreGuard::Enabled)
                        facts = facts.with(isoline::compiler::machine::Fact::SpectreGuard);
                    if (barrier == SpeculationBarrier::AfterClamp)
                        facts = facts.with(isoline::compiler::machine::Fact::SpeculationBarrier);
                    auto const operands = std::array { std::optional { index } };
                    auto const immediates =
                        std::array { uint64_t { 0 }, uint64_t { std::to_underlying(code) } };
                    auto const pointer = resultOf(emitRow(
                        scratch, arm64::StepRowId::CheckTable, facts, operands, immediates, &providers));
                    auto const read = [&](uint64_t address, uint32_t bytes) -> uint64_t {
                        REQUIRE(bytes == 8);
                        if (address == TableViewAt)
                            return View;
                        REQUIRE((address == View || address == View + 8));
                        return address == View ? Data : edge.size;
                    };
                    auto const evaluation = evaluate(
                        scratch.function, scratch.block, { { std::to_underlying(index), edge.index } }, read);
                    CHECK(evaluation.misunderstood == 0);
                    // What intermediate/Guards.hpp says checkTable computes.
                    auto const computed = isoline::compiler::intermediate::guardTableIndex(
                        edge.indexType, edge.index, edge.size);
                    CHECK(computed.has_value() == !evaluation.trap.has_value());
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
                              == Data + (edge.fits * isoline::compiler::RefSlotBytes));
                    }
                }
    }
    SECTION("loadTableRow")
    {
        // The row a slot holds, read at the slot's row offset: a null one traps UninitializedElement naming
        // the index; any other is the row, selected by nothing, under either barrier, as the store formed it
        // within its rows. A slot pointer of 0, which checkTable's select leaves ahead of a mispredicted
        // check, reads the first page.
        constexpr auto Rows = uint64_t { 0x3000'0000 };
        constexpr auto RowOffset = int64_t { 8 };
        constexpr auto Data = uint64_t { 0x2000'0000 };
        for (auto const slotAt: { uint64_t { 0 }, Data })
            for (auto const row:
                 { uint64_t { 0 }, Rows, Rows + (7 * sizeof(isoline::runtime::FunctionDispatch)) })
            {
                INFO("slot " << slotAt << " row " << row);
                auto scratch = Scratch {};
                auto const general = [&] {
                    return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                };
                auto const slot = general();
                auto const index = general();
                // The LoadTableRow row's steps (StepRows.def): the slot and the index, the table, the row
                // offset and the code.
                auto const operands = std::array { std::optional { slot }, std::optional { index } };
                auto const immediates =
                    std::array { uint64_t { 0 },
                                 static_cast<uint64_t>(RowOffset),
                                 uint64_t { std::to_underlying(TrapCode::UninitializedElement) } };
                auto const loaded =
                    resultOf(emitRow(scratch, arm64::StepRowId::LoadTableRow, {}, operands, immediates));
                auto const read = [&](uint64_t address, uint32_t bytes) -> uint64_t {
                    REQUIRE(address == slotAt + RowOffset);
                    REQUIRE(bytes == 8);
                    return row;
                };
                auto const evaluation =
                    evaluate(scratch.function,
                             scratch.block,
                             { { std::to_underlying(slot), slotAt }, { std::to_underlying(index), 5 } },
                             read);
                CHECK(evaluation.misunderstood == 0);
                CHECK(evaluation.barriers == 0);
                CHECK(evaluation.valueOf(loaded) == row);
                if (row == 0)
                {
                    CHECK(evaluation.trap == TrapCode::UninitializedElement);
                    CHECK(evaluation.subject == 5);
                }
                else
                    CHECK_FALSE(evaluation.trap.has_value());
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

TEST_CASE("TypedReferences.dispatchClampHoldsUnderSpectreOnArm64")
{
    // checkFunctionReference (P5b Decision D8): a null reference traps NullFunctionReference, a non-null one
    // is never compared to trap, and under SpectreGuard::Enabled an address at or past the rows' capacity,
    // which only a misspeculated path forms, leaves a row of 0, as slotRowOf()'s select does
    // (DispatchGuardEdges: the same edges), with or without the csdb after it.
    constexpr auto Rows = uint64_t { 0x3000'0000 };
    constexpr auto FunctionKind = uint64_t { 1 };
    for (auto const& edge: isoline::compiler::intermediate::testing::DispatchGuardEdges)
        for (auto const spectre: SpectreModes)
            for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
                for (auto const isNull: { false, true })
                {
                    auto const address =
                        edge.reference >> isoline::compiler::intermediate::RefWordAddressShift;
                    auto const word =
                        isNull ? (address << isoline::compiler::intermediate::RefWordAddressShift)
                               : isoline::compiler::intermediate::testing::refWordOf(address, FunctionKind);
                    INFO("address " << address << " capacity " << edge.capacity << " null " << isNull
                                    << " spectre " << static_cast<int>(spectre) << " barrier "
                                    << static_cast<int>(barrier));
                    auto scratch = Scratch {};
                    auto const general = [&] {
                        return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                    };
                    auto const reference = general();
                    // The CheckFunctionReference row's steps (StepRows.def), the rows and the capacity read
                    // from the execution state (the evaluator taking x28 for 0).
                    auto providers = GivenProviders {};
                    auto facts = isoline::compiler::machine::Facts {};
                    if (spectre == SpectreGuard::Enabled)
                        facts = facts.with(isoline::compiler::machine::Fact::SpectreGuard);
                    if (barrier == SpeculationBarrier::AfterClamp)
                        facts = facts.with(isoline::compiler::machine::Fact::SpeculationBarrier);
                    auto const operands = std::array { std::optional { reference } };
                    auto const immediates =
                        std::array { uint64_t { std::to_underlying(TrapCode::NullFunctionReference) } };
                    auto const pointer = resultOf(emitRow(scratch,
                                                          arm64::StepRowId::CheckFunctionReference,
                                                          facts,
                                                          operands,
                                                          immediates,
                                                          &providers));
                    auto const read = [&](uint64_t at, uint32_t bytes) -> uint64_t {
                        if (at == DispatchRowsAt)
                            return Rows;
                        REQUIRE((at == DispatchCapacityAt && bytes == 4));
                        return edge.capacity;
                    };
                    auto const evaluation = evaluate(
                        scratch.function, scratch.block, { { std::to_underlying(reference), word } }, read);
                    CHECK(evaluation.misunderstood == 0);
                    CHECK_FALSE(evaluation.subject.has_value());
                    if (isNull)
                        CHECK(evaluation.trap == TrapCode::NullFunctionReference);
                    else
                        CHECK_FALSE(evaluation.trap.has_value());
                    auto const row = Rows + (address * sizeof(isoline::runtime::FunctionDispatch));
                    // What intermediate/Guards.hpp says checkFunctionReference computes under the guard.
                    CHECK(
                        isoline::compiler::intermediate::guardFunctionAddress(word, edge.capacity).has_value()
                        == (address < edge.capacity));
                    if (address < edge.capacity || spectre == SpectreGuard::Disabled)
                        CHECK(evaluation.valueOf(pointer) == row);
                    else
                        CHECK(evaluation.valueOf(pointer) == 0);
                }
}

TEST_CASE("TypedReferences.slotRowClampHoldsUnderSpectreOnArm64")
{
    // storeTableElement's row (slotRowOf(), P5b-a flat dispatch T3, review finding 1): a function's word
    // gives its row, any other kind none, and under SpectreGuard::Enabled an address at or past the rows'
    // capacity, which only a misspeculated path forms, gives none either, as checkFunctionReference's select
    // does (DispatchGuardEdges: the same edges), the clamp and the kind's select each followed by csdb
    // exactly under AfterClamp.
    constexpr auto Rows = uint64_t { 0x3000'0000 };
    for (auto const& edge: isoline::compiler::intermediate::testing::DispatchGuardEdges)
        for (auto const spectre: SpectreModes)
            for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
                for (auto const kind: { isoline::runtime::RefKind::Null,
                                        isoline::runtime::RefKind::Func,
                                        isoline::runtime::RefKind::Extern })
                {
                    auto const address =
                        edge.reference >> isoline::compiler::intermediate::RefWordAddressShift;
                    auto const word = isoline::compiler::intermediate::testing::refWordOf(
                        address, std::to_underlying(kind));
                    INFO("address " << address << " capacity " << edge.capacity << " kind "
                                    << static_cast<int>(kind) << " spectre " << static_cast<int>(spectre)
                                    << " barrier " << static_cast<int>(barrier));
                    auto scratch = Scratch {};
                    auto const general = [&] {
                        return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                    };
                    auto const reference = general();
                    auto const rows = general();
                    auto const capacity = general();
                    auto const row = arm64::slotRowOf(scratch.writer,
                                                      arm64::RefStore { .word = reference,
                                                                        .rows = rows,
                                                                        .capacity = capacity,
                                                                        .spectre = spectre,
                                                                        .barrier = barrier });
                    auto const evaluation = evaluate(scratch.function,
                                                     scratch.block,
                                                     { { std::to_underlying(reference), word },
                                                       { std::to_underlying(rows), Rows },
                                                       { std::to_underlying(capacity), edge.capacity } });
                    CHECK(evaluation.misunderstood == 0);
                    CHECK_FALSE(evaluation.trap.has_value());
                    CHECK(evaluation.barriers
                          == (spectre == SpectreGuard::Enabled && barrier == SpeculationBarrier::AfterClamp
                                  ? 2U
                                  : 0U));
                    auto const formed = kind == isoline::runtime::RefKind::Func
                                        && (address < edge.capacity || spectre == SpectreGuard::Disabled);
                    CHECK(evaluation.valueOf(row)
                          == (formed ? Rows + (address * sizeof(isoline::runtime::FunctionDispatch)) : 0));
                }
}

TEST_CASE("Arm64Simd.clampCoversTheElementAddress")
{
    // #71's Review focus 10 (P5b Task 26): every vector access is checked over its whole width, and reaches
    // memory only through the pointer a csel clamped: the check's end is offset + the access's
    // bytes, and the access's address is the clamped pointer, or the clamped pointer less that width for the
    // forms that take a base alone (ld1r, ld1 and st1 of a lane).
    struct Case
    {
        std::string_view body; ///< The access, of local 0's address.
        int64_t bytes;         ///< What it touches.
    };
    for (auto const& [body, bytes]: std::to_array<Case>({
             { "(drop (v128.load offset=32 (local.get 0)))", 16 },
             { "(drop (v128.load8x8_s offset=32 (local.get 0)))", 8 },
             { "(drop (v128.load32_zero offset=32 (local.get 0)))", 4 },
             { "(drop (v128.load16_splat offset=32 (local.get 0)))", 2 },
             { "(drop (v128.load64_lane offset=32 1 (local.get 0) (v128.const i64x2 0 0)))", 8 },
             { "(v128.store8_lane offset=32 3 (local.get 0) (v128.const i64x2 0 0))", 1 },
             { "(v128.store offset=32 (local.get 0) (v128.const i64x2 0 0))", 16 },
         }))
    {
        INFO(body);
        auto const selection = selectionOf(std::format("(module (memory 1) (func (param i32) {}))", body));
        auto const& instructions = selection.instructions;
        auto const names = namesOf(*selection.selected->function);
        INFO(joined(names));
        auto const sequence =
            std::vector<std::string_view> { "OrrW", "AddImmediateX", "SubsX", "TrapIf", "AddX", "CselX" };
        auto const found = std::ranges::search(names, sequence);
        REQUIRE_FALSE(found.empty());
        auto const at = static_cast<std::size_t>(std::ranges::distance(names.begin(), found.begin()));
        CHECK(immediateAt(instructions[at + 1], 2) == 32 + bytes);
        // The clamp: the pointer (base + end) where the trap is not taken, 0 elsewhere.
        auto const& clamp = instructions[at + 5];
        CHECK(registerAt(clamp, 1) == registerAt(instructions[at + 4], 0));
        CHECK(isZero(registerAt(clamp, 2)));
        CHECK(immediateAt(clamp, 3) == std::to_underlying(*arm64::inverse(ConditionCode::Higher)));
        auto const clamped = registerAt(clamp, 0);
        // The access: the first instruction after the csel with a memory operand, through the clamped pointer
        // or a sub of the width from it.
        auto base = clamped;
        auto reached = false;
        for (auto const& instruction: std::span { instructions }.subspan(at + sequence.size()))
        {
            if (instruction.name == "SubImmediateX" && registerAt(instruction, 1) == clamped)
            {
                CHECK(immediateAt(instruction, 2) == bytes);
                base = registerAt(instruction, 0);
                continue;
            }
            auto const memory = std::ranges::find_if(instruction.operands, [](auto const& operand) {
                return std::holds_alternative<MemoryOperand>(operand);
            });
            if (memory == instruction.operands.end())
                continue;
            auto const& address = std::get<MemoryOperand>(*memory);
            CHECK(address.base == base);
            CHECK(address.index.kind == RegisterKind::None);
            CHECK(address.displacement == (base == clamped ? -bytes : 0));
            reached = true;
            break;
        }
        CHECK(reached);
    }
}

TEST_CASE("Arm64Memory.checkAlignmentRowTrapsWhereMisaligned")
{
    // The CheckAlignment row's steps (StepRows.def), evaluated: UnalignedAtomic exactly where index + offset
    // is no multiple of the span, whatever the index register's high half holds; a span of 1 never traps.
    for (auto const span: { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 4 }, uint64_t { 8 } })
        for (auto const offset: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 6 }, uint64_t { 0xFFFF'FFFD } })
            for (auto const index:
                 { uint64_t { 0 }, uint64_t { 3 }, uint64_t { 8 }, uint64_t { 0xFFFF'FFFF'0000'0002 } })
            {
                INFO("span " << span << " offset " << offset << " index " << index);
                auto scratch = Scratch {};
                auto const input = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                auto facts = isoline::compiler::machine::Facts {};
                if (span == 1)
                    facts = facts.with(isoline::compiler::machine::Fact::SpanIsOne);
                if (arm64::alignmentRemainder(offset, span) == 0)
                    facts = facts.with(isoline::compiler::machine::Fact::OffsetAlignedToSpan);
                auto const operands = std::array { std::optional { input } };
                auto const immediates = std::array { uint64_t { 0 }, offset, span };
                std::ignore = arm64::emitSteps(
                    scratch.writer,
                    arm64::stepRow(arm64::StepRowId::CheckAlignment).used(),
                    facts,
                    arm64::StepInputs { .operands = operands,
                                        .immediates = immediates,
                                        .constants = {},
                                        .folded = {},
                                        .foldedOperation = std::nullopt,
                                        .foldedCondition = std::nullopt,
                                        .guarded = {},
                                        .resultType = isoline::compiler::intermediate::Type::I32 });
                auto const evaluation =
                    evaluate(scratch.function, scratch.block, { { std::to_underlying(input), index } });
                CHECK(evaluation.misunderstood == 0);
                auto const misaligned = (index + offset) % span != 0;
                CHECK(evaluation.trap.has_value() == misaligned);
                if (misaligned)
                    CHECK(evaluation.trap == TrapCode::UnalignedAtomic);
            }
}

TEST_CASE("Arm64Steps.checkTableClampIsTheTrapCondition")
{
    // The slot pointer's csel keeps it exactly where the index is below the size: lo, the trap's hs inverted.
    using isoline::compiler::machine::Fact;
    for (auto const facts: { isoline::compiler::machine::Facts { Fact::SpectreGuard },
                             isoline::compiler::machine::Facts { Fact::SpectreGuard, Fact::TrapNamesSubject },
                             isoline::compiler::machine::Facts { Fact::SpectreGuard, Fact::Index64 } })
        checkClampIsTheTrapCondition(arm64::StepRowId::CheckTable, facts);
}

TEST_CASE("Arm64Steps.checkMemoryClampIsTheTrapCondition")
{
    // Each form's csel keeps the pointer exactly where it does not trap: ls of the end against the bound (the
    // trap's hi inverted), and an index-clamped check's hs of the limit against the index (its lo inverted).
    using isoline::compiler::machine::Fact;
    using isoline::compiler::machine::Facts;
    for (auto const facts: { Facts { Fact::SpectreGuard, Fact::Index64 },
                             Facts { Fact::SpectreGuard, Fact::EndIsAWordAdd },
                             Facts { Fact::SpectreGuard, Fact::SpanEncodes },
                             Facts { Fact::SpectreGuard, Fact::SpanEncodes, Fact::IndexWidened },
                             Facts { Fact::SpectreGuard },
                             Facts { Fact::SpectreGuard, Fact::IndexClamp },
                             Facts { Fact::SpectreGuard, Fact::IndexClamp, Fact::IndexWidened } })
        checkClampIsTheTrapCondition(arm64::StepRowId::CheckMemory, facts);
}

TEST_CASE("Arm64Steps.checkArrayIndexClampIsTheTrapCondition")
{
    // The index's csel keeps it exactly where it is below the length: lo, the trap's hs inverted.
    using isoline::compiler::machine::Fact;
    checkClampIsTheTrapCondition(arm64::StepRowId::CheckArrayIndex,
                                 isoline::compiler::machine::Facts { Fact::SpectreGuard });
}

TEST_CASE("Arm64Memory.checkArrayIndexRowHoldsOnEdges")
{
    // The CheckArrayIndex row's steps (StepRows.def), evaluated: the trap the instruction carries exactly
    // where the index's low word is at or past the length, whatever its register's high half holds; the
    // element's address base + (index << shift), and under SpectreGuard::Enabled base itself (the first
    // element) past the length; HeapCorrupted where the element's end passes the heap's bound.
    constexpr auto Base = uint64_t { 0x4000'0000 };
    constexpr auto Relative = uint64_t { 0x100 };
    constexpr auto Ones32 = uint64_t { std::numeric_limits<uint32_t>::max() };
    for (auto const bytes: { uint64_t { 1 }, uint64_t { 4 }, uint64_t { 8 }, uint64_t { 16 } })
        for (auto const length: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 5 }, Ones32 })
            for (auto const index:
                 { uint64_t { 0 }, uint64_t { 4 }, uint64_t { 5 }, Ones32, (Ones32 << 32) | 3U })
                for (auto const spectre: SpectreModes)
                    for (auto const barrier: { SpeculationBarrier::None, SpeculationBarrier::AfterClamp })
                    {
                        INFO("bytes " << bytes << " length " << length << " index " << index);
                        auto scratch = Scratch {};
                        auto const general = [&] {
                            return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
                        };
                        auto const base = general();
                        auto const bound = general();
                        auto const lengthRegister = general();
                        auto const relative = general();
                        auto const indexRegister = general();
                        auto providers = GivenProviders {};
                        providers.give(arm64::Derivation::HeapBase, base);
                        providers.give(arm64::Derivation::HeapBound, bound);
                        providers.give(arm64::Derivation::ArrayLength, lengthRegister);
                        providers.give(arm64::Derivation::ArrayRelative, relative);
                        auto facts = isoline::compiler::machine::Facts {};
                        if (spectre == SpectreGuard::Enabled)
                            facts = facts.with(isoline::compiler::machine::Fact::SpectreGuard);
                        if (barrier == SpeculationBarrier::AfterClamp)
                            facts = facts.with(isoline::compiler::machine::Fact::SpeculationBarrier);
                        auto const operands = std::array { std::optional<VirtualRegister> {},
                                                           std::optional<VirtualRegister> {},
                                                           std::optional { indexRegister } };
                        auto const immediates =
                            std::array { bytes, uint64_t { std::to_underlying(TrapCode::ArrayOutOfBounds) } };
                        auto const address = resultOf(emitRow(scratch,
                                                              arm64::StepRowId::CheckArrayIndex,
                                                              facts,
                                                              operands,
                                                              immediates,
                                                              &providers));
                        // A bound that holds every element of the length but the last byte of one past it.
                        auto const low = index & Ones32;
                        auto const heapBound = Relative + 16 + (bytes * 6) - 1;
                        auto const evaluation = evaluate(scratch.function,
                                                         scratch.block,
                                                         { { std::to_underlying(base), Base },
                                                           { std::to_underlying(bound), heapBound },
                                                           { std::to_underlying(lengthRegister), length },
                                                           { std::to_underlying(relative), Relative },
                                                           { std::to_underlying(indexRegister), index } });
                        CHECK(evaluation.misunderstood == 0);
                        CHECK(
                            evaluation.barriers
                            == (spectre == SpectreGuard::Enabled && barrier == SpeculationBarrier::AfterClamp
                                    ? 1U
                                    : 0U));
                        auto const outOfBounds = low >= length;
                        // The index the address is formed from: 0 past the length under the guard.
                        auto const formed = outOfBounds && spectre == SpectreGuard::Enabled ? 0 : low;
                        auto const end = Relative + (formed * bytes) + 16 + bytes;
                        if (outOfBounds)
                            CHECK(evaluation.trap == TrapCode::ArrayOutOfBounds);
                        else if (end > heapBound)
                            CHECK(evaluation.trap == TrapCode::HeapCorrupted);
                        else
                            CHECK_FALSE(evaluation.trap.has_value());
                        CHECK(evaluation.valueOf(address) == Base + (formed * bytes));
                    }
}

namespace
{

using isoline::compiler::intermediate::Operation;

/// Checks that CheckMemoryIndex's row, under SpectreGuard, selects its index 0 exactly where
/// checkMemoryIndex's meaning traps, else leaves it, on every MemoryIndexGuardEdges row.
void checkMemoryIndexClampsWhereItsMeaningTraps()
{
    using isoline::compiler::intermediate::testing::memoryGuardTraps;
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryIndexGuardEdges)
    {
        INFO("index " << edge.index << " offset " << edge.offset << " bound " << edge.bound);
        auto scratch = Scratch {};
        auto const general = [&] {
            return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        };
        auto const index = general();
        auto const base = general();
        auto const bound = general();
        auto const operands =
            std::array { std::optional { index }, std::optional { base }, std::optional { bound } };
        auto const immediates = std::array { uint64_t { 0 }, edge.offset, uint64_t { 1 } };
        auto const bindings =
            emitRow(scratch,
                    arm64::StepRowId::CheckMemoryIndex,
                    isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard },
                    operands,
                    immediates);
        REQUIRE(bindings.address.has_value());
        auto const evaluation = evaluate(scratch.function,
                                         scratch.block,
                                         { { std::to_underlying(index), edge.index },
                                           { std::to_underlying(base), 0x10'0000 },
                                           { std::to_underlying(bound), edge.bound } });
        CHECK(evaluation.misunderstood == 0);
        // The address reads its index through uxtw: its low 32 bits.
        auto const traps =
            memoryGuardTraps(Operation::CheckMemoryIndex, Type::I32, edge.index, edge.bound, edge.offset, 1);
        CHECK((evaluation.valueOf(bindings.address->index) & 0xFFFF'FFFFU)
              == (traps ? 0 : edge.index & 0xFFFF'FFFFU));
        // The address it gives, base + index + offset, is the meaning's: base + offset where it clamps.
        auto const expected = isoline::compiler::intermediate::testing::guardOutcomeOf(
            Operation::CheckMemoryIndex,
            isoline::compiler::intermediate::testing::memoryGuardVariables(
                Type::I32, edge.index, 0x10'0000, edge.bound, edge.offset, 1, 0));
        CHECK(expected.clamps == traps);
        CHECK(0x10'0000 + (evaluation.valueOf(bindings.address->index) & 0xFFFF'FFFFU)
                  + bindings.address->offset
              == expected.value);
    }
}

/// Checks that CheckMemory's row, under SpectreGuard, leaves its pointer 0 exactly where checkMemory's
/// meaning traps, on every MemoryGuardEdges row.
void checkMemoryClampsWhereItsMeaningTraps()
{
    using isoline::compiler::intermediate::testing::memoryGuardTraps;
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
    {
        INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                      << edge.bound);
        auto scratch = Scratch {};
        auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const bound = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const pointer = checkMemoryRow(scratch,
                                            edge.indexType,
                                            arm64::MemoryCheck { .index = index,
                                                                 .base = base,
                                                                 .bound = bound,
                                                                 .offset = edge.offset,
                                                                 .size = edge.size,
                                                                 .spectre = SpectreGuard::Enabled });
        REQUIRE(pointer.has_value());
        auto const evaluation = evaluate(scratch.function,
                                         scratch.block,
                                         { { std::to_underlying(index), edge.index },
                                           { std::to_underlying(base), 0x10'0000 },
                                           { std::to_underlying(bound), edge.bound } });
        CHECK(evaluation.misunderstood == 0);
        CHECK((evaluation.valueOf(*pointer) == 0)
              == memoryGuardTraps(
                  Operation::CheckMemory, edge.indexType, edge.index, edge.bound, edge.offset, edge.size));
        // Where it clamps, the pointer is the meaning's clamped result: of a memory whose minimum is unknown
        // (0), a pointer clamp's 0.
        auto const expected = isoline::compiler::intermediate::testing::guardOutcomeOf(
            Operation::CheckMemory,
            isoline::compiler::intermediate::testing::memoryGuardVariables(
                edge.indexType, edge.index, 0x10'0000, edge.bound, edge.offset, edge.size, 0));
        if (expected.clamps)
            CHECK(evaluation.valueOf(*pointer) == expected.value);
    }
}

/// Checks that CheckTable's row, under SpectreGuard, leaves its pointer 0 exactly where checkTable's meaning
/// traps, on every TableGuardEdges row, its trap naming its subject and not.
void checkTableClampsWhereItsMeaningTraps()
{
    constexpr auto Data = uint64_t { 0x2000'0000 };
    constexpr auto View = uint64_t { 0x1000'0000 };
    for (auto const& edge: isoline::compiler::intermediate::testing::TableGuardEdges)
        for (auto const code: { TrapCode::UndefinedElement, TrapCode::OutOfBoundsTableAccess })
        {
            INFO("index " << edge.index << " size " << edge.size);
            auto scratch = Scratch {};
            auto const index = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            auto providers = GivenProviders {};
            auto facts = isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard,
                                                             isoline::compiler::machine::Fact::TableIsZero };
            if (edge.indexType == Type::I64)
                facts = facts.with(isoline::compiler::machine::Fact::Index64);
            if (arm64::trapNamesASubject(code))
                facts = facts.with(isoline::compiler::machine::Fact::TrapNamesSubject);
            auto const operands = std::array { std::optional { index } };
            auto const immediates = std::array { uint64_t { 0 }, uint64_t { std::to_underlying(code) } };
            auto const pointer = resultOf(
                emitRow(scratch, arm64::StepRowId::CheckTable, facts, operands, immediates, &providers));
            auto const read = [&](uint64_t address, uint32_t /*bytes*/) -> uint64_t {
                if (address == TableViewAt)
                    return View;
                return address == View ? Data : edge.size;
            };
            auto const evaluation = evaluate(
                scratch.function, scratch.block, { { std::to_underlying(index), edge.index } }, read);
            CHECK(evaluation.misunderstood == 0);
            CHECK((evaluation.valueOf(pointer) == 0)
                  == isoline::compiler::intermediate::testing::tableGuardTraps(
                      edge.indexType, edge.index, edge.size));
        }
}

/// Checks that CheckArrayIndex's row, under SpectreGuard, forms its element's address from the index 0 (the
/// heap base itself) exactly where checkArrayIndex's meaning traps, else from the index's low word.
void checkArrayIndexClampsWhereItsMeaningTraps()
{
    constexpr auto Base = uint64_t { 0x4000'0000 };
    for (auto const length: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 5 }, uint32_t { 0xFFFF'FFFF } })
        for (auto const index: { uint64_t { 0 },
                                 uint64_t { 4 },
                                 uint64_t { 5 },
                                 uint64_t { 0xFFFF'FFFF },
                                 uint64_t { 0xFFFF'FFFF'0000'0003 } })
        {
            INFO("length " << length << " index " << index);
            auto scratch = Scratch {};
            auto const general = [&] {
                return scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
            };
            auto const base = general();
            auto const bound = general();
            auto const lengthRegister = general();
            auto const relative = general();
            auto const indexRegister = general();
            auto providers = GivenProviders {};
            providers.give(arm64::Derivation::HeapBase, base);
            providers.give(arm64::Derivation::HeapBound, bound);
            providers.give(arm64::Derivation::ArrayLength, lengthRegister);
            providers.give(arm64::Derivation::ArrayRelative, relative);
            auto const operands = std::array { std::optional<VirtualRegister> {},
                                               std::optional<VirtualRegister> {},
                                               std::optional { indexRegister } };
            auto const immediates =
                std::array { uint64_t { 8 }, uint64_t { std::to_underlying(TrapCode::ArrayOutOfBounds) } };
            auto const address = resultOf(
                emitRow(scratch,
                        arm64::StepRowId::CheckArrayIndex,
                        isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard },
                        operands,
                        immediates,
                        &providers));
            auto const evaluation = evaluate(scratch.function,
                                             scratch.block,
                                             { { std::to_underlying(base), Base },
                                               { std::to_underlying(bound), ~uint64_t { 0 } },
                                               { std::to_underlying(lengthRegister), length },
                                               { std::to_underlying(relative), 0x100 },
                                               { std::to_underlying(indexRegister), index } });
            CHECK(evaluation.misunderstood == 0);
            auto const traps = isoline::compiler::intermediate::testing::arrayGuardTraps(index, length);
            // Where it clamps, the meaning's clamped result: the heap base.
            auto const meaning = isoline::compiler::intermediate::meaningOf(Operation::CheckArrayIndex);
            REQUIRE(meaning.has_value());
            auto const variables = isoline::compiler::intermediate::testing::memoryGuardVariables(
                Type::I32, Base, 0, 0, 0, 0, 0);
            auto const clamped =
                isoline::compiler::machine::evaluate(meaning->nodes, *meaning->clampedResult, variables).low;
            CHECK(evaluation.valueOf(address) == (traps ? clamped : Base + ((index & 0xFFFF'FFFFU) * 8)));
        }
}

/// A check that a guard's row clamps exactly where its meaning traps.
struct ClampCheck
{
    Operation operation; ///< The guard.
    void (*check)();     ///< The check.
};

/// Every arm64 guard row whose meaning clamps on its trap condition, with its check.
constexpr auto ClampChecks = std::to_array<ClampCheck>({
    { .operation = Operation::CheckMemoryIndex, .check = checkMemoryIndexClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckMemory, .check = checkMemoryClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckTable, .check = checkTableClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckArrayIndex, .check = checkArrayIndexClampsWhereItsMeaningTraps },
});

} // namespace

TEST_CASE("Arm64Steps.guardsClampExactlyWhereTheirMeaningsTrap")
{
    // A guard's meaning says its clamp is its trap's condition (ClampRule::OnTrapCondition): each such
    // guard's row, under SpectreGuard, run on a machine function and evaluated past its trap, clamps exactly
    // where the meaning's trap condition holds, on its edge rows (intermediate/testing/GuardEdges.hpp). A
    // guard that comes to clamp on its trap has a check here.
    for (auto const& meaning: isoline::compiler::intermediate::OperationMeaningTable)
    {
        if (meaning.clamp != isoline::compiler::intermediate::ClampRule::OnTrapCondition)
            continue;
        CAPTURE(isoline::compiler::intermediate::nameOf(meaning.operation));
        auto const check = std::ranges::find(ClampChecks, meaning.operation, &ClampCheck::operation);
        REQUIRE(check != ClampChecks.end());
        check->check();
    }
}

TEST_CASE("Arm64Steps.immediateEdgesFollowTheEncoder")
{
    // The edges of arm64's add/sub immediate (a 12-bit field, shifted by 12 or not), from the encoder's rule:
    // below 4096 as it is, a multiple of 4096 below 2^24 shifted, nothing else. The rows' transforms give
    // that field and shift; an in-bounds address's offset (OffsetEncodes) is one add where it encodes, else a
    // constant and an add; a memory check's end (SpanEncodes, offset + size) gives the end's field.
    struct Encoding
    {
        int64_t field;
        int64_t shift;
    };
    auto const ruleOf = [](uint64_t value) -> std::optional<Encoding> {
        if (value < 4096)
            return Encoding { .field = static_cast<int64_t>(value), .shift = 0 };
        if (value % 4096 == 0 && (value >> 12U) < 4096)
            return Encoding { .field = static_cast<int64_t>(value >> 12U), .shift = 1 };
        return std::nullopt;
    };
    for (auto const value: { uint64_t { 0xFFF },
                             uint64_t { 4095 },
                             uint64_t { 0x1000 },
                             uint64_t { 4096 },
                             uint64_t { 0xFFF000 },
                             uint64_t { 0xFFF001 },
                             uint64_t { 0x1000000 } })
    {
        INFO("value " << value);
        auto const rule = ruleOf(value);
        auto const encoded = arm64::encodeArithmeticImmediate(static_cast<int64_t>(value));
        REQUIRE(encoded.has_value() == rule.has_value());
        if (rule)
        {
            CHECK(encoded->sign == arm64::ImmediateSign::AsIs);
            CHECK(arm64::transformedImmediate(arm64::ImmediateTransform::ArithmeticImmediate12, value, 64)
                  == rule->field);
            CHECK(arm64::transformedImmediate(arm64::ImmediateTransform::ArithmeticImmediateShift, value, 64)
                  == rule->shift);
            CHECK(arm64::pairedImmediate(arm64::ImmediateTransform::StaticEnd12, value - 1, 1)
                  == rule->field);
            CHECK(arm64::pairedImmediate(arm64::ImmediateTransform::StaticEndShift, value - 1, 1)
                  == rule->shift);
        }
        // InBoundsAddress of the offset: its facts as the selector computes them, from the encoder.
        auto scratch = Scratch {};
        auto const base = scratch.writer.create(isoline::compiler::machine::RegisterClass::General);
        auto const operands = std::array { std::optional { base } };
        auto const immediates = std::array { uint64_t { 0 }, value, uint64_t { 1 } };
        auto const facts =
            rule ? isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::OffsetEncodes }
                 : isoline::compiler::machine::Facts {};
        std::ignore = emitRow(scratch, arm64::StepRowId::InBoundsAddress, facts, operands, immediates);
        auto const instructions = scratch.function.instructions(scratch.block);
        REQUIRE(instructions.size() == (rule ? 1U : 2U));
        if (rule)
        {
            auto const added = scratch.function.operands(instructions[0]);
            REQUIRE(added.size() == 4);
            CHECK(added[2]
                  == isoline::compiler::machine::MachineOperand { Immediate { .value = rule->field } });
            CHECK(added[3]
                  == isoline::compiler::machine::MachineOperand { Immediate { .value = rule->shift } });
        }
    }
}
