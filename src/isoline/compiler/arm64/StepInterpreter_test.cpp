// SPDX-License-Identifier: Apache-2.0
// arm64's step interpreter (#535): the rows converted to steps emit what the C++ they replaced emitted,
// operand for operand and register for register, under every combination of their facts. The expected texts
// were printed from the tree before the conversion.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepInterpreter.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
using isoline::compiler::arm64::ConditionCode;
using isoline::compiler::arm64::encodingRow;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::SelectionRowId;
using isoline::compiler::arm64::StepRowId;
using isoline::compiler::arm64::testing::SelectionOptions;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::operationVariableOf;
using isoline::compiler::machine::BitVector;
using isoline::compiler::machine::evaluate;
using isoline::compiler::machine::Fact;
using isoline::compiler::machine::Facts;
using isoline::compiler::machine::Slot;
using isoline::compiler::machine::StepKind;

namespace
{

namespace machine = isoline::compiler::machine;
namespace testing = isoline::compiler::arm64::testing;

/// The spelling of @p role in a printed operand.
[[nodiscard]] std::string_view roleOf(machine::OperandRole role)
{
    switch (role)
    {
        case machine::OperandRole::Use: return "u";
        case machine::OperandRole::Def: return "d";
        case machine::OperandRole::UseDef: return "ud";
        case machine::OperandRole::Early: return "e";
        case machine::OperandRole::Clobber: return "c";
    }
    return "?";
}

/// The spelling of @p name: v<n> or p<n>, of its class, or - for none.
[[nodiscard]] std::string nameOf(machine::RegisterName const& name)
{
    if (name.kind == machine::RegisterKind::None)
        return "-";
    auto const kind = name.kind == machine::RegisterKind::Virtual ? 'v' : 'p';
    auto const registerClass = name.registerClass == machine::RegisterClass::General ? 'g' : 'f';
    return std::format("{}{}{}", kind, registerClass, name.number);
}

/// The spelling of @p operand.
[[nodiscard]] std::string operandText(machine::MachineOperand const& operand)
{
    if (auto const* reg = std::get_if<machine::RegisterOperand>(&operand))
        return std::format("{}:{}", nameOf(reg->name), roleOf(reg->role));
    if (auto const* value = std::get_if<machine::Immediate>(&operand))
        return std::format("#{}", value->value);
    if (auto const* memory = std::get_if<machine::MemoryOperand>(&operand))
        return std::format("[{},{},s{},x{},f{},c{},{}]",
                           nameOf(memory->base),
                           nameOf(memory->index),
                           int { memory->scale },
                           int { std::to_underlying(memory->extension) },
                           int { std::to_underlying(memory->faultMode) },
                           nameOf(memory->countdown),
                           memory->displacement);
    return std::format("?{}", operand.index());
}

/// Every instruction of @p function, one line each: its name and its operands.
[[nodiscard]] std::string textOf(machine::MachineFunction const& function)
{
    auto text = std::string {};
    for (auto const& instruction: testing::instructionsOf(function))
    {
        text += instruction.name;
        for (auto const& operand: instruction.operands)
            text += " " + operandText(operand);
        text += '\n';
    }
    return text;
}

/// A deterministic sequence of 64-bit values (SplitMix64).
constexpr uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EB;
    return mixed ^ (mixed >> 31U);
}

/// The 64-bit value @p bits.
constexpr BitVector word(uint64_t bits)
{
    return BitVector { .low = bits, .width = 64 };
}

/// Whether a condition holds of NZCV, as a meaning: variable 0 the condition, variable 1 NZCV.
constexpr auto ConditionMeaning = [] {
    auto build = machine::MeaningBuilder<48> {};
    return build.finish(
        isoline::compiler::arm64::conditionHolds(build, build.variable(0, 4), build.variable(1, 4)));
}();

/// Whether @p condition holds of @p nzcv.
constexpr bool holdsOf(ConditionCode condition, BitVector nzcv)
{
    auto const variables =
        std::array { BitVector { .low = std::to_underlying(condition), .width = 4 }, nzcv };
    return evaluate(ConditionMeaning.nodes, ConditionMeaning.root, variables).low != 0;
}

/// What a row's steps compute, by their instructions' meanings composed in order (Meanings.def): each
/// register slot's value, NZCV, whether a trap site took its trap, and the guarded address a Bind step made.
struct Composition
{
    std::array<BitVector, machine::SlotCount> slots {}; ///< Each register slot's value.
    BitVector nzcv { .width = 4 };                      ///< The flags.
    bool trapped = false;                               ///< Whether a trap site's condition held.
    std::optional<BitVector> address;                   ///< base + uxtw(index) + offset, of a Bind step.
};

/// The value of @p operand in @p state, for an instruction of @p immediates.
BitVector valueOf(machine::StepOperand const& operand,
                  Composition const& state,
                  std::span<uint64_t const> immediates)
{
    switch (operand.slot)
    {
        case Slot::Immediate:
        case Slot::Condition: return word(static_cast<uint64_t>(operand.value));
        case Slot::InstructionImmediate: return word(immediates[operand.a]);
        case isoline::compiler::arm64::ZeroSlot: return word(0);
        default: return state.slots[std::to_underlying(operand.slot)];
    }
}

/// @p steps composed under @p facts from @p operands and @p immediates.
Composition composed(std::span<machine::Step const> steps,
                     Facts facts,
                     std::span<BitVector const> operands,
                     std::span<uint64_t const> immediates)
{
    auto state = Composition {};
    for (auto const [position, operand]: std::views::zip(std::views::iota(std::size_t { 0 }), operands))
        state.slots[std::to_underlying(Slot::Operand0) + position] = operand;
    for (auto const& step: steps)
    {
        if (!machine::appliesUnder(step, facts))
            continue;
        auto const operandsOfStep = std::span { step.operands }.first(step.count);
        switch (step.kind)
        {
            case StepKind::Instruction: {
                auto const meaning = isoline::compiler::arm64::meaningOf(static_cast<Mnemonic>(step.form));
                REQUIRE(meaning.has_value());
                auto variables = std::array<BitVector, isoline::compiler::arm64::InstructionVariables> {};
                for (auto const [position, operand]:
                     std::views::zip(std::views::iota(std::size_t { 0 }), operandsOfStep))
                    variables[position] = valueOf(operand, state, immediates);
                variables[isoline::compiler::arm64::FlagsVariable] = state.nzcv;
                if (meaning->result && operandsOfStep[0].slot != isoline::compiler::arm64::ZeroSlot)
                    state.slots[std::to_underlying(operandsOfStep[0].slot)] =
                        evaluate(meaning->nodes, *meaning->result, variables);
                if (meaning->flags)
                    state.nzcv = evaluate(meaning->nodes, *meaning->flags, variables);
                break;
            }
            case StepKind::Trap:
                state.trapped =
                    state.trapped || holdsOf(static_cast<ConditionCode>(operandsOfStep[0].value), state.nzcv);
                break;
            case StepKind::Bind: {
                auto const base = valueOf(operandsOfStep[1], state, immediates).low;
                auto const index = valueOf(operandsOfStep[2], state, immediates).low & 0xFFFF'FFFFU;
                state.address = word(base + index + valueOf(operandsOfStep[3], state, immediates).low);
                break;
            }
            default: FAIL("a step no arm64 row has yet");
        }
    }
    return state;
}

/// A capped layout: every index is checked, its offset left to the guard (IndexOnly).
constexpr auto CappedLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                               .guardBytes = uint64_t { 32 } << 20 };

/// Two accesses of one index, the second dominated by the first's check: a checkMemoryIndex, then a
/// clampAddress of its address.
constexpr auto TwoAccesses = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32)
    (i32.add (i32.load offset=4 (local.get 0)) (i32.load8_u offset=8 (local.get 0))))))" };

/// A row converted to steps, pinned by what the C++ it replaced emitted: a module whose function selects the
/// row, and that function's machine instructions printed from the tree before the conversion.
struct OldCode
{
    std::string_view name;                   ///< What it selects.
    SelectionRowId row;                      ///< The row it selects.
    std::string_view wat;                    ///< The module.
    std::string_view printed;                ///< Its function, printed from the old emitter.
    SelectionOptions (*options)() = nullptr; ///< How it is selected, if not by default.
};

/// Checks that each of @p cases selects its row and emits what the old emitter printed, under @p options.
void checkOldCode(std::span<OldCode const> cases, SelectionOptions const& options = {})
{
    for (auto const& oldCode: cases)
    {
        INFO(oldCode.name);
        auto const selected = testing::selectOf(testing::bytesOf(oldCode.wat),
                                                oldCode.options != nullptr ? oldCode.options() : options);
        CHECK(selected->statistics.hitsOf(oldCode.row) >= 1);
        CHECK(textOf(*selected->function) == oldCode.printed);
    }
}

/// The module of i8x16.shuffle of @p lanes of its two parameters, or of its first and @p second.
std::string shuffleModuleOf(isoline::compiler::arm64::ShuffleLanes const& lanes,
                            std::string_view second = "(local.get 1)")
{
    auto text = std::string { "(module (func (param v128 v128) (result v128) (i8x16.shuffle" };
    for (auto const lane: lanes)
        text += std::format(" {}", lane);
    return text + std::format(" (local.get 0) {})))", second);
}

/// The module of i8x16.shuffle of @p outer lanes (each below 16) of a shuffle of @p inner lanes of its two
/// parameters, and of its first parameter: a ShuffleOfShuffle where the two composed are cheaper.
std::string nestedShuffleModuleOf(isoline::compiler::arm64::ShuffleLanes const& outer,
                                  isoline::compiler::arm64::ShuffleLanes const& inner)
{
    auto text = std::string { "(module (func (param v128 v128) (result v128) (i8x16.shuffle" };
    for (auto const lane: outer)
        text += std::format(" {}", lane);
    text += " (i8x16.shuffle";
    for (auto const lane: inner)
        text += std::format(" {}", lane);
    return text + " (local.get 0) (local.get 1)) (local.get 0))))";
}

/// One shuffle case: its module and the row it selects.
struct ShuffleCase
{
    std::string wat;    ///< The module.
    SelectionRowId row; ///< The row it selects (Shuffle, or ShuffleOfShuffle where it composes two).
};

/// The shuffle cases (#537): each generator row of ShufflePatterns.def at both operand orders and a parameter
/// of its own; each insert row; 40 random lanes of both operands (a fixed seed), 8 of the first's, 8 of the
/// second's, 2 of a constant second; 6 shuffles of shuffles, 5 composed and 1 not.
std::vector<ShuffleCase> const& shuffleCases()
{
    static auto const cases = [] {
        namespace arm64 = isoline::compiler::arm64;
        using arm64::ShuffleLanes;
        using arm64::ShufflePatternTable;
        using arm64::ShuffleShape;
        auto result = std::vector<ShuffleCase> {};
        for (auto const& row: ShufflePatternTable)
        {
            auto const index = static_cast<std::size_t>(row.pattern);
            for (auto const first: { uint8_t { 0 }, uint8_t { 1 } })
            {
                auto const parameter =
                    static_cast<uint8_t>(((index * 37U) + 0x1BU + first) % arm64::detail::parametersOf(row));
                if (auto const lanes =
                        arm64::detail::lanesOf(row, first, static_cast<uint8_t>(1U - first), parameter))
                    result.push_back({ shuffleModuleOf(*lanes), SelectionRowId::Shuffle });
            }
            if (row.shape != ShuffleShape::Insert)
                continue;
            // The first operand's lanes but one, a lane of the other operand, both orders.
            auto const size = std::size_t { row.laneBytes };
            auto const count = 16 / size;
            for (auto const first: { std::size_t { 0 }, std::size_t { 1 } })
            {
                auto lanes = ShuffleLanes {};
                for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 16 }))
                    lanes[byte] = static_cast<uint8_t>((first * 16) + byte);
                auto const written = (index + first) % count;
                auto const source = ((index * 3) + 1) % count;
                for (auto const byte: std::views::iota(std::size_t { 0 }, size))
                    lanes[(written * size) + byte] =
                        static_cast<uint8_t>(((1 - first) * 16) + (source * size) + byte);
                result.push_back({ shuffleModuleOf(lanes), SelectionRowId::Shuffle });
            }
        }
        auto state = uint64_t { 0x537 };
        auto const randomLanes = [&](unsigned bound, unsigned base) {
            auto lanes = ShuffleLanes {};
            for (auto& lane: lanes)
                lane = static_cast<uint8_t>(
                    base + (isoline::compiler::intermediate::testing::splitMix(state) % bound));
            return lanes;
        };
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 40U))
            result.push_back({ shuffleModuleOf(randomLanes(32, 0)), SelectionRowId::Shuffle });
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 8U))
            result.push_back({ shuffleModuleOf(randomLanes(16, 0)), SelectionRowId::Shuffle });
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 8U))
            result.push_back({ shuffleModuleOf(randomLanes(16, 16)), SelectionRowId::Shuffle });
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 2U))
            result.push_back({ shuffleModuleOf(randomLanes(32, 0), "(v128.const i32x4 1 2 3 4)"),
                               SelectionRowId::Shuffle });
        // Shuffles of shuffles: a table of one register of a table of two, and a rev64 of one, compose into
        // one table; a zip1 under an ext stays two (Arm64Simd's "a composition costlier …").
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 3U))
        {
            auto const inner = randomLanes(32, 0);
            result.push_back(
                { nestedShuffleModuleOf(randomLanes(16, 0), inner), SelectionRowId::ShuffleOfShuffle });
        }
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 2U))
            result.push_back({ nestedShuffleModuleOf({ 7, 6, 5, 4, 3, 2, 1, 0, 15, 14, 13, 12, 11, 10, 9, 8 },
                                                     randomLanes(32, 0)),
                               SelectionRowId::ShuffleOfShuffle });
        result.push_back({ nestedShuffleModuleOf({ 8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7 },
                                                 { 0, 1, 2, 3, 16, 17, 18, 19, 4, 5, 6, 7, 20, 21, 22, 23 }),
                           SelectionRowId::Shuffle });
        return result;
    }();
    return cases;
}

/// A shuffle case's module and the function the C++ emitter printed of it.
using OldEmission = std::pair<std::string_view, std::string_view>;

/// The code each shuffle case selected before #537 (shuffleCases()), printed by the C++ emitter it replaced.
auto const OldShuffleEmissions = std::to_array<OldEmission>({
#include <isoline/compiler/arm64/testing/OldShuffleEmissions.inc>
});

} // namespace

TEST_CASE("Arm64Steps.i32AddEmitsTheOldAdd")
{
    constexpr auto Add = std::string_view {
        R"((module (func (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))))"
    };
    auto const selected = testing::selectOf(testing::bytesOf(Add));
    CHECK(selected->statistics.hitsOf(SelectionRowId::I32Add) == 1);
    CHECK(textOf(*selected->function) == R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddW vg2:d vg0:u vg1:u
B ?3
B ?3
)");
}

TEST_CASE("Arm64Steps.checkMemoryIndexUnderEveryFact")
{
    auto const spectre = GENERATE(SpectreGuard::Disabled, SpectreGuard::Enabled);
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    auto options = SelectionOptions {};
    options.translation.guardLayout = CappedLayout;
    options.spectre = spectre;
    options.speculationBarrier = barrier;
    options.optimization = testing::Optimization::Passes;
    auto const selected = testing::selectOf(testing::bytesOf(TwoAccesses), options);
    CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryIndex) == 1);
    INFO(std::format(
        "spectre {} barrier {}", int { std::to_underlying(spectre) }, int { std::to_underlying(barrier) }));
    // Printed from the C++ the row replaced (checkMemoryIndex32()), by Spectre guard, then barrier.
    constexpr auto Unclamped = std::string_view { R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
AddExtendedX vg3:d vg1:u vg0:u #2
LdurW vg4:d [vg3,-,s1,x0,f1,c-,4]
AddExtendedX vg5:d vg1:u vg0:u #2
LdurB vg6:d [vg5,-,s1,x0,f1,c-,8]
AddW vg7:d vg4:u vg6:u
B ?3
B ?3
)" };
    constexpr auto Clamped = std::string_view { R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
LdurW vg5:d [vg4,-,s1,x0,f1,c-,4]
AddExtendedX vg6:d vg1:u vg3:u #2
LdurB vg7:d [vg6,-,s1,x0,f1,c-,8]
AddW vg8:d vg5:u vg7:u
B ?3
B ?3
)" };
    constexpr auto ClampedWithBarrier = std::string_view { R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
Csdb
AddExtendedX vg4:d vg1:u vg3:u #2
LdurW vg5:d [vg4,-,s1,x0,f1,c-,4]
AddExtendedX vg6:d vg1:u vg3:u #2
LdurB vg7:d [vg6,-,s1,x0,f1,c-,8]
AddW vg8:d vg5:u vg7:u
B ?3
B ?3
)" };
    auto const clamped = barrier == SpeculationBarrier::AfterClamp ? ClampedWithBarrier : Clamped;
    auto const expected = spectre == SpectreGuard::Disabled ? Unclamped : clamped;
    CHECK(textOf(*selected->function) == expected);
}

TEST_CASE("Arm64Steps.checkMemoryIndexAddressReachesItsClamp")
{
    constexpr auto Two = std::string_view { R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0))))))" };
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    options.translation.guardLayout = CappedLayout;
    options.optimization = testing::Optimization::Passes;
    auto const selected = testing::selectOf(testing::bytesOf(Two), options);
    CHECK(selected->statistics.hitsOf(SelectionRowId::CheckMemoryIndex) == 1);
    CHECK(selected->statistics.hitsOf(SelectionRowId::ClampAddress) == 1);
    // Printed from the C++ the row replaced: the clampAddress reads the clamped index the guard bound.
    CHECK(textOf(*selected->function) == R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
LdrWRegister vg5:d [vg2,vg4,s1,x1,f1,c-,0]
AddExtendedX vg6:d vg2:u vg4:u #2
LdurB vg7:d [vg6,-,s1,x0,f1,c-,8]
Return #0 #0 #0 #0
)");
}

TEST_CASE("Arm64Steps.rowsAreWellFormed")
{
    // Every row is well formed under every combination of its facts (StepRows.hpp asserts it too), and every
    // instruction step takes its encoding row's operands, each register in the role the row gives it.
    // At run time: the table is too large for one constant evaluation, which StepRows.hpp splits in four.
    CHECK(std::ranges::all_of(isoline::compiler::arm64::StepRowTable, [](auto const& row) {
        return machine::isWellFormed(row.used()) == machine::WellFormedness::Ok;
    }));
    auto const roleOfStep = [](machine::Role role) {
        switch (role)
        {
            case machine::Role::Def: return machine::OperandRole::Def;
            case machine::Role::UseDef: return machine::OperandRole::UseDef;
            case machine::Role::Early: return machine::OperandRole::Early;
            default: return machine::OperandRole::Use;
        }
    };
    // A row form's step is checked for each selection row that names its row, in that row's form (#528's E2).
    auto const checkRoles = [&](machine::Step const& step, Mnemonic form) {
        auto const& encoding = encodingRow(form);
        INFO(encoding.name);
        REQUIRE(step.count == encoding.slots.size());
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
        {
            auto const& operand = step.operands[position];
            if (machine::isRegisterSlot(operand.slot) || operand.slot == isoline::compiler::arm64::ZeroSlot)
                CHECK(roleOfStep(operand.role)
                      == isoline::compiler::arm64::registerRoleOf(encoding, position));
        }
    };
    for (auto const& row: isoline::compiler::arm64::StepRowTable)
        for (auto const& step: row.used())
            if (step.kind == StepKind::Instruction && !machine::isRowForm(step.form))
                checkRoles(step, static_cast<Mnemonic>(step.form));
    for (auto const& selection: isoline::compiler::arm64::SelectionTable)
    {
        if (selection.emitter.kind != isoline::compiler::arm64::EmitterKind::Steps)
            continue;
        INFO(selection.name);
        // A row of a form table in each form its table gives: an atomic's every width and operation, a
        // global's every type of a value at its own width.
        auto emitters = std::vector { selection.emitter };
        auto const forms = selection.emitter.forms;
        if (forms == isoline::compiler::arm64::FormTable::GlobalLoad
            || forms == isoline::compiler::arm64::FormTable::GlobalStore)
        {
            emitters.clear();
            for (auto const type: { isoline::compiler::intermediate::Type::I32,
                                    isoline::compiler::intermediate::Type::I64,
                                    isoline::compiler::intermediate::Type::F32,
                                    isoline::compiler::intermediate::Type::F64,
                                    isoline::compiler::intermediate::Type::V128 })
            {
                auto const formsOfType = isoline::compiler::arm64::tableFormsOf(forms, {}, type);
                emitters.push_back(isoline::compiler::arm64::Emission { .form = formsOfType.form,
                                                                        .alternate = formsOfType.alternate });
            }
        }
        else if (forms == isoline::compiler::arm64::FormTable::Load
                 || forms == isoline::compiler::arm64::FormTable::LoadRegisterOffset
                 || forms == isoline::compiler::arm64::FormTable::Store
                 || forms == isoline::compiler::arm64::FormTable::StoreRegisterOffset)
        {
            // A load's or a store's every form of its table, in each column an address takes.
            emitters.clear();
            using isoline::compiler::arm64::AccessForm;
            for (auto const column: { AccessForm::Unscaled, AccessForm::Scaled, AccessForm::RegisterOffset })
            {
                for (auto const& entry: isoline::compiler::arm64::LoadFormTable)
                    if (forms == isoline::compiler::arm64::FormTable::Load
                        || forms == isoline::compiler::arm64::FormTable::LoadRegisterOffset)
                        emitters.push_back(isoline::compiler::arm64::Emission {
                            .form = isoline::compiler::arm64::mnemonicOf(entry, column) });
                for (auto const& entry: isoline::compiler::arm64::StoreFormTable)
                    if (forms == isoline::compiler::arm64::FormTable::Store
                        || forms == isoline::compiler::arm64::FormTable::StoreRegisterOffset)
                        emitters.push_back(isoline::compiler::arm64::Emission {
                            .form = isoline::compiler::arm64::mnemonicOf(entry, column) });
            }
        }
        else if (forms != isoline::compiler::arm64::FormTable::None)
        {
            emitters.clear();
            for (auto const bytes: { 1U, 2U, 4U, 8U })
                for (auto const operation: std::views::iota(
                         uint64_t { std::to_underlying(isoline::binary::AtomicOperation::Add) },
                         uint64_t { std::to_underlying(isoline::binary::AtomicOperation::Exchange) } + 1))
                {
                    auto const immediates = std::to_array<uint64_t>({ 0, bytes, operation });
                    auto const formsOfWidth = isoline::compiler::arm64::tableFormsOf(
                        forms, immediates, isoline::compiler::intermediate::Type::I32);
                    emitters.push_back(isoline::compiler::arm64::Emission {
                        .form = formsOfWidth.form, .alternate = formsOfWidth.alternate });
                }
        }
        for (auto const& emitter: emitters)
            for (auto const& step:
                 isoline::compiler::arm64::stepRow(static_cast<StepRowId>(selection.emitter.parameter))
                     .used())
                if (step.kind == StepKind::Instruction && machine::isRowForm(step.form)
                    && machine::resolveRowForm(step.form, emitter.form, emitter.alternate) != Mnemonic::Brk)
                    checkRoles(step, isoline::compiler::arm64::formOf(step, emitter));
    }
    // A shuffle shape's row in the form of each pattern of the shape (ShuffleShapeTable), tbl of two's next
    // register besides: its operand after the explicit ones, a Use.
    for (auto const& pattern: isoline::compiler::arm64::ShufflePatternTable)
    {
        auto const emitter = isoline::compiler::arm64::Emission { .form = pattern.form };
        for (auto const& step: isoline::compiler::arm64::stepRow(
                                   isoline::compiler::arm64::shuffleShapeRow(pattern.shape).stepRow)
                                   .used())
        {
            if (step.kind != StepKind::Instruction || !machine::isRowForm(step.form))
                continue;
            auto const form = isoline::compiler::arm64::formOf(step, emitter);
            auto const& slots = encodingRow(form).slots;
            auto const implicit = std::ranges::count_if(slots, [](auto const& slot) {
                return slot.view == isoline::compiler::arm64::RegisterView::TableOfTwo;
            });
            auto named = step;
            named.count = static_cast<uint8_t>(step.count - implicit);
            checkRoles(named, form);
            for (auto const& operand: std::span { step.operands }.subspan(named.count, implicit))
                CHECK(operand.role == machine::Role::Use);
        }
    }
    // A row that reads a temporary no step defined is refused.
    using namespace isoline::compiler::arm64::stepRows;
    constexpr auto Broken =
        std::array { instruction(AddW, { def(Result), use(General0), use(Operand1) }).step };
    STATIC_CHECK(machine::isWellFormed(Broken) == machine::WellFormedness::ReadBeforeDefined);
    // A row of a ForEach or a Copy is well formed, but the interpreter does not apply either yet: refused
    // (StepRows.hpp's static_assert holds every row to it).
    constexpr auto Looping = std::array {
        instruction(AddW, { def(Result), use(Operand0), use(Operand1) }).step,
        machine::forEach(0, 2),
        instruction(AddW, { def(General0), use(Operand0), use(Operand1) }).step,
        machine::endForEach(),
    };
    STATIC_CHECK(machine::isWellFormed(Looping) == machine::WellFormedness::Ok);
    STATIC_CHECK_FALSE(isoline::compiler::arm64::appliesEveryStepOf(Looping));
    STATIC_CHECK(isoline::compiler::arm64::appliesEveryStepOf(Broken));
}

TEST_CASE("Arm64Steps.i32AddRowHasItsMeaning")
{
    // The row's add, composed, is i32.add: the low word of its result, whatever the registers' high halves
    // hold.
    auto const operation = isoline::compiler::intermediate::meaningOf(Operation::I32Add);
    REQUIRE(operation.has_value());
    auto state = uint64_t { 535 };
    for ([[maybe_unused]] auto const sample: std::views::iota(0, 256))
    {
        auto const operands = std::array { word(splitMix(state)), word(splitMix(state)) };
        auto const result =
            composed(isoline::compiler::arm64::stepRow(StepRowId::I32Add).used(), Facts {}, operands, {});
        auto variables = std::array<BitVector, 8> {};
        variables[operationVariableOf(0)] = operands[0];
        variables[operationVariableOf(1)] = operands[1];
        auto const expected = evaluate(operation->nodes, *operation->result, variables);
        CHECK(result.slots[std::to_underlying(Slot::Result)].low == expected.low);
    }
}

TEST_CASE("Arm64Steps.checkMemoryIndexRowHasItsMeaning")
{
    // Under every combination of its facts, the row traps exactly where checkMemoryIndex's meaning does, and
    // otherwise leaves its address; the clamp keeps the index exactly where the trap is not taken (its csel's
    // hi against the trap's ls), and selects 0 where it is.
    auto const operation = isoline::compiler::intermediate::meaningOf(Operation::CheckMemoryIndex);
    REQUIRE(operation.has_value());
    REQUIRE(operation->trapsWhen.has_value());
    constexpr auto Bounds = std::to_array<uint64_t>({ 0, 1, 0x1'0000, 0xFFFF'FFFF, 0x1'0000'0000 });
    constexpr auto Offsets = std::to_array<uint64_t>({ 0, 16, 0x7FFF'FFFF });
    constexpr auto Base = uint64_t { 0x7000'0000'0000 };
    auto const& row = isoline::compiler::arm64::stepRow(StepRowId::CheckMemoryIndex);
    for (auto const factBits: std::views::iota(0U, 4U))
    {
        auto facts = Facts {};
        if ((factBits & 1U) != 0)
            facts = facts.with(Fact::SpectreGuard);
        if ((factBits & 2U) != 0)
            facts = facts.with(Fact::SpeculationBarrier);
        INFO(facts.bits()[0]);
        for (auto const bound: Bounds)
            for (auto const index: { uint64_t { 0 },
                                     uint64_t { 1 },
                                     bound - 1,
                                     bound,
                                     bound + 1,
                                     (uint64_t { 1 } << 32) | bound })
                for (auto const offset: Offsets)
                {
                    INFO(std::format("index {:#x} bound {:#x} offset {:#x}", index, bound, offset));
                    auto const operands = std::array { word(index), word(Base), word(bound) };
                    auto const immediates = std::array<uint64_t, 3> { 0, offset, 4 };
                    auto const result = composed(row.used(), facts, operands, immediates);
                    auto variables = std::array<BitVector, 16> {};
                    variables[operationVariableOf(0)] = operands[0];
                    variables[operationVariableOf(1)] = operands[1];
                    variables[operationVariableOf(2)] = operands[2];
                    variables[operationVariableOf(isoline::compiler::intermediate::ImmediateField::Offset)] =
                        word(offset);
                    auto const traps = evaluate(operation->nodes, *operation->trapsWhen, variables).low != 0;
                    CHECK(result.trapped == traps);
                    REQUIRE(result.address.has_value());
                    if (traps)
                    {
                        // A misspeculated access past the trap reads base + offset under the Spectre guard.
                        if (facts.contains(Fact::SpectreGuard))
                            CHECK(result.address->low == Base + offset);
                        continue;
                    }
                    CHECK(result.address->low
                          == evaluate(operation->nodes, *operation->result, variables).low);
                }
    }
}

TEST_CASE("Arm64Steps.i8x16NeSequenceHasItsMeaning")
{
    // NotEqualBytes' cmeq and not, composed by their meanings, are i8x16.ne's meaning, and both agree with
    // the lanes on the 32 vectors OperationMeanings.i8x16NeAgreesWithLanes draws.
    using isoline::runtime::V128;
    auto const operation = isoline::compiler::intermediate::meaningOf(Operation::I8x16Ne);
    REQUIRE(operation.has_value());
    auto const steps = isoline::compiler::arm64::stepRow(StepRowId::NotEqualBytes).used();
    auto state = uint64_t { 528 };
    for (auto const vector: std::views::iota(0U, 32U))
    {
        auto const lhs = V128 { .lanes = { splitMix(state), splitMix(state) } };
        auto const mask = V128 { .lanes = { splitMix(state), splitMix(state) } };
        auto const rhs = vector % 2 == 0
                             ? V128 { .lanes = { splitMix(state), splitMix(state) } }
                             : V128 { .lanes = { lhs.lanes[0] ^ (mask.lanes[0] & 0x00FF'0000'FF00'00FF),
                                                 lhs.lanes[1] ^ (mask.lanes[1] & 0xFF00'00FF'0000'FF00) } };
        auto const operands =
            std::array { BitVector { .low = lhs.lanes[0], .high = lhs.lanes[1], .width = 128 },
                         BitVector { .low = rhs.lanes[0], .high = rhs.lanes[1], .width = 128 } };
        auto const result = composed(steps, Facts {}, operands, {}).slots[std::to_underlying(Slot::Result)];
        auto variables = std::array<BitVector, 8> {};
        variables[operationVariableOf(0)] = operands[0];
        variables[operationVariableOf(1)] = operands[1];
        CHECK(result == evaluate(operation->nodes, *operation->result, variables));
        auto const expected = isoline::numerics::mapLanes<
            uint8_t,
            &isoline::numerics::laneCompare<uint8_t, std::not_equal_to<>, isoline::binary::Extension::Zero>>(
            lhs, rhs);
        CHECK(result == BitVector { .low = expected.lanes[0], .high = expected.lanes[1], .width = 128 });
    }
}

namespace
{

/// The constants, and the rows whose result is their operand's register.
auto const ConstantsAndSameRegisters = std::to_array<OldCode>({
    { "i32.const",
      SelectionRowId::I32Const,
      R"((module (func (param i32) (result i32) (i32.mul (local.get 0) (i32.const -1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg1:d #4294967295 #0
MaddW vg2:d vg0:u vg1:u pg32:u
B ?3
B ?3
)" },
    { "i64.const",
      SelectionRowId::I64Const,
      R"((module (func (param i64) (result i64) (i64.mul (local.get 0) (i64.const -2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg1:d #-2 #1
MaddX vg2:d vg0:u vg1:u pg32:u
B ?3
B ?3
)" },
    { "i32.wrap_i64 narrow",
      SelectionRowId::I32WrapI64Narrow,
      R"((module (func (param i32) (result i32) (i32.wrap_i64 (i64.extend_i32_u (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg1:d pg32:u vg0:u
B ?3
B ?3
)" },
    { "i64.extend_i32_u zero-extended",
      SelectionRowId::I64ExtendZeroExtendedI32U,
      R"((module (func (param i64) (result i64) (i64.extend_i32_u (i32.wrap_i64 (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg1:d pg32:u vg0:u
B ?3
B ?3
)" },
});

/// The integer rows of one instruction of their operands' registers.
auto const SingleInstructions = std::to_array<OldCode>({
    { "i32.sub",
      SelectionRowId::I32Sub,
      R"((module (func (param i32 i32) (result i32) (i32.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.mul",
      SelectionRowId::I32Mul,
      R"((module (func (param i32 i32) (result i32) (i32.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MaddW vg2:d vg0:u vg1:u pg32:u
B ?3
B ?3
)" },
    { "i32.and",
      SelectionRowId::I32And,
      R"((module (func (param i32 i32) (result i32) (i32.and (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.or",
      SelectionRowId::I32Or,
      R"((module (func (param i32 i32) (result i32) (i32.or (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.xor",
      SelectionRowId::I32Xor,
      R"((module (func (param i32 i32) (result i32) (i32.xor (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.shl",
      SelectionRowId::I32Shl,
      R"((module (func (param i32 i32) (result i32) (i32.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LslvW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.shr_s",
      SelectionRowId::I32ShrS,
      R"((module (func (param i32 i32) (result i32) (i32.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AsrvW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.shr_u",
      SelectionRowId::I32ShrU,
      R"((module (func (param i32 i32) (result i32) (i32.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LsrvW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.rotr",
      SelectionRowId::I32Rotr,
      R"((module (func (param i32 i32) (result i32) (i32.rotr (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
RorvW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.add",
      SelectionRowId::I64Add,
      R"((module (func (param i64 i64) (result i64) (i64.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.sub",
      SelectionRowId::I64Sub,
      R"((module (func (param i64 i64) (result i64) (i64.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.mul",
      SelectionRowId::I64Mul,
      R"((module (func (param i64 i64) (result i64) (i64.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MaddX vg2:d vg0:u vg1:u pg32:u
B ?3
B ?3
)" },
    { "i64.and",
      SelectionRowId::I64And,
      R"((module (func (param i64 i64) (result i64) (i64.and (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.or",
      SelectionRowId::I64Or,
      R"((module (func (param i64 i64) (result i64) (i64.or (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.xor",
      SelectionRowId::I64Xor,
      R"((module (func (param i64 i64) (result i64) (i64.xor (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.shl",
      SelectionRowId::I64Shl,
      R"((module (func (param i64 i64) (result i64) (i64.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LslvX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.shr_s",
      SelectionRowId::I64ShrS,
      R"((module (func (param i64 i64) (result i64) (i64.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AsrvX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.shr_u",
      SelectionRowId::I64ShrU,
      R"((module (func (param i64 i64) (result i64) (i64.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LsrvX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.rotr",
      SelectionRowId::I64Rotr,
      R"((module (func (param i64 i64) (result i64) (i64.rotr (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
RorvX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.clz",
      SelectionRowId::I32Clz,
      R"((module (func (param i32) (result i32) (i32.clz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ClzW vg1:d vg0:u
B ?3
B ?3
)" },
    { "i64.clz",
      SelectionRowId::I64Clz,
      R"((module (func (param i64) (result i64) (i64.clz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ClzX vg1:d vg0:u
B ?3
B ?3
)" },
    { "i32.wrap_i64",
      SelectionRowId::I32WrapI64,
      R"((module (func (param i64) (result i32) (i32.wrap_i64 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg1:d pg32:u vg0:u
B ?3
B ?3
)" },
    { "i64.extend_i32_s",
      SelectionRowId::I64ExtendI32S,
      R"((module (func (param i32) (result i64) (i64.extend_i32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmX vg1:d vg0:u #0 #31
B ?3
B ?3
)" },
    { "i64.extend_i32_u",
      SelectionRowId::I64ExtendI32U,
      R"((module (func (param i32) (result i64) (i64.extend_i32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg1:d pg32:u vg0:u
B ?3
B ?3
)" },
    { "i32.extend8_s",
      SelectionRowId::I32Extend8S,
      R"((module (func (param i32) (result i32) (i32.extend8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmW vg1:d vg0:u #0 #7
B ?3
B ?3
)" },
    { "i32.extend16_s",
      SelectionRowId::I32Extend16S,
      R"((module (func (param i32) (result i32) (i32.extend16_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmW vg1:d vg0:u #0 #15
B ?3
B ?3
)" },
    { "i64.extend8_s",
      SelectionRowId::I64Extend8S,
      R"((module (func (param i64) (result i64) (i64.extend8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmX vg1:d vg0:u #0 #7
B ?3
B ?3
)" },
    { "i64.extend16_s",
      SelectionRowId::I64Extend16S,
      R"((module (func (param i64) (result i64) (i64.extend16_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmX vg1:d vg0:u #0 #15
B ?3
B ?3
)" },
    { "i64.extend32_s",
      SelectionRowId::I64Extend32S,
      R"((module (func (param i64) (result i64) (i64.extend32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmX vg1:d vg0:u #0 #31
B ?3
B ?3
)" },
});

/// ctz, popcnt, rotl and the wide arithmetic: two or more instructions through temporaries.
auto const Pairs = std::to_array<OldCode>({
    { "i32.ctz",
      SelectionRowId::I32Ctz,
      R"((module (func (param i32) (result i32) (i32.ctz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
RbitW vg1:d vg0:u
ClzW vg2:d vg1:u
B ?3
B ?3
)" },
    { "i64.ctz",
      SelectionRowId::I64Ctz,
      R"((module (func (param i64) (result i64) (i64.ctz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
RbitX vg1:d vg0:u
ClzX vg2:d vg1:u
B ?3
B ?3
)" },
    { "i32.popcnt",
      SelectionRowId::I32Popcnt,
      R"((module (func (param i32) (result i32) (i32.popcnt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
FmovSW vf1:d vg0:u
CntEightBytes vf2:d vf1:u
AddvEightBytes vf3:d vf2:u
FmovWS vg4:d vf3:u
B ?3
B ?3
)" },
    { "i64.popcnt",
      SelectionRowId::I64Popcnt,
      R"((module (func (param i64) (result i64) (i64.popcnt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
FmovDX vf1:d vg0:u
CntEightBytes vf2:d vf1:u
AddvEightBytes vf3:d vf2:u
FmovWS vg4:d vf3:u
B ?3
B ?3
)" },
    { "i32.rotl",
      SelectionRowId::I32Rotl,
      R"((module (func (param i32 i32) (result i32) (i32.rotl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubW vg2:d pg32:u vg1:u
RorvW vg3:d vg0:u vg2:u
B ?3
B ?3
)" },
    { "i64.rotl",
      SelectionRowId::I64Rotl,
      R"((module (func (param i64 i64) (result i64) (i64.rotl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubX vg2:d pg32:u vg1:u
RorvX vg3:d vg0:u vg2:u
B ?3
B ?3
)" },
    { "i64.add128",
      SelectionRowId::I64Add128,
      R"((module (func (param i64 i64 i64 i64) (result i64 i64) (i64.add128 (local.get 0) (local.get 1) (local.get 2) (local.get 3)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
AddsX vg4:d vg0:u vg2:u
AdcX vg5:d vg1:u vg3:u
B ?3
B ?3
)" },
    { "i64.add128 zero high",
      SelectionRowId::I64Add128ZeroHigh,
      R"((module (func (param i64 i64 i64) (result i64 i64) (i64.add128 (local.get 0) (local.get 1) (local.get 2) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
AddsX vg3:d vg0:u vg2:u
AdcX vg4:d vg1:u pg32:u
B ?3
B ?3
)" },
    { "i64.sub128",
      SelectionRowId::I64Sub128,
      R"((module (func (param i64 i64 i64 i64) (result i64 i64) (i64.sub128 (local.get 0) (local.get 1) (local.get 2) (local.get 3)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
SubsX vg4:d vg0:u vg2:u
SbcX vg5:d vg1:u vg3:u
B ?3
B ?3
)" },
    { "i64.sub128 zero high",
      SelectionRowId::I64Sub128ZeroHigh,
      R"((module (func (param i64 i64 i64) (result i64 i64) (i64.sub128 (local.get 0) (local.get 1) (local.get 2) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsX vg3:d vg0:u vg2:u
SbcX vg4:d vg1:u pg32:u
B ?3
B ?3
)" },
    { "i64.mul_wide_s",
      SelectionRowId::I64MulWideS,
      R"((module (func (param i64 i64) (result i64 i64) (i64.mul_wide_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MaddX vg2:d vg0:u vg1:u pg32:u
SmulhX vg3:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.mul_wide_u",
      SelectionRowId::I64MulWideU,
      R"((module (func (param i64 i64) (result i64 i64) (i64.mul_wide_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MaddX vg2:d vg0:u vg1:u pg32:u
UmulhX vg3:d vg0:u vg1:u
B ?3
B ?3
)" },
});

/// The divisions and remainders by a register, with their trap sites.
auto const Divisions = std::to_array<OldCode>({
    { "i32.div_s",
      SelectionRowId::I32DivS,
      R"((module (func (param i32 i32) (result i32) (i32.div_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
MoveConstant vg2:d #2147483648 #0
SubsW pg32:d vg0:u vg2:u
CsincW vg3:d pg32:u pg32:u #1
AddsImmediateW pg32:d vg1:u #1 #0
CsincW vg4:d pg32:u pg32:u #1
AndW vg5:d vg3:u vg4:u
SubsImmediateW pg32:d vg5:u #0 #0
TrapIf #1 #2
TrapIfZero vg1:u #1 #0
AddsImmediateW pg32:d vg1:u #1 #0
CselW vg6:d vg0:u pg32:u #0
SubsImmediateW pg32:d vg6:u #1 #0
TrapIf #6 #2
SdivW vg7:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.div_u",
      SelectionRowId::I32DivU,
      R"((module (func (param i32 i32) (result i32) (i32.div_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #0
UdivW vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i32.rem_s",
      SelectionRowId::I32RemS,
      R"((module (func (param i32 i32) (result i32) (i32.rem_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #0
SdivW vg2:d vg0:u vg1:u
MsubW vg3:d vg2:u vg1:u vg0:u
B ?3
B ?3
)" },
    { "i32.rem_u",
      SelectionRowId::I32RemU,
      R"((module (func (param i32 i32) (result i32) (i32.rem_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #0
UdivW vg2:d vg0:u vg1:u
MsubW vg3:d vg2:u vg1:u vg0:u
B ?3
B ?3
)" },
    { "i64.div_s",
      SelectionRowId::I64DivS,
      R"((module (func (param i64 i64) (result i64) (i64.div_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateX pg32:d vg1:u #0 #0
TrapIf #0 #1
MoveConstant vg2:d #-9223372036854775808 #1
SubsX pg32:d vg0:u vg2:u
CsincW vg3:d pg32:u pg32:u #1
AddsImmediateX pg32:d vg1:u #1 #0
CsincW vg4:d pg32:u pg32:u #1
AndW vg5:d vg3:u vg4:u
SubsImmediateW pg32:d vg5:u #0 #0
TrapIf #1 #2
TrapIfZero vg1:u #1 #1
AddsImmediateX pg32:d vg1:u #1 #0
CselX vg6:d vg0:u pg32:u #0
SubsImmediateX pg32:d vg6:u #1 #0
TrapIf #6 #2
SdivX vg7:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.div_u",
      SelectionRowId::I64DivU,
      R"((module (func (param i64 i64) (result i64) (i64.div_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateX pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #1
UdivX vg2:d vg0:u vg1:u
B ?3
B ?3
)" },
    { "i64.rem_s",
      SelectionRowId::I64RemS,
      R"((module (func (param i64 i64) (result i64) (i64.rem_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateX pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #1
SdivX vg2:d vg0:u vg1:u
MsubX vg3:d vg2:u vg1:u vg0:u
B ?3
B ?3
)" },
    { "i64.rem_u",
      SelectionRowId::I64RemU,
      R"((module (func (param i64 i64) (result i64) (i64.rem_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsImmediateX pg32:d vg1:u #0 #0
TrapIf #0 #1
TrapIfZero vg1:u #1 #1
UdivX vg2:d vg0:u vg1:u
MsubX vg3:d vg2:u vg1:u vg0:u
B ?3
B ?3
)" },
});

/// The logical, shift and rotate rows of a folded constant, at amounts the width masks.
auto const Immediates = std::to_array<OldCode>({
    { "i32.and of an immediate",
      SelectionRowId::I32AndImmediate,
      R"((module (func (param i32) (result i32) (i32.and (local.get 0) (i32.const 0xFF)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndImmediateW vg1:d vg0:u #255
B ?3
B ?3
)" },
    { "i32.or of an immediate",
      SelectionRowId::I32OrImmediate,
      R"((module (func (param i32) (result i32) (i32.or (local.get 0) (i32.const 0xFF)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrImmediateW vg1:d vg0:u #255
B ?3
B ?3
)" },
    { "i32.xor of an immediate",
      SelectionRowId::I32XorImmediate,
      R"((module (func (param i32) (result i32) (i32.xor (local.get 0) (i32.const 0xFF)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
EorImmediateW vg1:d vg0:u #255
B ?3
B ?3
)" },
    { "i64.and of an immediate",
      SelectionRowId::I64AndImmediate,
      R"((module (func (param i64) (result i64) (i64.and (local.get 0) (i64.const 0xFF00)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndImmediateX vg1:d vg0:u #65280
B ?3
B ?3
)" },
    { "i64.or of an immediate",
      SelectionRowId::I64OrImmediate,
      R"((module (func (param i64) (result i64) (i64.or (local.get 0) (i64.const 0xFF00)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrImmediateX vg1:d vg0:u #65280
B ?3
B ?3
)" },
    { "i64.xor of an immediate",
      SelectionRowId::I64XorImmediate,
      R"((module (func (param i64) (result i64) (i64.xor (local.get 0) (i64.const 0xFF00)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
EorImmediateX vg1:d vg0:u #65280
B ?3
B ?3
)" },
    { "i32.shl of an immediate",
      SelectionRowId::I32ShlImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.shl (local.get 0) (i32.const 35)) (i32.shl (local.get 0) (i32.const 32))) (i32.shl (local.get 0) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UbfmW vg1:d vg0:u #29 #28
UbfmW vg2:d vg0:u #0 #31
MaddW vg3:d vg1:u vg2:u pg32:u
UbfmW vg4:d vg0:u #1 #0
MaddW vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i32.shr_s of an immediate",
      SelectionRowId::I32ShrSImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.shr_s (local.get 0) (i32.const 35)) (i32.shr_s (local.get 0) (i32.const 32))) (i32.shr_s (local.get 0) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmW vg1:d vg0:u #3 #31
SbfmW vg2:d vg0:u #0 #31
MaddW vg3:d vg1:u vg2:u pg32:u
SbfmW vg4:d vg0:u #31 #31
MaddW vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i32.shr_u of an immediate",
      SelectionRowId::I32ShrUImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.shr_u (local.get 0) (i32.const 35)) (i32.shr_u (local.get 0) (i32.const 32))) (i32.shr_u (local.get 0) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UbfmW vg1:d vg0:u #3 #31
UbfmW vg2:d vg0:u #0 #31
MaddW vg3:d vg1:u vg2:u pg32:u
UbfmW vg4:d vg0:u #31 #31
MaddW vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i32.rotl of an immediate",
      SelectionRowId::I32RotlImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.rotl (local.get 0) (i32.const 35)) (i32.rotl (local.get 0) (i32.const 32))) (i32.rotl (local.get 0) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ExtrW vg1:d vg0:u vg0:u #29
ExtrW vg2:d vg0:u vg0:u #0
MaddW vg3:d vg1:u vg2:u pg32:u
ExtrW vg4:d vg0:u vg0:u #1
MaddW vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i32.rotr of an immediate",
      SelectionRowId::I32RotrImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.rotr (local.get 0) (i32.const 35)) (i32.rotr (local.get 0) (i32.const 32))) (i32.rotr (local.get 0) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ExtrW vg1:d vg0:u vg0:u #3
ExtrW vg2:d vg0:u vg0:u #0
MaddW vg3:d vg1:u vg2:u pg32:u
ExtrW vg4:d vg0:u vg0:u #31
MaddW vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i64.shl of an immediate",
      SelectionRowId::I64ShlImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.shl (local.get 0) (i64.const 67)) (i64.shl (local.get 0) (i64.const 64))) (i64.shl (local.get 0) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UbfmX vg1:d vg0:u #61 #60
UbfmX vg2:d vg0:u #0 #63
MaddX vg3:d vg1:u vg2:u pg32:u
UbfmX vg4:d vg0:u #1 #0
MaddX vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i64.shr_s of an immediate",
      SelectionRowId::I64ShrSImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.shr_s (local.get 0) (i64.const 67)) (i64.shr_s (local.get 0) (i64.const 64))) (i64.shr_s (local.get 0) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SbfmX vg1:d vg0:u #3 #63
SbfmX vg2:d vg0:u #0 #63
MaddX vg3:d vg1:u vg2:u pg32:u
SbfmX vg4:d vg0:u #63 #63
MaddX vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i64.shr_u of an immediate",
      SelectionRowId::I64ShrUImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.shr_u (local.get 0) (i64.const 67)) (i64.shr_u (local.get 0) (i64.const 64))) (i64.shr_u (local.get 0) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UbfmX vg1:d vg0:u #3 #63
UbfmX vg2:d vg0:u #0 #63
MaddX vg3:d vg1:u vg2:u pg32:u
UbfmX vg4:d vg0:u #63 #63
MaddX vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i64.rotl of an immediate",
      SelectionRowId::I64RotlImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.rotl (local.get 0) (i64.const 67)) (i64.rotl (local.get 0) (i64.const 64))) (i64.rotl (local.get 0) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ExtrX vg1:d vg0:u vg0:u #61
ExtrX vg2:d vg0:u vg0:u #0
MaddX vg3:d vg1:u vg2:u pg32:u
ExtrX vg4:d vg0:u vg0:u #1
MaddX vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
    { "i64.rotr of an immediate",
      SelectionRowId::I64RotrImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.rotr (local.get 0) (i64.const 67)) (i64.rotr (local.get 0) (i64.const 64))) (i64.rotr (local.get 0) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ExtrX vg1:d vg0:u vg0:u #3
ExtrX vg2:d vg0:u vg0:u #0
MaddX vg3:d vg1:u vg2:u pg32:u
ExtrX vg4:d vg0:u vg0:u #63
MaddX vg5:d vg3:u vg4:u pg32:u
B ?3
B ?3
)" },
});

/// add and sub of a folded constant, taken as it is and negated, unshifted and shifted.
auto const ArithmeticImmediates = std::to_array<OldCode>({
    { "i32.add of an immediate",
      SelectionRowId::I32AddImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.add (local.get 0) (i32.const 5)) (i32.add (local.get 0) (i32.const -5))) (i32.mul (i32.add (local.get 0) (i32.const 20480)) (i32.add (local.get 0) (i32.const -20480)))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateW vg1:d vg0:u #5 #0
SubImmediateW vg2:d vg0:u #5 #0
MaddW vg3:d vg1:u vg2:u pg32:u
AddImmediateW vg4:d vg0:u #5 #1
SubImmediateW vg5:d vg0:u #5 #1
MaddW vg6:d vg4:u vg5:u pg32:u
MaddW vg7:d vg3:u vg6:u pg32:u
B ?3
B ?3
)" },
    { "i32.sub of an immediate",
      SelectionRowId::I32SubImmediate,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.sub (local.get 0) (i32.const 5)) (i32.sub (local.get 0) (i32.const -5))) (i32.mul (i32.sub (local.get 0) (i32.const 20480)) (i32.sub (local.get 0) (i32.const -20480)))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubImmediateW vg1:d vg0:u #5 #0
AddImmediateW vg2:d vg0:u #5 #0
MaddW vg3:d vg1:u vg2:u pg32:u
SubImmediateW vg4:d vg0:u #5 #1
AddImmediateW vg5:d vg0:u #5 #1
MaddW vg6:d vg4:u vg5:u pg32:u
MaddW vg7:d vg3:u vg6:u pg32:u
B ?3
B ?3
)" },
    { "i64.add of an immediate",
      SelectionRowId::I64AddImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.add (local.get 0) (i64.const 5)) (i64.add (local.get 0) (i64.const -5))) (i64.mul (i64.add (local.get 0) (i64.const 20480)) (i64.add (local.get 0) (i64.const -20480)))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateX vg1:d vg0:u #5 #0
SubImmediateX vg2:d vg0:u #5 #0
MaddX vg3:d vg1:u vg2:u pg32:u
AddImmediateX vg4:d vg0:u #5 #1
SubImmediateX vg5:d vg0:u #5 #1
MaddX vg6:d vg4:u vg5:u pg32:u
MaddX vg7:d vg3:u vg6:u pg32:u
B ?3
B ?3
)" },
    { "i64.sub of an immediate",
      SelectionRowId::I64SubImmediate,
      R"((module (func (param i64) (result i64) (i64.mul (i64.mul (i64.sub (local.get 0) (i64.const 5)) (i64.sub (local.get 0) (i64.const -5))) (i64.mul (i64.sub (local.get 0) (i64.const 20480)) (i64.sub (local.get 0) (i64.const -20480)))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubImmediateX vg1:d vg0:u #5 #0
AddImmediateX vg2:d vg0:u #5 #0
MaddX vg3:d vg1:u vg2:u pg32:u
SubImmediateX vg4:d vg0:u #5 #1
AddImmediateX vg5:d vg0:u #5 #1
MaddX vg6:d vg4:u vg5:u pg32:u
MaddX vg7:d vg3:u vg6:u pg32:u
B ?3
B ?3
)" },
});

/// A guard-page layout's selection: @p layout, the passes run (so that a dominated check becomes a
/// clampAddress), under @p spectre.
template <uint64_t ReservationBytes, SpectreGuard Spectre>
SelectionOptions guardPageOptions()
{
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    options.translation.guardLayout = isoline::runtime::MemoryLayout { .reservationBytes = ReservationBytes,
                                                                       .guardBytes = uint64_t { 32 } << 20 };
    options.spectre = Spectre;
    options.optimization = testing::Optimization::Passes;
    return options;
}

/// The guard-page guards that emit nothing, clamped and not.
auto const GuardPageAddresses = std::to_array<OldCode>({
    { "clampAddress, clamped",
      SelectionRowId::ClampAddress,
      R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0))))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
LdrWRegister vg5:d [vg2,vg4,s1,x1,f1,c-,0]
AddExtendedX vg6:d vg2:u vg4:u #2
LdurB vg7:d [vg6,-,s1,x0,f1,c-,8]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 1 } << 20, SpectreGuard::Enabled> },
    { "unguardedAddress, clamped",
      SelectionRowId::UnguardedAddress,
      R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0))))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
LdrWRegister vg3:d [vg2,vg0,s1,x1,f1,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
LdurB vg5:d [vg4,-,s1,x0,f1,c-,8]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Enabled> },
    { "a dominated check, unclamped: no clampAddress",
      SelectionRowId::CheckMemoryIndex,
      R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0))))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
LdrWRegister vg4:d [vg2,vg0,s1,x1,f1,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
LdurB vg6:d [vg5,-,s1,x0,f1,c-,8]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 1 } << 20, SpectreGuard::Disabled> },
    { "unguardedAddress, unclamped",
      SelectionRowId::UnguardedAddress,
      R"((module (memory 1)
  (func (param i32) (drop (i32.load (local.get 0))) (drop (i32.load8_u offset=8 (local.get 0))))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
LdrWRegister vg3:d [vg2,vg0,s1,x1,f1,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
LdurB vg5:d [vg4,-,s1,x0,f1,c-,8]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
});

/// div_u and rem_u by constants of each plan: 1, a power of two, an add-back, a multiply, 2^31.
auto const DivisionsByConstants = std::to_array<OldCode>({
    { "i32.div_u by constants",
      SelectionRowId::I32DivUConstant,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.mul (i32.div_u (local.get 0) (i32.const 1)) (i32.div_u (local.get 0) (i32.const 8))) (i32.mul (i32.div_u (local.get 0) (i32.const 7)) (i32.div_u (local.get 0) (i32.const 10)))) (i32.div_u (local.get 0) (i32.const 2147483648))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg1:d #1 #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
UbfmW vg2:d vg0:u #0 #31
MoveConstant vg3:d #8 #0
SubsImmediateW pg32:d vg3:u #0 #0
TrapIf #0 #1
UbfmW vg4:d vg0:u #3 #31
MaddW vg5:d vg2:u vg4:u pg32:u
MoveConstant vg6:d #7 #0
SubsImmediateW pg32:d vg6:u #0 #0
TrapIf #0 #1
MoveConstant vg7:d #613566757 #0
UmaddlX vg8:d vg0:u vg7:u pg32:u
UbfmX vg9:d vg8:u #32 #63
AddExtendedX vg10:d vg9:u vg0:u #2
UbfmX vg11:d vg10:u #3 #63
MoveConstant vg12:d #10 #0
SubsImmediateW pg32:d vg12:u #0 #0
TrapIf #0 #1
MoveConstant vg13:d #3435973837 #0
UmaddlX vg14:d vg0:u vg13:u pg32:u
UbfmX vg15:d vg14:u #35 #63
MaddW vg16:d vg11:u vg15:u pg32:u
MaddW vg17:d vg5:u vg16:u pg32:u
MoveConstant vg18:d #2147483648 #0
SubsImmediateW pg32:d vg18:u #0 #0
TrapIf #0 #1
UbfmW vg19:d vg0:u #31 #31
MaddW vg20:d vg17:u vg19:u pg32:u
B ?3
B ?3
)" },
    { "i32.rem_u by constants",
      SelectionRowId::I32RemUConstant,
      R"((module (func (param i32) (result i32) (i32.mul (i32.mul (i32.mul (i32.rem_u (local.get 0) (i32.const 1)) (i32.rem_u (local.get 0) (i32.const 8))) (i32.mul (i32.rem_u (local.get 0) (i32.const 7)) (i32.rem_u (local.get 0) (i32.const 10)))) (i32.rem_u (local.get 0) (i32.const 2147483648))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg1:d #1 #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #0 #1
MoveConstant vg2:d #0 #0
MoveConstant vg3:d #8 #0
SubsImmediateW pg32:d vg3:u #0 #0
TrapIf #0 #1
AndImmediateW vg4:d vg0:u #7
MaddW vg5:d vg2:u vg4:u pg32:u
MoveConstant vg6:d #7 #0
SubsImmediateW pg32:d vg6:u #0 #0
TrapIf #0 #1
MoveConstant vg7:d #613566757 #0
UmaddlX vg8:d vg0:u vg7:u pg32:u
UbfmX vg9:d vg8:u #32 #63
AddExtendedX vg10:d vg9:u vg0:u #2
UbfmX vg11:d vg10:u #3 #63
MoveConstant vg12:d #7 #0
MsubW vg13:d vg11:u vg12:u vg0:u
MoveConstant vg14:d #10 #0
SubsImmediateW pg32:d vg14:u #0 #0
TrapIf #0 #1
MoveConstant vg15:d #3435973837 #0
UmaddlX vg16:d vg0:u vg15:u pg32:u
UbfmX vg17:d vg16:u #35 #63
MoveConstant vg18:d #10 #0
MsubW vg19:d vg17:u vg18:u vg0:u
MaddW vg20:d vg13:u vg19:u pg32:u
MaddW vg21:d vg5:u vg20:u pg32:u
MoveConstant vg22:d #2147483648 #0
SubsImmediateW pg32:d vg22:u #0 #0
TrapIf #0 #1
AndImmediateW vg23:d vg0:u #2147483647
MaddW vg24:d vg21:u vg23:u pg32:u
B ?3
B ?3
)" },
});

/// The integer comparisons: each row on its own (cset), and folded into a branch and a select, whose flags
/// they set; an immediate taken as it is and negated (cmn), unshifted and shifted.
auto const Comparisons = std::to_array<OldCode>({
    { "i32.eqz",
      SelectionRowId::I32Eqz,
      R"((module (func (param i32) (result i32) (i32.eqz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #0 #0
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i32.eq",
      SelectionRowId::I32Eq,
      R"((module (func (param i32 i32) (result i32) (i32.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i32.eq 5",
      SelectionRowId::I32EqImmediate,
      R"((module (func (param i32) (result i32) (i32.eq (local.get 0) (i32.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i32.ne",
      SelectionRowId::I32Ne,
      R"((module (func (param i32 i32) (result i32) (i32.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i32.ne -5",
      SelectionRowId::I32NeImmediate,
      R"((module (func (param i32) (result i32) (i32.ne (local.get 0) (i32.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i32.lt_s",
      SelectionRowId::I32LtS,
      R"((module (func (param i32 i32) (result i32) (i32.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #10
B ?3
B ?3
)" },
    { "i32.lt_s 5",
      SelectionRowId::I32LtSImmediate,
      R"((module (func (param i32) (result i32) (i32.lt_s (local.get 0) (i32.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #10
B ?3
B ?3
)" },
    { "i32.lt_u",
      SelectionRowId::I32LtU,
      R"((module (func (param i32 i32) (result i32) (i32.lt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #2
B ?3
B ?3
)" },
    { "i32.lt_u -5",
      SelectionRowId::I32LtUImmediate,
      R"((module (func (param i32) (result i32) (i32.lt_u (local.get 0) (i32.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #2
B ?3
B ?3
)" },
    { "i32.gt_s",
      SelectionRowId::I32GtS,
      R"((module (func (param i32 i32) (result i32) (i32.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "i32.gt_s 5",
      SelectionRowId::I32GtSImmediate,
      R"((module (func (param i32) (result i32) (i32.gt_s (local.get 0) (i32.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "i32.gt_u",
      SelectionRowId::I32GtU,
      R"((module (func (param i32 i32) (result i32) (i32.gt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #9
B ?3
B ?3
)" },
    { "i32.gt_u -5",
      SelectionRowId::I32GtUImmediate,
      R"((module (func (param i32) (result i32) (i32.gt_u (local.get 0) (i32.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #9
B ?3
B ?3
)" },
    { "i32.le_s",
      SelectionRowId::I32LeS,
      R"((module (func (param i32 i32) (result i32) (i32.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #12
B ?3
B ?3
)" },
    { "i32.le_s 5",
      SelectionRowId::I32LeSImmediate,
      R"((module (func (param i32) (result i32) (i32.le_s (local.get 0) (i32.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #12
B ?3
B ?3
)" },
    { "i32.le_u",
      SelectionRowId::I32LeU,
      R"((module (func (param i32 i32) (result i32) (i32.le_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "i32.le_u -5",
      SelectionRowId::I32LeUImmediate,
      R"((module (func (param i32) (result i32) (i32.le_u (local.get 0) (i32.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "i32.ge_s",
      SelectionRowId::I32GeS,
      R"((module (func (param i32 i32) (result i32) (i32.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "i32.ge_s 5",
      SelectionRowId::I32GeSImmediate,
      R"((module (func (param i32) (result i32) (i32.ge_s (local.get 0) (i32.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "i32.ge_u",
      SelectionRowId::I32GeU,
      R"((module (func (param i32 i32) (result i32) (i32.ge_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #3
B ?3
B ?3
)" },
    { "i32.ge_u -5",
      SelectionRowId::I32GeUImmediate,
      R"((module (func (param i32) (result i32) (i32.ge_u (local.get 0) (i32.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateW pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #3
B ?3
B ?3
)" },
    { "i64.eqz",
      SelectionRowId::I64Eqz,
      R"((module (func (param i64) (result i32) (i64.eqz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #0 #0
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i64.eq",
      SelectionRowId::I64Eq,
      R"((module (func (param i64 i64) (result i32) (i64.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i64.eq -5",
      SelectionRowId::I64EqImmediate,
      R"((module (func (param i64) (result i32) (i64.eq (local.get 0) (i64.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i64.ne",
      SelectionRowId::I64Ne,
      R"((module (func (param i64 i64) (result i32) (i64.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i64.ne 5",
      SelectionRowId::I64NeImmediate,
      R"((module (func (param i64) (result i32) (i64.ne (local.get 0) (i64.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i64.lt_s",
      SelectionRowId::I64LtS,
      R"((module (func (param i64 i64) (result i32) (i64.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #10
B ?3
B ?3
)" },
    { "i64.lt_s -5",
      SelectionRowId::I64LtSImmediate,
      R"((module (func (param i64) (result i32) (i64.lt_s (local.get 0) (i64.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #10
B ?3
B ?3
)" },
    { "i64.lt_u",
      SelectionRowId::I64LtU,
      R"((module (func (param i64 i64) (result i32) (i64.lt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #2
B ?3
B ?3
)" },
    { "i64.lt_u 5",
      SelectionRowId::I64LtUImmediate,
      R"((module (func (param i64) (result i32) (i64.lt_u (local.get 0) (i64.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #2
B ?3
B ?3
)" },
    { "i64.gt_s",
      SelectionRowId::I64GtS,
      R"((module (func (param i64 i64) (result i32) (i64.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "i64.gt_s -5",
      SelectionRowId::I64GtSImmediate,
      R"((module (func (param i64) (result i32) (i64.gt_s (local.get 0) (i64.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "i64.gt_u",
      SelectionRowId::I64GtU,
      R"((module (func (param i64 i64) (result i32) (i64.gt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #9
B ?3
B ?3
)" },
    { "i64.gt_u 5",
      SelectionRowId::I64GtUImmediate,
      R"((module (func (param i64) (result i32) (i64.gt_u (local.get 0) (i64.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #9
B ?3
B ?3
)" },
    { "i64.le_s",
      SelectionRowId::I64LeS,
      R"((module (func (param i64 i64) (result i32) (i64.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #12
B ?3
B ?3
)" },
    { "i64.le_s -5",
      SelectionRowId::I64LeSImmediate,
      R"((module (func (param i64) (result i32) (i64.le_s (local.get 0) (i64.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #12
B ?3
B ?3
)" },
    { "i64.le_u",
      SelectionRowId::I64LeU,
      R"((module (func (param i64 i64) (result i32) (i64.le_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "i64.le_u 5",
      SelectionRowId::I64LeUImmediate,
      R"((module (func (param i64) (result i32) (i64.le_u (local.get 0) (i64.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "i64.ge_s",
      SelectionRowId::I64GeS,
      R"((module (func (param i64 i64) (result i32) (i64.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "i64.ge_s -5",
      SelectionRowId::I64GeSImmediate,
      R"((module (func (param i64) (result i32) (i64.ge_s (local.get 0) (i64.const -5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "i64.ge_u",
      SelectionRowId::I64GeU,
      R"((module (func (param i64 i64) (result i32) (i64.ge_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsX pg32:d vg0:u vg1:u
CsincW vg2:d pg32:u pg32:u #3
B ?3
B ?3
)" },
    { "i64.ge_u 5",
      SelectionRowId::I64GeUImmediate,
      R"((module (func (param i64) (result i32) (i64.ge_u (local.get 0) (i64.const 5)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateX pg32:d vg0:u #5 #0
CsincW vg1:d pg32:u pg32:u #3
B ?3
B ?3
)" },
    { "i32.eq 0x5000, shifted",
      SelectionRowId::I32EqImmediate,
      R"((module (func (param i32) (result i32) (i32.eq (local.get 0) (i32.const 0x5000)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #5 #1
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i64.ne -0x5000, shifted and negated",
      SelectionRowId::I64NeImmediate,
      R"((module (func (param i64) (result i32) (i64.ne (local.get 0) (i64.const -0x5000)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #5 #1
CsincW vg1:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i32.lt_s into a branch",
      SelectionRowId::BranchCompare,
      R"((module (func (param i32 i32) (result i32) (if (result i32) (i32.lt_s (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsW pg32:d vg0:u vg1:u
BCond #11 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "i64.gt_u -7 into a branch",
      SelectionRowId::BranchCompare,
      R"((module (func (param i64) (result i32) (if (result i32) (i64.gt_u (local.get 0) (i64.const -7)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddsImmediateX pg32:d vg0:u #7 #0
BCond #8 ?3
B ?3
MoveConstant vg2:d #1 #0
B ?3
MoveConstant vg1:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "i32.le_u 9 into a branch",
      SelectionRowId::BranchCompare,
      R"((module (func (param i32) (result i32) (if (result i32) (i32.le_u (local.get 0) (i32.const 9)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg0:u #9 #0
BCond #9 ?3
B ?3
MoveConstant vg2:d #1 #0
B ?3
MoveConstant vg1:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "i64.ge_s into a select",
      SelectionRowId::SelectCompare,
      R"((module (func (param i64 i64 i32 i32) (result i32) (select (local.get 2) (local.get 3) (i64.ge_s (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
SubsX pg32:d vg0:u vg1:u
CselW vg4:d vg2:u vg3:u #10
B ?3
B ?3
)" },
    { "i32.ne -3 into a select of i64",
      SelectionRowId::SelectCompare,
      R"((module (func (param i32 i64 i64) (result i64) (select (local.get 1) (local.get 2) (i32.ne (local.get 0) (i32.const -3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
AddsImmediateW pg32:d vg0:u #3 #0
CselX vg3:d vg1:u vg2:u #1
B ?3
B ?3
)" },
    { "i32.eqz into a select",
      SelectionRowId::SelectCompare,
      R"((module (func (param i32 i32 i32) (result i32) (select (local.get 1) (local.get 2) (i32.eqz (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsImmediateW pg32:d vg0:u #0 #0
CselW vg3:d vg1:u vg2:u #0
B ?3
B ?3
)" },
});

/// The shifted-register and multiply-accumulate rows: each shift a root folds, at amounts the width masks,
/// and the folded instruction as the second operand and, of a commuting root, the first.
auto const ShiftsAndProducts = std::to_array<OldCode>({
    { "i32.add of i32.shl 3, second",
      SelectionRowId::I32AddShifted,
      R"((module (func (param i32 i32) (result i32) (i32.add (local.get 0) (i32.shl (local.get 1) (i32.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedW vg2:d vg0:u vg1:u #0 #3
B ?3
B ?3
)" },
    { "i32.add of i32.shr_s 37, first",
      SelectionRowId::I32AddShifted,
      R"((module (func (param i32 i32) (result i32) (i32.add (i32.shr_s (local.get 1) (i32.const 37)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedW vg2:d vg0:u vg1:u #2 #5
B ?3
B ?3
)" },
    { "i32.add of i32.shr_u 31, second",
      SelectionRowId::I32AddShifted,
      R"((module (func (param i32 i32) (result i32) (i32.add (local.get 0) (i32.shr_u (local.get 1) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedW vg2:d vg0:u vg1:u #1 #31
B ?3
B ?3
)" },
    { "i32.sub of i32.shr_u 3, second",
      SelectionRowId::I32SubShifted,
      R"((module (func (param i32 i32) (result i32) (i32.sub (local.get 0) (i32.shr_u (local.get 1) (i32.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedW vg2:d vg0:u vg1:u #1 #3
B ?3
B ?3
)" },
    { "i32.sub of i32.shl 37, second",
      SelectionRowId::I32SubShifted,
      R"((module (func (param i32 i32) (result i32) (i32.sub (local.get 0) (i32.shl (local.get 1) (i32.const 37))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedW vg2:d vg0:u vg1:u #0 #5
B ?3
B ?3
)" },
    { "i32.sub of i32.shr_s 31, second",
      SelectionRowId::I32SubShifted,
      R"((module (func (param i32 i32) (result i32) (i32.sub (local.get 0) (i32.shr_s (local.get 1) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedW vg2:d vg0:u vg1:u #2 #31
B ?3
B ?3
)" },
    { "i32.and of i32.shl 3, second",
      SelectionRowId::I32AndShifted,
      R"((module (func (param i32 i32) (result i32) (i32.and (local.get 0) (i32.shl (local.get 1) (i32.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedW vg2:d vg0:u vg1:u #0 #3
B ?3
B ?3
)" },
    { "i32.and of i32.rotr 37, first",
      SelectionRowId::I32AndShifted,
      R"((module (func (param i32 i32) (result i32) (i32.and (i32.rotr (local.get 1) (i32.const 37)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedW vg2:d vg0:u vg1:u #3 #5
B ?3
B ?3
)" },
    { "i32.and of i32.rotl 31, second",
      SelectionRowId::I32AndShifted,
      R"((module (func (param i32 i32) (result i32) (i32.and (local.get 0) (i32.rotl (local.get 1) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedW vg2:d vg0:u vg1:u #3 #1
B ?3
B ?3
)" },
    { "i32.or of i32.shr_s 3, second",
      SelectionRowId::I32OrShifted,
      R"((module (func (param i32 i32) (result i32) (i32.or (local.get 0) (i32.shr_s (local.get 1) (i32.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedW vg2:d vg0:u vg1:u #2 #3
B ?3
B ?3
)" },
    { "i32.or of i32.rotl 37, first",
      SelectionRowId::I32OrShifted,
      R"((module (func (param i32 i32) (result i32) (i32.or (i32.rotl (local.get 1) (i32.const 37)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedW vg2:d vg0:u vg1:u #3 #27
B ?3
B ?3
)" },
    { "i32.or of i32.shl 31, second",
      SelectionRowId::I32OrShifted,
      R"((module (func (param i32 i32) (result i32) (i32.or (local.get 0) (i32.shl (local.get 1) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedW vg2:d vg0:u vg1:u #0 #31
B ?3
B ?3
)" },
    { "i32.xor of i32.rotr 3, second",
      SelectionRowId::I32XorShifted,
      R"((module (func (param i32 i32) (result i32) (i32.xor (local.get 0) (i32.rotr (local.get 1) (i32.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedW vg2:d vg0:u vg1:u #3 #3
B ?3
B ?3
)" },
    { "i32.xor of i32.shr_u 37, first",
      SelectionRowId::I32XorShifted,
      R"((module (func (param i32 i32) (result i32) (i32.xor (i32.shr_u (local.get 1) (i32.const 37)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedW vg2:d vg0:u vg1:u #1 #5
B ?3
B ?3
)" },
    { "i32.xor of i32.rotl 31, second",
      SelectionRowId::I32XorShifted,
      R"((module (func (param i32 i32) (result i32) (i32.xor (local.get 0) (i32.rotl (local.get 1) (i32.const 31))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedW vg2:d vg0:u vg1:u #3 #1
B ?3
B ?3
)" },
    { "i32.add of i32.mul, second",
      SelectionRowId::I32AddMultiply,
      R"((module (func (param i32 i32 i32) (result i32) (i32.add (local.get 0) (i32.mul (local.get 1) (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MaddW vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
    { "i32.add of i32.mul, first",
      SelectionRowId::I32AddMultiply,
      R"((module (func (param i32 i32 i32) (result i32) (i32.add (i32.mul (local.get 1) (local.get 2)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MaddW vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
    { "i32.sub of i32.mul, second",
      SelectionRowId::I32SubMultiply,
      R"((module (func (param i32 i32 i32) (result i32) (i32.sub (local.get 0) (i32.mul (local.get 1) (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MsubW vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
    { "i64.add of i64.shl 3, second",
      SelectionRowId::I64AddShifted,
      R"((module (func (param i64 i64) (result i64) (i64.add (local.get 0) (i64.shl (local.get 1) (i64.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedX vg2:d vg0:u vg1:u #0 #3
B ?3
B ?3
)" },
    { "i64.add of i64.shr_s 69, first",
      SelectionRowId::I64AddShifted,
      R"((module (func (param i64 i64) (result i64) (i64.add (i64.shr_s (local.get 1) (i64.const 69)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedX vg2:d vg0:u vg1:u #2 #5
B ?3
B ?3
)" },
    { "i64.add of i64.shr_u 63, second",
      SelectionRowId::I64AddShifted,
      R"((module (func (param i64 i64) (result i64) (i64.add (local.get 0) (i64.shr_u (local.get 1) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddShiftedX vg2:d vg0:u vg1:u #1 #63
B ?3
B ?3
)" },
    { "i64.sub of i64.shr_u 3, second",
      SelectionRowId::I64SubShifted,
      R"((module (func (param i64 i64) (result i64) (i64.sub (local.get 0) (i64.shr_u (local.get 1) (i64.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedX vg2:d vg0:u vg1:u #1 #3
B ?3
B ?3
)" },
    { "i64.sub of i64.shl 69, second",
      SelectionRowId::I64SubShifted,
      R"((module (func (param i64 i64) (result i64) (i64.sub (local.get 0) (i64.shl (local.get 1) (i64.const 69))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedX vg2:d vg0:u vg1:u #0 #5
B ?3
B ?3
)" },
    { "i64.sub of i64.shr_s 63, second",
      SelectionRowId::I64SubShifted,
      R"((module (func (param i64 i64) (result i64) (i64.sub (local.get 0) (i64.shr_s (local.get 1) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubShiftedX vg2:d vg0:u vg1:u #2 #63
B ?3
B ?3
)" },
    { "i64.and of i64.shl 3, second",
      SelectionRowId::I64AndShifted,
      R"((module (func (param i64 i64) (result i64) (i64.and (local.get 0) (i64.shl (local.get 1) (i64.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedX vg2:d vg0:u vg1:u #0 #3
B ?3
B ?3
)" },
    { "i64.and of i64.rotr 69, first",
      SelectionRowId::I64AndShifted,
      R"((module (func (param i64 i64) (result i64) (i64.and (i64.rotr (local.get 1) (i64.const 69)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedX vg2:d vg0:u vg1:u #3 #5
B ?3
B ?3
)" },
    { "i64.and of i64.rotl 63, second",
      SelectionRowId::I64AndShifted,
      R"((module (func (param i64 i64) (result i64) (i64.and (local.get 0) (i64.rotl (local.get 1) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndShiftedX vg2:d vg0:u vg1:u #3 #1
B ?3
B ?3
)" },
    { "i64.or of i64.shr_s 3, second",
      SelectionRowId::I64OrShifted,
      R"((module (func (param i64 i64) (result i64) (i64.or (local.get 0) (i64.shr_s (local.get 1) (i64.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedX vg2:d vg0:u vg1:u #2 #3
B ?3
B ?3
)" },
    { "i64.or of i64.rotl 69, first",
      SelectionRowId::I64OrShifted,
      R"((module (func (param i64 i64) (result i64) (i64.or (i64.rotl (local.get 1) (i64.const 69)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedX vg2:d vg0:u vg1:u #3 #59
B ?3
B ?3
)" },
    { "i64.or of i64.shl 63, second",
      SelectionRowId::I64OrShifted,
      R"((module (func (param i64 i64) (result i64) (i64.or (local.get 0) (i64.shl (local.get 1) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrShiftedX vg2:d vg0:u vg1:u #0 #63
B ?3
B ?3
)" },
    { "i64.xor of i64.rotr 3, second",
      SelectionRowId::I64XorShifted,
      R"((module (func (param i64 i64) (result i64) (i64.xor (local.get 0) (i64.rotr (local.get 1) (i64.const 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedX vg2:d vg0:u vg1:u #3 #3
B ?3
B ?3
)" },
    { "i64.xor of i64.shr_u 69, first",
      SelectionRowId::I64XorShifted,
      R"((module (func (param i64 i64) (result i64) (i64.xor (i64.shr_u (local.get 1) (i64.const 69)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedX vg2:d vg0:u vg1:u #1 #5
B ?3
B ?3
)" },
    { "i64.xor of i64.rotl 63, second",
      SelectionRowId::I64XorShifted,
      R"((module (func (param i64 i64) (result i64) (i64.xor (local.get 0) (i64.rotl (local.get 1) (i64.const 63))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorShiftedX vg2:d vg0:u vg1:u #3 #1
B ?3
B ?3
)" },
    { "i64.add of i64.mul, second",
      SelectionRowId::I64AddMultiply,
      R"((module (func (param i64 i64 i64) (result i64) (i64.add (local.get 0) (i64.mul (local.get 1) (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MaddX vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
    { "i64.add of i64.mul, first",
      SelectionRowId::I64AddMultiply,
      R"((module (func (param i64 i64 i64) (result i64) (i64.add (i64.mul (local.get 1) (local.get 2)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MaddX vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
    { "i64.sub of i64.mul, second",
      SelectionRowId::I64SubMultiply,
      R"((module (func (param i64 i64 i64) (result i64) (i64.sub (local.get 0) (i64.mul (local.get 1) (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
MsubX vg3:d vg1:u vg2:u vg0:u
B ?3
B ?3
)" },
});

/// The selects of each type, of a condition compared with 0 and of a folded comparison's flags.
auto const Selects = std::to_array<OldCode>({
    { "select of i32",
      SelectionRowId::Select,
      R"((module (func (param i32 i32 i32) (result i32) (select (result i32) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
CselW vg3:d vg0:u vg1:u #1
B ?3
B ?3
)" },
    { "select of i64",
      SelectionRowId::Select,
      R"((module (func (param i64 i64 i32) (result i64) (select (result i64) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
CselX vg3:d vg0:u vg1:u #1
B ?3
B ?3
)" },
    { "select of f32",
      SelectionRowId::Select,
      R"((module (func (param f32 f32 i32) (result f32) (select (result f32) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
OrrX vg2:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
FcselS vf3:d vf0:u vf1:u #1
B ?3
B ?3
)" },
    { "select of f64",
      SelectionRowId::Select,
      R"((module (func (param f64 f64 i32) (result f64) (select (result f64) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
OrrX vg2:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
FcselD vf3:d vf0:u vf1:u #1
B ?3
B ?3
)" },
    { "select of v128",
      SelectionRowId::Select,
      R"((module (func (param v128 v128 i32) (result v128) (select (result v128) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrX vg2:d pg32:u pg0:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
CsinvX vg3:d pg32:u pg32:u #0
DupGeneralTwoDoublewords vf4:d vg3:u
BslSixteenBytes vf4:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "select of funcref",
      SelectionRowId::Select,
      R"((module (func (param funcref funcref i32) (result funcref) (select (result funcref) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
CselX vg3:d vg0:u vg1:u #1
B ?3
B ?3
)" },
    { "select of externref",
      SelectionRowId::Select,
      R"((module (func (param externref externref i32) (result externref) (select (result externref) (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
SubsImmediateW pg32:d vg2:u #0 #0
CselX vg3:d vg0:u vg1:u #1
B ?3
B ?3
)" },
    { "select of i32 on i32.lt_u",
      SelectionRowId::SelectCompare,
      R"((module (func (param i32 i32 i32 i32) (result i32) (select (result i32) (local.get 0) (local.get 1) (i32.lt_u (local.get 2) (local.get 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
SubsW pg32:d vg2:u vg3:u
CselW vg4:d vg0:u vg1:u #3
B ?3
B ?3
)" },
    { "select of i64 on i64.ne",
      SelectionRowId::SelectCompare,
      R"((module (func (param i64 i64 i64 i64) (result i64) (select (result i64) (local.get 0) (local.get 1) (i64.ne (local.get 2) (i64.const -9))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
AddsImmediateX pg32:d vg2:u #9 #0
CselX vg4:d vg0:u vg1:u #1
B ?3
B ?3
)" },
    { "select of f32 on f32.gt",
      SelectionRowId::SelectCompare,
      R"((module (func (param f32 f32 f32 f32) (result f32) (select (result f32) (local.get 0) (local.get 1) (f32.gt (local.get 2) (local.get 3))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
FmovD vf2:d pf2:u
FmovD vf3:d pf3:u
B ?3
FcmpS vf2:u vf3:u
FcselS vf4:d vf0:u vf1:u #12
B ?3
B ?3
)" },
    { "select of f64 on f64.le",
      SelectionRowId::SelectCompare,
      R"((module (func (param f64 f64 f64 f64) (result f64) (select (result f64) (local.get 0) (local.get 1) (f64.le (local.get 2) (local.get 3))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
FmovD vf2:d pf2:u
FmovD vf3:d pf3:u
B ?3
FcmpD vf2:u vf3:u
FcselD vf4:d vf0:u vf1:u #9
B ?3
B ?3
)" },
    { "select of v128 on i32.ge_s",
      SelectionRowId::SelectCompare,
      R"((module (func (param v128 v128 i32 i32) (result v128) (select (result v128) (local.get 0) (local.get 1) (i32.ge_s (local.get 2) (i32.const 77))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B ?3
SubsImmediateW pg32:d vg2:u #77 #0
CsinvX vg4:d pg32:u pg32:u #11
DupGeneralTwoDoublewords vf5:d vg4:u
BslSixteenBytes vf5:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "select of funcref on i64.eqz",
      SelectionRowId::SelectCompare,
      R"((module (func (param funcref funcref i64 i64) (result funcref) (select (result funcref) (local.get 0) (local.get 1) (i64.eqz (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
SubsImmediateX pg32:d vg2:u #0 #0
CselX vg4:d vg0:u vg1:u #0
B ?3
B ?3
)" },
    { "select of externref on i32.eq",
      SelectionRowId::SelectCompare,
      R"((module (func (param externref externref i32 i32) (result externref) (select (result externref) (local.get 0) (local.get 1) (i32.eq (local.get 2) (local.get 3))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
OrrX vg3:d pg32:u pg3:u
B ?3
SubsW pg32:d vg2:u vg3:u
CselX vg4:d vg0:u vg1:u #0
B ?3
B ?3
)" },
});

/// An explicitly bounded selection with the passes run (so that a dominated check becomes a guardAddress and
/// a constant address an inBoundsAddress), under @p Spectre and @p Barrier.
template <SpectreGuard Spectre, SpeculationBarrier Barrier>
SelectionOptions passesOptions()
{
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    options.spectre = Spectre;
    options.speculationBarrier = Barrier;
    options.optimization = testing::Optimization::Passes;
    options.minimums = testing::MemoryMinimums::Declared;
    return options;
}

/// Two loads of one index, the second's check dominated by the first's: a guardAddress of its offset.
constexpr auto DominatedLoads = std::string_view { R"((module (memory 1)
  (func (param i32) (result i32) (i32.add (i32.load (local.get 0)) (i32.load offset=4 (local.get 0))))))" };

/// The guard rows that move a checked or constant address: guardAddress and inBoundsAddress, clamped and not,
/// their offsets an add immediate and not.
auto const GuardAddresses = std::to_array<OldCode>({
    { "guardAddress, unclamped",
      SelectionRowId::GuardAddress,
      DominatedLoads,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #8 #0
OrrW vg5:d pg32:u vg0:u
AddX vg6:d vg2:u vg5:u
SubsX pg32:d vg4:u vg5:u
TrapIf #3 #4
LdurW vg7:d [vg6,-,s1,x0,f0,c-,0]
AddImmediateX vg8:d vg6:u #4 #0
LdurW vg9:d [vg8,-,s1,x0,f0,c-,0]
AddW vg10:d vg7:u vg9:u
Return vg10:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "guardAddress, clamped",
      SelectionRowId::GuardAddress,
      DominatedLoads,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #8 #0
OrrW vg5:d pg32:u vg0:u
AddX vg6:d vg2:u vg5:u
SubsX pg32:d vg4:u vg5:u
TrapIf #3 #4
CselX vg7:d vg6:u vg2:u #2
LdurW vg8:d [vg7,-,s1,x0,f0,c-,0]
AddImmediateX vg9:d vg7:u #4 #0
LdurW vg10:d [vg9,-,s1,x0,f0,c-,0]
AddW vg11:d vg8:u vg10:u
Return vg11:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "guardAddress, clamped with a barrier",
      SelectionRowId::GuardAddress,
      DominatedLoads,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #8 #0
OrrW vg5:d pg32:u vg0:u
AddX vg6:d vg2:u vg5:u
SubsX pg32:d vg4:u vg5:u
TrapIf #3 #4
CselX vg7:d vg6:u vg2:u #2
Csdb
LdurW vg8:d [vg7,-,s1,x0,f0,c-,0]
AddImmediateX vg9:d vg7:u #4 #0
LdurW vg10:d [vg9,-,s1,x0,f0,c-,0]
AddW vg11:d vg8:u vg10:u
Return vg11:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "guardAddress of a 64-bit memory",
      SelectionRowId::GuardAddress,
      R"((module (memory i64 1)
  (func (param i64) (result i64) (i64.add (i64.load offset=8 (local.get 0)) (i64.load offset=16 (local.get 0))))))",
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #24 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
LdurX vg9:d [vg8,-,s1,x0,f0,c-,-16]
AddImmediateX vg10:d vg8:u #8 #0
SubsImmediateX pg32:d vg8:u #0 #0
CselX vg11:d vg10:u pg32:u #1
LdurX vg12:d [vg11,-,s1,x0,f0,c-,-16]
AddX vg13:d vg9:u vg12:u
Return vg13:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "guardAddress of a 64-bit memory, clamped with a barrier",
      SelectionRowId::GuardAddress,
      R"((module (memory i64 1)
  (func (param i64) (result i64) (i64.add (i64.load offset=8 (local.get 0)) (i64.load offset=16 (local.get 0))))))",
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #24 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
Csdb
LdurX vg9:d [vg8,-,s1,x0,f0,c-,-16]
AddImmediateX vg10:d vg8:u #8 #0
SubsImmediateX pg32:d vg8:u #0 #0
CselX vg11:d vg10:u pg32:u #1
Csdb
LdurX vg12:d [vg11,-,s1,x0,f0,c-,-16]
AddX vg13:d vg9:u vg12:u
Return vg13:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "guardAddress of a 64-bit memory, unclamped",
      SelectionRowId::GuardAddress,
      R"((module (memory i64 1)
  (func (param i64) (result i64) (i64.add (i64.load offset=8 (local.get 0)) (i64.load offset=16 (local.get 0))))))",
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #24 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
LdurX vg8:d [vg7,-,s1,x0,f0,c-,-16]
AddImmediateX vg9:d vg7:u #8 #0
LdurX vg10:d [vg9,-,s1,x0,f0,c-,-16]
AddX vg11:d vg8:u vg10:u
Return vg11:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "inBoundsAddress of offset 0",
      SelectionRowId::InBoundsAddress,
      R"((module (memory 1) (func (result i32) (i32.load (i32.const 0)))))",
      R"(Entry #1 #2 #2
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdurW vg2:d [vg1,-,s1,x0,f0,c-,0]
Return vg2:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "inBoundsAddress of an add immediate",
      SelectionRowId::InBoundsAddress,
      R"((module (memory 1) (func (result i32) (i32.load offset=16 (i32.const 32)))))",
      R"(Entry #1 #2 #2
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
AddImmediateX vg2:d vg1:u #48 #0
LdurW vg3:d [vg2,-,s1,x0,f0,c-,0]
Return vg3:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "inBoundsAddress of a constant",
      SelectionRowId::InBoundsAddress,
      R"((module (memory 1) (func (result i32) (i32.load (i32.const 0x1234)))))",
      R"(Entry #1 #2 #2
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
MoveConstant vg3:d #4660 #1
AddX vg2:d vg1:u vg3:u
LdurW vg4:d [vg2,-,s1,x0,f0,c-,0]
Return vg4:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
});

/// The alignment checks of atomic accesses: offsets whose low bits the span keeps and does not, spans of 1
/// to 8.
auto const AlignmentChecks = std::to_array<OldCode>({
    { "an aligned offset",
      SelectionRowId::CheckAlignment,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=8 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #12 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg7:d vg6:u #4 #0
LdarW vg8:d [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "an offset of low bits the span keeps",
      SelectionRowId::CheckAlignment,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=6 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateW vg1:d vg0:u #2 #0
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #10 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
LdarW vg9:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "a doubleword's",
      SelectionRowId::CheckAlignment,
      R"((module (memory 1 1 shared) (func (param i32) (result i64) (i64.atomic.load offset=12 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateW vg1:d vg0:u #4 #0
AndsImmediateW pg32:d vg1:u #7
TrapIf #1 #18
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #20 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
LdarX vg9:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "a halfword's",
      SelectionRowId::CheckAlignment,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load16_u offset=1 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateW vg1:d vg0:u #1 #0
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #3 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
LdarH vg9:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "a byte's",
      SelectionRowId::CheckAlignment,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load8_u offset=3 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg7:d vg6:u #1 #0
LdarB vg8:d [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "of a 64-bit memory",
      SelectionRowId::CheckAlignment,
      R"((module (memory i64 1 1 shared) (func (param i64) (result i32) (i32.atomic.rmw.add offset=5 (local.get 0) (i32.const 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg1:d #1 #0
AddImmediateW vg2:d vg0:u #1 #0
AndsImmediateW pg32:d vg2:u #3
TrapIf #1 #18
MoveConstant vg6:d #9 #1
AddsX vg5:d vg0:u vg6:u
CsinvX vg7:d vg5:u pg32:u #3
SubsX pg32:d vg7:u vg4:u
TrapIf #8 #4
AddX vg8:d vg3:u vg7:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg1:u #2 #4 [vg10,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
});

/// A selection without the passes, under @p Spectre and @p Barrier.
template <SpectreGuard Spectre, SpeculationBarrier Barrier>
SelectionOptions spectreOptions()
{
    auto options = SelectionOptions {};
    options.spectre = Spectre;
    options.speculationBarrier = Barrier;
    return options;
}

/// A guard-page layout of 4 GiB with arm64's straddling stores, which may tear: a wide store's check is
/// contained (runtime::BoundsStrategy::Contained).
SelectionOptions containedOptions()
{
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    options.translation.guardLayout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                         .guardBytes = uint64_t { 32 } << 20 };
    options.translation.storeAtomicity =
        isoline::runtime::storeFaultAtomicityOf(isoline::platform::Architecture::Arm64);
    return options;
}

/// A call_indirect through table 0 of a type of no parameters.
constexpr auto CallIndirect = std::string_view {
    R"((module (type $t (func (result i32))) (table 1 funcref) (func (param i32) (result i32) (call_indirect (type $t) (local.get 0)))))"
};

/// A call_ref of a nullable reference.
constexpr auto CallReference = std::string_view {
    R"((module (type $t (func (result i32))) (func (param (ref null $t)) (result i32) (call_ref $t (local.get 0)))))"
};

/// The table guards: checkTable and loadTableRow, of an index whose high half is unknown, zero, or an i64's,
/// of table 0 and another, a slot trap and an access trap, clamped and not.
auto const TableGuards = std::to_array<OldCode>({
    { "call_indirect, clamped", SelectionRowId::LoadTableRow, CallIndirect, R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIfSubject #2 #6 vg4:u
AddShiftedX vg5:d vg2:u vg4:u #0 #4
CselX vg6:d vg5:u pg32:u #3
LdurX vg7:d [vg6,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg7:u #7 vg0:u
LdrW vg8:d [vg7,-,s1,x0,f0,c-,16]
LdrX vg9:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg10:d [vg9,-,s1,x0,f0,c-,0]
SubsW pg32:d vg8:u vg10:u
TrapIf #1 #8
OrrX vg11:d pg32:u pg27:u
CallDispatched vg7:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
B ?3
B ?3
)" },
    { "call_indirect, unclamped",
      SelectionRowId::LoadTableRow,
      CallIndirect,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIfSubject #2 #6 vg4:u
AddShiftedX vg5:d vg2:u vg4:u #0 #4
LdurX vg6:d [vg5,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg6:u #7 vg0:u
LdrW vg7:d [vg6,-,s1,x0,f0,c-,16]
LdrX vg8:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg9:d [vg8,-,s1,x0,f0,c-,0]
SubsW pg32:d vg7:u vg9:u
TrapIf #1 #8
OrrX vg10:d pg32:u pg27:u
CallDispatched vg6:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg11:d #0 #0 #0 #0 #0
RestoreInstanceContext vg10:u
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "call_indirect, clamped with a barrier",
      SelectionRowId::CheckTable,
      CallIndirect,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIfSubject #2 #6 vg4:u
AddShiftedX vg5:d vg2:u vg4:u #0 #4
CselX vg6:d vg5:u pg32:u #3
Csdb
LdurX vg7:d [vg6,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg7:u #7 vg0:u
LdrW vg8:d [vg7,-,s1,x0,f0,c-,16]
LdrX vg9:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg10:d [vg9,-,s1,x0,f0,c-,0]
SubsW pg32:d vg8:u vg10:u
TrapIf #1 #8
OrrX vg11:d pg32:u pg27:u
CallDispatched vg7:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "an index whose high half is zero",
      SelectionRowId::CheckTable,
      R"((module (type $t (func (result i32))) (table 1 funcref) (func (param i32) (result i32) (call_indirect (type $t) (i32.add (local.get 0) (i32.const 1))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddImmediateW vg1:d vg0:u #1 #0
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
SubsX pg32:d vg1:u vg4:u
TrapIfSubject #2 #6 vg1:u
AddShiftedX vg5:d vg3:u vg1:u #0 #4
CselX vg6:d vg5:u pg32:u #3
LdurX vg7:d [vg6,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg7:u #7 vg1:u
LdrW vg8:d [vg7,-,s1,x0,f0,c-,16]
LdrX vg9:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg10:d [vg9,-,s1,x0,f0,c-,0]
SubsW pg32:d vg8:u vg10:u
TrapIf #1 #8
OrrX vg11:d pg32:u pg27:u
CallDispatched vg7:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg12:d #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
B ?3
B ?3
)" },
    { "a 64-bit table's",
      SelectionRowId::CheckTable,
      R"((module (type $t (func (result i32))) (table i64 1 funcref) (func (param i64) (result i32) (call_indirect (type $t) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubsX pg32:d vg0:u vg3:u
TrapIfSubject #2 #6 vg0:u
AddShiftedX vg4:d vg2:u vg0:u #0 #4
CselX vg5:d vg4:u pg32:u #3
LdurX vg6:d [vg5,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg6:u #7 vg0:u
LdrW vg7:d [vg6,-,s1,x0,f0,c-,16]
LdrX vg8:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg9:d [vg8,-,s1,x0,f0,c-,0]
SubsW pg32:d vg7:u vg9:u
TrapIf #1 #8
OrrX vg10:d pg32:u pg27:u
CallDispatched vg6:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg11:d #0 #0 #0 #0 #0
RestoreInstanceContext vg10:u
B ?3
B ?3
)" },
    { "a second table's",
      SelectionRowId::CheckTable,
      R"((module (type $t (func (result i32))) (table 1 funcref) (table $u 1 funcref) (func (param i32) (result i32) (call_indirect $u (type $t) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,16]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,8]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIfSubject #2 #6 vg5:u
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdurX vg8:d [vg7,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg8:u #7 vg0:u
LdrW vg9:d [vg8,-,s1,x0,f0,c-,16]
LdrX vg10:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg11:d [vg10,-,s1,x0,f0,c-,0]
SubsW pg32:d vg9:u vg11:u
TrapIf #1 #8
OrrX vg12:d pg32:u pg27:u
CallDispatched vg8:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg13:d #0 #0 #0 #0 #0
RestoreInstanceContext vg12:u
B ?3
B ?3
)" },
    { "table.get, an access trap",
      SelectionRowId::CheckTable,
      R"((module (table 1 externref) (func (param i32) (result externref) (table.get 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIf #2 #5
AddShiftedX vg5:d vg2:u vg4:u #0 #4
CselX vg6:d vg5:u pg32:u #3
LdurX vg7:d [vg6,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
});

/// The function reference checks: of a reference that may be null and of one known not to be, clamped and
/// not.
auto const FunctionReferenceChecks = std::to_array<OldCode>({
    { "call_ref, clamped", SelectionRowId::CheckFunctionReference, CallReference, R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg2:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #9
UbfmX vg3:d vg0:u #32 #63
AddShiftedX vg4:d vg1:u vg3:u #0 #5
SubsX pg32:d vg3:u vg2:u
CselX vg5:d vg4:u pg32:u #3
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #0
RestoreInstanceContext vg6:u
B ?3
B ?3
)" },
    { "call_ref, unclamped",
      SelectionRowId::CheckFunctionReference,
      CallReference,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg28,-,s1,x0,f0,c-,56]
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #9
UbfmX vg2:d vg0:u #32 #63
AddShiftedX vg3:d vg1:u vg2:u #0 #5
OrrX vg4:d pg32:u pg27:u
CallDispatched vg3:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg5:d #0 #0 #0 #0 #0
RestoreInstanceContext vg4:u
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "call_ref, clamped with a barrier",
      SelectionRowId::CheckFunctionReference,
      CallReference,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg2:d [pg28,-,s1,x0,f0,c-,92]
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #9
UbfmX vg3:d vg0:u #32 #63
AddShiftedX vg4:d vg1:u vg3:u #0 #5
SubsX pg32:d vg3:u vg2:u
CselX vg5:d vg4:u pg32:u #3
Csdb
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #0
RestoreInstanceContext vg6:u
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "a reference known not to be null",
      SelectionRowId::CheckFunctionReference,
      R"((module (type $t (func (result i32))) (func (param (ref null $t)) (result i32) (call_ref $t (ref.as_non_null (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #10
LdrX vg1:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg2:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg3:d vg0:u #32 #63
AddShiftedX vg4:d vg1:u vg3:u #0 #5
SubsX pg32:d vg3:u vg2:u
CselX vg5:d vg4:u pg32:u #3
OrrX vg6:d pg32:u pg27:u
CallDispatched vg5:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 vg7:d #0 #0 #0 #0 #0
RestoreInstanceContext vg6:u
B ?3
B ?3
)" },
});

/// A load of a 64-bit memory at offset 4.
constexpr auto Memory64Load = std::string_view {
    R"((module (memory i64 1) (func (param i64) (result i32) (i32.load offset=4 (local.get 0)))))"
};

/// The memory checks: of a 64-bit memory; of a 32-bit one by its forms, an end of one W add, of a widened
/// index (its own, a W write's, or its checks' shared), of a constant span, index-clamped; the address
/// folded; clamped and not; and the contained store check.
auto const MemoryChecks = std::to_array<OldCode>({
    { "a 64-bit memory's, clamped", SelectionRowId::CheckMemory, Memory64Load, R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #8 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurW vg8:d [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "a 64-bit memory's, unclamped",
      SelectionRowId::CheckMemory,
      Memory64Load,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #8 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "a 64-bit memory's, clamped with a barrier",
      SelectionRowId::CheckMemory,
      Memory64Load,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #8 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
Csdb
LdurW vg8:d [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "a 64-bit memory's, folded into its access",
      SelectionRowId::CheckMemory,
      R"((module (memory i64 1) (func (param i64) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #4 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
LdrWRegister vg6:d [vg1,vg0,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "an end of one W add",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=16 (i32.and (local.get 0) (i32.const 0xFFFF))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndImmediateW vg1:d vg0:u #65535
AddImmediateW vg4:d vg1:u #20 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg5:d vg2:u vg4:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "an end of one W add, unclamped",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=16 (i32.and (local.get 0) (i32.const 0xFFFF))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndImmediateW vg1:d vg0:u #65535
AddImmediateW vg4:d vg1:u #20 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg5:d vg2:u vg4:u
LdurW vg6:d [vg5,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "a widened index's",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #20 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "a W write's index",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32 i32) (result i32) (i32.load offset=16 (i32.add (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddW vg2:d vg0:u vg1:u
AddImmediateX vg5:d vg2:u #20 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg6:d vg3:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurW vg8:d [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "an index two checks share",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.add (i32.load offset=16 (local.get 0)) (i32.load offset=256 (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg3:d pg32:u vg0:u
AddImmediateX vg4:d vg3:u #20 #0
SubsX pg32:d vg4:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg4:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
AddImmediateX vg8:d vg3:u #260 #0
SubsX pg32:d vg8:u vg2:u
TrapIf #8 #4
AddX vg9:d vg1:u vg8:u
CselX vg10:d vg9:u pg32:u #9
LdurW vg11:d [vg10,-,s1,x0,f0,c-,-4]
AddW vg12:d vg7:u vg11:u
B ?3
B ?3
)" },
    { "a constant span",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=0x12345 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #74569 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurW vg8:d [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "a constant span past 2^32",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=0xFFFFFFFE (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4294967298 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurW vg8:d [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "folded into its access",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
LdrWRegister vg5:d [vg1,vg0,s1,x1,f0,c-,0]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "index-clamped",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #4 #0
OrrW vg5:d pg32:u vg0:u
AddX vg6:d vg2:u vg5:u
SubsX pg32:d vg4:u vg5:u
TrapIf #3 #4
CselX vg7:d vg6:u vg2:u #2
LdurW vg8:d [vg7,-,s1,x0,f0,c-,0]
Return vg8:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "index-clamped, with a barrier",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #4 #0
OrrW vg5:d pg32:u vg0:u
AddX vg6:d vg2:u vg5:u
SubsX pg32:d vg4:u vg5:u
TrapIf #3 #4
CselX vg7:d vg6:u vg2:u #2
Csdb
LdurW vg8:d [vg7,-,s1,x0,f0,c-,0]
Return vg8:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "index-clamped, unclamped",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load offset=4 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #8 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
Return vg7:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "index-clamped, of a W write's index",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32 i32) (result i32) (i32.load (i32.add (local.get 0) (local.get 1))))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
SubImmediateX vg5:d vg4:u #4 #0
AddW vg6:d vg0:u vg1:u
AddX vg7:d vg3:u vg6:u
SubsX pg32:d vg5:u vg6:u
TrapIf #3 #4
CselX vg8:d vg7:u vg3:u #2
LdurW vg9:d [vg8,-,s1,x0,f0,c-,0]
Return vg9:u #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "index-clamped, two checks of one index",
      SelectionRowId::CheckMemory,
      R"((module (memory 1) (func (param i32) (v128.store (local.get 0) (v128.const i64x2 0 0)) (v128.store offset=0 (local.get 0) (v128.const i64x2 1 1)))))",
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
SubImmediateX vg4:d vg3:u #16 #0
VectorModifiedImmediate vf5:d #0
OrrW vg6:d pg32:u vg0:u
AddX vg7:d vg2:u vg6:u
SubsX pg32:d vg4:u vg6:u
TrapIf #3 #4
CselX vg8:d vg7:u vg2:u #2
SturQ vf5:u [vg8,-,s1,x0,f0,c-,0]
LoadVectorConstant vf9:d #1 #1
SturQ vf9:u [vg8,-,s1,x0,f0,c-,0]
Return #0 #0 #0 #0
)",
      &passesOptions<SpectreGuard::Enabled, SpeculationBarrier::None> },
    { "the contained store check",
      SelectionRowId::CheckMemoryContained,
      R"((module (memory 1) (func (param i32) (i64.store offset=16 (local.get 0) (i64.const 1)))))",
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #1 #1
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #24 #0
SubsX pg32:d vg6:u vg4:u
TrapIf #8 #4
AddX vg8:d vg3:u vg6:u
SturX vg5:u [vg8,-,s1,x0,f0,c-,-8]
Return #0 #0 #0 #0
)",
      &containedOptions },
});

/// An array.get of an i32 array.
constexpr auto ArrayGet = std::string_view {
    R"((module (type $a (array (mut i32))) (func (param (ref $a) i32) (result i32) (array.get $a (local.get 0) (local.get 1)))))"
};

/// The array index checks: of elements of 1, 4 and 8 bytes, a get and a set, clamped and not, with a barrier
/// and not.
auto const ArrayIndexChecks = std::to_array<OldCode>({
    { "array.get, clamped", SelectionRowId::CheckArrayIndex, ArrayGet, R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg0:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #16 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdrW vg10:d [vg9,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg10:u
TrapIf #2 #23
CselW vg11:d vg1:u pg32:u #3
AddShiftedX vg12:d vg7:u vg11:u #0 #2
AddImmediateX vg13:d vg12:u #20 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #28
AddShiftedX vg14:d vg3:u vg11:u #0 #2
AddExtendedX vg15:d vg14:u vg6:u #2
LdurW vg16:d [vg15,-,s1,x0,f0,c-,16]
B ?3
B ?3
)" },
    { "array.get, unclamped",
      SelectionRowId::CheckArrayIndex,
      ArrayGet,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg0:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #16 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdrW vg10:d [vg9,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg10:u
TrapIf #2 #23
OrrW vg11:d pg32:u vg1:u
AddShiftedX vg12:d vg7:u vg11:u #0 #2
AddImmediateX vg13:d vg12:u #20 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #28
AddShiftedX vg14:d vg3:u vg11:u #0 #2
AddExtendedX vg15:d vg14:u vg6:u #2
LdurW vg16:d [vg15,-,s1,x0,f0,c-,16]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Disabled, SpeculationBarrier::None> },
    { "array.get, clamped with a barrier",
      SelectionRowId::CheckArrayIndex,
      ArrayGet,
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg0:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #16 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdrW vg10:d [vg9,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg10:u
TrapIf #2 #23
CselW vg11:d vg1:u pg32:u #3
Csdb
AddShiftedX vg12:d vg7:u vg11:u #0 #2
AddImmediateX vg13:d vg12:u #20 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #28
AddShiftedX vg14:d vg3:u vg11:u #0 #2
AddExtendedX vg15:d vg14:u vg6:u #2
LdurW vg16:d [vg15,-,s1,x0,f0,c-,16]
B ?3
B ?3
)",
      &spectreOptions<SpectreGuard::Enabled, SpeculationBarrier::AfterClamp> },
    { "of doublewords",
      SelectionRowId::CheckArrayIndex,
      R"((module (type $a (array (mut i64))) (func (param (ref $a) i32) (result i64) (array.get $a (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg0:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #16 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdrW vg10:d [vg9,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg10:u
TrapIf #2 #23
CselW vg11:d vg1:u pg32:u #3
AddShiftedX vg12:d vg7:u vg11:u #0 #3
AddImmediateX vg13:d vg12:u #24 #0
SubsX pg32:d vg13:u vg5:u
TrapIf #8 #28
AddShiftedX vg14:d vg3:u vg11:u #0 #3
AddExtendedX vg15:d vg14:u vg6:u #2
LdurX vg16:d [vg15,-,s1,x0,f0,c-,16]
B ?3
B ?3
)" },
    { "of bytes, a set",
      SelectionRowId::CheckArrayIndex,
      R"((module (type $a (array (mut i8))) (func (param (ref $a) i32 i32) (array.set $a (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrW vg5:d [vg3,-,s1,x0,f0,c-,8]
LdrX vg6:d [vg3,-,s1,x0,f0,c-,16]
UbfmX vg7:d vg0:u #32 #63
SubW vg8:d vg7:u vg5:u
AddImmediateX vg9:d vg8:u #16 #0
SubsX pg32:d vg9:u vg6:u
TrapIf #8 #28
AddExtendedX vg10:d vg4:u vg7:u #2
LdrW vg11:d [vg10,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg11:u
TrapIf #2 #23
CselW vg12:d vg1:u pg32:u #3
AddShiftedX vg13:d vg8:u vg12:u #0 #0
AddImmediateX vg14:d vg13:u #17 #0
SubsX pg32:d vg14:u vg6:u
TrapIf #8 #28
AddShiftedX vg15:d vg4:u vg12:u #0 #0
AddExtendedX vg16:d vg15:u vg7:u #2
SturB vg2:u [vg16,-,s1,x0,f0,c-,16]
B ?3
B ?3
)" },
    { "two of one array",
      SelectionRowId::CheckArrayIndex,
      R"((module (type $a (array (mut i32))) (func (param (ref $a) i32 i32) (result i32) (i32.add (array.get $a (local.get 0) (local.get 1)) (array.get $a (local.get 0) (local.get 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #25
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,0]
LdrW vg5:d [vg3,-,s1,x0,f0,c-,8]
LdrX vg6:d [vg3,-,s1,x0,f0,c-,16]
UbfmX vg7:d vg0:u #32 #63
SubW vg8:d vg7:u vg5:u
AddImmediateX vg9:d vg8:u #16 #0
SubsX pg32:d vg9:u vg6:u
TrapIf #8 #28
AddExtendedX vg10:d vg4:u vg7:u #2
LdrW vg11:d [vg10,-,s1,x0,f0,c-,8]
SubsW pg32:d vg1:u vg11:u
TrapIf #2 #23
CselW vg12:d vg1:u pg32:u #3
AddShiftedX vg13:d vg8:u vg12:u #0 #2
AddImmediateX vg14:d vg13:u #20 #0
SubsX pg32:d vg14:u vg6:u
TrapIf #8 #28
AddShiftedX vg15:d vg4:u vg12:u #0 #2
AddExtendedX vg16:d vg15:u vg7:u #2
LdurW vg17:d [vg16,-,s1,x0,f0,c-,16]
SubsW pg32:d vg2:u vg11:u
TrapIf #2 #23
CselW vg18:d vg2:u pg32:u #3
AddShiftedX vg19:d vg8:u vg18:u #0 #2
AddImmediateX vg20:d vg19:u #20 #0
SubsX pg32:d vg20:u vg6:u
TrapIf #8 #28
AddShiftedX vg21:d vg4:u vg18:u #0 #2
AddExtendedX vg22:d vg21:u vg7:u #2
LdurW vg23:d [vg22,-,s1,x0,f0,c-,16]
AddW vg24:d vg17:u vg23:u
B ?3
B ?3
)" },
});

/// A selection for a core with CSSC (and LSE).
SelectionOptions csscOptions()
{
    return SelectionOptions { .features = testing::AllFeatures };
}

/// CSSC's single-instruction integer rows: ctz and cnt of a W and an X register.
auto const CsscRows = std::to_array<OldCode>({
    { "i32.ctz",
      SelectionRowId::I32CtzCssc,
      R"((module (func (param i32) (result i32) (i32.ctz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
CtzW vg1:d vg0:u
B ?3
B ?3
)",
      &csscOptions },
    { "i32.popcnt",
      SelectionRowId::I32PopcntCssc,
      R"((module (func (param i32) (result i32) (i32.popcnt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
CntW vg1:d vg0:u
B ?3
B ?3
)",
      &csscOptions },
    { "i64.ctz",
      SelectionRowId::I64CtzCssc,
      R"((module (func (param i64) (result i64) (i64.ctz (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
CtzX vg1:d vg0:u
B ?3
B ?3
)",
      &csscOptions },
    { "i64.popcnt",
      SelectionRowId::I64PopcntCssc,
      R"((module (func (param i64) (result i64) (i64.popcnt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
CntX vg1:d vg0:u
B ?3
B ?3
)",
      &csscOptions },
});

/// A selection in the deterministic profile, whose relaxed operations are their deterministic rows'.
SelectionOptions deterministicOptions()
{
    auto options = SelectionOptions {};
    options.translation.mode = isoline::runtime::ExecutionMode::Deterministic;
    return options;
}

/// The integer SIMD rows of one instruction of their operands, in order: of(Unary) and of(Binary).
auto const VectorInstructions = std::to_array<OldCode>({
    { "i8x16.relaxed_swizzle_production",
      SelectionRowId::I8x16RelaxedSwizzleProduction,
      R"((module (func (param v128 v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
TblOneRegister vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.relaxed_q15mulr_s_production",
      SelectionRowId::I16x8RelaxedQ15mulrSProduction,
      R"((module (func (param v128 v128) (result v128) (i16x8.relaxed_q15mulr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqrdmulhEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.swizzle",
      SelectionRowId::I8x16Swizzle,
      R"((module (func (param v128 v128) (result v128) (i8x16.swizzle (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
TblOneRegister vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.splat",
      SelectionRowId::I8x16Splat,
      R"((module (func (param i32) (result v128) (i8x16.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
DupGeneralSixteenBytes vf1:d vg0:u
B ?3
B ?3
)" },
    { "i16x8.splat",
      SelectionRowId::I16x8Splat,
      R"((module (func (param i32) (result v128) (i16x8.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
DupGeneralEightHalfwords vf1:d vg0:u
B ?3
B ?3
)" },
    { "i32x4.splat",
      SelectionRowId::I32x4Splat,
      R"((module (func (param i32) (result v128) (i32x4.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
DupGeneralFourWords vf1:d vg0:u
B ?3
B ?3
)" },
    { "i64x2.splat",
      SelectionRowId::I64x2Splat,
      R"((module (func (param i64) (result v128) (i64x2.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
DupGeneralTwoDoublewords vf1:d vg0:u
B ?3
B ?3
)" },
    { "i8x16.eq",
      SelectionRowId::I8x16Eq,
      R"((module (func (param v128 v128) (result v128) (i8x16.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.gt_s",
      SelectionRowId::I8x16GtS,
      R"((module (func (param v128 v128) (result v128) (i8x16.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.gt_u",
      SelectionRowId::I8x16GtU,
      R"((module (func (param v128 v128) (result v128) (i8x16.gt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.ge_s",
      SelectionRowId::I8x16GeS,
      R"((module (func (param v128 v128) (result v128) (i8x16.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.ge_u",
      SelectionRowId::I8x16GeU,
      R"((module (func (param v128 v128) (result v128) (i8x16.ge_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.eq",
      SelectionRowId::I16x8Eq,
      R"((module (func (param v128 v128) (result v128) (i16x8.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.gt_s",
      SelectionRowId::I16x8GtS,
      R"((module (func (param v128 v128) (result v128) (i16x8.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.gt_u",
      SelectionRowId::I16x8GtU,
      R"((module (func (param v128 v128) (result v128) (i16x8.gt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.ge_s",
      SelectionRowId::I16x8GeS,
      R"((module (func (param v128 v128) (result v128) (i16x8.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.ge_u",
      SelectionRowId::I16x8GeU,
      R"((module (func (param v128 v128) (result v128) (i16x8.ge_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.eq",
      SelectionRowId::I32x4Eq,
      R"((module (func (param v128 v128) (result v128) (i32x4.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.gt_s",
      SelectionRowId::I32x4GtS,
      R"((module (func (param v128 v128) (result v128) (i32x4.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.gt_u",
      SelectionRowId::I32x4GtU,
      R"((module (func (param v128 v128) (result v128) (i32x4.gt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.ge_s",
      SelectionRowId::I32x4GeS,
      R"((module (func (param v128 v128) (result v128) (i32x4.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.ge_u",
      SelectionRowId::I32x4GeU,
      R"((module (func (param v128 v128) (result v128) (i32x4.ge_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "v128.not",
      SelectionRowId::V128Not,
      R"((module (func (param v128) (result v128) (v128.not (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
NotSixteenBytes vf1:d vf0:u
B ?3
B ?3
)" },
    { "v128.and",
      SelectionRowId::V128And,
      R"((module (func (param v128 v128) (result v128) (v128.and (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
AndSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "v128.andnot",
      SelectionRowId::V128Andnot,
      R"((module (func (param v128 v128) (result v128) (v128.andnot (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
BicSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "v128.or",
      SelectionRowId::V128Or,
      R"((module (func (param v128 v128) (result v128) (v128.or (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "v128.xor",
      SelectionRowId::V128Xor,
      R"((module (func (param v128 v128) (result v128) (v128.xor (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
EorSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.abs",
      SelectionRowId::I8x16Abs,
      R"((module (func (param v128) (result v128) (i8x16.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
AbsSixteenBytes vf1:d vf0:u
B ?3
B ?3
)" },
    { "i8x16.neg",
      SelectionRowId::I8x16Neg,
      R"((module (func (param v128) (result v128) (i8x16.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
NegSixteenBytes vf1:d vf0:u
B ?3
B ?3
)" },
    { "i8x16.popcnt",
      SelectionRowId::I8x16Popcnt,
      R"((module (func (param v128) (result v128) (i8x16.popcnt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
CntSixteenBytes vf1:d vf0:u
B ?3
B ?3
)" },
    { "i8x16.add",
      SelectionRowId::I8x16Add,
      R"((module (func (param v128 v128) (result v128) (i8x16.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
AddSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.add_sat_s",
      SelectionRowId::I8x16AddSatS,
      R"((module (func (param v128 v128) (result v128) (i8x16.add_sat_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqaddSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.add_sat_u",
      SelectionRowId::I8x16AddSatU,
      R"((module (func (param v128 v128) (result v128) (i8x16.add_sat_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UqaddSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.sub",
      SelectionRowId::I8x16Sub,
      R"((module (func (param v128 v128) (result v128) (i8x16.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SubSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.sub_sat_s",
      SelectionRowId::I8x16SubSatS,
      R"((module (func (param v128 v128) (result v128) (i8x16.sub_sat_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqsubSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.sub_sat_u",
      SelectionRowId::I8x16SubSatU,
      R"((module (func (param v128 v128) (result v128) (i8x16.sub_sat_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UqsubSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.min_s",
      SelectionRowId::I8x16MinS,
      R"((module (func (param v128 v128) (result v128) (i8x16.min_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SminSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.min_u",
      SelectionRowId::I8x16MinU,
      R"((module (func (param v128 v128) (result v128) (i8x16.min_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UminSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.max_s",
      SelectionRowId::I8x16MaxS,
      R"((module (func (param v128 v128) (result v128) (i8x16.max_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmaxSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.max_u",
      SelectionRowId::I8x16MaxU,
      R"((module (func (param v128 v128) (result v128) (i8x16.max_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmaxSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.avgr_u",
      SelectionRowId::I8x16AvgrU,
      R"((module (func (param v128 v128) (result v128) (i8x16.avgr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UrhaddSixteenBytes vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extadd_pairwise_i8x16_s",
      SelectionRowId::I16x8ExtaddPairwiseI8x16S,
      R"((module (func (param v128) (result v128) (i16x8.extadd_pairwise_i8x16_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SaddlpEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.extadd_pairwise_i8x16_u",
      SelectionRowId::I16x8ExtaddPairwiseI8x16U,
      R"((module (func (param v128) (result v128) (i16x8.extadd_pairwise_i8x16_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UaddlpEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extadd_pairwise_i16x8_s",
      SelectionRowId::I32x4ExtaddPairwiseI16x8S,
      R"((module (func (param v128) (result v128) (i32x4.extadd_pairwise_i16x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SaddlpFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extadd_pairwise_i16x8_u",
      SelectionRowId::I32x4ExtaddPairwiseI16x8U,
      R"((module (func (param v128) (result v128) (i32x4.extadd_pairwise_i16x8_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UaddlpFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.abs",
      SelectionRowId::I16x8Abs,
      R"((module (func (param v128) (result v128) (i16x8.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
AbsEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.neg",
      SelectionRowId::I16x8Neg,
      R"((module (func (param v128) (result v128) (i16x8.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
NegEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.q15mulr_sat_s",
      SelectionRowId::I16x8Q15mulrSatS,
      R"((module (func (param v128 v128) (result v128) (i16x8.q15mulr_sat_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqrdmulhEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extend_low_i8x16_s",
      SelectionRowId::I16x8ExtendLowI8x16S,
      R"((module (func (param v128) (result v128) (i16x8.extend_low_i8x16_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshllEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.extend_high_i8x16_s",
      SelectionRowId::I16x8ExtendHighI8x16S,
      R"((module (func (param v128) (result v128) (i16x8.extend_high_i8x16_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Sshll2EightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.extend_low_i8x16_u",
      SelectionRowId::I16x8ExtendLowI8x16U,
      R"((module (func (param v128) (result v128) (i16x8.extend_low_i8x16_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshllEightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.extend_high_i8x16_u",
      SelectionRowId::I16x8ExtendHighI8x16U,
      R"((module (func (param v128) (result v128) (i16x8.extend_high_i8x16_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Ushll2EightHalfwords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i16x8.add",
      SelectionRowId::I16x8Add,
      R"((module (func (param v128 v128) (result v128) (i16x8.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
AddEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.add_sat_s",
      SelectionRowId::I16x8AddSatS,
      R"((module (func (param v128 v128) (result v128) (i16x8.add_sat_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqaddEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.add_sat_u",
      SelectionRowId::I16x8AddSatU,
      R"((module (func (param v128 v128) (result v128) (i16x8.add_sat_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UqaddEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.sub",
      SelectionRowId::I16x8Sub,
      R"((module (func (param v128 v128) (result v128) (i16x8.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SubEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.sub_sat_s",
      SelectionRowId::I16x8SubSatS,
      R"((module (func (param v128 v128) (result v128) (i16x8.sub_sat_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqsubEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.sub_sat_u",
      SelectionRowId::I16x8SubSatU,
      R"((module (func (param v128 v128) (result v128) (i16x8.sub_sat_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UqsubEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.mul",
      SelectionRowId::I16x8Mul,
      R"((module (func (param v128 v128) (result v128) (i16x8.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
MulEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.min_s",
      SelectionRowId::I16x8MinS,
      R"((module (func (param v128 v128) (result v128) (i16x8.min_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SminEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.min_u",
      SelectionRowId::I16x8MinU,
      R"((module (func (param v128 v128) (result v128) (i16x8.min_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UminEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.max_s",
      SelectionRowId::I16x8MaxS,
      R"((module (func (param v128 v128) (result v128) (i16x8.max_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmaxEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.max_u",
      SelectionRowId::I16x8MaxU,
      R"((module (func (param v128 v128) (result v128) (i16x8.max_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmaxEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.avgr_u",
      SelectionRowId::I16x8AvgrU,
      R"((module (func (param v128 v128) (result v128) (i16x8.avgr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UrhaddEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extmul_low_i8x16_s",
      SelectionRowId::I16x8ExtmulLowI8x16S,
      R"((module (func (param v128 v128) (result v128) (i16x8.extmul_low_i8x16_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extmul_high_i8x16_s",
      SelectionRowId::I16x8ExtmulHighI8x16S,
      R"((module (func (param v128 v128) (result v128) (i16x8.extmul_high_i8x16_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Smull2EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extmul_low_i8x16_u",
      SelectionRowId::I16x8ExtmulLowI8x16U,
      R"((module (func (param v128 v128) (result v128) (i16x8.extmul_low_i8x16_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmullEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.extmul_high_i8x16_u",
      SelectionRowId::I16x8ExtmulHighI8x16U,
      R"((module (func (param v128 v128) (result v128) (i16x8.extmul_high_i8x16_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Umull2EightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.abs",
      SelectionRowId::I32x4Abs,
      R"((module (func (param v128) (result v128) (i32x4.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
AbsFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.neg",
      SelectionRowId::I32x4Neg,
      R"((module (func (param v128) (result v128) (i32x4.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
NegFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extend_low_i16x8_s",
      SelectionRowId::I32x4ExtendLowI16x8S,
      R"((module (func (param v128) (result v128) (i32x4.extend_low_i16x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshllFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extend_high_i16x8_s",
      SelectionRowId::I32x4ExtendHighI16x8S,
      R"((module (func (param v128) (result v128) (i32x4.extend_high_i16x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Sshll2FourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extend_low_i16x8_u",
      SelectionRowId::I32x4ExtendLowI16x8U,
      R"((module (func (param v128) (result v128) (i32x4.extend_low_i16x8_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshllFourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.extend_high_i16x8_u",
      SelectionRowId::I32x4ExtendHighI16x8U,
      R"((module (func (param v128) (result v128) (i32x4.extend_high_i16x8_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Ushll2FourWords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.add",
      SelectionRowId::I32x4Add,
      R"((module (func (param v128 v128) (result v128) (i32x4.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
AddFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.sub",
      SelectionRowId::I32x4Sub,
      R"((module (func (param v128 v128) (result v128) (i32x4.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SubFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.mul",
      SelectionRowId::I32x4Mul,
      R"((module (func (param v128 v128) (result v128) (i32x4.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
MulFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.min_s",
      SelectionRowId::I32x4MinS,
      R"((module (func (param v128 v128) (result v128) (i32x4.min_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SminFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.min_u",
      SelectionRowId::I32x4MinU,
      R"((module (func (param v128 v128) (result v128) (i32x4.min_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UminFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.max_s",
      SelectionRowId::I32x4MaxS,
      R"((module (func (param v128 v128) (result v128) (i32x4.max_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmaxFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.max_u",
      SelectionRowId::I32x4MaxU,
      R"((module (func (param v128 v128) (result v128) (i32x4.max_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmaxFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.extmul_low_i16x8_s",
      SelectionRowId::I32x4ExtmulLowI16x8S,
      R"((module (func (param v128 v128) (result v128) (i32x4.extmul_low_i16x8_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.extmul_high_i16x8_s",
      SelectionRowId::I32x4ExtmulHighI16x8S,
      R"((module (func (param v128 v128) (result v128) (i32x4.extmul_high_i16x8_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Smull2FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.extmul_low_i16x8_u",
      SelectionRowId::I32x4ExtmulLowI16x8U,
      R"((module (func (param v128 v128) (result v128) (i32x4.extmul_low_i16x8_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmullFourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.extmul_high_i16x8_u",
      SelectionRowId::I32x4ExtmulHighI16x8U,
      R"((module (func (param v128 v128) (result v128) (i32x4.extmul_high_i16x8_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Umull2FourWords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.abs",
      SelectionRowId::I64x2Abs,
      R"((module (func (param v128) (result v128) (i64x2.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
AbsTwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.neg",
      SelectionRowId::I64x2Neg,
      R"((module (func (param v128) (result v128) (i64x2.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
NegTwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.extend_low_i32x4_s",
      SelectionRowId::I64x2ExtendLowI32x4S,
      R"((module (func (param v128) (result v128) (i64x2.extend_low_i32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshllTwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.extend_high_i32x4_s",
      SelectionRowId::I64x2ExtendHighI32x4S,
      R"((module (func (param v128) (result v128) (i64x2.extend_high_i32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Sshll2TwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.extend_low_i32x4_u",
      SelectionRowId::I64x2ExtendLowI32x4U,
      R"((module (func (param v128) (result v128) (i64x2.extend_low_i32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshllTwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.extend_high_i32x4_u",
      SelectionRowId::I64x2ExtendHighI32x4U,
      R"((module (func (param v128) (result v128) (i64x2.extend_high_i32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
Ushll2TwoDoublewords vf1:d vf0:u
B ?3
B ?3
)" },
    { "i64x2.add",
      SelectionRowId::I64x2Add,
      R"((module (func (param v128 v128) (result v128) (i64x2.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
AddTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.sub",
      SelectionRowId::I64x2Sub,
      R"((module (func (param v128 v128) (result v128) (i64x2.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SubTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.eq",
      SelectionRowId::I64x2Eq,
      R"((module (func (param v128 v128) (result v128) (i64x2.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.gt_s",
      SelectionRowId::I64x2GtS,
      R"((module (func (param v128 v128) (result v128) (i64x2.gt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.ge_s",
      SelectionRowId::I64x2GeS,
      R"((module (func (param v128 v128) (result v128) (i64x2.ge_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.extmul_low_i32x4_s",
      SelectionRowId::I64x2ExtmulLowI32x4S,
      R"((module (func (param v128 v128) (result v128) (i64x2.extmul_low_i32x4_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.extmul_high_i32x4_s",
      SelectionRowId::I64x2ExtmulHighI32x4S,
      R"((module (func (param v128 v128) (result v128) (i64x2.extmul_high_i32x4_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Smull2TwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.extmul_low_i32x4_u",
      SelectionRowId::I64x2ExtmulLowI32x4U,
      R"((module (func (param v128 v128) (result v128) (i64x2.extmul_low_i32x4_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
UmullTwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.extmul_high_i32x4_u",
      SelectionRowId::I64x2ExtmulHighI32x4U,
      R"((module (func (param v128 v128) (result v128) (i64x2.extmul_high_i32x4_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Umull2TwoDoublewords vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "i8x16.relaxed_swizzle",
      SelectionRowId::I8x16RelaxedSwizzle,
      R"((module (func (param v128 v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
TblOneRegister vf2:d vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i16x8.relaxed_q15mulr_s",
      SelectionRowId::I16x8RelaxedQ15mulrS,
      R"((module (func (param v128 v128) (result v128) (i16x8.relaxed_q15mulr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqrdmulhEightHalfwords vf2:d vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
});

/// The integer SIMD comparisons of one instruction of their operands exchanged: swapped().
auto const SwappedVectorInstructions = std::to_array<OldCode>({
    { "i8x16.lt_s",
      SelectionRowId::I8x16LtS,
      R"((module (func (param v128 v128) (result v128) (i8x16.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtSixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i8x16.lt_u",
      SelectionRowId::I8x16LtU,
      R"((module (func (param v128 v128) (result v128) (i8x16.lt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiSixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i8x16.le_s",
      SelectionRowId::I8x16LeS,
      R"((module (func (param v128 v128) (result v128) (i8x16.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeSixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i8x16.le_u",
      SelectionRowId::I8x16LeU,
      R"((module (func (param v128 v128) (result v128) (i8x16.le_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsSixteenBytes vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i16x8.lt_s",
      SelectionRowId::I16x8LtS,
      R"((module (func (param v128 v128) (result v128) (i16x8.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtEightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i16x8.lt_u",
      SelectionRowId::I16x8LtU,
      R"((module (func (param v128 v128) (result v128) (i16x8.lt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiEightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i16x8.le_s",
      SelectionRowId::I16x8LeS,
      R"((module (func (param v128 v128) (result v128) (i16x8.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeEightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i16x8.le_u",
      SelectionRowId::I16x8LeU,
      R"((module (func (param v128 v128) (result v128) (i16x8.le_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsEightHalfwords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i32x4.lt_s",
      SelectionRowId::I32x4LtS,
      R"((module (func (param v128 v128) (result v128) (i32x4.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtFourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i32x4.lt_u",
      SelectionRowId::I32x4LtU,
      R"((module (func (param v128 v128) (result v128) (i32x4.lt_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhiFourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i32x4.le_s",
      SelectionRowId::I32x4LeS,
      R"((module (func (param v128 v128) (result v128) (i32x4.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeFourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i32x4.le_u",
      SelectionRowId::I32x4LeU,
      R"((module (func (param v128 v128) (result v128) (i32x4.le_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmhsFourWords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i64x2.lt_s",
      SelectionRowId::I64x2LtS,
      R"((module (func (param v128 v128) (result v128) (i64x2.lt_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgtTwoDoublewords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "i64x2.le_s",
      SelectionRowId::I64x2LeS,
      R"((module (func (param v128 v128) (result v128) (i64x2.le_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmgeTwoDoublewords vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
});

/// The vector shifts by a constant count: 0, a count within the lane, the lane's bits (0 again) and one more.
auto const VectorShiftImmediates = std::to_array<OldCode>({
    { "i8x16.shl 0",
      SelectionRowId::I8x16ShlImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shl (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shl 3",
      SelectionRowId::I8x16ShlImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shl (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i8x16.shl 8",
      SelectionRowId::I8x16ShlImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shl (local.get 0) (i32.const 8)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shl 9",
      SelectionRowId::I8x16ShlImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shl (local.get 0) (i32.const 9)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i8x16.shr_s 0",
      SelectionRowId::I8x16ShrSImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_s (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shr_s 3",
      SelectionRowId::I8x16ShrSImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_s (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrSixteenBytes vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i8x16.shr_s 8",
      SelectionRowId::I8x16ShrSImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_s (local.get 0) (i32.const 8)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shr_s 9",
      SelectionRowId::I8x16ShrSImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_s (local.get 0) (i32.const 9)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrSixteenBytes vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i8x16.shr_u 0",
      SelectionRowId::I8x16ShrUImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_u (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shr_u 3",
      SelectionRowId::I8x16ShrUImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_u (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrSixteenBytes vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i8x16.shr_u 8",
      SelectionRowId::I8x16ShrUImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_u (local.get 0) (i32.const 8)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlSixteenBytes vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.shr_u 9",
      SelectionRowId::I8x16ShrUImmediate,
      R"((module (func (param v128) (result v128) (i8x16.shr_u (local.get 0) (i32.const 9)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrSixteenBytes vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i16x8.shl 0",
      SelectionRowId::I16x8ShlImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shl (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shl 3",
      SelectionRowId::I16x8ShlImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shl (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i16x8.shl 16",
      SelectionRowId::I16x8ShlImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shl (local.get 0) (i32.const 16)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shl 17",
      SelectionRowId::I16x8ShlImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shl (local.get 0) (i32.const 17)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i16x8.shr_s 0",
      SelectionRowId::I16x8ShrSImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_s (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shr_s 3",
      SelectionRowId::I16x8ShrSImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_s (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrEightHalfwords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i16x8.shr_s 16",
      SelectionRowId::I16x8ShrSImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_s (local.get 0) (i32.const 16)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shr_s 17",
      SelectionRowId::I16x8ShrSImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_s (local.get 0) (i32.const 17)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrEightHalfwords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i16x8.shr_u 0",
      SelectionRowId::I16x8ShrUImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_u (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shr_u 3",
      SelectionRowId::I16x8ShrUImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_u (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrEightHalfwords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i16x8.shr_u 16",
      SelectionRowId::I16x8ShrUImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_u (local.get 0) (i32.const 16)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlEightHalfwords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i16x8.shr_u 17",
      SelectionRowId::I16x8ShrUImmediate,
      R"((module (func (param v128) (result v128) (i16x8.shr_u (local.get 0) (i32.const 17)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrEightHalfwords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i32x4.shl 0",
      SelectionRowId::I32x4ShlImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shl (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shl 3",
      SelectionRowId::I32x4ShlImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shl (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i32x4.shl 32",
      SelectionRowId::I32x4ShlImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shl (local.get 0) (i32.const 32)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shl 33",
      SelectionRowId::I32x4ShlImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shl (local.get 0) (i32.const 33)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i32x4.shr_s 0",
      SelectionRowId::I32x4ShrSImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_s (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shr_s 3",
      SelectionRowId::I32x4ShrSImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_s (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrFourWords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i32x4.shr_s 32",
      SelectionRowId::I32x4ShrSImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_s (local.get 0) (i32.const 32)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shr_s 33",
      SelectionRowId::I32x4ShrSImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_s (local.get 0) (i32.const 33)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrFourWords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i32x4.shr_u 0",
      SelectionRowId::I32x4ShrUImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_u (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shr_u 3",
      SelectionRowId::I32x4ShrUImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_u (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrFourWords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i32x4.shr_u 32",
      SelectionRowId::I32x4ShrUImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_u (local.get 0) (i32.const 32)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i32x4.shr_u 33",
      SelectionRowId::I32x4ShrUImmediate,
      R"((module (func (param v128) (result v128) (i32x4.shr_u (local.get 0) (i32.const 33)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrFourWords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i64x2.shl 0",
      SelectionRowId::I64x2ShlImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shl (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shl 3",
      SelectionRowId::I64x2ShlImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shl (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i64x2.shl 64",
      SelectionRowId::I64x2ShlImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shl (local.get 0) (i32.const 64)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shl 65",
      SelectionRowId::I64x2ShlImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shl (local.get 0) (i32.const 65)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i64x2.shr_s 0",
      SelectionRowId::I64x2ShrSImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_s (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shr_s 3",
      SelectionRowId::I64x2ShrSImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_s (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrTwoDoublewords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i64x2.shr_s 64",
      SelectionRowId::I64x2ShrSImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_s (local.get 0) (i32.const 64)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shr_s 65",
      SelectionRowId::I64x2ShrSImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_s (local.get 0) (i32.const 65)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrTwoDoublewords vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i64x2.shr_u 0",
      SelectionRowId::I64x2ShrUImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_u (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shr_u 3",
      SelectionRowId::I64x2ShrUImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_u (local.get 0) (i32.const 3)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrTwoDoublewords vf1:d vf0:u #3
B ?3
B ?3
)" },
    { "i64x2.shr_u 64",
      SelectionRowId::I64x2ShrUImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_u (local.get 0) (i32.const 64)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ShlTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i64x2.shr_u 65",
      SelectionRowId::I64x2ShrUImmediate,
      R"((module (func (param v128) (result v128) (i64x2.shr_u (local.get 0) (i32.const 65)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrTwoDoublewords vf1:d vf0:u #1
B ?3
B ?3
)" },
});

/// Every selection row of a vector sequence (VectorSequences.def's, folded into StepRows.def).
auto const VectorSequenceRows = std::to_array<OldCode>({
    { "f32x4.fused_multiply_add",
      SelectionRowId::FusedMultiplyAddF32x4,
      R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
FmlaFourSingles vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.fused_negated_multiply_add",
      SelectionRowId::FusedNegatedMultiplyAddF32x4,
      R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
FmlsFourSingles vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.fused_multiply_add",
      SelectionRowId::FusedMultiplyAddF64x2,
      R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
FmlaTwoDoubles vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.fused_negated_multiply_add",
      SelectionRowId::FusedNegatedMultiplyAddF64x2,
      R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
FmlsTwoDoubles vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f64x2_s_zero_production",
      SelectionRowId::I32x4RelaxedTruncF64x2SZeroProduction,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f64x2_s_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsTwoDoubles vf1:d vf0:u
SqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f64x2_u_zero_production",
      SelectionRowId::I32x4RelaxedTruncF64x2UZeroProduction,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f64x2_u_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuTwoDoubles vf1:d vf0:u
UqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)" },
    { "i8x16.relaxed_laneselect_production",
      SelectionRowId::I8x16RelaxedLaneselectProduction,
      R"((module (func (param v128 v128 v128) (result v128) (i8x16.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.relaxed_laneselect_production",
      SelectionRowId::I16x8RelaxedLaneselectProduction,
      R"((module (func (param v128 v128 v128) (result v128) (i16x8.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_laneselect_production",
      SelectionRowId::I32x4RelaxedLaneselectProduction,
      R"((module (func (param v128 v128 v128) (result v128) (i32x4.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "i64x2.relaxed_laneselect_production",
      SelectionRowId::I64x2RelaxedLaneselectProduction,
      R"((module (func (param v128 v128 v128) (result v128) (i64x2.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "i16x8.relaxed_dot_i8x16_i7x16_s_production",
      SelectionRowId::I16x8RelaxedDotI8x16I7x16SProduction,
      R"((module (func (param v128 v128) (result v128) (i16x8.relaxed_dot_i8x16_i7x16_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullEightHalfwords vf2:d vf0:u vf1:u
Smull2EightHalfwords vf3:d vf0:u vf1:u
Uzp1EightHalfwords vf4:d vf2:u vf3:u
Uzp2EightHalfwords vf5:d vf2:u vf3:u
SqaddEightHalfwords vf6:d vf4:u vf5:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_dot_i8x16_i7x16_add_s_production",
      SelectionRowId::I32x4RelaxedDotI8x16I7x16AddSProduction,
      R"((module (func (param v128 v128 v128) (result v128) (i32x4.relaxed_dot_i8x16_i7x16_add_s (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
SmullEightHalfwords vf3:d vf0:u vf1:u
Smull2EightHalfwords vf4:d vf0:u vf1:u
Uzp1EightHalfwords vf5:d vf3:u vf4:u
Uzp2EightHalfwords vf6:d vf3:u vf4:u
SqaddEightHalfwords vf7:d vf5:u vf6:u
SaddlpFourWords vf8:d vf7:u
AddFourWords vf9:d vf8:u vf2:u
B ?3
B ?3
)" },
    { "f32x4.splat",
      SelectionRowId::F32x4Splat,
      R"((module (func (param f32) (result v128) (f32x4.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
DupElementFourWords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "f64x2.splat",
      SelectionRowId::F64x2Splat,
      R"((module (func (param f64) (result v128) (f64x2.splat (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
DupElementTwoDoublewords vf1:d vf0:u #0
B ?3
B ?3
)" },
    { "i8x16.ne",
      SelectionRowId::I8x16Ne,
      R"((module (func (param v128 v128) (result v128) (i8x16.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqSixteenBytes vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "i16x8.ne",
      SelectionRowId::I16x8Ne,
      R"((module (func (param v128 v128) (result v128) (i16x8.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqEightHalfwords vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "i32x4.ne",
      SelectionRowId::I32x4Ne,
      R"((module (func (param v128 v128) (result v128) (i32x4.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqFourWords vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "f32x4.ne",
      SelectionRowId::F32x4Ne,
      R"((module (func (param v128 v128) (result v128) (f32x4.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmeqFourSingles vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "f64x2.ne",
      SelectionRowId::F64x2Ne,
      R"((module (func (param v128 v128) (result v128) (f64x2.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmeqTwoDoubles vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "v128.bitselect",
      SelectionRowId::V128Bitselect,
      R"((module (func (param v128 v128 v128) (result v128) (v128.bitselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)" },
    { "v128.any_true",
      SelectionRowId::V128AnyTrue,
      R"((module (func (param v128) (result i32) (v128.any_true (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UmaxvFourWords vf1:d vf0:u
FmovWS vg2:d vf1:u
SubsImmediateW pg32:d vg2:u #0 #0
CsincW vg3:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i8x16.all_true",
      SelectionRowId::I8x16AllTrue,
      R"((module (func (param v128) (result i32) (i8x16.all_true (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UminvSixteenBytes vf1:d vf0:u
FmovWS vg2:d vf1:u
SubsImmediateW pg32:d vg2:u #0 #0
CsincW vg3:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i8x16.bitmask",
      SelectionRowId::I8x16Bitmask,
      R"((module (func (param v128) (result i32) (i8x16.bitmask (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrSixteenBytes vf1:d vf0:u #7
MoveConstant vg2:d #-9205322385119247871 #1
DupGeneralTwoDoublewords vf3:d vg2:u
AndSixteenBytes vf4:d vf1:u vf3:u
ExtSixteenBytes vf5:d vf4:u vf4:u #8
Zip1SixteenBytes vf6:d vf4:u vf5:u
AddvEightHalfwords vf7:d vf6:u
FmovWS vg8:d vf7:u
B ?3
B ?3
)" },
    { "i8x16.narrow_i16x8_s",
      SelectionRowId::I8x16NarrowI16x8S,
      R"((module (func (param v128 v128) (result v128) (i8x16.narrow_i16x8_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqxtnEightBytes vf2:d vf0:u
Sqxtn2SixteenBytes vf2:ud vf1:u
B ?3
B ?3
)" },
    { "i8x16.narrow_i16x8_u",
      SelectionRowId::I8x16NarrowI16x8U,
      R"((module (func (param v128 v128) (result v128) (i8x16.narrow_i16x8_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqxtunEightBytes vf2:d vf0:u
Sqxtun2SixteenBytes vf2:ud vf1:u
B ?3
B ?3
)" },
    { "i8x16.shl",
      SelectionRowId::I8x16Shl,
      R"((module (func (param v128 i32) (result v128) (i8x16.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #7
DupGeneralSixteenBytes vf3:d vg2:u
UshlSixteenBytes vf4:d vf0:u vf3:u
B ?3
B ?3
)" },
    { "i8x16.shr_s",
      SelectionRowId::I8x16ShrS,
      R"((module (func (param v128 i32) (result v128) (i8x16.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #7
SubW vg3:d pg32:u vg2:u
DupGeneralSixteenBytes vf4:d vg3:u
SshlSixteenBytes vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i8x16.shr_u",
      SelectionRowId::I8x16ShrU,
      R"((module (func (param v128 i32) (result v128) (i8x16.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #7
SubW vg3:d pg32:u vg2:u
DupGeneralSixteenBytes vf4:d vg3:u
UshlSixteenBytes vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i16x8.all_true",
      SelectionRowId::I16x8AllTrue,
      R"((module (func (param v128) (result i32) (i16x8.all_true (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UminvEightHalfwords vf1:d vf0:u
FmovWS vg2:d vf1:u
SubsImmediateW pg32:d vg2:u #0 #0
CsincW vg3:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i16x8.bitmask",
      SelectionRowId::I16x8Bitmask,
      R"((module (func (param v128) (result i32) (i16x8.bitmask (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrEightHalfwords vf1:d vf0:u #15
MoveConstant vg2:d #2251816993685505 #1
MoveConstant vg3:d #36029071898968080 #1
DupGeneralTwoDoublewords vf4:d vg2:u
InsGeneralDoubleword vf4:ud #1 vg3:u
AndSixteenBytes vf5:d vf1:u vf4:u
AddvEightHalfwords vf6:d vf5:u
FmovWS vg7:d vf6:u
B ?3
B ?3
)" },
    { "i16x8.narrow_i32x4_s",
      SelectionRowId::I16x8NarrowI32x4S,
      R"((module (func (param v128 v128) (result v128) (i16x8.narrow_i32x4_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqxtnFourHalfwords vf2:d vf0:u
Sqxtn2EightHalfwords vf2:ud vf1:u
B ?3
B ?3
)" },
    { "i16x8.narrow_i32x4_u",
      SelectionRowId::I16x8NarrowI32x4U,
      R"((module (func (param v128 v128) (result v128) (i16x8.narrow_i32x4_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SqxtunFourHalfwords vf2:d vf0:u
Sqxtun2EightHalfwords vf2:ud vf1:u
B ?3
B ?3
)" },
    { "i16x8.shl",
      SelectionRowId::I16x8Shl,
      R"((module (func (param v128 i32) (result v128) (i16x8.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #15
DupGeneralEightHalfwords vf3:d vg2:u
UshlEightHalfwords vf4:d vf0:u vf3:u
B ?3
B ?3
)" },
    { "i16x8.shr_s",
      SelectionRowId::I16x8ShrS,
      R"((module (func (param v128 i32) (result v128) (i16x8.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #15
SubW vg3:d pg32:u vg2:u
DupGeneralEightHalfwords vf4:d vg3:u
SshlEightHalfwords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i16x8.shr_u",
      SelectionRowId::I16x8ShrU,
      R"((module (func (param v128 i32) (result v128) (i16x8.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #15
SubW vg3:d pg32:u vg2:u
DupGeneralEightHalfwords vf4:d vg3:u
UshlEightHalfwords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i32x4.all_true",
      SelectionRowId::I32x4AllTrue,
      R"((module (func (param v128) (result i32) (i32x4.all_true (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UminvFourWords vf1:d vf0:u
FmovWS vg2:d vf1:u
SubsImmediateW pg32:d vg2:u #0 #0
CsincW vg3:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "i32x4.bitmask",
      SelectionRowId::I32x4Bitmask,
      R"((module (func (param v128) (result i32) (i32x4.bitmask (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshrFourWords vf1:d vf0:u #31
MoveConstant vg2:d #8589934593 #1
MoveConstant vg3:d #34359738372 #1
DupGeneralTwoDoublewords vf4:d vg2:u
InsGeneralDoubleword vf4:ud #1 vg3:u
AndSixteenBytes vf5:d vf1:u vf4:u
AddvFourWords vf6:d vf5:u
FmovWS vg7:d vf6:u
B ?3
B ?3
)" },
    { "i32x4.shl",
      SelectionRowId::I32x4Shl,
      R"((module (func (param v128 i32) (result v128) (i32x4.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #31
DupGeneralFourWords vf3:d vg2:u
UshlFourWords vf4:d vf0:u vf3:u
B ?3
B ?3
)" },
    { "i32x4.shr_s",
      SelectionRowId::I32x4ShrS,
      R"((module (func (param v128 i32) (result v128) (i32x4.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #31
SubW vg3:d pg32:u vg2:u
DupGeneralFourWords vf4:d vg3:u
SshlFourWords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i32x4.shr_u",
      SelectionRowId::I32x4ShrU,
      R"((module (func (param v128 i32) (result v128) (i32x4.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #31
SubW vg3:d pg32:u vg2:u
DupGeneralFourWords vf4:d vg3:u
UshlFourWords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i32x4.dot_i16x8_s",
      SelectionRowId::I32x4DotI16x8S,
      R"((module (func (param v128 v128) (result v128) (i32x4.dot_i16x8_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullFourWords vf2:d vf0:u vf1:u
Smull2FourWords vf3:d vf0:u vf1:u
AddpFourWords vf4:d vf2:u vf3:u
B ?3
B ?3
)" },
    { "i64x2.all_true",
      SelectionRowId::I64x2AllTrue,
      R"((module (func (param v128) (result i32) (i64x2.all_true (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
CmeqZeroTwoDoublewords vf1:d vf0:u
UmaxvFourWords vf2:d vf1:u
FmovWS vg3:d vf2:u
SubsImmediateW pg32:d vg3:u #0 #0
CsincW vg4:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "i64x2.bitmask",
      SelectionRowId::I64x2Bitmask,
      R"((module (func (param v128) (result i32) (i64x2.bitmask (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshrTwoDoublewords vf1:d vf0:u #63
UmovDoubleword vg2:d vf1:u #0
UmovDoubleword vg3:d vf1:u #1
AddShiftedW vg4:d vg2:u vg3:u #0 #1
B ?3
B ?3
)" },
    { "i64x2.shl",
      SelectionRowId::I64x2Shl,
      R"((module (func (param v128 i32) (result v128) (i64x2.shl (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #63
DupGeneralTwoDoublewords vf3:d vg2:u
UshlTwoDoublewords vf4:d vf0:u vf3:u
B ?3
B ?3
)" },
    { "i64x2.shr_s",
      SelectionRowId::I64x2ShrS,
      R"((module (func (param v128 i32) (result v128) (i64x2.shr_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #63
SubW vg3:d pg32:u vg2:u
DupGeneralTwoDoublewords vf4:d vg3:u
SshlTwoDoublewords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i64x2.shr_u",
      SelectionRowId::I64x2ShrU,
      R"((module (func (param v128 i32) (result v128) (i64x2.shr_u (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateW vg2:d vg1:u #63
SubW vg3:d pg32:u vg2:u
DupGeneralTwoDoublewords vf4:d vg3:u
UshlTwoDoublewords vf5:d vf0:u vf4:u
B ?3
B ?3
)" },
    { "i64x2.mul",
      SelectionRowId::I64x2Mul,
      R"((module (func (param v128 v128) (result v128) (i64x2.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Rev64FourWords vf2:d vf1:u
MulFourWords vf3:d vf2:u vf0:u
XtnTwoWords vf4:d vf0:u
AddpFourWords vf5:d vf3:u vf3:u
XtnTwoWords vf6:d vf1:u
ShllTwoDoublewords vf7:d vf5:u
UmlalTwoDoublewords vf7:ud vf4:u vf6:u
B ?3
B ?3
)" },
    { "i64x2.ne",
      SelectionRowId::I64x2Ne,
      R"((module (func (param v128 v128) (result v128) (i64x2.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
CmeqTwoDoublewords vf2:d vf0:u vf1:u
NotSixteenBytes vf3:d vf2:u
B ?3
B ?3
)" },
    { "f32x4.pmin",
      SelectionRowId::F32x4Pmin,
      R"((module (func (param v128 v128) (result v128) (f32x4.pmin (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtFourSingles vf2:d vf0:u vf1:u
BslSixteenBytes vf2:ud vf1:u vf0:u
B ?3
B ?3
)" },
    { "f32x4.pmax",
      SelectionRowId::F32x4Pmax,
      R"((module (func (param v128 v128) (result v128) (f32x4.pmax (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtFourSingles vf2:d vf1:u vf0:u
BslSixteenBytes vf2:ud vf1:u vf0:u
B ?3
B ?3
)" },
    { "f64x2.pmin",
      SelectionRowId::F64x2Pmin,
      R"((module (func (param v128 v128) (result v128) (f64x2.pmin (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtTwoDoubles vf2:d vf0:u vf1:u
BslSixteenBytes vf2:ud vf1:u vf0:u
B ?3
B ?3
)" },
    { "f64x2.pmax",
      SelectionRowId::F64x2Pmax,
      R"((module (func (param v128 v128) (result v128) (f64x2.pmax (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtTwoDoubles vf2:d vf1:u vf0:u
BslSixteenBytes vf2:ud vf1:u vf0:u
B ?3
B ?3
)" },
    { "i32x4.trunc_sat_f64x2_s_zero",
      SelectionRowId::I32x4TruncSatF64x2SZero,
      R"((module (func (param v128) (result v128) (i32x4.trunc_sat_f64x2_s_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsTwoDoubles vf1:d vf0:u
SqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)" },
    { "i32x4.trunc_sat_f64x2_u_zero",
      SelectionRowId::I32x4TruncSatF64x2UZero,
      R"((module (func (param v128) (result v128) (i32x4.trunc_sat_f64x2_u_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuTwoDoubles vf1:d vf0:u
UqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_s",
      SelectionRowId::F64x2ConvertLowI32x4S,
      R"((module (func (param v128) (result v128) (f64x2.convert_low_i32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SshllTwoDoublewords vf1:d vf0:u
ScvtfTwoDoubles vf2:d vf1:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_u",
      SelectionRowId::F64x2ConvertLowI32x4U,
      R"((module (func (param v128) (result v128) (f64x2.convert_low_i32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UshllTwoDoublewords vf1:d vf0:u
UcvtfTwoDoubles vf2:d vf1:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f64x2_s_zero",
      SelectionRowId::I32x4RelaxedTruncF64x2SZero,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f64x2_s_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsTwoDoubles vf1:d vf0:u
SqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i32x4.relaxed_trunc_f64x2_u_zero",
      SelectionRowId::I32x4RelaxedTruncF64x2UZero,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f64x2_u_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuTwoDoubles vf1:d vf0:u
UqxtnTwoWords vf2:d vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.relaxed_madd",
      SelectionRowId::F32x4RelaxedMadd,
      R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
FmulFourSingles vf3:d vf0:u vf1:u
FaddFourSingles vf4:d vf3:u vf2:u
FcmeqFourSingles vf5:d vf4:u vf4:u
MoveConstant vg6:d #2143289344 #1
DupGeneralFourWords vf7:d vg6:u
BslSixteenBytes vf5:ud vf4:u vf7:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.relaxed_nmadd",
      SelectionRowId::F32x4RelaxedNmadd,
      R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
FmulFourSingles vf3:d vf0:u vf1:u
FsubFourSingles vf4:d vf2:u vf3:u
FcmeqFourSingles vf5:d vf4:u vf4:u
MoveConstant vg6:d #2143289344 #1
DupGeneralFourWords vf7:d vg6:u
BslSixteenBytes vf5:ud vf4:u vf7:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.relaxed_madd",
      SelectionRowId::F64x2RelaxedMadd,
      R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
FmulTwoDoubles vf3:d vf0:u vf1:u
FaddTwoDoubles vf4:d vf3:u vf2:u
FcmeqTwoDoubles vf5:d vf4:u vf4:u
MoveConstant vg6:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf7:d vg6:u
BslSixteenBytes vf5:ud vf4:u vf7:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.relaxed_nmadd",
      SelectionRowId::F64x2RelaxedNmadd,
      R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
FmulTwoDoubles vf3:d vf0:u vf1:u
FsubTwoDoubles vf4:d vf2:u vf3:u
FcmeqTwoDoubles vf5:d vf4:u vf4:u
MoveConstant vg6:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf7:d vg6:u
BslSixteenBytes vf5:ud vf4:u vf7:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i8x16.relaxed_laneselect",
      SelectionRowId::I8x16RelaxedLaneselect,
      R"((module (func (param v128 v128 v128) (result v128) (i8x16.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i16x8.relaxed_laneselect",
      SelectionRowId::I16x8RelaxedLaneselect,
      R"((module (func (param v128 v128 v128) (result v128) (i16x8.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i32x4.relaxed_laneselect",
      SelectionRowId::I32x4RelaxedLaneselect,
      R"((module (func (param v128 v128 v128) (result v128) (i32x4.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i64x2.relaxed_laneselect",
      SelectionRowId::I64x2RelaxedLaneselect,
      R"((module (func (param v128 v128 v128) (result v128) (i64x2.relaxed_laneselect (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
OrrSixteenBytes vf3:d vf2:u vf2:u
BslSixteenBytes vf3:ud vf0:u vf1:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i16x8.relaxed_dot_i8x16_i7x16_s",
      SelectionRowId::I16x8RelaxedDotI8x16I7x16S,
      R"((module (func (param v128 v128) (result v128) (i16x8.relaxed_dot_i8x16_i7x16_s (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
SmullEightHalfwords vf2:d vf0:u vf1:u
Smull2EightHalfwords vf3:d vf0:u vf1:u
Uzp1EightHalfwords vf4:d vf2:u vf3:u
Uzp2EightHalfwords vf5:d vf2:u vf3:u
SqaddEightHalfwords vf6:d vf4:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i32x4.relaxed_dot_i8x16_i7x16_add_s",
      SelectionRowId::I32x4RelaxedDotI8x16I7x16AddS,
      R"((module (func (param v128 v128 v128) (result v128) (i32x4.relaxed_dot_i8x16_i7x16_add_s (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
OrrSixteenBytes vf2:d pf2:u pf2:u
B ?3
SmullEightHalfwords vf3:d vf0:u vf1:u
Smull2EightHalfwords vf4:d vf0:u vf1:u
Uzp1EightHalfwords vf5:d vf3:u vf4:u
Uzp2EightHalfwords vf6:d vf3:u vf4:u
SqaddEightHalfwords vf7:d vf5:u vf6:u
SaddlpFourWords vf8:d vf7:u
AddFourWords vf9:d vf8:u vf2:u
B ?3
B ?3
)",
      &deterministicOptions },
});

/// v128.const, the lanes' extract and replace, and the vector loads and lane accesses, explicit and by guard
/// pages.
auto const VectorSpecials = std::to_array<OldCode>({
    { "v128.const movi",
      SelectionRowId::V128Const,
      R"((module (func (result v128) (v128.const i8x16 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1))))",
      R"(Entry #0 #0 #0
B ?3
VectorModifiedImmediate vf0:d #72340172838076673
B ?3
B ?3
)" },
    { "v128.const zero",
      SelectionRowId::V128Const,
      R"((module (func (result v128) (v128.const i64x2 0 0))))",
      R"(Entry #0 #0 #0
B ?3
VectorModifiedImmediate vf0:d #0
B ?3
B ?3
)" },
    { "v128.const pool",
      SelectionRowId::V128Const,
      R"((module (func (result v128) (v128.const i32x4 1 2 3 4))))",
      R"(Entry #0 #0 #0
B ?3
LoadVectorConstant vf0:d #8589934593 #17179869187
B ?3
B ?3
)" },
    { "v128.const halves differ",
      SelectionRowId::V128Const,
      R"((module (func (result v128) (v128.const i64x2 0 -1))))",
      R"(Entry #0 #0 #0
B ?3
LoadVectorConstant vf0:d #0 #-1
B ?3
B ?3
)" },
    { "i8x16.extract_lane_s 3",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i32) (i8x16.extract_lane_s 3 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SmovWByte vg1:d vf0:u #3
B ?3
B ?3
)" },
    { "i8x16.extract_lane_u 15",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i32) (i8x16.extract_lane_u 15 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UmovByte vg1:d vf0:u #15
B ?3
B ?3
)" },
    { "i16x8.extract_lane_s 2",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i32) (i16x8.extract_lane_s 2 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
SmovWHalfword vg1:d vf0:u #2
B ?3
B ?3
)" },
    { "i16x8.extract_lane_u 7",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i32) (i16x8.extract_lane_u 7 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UmovHalfword vg1:d vf0:u #7
B ?3
B ?3
)" },
    { "i32x4.extract_lane 3",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i32) (i32x4.extract_lane 3 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UmovWord vg1:d vf0:u #3
B ?3
B ?3
)" },
    { "i64x2.extract_lane 1",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result i64) (i64x2.extract_lane 1 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UmovDoubleword vg1:d vf0:u #1
B ?3
B ?3
)" },
    { "f32x4.extract_lane 2",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result f32) (f32x4.extract_lane 2 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
DupScalarWord vf1:d vf0:u #2
B ?3
B ?3
)" },
    { "f64x2.extract_lane 1",
      SelectionRowId::ExtractLane,
      R"((module (func (param v128) (result f64) (f64x2.extract_lane 1 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
DupScalarDoubleword vf1:d vf0:u #1
B ?3
B ?3
)" },
    { "i8x16.replace_lane 5",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 i32) (result v128) (i8x16.replace_lane 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsGeneralByte vf2:ud #5 vg1:u
B ?3
B ?3
)" },
    { "i16x8.replace_lane 6",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 i32) (result v128) (i16x8.replace_lane 6 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsGeneralHalfword vf2:ud #6 vg1:u
B ?3
B ?3
)" },
    { "i32x4.replace_lane 2",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 i32) (result v128) (i32x4.replace_lane 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsGeneralWord vf2:ud #2 vg1:u
B ?3
B ?3
)" },
    { "i64x2.replace_lane 1",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 i64) (result v128) (i64x2.replace_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrX vg1:d pg32:u pg0:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsGeneralDoubleword vf2:ud #1 vg1:u
B ?3
B ?3
)" },
    { "f32x4.replace_lane 3",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 f32) (result v128) (f32x4.replace_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsElementWord vf2:ud #3 vf1:u #0
B ?3
B ?3
)" },
    { "f64x2.replace_lane 0",
      SelectionRowId::ReplaceLane,
      R"((module (func (param v128 f64) (result v128) (f64x2.replace_lane 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
OrrSixteenBytes vf2:d vf0:u vf0:u
InsElementDoubleword vf2:ud #0 vf1:u #0
B ?3
B ?3
)" },
    { "v128.load offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #32 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurQ vf7:d [vg6,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load8_splat offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #1 #0
Ld1rSixteenBytes vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_splat offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #18 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #2 #0
Ld1rEightHalfwords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_splat offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #20 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #4 #0
Ld1rFourWords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_splat offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #8 #0
Ld1rTwoDoublewords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_zero offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #20 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurS vf7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "v128.load64_zero offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "v128.load8x8_s offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_u offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_s offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_u offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_s offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_u offset=16",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8_lane 1",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #9 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneByte vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_lane 1",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #10 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneHalfword vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_lane 1",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #12 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneWord vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #16 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneDoubleword vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 1",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #9 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
St1LaneByte vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store16_lane 1",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #10 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
St1LaneHalfword vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store32_lane 1",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #12 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
St1LaneWord vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #16 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
St1LaneDoubleword vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurQ vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load8_splat offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
Ld1rSixteenBytes vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load16_splat offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
Ld1rEightHalfwords vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load32_splat offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
Ld1rFourWords vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load64_splat offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
Ld1rTwoDoublewords vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load32_zero offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurS vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load64_zero offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg2:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load8x8_s offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load8x8_u offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
UshllEightHalfwords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load16x4_s offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
SshllFourWords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load16x4_u offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
UshllFourWords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load32x2_s offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
SshllTwoDoublewords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load32x2_u offset=16 Guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u offset=16 (local.get 0)))))",
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddExtendedX vg5:d vg2:u vg0:u #2
AddImmediateX vg6:d vg5:u #16 #0
LdurD vf4:d [vg6,-,s1,x0,f1,c-,0]
UshllTwoDoublewords vf3:d vf4:u
Return #0 #0 vf3:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load8_lane 1 Guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneByte vf6:ud #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf6:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load16_lane 1 Guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneHalfword vf6:ud #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf6:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load32_lane 1 Guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneWord vf6:ud #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf6:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.load64_lane 1 Guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneDoubleword vf6:ud #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 vf6:u #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.store8_lane 1 Guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
St1LaneByte vf1:u #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.store16_lane 1 Guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
St1LaneHalfword vf1:u #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.store32_lane 1 Guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
St1LaneWord vf1:u #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
    { "v128.store64_lane 1 Guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=8 1 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
St1LaneDoubleword vf1:u #1 [vg5,-,s1,x0,f1,c-,0]
Return #0 #0 #0 #0
)",
      &guardPageOptions<uint64_t { 4 } << 30, SpectreGuard::Disabled> },
});

/// The scalar float rows of one instruction of their operands: arithmetic, conversions, reinterpretations
/// and the saturating truncations (of(Unary), of(Binary)).
auto const ScalarFloatInstructions = std::to_array<OldCode>({
    { "f32.abs",
      SelectionRowId::F32Abs,
      R"((module (func (param f32) (result f32) (f32.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FabsS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.neg",
      SelectionRowId::F32Neg,
      R"((module (func (param f32) (result f32) (f32.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FnegS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.ceil",
      SelectionRowId::F32Ceil,
      R"((module (func (param f32) (result f32) (f32.ceil (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintpS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.floor",
      SelectionRowId::F32Floor,
      R"((module (func (param f32) (result f32) (f32.floor (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintmS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.trunc",
      SelectionRowId::F32Trunc,
      R"((module (func (param f32) (result f32) (f32.trunc (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintzS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.nearest",
      SelectionRowId::F32Nearest,
      R"((module (func (param f32) (result f32) (f32.nearest (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintnS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.sqrt",
      SelectionRowId::F32Sqrt,
      R"((module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FsqrtS vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32.add",
      SelectionRowId::F32Add,
      R"((module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FaddS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.sub",
      SelectionRowId::F32Sub,
      R"((module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FsubS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.mul",
      SelectionRowId::F32Mul,
      R"((module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmulS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.div",
      SelectionRowId::F32Div,
      R"((module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FdivS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.min",
      SelectionRowId::F32Min,
      R"((module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FminS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.max",
      SelectionRowId::F32Max,
      R"((module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmaxS vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.abs",
      SelectionRowId::F64Abs,
      R"((module (func (param f64) (result f64) (f64.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FabsD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.neg",
      SelectionRowId::F64Neg,
      R"((module (func (param f64) (result f64) (f64.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FnegD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.ceil",
      SelectionRowId::F64Ceil,
      R"((module (func (param f64) (result f64) (f64.ceil (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintpD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.floor",
      SelectionRowId::F64Floor,
      R"((module (func (param f64) (result f64) (f64.floor (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintmD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.trunc",
      SelectionRowId::F64Trunc,
      R"((module (func (param f64) (result f64) (f64.trunc (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintzD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.nearest",
      SelectionRowId::F64Nearest,
      R"((module (func (param f64) (result f64) (f64.nearest (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FrintnD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.sqrt",
      SelectionRowId::F64Sqrt,
      R"((module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FsqrtD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.add",
      SelectionRowId::F64Add,
      R"((module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FaddD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.sub",
      SelectionRowId::F64Sub,
      R"((module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FsubD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.mul",
      SelectionRowId::F64Mul,
      R"((module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmulD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.div",
      SelectionRowId::F64Div,
      R"((module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FdivD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.min",
      SelectionRowId::F64Min,
      R"((module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FminD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64.max",
      SelectionRowId::F64Max,
      R"((module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmaxD vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32.convert_i32_s",
      SelectionRowId::F32ConvertI32S,
      R"((module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ScvtfSW vf1:d vg0:u
B ?3
B ?3
)" },
    { "f32.convert_i32_u",
      SelectionRowId::F32ConvertI32U,
      R"((module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UcvtfSW vf1:d vg0:u
B ?3
B ?3
)" },
    { "f32.convert_i64_s",
      SelectionRowId::F32ConvertI64S,
      R"((module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ScvtfSX vf1:d vg0:u
B ?3
B ?3
)" },
    { "f32.convert_i64_u",
      SelectionRowId::F32ConvertI64U,
      R"((module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UcvtfSX vf1:d vg0:u
B ?3
B ?3
)" },
    { "f64.convert_i32_s",
      SelectionRowId::F64ConvertI32S,
      R"((module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ScvtfDW vf1:d vg0:u
B ?3
B ?3
)" },
    { "f64.convert_i32_u",
      SelectionRowId::F64ConvertI32U,
      R"((module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UcvtfDW vf1:d vg0:u
B ?3
B ?3
)" },
    { "f64.convert_i64_s",
      SelectionRowId::F64ConvertI64S,
      R"((module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
ScvtfDX vf1:d vg0:u
B ?3
B ?3
)" },
    { "f64.convert_i64_u",
      SelectionRowId::F64ConvertI64U,
      R"((module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UcvtfDX vf1:d vg0:u
B ?3
B ?3
)" },
    { "f32.demote_f64",
      SelectionRowId::F32DemoteF64,
      R"((module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtSD vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64.promote_f32",
      SelectionRowId::F64PromoteF32,
      R"((module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtDS vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32.reinterpret_f32",
      SelectionRowId::I32ReinterpretF32,
      R"((module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FmovWS vg1:d vf0:u
B ?3
B ?3
)" },
    { "i64.reinterpret_f64",
      SelectionRowId::I64ReinterpretF64,
      R"((module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FmovXD vg1:d vf0:u
B ?3
B ?3
)" },
    { "f32.reinterpret_i32",
      SelectionRowId::F32ReinterpretI32,
      R"((module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
FmovSW vf1:d vg0:u
B ?3
B ?3
)" },
    { "f64.reinterpret_i64",
      SelectionRowId::F64ReinterpretI64,
      R"((module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
FmovDX vf1:d vg0:u
B ?3
B ?3
)" },
    { "i32.trunc_sat_f32_s",
      SelectionRowId::I32TruncSatF32S,
      R"((module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzsWS vg1:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_sat_f32_u",
      SelectionRowId::I32TruncSatF32U,
      R"((module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzuWS vg1:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_sat_f64_s",
      SelectionRowId::I32TruncSatF64S,
      R"((module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzsWD vg1:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_sat_f64_u",
      SelectionRowId::I32TruncSatF64U,
      R"((module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzuWD vg1:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_sat_f32_s",
      SelectionRowId::I64TruncSatF32S,
      R"((module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzsXS vg1:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_sat_f32_u",
      SelectionRowId::I64TruncSatF32U,
      R"((module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzuXS vg1:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_sat_f64_s",
      SelectionRowId::I64TruncSatF64S,
      R"((module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzsXD vg1:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_sat_f64_u",
      SelectionRowId::I64TruncSatF64U,
      R"((module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcvtzuXD vg1:d vf0:u
B ?3
B ?3
)" },
});

/// The trapping truncations: NaN, then each bound, trapped, then the conversion (of(TruncateChecked)).
auto const CheckedTruncations = std::to_array<OldCode>({
    { "i32.trunc_f32_s",
      SelectionRowId::I32TruncF32S,
      R"((module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpS vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
MoveConstant vg3:d #3472883713 #0
FmovSW vf2:d vg3:u
MoveConstant vg5:d #1325400064 #0
FmovSW vf4:d vg5:u
FcmpS vf0:u vf2:u
CsincW vg6:d pg32:u pg32:u #13
FcmpS vf0:u vf4:u
CsincW vg7:d pg32:u pg32:u #5
AndW vg8:d vg6:u vg7:u
SubsImmediateW pg32:d vg8:u #0 #0
TrapIf #0 #2
FcmpS vf0:u vf0:u
TrapIf #6 #3
MoveConstant vg10:d #3472883713 #0
FmovSW vf9:d vg10:u
FcmpS vf0:u vf9:u
TrapIf #9 #2
MoveConstant vg12:d #1325400064 #0
FmovSW vf11:d vg12:u
FcmpS vf0:u vf11:u
TrapIf #10 #2
FcvtzsWS vg13:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_f32_u",
      SelectionRowId::I32TruncF32U,
      R"((module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpS vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
FmovSImmediate vf2:d #240
MoveConstant vg4:d #1333788672 #0
FmovSW vf3:d vg4:u
FcmpS vf0:u vf2:u
CsincW vg5:d pg32:u pg32:u #13
FcmpS vf0:u vf3:u
CsincW vg6:d pg32:u pg32:u #5
AndW vg7:d vg5:u vg6:u
SubsImmediateW pg32:d vg7:u #0 #0
TrapIf #0 #2
FcmpS vf0:u vf0:u
TrapIf #6 #3
FmovSImmediate vf8:d #240
FcmpS vf0:u vf8:u
TrapIf #9 #2
MoveConstant vg10:d #1333788672 #0
FmovSW vf9:d vg10:u
FcmpS vf0:u vf9:u
TrapIf #10 #2
FcvtzuWS vg11:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_f64_s",
      SelectionRowId::I32TruncF64S,
      R"((module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpD vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
MoveConstant vg3:d #-4476578029604175872 #1
FmovDX vf2:d vg3:u
MoveConstant vg5:d #4746794007248502784 #1
FmovDX vf4:d vg5:u
FcmpD vf0:u vf2:u
CsincW vg6:d pg32:u pg32:u #13
FcmpD vf0:u vf4:u
CsincW vg7:d pg32:u pg32:u #5
AndW vg8:d vg6:u vg7:u
SubsImmediateW pg32:d vg8:u #0 #0
TrapIf #0 #2
FcmpD vf0:u vf0:u
TrapIf #6 #3
MoveConstant vg10:d #-4476578029604175872 #1
FmovDX vf9:d vg10:u
FcmpD vf0:u vf9:u
TrapIf #9 #2
MoveConstant vg12:d #4746794007248502784 #1
FmovDX vf11:d vg12:u
FcmpD vf0:u vf11:u
TrapIf #10 #2
FcvtzsWD vg13:d vf0:u
B ?3
B ?3
)" },
    { "i32.trunc_f64_u",
      SelectionRowId::I32TruncF64U,
      R"((module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpD vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
FmovDImmediate vf2:d #240
MoveConstant vg4:d #4751297606875873280 #1
FmovDX vf3:d vg4:u
FcmpD vf0:u vf2:u
CsincW vg5:d pg32:u pg32:u #13
FcmpD vf0:u vf3:u
CsincW vg6:d pg32:u pg32:u #5
AndW vg7:d vg5:u vg6:u
SubsImmediateW pg32:d vg7:u #0 #0
TrapIf #0 #2
FcmpD vf0:u vf0:u
TrapIf #6 #3
FmovDImmediate vf8:d #240
FcmpD vf0:u vf8:u
TrapIf #9 #2
MoveConstant vg10:d #4751297606875873280 #1
FmovDX vf9:d vg10:u
FcmpD vf0:u vf9:u
TrapIf #10 #2
FcvtzuWD vg11:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_f32_s",
      SelectionRowId::I64TruncF32S,
      R"((module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpS vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
MoveConstant vg3:d #3741319169 #0
FmovSW vf2:d vg3:u
MoveConstant vg5:d #1593835520 #0
FmovSW vf4:d vg5:u
FcmpS vf0:u vf2:u
CsincW vg6:d pg32:u pg32:u #13
FcmpS vf0:u vf4:u
CsincW vg7:d pg32:u pg32:u #5
AndW vg8:d vg6:u vg7:u
SubsImmediateW pg32:d vg8:u #0 #0
TrapIf #0 #2
FcmpS vf0:u vf0:u
TrapIf #6 #3
MoveConstant vg10:d #3741319169 #0
FmovSW vf9:d vg10:u
FcmpS vf0:u vf9:u
TrapIf #9 #2
MoveConstant vg12:d #1593835520 #0
FmovSW vf11:d vg12:u
FcmpS vf0:u vf11:u
TrapIf #10 #2
FcvtzsXS vg13:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_f32_u",
      SelectionRowId::I64TruncF32U,
      R"((module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpS vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
FmovSImmediate vf2:d #240
MoveConstant vg4:d #1602224128 #0
FmovSW vf3:d vg4:u
FcmpS vf0:u vf2:u
CsincW vg5:d pg32:u pg32:u #13
FcmpS vf0:u vf3:u
CsincW vg6:d pg32:u pg32:u #5
AndW vg7:d vg5:u vg6:u
SubsImmediateW pg32:d vg7:u #0 #0
TrapIf #0 #2
FcmpS vf0:u vf0:u
TrapIf #6 #3
FmovSImmediate vf8:d #240
FcmpS vf0:u vf8:u
TrapIf #9 #2
MoveConstant vg10:d #1602224128 #0
FmovSW vf9:d vg10:u
FcmpS vf0:u vf9:u
TrapIf #10 #2
FcvtzuXS vg11:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_f64_s",
      SelectionRowId::I64TruncF64S,
      R"((module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpD vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
MoveConstant vg3:d #-4332462841530417151 #1
FmovDX vf2:d vg3:u
MoveConstant vg5:d #4890909195324358656 #1
FmovDX vf4:d vg5:u
FcmpD vf0:u vf2:u
CsincW vg6:d pg32:u pg32:u #13
FcmpD vf0:u vf4:u
CsincW vg7:d pg32:u pg32:u #5
AndW vg8:d vg6:u vg7:u
SubsImmediateW pg32:d vg8:u #0 #0
TrapIf #0 #2
FcmpD vf0:u vf0:u
TrapIf #6 #3
MoveConstant vg10:d #-4332462841530417151 #1
FmovDX vf9:d vg10:u
FcmpD vf0:u vf9:u
TrapIf #9 #2
MoveConstant vg12:d #4890909195324358656 #1
FmovDX vf11:d vg12:u
FcmpD vf0:u vf11:u
TrapIf #10 #2
FcvtzsXD vg13:d vf0:u
B ?3
B ?3
)" },
    { "i64.trunc_f64_u",
      SelectionRowId::I64TruncF64U,
      R"((module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FcmpD vf0:u vf0:u
CsincW vg1:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg1:u #0 #0
TrapIf #1 #3
FmovDImmediate vf2:d #240
MoveConstant vg4:d #4895412794951729152 #1
FmovDX vf3:d vg4:u
FcmpD vf0:u vf2:u
CsincW vg5:d pg32:u pg32:u #13
FcmpD vf0:u vf3:u
CsincW vg6:d pg32:u pg32:u #5
AndW vg7:d vg5:u vg6:u
SubsImmediateW pg32:d vg7:u #0 #0
TrapIf #0 #2
FcmpD vf0:u vf0:u
TrapIf #6 #3
FmovDImmediate vf8:d #240
FcmpD vf0:u vf8:u
TrapIf #9 #2
MoveConstant vg10:d #4895412794951729152 #1
FmovDX vf9:d vg10:u
FcmpD vf0:u vf9:u
TrapIf #10 #2
FcvtzuXD vg11:d vf0:u
B ?3
B ?3
)" },
});

/// The float comparisons: each row on its own (fcmp, cset), and folded into a branch and a select.
auto const FloatComparisons = std::to_array<OldCode>({
    { "f32.eq",
      SelectionRowId::F32Eq,
      R"((module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "f32.ne",
      SelectionRowId::F32Ne,
      R"((module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "f32.lt",
      SelectionRowId::F32Lt,
      R"((module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #5
B ?3
B ?3
)" },
    { "f32.gt",
      SelectionRowId::F32Gt,
      R"((module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "f32.le",
      SelectionRowId::F32Le,
      R"((module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "f32.ge",
      SelectionRowId::F32Ge,
      R"((module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "f64.eq",
      SelectionRowId::F64Eq,
      R"((module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "f64.ne",
      SelectionRowId::F64Ne,
      R"((module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #0
B ?3
B ?3
)" },
    { "f64.lt",
      SelectionRowId::F64Lt,
      R"((module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #5
B ?3
B ?3
)" },
    { "f64.gt",
      SelectionRowId::F64Gt,
      R"((module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #13
B ?3
B ?3
)" },
    { "f64.le",
      SelectionRowId::F64Le,
      R"((module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #8
B ?3
B ?3
)" },
    { "f64.ge",
      SelectionRowId::F64Ge,
      R"((module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
CsincW vg2:d pg32:u pg32:u #11
B ?3
B ?3
)" },
    { "f32.lt into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f32 f32) (result i32) (if (result i32) (f32.lt (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
BCond #4 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f64.ne into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f64 f64) (result i32) (if (result i32) (f64.ne (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
BCond #1 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f32.eq into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f32 f32) (result i32) (if (result i32) (f32.eq (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
BCond #0 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f64.ge into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f64 f64) (result i32) (if (result i32) (f64.ge (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
BCond #10 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f32.le into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f32 f32) (result i32) (if (result i32) (f32.le (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpS vf0:u vf1:u
BCond #9 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f64.gt into a branch",
      SelectionRowId::BranchFloatCompare,
      R"((module (func (param f64 f64) (result i32) (if (result i32) (f64.gt (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FcmpD vf0:u vf1:u
BCond #12 ?3
B ?3
MoveConstant vg3:d #1 #0
B ?3
MoveConstant vg2:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "f32.lt into a select",
      SelectionRowId::SelectCompare,
      R"((module (func (param f32 f32 i32 i32) (result i32) (select (local.get 2) (local.get 3) (f32.lt (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B ?3
FcmpS vf0:u vf1:u
CselW vg4:d vg2:u vg3:u #4
B ?3
B ?3
)" },
    { "f64.ne into a select",
      SelectionRowId::SelectCompare,
      R"((module (func (param f64 f64 i32 i32) (result i32) (select (local.get 2) (local.get 3) (f64.ne (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
OrrX vg2:d pg32:u pg0:u
OrrX vg3:d pg32:u pg1:u
B ?3
FcmpD vf0:u vf1:u
CselW vg4:d vg2:u vg3:u #1
B ?3
B ?3
)" },
});

/// The float constants: an fmov immediate, +0 from the zero register, and the bits moved (-0, 0.1, a NaN).
auto const FloatConstants = std::to_array<OldCode>({
    { "f32.const 1.0",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const 1.0))))",
      R"(Entry #0 #0 #0
B ?3
FmovSImmediate vf0:d #112
B ?3
B ?3
)" },
    { "f32.const -2.5",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const -2.5))))",
      R"(Entry #0 #0 #0
B ?3
FmovSImmediate vf0:d #132
B ?3
B ?3
)" },
    { "f32.const 0",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const 0.0))))",
      R"(Entry #0 #0 #0
B ?3
FmovSW vf0:d pg32:u
B ?3
B ?3
)" },
    { "f32.const -0",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const -0.0))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #2147483648 #0
FmovSW vf0:d vg1:u
B ?3
B ?3
)" },
    { "f32.const 0.1",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const 0.1))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #1036831949 #0
FmovSW vf0:d vg1:u
B ?3
B ?3
)" },
    { "f32.const nan",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const nan))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #2143289344 #0
FmovSW vf0:d vg1:u
B ?3
B ?3
)" },
    { "f32.const 1e10",
      SelectionRowId::F32Const,
      R"((module (func (result f32) (f32.const 1e10))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #1343554297 #0
FmovSW vf0:d vg1:u
B ?3
B ?3
)" },
    { "f64.const 1.0",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const 1.0))))",
      R"(Entry #0 #0 #0
B ?3
FmovDImmediate vf0:d #112
B ?3
B ?3
)" },
    { "f64.const -2.5",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const -2.5))))",
      R"(Entry #0 #0 #0
B ?3
FmovDImmediate vf0:d #132
B ?3
B ?3
)" },
    { "f64.const 0",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const 0.0))))",
      R"(Entry #0 #0 #0
B ?3
FmovDX vf0:d pg32:u
B ?3
B ?3
)" },
    { "f64.const -0",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const -0.0))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #-9223372036854775808 #1
FmovDX vf0:d vg1:u
B ?3
B ?3
)" },
    { "f64.const 0.1",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const 0.1))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #4591870180066957722 #1
FmovDX vf0:d vg1:u
B ?3
B ?3
)" },
    { "f64.const nan",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const nan))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #9221120237041090560 #1
FmovDX vf0:d vg1:u
B ?3
B ?3
)" },
    { "f64.const 1e10",
      SelectionRowId::F64Const,
      R"((module (func (result f64) (f64.const 1e10))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg1:d #4756540486875873280 #1
FmovDX vf0:d vg1:u
B ?3
B ?3
)" },
});

/// copysign through General registers.
auto const CopySigns = std::to_array<OldCode>({
    { "f32.copysign",
      SelectionRowId::F32Copysign,
      R"((module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmovWS vg2:d vf0:u
FmovWS vg3:d vf1:u
AndImmediateW vg4:d vg2:u #2147483647
AndImmediateW vg5:d vg3:u #2147483648
OrrW vg6:d vg4:u vg5:u
FmovSW vf7:d vg6:u
B ?3
B ?3
)" },
    { "f64.copysign",
      SelectionRowId::F64Copysign,
      R"((module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FmovXD vg2:d vf0:u
FmovXD vg3:d vf1:u
AndImmediateX vg4:d vg2:u #9223372036854775807
AndImmediateX vg5:d vg3:u #-9223372036854775808
OrrX vg6:d vg4:u vg5:u
FmovDX vf7:d vg6:u
B ?3
B ?3
)" },
});

/// Deterministic mode's canonicalizeNan, scalar and vector, after an arithmetic and a square root.
auto const CanonicalizeNans = std::to_array<OldCode>({
    { "f32.add, deterministic",
      SelectionRowId::CanonicalizeNan,
      R"((module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FaddS vf2:d vf0:u vf1:u
MoveConstant vg4:d #2143289344 #0
FmovSW vf3:d vg4:u
FcmpS vf2:u vf2:u
FcselS vf5:d vf3:u vf2:u #6
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32.sqrt, deterministic",
      SelectionRowId::CanonicalizeNan,
      R"((module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FsqrtS vf1:d vf0:u
MoveConstant vg3:d #2143289344 #0
FmovSW vf2:d vg3:u
FcmpS vf1:u vf1:u
FcselS vf4:d vf2:u vf1:u #6
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64.add, deterministic",
      SelectionRowId::CanonicalizeNan,
      R"((module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
FmovD vf1:d pf1:u
B ?3
FaddD vf2:d vf0:u vf1:u
MoveConstant vg4:d #9221120237041090560 #1
FmovDX vf3:d vg4:u
FcmpD vf2:u vf2:u
FcselD vf5:d vf3:u vf2:u #6
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64.sqrt, deterministic",
      SelectionRowId::CanonicalizeNan,
      R"((module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
FsqrtD vf1:d vf0:u
MoveConstant vg3:d #9221120237041090560 #1
FmovDX vf2:d vg3:u
FcmpD vf1:u vf1:u
FcselD vf4:d vf2:u vf1:u #6
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.add, deterministic",
      SelectionRowId::CanonicalizeNanVector,
      R"((module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FaddFourSingles vf2:d vf0:u vf1:u
FcmeqFourSingles vf3:d vf2:u vf2:u
MoveConstant vg4:d #2143289344 #1
DupGeneralFourWords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.sqrt, deterministic",
      SelectionRowId::CanonicalizeNanVector,
      R"((module (func (param v128) (result v128) (f32x4.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FsqrtFourSingles vf1:d vf0:u
FcmeqFourSingles vf2:d vf1:u vf1:u
MoveConstant vg3:d #2143289344 #1
DupGeneralFourWords vf4:d vg3:u
BslSixteenBytes vf2:ud vf1:u vf4:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.add, deterministic",
      SelectionRowId::CanonicalizeNanVector,
      R"((module (func (param v128 v128) (result v128) (f64x2.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FaddTwoDoubles vf2:d vf0:u vf1:u
FcmeqTwoDoubles vf3:d vf2:u vf2:u
MoveConstant vg4:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.sqrt, deterministic",
      SelectionRowId::CanonicalizeNanVector,
      R"((module (func (param v128) (result v128) (f64x2.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FsqrtTwoDoubles vf1:d vf0:u
FcmeqTwoDoubles vf2:d vf1:u vf1:u
MoveConstant vg3:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf4:d vg3:u
BslSixteenBytes vf2:ud vf1:u vf4:u
B ?3
B ?3
)",
      &deterministicOptions },
});

/// The float SIMD rows of one instruction of their operands, in order or exchanged: of(Unary), of(Binary),
/// swapped().
auto const VectorFloatInstructions = std::to_array<OldCode>({
    { "f32x4.abs",
      SelectionRowId::F32x4Abs,
      R"((module (func (param v128) (result v128) (f32x4.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FabsFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.neg",
      SelectionRowId::F32x4Neg,
      R"((module (func (param v128) (result v128) (f32x4.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FnegFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.sqrt",
      SelectionRowId::F32x4Sqrt,
      R"((module (func (param v128) (result v128) (f32x4.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FsqrtFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.ceil",
      SelectionRowId::F32x4Ceil,
      R"((module (func (param v128) (result v128) (f32x4.ceil (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintpFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.floor",
      SelectionRowId::F32x4Floor,
      R"((module (func (param v128) (result v128) (f32x4.floor (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintmFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.trunc",
      SelectionRowId::F32x4Trunc,
      R"((module (func (param v128) (result v128) (f32x4.trunc (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintzFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.nearest",
      SelectionRowId::F32x4Nearest,
      R"((module (func (param v128) (result v128) (f32x4.nearest (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintnFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.add",
      SelectionRowId::F32x4Add,
      R"((module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FaddFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.sub",
      SelectionRowId::F32x4Sub,
      R"((module (func (param v128 v128) (result v128) (f32x4.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FsubFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.mul",
      SelectionRowId::F32x4Mul,
      R"((module (func (param v128 v128) (result v128) (f32x4.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmulFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.div",
      SelectionRowId::F32x4Div,
      R"((module (func (param v128 v128) (result v128) (f32x4.div (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FdivFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.min",
      SelectionRowId::F32x4Min,
      R"((module (func (param v128 v128) (result v128) (f32x4.min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.max",
      SelectionRowId::F32x4Max,
      R"((module (func (param v128 v128) (result v128) (f32x4.max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.eq",
      SelectionRowId::F32x4Eq,
      R"((module (func (param v128 v128) (result v128) (f32x4.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmeqFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.lt",
      SelectionRowId::F32x4Lt,
      R"((module (func (param v128 v128) (result v128) (f32x4.lt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtFourSingles vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "f32x4.gt",
      SelectionRowId::F32x4Gt,
      R"((module (func (param v128 v128) (result v128) (f32x4.gt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.le",
      SelectionRowId::F32x4Le,
      R"((module (func (param v128 v128) (result v128) (f32x4.le (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgeFourSingles vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "f32x4.ge",
      SelectionRowId::F32x4Ge,
      R"((module (func (param v128 v128) (result v128) (f32x4.ge (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgeFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.relaxed_min",
      SelectionRowId::F32x4RelaxedMinProduction,
      R"((module (func (param v128 v128) (result v128) (f32x4.relaxed_min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.relaxed_min, deterministic",
      SelectionRowId::F32x4RelaxedMin,
      R"((module (func (param v128 v128) (result v128) (f32x4.relaxed_min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminFourSingles vf2:d vf0:u vf1:u
FcmeqFourSingles vf3:d vf2:u vf2:u
MoveConstant vg4:d #2143289344 #1
DupGeneralFourWords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.relaxed_max",
      SelectionRowId::F32x4RelaxedMaxProduction,
      R"((module (func (param v128 v128) (result v128) (f32x4.relaxed_max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.relaxed_max, deterministic",
      SelectionRowId::F32x4RelaxedMax,
      R"((module (func (param v128 v128) (result v128) (f32x4.relaxed_max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxFourSingles vf2:d vf0:u vf1:u
FcmeqFourSingles vf3:d vf2:u vf2:u
MoveConstant vg4:d #2143289344 #1
DupGeneralFourWords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.abs",
      SelectionRowId::F64x2Abs,
      R"((module (func (param v128) (result v128) (f64x2.abs (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FabsTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.neg",
      SelectionRowId::F64x2Neg,
      R"((module (func (param v128) (result v128) (f64x2.neg (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FnegTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.sqrt",
      SelectionRowId::F64x2Sqrt,
      R"((module (func (param v128) (result v128) (f64x2.sqrt (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FsqrtTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.ceil",
      SelectionRowId::F64x2Ceil,
      R"((module (func (param v128) (result v128) (f64x2.ceil (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintpTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.floor",
      SelectionRowId::F64x2Floor,
      R"((module (func (param v128) (result v128) (f64x2.floor (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintmTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.trunc",
      SelectionRowId::F64x2Trunc,
      R"((module (func (param v128) (result v128) (f64x2.trunc (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintzTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.nearest",
      SelectionRowId::F64x2Nearest,
      R"((module (func (param v128) (result v128) (f64x2.nearest (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FrintnTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.add",
      SelectionRowId::F64x2Add,
      R"((module (func (param v128 v128) (result v128) (f64x2.add (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FaddTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.sub",
      SelectionRowId::F64x2Sub,
      R"((module (func (param v128 v128) (result v128) (f64x2.sub (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FsubTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.mul",
      SelectionRowId::F64x2Mul,
      R"((module (func (param v128 v128) (result v128) (f64x2.mul (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmulTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.div",
      SelectionRowId::F64x2Div,
      R"((module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FdivTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.min",
      SelectionRowId::F64x2Min,
      R"((module (func (param v128 v128) (result v128) (f64x2.min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.max",
      SelectionRowId::F64x2Max,
      R"((module (func (param v128 v128) (result v128) (f64x2.max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.eq",
      SelectionRowId::F64x2Eq,
      R"((module (func (param v128 v128) (result v128) (f64x2.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmeqTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.lt",
      SelectionRowId::F64x2Lt,
      R"((module (func (param v128 v128) (result v128) (f64x2.lt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtTwoDoubles vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "f64x2.gt",
      SelectionRowId::F64x2Gt,
      R"((module (func (param v128 v128) (result v128) (f64x2.gt (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgtTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.le",
      SelectionRowId::F64x2Le,
      R"((module (func (param v128 v128) (result v128) (f64x2.le (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgeTwoDoubles vf2:d vf1:u vf0:u
B ?3
B ?3
)" },
    { "f64x2.ge",
      SelectionRowId::F64x2Ge,
      R"((module (func (param v128 v128) (result v128) (f64x2.ge (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FcmgeTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.relaxed_min",
      SelectionRowId::F64x2RelaxedMinProduction,
      R"((module (func (param v128 v128) (result v128) (f64x2.relaxed_min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.relaxed_min, deterministic",
      SelectionRowId::F64x2RelaxedMin,
      R"((module (func (param v128 v128) (result v128) (f64x2.relaxed_min (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FminTwoDoubles vf2:d vf0:u vf1:u
FcmeqTwoDoubles vf3:d vf2:u vf2:u
MoveConstant vg4:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f64x2.relaxed_max",
      SelectionRowId::F64x2RelaxedMaxProduction,
      R"((module (func (param v128 v128) (result v128) (f64x2.relaxed_max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.relaxed_max, deterministic",
      SelectionRowId::F64x2RelaxedMax,
      R"((module (func (param v128 v128) (result v128) (f64x2.relaxed_max (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
FmaxTwoDoubles vf2:d vf0:u vf1:u
FcmeqTwoDoubles vf3:d vf2:u vf2:u
MoveConstant vg4:d #9221120237041090560 #1
DupGeneralTwoDoublewords vf5:d vg4:u
BslSixteenBytes vf3:ud vf2:u vf5:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "f32x4.demote_f64x2_zero",
      SelectionRowId::F32x4DemoteF64x2Zero,
      R"((module (func (param v128) (result v128) (f32x4.demote_f64x2_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtnTwoSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f64x2.promote_low_f32x4",
      SelectionRowId::F64x2PromoteLowF32x4,
      R"((module (func (param v128) (result v128) (f64x2.promote_low_f32x4 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtlTwoDoubles vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.trunc_sat_f32x4_s",
      SelectionRowId::I32x4TruncSatF32x4S,
      R"((module (func (param v128) (result v128) (i32x4.trunc_sat_f32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.trunc_sat_f32x4_u",
      SelectionRowId::I32x4TruncSatF32x4U,
      R"((module (func (param v128) (result v128) (i32x4.trunc_sat_f32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.convert_i32x4_s",
      SelectionRowId::F32x4ConvertI32x4S,
      R"((module (func (param v128) (result v128) (f32x4.convert_i32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
ScvtfFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "f32x4.convert_i32x4_u",
      SelectionRowId::F32x4ConvertI32x4U,
      R"((module (func (param v128) (result v128) (f32x4.convert_i32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
UcvtfFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f32x4_s",
      SelectionRowId::I32x4RelaxedTruncF32x4SProduction,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f32x4_u",
      SelectionRowId::I32x4RelaxedTruncF32x4UProduction,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuFourSingles vf1:d vf0:u
B ?3
B ?3
)" },
    { "i32x4.relaxed_trunc_f32x4_s, deterministic",
      SelectionRowId::I32x4RelaxedTruncF32x4S,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f32x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzsFourSingles vf1:d vf0:u
B ?3
B ?3
)",
      &deterministicOptions },
    { "i32x4.relaxed_trunc_f32x4_u, deterministic",
      SelectionRowId::I32x4RelaxedTruncF32x4U,
      R"((module (func (param v128) (result v128) (i32x4.relaxed_trunc_f32x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
FcvtzuFourSingles vf1:d vf0:u
B ?3
B ?3
)",
      &deterministicOptions },
});

/// The float SIMD products by a folded splat's lane 0, and conversions of a folded shuffle's high half.
auto const VectorFloatSpecials = std::to_array<OldCode>({
    { "f32x4.mul by a splat",
      SelectionRowId::F32x4MulSplat,
      R"((module (func (param v128 f32) (result v128) (f32x4.mul (local.get 0) (f32x4.splat (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
FmulLaneZeroFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f32x4.mul of a splat",
      SelectionRowId::F32x4MulSplat,
      R"((module (func (param v128 f32) (result v128) (f32x4.mul (f32x4.splat (local.get 1)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
FmulLaneZeroFourSingles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.mul by a splat",
      SelectionRowId::F64x2MulSplat,
      R"((module (func (param v128 f64) (result v128) (f64x2.mul (local.get 0) (f64x2.splat (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
FmulLaneZeroTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.mul of a splat",
      SelectionRowId::F64x2MulSplat,
      R"((module (func (param v128 f64) (result v128) (f64x2.mul (f64x2.splat (local.get 1)) (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
FmovD vf1:d pf1:u
B ?3
FmulLaneZeroTwoDoubles vf2:d vf0:u vf1:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_s of operand 0's high half",
      SelectionRowId::F64x2ConvertHighI32x4S,
      R"((module (func (param v128 v128) (result v128) (f64x2.convert_low_i32x4_s (i8x16.shuffle 8 9 10 11 12 13 14 15 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Sshll2TwoDoublewords vf2:d vf0:u
ScvtfTwoDoubles vf3:d vf2:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_s of operand 1's high half",
      SelectionRowId::F64x2ConvertHighI32x4S,
      R"((module (func (param v128 v128) (result v128) (f64x2.convert_low_i32x4_s (i8x16.shuffle 24 25 26 27 28 29 30 31 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Sshll2TwoDoublewords vf2:d vf1:u
ScvtfTwoDoubles vf3:d vf2:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_u of operand 0's high half",
      SelectionRowId::F64x2ConvertHighI32x4U,
      R"((module (func (param v128 v128) (result v128) (f64x2.convert_low_i32x4_u (i8x16.shuffle 8 9 10 11 12 13 14 15 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Ushll2TwoDoublewords vf2:d vf0:u
UcvtfTwoDoubles vf3:d vf2:u
B ?3
B ?3
)" },
    { "f64x2.convert_low_i32x4_u of operand 1's high half",
      SelectionRowId::F64x2ConvertHighI32x4U,
      R"((module (func (param v128 v128) (result v128) (f64x2.convert_low_i32x4_u (i8x16.shuffle 24 25 26 27 28 29 30 31 0 1 2 3 4 5 6 7 (local.get 0) (local.get 1))))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
OrrSixteenBytes vf1:d pf1:u pf1:u
B ?3
Ushll2TwoDoublewords vf2:d vf1:u
UcvtfTwoDoubles vf3:d vf2:u
B ?3
B ?3
)" },
});

/// Whether an atomics case is selected with FEAT_LSE.
enum class Lse : uint8_t
{
    No,
    Yes,
};

/// How an atomics case's memory is bounds-checked.
enum class Layout : uint8_t
{
    Explicit,     ///< Explicit checks.
    GuardPages,   ///< The guard pages of a 4 GiB reservation.
    KnownMinimum, ///< Explicit checks, the passes run and the memories' minimums known.
};

/// An atomics case's selection: threads on, @p WithLse, @p MemoryLayout.
template <Lse WithLse, Layout MemoryLayout>
SelectionOptions atomicOptions()
{
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    if (WithLse == Lse::Yes)
        options.features = machine::CpuFeatures {}.with(machine::CpuFeature::Lse);
    options.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    if (MemoryLayout == Layout::GuardPages)
    {
        options.translation.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                             .guardBytes = uint64_t { 32 } << 20 };
        options.optimization = testing::Optimization::Passes;
    }
    if (MemoryLayout == Layout::KnownMinimum)
    {
        options.optimization = testing::Optimization::Passes;
        options.minimums = testing::MemoryMinimums::Declared;
    }
    return options;
}

/// Atomics (#539): acquire loads, release stores, LSE and exclusive read-modify-writes and compare-exchanges,
/// the fence; explicit bounds and guard pages.
constexpr auto Atomics = std::to_array<OldCode>({
    { "i32.atomic.load",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg5:d vg6:u #4 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg5:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #4 #0
LdarW vg10:d [vg9,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #3 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg10:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.load8_u offset=16",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i64) (i64.atomic.load8_u offset=16 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg5:d vg6:u #17 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg5:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
LdarB vg10:d [vg9,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #3 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg10:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.store",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i32) (i32.atomic.store (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #4 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
StlrW vg2:u [vg10,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #5 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.store16 offset=2",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i64) (i64.atomic.store16 offset=2 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #4 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #2 #0
StlrH vg2:u [vg10,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #5 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "atomic.fence",
      SelectionRowId::Fence,
      R"((module (memory 1 1 shared) (func (param i32) (atomic.fence))))",
      R"(Entry #1 #1 #2
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
DmbIsh
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #2 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.load LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg5:d vg6:u #4 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg5:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #4 #0
LdarW vg10:d [vg9,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #3 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg10:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.load8_u offset=16 LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i64) (i64.atomic.load8_u offset=16 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg6:d pg32:u vg1:u
AddImmediateX vg5:d vg6:u #17 #0
SubsX pg32:d vg5:u vg4:u
TrapIf #8 #4
AddX vg7:d vg3:u vg5:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
LdarB vg10:d [vg9,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #3 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg10:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.store LSE",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i32) (i32.atomic.store (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #4 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
StlrW vg2:u [vg10,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #5 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.store16 offset=2 LSE",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i64) (i64.atomic.store16 offset=2 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #4 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #2 #0
StlrH vg2:u [vg10,-,s1,x0,f0,c-,0]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #5 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "atomic.fence LSE",
      SelectionRowId::Fence,
      R"((module (memory 1 1 shared) (func (param i32) (atomic.fence))))",
      R"(Entry #1 #1 #2
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
DmbIsh
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #2 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw.add",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.add offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #2 #4 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw.sub",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.sub offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #3 #4 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw.and",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw.and offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AddImmediateW vg6:d vg1:u #4 #0
AndsImmediateW pg32:d vg6:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #12 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
AddX vg9:d vg4:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
ExclusiveReadModifyWrite vg12:e vg11:u vg2:u #4 #8 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw8.or_u",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw8.or_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #5 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #1 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #5 #1 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw16.xor_u",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw16.xor_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #6 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #2 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #6 #2 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw.xchg",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw.xchg offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AddImmediateW vg6:d vg1:u #4 #0
AndsImmediateW pg32:d vg6:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #12 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
AddX vg9:d vg4:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
ExclusiveReadModifyWrite vg12:e vg11:u vg2:u #7 #8 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw8.sub_u",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw8.sub_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #5 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #1 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #3 #1 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw32.and_u",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw32.and_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
ExclusiveReadModifyWrite vg11:e vg10:u vg2:u #4 #4 [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw.add LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.add offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
LdaddalW vg2:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw.sub LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.sub offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
SubW vg12:d pg32:u vg2:u
LdaddalW vg12:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw.and LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw.and offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AddImmediateW vg6:d vg1:u #4 #0
AndsImmediateW pg32:d vg6:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #12 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
AddX vg9:d vg4:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
OrnX vg13:d pg32:u vg2:u
LdclralX vg13:u vg12:d [vg11,-,s1,x0,f0,c-,0]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #5 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw8.or_u LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw8.or_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #5 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #1 #0
LdsetalB vg2:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw16.xor_u LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw16.xor_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #6 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #2 #0
LdeoralH vg2:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg12:d vg13:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg14:d vg13:u #1 #0
AddImmediateX vg15:d vg12:u #5 #0
StpX vg15:u vg14:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw.xchg LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw.xchg offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AddImmediateW vg6:d vg1:u #4 #0
AndsImmediateW pg32:d vg6:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #12 #0
SubsX pg32:d vg7:u vg5:u
TrapIf #8 #4
AddX vg9:d vg4:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
SwpalX vg2:u vg12:d [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw8.sub_u LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw8.sub_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #5 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #1 #0
SubW vg12:d pg32:u vg2:u
LdaddalB vg12:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw32.and_u LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i64) (result i64) (i64.atomic.rmw32.and_u offset=4 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg4:d vg5:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg7:d pg32:u vg1:u
AddImmediateX vg6:d vg7:u #8 #0
SubsX pg32:d vg6:u vg5:u
TrapIf #8 #4
AddX vg8:d vg4:u vg6:u
CselX vg9:d vg8:u pg32:u #9
SubImmediateX vg10:d vg9:u #4 #0
OrnW vg12:d pg32:u vg2:u
LdclralW vg12:u vg11:d [vg10,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #5 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg11:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw.cmpxchg",
      SelectionRowId::AtomicCompareExchange,
      R"((module (memory 1 1 shared) (func (param i32 i32 i32) (result i32) (i32.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #4 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #4 #0
ExclusiveCompareExchange vg12:e vg11:u vg2:u vg3:u #4 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw.cmpxchg",
      SelectionRowId::AtomicCompareExchange,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #8 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
ExclusiveCompareExchange vg12:e vg11:u vg2:u vg3:u #8 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i64.atomic.rmw8.cmpxchg_u",
      SelectionRowId::AtomicCompareExchange,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #1 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #1 #0
ExclusiveCompareExchange vg12:e vg11:u vg2:u vg3:u #1 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw16.cmpxchg_u",
      SelectionRowId::AtomicCompareExchange,
      R"((module (memory 1 1 shared) (func (param i32 i32 i32) (result i32) (i32.atomic.rmw16.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #2 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #2 #0
ExclusiveCompareExchange vg12:e vg11:u vg2:u vg3:u #2 [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::Explicit> },
    { "i32.atomic.rmw.cmpxchg LSE",
      SelectionRowId::AtomicCompareExchangeLse,
      R"((module (memory 1 1 shared) (func (param i32 i32 i32) (result i32) (i32.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #3
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #4 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #4 #0
OrrX vg12:d pg32:u vg2:u
CasalW vg12:ud vg3:u [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw.cmpxchg LSE",
      SelectionRowId::AtomicCompareExchangeLse,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #7
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #8 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #8 #0
OrrX vg12:d pg32:u vg2:u
CasalX vg12:ud vg3:u [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i64.atomic.rmw8.cmpxchg_u LSE",
      SelectionRowId::AtomicCompareExchangeLse,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #1 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #1 #0
OrrX vg12:d pg32:u vg2:u
CasalB vg12:ud vg3:u [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.rmw16.cmpxchg_u LSE",
      SelectionRowId::AtomicCompareExchangeLse,
      R"((module (memory 1 1 shared) (func (param i32 i32 i32) (result i32) (i32.atomic.rmw16.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
LdrX vg4:d [pg27,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [vg4,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg1:u #1
TrapIf #1 #18
OrrW vg8:d pg32:u vg1:u
AddImmediateX vg7:d vg8:u #2 #0
SubsX pg32:d vg7:u vg6:u
TrapIf #8 #4
AddX vg9:d vg5:u vg7:u
CselX vg10:d vg9:u pg32:u #9
SubImmediateX vg11:d vg10:u #2 #0
OrrX vg12:d pg32:u vg2:u
CasalH vg12:ud vg3:u [vg11,-,s1,x0,f0,c-,0]
LdpX vg13:d vg14:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg15:d vg14:u #1 #0
AddImmediateX vg16:d vg13:u #7 #0
StpX vg16:u vg15:u [pg28,-,s1,x0,f0,c-,16]
Return vg12:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::Explicit> },
    { "i32.atomic.load offset=0, guard pages",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=0 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
LdarW vg4:d [vg3,-,s1,x0,f1,c-,0]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i32.atomic.load offset=8, guard pages",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=8 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #8 #0
LdarW vg5:d [vg4,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #3 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i32.atomic.load offset=4097, guard pages",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=4097 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddImmediateW vg3:d vg0:u #1 #0
AndsImmediateW pg32:d vg3:u #3
TrapIf #1 #18
AddExtendedX vg4:d vg2:u vg0:u #2
MoveConstant vg6:d #4097 #1
AddX vg5:d vg4:u vg6:u
LdarW vg7:d [vg5,-,s1,x0,f1,c-,0]
LdpX vg8:d vg9:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg10:d vg9:u #1 #0
AddImmediateX vg11:d vg8:u #3 #0
StpX vg11:u vg10:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i32.atomic.load offset=65536, guard pages",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=65536 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #1
LdarW vg5:d [vg4,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #3 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i64.atomic.store offset=8, guard pages",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i64) (i64.atomic.store offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #7
TrapIf #1 #18
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
StlrX vg1:u [vg5,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #5 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i32.atomic.rmw.sub offset=4097, guard pages",
      SelectionRowId::AtomicReadModifyWrite,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.sub offset=4097 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddImmediateW vg4:d vg0:u #1 #0
AndsImmediateW pg32:d vg4:u #3
TrapIf #1 #18
AddExtendedX vg5:d vg3:u vg0:u #2
MoveConstant vg7:d #4097 #1
AddX vg6:d vg5:u vg7:u
ExclusiveReadModifyWrite vg8:e vg6:u vg1:u #3 #4 [vg6,-,s1,x0,f1,c-,0]
LdpX vg9:d vg10:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg11:d vg10:u #1 #0
AddImmediateX vg12:d vg9:u #5 #0
StpX vg12:u vg11:u [pg28,-,s1,x0,f0,c-,16]
Return vg8:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i64.atomic.rmw.cmpxchg, guard pages",
      SelectionRowId::AtomicCompareExchange,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #7
TrapIf #1 #18
AddExtendedX vg5:d vg4:u vg0:u #2
ExclusiveCompareExchange vg6:e vg5:u vg1:u vg2:u #8 [vg5,-,s1,x0,f1,c-,0]
LdpX vg7:d vg8:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg9:d vg8:u #1 #0
AddImmediateX vg10:d vg7:u #7 #0
StpX vg10:u vg9:u [pg28,-,s1,x0,f0,c-,16]
Return vg6:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::GuardPages> },
    { "i32.atomic.load offset=0, guard pages LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=0 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
LdarW vg4:d [vg3,-,s1,x0,f1,c-,0]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i32.atomic.load offset=8, guard pages LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=8 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #8 #0
LdarW vg5:d [vg4,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #3 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i32.atomic.load offset=4097, guard pages LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=4097 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddImmediateW vg3:d vg0:u #1 #0
AndsImmediateW pg32:d vg3:u #3
TrapIf #1 #18
AddExtendedX vg4:d vg2:u vg0:u #2
MoveConstant vg6:d #4097 #1
AddX vg5:d vg4:u vg6:u
LdarW vg7:d [vg5,-,s1,x0,f1,c-,0]
LdpX vg8:d vg9:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg10:d vg9:u #1 #0
AddImmediateX vg11:d vg8:u #3 #0
StpX vg11:u vg10:u [pg28,-,s1,x0,f0,c-,16]
Return vg7:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i32.atomic.load offset=65536, guard pages LSE",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=65536 (local.get 0)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #3
TrapIf #1 #18
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #1
LdarW vg5:d [vg4,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #3 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return vg5:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i64.atomic.store offset=8, guard pages LSE",
      SelectionRowId::AtomicStore,
      R"((module (memory 1 1 shared) (func (param i32 i64) (i64.atomic.store offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #7
TrapIf #1 #18
AddExtendedX vg4:d vg3:u vg0:u #2
AddImmediateX vg5:d vg4:u #8 #0
StlrX vg1:u [vg5,-,s1,x0,f1,c-,0]
LdpX vg6:d vg7:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg8:d vg7:u #1 #0
AddImmediateX vg9:d vg6:u #5 #0
StpX vg9:u vg8:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i32.atomic.rmw.sub offset=4097, guard pages LSE",
      SelectionRowId::AtomicReadModifyWriteLse,
      R"((module (memory 1 1 shared) (func (param i32 i32) (result i32) (i32.atomic.rmw.sub offset=4097 (local.get 0) (local.get 1)))))",
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
AddImmediateW vg4:d vg0:u #1 #0
AndsImmediateW pg32:d vg4:u #3
TrapIf #1 #18
AddExtendedX vg5:d vg3:u vg0:u #2
MoveConstant vg7:d #4097 #1
AddX vg6:d vg5:u vg7:u
SubW vg9:d pg32:u vg1:u
LdaddalW vg9:u vg8:d [vg6,-,s1,x0,f1,c-,0]
LdpX vg10:d vg11:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg12:d vg11:u #1 #0
AddImmediateX vg13:d vg10:u #5 #0
StpX vg13:u vg12:u [pg28,-,s1,x0,f0,c-,16]
Return vg8:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i64.atomic.rmw.cmpxchg, guard pages LSE",
      SelectionRowId::AtomicCompareExchangeLse,
      R"((module (memory 1 1 shared) (func (param i32 i64 i64) (result i64) (i64.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 2)))))",
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
OrrX vg2:d pg32:u pg2:u
B ?3
LdrX vg3:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,0]
AndsImmediateW pg32:d vg0:u #7
TrapIf #1 #18
AddExtendedX vg5:d vg4:u vg0:u #2
OrrX vg6:d pg32:u vg1:u
CasalX vg6:ud vg2:u [vg5,-,s1,x0,f1,c-,0]
LdpX vg7:d vg8:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg9:d vg8:u #1 #0
AddImmediateX vg10:d vg7:u #7 #0
StpX vg10:u vg9:u [pg28,-,s1,x0,f0,c-,16]
Return vg6:u #0 #0 #0
)",
      &atomicOptions<Lse::Yes, Layout::GuardPages> },
    { "i32.atomic.load of a constant address",
      SelectionRowId::AtomicLoad,
      R"((module (memory 1 1 shared) (func (param i32) (result i32) (i32.atomic.load offset=8 (i32.const 16)))))",
      R"(Entry #1 #1 #3
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
AddImmediateX vg3:d vg2:u #24 #0
LdarW vg4:d [vg3,-,s1,x0,f0,c-,0]
LdpX vg5:d vg6:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg7:d vg6:u #1 #0
AddImmediateX vg8:d vg5:u #3 #0
StpX vg8:u vg7:u [pg28,-,s1,x0,f0,c-,16]
Return vg4:u #0 #0 #0
)",
      &atomicOptions<Lse::No, Layout::KnownMinimum> },
});

/// References (#540): ref.null of each heap type, ref.eq, ref.i31, i31.get.
constexpr auto References = std::to_array<OldCode>({
    { "ref.null func",
      SelectionRowId::RefNull,
      R"((module (func (result funcref) (ref.null func))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg0:d #768 #1
B ?3
B ?3
)" },
    { "ref.null extern",
      SelectionRowId::RefNull,
      R"((module (func (result externref) (ref.null extern))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg0:d #1024 #1
B ?3
B ?3
)" },
    { "ref.null any",
      SelectionRowId::RefNull,
      R"((module (func (result anyref) (ref.null any))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg0:d #3072 #1
B ?3
B ?3
)" },
    { "ref.null none",
      SelectionRowId::RefNull,
      R"((module (func (result nullref) (ref.null none))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg0:d #3072 #1
B ?3
B ?3
)" },
    { "ref.eq",
      SelectionRowId::RefEq,
      R"((module (func (param eqref eqref) (result i32) (ref.eq (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorX vg2:d vg0:u vg1:u
AndsImmediateX pg32:d vg2:u #-65281
CsincW vg3:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "ref.eq into a branch",
      SelectionRowId::RefEq,
      R"((module (func (param eqref eqref) (result i32) (if (result i32) (ref.eq (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
EorX vg2:d vg0:u vg1:u
AndsImmediateX pg32:d vg2:u #-65281
CsincW vg3:d pg32:u pg32:u #1
CbnzW vg3:u ?3
B ?3
MoveConstant vg5:d #1 #0
B ?3
MoveConstant vg4:d #2 #0
B ?3
B ?3
B ?3
)" },
    { "ref.i31",
      SelectionRowId::RefI31,
      R"((module (func (param i32) (result i31ref) (ref.i31 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
UbfmX vg1:d vg0:u #32 #30
MoveConstant vg3:d #1798 #1
OrrX vg2:d vg1:u vg3:u
B ?3
B ?3
)" },
    { "i31.get_s",
      SelectionRowId::I31Get,
      R"((module (func (param (ref i31)) (result i32) (i31.get_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #26
UbfmX vg1:d vg0:u #32 #63
SbfmW vg2:d vg1:u #0 #30
B ?3
B ?3
)" },
    { "i31.get_u",
      SelectionRowId::I31Get,
      R"((module (func (param (ref i31)) (result i32) (i31.get_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg0:u #255
TrapIf #0 #26
UbfmX vg1:d vg0:u #32 #63
B ?3
B ?3
)" },
});

/// Threads on: a shared memory's size.
SelectionOptions threadsOptions()
{
    auto options = SelectionOptions {};
    options.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    return options;
}

/// Sizes, types and function references (#540): memory_base and memory_bound of a second memory, a shared
/// memory's size, table.size, a call_indirect's type id, ref.func and ref.is_null.
constexpr auto SizesAndReferences = std::to_array<OldCode>({
    { "memory.size of memory 1",
      SelectionRowId::MemoryBound,
      R"((module (memory 1) (memory 2) (func (result i32) (memory.size 1))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,8]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
LdrX vg3:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,8]
UbfmX vg6:d vg5:u #16 #63
OrrW vg7:d pg32:u vg6:u
B ?3
B ?3
)" },
    { "a load of memory 1 reads its base",
      SelectionRowId::MemoryBase,
      R"((module (memory 1) (memory 2) (func (param i32) (result i32) (i32.load (local.get 0)) (i32.load 1 (local.get 0)) (i32.add))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg3:d pg32:u vg0:u
AddImmediateX vg4:d vg3:u #4 #0
SubsX pg32:d vg4:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg4:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
LdrX vg8:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg8,-,s1,x0,f0,c-,8]
LdrX vg10:d [vg9,-,s1,x0,f0,c-,0]
LdrX vg11:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg12:d [vg11,-,s1,x0,f0,c-,8]
LdrX vg13:d [vg12,-,s1,x0,f0,c-,8]
AddImmediateX vg14:d vg3:u #4 #0
SubsX pg32:d vg14:u vg13:u
TrapIf #8 #4
AddX vg15:d vg10:u vg14:u
CselX vg16:d vg15:u pg32:u #9
LdurW vg17:d [vg16,-,s1,x0,f0,c-,-4]
AddW vg18:d vg7:u vg17:u
B ?3
B ?3
)" },
    { "memory.size of a shared memory",
      SelectionRowId::SharedMemorySize,
      R"((module (memory 1 2 shared) (func (result i32) (memory.size))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
AddImmediateX vg2:d vg1:u #8 #0
LdarX vg3:d [vg2,-,s1,x0,f0,c-,0]
UbfmX vg4:d vg3:u #16 #63
OrrW vg5:d pg32:u vg4:u
B ?3
B ?3
)",
      &threadsOptions },
    { "memory.size of shared memory 1",
      SelectionRowId::SharedMemorySize,
      R"((module (memory 1) (memory 1 2 shared) (func (result i32) (memory.size 1))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,8]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
LdrX vg3:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,8]
AddImmediateX vg8:d vg7:u #8 #0
LdarX vg9:d [vg8,-,s1,x0,f0,c-,0]
UbfmX vg10:d vg9:u #16 #63
OrrW vg11:d pg32:u vg10:u
B ?3
B ?3
)",
      &threadsOptions },
    { "table.size of table 0",
      SelectionRowId::TableSize,
      R"((module (table 1 funcref) (func (result i32) (table.size 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,64]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,8]
OrrW vg2:d pg32:u vg1:u
B ?3
B ?3
)" },
    { "table.size of table 1",
      SelectionRowId::TableSize,
      R"((module (table 1 funcref) (table 2 externref) (func (result i32) (table.size 1))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,16]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,8]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,8]
OrrW vg3:d pg32:u vg2:u
B ?3
B ?3
)" },
    { "call_indirect reads the type id",
      SelectionRowId::TypeId,
      R"((module (type $t (func)) (table 1 funcref) (func (call_indirect (type $t) (i32.const 0)))))",
      R"(Entry #0 #0 #0
B ?3
MoveConstant vg0:d #0 #0
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIfSubject #2 #6 vg4:u
AddShiftedX vg5:d vg2:u vg4:u #0 #4
CselX vg6:d vg5:u pg32:u #3
LdurX vg7:d [vg6,-,s1,x0,f0,c-,8]
TrapIfZeroSubject vg7:u #7 vg0:u
LdrW vg8:d [vg7,-,s1,x0,f0,c-,16]
LdrX vg9:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg10:d [vg9,-,s1,x0,f0,c-,0]
SubsW pg32:d vg8:u vg10:u
TrapIf #1 #8
OrrX vg11:d pg32:u pg27:u
CallDispatched vg7:u #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ?6 #0 #0 #0 #0 #0
RestoreInstanceContext vg11:u
B ?3
B ?3
)" },
    { "ref.func",
      SelectionRowId::RefFunc,
      R"((module (func (result funcref) (ref.func 1)) (func) (elem declare func 1)))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg1:d [vg0,-,s1,x0,f0,c-,4]
MoveConstant vg2:d #1 #1
OrrShiftedX vg3:d vg2:u vg1:u #0 #32
B ?3
B ?3
)" },
    { "ref.is_null",
      SelectionRowId::RefIsNull,
      R"((module (func (param externref) (result i32) (ref.is_null (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg0:u #255
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
    { "ref.is_null of a funcref",
      SelectionRowId::RefIsNull,
      R"((module (func (param funcref) (result i32) (ref.is_null (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg0:u #255
CsincW vg1:d pg32:u pg32:u #1
B ?3
B ?3
)" },
});

/// The Spectre guard off: a table slot's row unclamped.
SelectionOptions withoutSpectreGuard()
{
    return SelectionOptions { .spectre = SpectreGuard::Disabled };
}

/// csdb after each clamp.
SelectionOptions withBarrier()
{
    return SelectionOptions { .speculationBarrier = SpeculationBarrier::AfterClamp };
}

/// csdb asked for, the Spectre guard off: no clamp takes it.
SelectionOptions withBarrierWithoutSpectreGuard()
{
    return SelectionOptions { .spectre = SpectreGuard::Disabled,
                              .speculationBarrier = SpeculationBarrier::AfterClamp };
}

/// Tables and globals (#540): table.get and table.set, each guard and barrier; global.get and global.set of
/// every value type, a Ref's in both words of its cell.
constexpr auto TablesAndGlobals = std::to_array<OldCode>({
    { "table.get of a funcref",
      SelectionRowId::LoadTableElement,
      R"((module (table 1 funcref) (func (param i32) (result funcref) (table.get 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg2:d vg3:d [vg1,-,s1,x0,f0,c-,0]
OrrW vg4:d pg32:u vg0:u
SubsX pg32:d vg4:u vg3:u
TrapIf #2 #5
AddShiftedX vg5:d vg2:u vg4:u #0 #4
CselX vg6:d vg5:u pg32:u #3
LdurX vg7:d [vg6,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "table.get of table 1",
      SelectionRowId::LoadTableElement,
      R"((module (table 1 funcref) (table 2 externref) (func (param i32) (result externref) (table.get 1 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,16]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,8]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdurX vg8:d [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "table.set of a funcref",
      SelectionRowId::StoreTableElement,
      R"((module (table 1 funcref) (func (param i32 funcref) (table.set 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
SturX vg1:u [vg7,-,s1,x0,f0,c-,0]
UbfmX vg10:d vg1:u #32 #63
AddShiftedX vg11:d vg8:u vg10:u #0 #5
SubsX pg32:d vg10:u vg9:u
CselX vg12:d vg11:u pg32:u #3
UbfmX vg13:d vg1:u #0 #7
SubsImmediateX pg32:d vg13:u #1 #0
CselX vg14:d vg12:u pg32:u #0
SturX vg14:u [vg7,-,s1,x0,f0,c-,8]
B ?3
B ?3
)" },
    { "table.set without the Spectre guard",
      SelectionRowId::StoreTableElement,
      R"((module (table 1 funcref) (func (param i32 funcref) (table.set 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
SturX vg1:u [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #32 #63
AddShiftedX vg9:d vg7:u vg8:u #0 #5
UbfmX vg10:d vg1:u #0 #7
SubsImmediateX pg32:d vg10:u #1 #0
CselX vg11:d vg9:u pg32:u #0
SturX vg11:u [vg6,-,s1,x0,f0,c-,8]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "table.set with csdb",
      SelectionRowId::StoreTableElement,
      R"((module (table 1 funcref) (func (param i32 funcref) (table.set 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
Csdb
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
SturX vg1:u [vg7,-,s1,x0,f0,c-,0]
UbfmX vg10:d vg1:u #32 #63
AddShiftedX vg11:d vg8:u vg10:u #0 #5
SubsX pg32:d vg10:u vg9:u
CselX vg12:d vg11:u pg32:u #3
Csdb
UbfmX vg13:d vg1:u #0 #7
SubsImmediateX pg32:d vg13:u #1 #0
CselX vg14:d vg12:u pg32:u #0
Csdb
SturX vg14:u [vg7,-,s1,x0,f0,c-,8]
B ?3
B ?3
)",
      &withBarrier },
    { "table.set with csdb without the Spectre guard",
      SelectionRowId::StoreTableElement,
      R"((module (table 1 funcref) (func (param i32 funcref) (table.set 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
LdrX vg7:d [pg28,-,s1,x0,f0,c-,56]
SturX vg1:u [vg6,-,s1,x0,f0,c-,0]
UbfmX vg8:d vg1:u #32 #63
AddShiftedX vg9:d vg7:u vg8:u #0 #5
UbfmX vg10:d vg1:u #0 #7
SubsImmediateX pg32:d vg10:u #1 #0
CselX vg11:d vg9:u pg32:u #0
SturX vg11:u [vg6,-,s1,x0,f0,c-,8]
B ?3
B ?3
)",
      &withBarrierWithoutSpectreGuard },
    { "table.set of an externref",
      SelectionRowId::StoreTableElement,
      R"((module (table 1 externref) (func (param i32 externref) (table.set 0 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
LdrX vg2:d [pg27,-,s1,x0,f0,c-,64]
LdpX vg3:d vg4:d [vg2,-,s1,x0,f0,c-,0]
OrrW vg5:d pg32:u vg0:u
SubsX pg32:d vg5:u vg4:u
TrapIf #2 #5
AddShiftedX vg6:d vg3:u vg5:u #0 #4
CselX vg7:d vg6:u pg32:u #3
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
SturX vg1:u [vg7,-,s1,x0,f0,c-,0]
UbfmX vg10:d vg1:u #32 #63
AddShiftedX vg11:d vg8:u vg10:u #0 #5
SubsX pg32:d vg10:u vg9:u
CselX vg12:d vg11:u pg32:u #3
UbfmX vg13:d vg1:u #0 #7
SubsImmediateX pg32:d vg13:u #1 #0
CselX vg14:d vg12:u pg32:u #0
SturX vg14:u [vg7,-,s1,x0,f0,c-,8]
B ?3
B ?3
)" },
    { "global.get of an i32",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut i32) (i32.const 0)) (func (result i32) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrW vg2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.set of an i32",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut i32) (i32.const 0)) (func (param i32) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
StrW vg0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.get of an i64",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut i64) (i64.const 0)) (func (result i64) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.set of an i64",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut i64) (i64.const 0)) (func (param i64) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
StrX vg0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.get of a f32",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut f32) (f32.const 0)) (func (result f32) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrS vf2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.set of a f32",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut f32) (f32.const 0)) (func (param f32) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
StrS vf0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.get of a f64",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut f64) (f64.const 0)) (func (result f64) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrD vf2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.set of a f64",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut f64) (f64.const 0)) (func (param f64) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
FmovD vf0:d pf0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
StrD vf0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.get of a v128",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut v128) (v128.const i64x2 0 0)) (func (result v128) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrQ vf2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.set of a v128",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut v128) (v128.const i64x2 0 0)) (func (param v128) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrSixteenBytes vf0:d pf0:u pf0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
StrQ vf0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "global.get of an externref",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut externref) (ref.null extern)) (func (result externref) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrH vg3:d [vg1,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg1,-,s1,x0,f0,c-,8]
OrrShiftedX vg2:d vg3:u vg4:u #0 #32
B ?3
B ?3
)" },
    { "global.set of an externref",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut externref) (ref.null extern)) (func (param externref) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
UbfmX vg3:d vg0:u #0 #15
StrX vg3:u [vg2,-,s1,x0,f0,c-,0]
UbfmX vg4:d vg0:u #32 #63
StrX vg4:u [vg2,-,s1,x0,f0,c-,8]
B ?3
B ?3
)" },
    { "global.get of a funcref",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut funcref) (ref.null func)) (func (result funcref) (global.get 0))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,0]
LdrH vg3:d [vg1,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg1,-,s1,x0,f0,c-,8]
OrrShiftedX vg2:d vg3:u vg4:u #0 #32
B ?3
B ?3
)" },
    { "global.set of a funcref",
      SelectionRowId::StoreGlobal,
      R"((module (global (mut funcref) (ref.null func)) (func (param funcref) (global.set 0 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
UbfmX vg3:d vg0:u #0 #15
StrX vg3:u [vg2,-,s1,x0,f0,c-,0]
UbfmX vg4:d vg0:u #32 #63
StrX vg4:u [vg2,-,s1,x0,f0,c-,8]
B ?3
B ?3
)" },
    { "global.get of global 1",
      SelectionRowId::LoadGlobal,
      R"((module (global (mut i32) (i32.const 0)) (global (mut i64) (i64.const 0)) (func (result i64) (global.get 1))))",
      R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
LdrX vg1:d [vg0,-,s1,x0,f0,c-,8]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
});

/// The passes run first: checks widened over a window of accesses.
SelectionOptions withPasses()
{
    return SelectionOptions { .optimization = testing::Optimization::Passes };
}

/// A capped layout (CappedLayout), the passes run: an index checked, its offset left to the guard pages.
SelectionOptions cappedLayout()
{
    auto options = SelectionOptions { .optimization = testing::Optimization::Passes };
    options.translation.guardLayout = CappedLayout;
    return options;
}

/// The guard pages of a 4 GiB reservation, the passes run: guard-page addresses.
SelectionOptions guardPageLayout()
{
    auto options = SelectionOptions { .optimization = testing::Optimization::Passes };
    options.translation.guardLayout =
        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                         .guardBytes = uint64_t { 32 } << 20 };
    return options;
}

/// Memory accesses (#540): loads and stores of each type and width, of a pointer within and past ldur's
/// reach, a check's folded address, and a guard-page address at each of its offsets' forms; explicit bounds,
/// without the Spectre guard, after the passes, capped and guard pages.
constexpr auto MemoryAccesses = std::to_array<OldCode>({
    { "i32.load, explicit",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "i64.load8_s offset=16, explicit",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i64) (i64.load8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdursbX vg7:d [vg6,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)" },
    { "f32.load offset=300, explicit",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f32) (f32.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #304 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurS vf7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "f64.load offset=301, explicit",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f64) (f64.load offset=301 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #309 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "i32.load16_u offset=70000, explicit",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load16_u offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70002 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurH vg8:d [vg7,-,s1,x0,f0,c-,-2]
B ?3
B ?3
)" },
    { "i32.store, explicit",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i32)  (i32.store (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #4 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturW vg1:u [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "i64.store32 offset=8, explicit",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i64)  (i64.store32 offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #12 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturW vg1:u [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "f64.store offset=1000, explicit",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 f64)  (f64.store offset=1000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
FmovD vf1:d pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1008 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturD vf1:u [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "i32.store of 0, explicit",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32)  (i32.store (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SturW pg32:u [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "i64.store of 0 offset=4096, explicit",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32)  (i64.store offset=4096 (local.get 0) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4104 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
SturX pg32:u [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "i64.load of a memory64, explicit",
      SelectionRowId::Load,
      R"((module (memory i64 1) (func (param i64) (result i64) (i64.load offset=24 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #32 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurX vg8:d [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "i32.store8 of a memory64, explicit",
      SelectionRowId::Store,
      R"((module (memory i64 1) (func (param i64 i32)  (i32.store8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MoveConstant vg5:d #1 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
SturB vg1:u [vg8,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)" },
    { "i32.load, without the Spectre guard",
      SelectionRowId::LoadRegisterOffset,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
LdrWRegister vg5:d [vg1,vg0,s1,x1,f0,c-,0]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i64.load8_s offset=16, without the Spectre guard",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i64) (i64.load8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdursbX vg6:d [vg5,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "f32.load offset=300, without the Spectre guard",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f32) (f32.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #304 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdurS vf6:d [vg5,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "f64.load offset=301, without the Spectre guard",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f64) (f64.load offset=301 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #309 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdurD vf6:d [vg5,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i32.load16_u offset=70000, without the Spectre guard",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load16_u offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70002 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
LdurH vg7:d [vg6,-,s1,x0,f0,c-,-2]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i32.store, without the Spectre guard",
      SelectionRowId::StoreRegisterOffset,
      R"((module (memory 1) (func (param i32 i32)  (i32.store (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #4 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
StrWRegister vg1:u [vg2,vg0,s1,x1,f0,c-,0]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i64.store32 offset=8, without the Spectre guard",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i64)  (i64.store32 offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #12 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SturW vg1:u [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "f64.store offset=1000, without the Spectre guard",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 f64)  (f64.store offset=1000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
FmovD vf1:d pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1008 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SturD vf1:u [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i32.store of 0, without the Spectre guard",
      SelectionRowId::StoreRegisterOffset,
      R"((module (memory 1) (func (param i32)  (i32.store (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
StrWRegister pg32:u [vg1,vg0,s1,x1,f0,c-,0]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i64.store of 0 offset=4096, without the Spectre guard",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32)  (i64.store offset=4096 (local.get 0) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4104 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
SturX pg32:u [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i64.load of a memory64, without the Spectre guard",
      SelectionRowId::Load,
      R"((module (memory i64 1) (func (param i64) (result i64) (i64.load offset=24 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #32 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
LdurX vg7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i32.store8 of a memory64, without the Spectre guard",
      SelectionRowId::StoreRegisterOffset,
      R"((module (memory i64 1) (func (param i64 i32)  (i32.store8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MoveConstant vg5:d #1 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
StrBRegister vg1:u [vg2,vg0,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      &withoutSpectreGuard },
    { "i32.load, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurW vg7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withPasses },
    { "i64.load8_s offset=16, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i64) (i64.load8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdursbX vg7:d [vg6,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)",
      &withPasses },
    { "f32.load offset=300, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f32) (f32.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #304 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurS vf7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withPasses },
    { "f64.load offset=301, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result f64) (f64.load offset=301 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #309 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withPasses },
    { "i32.load16_u offset=70000, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load16_u offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70002 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurH vg8:d [vg7,-,s1,x0,f0,c-,-2]
B ?3
B ?3
)",
      &withPasses },
    { "i32.store, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i32)  (i32.store (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #4 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturW vg1:u [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withPasses },
    { "i64.store32 offset=8, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i64)  (i64.store32 offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #12 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturW vg1:u [vg7,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withPasses },
    { "f64.store offset=1000, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 f64)  (f64.store offset=1000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
FmovD vf1:d pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1008 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SturD vf1:u [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withPasses },
    { "i32.store of 0, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32)  (i32.store (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SturW pg32:u [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)",
      &withPasses },
    { "i64.store of 0 offset=4096, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32)  (i64.store offset=4096 (local.get 0) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4104 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
SturX pg32:u [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withPasses },
    { "i64.load of a memory64, the passes run",
      SelectionRowId::Load,
      R"((module (memory i64 1) (func (param i64) (result i64) (i64.load offset=24 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #32 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurX vg8:d [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withPasses },
    { "i32.store8 of a memory64, the passes run",
      SelectionRowId::Store,
      R"((module (memory i64 1) (func (param i64 i32)  (i32.store8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MoveConstant vg5:d #1 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
SturB vg1:u [vg8,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)",
      &withPasses },
    { "i32.load, a capped layout",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
LdrWRegister vg4:d [vg1,vg3,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &cappedLayout },
    { "i64.load8_s offset=16, a capped layout",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i64) (i64.load8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
LdursbX vg5:d [vg4,-,s1,x0,f1,c-,16]
B ?3
B ?3
)",
      &cappedLayout },
    { "f32.load offset=300, a capped layout",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result f32) (f32.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
LdrS vf5:d [vg4,-,s1,x0,f1,c-,300]
B ?3
B ?3
)",
      &cappedLayout },
    { "f64.load offset=301, a capped layout",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result f64) (f64.load offset=301 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
AddImmediateX vg5:d vg4:u #301 #0
LdurD vf6:d [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      &cappedLayout },
    { "i32.load16_u offset=70000, a capped layout",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load16_u offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
MoveConstant vg6:d #70000 #1
AddX vg5:d vg4:u vg6:u
LdurH vg7:d [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      &cappedLayout },
    { "i32.store, a capped layout",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 i32)  (i32.store (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
StrWRegister vg1:u [vg2,vg4,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &cappedLayout },
    { "i64.store32 offset=8, a capped layout",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 i64)  (i64.store32 offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
SturW vg1:u [vg5,-,s1,x0,f1,c-,8]
B ?3
B ?3
)",
      &cappedLayout },
    { "f64.store offset=1000, a capped layout",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 f64)  (f64.store offset=1000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
FmovD vf1:d pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
StrD vf1:u [vg5,-,s1,x0,f1,c-,1000]
B ?3
B ?3
)",
      &cappedLayout },
    { "i32.store of 0, a capped layout",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32)  (i32.store (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
StrWRegister pg32:u [vg1,vg3,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &cappedLayout },
    { "i64.store of 0 offset=4096, a capped layout",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32)  (i64.store offset=4096 (local.get 0) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg4:d vg1:u vg3:u #2
StrX pg32:u [vg4,-,s1,x0,f1,c-,4096]
B ?3
B ?3
)",
      &cappedLayout },
    { "i64.load of a memory64, a capped layout",
      SelectionRowId::Load,
      R"((module (memory i64 1) (func (param i64) (result i64) (i64.load offset=24 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #32 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurX vg8:d [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &cappedLayout },
    { "i32.store8 of a memory64, a capped layout",
      SelectionRowId::Store,
      R"((module (memory i64 1) (func (param i64 i32)  (i32.store8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MoveConstant vg5:d #1 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
SturB vg1:u [vg8,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)",
      &cappedLayout },
    { "i32.load, guard pages",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrWRegister vg2:d [vg1,vg0,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i64.load8_s offset=16, guard pages",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i64) (i64.load8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg2:d vg1:u vg0:u #2
LdursbX vg3:d [vg2,-,s1,x0,f1,c-,16]
B ?3
B ?3
)",
      &guardPageLayout },
    { "f32.load offset=300, guard pages",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result f32) (f32.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg2:d vg1:u vg0:u #2
LdrS vf3:d [vg2,-,s1,x0,f1,c-,300]
B ?3
B ?3
)",
      &guardPageLayout },
    { "f64.load offset=301, guard pages",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result f64) (f64.load offset=301 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg2:d vg1:u vg0:u #2
AddImmediateX vg3:d vg2:u #301 #0
LdurD vf4:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i32.load16_u offset=70000, guard pages",
      SelectionRowId::LoadGuardPage,
      R"((module (memory 1) (func (param i32) (result i32) (i32.load16_u offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg2:d vg1:u vg0:u #2
MoveConstant vg4:d #70000 #1
AddX vg3:d vg2:u vg4:u
LdurH vg5:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i32.store, guard pages",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 i32)  (i32.store (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
StrWRegister vg1:u [vg2,vg0,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i64.store32 offset=8, guard pages",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 i64)  (i64.store32 offset=8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
SturW vg1:u [vg3,-,s1,x0,f1,c-,8]
B ?3
B ?3
)",
      &guardPageLayout },
    { "f64.store offset=1000, guard pages",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32 f64)  (f64.store offset=1000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
FmovD vf1:d pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
StrD vf1:u [vg3,-,s1,x0,f1,c-,1000]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i32.store of 0, guard pages",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32)  (i32.store (local.get 0) (i32.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
StrWRegister pg32:u [vg1,vg0,s1,x1,f1,c-,0]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i64.store of 0 offset=4096, guard pages",
      SelectionRowId::StoreGuardPage,
      R"((module (memory 1) (func (param i32)  (i64.store offset=4096 (local.get 0) (i64.const 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg2:d vg1:u vg0:u #2
StrX pg32:u [vg2,-,s1,x0,f1,c-,4096]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i64.load of a memory64, guard pages",
      SelectionRowId::Load,
      R"((module (memory i64 1) (func (param i64) (result i64) (i64.load offset=24 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
MoveConstant vg4:d #32 #1
AddsX vg3:d vg0:u vg4:u
CsinvX vg5:d vg3:u pg32:u #3
SubsX pg32:d vg5:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg5:u
CselX vg7:d vg6:u pg32:u #9
LdurX vg8:d [vg7,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &guardPageLayout },
    { "i32.store8 of a memory64, guard pages",
      SelectionRowId::Store,
      R"((module (memory i64 1) (func (param i64 i32)  (i32.store8 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
MoveConstant vg5:d #1 #1
AddsX vg4:d vg0:u vg5:u
CsinvX vg6:d vg4:u pg32:u #3
SubsX pg32:d vg6:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg6:u
CselX vg8:d vg7:u pg32:u #9
SturB vg1:u [vg8,-,s1,x0,f0,c-,-1]
B ?3
B ?3
)",
      &guardPageLayout },
    { "two i32.loads of one check, the passes run",
      SelectionRowId::Load,
      R"((module (memory 1) (func (param i32) (result i32) (i32.add (i32.load (local.get 0)) (i32.load offset=1000 (local.get 0))))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #1004 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg7:d vg6:u #1004 #0
LdurW vg8:d [vg7,-,s1,x0,f0,c-,0]
AddImmediateX vg9:d vg6:u #1000 #0
SubsImmediateX pg32:d vg6:u #0 #0
CselX vg10:d vg9:u pg32:u #1
SubImmediateX vg11:d vg10:u #1004 #0
LdurW vg12:d [vg11,-,s1,x0,f0,c-,0]
AddW vg13:d vg8:u vg12:u
B ?3
B ?3
)",
      &withPasses },
    { "two i64.stores of one check, the passes run",
      SelectionRowId::Store,
      R"((module (memory 1) (func (param i32 i64) (i64.store (local.get 0) (local.get 1)) (i64.store offset=2000 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrX vg1:d pg32:u pg1:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg5:d vg4:u #8 #0
SubsX pg32:d vg5:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg5:u
CselX vg7:d vg6:u pg32:u #9
SturX vg1:u [vg7,-,s1,x0,f0,c-,-8]
AddImmediateX vg8:d vg4:u #2008 #0
SubsX pg32:d vg8:u vg3:u
TrapIf #8 #4
AddX vg9:d vg2:u vg8:u
CselX vg10:d vg9:u pg32:u #9
SturX vg1:u [vg10,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)",
      &withPasses },
});

} // namespace

TEST_CASE("Arm64Steps.constantsAndSameRegistersEmitTheOldCode")
{
    checkOldCode(ConstantsAndSameRegisters);
}

TEST_CASE("Arm64Steps.singleInstructionsEmitTheOldCode")
{
    checkOldCode(SingleInstructions);
}

TEST_CASE("Arm64Steps.pairsEmitTheOldCode")
{
    checkOldCode(Pairs);
}

TEST_CASE("Arm64Steps.divisionsEmitTheOldCode")
{
    checkOldCode(Divisions);
}

TEST_CASE("Arm64Steps.immediatesEmitTheOldCode")
{
    checkOldCode(Immediates);
}

TEST_CASE("Arm64Steps.arithmeticImmediatesEmitTheOldCode")
{
    checkOldCode(ArithmeticImmediates);
}

TEST_CASE("Arm64Steps.guardPageAddressesEmitTheOldCode")
{
    checkOldCode(GuardPageAddresses);
}

TEST_CASE("Arm64Steps.divisionsByConstantsEmitTheOldCode")
{
    checkOldCode(DivisionsByConstants);
}

TEST_CASE("Arm64Steps.comparisonsEmitTheOldCode")
{
    checkOldCode(Comparisons);
}

TEST_CASE("Arm64Steps.shiftsAndProductsEmitTheOldCode")
{
    checkOldCode(ShiftsAndProducts);
}

TEST_CASE("Arm64Steps.selectsEmitTheOldCode")
{
    checkOldCode(Selects);
}

TEST_CASE("Arm64Steps.guardAddressesEmitTheOldCode")
{
    checkOldCode(GuardAddresses);
}

TEST_CASE("Arm64Steps.alignmentChecksEmitTheOldCode")
{
    checkOldCode(AlignmentChecks);
}

TEST_CASE("Arm64Steps.tableGuardsEmitTheOldCode")
{
    checkOldCode(TableGuards);
}

TEST_CASE("Arm64Steps.functionReferenceChecksEmitTheOldCode")
{
    checkOldCode(FunctionReferenceChecks);
}

TEST_CASE("Arm64Steps.memoryChecksEmitTheOldCode")
{
    checkOldCode(MemoryChecks);
}

TEST_CASE("Arm64Steps.arrayIndexChecksEmitTheOldCode")
{
    checkOldCode(ArrayIndexChecks);
}

TEST_CASE("Arm64Steps.csscRowsEmitTheOldCode")
{
    checkOldCode(CsscRows);
}

TEST_CASE("Arm64Steps.vectorInstructionsEmitTheOldCode")
{
    checkOldCode(VectorInstructions);
}

TEST_CASE("Arm64Steps.shuffleEmitsTheOldCode")
{
    // Every shuffle case (shuffleCases(): each pattern's generator, each insert, random lanes of both
    // operands, of each one and of a constant, shuffles of shuffles composed and not) selects its row and
    // emits what the C++ emitter before #537 emitted, register for register
    // (testing/OldShuffleEmissions.inc).
    REQUIRE(shuffleCases().size() == OldShuffleEmissions.size());
    for (auto const& shuffle: shuffleCases())
    {
        INFO(shuffle.wat);
        auto const old =
            std::ranges::find(OldShuffleEmissions, std::string_view { shuffle.wat }, &OldEmission::first);
        REQUIRE(old != OldShuffleEmissions.end());
        auto const selected = testing::selectOf(testing::bytesOf(shuffle.wat), SelectionOptions {});
        CHECK(selected->statistics.hitsOf(shuffle.row) >= 1);
        CHECK(textOf(*selected->function) == old->second);
    }
}

TEST_CASE("Arm64Steps.sharedRowsTakeTheFastPath")
{
    // The shared rows of one instruction (#528's E2) are Single (machine::StepRowShape), so that the ~120
    // selection rows they serve skip the step loop (#528's E3; the plan's compile-time risk #2).
    namespace arm64 = isoline::compiler::arm64;
    STATIC_CHECK(arm64::stepRow(StepRowId::Unary).shape == machine::StepRowShape::Single);
    STATIC_CHECK(arm64::stepRow(StepRowId::Binary).shape == machine::StepRowShape::Single);
    STATIC_CHECK(arm64::stepRow(StepRowId::SwappedBinary).shape == machine::StepRowShape::Single);
}

TEST_CASE("Arm64Steps.vectorReductionsAreNoComparisons")
{
    // any_true and all_true end in a cset as a comparison does, but their flags come of a vector's lanes: no
    // branch, trap or select folds them (comparisonConditionOf()), as none folded their sequences before.
    namespace arm64 = isoline::compiler::arm64;
    STATIC_CHECK_FALSE(arm64::comparisonConditionOf(StepRowId::AnyTrue).has_value());
    STATIC_CHECK_FALSE(arm64::comparisonConditionOf(StepRowId::AllTrueDoublewords).has_value());
    STATIC_CHECK(arm64::comparisonConditionOf(StepRowId::I32Eq).has_value());
}

TEST_CASE("Arm64Steps.swappedVectorInstructionsEmitTheOldCode")
{
    checkOldCode(SwappedVectorInstructions);
}

TEST_CASE("Arm64Steps.vectorShiftImmediatesEmitTheOldCode")
{
    checkOldCode(VectorShiftImmediates);
}

TEST_CASE("Arm64Steps.vectorSequencesEmitTheOldCode")
{
    checkOldCode(VectorSequenceRows);
}

TEST_CASE("Arm64Steps.vectorSpecialsEmitTheOldCode")
{
    checkOldCode(VectorSpecials);
}

TEST_CASE("Arm64Steps.scalarFloatInstructionsEmitTheOldCode")
{
    checkOldCode(ScalarFloatInstructions);
}

TEST_CASE("Arm64Steps.vectorFloatInstructionsEmitTheOldCode")
{
    checkOldCode(VectorFloatInstructions);
}

TEST_CASE("Arm64Steps.floatComparisonsEmitTheOldCode")
{
    checkOldCode(FloatComparisons);
}

TEST_CASE("Arm64Steps.floatConstantsEmitTheOldCode")
{
    checkOldCode(FloatConstants);
}

TEST_CASE("Arm64Steps.copySignsEmitTheOldCode")
{
    checkOldCode(CopySigns);
}

TEST_CASE("Arm64Steps.canonicalizeNansEmitTheOldCode")
{
    checkOldCode(CanonicalizeNans);
}

TEST_CASE("Arm64Steps.checkedTruncationsEmitTheOldCode")
{
    checkOldCode(CheckedTruncations);
}

TEST_CASE("Arm64Steps.vectorFloatSpecialsEmitTheOldCode")
{
    checkOldCode(VectorFloatSpecials);
}

TEST_CASE("Arm64Steps.immediateTransformsReadTheOperandsWidth")
{
    // An i64 comparison's result is an i32, but a shift count it folds is masked to its operands' 64 bits:
    // a constant count of 40 (AmountRight) and a folded i64.shl by 40 (FoldedShiftAmount) stay 40, not 8.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = machine::MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = arm64::Writer { function, block };
    auto const operand = std::optional { writer.create(machine::RegisterClass::General) };
    auto const operands = std::array { operand, std::optional<machine::VirtualRegister> {} };
    auto const folded = std::array { operand, std::optional<machine::VirtualRegister> {} };
    auto constants = std::array<uint64_t, arm64::FoldedConstantBase + 2> {};
    constants[1] = 40;
    constants[arm64::FoldedConstantBase + 1] = 40;
    auto const row = std::array {
        instruction(UbfmX,
                    { def(Result),
                      use(Operand0),
                      constantOf(Operand1, arm64::ImmediateTransform::AmountRight),
                      imm(63) })
            .step,
        instruction(SubsShiftedX,
                    { def(Zero),
                      use(Operand0),
                      use(Folded0),
                      foldedShift(arm64::ImmediateTransform::FoldedShiftType),
                      foldedShift(arm64::ImmediateTransform::FoldedShiftAmount) })
            .step,
    };
    std::ignore =
        arm64::emitSteps(writer,
                         row,
                         Facts {},
                         arm64::StepInputs { .operands = operands,
                                             .immediates = {},
                                             .constants = constants,
                                             .folded = folded,
                                             .foldedOperation = Operation::I64Shl,
                                             .foldedCondition = std::nullopt,
                                             .guarded = {},
                                             .resultType = isoline::compiler::intermediate::Type::I32,
                                             .operandType = isoline::compiler::intermediate::Type::I64,
                                             .providers = nullptr });
    auto const instructions = function.instructions(block);
    REQUIRE(instructions.size() == 2);
    CHECK(function.operands(instructions[0])[2]
          == machine::MachineOperand { machine::Immediate { .value = 40 } });
    CHECK(function.operands(instructions[1])[4]
          == machine::MachineOperand { machine::Immediate { .value = 40 } });
}

TEST_CASE("Arm64Steps.providersAreClassifiedByTheirTable")
{
    // A provider DerivationTable marks EmitsCode is the selector's (StepProviders::derived()), asked once by
    // its step; the others are the interpreter's and emit nothing. Neither is told apart by its enumerator's
    // place.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    using machine::ProviderEffect;
    /// Counts what it is asked, and answers each with one register.
    class CountingProviders final: public arm64::StepProviders
    {
      public:
        explicit CountingProviders(machine::VirtualRegister reg): _reg { reg } {}
        [[nodiscard]] machine::VirtualRegister derived(arm64::Derivation derivation) override
        {
            asked.push_back(derivation);
            return _reg;
        }
        std::vector<arm64::Derivation> asked;

      private:
        machine::VirtualRegister _reg;
    };
    CHECK(arm64::effectOf(arm64::Derivation::SameAs) == ProviderEffect::EmitsNothing);
    CHECK(arm64::effectOf(arm64::Derivation::TableView) == ProviderEffect::EmitsCode);
    for (auto const& provider: arm64::DerivationTable)
    {
        INFO(provider.name);
        CHECK(!provider.meaning.empty());
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
        auto const writer = arm64::Writer { function, block };
        auto const operand = writer.create(machine::RegisterClass::General);
        auto const operands = std::array { std::optional { operand } };
        auto const guarded = std::array { std::optional { arm64::IndexedAddress {
            .base = writer.create(machine::RegisterClass::General), .index = operand, .offset = 0 } } };
        auto providers = CountingProviders { writer.create(machine::RegisterClass::General) };
        auto const step = [&] {
            switch (provider.derivation)
            {
                case arm64::Derivation::Reserved: return reserve(General0).step;
                case arm64::Derivation::GuardedIndex:
                case arm64::Derivation::GuardedBase:
                case arm64::Derivation::SameAs:
                    return derive(provider.derivation, { def(General0), use(Operand0) }).step;
                default: return derive(provider.derivation, { def(General0) }).step;
            }
        }();
        std::ignore = arm64::emitSteps(writer,
                                       std::span { &step, 1 },
                                       Facts {},
                                       arm64::StepInputs { .operands = operands,
                                                           .immediates = {},
                                                           .constants = {},
                                                           .folded = {},
                                                           .foldedOperation = std::nullopt,
                                                           .foldedCondition = std::nullopt,
                                                           .guarded = guarded,
                                                           .providers = &providers });
        CHECK(function.instructions(block).empty());
        auto const isSelectors = provider.effect == ProviderEffect::EmitsCode;
        CHECK(providers.asked
              == (isSelectors ? std::vector { provider.derivation } : std::vector<arm64::Derivation> {}));
    }
}

TEST_CASE("Arm64Steps.atomicsEmitTheOldCode")
{
    checkOldCode(Atomics);
}

TEST_CASE("Arm64Steps.referencesEmitTheOldCode")
{
    checkOldCode(References);
}

TEST_CASE("Arm64Steps.sizesAndReferencesEmitTheOldCode")
{
    checkOldCode(SizesAndReferences);
}

TEST_CASE("Arm64Steps.contextEntryPastTheScaledReachEmitsTheOldCode")
{
    // ref.func of function 4097: its address's offset, 16'388, is past ldr w's scaled reach (4095 words), so
    // it is made in a register after the address's and read by the register-offset form.
    auto wat = std::string { "(module (func (result funcref) (ref.func 4097))" };
    for (auto const function: std::views::iota(0, 4100))
    {
        std::ignore = function;
        wat += " (func)";
    }
    wat += " (elem declare func 4097))";
    auto const cases = std::to_array<OldCode>(
        { { "ref.func of function 4097", SelectionRowId::RefFunc, wat, R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,40]
MoveConstant vg2:d #16388 #1
LdrWRegister vg1:d [vg0,vg2,s1,x0,f0,c-,0]
MoveConstant vg3:d #1 #1
OrrShiftedX vg4:d vg3:u vg1:u #0 #32
B ?3
B ?3
)" } });
    checkOldCode(cases);
}

TEST_CASE("Arm64Steps.tablesAndGlobalsEmitTheOldCode")
{
    checkOldCode(TablesAndGlobals);
}

TEST_CASE("Arm64Steps.globalPastTheScaledReachEmitsTheOldCode")
{
    // Global 4097's cell pointer, at 32'776, is past ldr x's scaled reach (4095 doublewords).
    auto globals = std::string {};
    for (auto const global: std::views::iota(0, 4100))
    {
        std::ignore = global;
        globals += " (global (mut i32) (i32.const 0))";
    }
    auto const load = "(module" + globals + " (func (result i32) (global.get 4097)))";
    auto const store = "(module" + globals + " (func (param i32) (global.set 4097 (local.get 0))))";
    auto const cases = std::to_array<OldCode>({
        { "global.get of global 4097", SelectionRowId::LoadGlobal, load, R"(Entry #0 #0 #0
B ?3
LdrX vg0:d [pg27,-,s1,x0,f0,c-,24]
MoveConstant vg2:d #32776 #1
LdrXRegister vg1:d [vg0,vg2,s1,x0,f0,c-,0]
LdrW vg3:d [vg1,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
        { "global.set of global 4097", SelectionRowId::StoreGlobal, store, R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
LdrX vg1:d [pg27,-,s1,x0,f0,c-,24]
MoveConstant vg3:d #32776 #1
LdrXRegister vg2:d [vg1,vg3,s1,x0,f0,c-,0]
StrW vg0:u [vg2,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    });
    checkOldCode(cases);
}

TEST_CASE("Arm64Steps.memoryAccessesEmitTheOldCode")
{
    checkOldCode(MemoryAccesses);
}

TEST_CASE("Arm64Steps.singleStepRowsEmitAsTheLoopDoes")
{
    // Every Single row (machine::StepRowShape) emits through the fast path what the step loop emits of it,
    // with every input the loop takes: the same instruction, the same operands, the same registers in order.
    namespace arm64 = isoline::compiler::arm64;
    auto singles = 0;
    for (auto const& row: arm64::StepRowTable)
    {
        if (row.shape != machine::StepRowShape::Single)
            continue;
        ++singles;
        INFO(std::to_underlying(row.row));
        // A shared row's forms: the first selection row's that names it (a row form, #528's E2).
        auto const naming =
            std::ranges::find_if(arm64::SelectionTable, [&](arm64::SelectionRow const& selection) {
                return selection.emitter.kind == arm64::EmitterKind::Steps
                       && selection.emitter.parameter == std::to_underlying(row.row);
            });
        auto const emitter = naming == arm64::SelectionTable.end() ? arm64::Emission {} : naming->emitter;
        auto const textOfRun = [&](machine::StepRowShape path) {
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto function = machine::MachineFunction { memory };
            auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
            auto const writer = arm64::Writer { function, block };
            auto operands = std::array<std::optional<machine::VirtualRegister>, 4> {};
            for (auto& operand: operands)
                operand = writer.create(machine::RegisterClass::General);
            auto const constants = std::array<uint64_t, arm64::FoldedConstantBase + 2> {};
            auto const immediates = std::array<uint64_t, 4> {};
            // The loop, by a row of the step and a step that never applies; the fast path, by the step alone.
            auto never = row.steps[0];
            never.when = Facts { Fact::SpectreGuard };
            auto const looped = std::array { row.steps[0], never };
            std::ignore = arm64::emitSteps(writer,
                                           path == machine::StepRowShape::Single
                                               ? row.used()
                                               : std::span<machine::Step const> { looped },
                                           Facts {},
                                           arm64::StepInputs { .operands = operands,
                                                               .immediates = immediates,
                                                               .constants = constants,
                                                               .folded = {},
                                                               .foldedOperation = std::nullopt,
                                                               .foldedCondition = std::nullopt,
                                                               .guarded = {},
                                                               .providers = nullptr,
                                                               .form = emitter.form,
                                                               .alternate = emitter.alternate });
            auto text = std::string {};
            for (auto const index: function.instructions(block))
            {
                text += std::format("{}:", function.instruction(index).opcode);
                for (auto const& operand: function.operands(index))
                    if (auto const* reg = std::get_if<machine::RegisterOperand>(&operand))
                        text += std::format(" {}/{}", reg->name.number, static_cast<int>(reg->role));
                    else if (auto const* value = std::get_if<machine::Immediate>(&operand))
                        text += std::format(" #{}", value->value);
                text += '\n';
            }
            return text;
        };
        CHECK(textOfRun(machine::StepRowShape::Single) == textOfRun(machine::StepRowShape::Steps));
    }
    CHECK(singles > 0);
}

namespace
{

/// The vector accesses (#540): each VectorLoad, load_lane and store_lane of every lane width, explicit, under
/// guard pages, capped and without the Spectre guard, at offsets an unscaled, a scaled and no access form
/// reaches.
constexpr auto VectorAccesses = std::to_array<OldCode>({
    { "v128.load, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #16 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurQ vf7:d [vg6,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #32 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurQ vf7:d [vg6,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
LdurQ vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
LdurQ vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
LdurQ vf4:d [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load, nospectre",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #16 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdurQ vf6:d [vg5,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load32_zero, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurS vf7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "v128.load32_zero offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #20 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurS vf7:d [vg6,-,s1,x0,f0,c-,-4]
B ?3
B ?3
)" },
    { "v128.load32_zero, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
LdurS vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32_zero offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
LdurS vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_zero, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "v128.load64_zero offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf7:d [vg6,-,s1,x0,f0,c-,-8]
B ?3
B ?3
)" },
    { "v128.load64_zero, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
LdurD vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_zero offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_zero offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
LdurD vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #1 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #1 #0
Ld1rSixteenBytes vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_splat offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #1 #0
Ld1rSixteenBytes vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_splat, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
Ld1rSixteenBytes vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
Ld1rSixteenBytes vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
Ld1rSixteenBytes vf4:d [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_splat offset=16, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
AddImmediateX vg6:d vg5:u #16 #0
Ld1rSixteenBytes vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_splat, nospectre",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #1 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
SubImmediateX vg7:d vg5:u #1 #0
Ld1rSixteenBytes vf6:d [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load8_splat offset=16, nospectre",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #17 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
SubImmediateX vg7:d vg5:u #1 #0
Ld1rSixteenBytes vf6:d [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load16_splat, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #2 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #2 #0
Ld1rEightHalfwords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_splat offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #18 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #2 #0
Ld1rEightHalfwords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_splat, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
Ld1rEightHalfwords vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16_splat offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
Ld1rEightHalfwords vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32_splat, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #4 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #4 #0
Ld1rFourWords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_splat offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #20 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #4 #0
Ld1rFourWords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_splat, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
Ld1rFourWords vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32_splat offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
Ld1rFourWords vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_splat, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #8 #0
Ld1rTwoDoublewords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_splat offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #8 #0
Ld1rTwoDoublewords vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_splat, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
Ld1rTwoDoublewords vf2:d [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_splat offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load64_splat offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
Ld1rTwoDoublewords vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_s offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_s, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg6:d vg1:u vg3:u #2
LdurD vf5:d [vg6,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf4:d vf5:u
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8x8_s offset=16, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg6:d vg1:u vg3:u #2
AddImmediateX vg7:d vg6:u #16 #0
LdurD vf5:d [vg7,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf4:d vf5:u
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8x8_s, nospectre",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdurD vf7:d [vg5,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf6:d vf7:u
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load8x8_s offset=16, nospectre",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
LdurD vf7:d [vg5,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf6:d vf7:u
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load8x8_u, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_u offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_u, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
UshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_u offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
UshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16x4_s, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_s offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_s, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
SshllFourWords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16x4_s offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllFourWords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16x4_u, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_u offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllFourWords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load16x4_u, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
UshllFourWords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16x4_u offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load16x4_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
UshllFourWords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32x2_s, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_s offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_s, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
SshllTwoDoublewords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32x2_s offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_s offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllTwoDoublewords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32x2_u, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #8 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_u offset=16, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #24 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
UshllTwoDoublewords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load32x2_u, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
LdurD vf3:d [vg4,-,s1,x0,f1,c-,0]
UshllTwoDoublewords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32x2_u offset=16, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load32x2_u offset=16 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #16 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
UshllTwoDoublewords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneByte vf9:ud #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_lane 3 offset=16, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #17 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneByte vf9:ud #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_lane 3, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
OrrSixteenBytes vf4:d vf1:u vf1:u
Ld1LaneByte vf4:ud #3 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3 offset=16, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneByte vf5:ud #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneByte vf6:ud #3 [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_lane 3 offset=16, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #16 #0
OrrSixteenBytes vf7:d vf1:u vf1:u
Ld1LaneByte vf7:ud #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_lane 3, nospectre",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SubImmediateX vg7:d vg6:u #1 #0
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneByte vf8:ud #3 [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load8_lane 3 offset=16, nospectre",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #17 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SubImmediateX vg7:d vg6:u #1 #0
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneByte vf8:ud #3 [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load16_lane 5, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #2 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneHalfword vf9:ud #5 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_lane 5 offset=16, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane offset=16 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #18 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneHalfword vf9:ud #5 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load16_lane 5, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
OrrSixteenBytes vf4:d vf1:u vf1:u
Ld1LaneHalfword vf4:ud #5 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load16_lane 5 offset=16, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load16_lane offset=16 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneHalfword vf5:ud #5 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32_lane 2, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #4 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneWord vf9:ud #2 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_lane 2 offset=16, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane offset=16 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #20 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneWord vf9:ud #2 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load32_lane 2, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
OrrSixteenBytes vf4:d vf1:u vf1:u
Ld1LaneWord vf4:ud #2 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load32_lane 2 offset=16, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load32_lane offset=16 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneWord vf5:ud #2 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_lane 1, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #8 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneDoubleword vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1 offset=16, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #24 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneDoubleword vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
OrrSixteenBytes vf4:d vf1:u vf1:u
Ld1LaneDoubleword vf4:ud #1 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_lane 1 offset=16, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneDoubleword vf5:ud #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store8_lane 3, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #1 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
St1LaneByte vf1:u #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 3 offset=16, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #17 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
St1LaneByte vf1:u #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 3, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
St1LaneByte vf1:u #3 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store8_lane 3 offset=16, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=16 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
St1LaneByte vf1:u #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store16_lane 5, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #2 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
St1LaneHalfword vf1:u #5 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store16_lane 5 offset=16, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane offset=16 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #18 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #2 #0
St1LaneHalfword vf1:u #5 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store16_lane 5, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
St1LaneHalfword vf1:u #5 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store16_lane 5 offset=16, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store16_lane offset=16 5 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
St1LaneHalfword vf1:u #5 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store32_lane 2, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #4 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
St1LaneWord vf1:u #2 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store32_lane 2 offset=16, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane offset=16 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #20 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #4 #0
St1LaneWord vf1:u #2 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store32_lane 2, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
St1LaneWord vf1:u #2 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store32_lane 2 offset=16, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store32_lane offset=16 2 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
St1LaneWord vf1:u #2 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #8 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
St1LaneDoubleword vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1 offset=16, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #24 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
St1LaneDoubleword vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
St1LaneDoubleword vf1:u #1 [vg3,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1 offset=16, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #16 #0
St1LaneDoubleword vf1:u #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
St1LaneDoubleword vf1:u #1 [vg5,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store64_lane 1 offset=16, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #16 #0
St1LaneDoubleword vf1:u #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store64_lane 1, nospectre",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #8 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SubImmediateX vg7:d vg6:u #8 #0
St1LaneDoubleword vf1:u #1 [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.store64_lane 1 offset=16, nospectre",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=16 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #24 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
SubImmediateX vg7:d vg6:u #8 #0
St1LaneDoubleword vf1:u #1 [vg7,-,s1,x0,f0,c-,0]
B ?3
B ?3
)",
      withoutSpectreGuard },
    { "v128.load offset=300, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #316 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurQ vf7:d [vg6,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load offset=4100, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4116 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurQ vf8:d [vg7,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load offset=70000, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70016 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurQ vf8:d [vg7,-,s1,x0,f0,c-,-16]
B ?3
B ?3
)" },
    { "v128.load offset=300, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
LdurQ vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load offset=4100, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
LdurQ vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load offset=70000, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
LdurQ vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load offset=300, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
AddImmediateX vg6:d vg5:u #300 #0
LdurQ vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load offset=4100, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
LdurQ vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load offset=70000, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
LdurQ vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_splat offset=300, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #301 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
SubImmediateX vg8:d vg6:u #1 #0
Ld1rSixteenBytes vf7:d [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_splat offset=4100, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4101 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg9:d vg7:u #1 #0
Ld1rSixteenBytes vf8:d [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_splat offset=70000, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70001 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg9:d vg7:u #1 #0
Ld1rSixteenBytes vf8:d [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_splat offset=300, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
Ld1rSixteenBytes vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat offset=4100, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
Ld1rSixteenBytes vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat offset=70000, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg3:d vg1:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
Ld1rSixteenBytes vf2:d [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_splat offset=300, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
AddImmediateX vg6:d vg5:u #300 #0
Ld1rSixteenBytes vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_splat offset=4100, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
Ld1rSixteenBytes vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_splat offset=70000, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8_splat offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg5:d vg1:u vg3:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
Ld1rSixteenBytes vf4:d [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8x8_s offset=300, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
AddImmediateX vg3:d vg4:u #308 #0
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg5:d vg1:u vg3:u
CselX vg6:d vg5:u pg32:u #9
LdurD vf8:d [vg6,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf7:d vf8:u
B ?3
B ?3
)" },
    { "v128.load8x8_s offset=4100, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #4108 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurD vf9:d [vg7,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf8:d vf9:u
B ?3
B ?3
)" },
    { "v128.load8x8_s offset=70000, -",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
OrrW vg4:d pg32:u vg0:u
MoveConstant vg5:d #70008 #1
AddX vg3:d vg5:u vg4:u
SubsX pg32:d vg3:u vg2:u
TrapIf #8 #4
AddX vg6:d vg1:u vg3:u
CselX vg7:d vg6:u pg32:u #9
LdurD vf9:d [vg7,-,s1,x0,f0,c-,-8]
SshllEightHalfwords vf8:d vf9:u
B ?3
B ?3
)" },
    { "v128.load8x8_s offset=300, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
AddImmediateX vg5:d vg4:u #300 #0
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s offset=4100, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
MoveConstant vg6:d #4100 #1
AddX vg5:d vg4:u vg6:u
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s offset=70000, guard",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
AddExtendedX vg4:d vg1:u vg0:u #2
MoveConstant vg6:d #70000 #1
AddX vg5:d vg4:u vg6:u
LdurD vf3:d [vg5,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf2:d vf3:u
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8x8_s offset=300, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=300 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg6:d vg1:u vg3:u #2
AddImmediateX vg7:d vg6:u #300 #0
LdurD vf5:d [vg7,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf4:d vf5:u
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8x8_s offset=4100, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=4100 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg6:d vg1:u vg3:u #2
MoveConstant vg8:d #4100 #1
AddX vg7:d vg6:u vg8:u
LdurD vf5:d [vg7,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf4:d vf5:u
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8x8_s offset=70000, capped",
      SelectionRowId::LoadVector,
      R"((module (memory 1) (func (param i32) (result v128) (v128.load8x8_s offset=70000 (local.get 0)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
B ?3
SubsExtendedX pg32:d vg2:u vg0:u #2
TrapIf #9 #4
CselW vg3:d vg0:u pg32:u #8
AddExtendedX vg6:d vg1:u vg3:u #2
MoveConstant vg8:d #70000 #1
AddX vg7:d vg6:u vg8:u
LdurD vf5:d [vg7,-,s1,x0,f1,c-,0]
SshllEightHalfwords vf4:d vf5:u
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_lane 3 offset=300, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #301 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneByte vf9:ud #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_lane 3 offset=4100, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #4101 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
OrrSixteenBytes vf10:d vf1:u vf1:u
Ld1LaneByte vf10:ud #3 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_lane 3 offset=70000, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #70001 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
OrrSixteenBytes vf10:d vf1:u vf1:u
Ld1LaneByte vf10:ud #3 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load8_lane 3 offset=300, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneByte vf5:ud #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3 offset=4100, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneByte vf6:ud #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3 offset=70000, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneByte vf6:ud #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load8_lane 3 offset=300, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #300 #0
OrrSixteenBytes vf7:d vf1:u vf1:u
Ld1LaneByte vf7:ud #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_lane 3 offset=4100, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneByte vf8:ud #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load8_lane 3 offset=70000, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneByte vf8:ud #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load64_lane 1 offset=300, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #308 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
OrrSixteenBytes vf9:d vf1:u vf1:u
Ld1LaneDoubleword vf9:ud #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1 offset=4100, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #4108 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #8 #0
OrrSixteenBytes vf10:d vf1:u vf1:u
Ld1LaneDoubleword vf10:ud #1 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1 offset=70000, -",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #70008 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #8 #0
OrrSixteenBytes vf10:d vf1:u vf1:u
Ld1LaneDoubleword vf10:ud #1 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.load64_lane 1 offset=300, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
OrrSixteenBytes vf5:d vf1:u vf1:u
Ld1LaneDoubleword vf5:ud #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_lane 1 offset=4100, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneDoubleword vf6:ud #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_lane 1 offset=70000, guard",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
OrrSixteenBytes vf6:d vf1:u vf1:u
Ld1LaneDoubleword vf6:ud #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.load64_lane 1 offset=300, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #300 #0
OrrSixteenBytes vf7:d vf1:u vf1:u
Ld1LaneDoubleword vf7:ud #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load64_lane 1 offset=4100, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneDoubleword vf8:ud #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.load64_lane 1 offset=70000, capped",
      SelectionRowId::LoadLane,
      R"((module (memory 1) (func (param i32 v128) (result v128) (v128.load64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
OrrSixteenBytes vf8:d vf1:u vf1:u
Ld1LaneDoubleword vf8:ud #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store8_lane 3 offset=300, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #301 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #1 #0
St1LaneByte vf1:u #3 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 3 offset=4100, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #4101 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
St1LaneByte vf1:u #3 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 3 offset=70000, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #70001 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #1 #0
St1LaneByte vf1:u #3 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store8_lane 3 offset=300, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
St1LaneByte vf1:u #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store8_lane 3 offset=4100, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
St1LaneByte vf1:u #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store8_lane 3 offset=70000, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
St1LaneByte vf1:u #3 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store8_lane 3 offset=300, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=300 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #300 #0
St1LaneByte vf1:u #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store8_lane 3 offset=4100, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=4100 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
St1LaneByte vf1:u #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store8_lane 3 offset=70000, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store8_lane offset=70000 3 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
St1LaneByte vf1:u #3 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store64_lane 1 offset=300, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
AddImmediateX vg4:d vg5:u #308 #0
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg6:d vg2:u vg4:u
CselX vg7:d vg6:u pg32:u #9
SubImmediateX vg8:d vg7:u #8 #0
St1LaneDoubleword vf1:u #1 [vg8,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1 offset=4100, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #4108 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #8 #0
St1LaneDoubleword vf1:u #1 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1 offset=70000, -",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
OrrW vg5:d pg32:u vg0:u
MoveConstant vg6:d #70008 #1
AddX vg4:d vg6:u vg5:u
SubsX pg32:d vg4:u vg3:u
TrapIf #8 #4
AddX vg7:d vg2:u vg4:u
CselX vg8:d vg7:u pg32:u #9
SubImmediateX vg9:d vg8:u #8 #0
St1LaneDoubleword vf1:u #1 [vg9,-,s1,x0,f0,c-,0]
B ?3
B ?3
)" },
    { "v128.store64_lane 1 offset=300, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
AddImmediateX vg4:d vg3:u #300 #0
St1LaneDoubleword vf1:u #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1 offset=4100, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #4100 #1
AddX vg4:d vg3:u vg5:u
St1LaneDoubleword vf1:u #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1 offset=70000, guard",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
AddExtendedX vg3:d vg2:u vg0:u #2
MoveConstant vg5:d #70000 #1
AddX vg4:d vg3:u vg5:u
St1LaneDoubleword vf1:u #1 [vg4,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      guardPageLayout },
    { "v128.store64_lane 1 offset=300, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=300 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
AddImmediateX vg6:d vg5:u #300 #0
St1LaneDoubleword vf1:u #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store64_lane 1 offset=4100, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=4100 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #4100 #1
AddX vg6:d vg5:u vg7:u
St1LaneDoubleword vf1:u #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
    { "v128.store64_lane 1 offset=70000, capped",
      SelectionRowId::StoreLane,
      R"((module (memory 1) (func (param i32 v128) (v128.store64_lane offset=70000 1 (local.get 0) (local.get 1)))))",
      R"(Entry #0 #0 #0
OrrX vg0:d pg32:u pg0:u
OrrSixteenBytes vf1:d pf0:u pf0:u
B ?3
SubsExtendedX pg32:d vg3:u vg0:u #2
TrapIf #9 #4
CselW vg4:d vg0:u pg32:u #8
AddExtendedX vg5:d vg2:u vg4:u #2
MoveConstant vg7:d #70000 #1
AddX vg6:d vg5:u vg7:u
St1LaneDoubleword vf1:u #1 [vg6,-,s1,x0,f1,c-,0]
B ?3
B ?3
)",
      cappedLayout },
});

} // namespace

TEST_CASE("Arm64Steps.vectorAccessesEmitTheOldCode")
{
    checkOldCode(VectorAccesses);
}
