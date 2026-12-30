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
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepInterpreter.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/testing/FormFeatures.hpp>
#include <isoline/compiler/arm64/testing/InstructionMeanings.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Meaning.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/ContextSlot.hpp>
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
using isoline::compiler::arm64::testing::emissionsOf;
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
constexpr auto OldShuffleEmissions = std::to_array<OldEmission>({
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

namespace
{

/// The operand role an encoding row gives a step operand of role @p role.
machine::OperandRole roleOfStep(machine::Role role)
{
    switch (role)
    {
        case machine::Role::Def: return machine::OperandRole::Def;
        case machine::Role::UseDef: return machine::OperandRole::UseDef;
        case machine::Role::Early: return machine::OperandRole::Early;
        default: return machine::OperandRole::Use;
    }
}

/// Checks that @p step takes @p form's encoding row's operands, each register in the role the row gives it.
void checkRoles(machine::Step const& step, Mnemonic form)
{
    auto const& encoding = encodingRow(form);
    INFO(encoding.name);
    REQUIRE(step.count == encoding.slots.size());
    for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
    {
        auto const& operand = step.operands[position];
        if (machine::isRegisterSlot(operand.slot) || operand.slot == isoline::compiler::arm64::ZeroSlot)
            CHECK(roleOfStep(operand.role) == isoline::compiler::arm64::registerRoleOf(encoding, position));
    }
}

} // namespace

TEST_CASE("Arm64Steps.rowsAreWellFormed")
{
    // Every row is well formed under every combination of its facts (StepRows.hpp asserts it too), and every
    // instruction step takes its encoding row's operands, each register in the role the row gives it.
    // At run time: the table is too large for one constant evaluation, which StepRows.hpp splits in four.
    CHECK(std::ranges::all_of(isoline::compiler::arm64::StepRowTable, [](auto const& row) {
        return isoline::compiler::arm64::stepRowWellFormednessOf(row.used(), row.result)
               == machine::WellFormedness::Ok;
    }));
    for (auto const& row: isoline::compiler::arm64::StepRowTable)
        for (auto const& step: row.used())
            if (step.kind == StepKind::Instruction && !machine::isRowForm(step.form))
                checkRoles(step, static_cast<Mnemonic>(step.form));
    for (auto const& selection: isoline::compiler::arm64::SelectionTable)
    {
        if (selection.emitter.kind != isoline::compiler::arm64::EmitterKind::Steps)
            continue;
        INFO(selection.name);
        if (selection.emitter.forms == isoline::compiler::arm64::FormTable::VectorLoad)
        {
            // Each VectorLoad's forms in the row of its shape, from the selection row's on.
            for (auto const& entry: isoline::compiler::arm64::VectorLoadFormTable)
            {
                auto const emitter =
                    isoline::compiler::arm64::Emission { .form = entry.form, .alternate = entry.extension };
                auto const row =
                    static_cast<StepRowId>(selection.emitter.parameter + std::to_underlying(entry.shape));
                for (auto const& step: isoline::compiler::arm64::stepRow(row).used())
                    if (step.kind == StepKind::Instruction && machine::isRowForm(step.form))
                        checkRoles(step, isoline::compiler::arm64::formOf(step, emitter));
            }
            continue;
        }
        for (auto const& emitter: emissionsOf(selection))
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

TEST_CASE("Arm64Steps.rowsAreCheckedAsX86sAre")
{
    // A row's instruction has a result or none (ResultlessStepRows), and a Reserve's register must be defined
    // under its facts: arm64's check holds its rows to both, as x86-64's does.
    using namespace isoline::compiler::arm64::stepRows;
    using isoline::compiler::arm64::stepRowWellFormednessOf;
    using machine::RowResult;
    using machine::WellFormedness;
    // A store whose row defines a result after all.
    constexpr auto StoreWithResult = std::array {
        instruction(SturX, { use(Operand1), memoryAt(Operand0, 2) }).step,
        instruction(OrrW, { def(Result), use(Zero), use(Operand1) }).step,
    };
    STATIC_CHECK(stepRowWellFormednessOf(StoreWithResult, RowResult::None) == WellFormedness::ResultDefined);
    // A register reserved under facts its defining step does not run under.
    constexpr auto Unconsumed = std::array {
        reserve(General0).when(Fact::SpectreGuard).step,
        instruction(OrrW, { def(General0), use(Zero), use(Operand0) }).unless(Fact::SpectreGuard).step,
        instruction(OrrW, { def(Result), use(Zero), use(Operand0) }).step,
    };
    STATIC_CHECK(stepRowWellFormednessOf(Unconsumed) == WellFormedness::ReserveUnconsumed);
    // No result is said by the row's RowResult; a Bind of the result alone only under a fact.
    constexpr auto Unbound = std::array { instruction(DmbIsh, {}).step, resultInNoRegister().step };
    STATIC_CHECK_FALSE(isoline::compiler::arm64::bindsNoRegisterOnlyUnderFacts(Unbound));
    STATIC_CHECK(isoline::compiler::arm64::stepRow(isoline::compiler::arm64::StepRowId::Store).result
                 == RowResult::None);
    STATIC_CHECK(isoline::compiler::arm64::stepRow(isoline::compiler::arm64::StepRowId::CheckMemory).result
                 == RowResult::Defined);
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
constexpr auto ConstantsAndSameRegisters = std::to_array<OldCode>({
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
constexpr auto SingleInstructions = std::to_array<OldCode>({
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
constexpr auto Pairs = std::to_array<OldCode>({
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
constexpr auto Divisions = std::to_array<OldCode>({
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
constexpr auto Immediates = std::to_array<OldCode>({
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
constexpr auto ArithmeticImmediates = std::to_array<OldCode>({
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
constexpr auto GuardPageAddresses = std::to_array<OldCode>({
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
constexpr auto DivisionsByConstants = std::to_array<OldCode>({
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
constexpr auto Comparisons = std::to_array<OldCode>({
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
constexpr auto ShiftsAndProducts = std::to_array<OldCode>({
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
constexpr auto Selects = std::to_array<OldCode>({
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
constexpr auto GuardAddresses = std::to_array<OldCode>({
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
constexpr auto AlignmentChecks = std::to_array<OldCode>({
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
constexpr auto TableGuards = std::to_array<OldCode>({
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
TrapIfZeroSubject vg7:u #7 vg0:u #0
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
TrapIfZeroSubject vg6:u #7 vg0:u #0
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
TrapIfZeroSubject vg7:u #7 vg0:u #0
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
TrapIfZeroSubject vg7:u #7 vg1:u #0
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
TrapIfZeroSubject vg6:u #7 vg0:u #1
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
TrapIfZeroSubject vg8:u #7 vg0:u #0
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
constexpr auto FunctionReferenceChecks = std::to_array<OldCode>({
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
constexpr auto MemoryChecks = std::to_array<OldCode>({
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
constexpr auto ArrayIndexChecks = std::to_array<OldCode>({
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
constexpr auto CsscRows = std::to_array<OldCode>({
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
constexpr auto VectorInstructions = std::to_array<OldCode>({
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
constexpr auto SwappedVectorInstructions = std::to_array<OldCode>({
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
constexpr auto VectorShiftImmediates = std::to_array<OldCode>({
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
constexpr auto VectorSequenceRows = std::to_array<OldCode>({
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
constexpr auto VectorSpecials = std::to_array<OldCode>({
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
constexpr auto ScalarFloatInstructions = std::to_array<OldCode>({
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
constexpr auto CheckedTruncations = std::to_array<OldCode>({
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
constexpr auto FloatComparisons = std::to_array<OldCode>({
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
constexpr auto FloatConstants = std::to_array<OldCode>({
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
constexpr auto CopySigns = std::to_array<OldCode>({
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
constexpr auto CanonicalizeNans = std::to_array<OldCode>({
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
constexpr auto VectorFloatInstructions = std::to_array<OldCode>({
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
constexpr auto VectorFloatSpecials = std::to_array<OldCode>({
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
    if constexpr (WithLse == Lse::Yes)
        options.features = machine::CpuFeatures {}.with(machine::CpuFeature::Lse);
    options.translation.features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    if constexpr (MemoryLayout == Layout::GuardPages)
    {
        options.translation.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                             .guardBytes = uint64_t { 32 } << 20 };
        options.optimization = testing::Optimization::Passes;
    }
    if constexpr (MemoryLayout == Layout::KnownMinimum)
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
TrapIfZeroSubject vg7:u #7 vg0:u #0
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
    // Every provider DerivationTable holds is the interpreter's and emits nothing (#541's L9 made the last
    // that emitted code steps): each names a register the selector passes, or creates one.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    using machine::ProviderEffect;
    /// Refuses what no provider asks.
    class CountingProviders final: public arm64::StepProviders
    {
      public:
        explicit CountingProviders(machine::VirtualRegister reg): _reg { reg } {}
        [[nodiscard]] machine::VirtualRegister callStub(isoline::compiler::RuntimeStub,
                                                        std::span<machine::VirtualRegister const>) override
        {
            FAIL("no provider calls a stub");
            return _reg;
        }
        void setEntryOperand(std::size_t, machine::MachineOperand const&) override
        {
            FAIL("no provider writes the Entry pseudo-instruction");
        }
        [[nodiscard]] machine::VirtualRegister operandRegisterOf(std::size_t) override { return _reg; }
        // TrapsStore and PollCallSite tell the selector a fact of the block, which no test here keeps.
        void trapsStore(machine::VirtualRegister /*countdown*/) override {}
        void addPollCallSite() override {}

        void addCallSite(uint32_t /*outgoingBytes*/) override {}

        void addDiscardedSite() override {}

        void setExceptionEdges() override {}

      private:
        machine::VirtualRegister _reg;
    };
    CHECK(arm64::effectOf(arm64::Derivation::SameAs) == ProviderEffect::EmitsNothing);
    CHECK(std::ranges::none_of(arm64::DerivationTable,
                               [](auto const& row) { return row.effect == ProviderEffect::EmitsCode; }));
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
        auto const heap =
            arm64::HeapRegisters { .view = operand, .base = operand, .start = operand, .bound = operand };
        auto const checked = arm64::CheckedObject {
            .offset = operand, .relative = operand, .pointer = operand, .length = operand
        };
        auto const step = [&] {
            switch (provider.derivation)
            {
                case arm64::Derivation::Reserved: return reserve(General0).step;
                case arm64::Derivation::HeapOf:
                    return derive(provider.derivation,
                                  { def(General0), def(General1), def(General2), def(General3) })
                        .step;
                case arm64::Derivation::CheckedObject:
                    return derive(provider.derivation, { def(General0), def(General1), def(General2) }).step;
                case arm64::Derivation::GuardedIndex:
                case arm64::Derivation::GuardedBase:
                case arm64::Derivation::SameAs:
                    return derive(provider.derivation, { def(General0), use(Operand0) }).step;
                case arm64::Derivation::OperandRegister: return operandRegister(General0, 4).step;
                case arm64::Derivation::StubWord:
                case arm64::Derivation::TrapsStore:
                    return derive(provider.derivation, { use(Operand0) }).step;
                case arm64::Derivation::StubResult:
                    return derive(provider.derivation, { def(General0), def(General1) }).step;
                case arm64::Derivation::ElementReserved:
                case arm64::Derivation::CallSite:
                case arm64::Derivation::DiscardedSite:
                case arm64::Derivation::ExceptionEdges:
                case arm64::Derivation::PollCallSite: return derive(provider.derivation, {}).step;
                default: return derive(provider.derivation, { def(General0) }).step;
            }
        }();
        // A call's lists: one argument, a stub's word, and two results, as a stub's, which a loop's element
        // is one of
        // (#541's L4).
        auto call = arm64::CallSpreads { .arguments = std::pmr::vector<arm64::SpreadElement>(
                                             1, arm64::SpreadElement { .reg = operand }, &memory),
                                         .results = std::pmr::vector<arm64::SpreadElement>(
                                             2, arm64::SpreadElement { .reg = operand }, &memory),
                                         .row = operand,
                                         .context = operand,
                                         .returnArea = operand };
        auto const isOfElement = provider.derivation == arm64::Derivation::ElementReserved;
        auto const inLoop =
            std::array { forEachOf(machine::SpreadRule::Results).step, step, endForEach().step };
        std::ignore = arm64::emitSteps(writer,
                                       isOfElement ? std::span<machine::Step const> { inLoop }
                                                   : std::span<machine::Step const> { &step, 1 },
                                       Facts {},
                                       arm64::StepInputs { .operands = operands,
                                                           .immediates = {},
                                                           .constants = {},
                                                           .folded = {},
                                                           .foldedOperation = std::nullopt,
                                                           .foldedCondition = std::nullopt,
                                                           .guarded = guarded,
                                                           .providers = &providers,
                                                           .heap = &heap,
                                                           .checked = &checked,
                                                           .limit = operand,
                                                           .widened = operand,
                                                           .tested = operand,
                                                           .call = &call });
        CHECK(function.instructions(block).empty());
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

namespace
{

/// How a garbage-collection case is selected: the feature lowered and translated, the function's frame kept,
/// under the Spectre guard (Guarded), without it (Unguarded), or with csdb after each clamp (Barrier).
enum class GcSelection : uint8_t
{
    Guarded,
    Unguarded,
    Barrier,
};

/// Function @p codeIndex's selection under @p selection, garbage collection lowered and translated.
SelectionOptions gcOptionsOf(uint32_t codeIndex, GcSelection selection)
{
    auto options = SelectionOptions { .frame = testing::FrameRewrite::None };
    options.translation.codeIndex = codeIndex;
    options.translation.features =
        isoline::compiler::translatedFeatures().with(isoline::Feature::GarbageCollection);
    options.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::Arm64)
                          .with(isoline::Feature::GarbageCollection);
    options.spectre = selection == GcSelection::Unguarded ? SpectreGuard::Disabled : SpectreGuard::Enabled;
    options.speculationBarrier =
        selection == GcSelection::Barrier ? SpeculationBarrier::AfterClamp : SpeculationBarrier::None;
    return options;
}

/// A garbage-collection function pinned by what the C++ emitters printed (#540): a module, the function's
/// code index, how it is selected, and the function printed from the tree before the conversion.
struct OldGcCode
{
    std::string_view name;    ///< What it selects.
    std::string_view wat;     ///< The module.
    uint32_t codeIndex;       ///< The function.
    GcSelection selection;    ///< How it is selected.
    std::string_view printed; ///< Its function, printed from the old emitters.
};

/// Fields of every width and type, sign- and zero-extended, at once; casts to defined struct and function
/// types, nullable or not, and to abstract heaps; the view conversions; struct.new_default of no fields,
/// array.new_fixed of none; array lengths and copies; br_on_cast_fail; the same field twice.
constexpr auto ExtraGcModule = std::string_view {
    R"((module
  (type $p (struct (field (mut i8)) (field (mut i16)) (field (mut f32)) (field (mut f64)) (field (mut anyref)) (field (mut i64))))
  (type $e (struct))
  (type $s (sub (struct (field (mut i32)))))
  (type $f
  (func (result i32)))
  (type $b (array (mut i8)))
  (type $a (array (mut i32)))
  (func $g
  (type $f) (i32.const 1))
  (elem declare func $g)
  (func (param (ref $p) i32 f32 f64 anyref i64) (result i32) (struct.set $p 0 (local.get 0) (local.get 1)) (struct.set $p 1 (local.get 0) (local.get 1)) (struct.set $p 2 (local.get 0) (local.get 2)) (struct.set $p 3 (local.get 0) (local.get 3)) (struct.set $p 4 (local.get 0) (local.get 4)) (struct.set $p 5 (local.get 0) (local.get 5)) (i32.add (i32.add (struct.get_s $p 0 (local.get 0)) (struct.get_u $p 1 (local.get 0))) (i32.add (i32.trunc_f32_s (struct.get $p 2 (local.get 0))) (i32.add (i32.trunc_f64_s (struct.get $p 3 (local.get 0))) (i32.add (ref.is_null (struct.get $p 4 (local.get 0))) (i32.wrap_i64 (struct.get $p 5 (local.get 0))))))))
  (func (param (ref $p)) (result i32) (i32.add (struct.get_u $p 0 (local.get 0)) (struct.get_s $p 1 (local.get 0))))
  (func (param anyref) (result i32) (i32.add (i32.add (ref.test (ref null $s) (local.get 0)) (ref.test (ref $s) (local.get 0))) (i32.add (ref.test (ref null struct) (local.get 0)) (ref.test (ref array) (local.get 0)))))
  (func (param funcref) (result i32) (i32.add (ref.test (ref null $f) (local.get 0)) (ref.test (ref $f) (local.get 0))))
  (func (param anyref) (result anyref) (ref.cast (ref null $s) (local.get 0)))
  (func (param externref) (result externref) (extern.convert_any (any.convert_extern (local.get 0))))
  (func (param anyref) (result externref) (extern.convert_any (local.get 0)))
  (func (param i32) (result i32) (drop (struct.new_default $e)) (drop (struct.new $e)) (drop (array.new_fixed $a 0)) (drop (array.new_fixed $b 3 (i32.const 1) (i32.const 2) (i32.const 3))) (array.len (array.new_default $b (local.get 0))))
  (func (param (ref $b) (ref $a) i32) (result i32) (i32.add (i32.add (array.get_u $b (local.get 0) (local.get 2)) (array.get_s $b (local.get 0) (local.get 2))) (i32.add (array.len (local.get 0)) (array.len (local.get 1)))))
  (func (param (ref $a) (ref $a) i32 i32 i32) (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)) (array.copy $a $a (local.get 0) (local.get 3) (local.get 0) (local.get 2) (local.get 4)))
  (func (param (ref $b) (ref $b) i32 i32 i32) (array.copy $b $b (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)) (array.fill $b (local.get 0) (local.get 2) (i32.const 7) (local.get 4)))
  (func (param anyref) (result i32) (drop (block $l (result anyref) (return (struct.get $s 0 (br_on_cast_fail $l anyref (ref $s) (local.get 0)))))) (i32.const 0))
  (func (param (ref $s)) (result i32) (i32.add (struct.get $s 0 (local.get 0)) (struct.get $s 0 (local.get 0)))) ))"
};

/// GcModule's functions and ExtraGcModule's (#540), each under the Spectre guard, and without it and with
/// csdb where the code differs.
constexpr auto GarbageCollection = std::to_array<OldGcCode>({
    { "GcModule function 1, gc",
      isoline::compiler::testing::GcModule,
      1,
      GcSelection::Guarded,
      R"(Entry #1 #1 #6
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
MoveConstant vg3:d #3072 #1
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,24]
LdrX vg6:d [vg4,-,s1,x0,f0,c-,32]
AddImmediateX vg7:d vg5:u #24 #0
SubsX pg32:d vg7:u vg6:u
CsincW vg8:d pg32:u pg32:u #8
LdrX vg9:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg9:u #1 #0
CsincW vg10:d pg32:u pg32:u #3
LdrX vg11:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg12:u #0 #0
CsincW vg13:d pg32:u pg32:u #1
AndW vg14:d vg8:u vg10:u
AndW vg15:d vg14:u vg13:u
MoveConstant vg16:d #1796 #1
AddShiftedX vg17:d vg16:u vg5:u #0 #32
SubImmediateX vg18:d vg9:u #1 #0
SubsImmediateW pg32:d vg15:u #0 #0
CselX vg19:d vg17:u pg32:u #1
CselX vg20:d vg7:u vg5:u #1
CselX vg21:d vg18:u vg9:u #1
StrX vg20:u [vg4,-,s1,x0,f0,c-,24]
StrX vg21:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg19:u #255
BCond #0 ?3
B ?3
LdrX vg32:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg32,-,s1,x0,f0,c-,0]
StrX pg32:u [vg32,-,s1,x0,f0,c-,8]
StrW vg1:u [vg32,-,s1,x0,f0,c-,0]
UbfmX vg33:d vg3:u #0 #15
StrX vg33:u [vg32,-,s1,x0,f0,c-,16]
UbfmX vg34:d vg3:u #32 #63
StrX vg34:u [vg32,-,s1,x0,f0,c-,24]
MoveConstant vg35:d #539 #1
MoveConstant vg36:d #0 #1
MoveConstant vg37:d #0 #1
OrrX vg38:d pg32:u pg28:u
OrrX vg39:d pg32:u pg27:u
CallStub #26 vg38:u vg39:u vg35:u vg36:u vg37:u #0 #0 #0 ?6 vg40:d vg41:d
TrapIfPending vg40:u
B ?3
LdrX vg22:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg23:d [vg22,-,s1,x0,f0,c-,0]
LdrW vg24:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg25:d [vg22,-,s1,x0,f0,c-,16]
UbfmX vg26:d vg19:u #32 #63
SubW vg27:d vg26:u vg24:u
AddImmediateX vg28:d vg27:u #24 #0
SubsX pg32:d vg28:u vg25:u
TrapIf #8 #28
AddExtendedX vg29:d vg23:u vg26:u #2
SturX vg3:u [vg29,-,s1,x0,f0,c-,16]
SturW vg1:u [vg29,-,s1,x0,f0,c-,8]
LdrX vg30:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg31:d [vg30,-,s1,x0,f0,c-,0]
SturW vg31:u [vg29,-,s1,x0,f0,c-,0]
B ?3
LdrX vg43:d [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg42:u #255
TrapIf #0 #24
LdrX vg44:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg45:d [vg44,-,s1,x0,f0,c-,0]
LdrW vg46:d [vg44,-,s1,x0,f0,c-,8]
LdrX vg47:d [vg44,-,s1,x0,f0,c-,16]
UbfmX vg48:d vg42:u #32 #63
SubW vg49:d vg48:u vg46:u
AddImmediateX vg50:d vg49:u #24 #0
SubsX pg32:d vg50:u vg47:u
TrapIf #8 #28
AddExtendedX vg51:d vg45:u vg48:u #2
SturX vg42:u [vg51,-,s1,x0,f0,c-,16]
AddImmediateW vg52:d vg1:u #1 #0
SturW vg52:u [vg51,-,s1,x0,f0,c-,8]
LdurW vg53:d [vg51,-,s1,x0,f0,c-,8]
LdurX vg54:d [vg51,-,s1,x0,f0,c-,16]
AndsImmediateX pg32:d vg54:u #255
TrapIf #0 #24
UbfmX vg55:d vg54:u #32 #63
SubW vg56:d vg55:u vg46:u
AddImmediateX vg57:d vg56:u #12 #0
SubsX pg32:d vg57:u vg47:u
TrapIf #8 #28
AddExtendedX vg58:d vg45:u vg55:u #2
LdurW vg59:d [vg58,-,s1,x0,f0,c-,8]
AddW vg60:d vg53:u vg59:u
LdpX vg61:d vg62:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg63:d vg62:u #1 #0
AddImmediateX vg64:d vg61:u #6 #0
StpX vg64:u vg63:u [pg28,-,s1,x0,f0,c-,16]
Return vg60:u #0 #0 #0
)" },
    { "GcModule function 2, gc",
      isoline::compiler::testing::GcModule,
      2,
      GcSelection::Guarded,
      R"(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
MoveConstant vg3:d #3 #0
OrrW vg4:d pg32:u vg3:u
UbfmX vg5:d vg4:u #62 #61
AddImmediateX vg6:d vg5:u #23 #0
AndImmediateX vg7:d vg6:u #-8
MoveConstant vg8:d #65544 #1
SubsImmediateW pg32:d vg3:u #64 #0
CselX vg9:d vg8:u vg7:u #8
LdrX vg10:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg11:d [vg10,-,s1,x0,f0,c-,24]
LdrX vg12:d [vg10,-,s1,x0,f0,c-,32]
AddX vg13:d vg11:u vg9:u
SubsX pg32:d vg13:u vg12:u
CsincW vg14:d pg32:u pg32:u #8
AddImmediateX vg15:d vg9:u #63 #0
UbfmX vg16:d vg15:u #6 #63
LdrX vg17:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg17:u vg16:u
CsincW vg18:d pg32:u pg32:u #3
LdrX vg19:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg20:d [vg19,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg20:u #0 #0
CsincW vg21:d pg32:u pg32:u #1
AndW vg22:d vg14:u vg18:u
AndW vg23:d vg22:u vg21:u
MoveConstant vg24:d #1797 #1
AddShiftedX vg25:d vg24:u vg11:u #0 #32
SubX vg26:d vg17:u vg16:u
SubsImmediateW pg32:d vg23:u #0 #0
CselX vg27:d vg25:u pg32:u #1
CselX vg28:d vg13:u vg11:u #1
CselX vg29:d vg26:u vg17:u #1
StrX vg28:u [vg10,-,s1,x0,f0,c-,24]
StrX vg29:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg27:u #255
BCond #0 ?3
B ?3
LdrX vg58:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg58,-,s1,x0,f0,c-,0]
StrX pg32:u [vg58,-,s1,x0,f0,c-,8]
StrW vg1:u [vg58,-,s1,x0,f0,c-,0]
StrX pg32:u [vg58,-,s1,x0,f0,c-,16]
StrX pg32:u [vg58,-,s1,x0,f0,c-,24]
StrW vg3:u [vg58,-,s1,x0,f0,c-,16]
MoveConstant vg59:d #545 #1
MoveConstant vg60:d #2 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #26 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B ?3
LdrX vg30:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg31:d [vg30,-,s1,x0,f0,c-,0]
LdrW vg32:d [vg30,-,s1,x0,f0,c-,8]
LdrX vg33:d [vg30,-,s1,x0,f0,c-,16]
LdrX vg34:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg35:d [vg34,-,s1,x0,f0,c-,8]
UbfmX vg36:d vg27:u #32 #63
SubW vg37:d vg36:u vg32:u
AddImmediateX vg38:d vg37:u #4 #0
SubsX pg32:d vg38:u vg33:u
TrapIf #8 #28
AddExtendedX vg39:d vg31:u vg36:u #2
SturW vg35:u [vg39,-,s1,x0,f0,c-,0]
AddImmediateX vg40:d vg37:u #12 #0
SubsX pg32:d vg40:u vg33:u
TrapIf #8 #28
SturW vg3:u [vg39,-,s1,x0,f0,c-,8]
MoveConstant vg41:d #0 #0
B ?3
SubsImmediateW pg32:d vg42:u #3 #0
BCond #3 ?3
B ?3
LdrX vg43:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg44:d [vg43,-,s1,x0,f0,c-,0]
LdrW vg45:d [vg43,-,s1,x0,f0,c-,8]
LdrX vg46:d [vg43,-,s1,x0,f0,c-,16]
UbfmX vg47:d vg27:u #32 #63
SubW vg48:d vg47:u vg45:u
AddImmediateX vg49:d vg48:u #16 #0
SubsX pg32:d vg49:u vg46:u
TrapIf #8 #28
AddExtendedX vg50:d vg44:u vg47:u #2
LdrW vg51:d [vg50,-,s1,x0,f0,c-,8]
SubsW pg32:d vg42:u vg51:u
TrapIf #2 #23
CselW vg52:d vg42:u pg32:u #3
AddShiftedX vg53:d vg48:u vg52:u #0 #2
AddImmediateX vg54:d vg53:u #20 #0
SubsX pg32:d vg54:u vg46:u
TrapIf #8 #28
AddShiftedX vg55:d vg44:u vg52:u #0 #2
AddExtendedX vg56:d vg55:u vg47:u #2
SturW vg1:u [vg56,-,s1,x0,f0,c-,16]
AddImmediateW vg57:d vg42:u #1 #0
B ?3
B ?3
LdrX vg67:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg68:d #0 #0
MoveConstant vg69:d #5 #0
AndsImmediateX pg32:d vg66:u #255
TrapIf #0 #25
LdrX vg70:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg71:d [vg70,-,s1,x0,f0,c-,0]
LdrW vg72:d [vg70,-,s1,x0,f0,c-,8]
LdrX vg73:d [vg70,-,s1,x0,f0,c-,16]
UbfmX vg74:d vg66:u #32 #63
SubW vg75:d vg74:u vg72:u
AddImmediateX vg76:d vg75:u #16 #0
SubsX pg32:d vg76:u vg73:u
TrapIf #8 #28
AddExtendedX vg77:d vg71:u vg74:u #2
LdrW vg78:d [vg77,-,s1,x0,f0,c-,8]
SubsW pg32:d vg68:u vg78:u
TrapIf #2 #23
CselW vg79:d vg68:u pg32:u #3
AddShiftedX vg80:d vg75:u vg79:u #0 #2
AddImmediateX vg81:d vg80:u #20 #0
SubsX pg32:d vg81:u vg73:u
TrapIf #8 #28
AddShiftedX vg82:d vg71:u vg79:u #0 #2
AddExtendedX vg83:d vg82:u vg74:u #2
SturW vg69:u [vg83,-,s1,x0,f0,c-,16]
MoveConstant vg84:d #2 #0
OrrW vg85:d pg32:u vg84:u
UbfmX vg86:d vg85:u #62 #61
AddImmediateX vg87:d vg86:u #23 #0
AndImmediateX vg88:d vg87:u #-8
LdrX vg89:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg90:d [vg89,-,s1,x0,f0,c-,24]
LdrX vg91:d [vg89,-,s1,x0,f0,c-,32]
AddX vg92:d vg90:u vg88:u
SubsX pg32:d vg92:u vg91:u
CsincW vg93:d pg32:u pg32:u #8
AddImmediateX vg94:d vg88:u #63 #0
UbfmX vg95:d vg94:u #6 #63
LdrX vg96:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg96:u vg95:u
CsincW vg97:d pg32:u pg32:u #3
LdrX vg98:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg99:d [vg98,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg99:u #0 #0
CsincW vg100:d pg32:u pg32:u #1
AndW vg101:d vg93:u vg97:u
AndW vg102:d vg101:u vg100:u
MoveConstant vg103:d #1797 #1
AddShiftedX vg104:d vg103:u vg90:u #0 #32
SubX vg105:d vg96:u vg95:u
SubsImmediateW pg32:d vg102:u #0 #0
CselX vg106:d vg104:u pg32:u #1
CselX vg107:d vg92:u vg90:u #1
CselX vg108:d vg105:u vg96:u #1
StrX vg107:u [vg89,-,s1,x0,f0,c-,24]
StrX vg108:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg106:u #255
BCond #0 ?3
B ?3
LdrX vg120:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg120,-,s1,x0,f0,c-,0]
StrX pg32:u [vg120,-,s1,x0,f0,c-,8]
StrW vg84:u [vg120,-,s1,x0,f0,c-,0]
MoveConstant vg121:d #546 #1
MoveConstant vg122:d #2 #1
MoveConstant vg123:d #0 #1
OrrX vg124:d pg32:u pg28:u
OrrX vg125:d pg32:u pg27:u
CallStub #26 vg124:u vg125:u vg121:u vg122:u vg123:u #0 #0 #0 ?6 vg126:d vg127:d
TrapIfPending vg126:u
B ?3
LdrX vg109:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg110:d [vg109,-,s1,x0,f0,c-,0]
LdrW vg111:d [vg109,-,s1,x0,f0,c-,8]
LdrX vg112:d [vg109,-,s1,x0,f0,c-,16]
LdrX vg113:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg114:d [vg113,-,s1,x0,f0,c-,8]
UbfmX vg115:d vg106:u #32 #63
SubW vg116:d vg115:u vg111:u
AddImmediateX vg117:d vg116:u #4 #0
SubsX pg32:d vg117:u vg112:u
TrapIf #8 #28
AddExtendedX vg118:d vg110:u vg115:u #2
SturW vg114:u [vg118,-,s1,x0,f0,c-,0]
AddImmediateX vg119:d vg116:u #12 #0
SubsX pg32:d vg119:u vg112:u
TrapIf #8 #28
SturW vg84:u [vg118,-,s1,x0,f0,c-,8]
B ?3
LdrX vg129:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg130:d #4294967295 #0
MoveConstant vg131:d #2 #0
LdrX vg132:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg133:d [vg132,-,s1,x0,f0,c-,24]
LdrX vg134:d [vg132,-,s1,x0,f0,c-,32]
AddImmediateX vg135:d vg133:u #24 #0
SubsX pg32:d vg135:u vg134:u
CsincW vg136:d pg32:u pg32:u #8
LdrX vg137:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg137:u #1 #0
CsincW vg138:d pg32:u pg32:u #3
LdrX vg139:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg140:d [vg139,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg140:u #0 #0
CsincW vg141:d pg32:u pg32:u #1
AndW vg142:d vg136:u vg138:u
AndW vg143:d vg142:u vg141:u
MoveConstant vg144:d #1797 #1
AddShiftedX vg145:d vg144:u vg133:u #0 #32
SubImmediateX vg146:d vg137:u #1 #0
SubsImmediateW pg32:d vg143:u #0 #0
CselX vg147:d vg145:u pg32:u #1
CselX vg148:d vg135:u vg133:u #1
CselX vg149:d vg146:u vg137:u #1
StrX vg148:u [vg132,-,s1,x0,f0,c-,24]
StrX vg149:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg147:u #255
BCond #0 ?3
B ?3
LdrX vg164:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg164,-,s1,x0,f0,c-,0]
StrX pg32:u [vg164,-,s1,x0,f0,c-,8]
StrW vg130:u [vg164,-,s1,x0,f0,c-,0]
StrX pg32:u [vg164,-,s1,x0,f0,c-,16]
StrX pg32:u [vg164,-,s1,x0,f0,c-,24]
StrW vg131:u [vg164,-,s1,x0,f0,c-,16]
MoveConstant vg165:d #547 #1
MoveConstant vg166:d #3 #1
MoveConstant vg167:d #2 #1
OrrX vg168:d pg32:u pg28:u
OrrX vg169:d pg32:u pg27:u
CallStub #26 vg168:u vg169:u vg165:u vg166:u vg167:u #0 #0 #0 ?6 vg170:d vg171:d
TrapIfPending vg170:u
B ?3
LdrX vg150:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg151:d [vg150,-,s1,x0,f0,c-,0]
LdrW vg152:d [vg150,-,s1,x0,f0,c-,8]
LdrX vg153:d [vg150,-,s1,x0,f0,c-,16]
LdrX vg154:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg155:d [vg154,-,s1,x0,f0,c-,12]
UbfmX vg156:d vg147:u #32 #63
SubW vg157:d vg156:u vg152:u
AddImmediateX vg158:d vg157:u #4 #0
SubsX pg32:d vg158:u vg153:u
TrapIf #8 #28
AddExtendedX vg159:d vg151:u vg156:u #2
SturW vg155:u [vg159,-,s1,x0,f0,c-,0]
MoveConstant vg160:d #2 #0
AddImmediateX vg161:d vg157:u #12 #0
SubsX pg32:d vg161:u vg153:u
TrapIf #8 #28
SturW vg160:u [vg159,-,s1,x0,f0,c-,8]
AddImmediateX vg162:d vg157:u #18 #0
SubsX pg32:d vg162:u vg153:u
TrapIf #8 #28
SturH vg130:u [vg159,-,s1,x0,f0,c-,16]
AddImmediateX vg163:d vg157:u #20 #0
SubsX pg32:d vg163:u vg153:u
TrapIf #8 #28
SturH vg131:u [vg159,-,s1,x0,f0,c-,18]
B ?3
LdrX vg173:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg174:d #0 #0
MoveConstant vg175:d #2 #0
LdrX vg176:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg176,-,s1,x0,f0,c-,0]
StrX pg32:u [vg176,-,s1,x0,f0,c-,8]
StrW vg174:u [vg176,-,s1,x0,f0,c-,0]
StrX pg32:u [vg176,-,s1,x0,f0,c-,16]
StrX pg32:u [vg176,-,s1,x0,f0,c-,24]
StrW vg175:u [vg176,-,s1,x0,f0,c-,16]
MoveConstant vg177:d #548 #1
MoveConstant vg178:d #2 #1
MoveConstant vg179:d #0 #1
OrrX vg180:d pg32:u pg28:u
OrrX vg181:d pg32:u pg27:u
CallStub #26 vg180:u vg181:u vg177:u vg178:u vg179:u #0 #0 #0 ?6 vg182:d vg183:d
TrapIfPending vg182:u
LdrX vg184:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg185:d #1 #0
MoveConstant vg186:d #9 #0
MoveConstant vg187:d #1 #0
LdrX vg188:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg189:d vg66:u #0 #15
StrX vg189:u [vg188,-,s1,x0,f0,c-,0]
UbfmX vg190:d vg66:u #32 #63
StrX vg190:u [vg188,-,s1,x0,f0,c-,8]
StrX pg32:u [vg188,-,s1,x0,f0,c-,16]
StrX pg32:u [vg188,-,s1,x0,f0,c-,24]
StrW vg185:u [vg188,-,s1,x0,f0,c-,16]
StrX pg32:u [vg188,-,s1,x0,f0,c-,32]
StrX pg32:u [vg188,-,s1,x0,f0,c-,40]
StrW vg186:u [vg188,-,s1,x0,f0,c-,32]
StrX pg32:u [vg188,-,s1,x0,f0,c-,48]
StrX pg32:u [vg188,-,s1,x0,f0,c-,56]
StrW vg187:u [vg188,-,s1,x0,f0,c-,48]
MoveConstant vg191:d #555 #1
MoveConstant vg192:d #2 #1
MoveConstant vg193:d #0 #1
OrrX vg194:d pg32:u pg28:u
OrrX vg195:d pg32:u pg27:u
CallStub #27 vg194:u vg195:u vg191:u vg192:u vg193:u #0 #0 #0 ?6 vg196:d vg197:d
TrapIfPending vg196:u
LdrX vg198:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg199:d #2 #0
MoveConstant vg200:d #0 #0
MoveConstant vg201:d #1 #0
LdrX vg202:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg203:d [vg202,-,s1,x0,f0,c-,0]
LdrW vg204:d [vg202,-,s1,x0,f0,c-,8]
LdrX vg205:d [vg202,-,s1,x0,f0,c-,16]
UbfmX vg206:d vg66:u #32 #63
SubW vg207:d vg206:u vg204:u
AddImmediateX vg208:d vg207:u #16 #0
SubsX pg32:d vg208:u vg205:u
TrapIf #8 #28
AddExtendedX vg209:d vg203:u vg206:u #2
LdrW vg210:d [vg209,-,s1,x0,f0,c-,8]
AddShiftedX vg211:d vg207:u vg210:u #0 #2
AddImmediateX vg212:d vg211:u #16 #0
SubsX pg32:d vg212:u vg205:u
TrapIf #8 #28
AddShiftedX vg213:d vg207:u vg210:u #0 #2
AddImmediateX vg214:d vg213:u #16 #0
SubsX pg32:d vg214:u vg205:u
TrapIf #8 #28
OrrW vg215:d pg32:u vg199:u
OrrW vg216:d pg32:u vg200:u
OrrW vg217:d pg32:u vg201:u
AddX vg218:d vg215:u vg217:u
SubsX pg32:d vg218:u vg210:u
CsincW vg219:d pg32:u pg32:u #8
AddX vg220:d vg216:u vg217:u
SubsX pg32:d vg220:u vg210:u
CsincW vg221:d pg32:u pg32:u #8
SubImmediateX vg222:d vg217:u #1 #0
MoveConstant vg223:d #16383 #1
SubsX pg32:d vg222:u vg223:u
CsincW vg224:d pg32:u pg32:u #8
LdrX vg225:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg225:u #0 #0
CsincW vg226:d pg32:u pg32:u #0
LdrX vg227:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg228:d [vg227,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg228:u #0 #0
CsincW vg229:d pg32:u pg32:u #1
AndW vg230:d vg219:u vg221:u
AndW vg231:d vg230:u vg224:u
AndW vg232:d vg231:u vg226:u
AndW vg233:d vg232:u vg229:u
SubX vg234:d vg225:u vg233:u
StrX vg234:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg235:d vg217:u #62 #61
SubsImmediateW pg32:d vg233:u #0 #0
CselX vg236:d vg235:u pg32:u #1
AddShiftedX vg237:d vg206:u vg215:u #0 #2
AddImmediateX vg238:d vg237:u #16 #0
AddShiftedX vg239:d vg206:u vg216:u #0 #2
AddImmediateX vg240:d vg239:u #16 #0
OrrX vg241:d pg32:u pg28:u
OrrX vg242:d pg32:u pg27:u
CallStub #29 vg241:u vg242:u vg238:u vg240:u vg236:u #0 #0 #0 ?6 vg243:d vg244:d
TrapIfPending vg243:u
CbnzW vg233:u ?3
B ?3
LdrX vg257:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg258:d #0 #0
MoveConstant vg259:d #8 #0
MoveConstant vg260:d #1 #0
LdrX vg261:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg262:d vg66:u #0 #15
StrX vg262:u [vg261,-,s1,x0,f0,c-,0]
UbfmX vg263:d vg66:u #32 #63
StrX vg263:u [vg261,-,s1,x0,f0,c-,8]
StrX pg32:u [vg261,-,s1,x0,f0,c-,16]
StrX pg32:u [vg261,-,s1,x0,f0,c-,24]
StrW vg258:u [vg261,-,s1,x0,f0,c-,16]
StrX pg32:u [vg261,-,s1,x0,f0,c-,32]
StrX pg32:u [vg261,-,s1,x0,f0,c-,40]
StrW vg259:u [vg261,-,s1,x0,f0,c-,32]
StrX pg32:u [vg261,-,s1,x0,f0,c-,48]
StrX pg32:u [vg261,-,s1,x0,f0,c-,56]
StrW vg260:u [vg261,-,s1,x0,f0,c-,48]
MoveConstant vg264:d #557 #1
MoveConstant vg265:d #2 #1
MoveConstant vg266:d #0 #1
OrrX vg267:d pg32:u pg28:u
OrrX vg268:d pg32:u pg27:u
CallStub #27 vg267:u vg268:u vg264:u vg265:u vg266:u #0 #0 #0 ?6 vg269:d vg270:d
TrapIfPending vg269:u
LdrX vg271:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg272:d #0 #0
LdrX vg273:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg274:d [vg273,-,s1,x0,f0,c-,0]
LdrW vg275:d [vg273,-,s1,x0,f0,c-,8]
LdrX vg276:d [vg273,-,s1,x0,f0,c-,16]
UbfmX vg277:d vg66:u #32 #63
SubW vg278:d vg277:u vg275:u
AddImmediateX vg279:d vg278:u #16 #0
SubsX pg32:d vg279:u vg276:u
TrapIf #8 #28
AddExtendedX vg280:d vg274:u vg277:u #2
LdrW vg281:d [vg280,-,s1,x0,f0,c-,8]
SubsW pg32:d vg272:u vg281:u
TrapIf #2 #23
CselW vg282:d vg272:u pg32:u #3
AddShiftedX vg283:d vg278:u vg282:u #0 #2
AddImmediateX vg284:d vg283:u #20 #0
SubsX pg32:d vg284:u vg276:u
TrapIf #8 #28
AddShiftedX vg285:d vg274:u vg282:u #0 #2
AddExtendedX vg286:d vg285:u vg277:u #2
LdurW vg287:d [vg286,-,s1,x0,f0,c-,16]
MoveConstant vg288:d #1 #0
SubsW pg32:d vg288:u vg281:u
TrapIf #2 #23
CselW vg289:d vg288:u pg32:u #3
AddShiftedX vg290:d vg278:u vg289:u #0 #2
AddImmediateX vg291:d vg290:u #20 #0
SubsX pg32:d vg291:u vg276:u
TrapIf #8 #28
AddShiftedX vg292:d vg274:u vg289:u #0 #2
AddExtendedX vg293:d vg292:u vg277:u #2
LdurW vg294:d [vg293,-,s1,x0,f0,c-,16]
MoveConstant vg295:d #10 #0
MaddW vg296:d vg294:u vg295:u vg287:u
MoveConstant vg297:d #2 #0
SubsW pg32:d vg297:u vg281:u
TrapIf #2 #23
CselW vg298:d vg297:u pg32:u #3
AddShiftedX vg299:d vg278:u vg298:u #0 #2
AddImmediateX vg300:d vg299:u #20 #0
SubsX pg32:d vg300:u vg276:u
TrapIf #8 #28
AddShiftedX vg301:d vg274:u vg298:u #0 #2
AddExtendedX vg302:d vg301:u vg277:u #2
LdurW vg303:d [vg302,-,s1,x0,f0,c-,16]
MoveConstant vg304:d #100 #0
MaddW vg305:d vg303:u vg304:u vg296:u
MoveConstant vg306:d #0 #0
AndsImmediateX pg32:d vg172:u #255
TrapIf #0 #25
UbfmX vg307:d vg172:u #32 #63
SubW vg308:d vg307:u vg275:u
AddImmediateX vg309:d vg308:u #16 #0
SubsX pg32:d vg309:u vg276:u
TrapIf #8 #28
AddExtendedX vg310:d vg274:u vg307:u #2
LdrW vg311:d [vg310,-,s1,x0,f0,c-,8]
SubsW pg32:d vg306:u vg311:u
TrapIf #2 #23
CselW vg312:d vg306:u pg32:u #3
AddShiftedX vg313:d vg308:u vg312:u #0 #1
AddImmediateX vg314:d vg313:u #18 #0
SubsX pg32:d vg314:u vg276:u
TrapIf #8 #28
AddShiftedX vg315:d vg274:u vg312:u #0 #1
AddExtendedX vg316:d vg315:u vg307:u #2
LdurshW vg317:d [vg316,-,s1,x0,f0,c-,16]
AddW vg318:d vg281:u vg317:u
AddW vg319:d vg305:u vg318:u
LdpX vg320:d vg321:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg322:d vg321:u #1 #0
AddImmediateX vg323:d vg320:u #9 #0
StpX vg323:u vg322:u [pg28,-,s1,x0,f0,c-,16]
Return vg319:u #0 #0 #0
B ?3
LdrX vg245:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg246:d vg66:u #0 #15
StrX vg246:u [vg245,-,s1,x0,f0,c-,0]
UbfmX vg247:d vg66:u #32 #63
StrX vg247:u [vg245,-,s1,x0,f0,c-,8]
StrX pg32:u [vg245,-,s1,x0,f0,c-,16]
StrX pg32:u [vg245,-,s1,x0,f0,c-,24]
StrW vg199:u [vg245,-,s1,x0,f0,c-,16]
UbfmX vg248:d vg66:u #0 #15
StrX vg248:u [vg245,-,s1,x0,f0,c-,32]
UbfmX vg249:d vg66:u #32 #63
StrX vg249:u [vg245,-,s1,x0,f0,c-,40]
StrX pg32:u [vg245,-,s1,x0,f0,c-,48]
StrX pg32:u [vg245,-,s1,x0,f0,c-,56]
StrW vg200:u [vg245,-,s1,x0,f0,c-,48]
StrX pg32:u [vg245,-,s1,x0,f0,c-,64]
StrX pg32:u [vg245,-,s1,x0,f0,c-,72]
StrW vg201:u [vg245,-,s1,x0,f0,c-,64]
MoveConstant vg250:d #556 #1
MoveConstant vg251:d #2 #1
MoveConstant vg252:d #2 #1
OrrX vg253:d pg32:u pg28:u
OrrX vg254:d pg32:u pg27:u
CallStub #27 vg253:u vg254:u vg250:u vg251:u vg252:u #0 #0 #0 ?6 vg255:d vg256:d
TrapIfPending vg255:u
B ?3
)" },
    { "GcModule function 3, gc",
      isoline::compiler::testing::GcModule,
      3,
      GcSelection::Guarded,
      R"(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
CbnzW vg1:u ?3
B ?3
MoveConstant vg7:d #1 #0
MoveConstant vg8:d #3072 #1
MoveConstant vg9:d #2 #1
LdrX vg10:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg11:d [vg10,-,s1,x0,f0,c-,24]
LdrX vg12:d [vg10,-,s1,x0,f0,c-,32]
AddImmediateX vg13:d vg11:u #32 #0
SubsX pg32:d vg13:u vg12:u
CsincW vg14:d pg32:u pg32:u #8
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg15:u #1 #0
CsincW vg16:d pg32:u pg32:u #3
LdrX vg17:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg18:d [vg17,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg18:u #0 #0
CsincW vg19:d pg32:u pg32:u #1
AndW vg20:d vg14:u vg16:u
AndW vg21:d vg20:u vg19:u
MoveConstant vg22:d #1796 #1
AddShiftedX vg23:d vg22:u vg11:u #0 #32
SubImmediateX vg24:d vg15:u #1 #0
SubsImmediateW pg32:d vg21:u #0 #0
CselX vg25:d vg23:u pg32:u #1
CselX vg26:d vg13:u vg11:u #1
CselX vg27:d vg24:u vg15:u #1
StrX vg26:u [vg10,-,s1,x0,f0,c-,24]
StrX vg27:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg25:u #255
BCond #0 ?3
B ?3
MoveConstant vg3:d #5 #0
UbfmX vg4:d vg3:u #32 #30
MoveConstant vg6:d #1798 #1
OrrX vg5:d vg4:u vg6:u
B ?3
LdrX vg52:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg53:d [vg52,-,s1,x0,f0,c-,0]
LdrW vg54:d [vg52,-,s1,x0,f0,c-,8]
LdrX vg55:d [vg52,-,s1,x0,f0,c-,16]
LdrX vg56:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg57:d [vg56,-,s1,x0,f0,c-,0]
UbfmX vg58:d vg50:u #0 #7
AddImmediateX vg59:d vg52:u #48 #0
SubImmediateW vg60:d vg58:u #4 #0
UbfmX vg61:d vg50:u #32 #63
SubW vg62:d vg61:u vg54:u
AddImmediateX vg63:d vg62:u #8 #0
AddExtendedX vg64:d vg53:u vg61:u #2
SubsImmediateW pg32:d vg60:u #1 #0
CselX vg65:d vg64:u vg59:u #9
CselX vg66:d vg63:u pg32:u #9
SubsX pg32:d vg66:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg60:u #1 #0
CsincW vg67:d pg32:u pg32:u #8
LdrW vg68:d [vg65,-,s1,x0,f0,c-,0]
LdrX vg69:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg70:d vg69:u vg68:u #0 #4
LdrW vg71:d [vg70,-,s1,x0,f0,c-,8]
LdrX vg72:d [vg70,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg71:u #0 #0
CsincW vg73:d pg32:u pg32:u #3
MoveConstant vg74:d #0 #1
CselX vg75:d vg74:u pg32:u #2
LdrWRegister vg76:d [vg72,vg75,s4,x0,f0,c-,0]
SubsW pg32:d vg76:u vg57:u
CsincW vg77:d pg32:u pg32:u #1
AndW vg78:d vg73:u vg77:u
AndW vg79:d vg78:u vg67:u
UbfmX vg80:d vg50:u #0 #7
MoveConstant vg82:d #113 #1
LsrvW vg81:d vg82:u vg80:u
AndImmediateW vg83:d vg81:u #1
AddShiftedW vg84:d vg79:u vg83:u #0 #1
LdrX vg85:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg86:d [vg85,-,s1,x0,f0,c-,8]
UbfmX vg87:d vg50:u #0 #7
AddImmediateX vg88:d vg52:u #48 #0
SubImmediateW vg89:d vg87:u #4 #0
UbfmX vg90:d vg50:u #32 #63
SubW vg91:d vg90:u vg54:u
AddImmediateX vg92:d vg91:u #8 #0
AddExtendedX vg93:d vg53:u vg90:u #2
SubsImmediateW pg32:d vg89:u #1 #0
CselX vg94:d vg93:u vg88:u #9
CselX vg95:d vg92:u pg32:u #9
SubsX pg32:d vg95:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg89:u #1 #0
CsincW vg96:d pg32:u pg32:u #8
LdrW vg97:d [vg94,-,s1,x0,f0,c-,0]
LdrX vg98:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg99:d vg98:u vg97:u #0 #4
LdrW vg100:d [vg99,-,s1,x0,f0,c-,8]
LdrX vg101:d [vg99,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg100:u #0 #0
CsincW vg102:d pg32:u pg32:u #3
MoveConstant vg103:d #0 #1
CselX vg104:d vg103:u pg32:u #2
LdrWRegister vg105:d [vg101,vg104,s4,x0,f0,c-,0]
SubsW pg32:d vg105:u vg86:u
CsincW vg106:d pg32:u pg32:u #1
AndW vg107:d vg102:u vg106:u
AndW vg108:d vg107:u vg96:u
LdrX vg109:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg110:d [vg109,-,s1,x0,f0,c-,0]
MoveConstant vg111:d #1 #1
OrrShiftedX vg112:d vg111:u vg110:u #0 #32
LdrX vg113:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg114:d [vg113,-,s1,x0,f0,c-,20]
LdrX vg115:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg116:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg117:d vg112:u #0 #7
AddImmediateX vg118:d vg52:u #48 #0
UbfmX vg119:d vg112:u #32 #63
AddShiftedX vg120:d vg115:u vg119:u #0 #5
SubsX pg32:d vg119:u vg116:u
CselX vg121:d vg120:u pg32:u #3
UbfmX vg122:d vg112:u #0 #7
SubsImmediateX pg32:d vg122:u #1 #0
CselX vg123:d vg121:u pg32:u #0
AddImmediateX vg124:d vg123:u #16 #0
SubsImmediateX pg32:d vg123:u #0 #0
CselX vg125:d vg124:u vg118:u #1
SubsImmediateW pg32:d vg117:u #1 #0
CsincW vg126:d pg32:u pg32:u #1
LdrW vg127:d [vg125,-,s1,x0,f0,c-,0]
LdrX vg128:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg129:d vg128:u vg127:u #0 #4
LdrW vg130:d [vg129,-,s1,x0,f0,c-,8]
LdrX vg131:d [vg129,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg130:u #0 #0
CsincW vg132:d pg32:u pg32:u #3
MoveConstant vg133:d #0 #1
CselX vg134:d vg133:u pg32:u #2
LdrWRegister vg135:d [vg131,vg134,s4,x0,f0,c-,0]
SubsW pg32:d vg135:u vg114:u
CsincW vg136:d pg32:u pg32:u #1
AndW vg137:d vg132:u vg136:u
AndW vg138:d vg137:u vg126:u
UbfmW vg139:d vg138:u #29 #28
UbfmX vg140:d vg50:u #0 #7
MoveConstant vg142:d #64 #1
LsrvW vg141:d vg142:u vg140:u
AndImmediateW vg143:d vg141:u #1
AddShiftedW vg144:d vg139:u vg143:u #0 #4
AddShiftedW vg145:d vg144:u vg108:u #0 #2
AddW vg146:d vg84:u vg145:u
LdpX vg147:d vg148:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg149:d vg148:u #1 #0
AddImmediateX vg150:d vg147:u #9 #0
StpX vg150:u vg149:u [pg28,-,s1,x0,f0,c-,16]
Return vg146:u #0 #0 #0
LdrX vg38:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg38,-,s1,x0,f0,c-,0]
StrX pg32:u [vg38,-,s1,x0,f0,c-,8]
StrW vg7:u [vg38,-,s1,x0,f0,c-,0]
UbfmX vg39:d vg8:u #0 #15
StrX vg39:u [vg38,-,s1,x0,f0,c-,16]
UbfmX vg40:d vg8:u #32 #63
StrX vg40:u [vg38,-,s1,x0,f0,c-,24]
StrX pg32:u [vg38,-,s1,x0,f0,c-,32]
StrX pg32:u [vg38,-,s1,x0,f0,c-,40]
StrX vg9:u [vg38,-,s1,x0,f0,c-,32]
MoveConstant vg41:d #539 #1
MoveConstant vg42:d #1 #1
MoveConstant vg43:d #0 #1
OrrX vg44:d pg32:u pg28:u
OrrX vg45:d pg32:u pg27:u
CallStub #26 vg44:u vg45:u vg41:u vg42:u vg43:u #0 #0 #0 ?6 vg46:d vg47:d
TrapIfPending vg46:u
B ?3
LdrX vg28:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg29:d [vg28,-,s1,x0,f0,c-,0]
LdrW vg30:d [vg28,-,s1,x0,f0,c-,8]
LdrX vg31:d [vg28,-,s1,x0,f0,c-,16]
UbfmX vg32:d vg25:u #32 #63
SubW vg33:d vg32:u vg30:u
AddImmediateX vg34:d vg33:u #32 #0
SubsX pg32:d vg34:u vg31:u
TrapIf #8 #28
AddExtendedX vg35:d vg29:u vg32:u #2
SturX vg9:u [vg35,-,s1,x0,f0,c-,24]
SturX vg8:u [vg35,-,s1,x0,f0,c-,16]
SturW vg7:u [vg35,-,s1,x0,f0,c-,8]
LdrX vg36:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg37:d [vg36,-,s1,x0,f0,c-,4]
SturW vg37:u [vg35,-,s1,x0,f0,c-,0]
B ?3
LdrX vg49:d [pg28,-,s1,x0,f0,c-,8]
B ?3
)" },
    { "GcModule function 3, gc nospectre",
      isoline::compiler::testing::GcModule,
      3,
      GcSelection::Unguarded,
      R"(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
CbnzW vg1:u ?3
B ?3
MoveConstant vg7:d #1 #0
MoveConstant vg8:d #3072 #1
MoveConstant vg9:d #2 #1
LdrX vg10:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg11:d [vg10,-,s1,x0,f0,c-,24]
LdrX vg12:d [vg10,-,s1,x0,f0,c-,32]
AddImmediateX vg13:d vg11:u #32 #0
SubsX pg32:d vg13:u vg12:u
CsincW vg14:d pg32:u pg32:u #8
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg15:u #1 #0
CsincW vg16:d pg32:u pg32:u #3
LdrX vg17:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg18:d [vg17,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg18:u #0 #0
CsincW vg19:d pg32:u pg32:u #1
AndW vg20:d vg14:u vg16:u
AndW vg21:d vg20:u vg19:u
MoveConstant vg22:d #1796 #1
AddShiftedX vg23:d vg22:u vg11:u #0 #32
SubImmediateX vg24:d vg15:u #1 #0
SubsImmediateW pg32:d vg21:u #0 #0
CselX vg25:d vg23:u pg32:u #1
CselX vg26:d vg13:u vg11:u #1
CselX vg27:d vg24:u vg15:u #1
StrX vg26:u [vg10,-,s1,x0,f0,c-,24]
StrX vg27:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg25:u #255
BCond #0 ?3
B ?3
MoveConstant vg3:d #5 #0
UbfmX vg4:d vg3:u #32 #30
MoveConstant vg6:d #1798 #1
OrrX vg5:d vg4:u vg6:u
B ?3
LdrX vg52:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg53:d [vg52,-,s1,x0,f0,c-,0]
LdrW vg54:d [vg52,-,s1,x0,f0,c-,8]
LdrX vg55:d [vg52,-,s1,x0,f0,c-,16]
LdrX vg56:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg57:d [vg56,-,s1,x0,f0,c-,0]
UbfmX vg58:d vg50:u #0 #7
AddImmediateX vg59:d vg52:u #48 #0
SubImmediateW vg60:d vg58:u #4 #0
UbfmX vg61:d vg50:u #32 #63
SubW vg62:d vg61:u vg54:u
AddImmediateX vg63:d vg62:u #8 #0
AddExtendedX vg64:d vg53:u vg61:u #2
SubsImmediateW pg32:d vg60:u #1 #0
CselX vg65:d vg64:u vg59:u #9
CselX vg66:d vg63:u pg32:u #9
SubsX pg32:d vg66:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg60:u #1 #0
CsincW vg67:d pg32:u pg32:u #8
LdrW vg68:d [vg65,-,s1,x0,f0,c-,0]
LdrX vg69:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg70:d vg69:u vg68:u #0 #4
LdrW vg71:d [vg70,-,s1,x0,f0,c-,8]
LdrX vg72:d [vg70,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg71:u #0 #0
CsincW vg73:d pg32:u pg32:u #3
MoveConstant vg74:d #0 #1
CselX vg75:d vg74:u pg32:u #2
LdrWRegister vg76:d [vg72,vg75,s4,x0,f0,c-,0]
SubsW pg32:d vg76:u vg57:u
CsincW vg77:d pg32:u pg32:u #1
AndW vg78:d vg73:u vg77:u
AndW vg79:d vg78:u vg67:u
UbfmX vg80:d vg50:u #0 #7
MoveConstant vg82:d #113 #1
LsrvW vg81:d vg82:u vg80:u
AndImmediateW vg83:d vg81:u #1
AddShiftedW vg84:d vg79:u vg83:u #0 #1
LdrX vg85:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg86:d [vg85,-,s1,x0,f0,c-,8]
UbfmX vg87:d vg50:u #0 #7
AddImmediateX vg88:d vg52:u #48 #0
SubImmediateW vg89:d vg87:u #4 #0
UbfmX vg90:d vg50:u #32 #63
SubW vg91:d vg90:u vg54:u
AddImmediateX vg92:d vg91:u #8 #0
AddExtendedX vg93:d vg53:u vg90:u #2
SubsImmediateW pg32:d vg89:u #1 #0
CselX vg94:d vg93:u vg88:u #9
CselX vg95:d vg92:u pg32:u #9
SubsX pg32:d vg95:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg89:u #1 #0
CsincW vg96:d pg32:u pg32:u #8
LdrW vg97:d [vg94,-,s1,x0,f0,c-,0]
LdrX vg98:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg99:d vg98:u vg97:u #0 #4
LdrW vg100:d [vg99,-,s1,x0,f0,c-,8]
LdrX vg101:d [vg99,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg100:u #0 #0
CsincW vg102:d pg32:u pg32:u #3
MoveConstant vg103:d #0 #1
CselX vg104:d vg103:u pg32:u #2
LdrWRegister vg105:d [vg101,vg104,s4,x0,f0,c-,0]
SubsW pg32:d vg105:u vg86:u
CsincW vg106:d pg32:u pg32:u #1
AndW vg107:d vg102:u vg106:u
AndW vg108:d vg107:u vg96:u
LdrX vg109:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg110:d [vg109,-,s1,x0,f0,c-,0]
MoveConstant vg111:d #1 #1
OrrShiftedX vg112:d vg111:u vg110:u #0 #32
LdrX vg113:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg114:d [vg113,-,s1,x0,f0,c-,20]
LdrX vg115:d [pg28,-,s1,x0,f0,c-,56]
UbfmX vg116:d vg112:u #0 #7
AddImmediateX vg117:d vg52:u #48 #0
UbfmX vg118:d vg112:u #32 #63
AddShiftedX vg119:d vg115:u vg118:u #0 #5
UbfmX vg120:d vg112:u #0 #7
SubsImmediateX pg32:d vg120:u #1 #0
CselX vg121:d vg119:u pg32:u #0
AddImmediateX vg122:d vg121:u #16 #0
SubsImmediateX pg32:d vg121:u #0 #0
CselX vg123:d vg122:u vg117:u #1
SubsImmediateW pg32:d vg116:u #1 #0
CsincW vg124:d pg32:u pg32:u #1
LdrW vg125:d [vg123,-,s1,x0,f0,c-,0]
LdrX vg126:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg127:d vg126:u vg125:u #0 #4
LdrW vg128:d [vg127,-,s1,x0,f0,c-,8]
LdrX vg129:d [vg127,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg128:u #0 #0
CsincW vg130:d pg32:u pg32:u #3
MoveConstant vg131:d #0 #1
CselX vg132:d vg131:u pg32:u #2
LdrWRegister vg133:d [vg129,vg132,s4,x0,f0,c-,0]
SubsW pg32:d vg133:u vg114:u
CsincW vg134:d pg32:u pg32:u #1
AndW vg135:d vg130:u vg134:u
AndW vg136:d vg135:u vg124:u
UbfmW vg137:d vg136:u #29 #28
UbfmX vg138:d vg50:u #0 #7
MoveConstant vg140:d #64 #1
LsrvW vg139:d vg140:u vg138:u
AndImmediateW vg141:d vg139:u #1
AddShiftedW vg142:d vg137:u vg141:u #0 #4
AddShiftedW vg143:d vg142:u vg108:u #0 #2
AddW vg144:d vg84:u vg143:u
LdpX vg145:d vg146:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg147:d vg146:u #1 #0
AddImmediateX vg148:d vg145:u #9 #0
StpX vg148:u vg147:u [pg28,-,s1,x0,f0,c-,16]
Return vg144:u #0 #0 #0
LdrX vg38:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg38,-,s1,x0,f0,c-,0]
StrX pg32:u [vg38,-,s1,x0,f0,c-,8]
StrW vg7:u [vg38,-,s1,x0,f0,c-,0]
UbfmX vg39:d vg8:u #0 #15
StrX vg39:u [vg38,-,s1,x0,f0,c-,16]
UbfmX vg40:d vg8:u #32 #63
StrX vg40:u [vg38,-,s1,x0,f0,c-,24]
StrX pg32:u [vg38,-,s1,x0,f0,c-,32]
StrX pg32:u [vg38,-,s1,x0,f0,c-,40]
StrX vg9:u [vg38,-,s1,x0,f0,c-,32]
MoveConstant vg41:d #539 #1
MoveConstant vg42:d #1 #1
MoveConstant vg43:d #0 #1
OrrX vg44:d pg32:u pg28:u
OrrX vg45:d pg32:u pg27:u
CallStub #26 vg44:u vg45:u vg41:u vg42:u vg43:u #0 #0 #0 ?6 vg46:d vg47:d
TrapIfPending vg46:u
B ?3
LdrX vg28:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg29:d [vg28,-,s1,x0,f0,c-,0]
LdrW vg30:d [vg28,-,s1,x0,f0,c-,8]
LdrX vg31:d [vg28,-,s1,x0,f0,c-,16]
UbfmX vg32:d vg25:u #32 #63
SubW vg33:d vg32:u vg30:u
AddImmediateX vg34:d vg33:u #32 #0
SubsX pg32:d vg34:u vg31:u
TrapIf #8 #28
AddExtendedX vg35:d vg29:u vg32:u #2
SturX vg9:u [vg35,-,s1,x0,f0,c-,24]
SturX vg8:u [vg35,-,s1,x0,f0,c-,16]
SturW vg7:u [vg35,-,s1,x0,f0,c-,8]
LdrX vg36:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg37:d [vg36,-,s1,x0,f0,c-,4]
SturW vg37:u [vg35,-,s1,x0,f0,c-,0]
B ?3
LdrX vg49:d [pg28,-,s1,x0,f0,c-,8]
B ?3
)" },
    { "GcModule function 3, gc csdb",
      isoline::compiler::testing::GcModule,
      3,
      GcSelection::Barrier,
      R"(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
CbnzW vg1:u ?3
B ?3
MoveConstant vg7:d #1 #0
MoveConstant vg8:d #3072 #1
MoveConstant vg9:d #2 #1
LdrX vg10:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg11:d [vg10,-,s1,x0,f0,c-,24]
LdrX vg12:d [vg10,-,s1,x0,f0,c-,32]
AddImmediateX vg13:d vg11:u #32 #0
SubsX pg32:d vg13:u vg12:u
CsincW vg14:d pg32:u pg32:u #8
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg15:u #1 #0
CsincW vg16:d pg32:u pg32:u #3
LdrX vg17:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg18:d [vg17,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg18:u #0 #0
CsincW vg19:d pg32:u pg32:u #1
AndW vg20:d vg14:u vg16:u
AndW vg21:d vg20:u vg19:u
MoveConstant vg22:d #1796 #1
AddShiftedX vg23:d vg22:u vg11:u #0 #32
SubImmediateX vg24:d vg15:u #1 #0
SubsImmediateW pg32:d vg21:u #0 #0
CselX vg25:d vg23:u pg32:u #1
CselX vg26:d vg13:u vg11:u #1
CselX vg27:d vg24:u vg15:u #1
StrX vg26:u [vg10,-,s1,x0,f0,c-,24]
StrX vg27:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg25:u #255
BCond #0 ?3
B ?3
MoveConstant vg3:d #5 #0
UbfmX vg4:d vg3:u #32 #30
MoveConstant vg6:d #1798 #1
OrrX vg5:d vg4:u vg6:u
B ?3
LdrX vg52:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg53:d [vg52,-,s1,x0,f0,c-,0]
LdrW vg54:d [vg52,-,s1,x0,f0,c-,8]
LdrX vg55:d [vg52,-,s1,x0,f0,c-,16]
LdrX vg56:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg57:d [vg56,-,s1,x0,f0,c-,0]
UbfmX vg58:d vg50:u #0 #7
AddImmediateX vg59:d vg52:u #48 #0
SubImmediateW vg60:d vg58:u #4 #0
UbfmX vg61:d vg50:u #32 #63
SubW vg62:d vg61:u vg54:u
AddImmediateX vg63:d vg62:u #8 #0
AddExtendedX vg64:d vg53:u vg61:u #2
SubsImmediateW pg32:d vg60:u #1 #0
CselX vg65:d vg64:u vg59:u #9
CselX vg66:d vg63:u pg32:u #9
SubsX pg32:d vg66:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg60:u #1 #0
CsincW vg67:d pg32:u pg32:u #8
LdrW vg68:d [vg65,-,s1,x0,f0,c-,0]
LdrX vg69:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg70:d vg69:u vg68:u #0 #4
LdrW vg71:d [vg70,-,s1,x0,f0,c-,8]
LdrX vg72:d [vg70,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg71:u #0 #0
CsincW vg73:d pg32:u pg32:u #3
MoveConstant vg74:d #0 #1
CselX vg75:d vg74:u pg32:u #2
LdrWRegister vg76:d [vg72,vg75,s4,x0,f0,c-,0]
SubsW pg32:d vg76:u vg57:u
CsincW vg77:d pg32:u pg32:u #1
AndW vg78:d vg73:u vg77:u
AndW vg79:d vg78:u vg67:u
UbfmX vg80:d vg50:u #0 #7
MoveConstant vg82:d #113 #1
LsrvW vg81:d vg82:u vg80:u
AndImmediateW vg83:d vg81:u #1
AddShiftedW vg84:d vg79:u vg83:u #0 #1
LdrX vg85:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg86:d [vg85,-,s1,x0,f0,c-,8]
UbfmX vg87:d vg50:u #0 #7
AddImmediateX vg88:d vg52:u #48 #0
SubImmediateW vg89:d vg87:u #4 #0
UbfmX vg90:d vg50:u #32 #63
SubW vg91:d vg90:u vg54:u
AddImmediateX vg92:d vg91:u #8 #0
AddExtendedX vg93:d vg53:u vg90:u #2
SubsImmediateW pg32:d vg89:u #1 #0
CselX vg94:d vg93:u vg88:u #9
CselX vg95:d vg92:u pg32:u #9
SubsX pg32:d vg95:u vg55:u
TrapIf #8 #28
SubsImmediateW pg32:d vg89:u #1 #0
CsincW vg96:d pg32:u pg32:u #8
LdrW vg97:d [vg94,-,s1,x0,f0,c-,0]
LdrX vg98:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg99:d vg98:u vg97:u #0 #4
LdrW vg100:d [vg99,-,s1,x0,f0,c-,8]
LdrX vg101:d [vg99,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg100:u #0 #0
CsincW vg102:d pg32:u pg32:u #3
MoveConstant vg103:d #0 #1
CselX vg104:d vg103:u pg32:u #2
LdrWRegister vg105:d [vg101,vg104,s4,x0,f0,c-,0]
SubsW pg32:d vg105:u vg86:u
CsincW vg106:d pg32:u pg32:u #1
AndW vg107:d vg102:u vg106:u
AndW vg108:d vg107:u vg96:u
LdrX vg109:d [pg27,-,s1,x0,f0,c-,40]
LdrW vg110:d [vg109,-,s1,x0,f0,c-,0]
MoveConstant vg111:d #1 #1
OrrShiftedX vg112:d vg111:u vg110:u #0 #32
LdrX vg113:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg114:d [vg113,-,s1,x0,f0,c-,20]
LdrX vg115:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg116:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg117:d vg112:u #0 #7
AddImmediateX vg118:d vg52:u #48 #0
UbfmX vg119:d vg112:u #32 #63
AddShiftedX vg120:d vg115:u vg119:u #0 #5
SubsX pg32:d vg119:u vg116:u
CselX vg121:d vg120:u pg32:u #3
Csdb
UbfmX vg122:d vg112:u #0 #7
SubsImmediateX pg32:d vg122:u #1 #0
CselX vg123:d vg121:u pg32:u #0
Csdb
AddImmediateX vg124:d vg123:u #16 #0
SubsImmediateX pg32:d vg123:u #0 #0
CselX vg125:d vg124:u vg118:u #1
SubsImmediateW pg32:d vg117:u #1 #0
CsincW vg126:d pg32:u pg32:u #1
LdrW vg127:d [vg125,-,s1,x0,f0,c-,0]
LdrX vg128:d [vg52,-,s1,x0,f0,c-,40]
AddShiftedX vg129:d vg128:u vg127:u #0 #4
LdrW vg130:d [vg129,-,s1,x0,f0,c-,8]
LdrX vg131:d [vg129,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg130:u #0 #0
CsincW vg132:d pg32:u pg32:u #3
MoveConstant vg133:d #0 #1
CselX vg134:d vg133:u pg32:u #2
LdrWRegister vg135:d [vg131,vg134,s4,x0,f0,c-,0]
SubsW pg32:d vg135:u vg114:u
CsincW vg136:d pg32:u pg32:u #1
AndW vg137:d vg132:u vg136:u
AndW vg138:d vg137:u vg126:u
UbfmW vg139:d vg138:u #29 #28
UbfmX vg140:d vg50:u #0 #7
MoveConstant vg142:d #64 #1
LsrvW vg141:d vg142:u vg140:u
AndImmediateW vg143:d vg141:u #1
AddShiftedW vg144:d vg139:u vg143:u #0 #4
AddShiftedW vg145:d vg144:u vg108:u #0 #2
AddW vg146:d vg84:u vg145:u
LdpX vg147:d vg148:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg149:d vg148:u #1 #0
AddImmediateX vg150:d vg147:u #9 #0
StpX vg150:u vg149:u [pg28,-,s1,x0,f0,c-,16]
Return vg146:u #0 #0 #0
LdrX vg38:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg38,-,s1,x0,f0,c-,0]
StrX pg32:u [vg38,-,s1,x0,f0,c-,8]
StrW vg7:u [vg38,-,s1,x0,f0,c-,0]
UbfmX vg39:d vg8:u #0 #15
StrX vg39:u [vg38,-,s1,x0,f0,c-,16]
UbfmX vg40:d vg8:u #32 #63
StrX vg40:u [vg38,-,s1,x0,f0,c-,24]
StrX pg32:u [vg38,-,s1,x0,f0,c-,32]
StrX pg32:u [vg38,-,s1,x0,f0,c-,40]
StrX vg9:u [vg38,-,s1,x0,f0,c-,32]
MoveConstant vg41:d #539 #1
MoveConstant vg42:d #1 #1
MoveConstant vg43:d #0 #1
OrrX vg44:d pg32:u pg28:u
OrrX vg45:d pg32:u pg27:u
CallStub #26 vg44:u vg45:u vg41:u vg42:u vg43:u #0 #0 #0 ?6 vg46:d vg47:d
TrapIfPending vg46:u
B ?3
LdrX vg28:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg29:d [vg28,-,s1,x0,f0,c-,0]
LdrW vg30:d [vg28,-,s1,x0,f0,c-,8]
LdrX vg31:d [vg28,-,s1,x0,f0,c-,16]
UbfmX vg32:d vg25:u #32 #63
SubW vg33:d vg32:u vg30:u
AddImmediateX vg34:d vg33:u #32 #0
SubsX pg32:d vg34:u vg31:u
TrapIf #8 #28
AddExtendedX vg35:d vg29:u vg32:u #2
SturX vg9:u [vg35,-,s1,x0,f0,c-,24]
SturX vg8:u [vg35,-,s1,x0,f0,c-,16]
SturW vg7:u [vg35,-,s1,x0,f0,c-,8]
LdrX vg36:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg37:d [vg36,-,s1,x0,f0,c-,4]
SturW vg37:u [vg35,-,s1,x0,f0,c-,0]
B ?3
LdrX vg49:d [pg28,-,s1,x0,f0,c-,8]
B ?3
)" },
    { "GcModule function 4, gc",
      isoline::compiler::testing::GcModule,
      4,
      GcSelection::Guarded,
      R"(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
UbfmX vg3:d vg1:u #32 #30
MoveConstant vg5:d #1798 #1
OrrX vg4:d vg3:u vg5:u
AndsImmediateX pg32:d vg4:u #255
TrapIf #0 #26
UbfmX vg6:d vg4:u #32 #63
SbfmW vg7:d vg6:u #0 #30
UbfmX vg8:d vg4:u #32 #63
AndImmediateX vg9:d vg4:u #-65281
MoveConstant vg10:d #256 #1
MoveConstant vg11:d #1024 #1
AndsImmediateX pg32:d vg4:u #255
CselX vg12:d vg11:u vg10:u #0
OrrX vg13:d vg9:u vg12:u
AndImmediateX vg14:d vg13:u #-65281
MoveConstant vg15:d #1792 #1
MoveConstant vg16:d #3072 #1
AndsImmediateX pg32:d vg13:u #255
CselX vg17:d vg16:u vg15:u #0
OrrX vg18:d vg14:u vg17:u
LdrX vg19:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg20:d [vg19,-,s1,x0,f0,c-,0]
LdrW vg21:d [vg19,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg19,-,s1,x0,f0,c-,16]
UbfmX vg23:d vg18:u #0 #7
MoveConstant vg25:d #112 #1
LsrvW vg24:d vg25:u vg23:u
AndImmediateW vg26:d vg24:u #1
SubsImmediateW pg32:d vg26:u #0 #0
TrapIf #0 #22
EorX vg27:d vg4:u vg18:u
AndsImmediateX pg32:d vg27:u #-65281
CsincW vg28:d pg32:u pg32:u #1
AddW vg29:d vg8:u vg28:u
AddW vg30:d vg7:u vg29:u
Return vg30:u #0 #0 #0
)" },
    { "GcModule function 5, gc",
      isoline::compiler::testing::GcModule,
      5,
      GcSelection::Guarded,
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
MoveConstant vg3:d #0 #0
MoveConstant vg4:d #1 #0
LdrX vg5:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg5,-,s1,x0,f0,c-,0]
StrX pg32:u [vg5,-,s1,x0,f0,c-,8]
StrW vg3:u [vg5,-,s1,x0,f0,c-,0]
StrX pg32:u [vg5,-,s1,x0,f0,c-,16]
StrX pg32:u [vg5,-,s1,x0,f0,c-,24]
StrW vg4:u [vg5,-,s1,x0,f0,c-,16]
MoveConstant vg6:d #549 #1
MoveConstant vg7:d #4 #1
MoveConstant vg8:d #0 #1
OrrX vg9:d pg32:u pg28:u
OrrX vg10:d pg32:u pg27:u
CallStub #26 vg9:u vg10:u vg6:u vg7:u vg8:u #0 #0 #0 ?6 vg11:d vg12:d
TrapIfPending vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg14:d #0 #0
MoveConstant vg15:d #0 #0
MoveConstant vg16:d #1 #0
LdrX vg17:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg18:d vg12:u #0 #15
StrX vg18:u [vg17,-,s1,x0,f0,c-,0]
UbfmX vg19:d vg12:u #32 #63
StrX vg19:u [vg17,-,s1,x0,f0,c-,8]
StrX pg32:u [vg17,-,s1,x0,f0,c-,16]
StrX pg32:u [vg17,-,s1,x0,f0,c-,24]
StrW vg14:u [vg17,-,s1,x0,f0,c-,16]
StrX pg32:u [vg17,-,s1,x0,f0,c-,32]
StrX pg32:u [vg17,-,s1,x0,f0,c-,40]
StrW vg15:u [vg17,-,s1,x0,f0,c-,32]
StrX pg32:u [vg17,-,s1,x0,f0,c-,48]
StrX pg32:u [vg17,-,s1,x0,f0,c-,56]
StrW vg16:u [vg17,-,s1,x0,f0,c-,48]
MoveConstant vg20:d #558 #1
MoveConstant vg21:d #4 #1
MoveConstant vg22:d #0 #1
OrrX vg23:d pg32:u pg28:u
OrrX vg24:d pg32:u pg27:u
CallStub #27 vg23:u vg24:u vg20:u vg21:u vg22:u #0 #0 #0 ?6 vg25:d vg26:d
TrapIfPending vg25:u
LdrX vg27:d [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg12:u #255
TrapIf #0 #25
LdrX vg28:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg29:d [vg28,-,s1,x0,f0,c-,0]
LdrW vg30:d [vg28,-,s1,x0,f0,c-,8]
LdrX vg31:d [vg28,-,s1,x0,f0,c-,16]
UbfmX vg32:d vg12:u #32 #63
SubW vg33:d vg32:u vg30:u
AddImmediateX vg34:d vg33:u #16 #0
SubsX pg32:d vg34:u vg31:u
TrapIf #8 #28
AddExtendedX vg35:d vg29:u vg32:u #2
LdrW vg36:d [vg35,-,s1,x0,f0,c-,8]
AddW vg37:d vg36:u vg1:u
LdpX vg38:d vg39:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg40:d vg39:u #1 #0
AddImmediateX vg41:d vg38:u #7 #0
StpX vg41:u vg40:u [pg28,-,s1,x0,f0,c-,16]
Return vg37:u #0 #0 #0
)" },
    { "GcModule function 6, gc",
      isoline::compiler::testing::GcModule,
      6,
      GcSelection::Guarded,
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #24 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 ?3
B ?3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrW vg1:u [vg31,-,s1,x0,f0,c-,0]
UbfmX vg32:d vg2:u #0 #15
StrX vg32:u [vg31,-,s1,x0,f0,c-,16]
UbfmX vg33:d vg2:u #32 #63
StrX vg33:u [vg31,-,s1,x0,f0,c-,24]
MoveConstant vg34:d #539 #1
MoveConstant vg35:d #0 #1
MoveConstant vg36:d #0 #1
OrrX vg37:d pg32:u pg28:u
OrrX vg38:d pg32:u pg27:u
CallStub #26 vg37:u vg38:u vg34:u vg35:u vg36:u #0 #0 #0 ?6 vg39:d vg40:d
TrapIfPending vg39:u
B ?3
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #24 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturX vg2:u [vg28,-,s1,x0,f0,c-,16]
SturW vg1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B ?3
LdrX vg42:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg43:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg44:d [vg43,-,s1,x0,f0,c-,0]
LdrW vg45:d [vg43,-,s1,x0,f0,c-,8]
LdrX vg46:d [vg43,-,s1,x0,f0,c-,16]
LdrX vg47:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg48:d [vg47,-,s1,x0,f0,c-,0]
UbfmX vg49:d vg41:u #0 #7
AddImmediateX vg50:d vg43:u #48 #0
SubImmediateW vg51:d vg49:u #4 #0
UbfmX vg52:d vg41:u #32 #63
SubW vg53:d vg52:u vg45:u
AddImmediateX vg54:d vg53:u #8 #0
AddExtendedX vg55:d vg44:u vg52:u #2
SubsImmediateW pg32:d vg51:u #1 #0
CselX vg56:d vg55:u vg50:u #9
CselX vg57:d vg54:u pg32:u #9
SubsX pg32:d vg57:u vg46:u
TrapIf #8 #28
SubsImmediateW pg32:d vg51:u #1 #0
CsincW vg58:d pg32:u pg32:u #8
LdrW vg59:d [vg56,-,s1,x0,f0,c-,0]
LdrX vg60:d [vg43,-,s1,x0,f0,c-,40]
AddShiftedX vg61:d vg60:u vg59:u #0 #4
LdrW vg62:d [vg61,-,s1,x0,f0,c-,8]
LdrX vg63:d [vg61,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg62:u #0 #0
CsincW vg64:d pg32:u pg32:u #3
MoveConstant vg65:d #0 #1
CselX vg66:d vg65:u pg32:u #2
LdrWRegister vg67:d [vg63,vg66,s4,x0,f0,c-,0]
SubsW pg32:d vg67:u vg48:u
CsincW vg68:d pg32:u pg32:u #1
AndW vg69:d vg64:u vg68:u
AndW vg70:d vg69:u vg58:u
CbnzW vg70:u ?3
B ?3
AndsImmediateX pg32:d vg41:u #255
TrapIf #0 #24
LdrX vg71:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg72:d [vg71,-,s1,x0,f0,c-,0]
LdrW vg73:d [vg71,-,s1,x0,f0,c-,8]
LdrX vg74:d [vg71,-,s1,x0,f0,c-,16]
UbfmX vg75:d vg41:u #32 #63
SubW vg76:d vg75:u vg73:u
AddImmediateX vg77:d vg76:u #12 #0
SubsX pg32:d vg77:u vg74:u
TrapIf #8 #28
AddExtendedX vg78:d vg72:u vg75:u #2
LdurW vg79:d [vg78,-,s1,x0,f0,c-,8]
LdpX vg80:d vg81:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg82:d vg81:u #1 #0
AddImmediateX vg83:d vg80:u #5 #0
StpX vg83:u vg82:u [pg28,-,s1,x0,f0,c-,16]
Return vg79:u #0 #0 #0
Trap #0
)" },
    { "GcModule function 7, gc",
      isoline::compiler::testing::GcModule,
      7,
      GcSelection::Guarded,
      R"(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
DupGeneralFourWords vf3:d vg1:u
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,24]
LdrX vg6:d [vg4,-,s1,x0,f0,c-,32]
AddImmediateX vg7:d vg5:u #24 #0
SubsX pg32:d vg7:u vg6:u
CsincW vg8:d pg32:u pg32:u #8
LdrX vg9:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg9:u #1 #0
CsincW vg10:d pg32:u pg32:u #3
LdrX vg11:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg12:d [vg11,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg12:u #0 #0
CsincW vg13:d pg32:u pg32:u #1
AndW vg14:d vg8:u vg10:u
AndW vg15:d vg14:u vg13:u
MoveConstant vg16:d #1796 #1
AddShiftedX vg17:d vg16:u vg5:u #0 #32
SubImmediateX vg18:d vg9:u #1 #0
SubsImmediateW pg32:d vg15:u #0 #0
CselX vg19:d vg17:u pg32:u #1
CselX vg20:d vg7:u vg5:u #1
CselX vg21:d vg18:u vg9:u #1
StrX vg20:u [vg4,-,s1,x0,f0,c-,24]
StrX vg21:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg19:u #255
BCond #0 ?3
B ?3
LdrX vg32:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg32,-,s1,x0,f0,c-,0]
StrX pg32:u [vg32,-,s1,x0,f0,c-,8]
StrQ vf3:u [vg32,-,s1,x0,f0,c-,0]
MoveConstant vg33:d #539 #1
MoveConstant vg34:d #6 #1
MoveConstant vg35:d #0 #1
OrrX vg36:d pg32:u pg28:u
OrrX vg37:d pg32:u pg27:u
CallStub #26 vg36:u vg37:u vg33:u vg34:u vg35:u #0 #0 #0 ?6 vg38:d vg39:d
TrapIfPending vg38:u
B ?3
LdrX vg22:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg23:d [vg22,-,s1,x0,f0,c-,0]
LdrW vg24:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg25:d [vg22,-,s1,x0,f0,c-,16]
UbfmX vg26:d vg19:u #32 #63
SubW vg27:d vg26:u vg24:u
AddImmediateX vg28:d vg27:u #24 #0
SubsX pg32:d vg28:u vg25:u
TrapIf #8 #28
AddExtendedX vg29:d vg23:u vg26:u #2
SturQ vf3:u [vg29,-,s1,x0,f0,c-,8]
LdrX vg30:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg31:d [vg30,-,s1,x0,f0,c-,24]
SturW vg31:u [vg29,-,s1,x0,f0,c-,0]
B ?3
LdrX vg41:d [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg40:u #255
TrapIf #0 #24
LdrX vg42:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg43:d [vg42,-,s1,x0,f0,c-,0]
LdrW vg44:d [vg42,-,s1,x0,f0,c-,8]
LdrX vg45:d [vg42,-,s1,x0,f0,c-,16]
UbfmX vg46:d vg40:u #32 #63
SubW vg47:d vg46:u vg44:u
AddImmediateX vg48:d vg47:u #24 #0
SubsX pg32:d vg48:u vg45:u
TrapIf #8 #28
AddExtendedX vg49:d vg43:u vg46:u #2
LdurQ vf50:d [vg49,-,s1,x0,f0,c-,8]
LoadVectorConstant vf51:d #8589934593 #17179869187
AddFourWords vf52:d vf50:u vf51:u
SturQ vf52:u [vg49,-,s1,x0,f0,c-,8]
LdurQ vf53:d [vg49,-,s1,x0,f0,c-,8]
MoveConstant vg54:d #3 #0
OrrW vg55:d pg32:u vg54:u
UbfmX vg56:d vg55:u #60 #59
AddImmediateX vg57:d vg56:u #16 #0
MoveConstant vg58:d #65544 #1
SubsImmediateW pg32:d vg54:u #64 #0
CselX vg59:d vg58:u vg57:u #8
LdrX vg60:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg61:d [vg60,-,s1,x0,f0,c-,24]
LdrX vg62:d [vg60,-,s1,x0,f0,c-,32]
AddX vg63:d vg61:u vg59:u
SubsX pg32:d vg63:u vg62:u
CsincW vg64:d pg32:u pg32:u #8
AddImmediateX vg65:d vg59:u #63 #0
UbfmX vg66:d vg65:u #6 #63
LdrX vg67:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg67:u vg66:u
CsincW vg68:d pg32:u pg32:u #3
LdrX vg69:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg70:d [vg69,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg70:u #0 #0
CsincW vg71:d pg32:u pg32:u #1
AndW vg72:d vg64:u vg68:u
AndW vg73:d vg72:u vg71:u
MoveConstant vg74:d #1797 #1
AddShiftedX vg75:d vg74:u vg61:u #0 #32
SubX vg76:d vg67:u vg66:u
SubsImmediateW pg32:d vg73:u #0 #0
CselX vg77:d vg75:u pg32:u #1
CselX vg78:d vg63:u vg61:u #1
CselX vg79:d vg76:u vg67:u #1
StrX vg78:u [vg60,-,s1,x0,f0,c-,24]
StrX vg79:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg77:u #255
BCond #0 ?3
B ?3
LdrX vg108:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg108,-,s1,x0,f0,c-,0]
StrX pg32:u [vg108,-,s1,x0,f0,c-,8]
StrQ vf53:u [vg108,-,s1,x0,f0,c-,0]
StrX pg32:u [vg108,-,s1,x0,f0,c-,16]
StrX pg32:u [vg108,-,s1,x0,f0,c-,24]
StrW vg54:u [vg108,-,s1,x0,f0,c-,16]
MoveConstant vg109:d #545 #1
MoveConstant vg110:d #7 #1
MoveConstant vg111:d #0 #1
OrrX vg112:d pg32:u pg28:u
OrrX vg113:d pg32:u pg27:u
CallStub #26 vg112:u vg113:u vg109:u vg110:u vg111:u #0 #0 #0 ?6 vg114:d vg115:d
TrapIfPending vg114:u
B ?3
LdrX vg80:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg81:d [vg80,-,s1,x0,f0,c-,0]
LdrW vg82:d [vg80,-,s1,x0,f0,c-,8]
LdrX vg83:d [vg80,-,s1,x0,f0,c-,16]
LdrX vg84:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg85:d [vg84,-,s1,x0,f0,c-,28]
UbfmX vg86:d vg77:u #32 #63
SubW vg87:d vg86:u vg82:u
AddImmediateX vg88:d vg87:u #4 #0
SubsX pg32:d vg88:u vg83:u
TrapIf #8 #28
AddExtendedX vg89:d vg81:u vg86:u #2
SturW vg85:u [vg89,-,s1,x0,f0,c-,0]
AddImmediateX vg90:d vg87:u #12 #0
SubsX pg32:d vg90:u vg83:u
TrapIf #8 #28
SturW vg54:u [vg89,-,s1,x0,f0,c-,8]
MoveConstant vg91:d #0 #0
B ?3
SubsImmediateW pg32:d vg92:u #3 #0
BCond #3 ?3
B ?3
LdrX vg93:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg94:d [vg93,-,s1,x0,f0,c-,0]
LdrW vg95:d [vg93,-,s1,x0,f0,c-,8]
LdrX vg96:d [vg93,-,s1,x0,f0,c-,16]
UbfmX vg97:d vg77:u #32 #63
SubW vg98:d vg97:u vg95:u
AddImmediateX vg99:d vg98:u #16 #0
SubsX pg32:d vg99:u vg96:u
TrapIf #8 #28
AddExtendedX vg100:d vg94:u vg97:u #2
LdrW vg101:d [vg100,-,s1,x0,f0,c-,8]
SubsW pg32:d vg92:u vg101:u
TrapIf #2 #23
CselW vg102:d vg92:u pg32:u #3
AddShiftedX vg103:d vg98:u vg102:u #0 #4
AddImmediateX vg104:d vg103:u #32 #0
SubsX pg32:d vg104:u vg96:u
TrapIf #8 #28
AddShiftedX vg105:d vg94:u vg102:u #0 #4
AddExtendedX vg106:d vg105:u vg97:u #2
SturQ vf53:u [vg106,-,s1,x0,f0,c-,16]
AddImmediateW vg107:d vg92:u #1 #0
B ?3
B ?3
LdrX vg117:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg118:d #3 #0
OrrW vg119:d pg32:u vg118:u
UbfmX vg120:d vg119:u #60 #59
AddImmediateX vg121:d vg120:u #16 #0
LdrX vg122:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg123:d [vg122,-,s1,x0,f0,c-,24]
LdrX vg124:d [vg122,-,s1,x0,f0,c-,32]
AddX vg125:d vg123:u vg121:u
SubsX pg32:d vg125:u vg124:u
CsincW vg126:d pg32:u pg32:u #8
AddImmediateX vg127:d vg121:u #63 #0
UbfmX vg128:d vg127:u #6 #63
LdrX vg129:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg129:u vg128:u
CsincW vg130:d pg32:u pg32:u #3
LdrX vg131:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg132:d [vg131,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg132:u #0 #0
CsincW vg133:d pg32:u pg32:u #1
AndW vg134:d vg126:u vg130:u
AndW vg135:d vg134:u vg133:u
MoveConstant vg136:d #1797 #1
AddShiftedX vg137:d vg136:u vg123:u #0 #32
SubX vg138:d vg129:u vg128:u
SubsImmediateW pg32:d vg135:u #0 #0
CselX vg139:d vg137:u pg32:u #1
CselX vg140:d vg125:u vg123:u #1
CselX vg141:d vg138:u vg129:u #1
StrX vg140:u [vg122,-,s1,x0,f0,c-,24]
StrX vg141:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg139:u #255
BCond #0 ?3
B ?3
LdrX vg153:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg153,-,s1,x0,f0,c-,0]
StrX pg32:u [vg153,-,s1,x0,f0,c-,8]
StrW vg118:u [vg153,-,s1,x0,f0,c-,0]
MoveConstant vg154:d #546 #1
MoveConstant vg155:d #7 #1
MoveConstant vg156:d #0 #1
OrrX vg157:d pg32:u pg28:u
OrrX vg158:d pg32:u pg27:u
CallStub #26 vg157:u vg158:u vg154:u vg155:u vg156:u #0 #0 #0 ?6 vg159:d vg160:d
TrapIfPending vg159:u
B ?3
LdrX vg142:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg143:d [vg142,-,s1,x0,f0,c-,0]
LdrW vg144:d [vg142,-,s1,x0,f0,c-,8]
LdrX vg145:d [vg142,-,s1,x0,f0,c-,16]
LdrX vg146:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg147:d [vg146,-,s1,x0,f0,c-,28]
UbfmX vg148:d vg139:u #32 #63
SubW vg149:d vg148:u vg144:u
AddImmediateX vg150:d vg149:u #4 #0
SubsX pg32:d vg150:u vg145:u
TrapIf #8 #28
AddExtendedX vg151:d vg143:u vg148:u #2
SturW vg147:u [vg151,-,s1,x0,f0,c-,0]
AddImmediateX vg152:d vg149:u #12 #0
SubsX pg32:d vg152:u vg145:u
TrapIf #8 #28
SturW vg118:u [vg151,-,s1,x0,f0,c-,8]
B ?3
LdrX vg162:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg163:d #1 #0
LoadVectorConstant vf164:d #25769803781 #34359738375
AndsImmediateX pg32:d vg161:u #255
TrapIf #0 #25
LdrX vg165:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg166:d [vg165,-,s1,x0,f0,c-,0]
LdrW vg167:d [vg165,-,s1,x0,f0,c-,8]
LdrX vg168:d [vg165,-,s1,x0,f0,c-,16]
UbfmX vg169:d vg161:u #32 #63
SubW vg170:d vg169:u vg167:u
AddImmediateX vg171:d vg170:u #16 #0
SubsX pg32:d vg171:u vg168:u
TrapIf #8 #28
AddExtendedX vg172:d vg166:u vg169:u #2
LdrW vg173:d [vg172,-,s1,x0,f0,c-,8]
SubsW pg32:d vg163:u vg173:u
TrapIf #2 #23
CselW vg174:d vg163:u pg32:u #3
AddShiftedX vg175:d vg170:u vg174:u #0 #4
AddImmediateX vg176:d vg175:u #32 #0
SubsX pg32:d vg176:u vg168:u
TrapIf #8 #28
AddShiftedX vg177:d vg166:u vg174:u #0 #4
AddExtendedX vg178:d vg177:u vg169:u #2
SturQ vf164:u [vg178,-,s1,x0,f0,c-,16]
MoveConstant vg179:d #2 #0
LoadVectorConstant vf180:d #42949672969 #51539607563
MoveConstant vg181:d #1 #0
LdrX vg182:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg183:d vg161:u #0 #15
StrX vg183:u [vg182,-,s1,x0,f0,c-,0]
UbfmX vg184:d vg161:u #32 #63
StrX vg184:u [vg182,-,s1,x0,f0,c-,8]
StrX pg32:u [vg182,-,s1,x0,f0,c-,16]
StrX pg32:u [vg182,-,s1,x0,f0,c-,24]
StrW vg179:u [vg182,-,s1,x0,f0,c-,16]
StrX pg32:u [vg182,-,s1,x0,f0,c-,32]
StrX pg32:u [vg182,-,s1,x0,f0,c-,40]
StrQ vf180:u [vg182,-,s1,x0,f0,c-,32]
StrX pg32:u [vg182,-,s1,x0,f0,c-,48]
StrX pg32:u [vg182,-,s1,x0,f0,c-,56]
StrW vg181:u [vg182,-,s1,x0,f0,c-,48]
MoveConstant vg185:d #555 #1
MoveConstant vg186:d #7 #1
MoveConstant vg187:d #0 #1
OrrX vg188:d pg32:u pg28:u
OrrX vg189:d pg32:u pg27:u
CallStub #27 vg188:u vg189:u vg185:u vg186:u vg187:u #0 #0 #0 ?6 vg190:d vg191:d
TrapIfPending vg190:u
LdrX vg192:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg193:d #0 #0
MoveConstant vg194:d #16 #0
MoveConstant vg195:d #1 #0
LdrX vg196:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg197:d vg161:u #0 #15
StrX vg197:u [vg196,-,s1,x0,f0,c-,0]
UbfmX vg198:d vg161:u #32 #63
StrX vg198:u [vg196,-,s1,x0,f0,c-,8]
StrX pg32:u [vg196,-,s1,x0,f0,c-,16]
StrX pg32:u [vg196,-,s1,x0,f0,c-,24]
StrW vg193:u [vg196,-,s1,x0,f0,c-,16]
StrX pg32:u [vg196,-,s1,x0,f0,c-,32]
StrX pg32:u [vg196,-,s1,x0,f0,c-,40]
StrW vg194:u [vg196,-,s1,x0,f0,c-,32]
StrX pg32:u [vg196,-,s1,x0,f0,c-,48]
StrX pg32:u [vg196,-,s1,x0,f0,c-,56]
StrW vg195:u [vg196,-,s1,x0,f0,c-,48]
MoveConstant vg199:d #557 #1
MoveConstant vg200:d #7 #1
MoveConstant vg201:d #1 #1
OrrX vg202:d pg32:u pg28:u
OrrX vg203:d pg32:u pg27:u
CallStub #27 vg202:u vg203:u vg199:u vg200:u vg201:u #0 #0 #0 ?6 vg204:d vg205:d
TrapIfPending vg204:u
LdrX vg206:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg207:d #0 #0
MoveConstant vg208:d #1 #0
MoveConstant vg209:d #2 #0
AndsImmediateX pg32:d vg116:u #255
TrapIf #0 #25
LdrX vg210:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg211:d [vg210,-,s1,x0,f0,c-,0]
LdrW vg212:d [vg210,-,s1,x0,f0,c-,8]
LdrX vg213:d [vg210,-,s1,x0,f0,c-,16]
UbfmX vg214:d vg116:u #32 #63
SubW vg215:d vg214:u vg212:u
AddImmediateX vg216:d vg215:u #16 #0
SubsX pg32:d vg216:u vg213:u
TrapIf #8 #28
AddExtendedX vg217:d vg211:u vg214:u #2
LdrW vg218:d [vg217,-,s1,x0,f0,c-,8]
UbfmX vg219:d vg161:u #32 #63
SubW vg220:d vg219:u vg212:u
AddImmediateX vg221:d vg220:u #16 #0
SubsX pg32:d vg221:u vg213:u
TrapIf #8 #28
AddExtendedX vg222:d vg211:u vg219:u #2
LdrW vg223:d [vg222,-,s1,x0,f0,c-,8]
AddShiftedX vg224:d vg215:u vg218:u #0 #4
AddImmediateX vg225:d vg224:u #16 #0
SubsX pg32:d vg225:u vg213:u
TrapIf #8 #28
AddShiftedX vg226:d vg220:u vg223:u #0 #4
AddImmediateX vg227:d vg226:u #16 #0
SubsX pg32:d vg227:u vg213:u
TrapIf #8 #28
OrrW vg228:d pg32:u vg207:u
OrrW vg229:d pg32:u vg208:u
OrrW vg230:d pg32:u vg209:u
AddX vg231:d vg228:u vg230:u
SubsX pg32:d vg231:u vg218:u
CsincW vg232:d pg32:u pg32:u #8
AddX vg233:d vg229:u vg230:u
SubsX pg32:d vg233:u vg223:u
CsincW vg234:d pg32:u pg32:u #8
SubImmediateX vg235:d vg230:u #1 #0
MoveConstant vg236:d #4095 #1
SubsX pg32:d vg235:u vg236:u
CsincW vg237:d pg32:u pg32:u #8
LdrX vg238:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg238:u #0 #0
CsincW vg239:d pg32:u pg32:u #0
LdrX vg240:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg241:d [vg240,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg241:u #0 #0
CsincW vg242:d pg32:u pg32:u #1
AndW vg243:d vg232:u vg234:u
AndW vg244:d vg243:u vg237:u
AndW vg245:d vg244:u vg239:u
AndW vg246:d vg245:u vg242:u
SubX vg247:d vg238:u vg246:u
StrX vg247:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg248:d vg230:u #60 #59
SubsImmediateW pg32:d vg246:u #0 #0
CselX vg249:d vg248:u pg32:u #1
AddShiftedX vg250:d vg214:u vg228:u #0 #4
AddImmediateX vg251:d vg250:u #16 #0
AddShiftedX vg252:d vg219:u vg229:u #0 #4
AddImmediateX vg253:d vg252:u #16 #0
OrrX vg254:d pg32:u pg28:u
OrrX vg255:d pg32:u pg27:u
CallStub #29 vg254:u vg255:u vg251:u vg253:u vg249:u #0 #0 #0 ?6 vg256:d vg257:d
TrapIfPending vg256:u
CbnzW vg246:u ?3
B ?3
LdrX vg270:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg271:d #0 #0
LdrX vg272:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg273:d [vg272,-,s1,x0,f0,c-,0]
LdrW vg274:d [vg272,-,s1,x0,f0,c-,8]
LdrX vg275:d [vg272,-,s1,x0,f0,c-,16]
UbfmX vg276:d vg116:u #32 #63
SubW vg277:d vg276:u vg274:u
AddImmediateX vg278:d vg277:u #16 #0
SubsX pg32:d vg278:u vg275:u
TrapIf #8 #28
AddExtendedX vg279:d vg273:u vg276:u #2
LdrW vg280:d [vg279,-,s1,x0,f0,c-,8]
SubsW pg32:d vg271:u vg280:u
TrapIf #2 #23
CselW vg281:d vg271:u pg32:u #3
AddShiftedX vg282:d vg277:u vg281:u #0 #4
AddImmediateX vg283:d vg282:u #32 #0
SubsX pg32:d vg283:u vg275:u
TrapIf #8 #28
AddShiftedX vg284:d vg273:u vg281:u #0 #4
AddExtendedX vg285:d vg284:u vg276:u #2
LdurQ vf286:d [vg285,-,s1,x0,f0,c-,16]
UmovWord vg287:d vf286:u #0
MoveConstant vg288:d #1 #0
SubsW pg32:d vg288:u vg280:u
TrapIf #2 #23
CselW vg289:d vg288:u pg32:u #3
AddShiftedX vg290:d vg277:u vg289:u #0 #4
AddImmediateX vg291:d vg290:u #32 #0
SubsX pg32:d vg291:u vg275:u
TrapIf #8 #28
AddShiftedX vg292:d vg273:u vg289:u #0 #4
AddExtendedX vg293:d vg292:u vg276:u #2
LdurQ vf294:d [vg293,-,s1,x0,f0,c-,16]
UmovWord vg295:d vf294:u #3
AddW vg296:d vg287:u vg295:u
MoveConstant vg297:d #2 #0
SubsW pg32:d vg297:u vg280:u
TrapIf #2 #23
CselW vg298:d vg297:u pg32:u #3
AddShiftedX vg299:d vg277:u vg298:u #0 #4
AddImmediateX vg300:d vg299:u #32 #0
SubsX pg32:d vg300:u vg275:u
TrapIf #8 #28
AddShiftedX vg301:d vg273:u vg298:u #0 #4
AddExtendedX vg302:d vg301:u vg276:u #2
LdurQ vf303:d [vg302,-,s1,x0,f0,c-,16]
UmovWord vg304:d vf303:u #1
MoveConstant vg305:d #0 #0
UbfmX vg306:d vg161:u #32 #63
SubW vg307:d vg306:u vg274:u
AddImmediateX vg308:d vg307:u #16 #0
SubsX pg32:d vg308:u vg275:u
TrapIf #8 #28
AddExtendedX vg309:d vg273:u vg306:u #2
LdrW vg310:d [vg309,-,s1,x0,f0,c-,8]
SubsW pg32:d vg305:u vg310:u
TrapIf #2 #23
CselW vg311:d vg305:u pg32:u #3
AddShiftedX vg312:d vg307:u vg311:u #0 #4
AddImmediateX vg313:d vg312:u #32 #0
SubsX pg32:d vg313:u vg275:u
TrapIf #8 #28
AddShiftedX vg314:d vg273:u vg311:u #0 #4
AddExtendedX vg315:d vg314:u vg306:u #2
LdurQ vf316:d [vg315,-,s1,x0,f0,c-,16]
UmovWord vg317:d vf316:u #2
AddW vg318:d vg304:u vg317:u
MoveConstant vg319:d #0 #0
MoveConstant vg320:d #2 #0
LdrX vg321:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg321,-,s1,x0,f0,c-,0]
StrX pg32:u [vg321,-,s1,x0,f0,c-,8]
StrW vg319:u [vg321,-,s1,x0,f0,c-,0]
StrX pg32:u [vg321,-,s1,x0,f0,c-,16]
StrX pg32:u [vg321,-,s1,x0,f0,c-,24]
StrW vg320:u [vg321,-,s1,x0,f0,c-,16]
MoveConstant vg322:d #548 #1
MoveConstant vg323:d #7 #1
MoveConstant vg324:d #1 #1
OrrX vg325:d pg32:u pg28:u
OrrX vg326:d pg32:u pg27:u
CallStub #26 vg325:u vg326:u vg322:u vg323:u vg324:u #0 #0 #0 ?6 vg327:d vg328:d
TrapIfPending vg327:u
LdrX vg329:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg330:d #1 #0
AndsImmediateX pg32:d vg328:u #255
TrapIf #0 #25
LdrX vg331:d [pg28,-,s1,x0,f0,c-,304]
)"
      R"(LdrX vg332:d [vg331,-,s1,x0,f0,c-,0]
LdrW vg333:d [vg331,-,s1,x0,f0,c-,8]
LdrX vg334:d [vg331,-,s1,x0,f0,c-,16]
UbfmX vg335:d vg328:u #32 #63
SubW vg336:d vg335:u vg333:u
AddImmediateX vg337:d vg336:u #16 #0
SubsX pg32:d vg337:u vg334:u
TrapIf #8 #28
AddExtendedX vg338:d vg332:u vg335:u #2
LdrW vg339:d [vg338,-,s1,x0,f0,c-,8]
SubsW pg32:d vg330:u vg339:u
TrapIf #2 #23
CselW vg340:d vg330:u pg32:u #3
AddShiftedX vg341:d vg336:u vg340:u #0 #4
AddImmediateX vg342:d vg341:u #32 #0
SubsX pg32:d vg342:u vg334:u
TrapIf #8 #28
AddShiftedX vg343:d vg332:u vg340:u #0 #4
AddExtendedX vg344:d vg343:u vg335:u #2
LdurQ vf345:d [vg344,-,s1,x0,f0,c-,16]
UmovWord vg346:d vf345:u #1
LoadVectorConstant vf347:d #60129542157 #68719476751
DupGeneralFourWords vf348:d vg1:u
LdrX vg349:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg350:d [vg349,-,s1,x0,f0,c-,24]
LdrX vg351:d [vg349,-,s1,x0,f0,c-,32]
AddImmediateX vg352:d vg350:u #48 #0
SubsX pg32:d vg352:u vg351:u
CsincW vg353:d pg32:u pg32:u #8
LdrX vg354:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg354:u #1 #0
CsincW vg355:d pg32:u pg32:u #3
LdrX vg356:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg357:d [vg356,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg357:u #0 #0
CsincW vg358:d pg32:u pg32:u #1
AndW vg359:d vg353:u vg355:u
AndW vg360:d vg359:u vg358:u
MoveConstant vg361:d #1797 #1
AddShiftedX vg362:d vg361:u vg350:u #0 #32
SubImmediateX vg363:d vg354:u #1 #0
SubsImmediateW pg32:d vg360:u #0 #0
CselX vg364:d vg362:u pg32:u #1
CselX vg365:d vg352:u vg350:u #1
CselX vg366:d vg363:u vg354:u #1
StrX vg365:u [vg349,-,s1,x0,f0,c-,24]
StrX vg366:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg364:u #255
BCond #0 ?3
B ?3
B ?3
LdrX vg258:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg259:d vg116:u #0 #15
StrX vg259:u [vg258,-,s1,x0,f0,c-,0]
UbfmX vg260:d vg116:u #32 #63
StrX vg260:u [vg258,-,s1,x0,f0,c-,8]
StrX pg32:u [vg258,-,s1,x0,f0,c-,16]
StrX pg32:u [vg258,-,s1,x0,f0,c-,24]
StrW vg207:u [vg258,-,s1,x0,f0,c-,16]
UbfmX vg261:d vg161:u #0 #15
StrX vg261:u [vg258,-,s1,x0,f0,c-,32]
UbfmX vg262:d vg161:u #32 #63
StrX vg262:u [vg258,-,s1,x0,f0,c-,40]
StrX pg32:u [vg258,-,s1,x0,f0,c-,48]
StrX pg32:u [vg258,-,s1,x0,f0,c-,56]
StrW vg208:u [vg258,-,s1,x0,f0,c-,48]
StrX pg32:u [vg258,-,s1,x0,f0,c-,64]
StrX pg32:u [vg258,-,s1,x0,f0,c-,72]
StrW vg209:u [vg258,-,s1,x0,f0,c-,64]
MoveConstant vg263:d #556 #1
MoveConstant vg264:d #7 #1
MoveConstant vg265:d #7 #1
OrrX vg266:d pg32:u pg28:u
OrrX vg267:d pg32:u pg27:u
CallStub #27 vg266:u vg267:u vg263:u vg264:u vg265:u #0 #0 #0 ?6 vg268:d vg269:d
TrapIfPending vg268:u
B ?3
LdrX vg381:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg381,-,s1,x0,f0,c-,0]
StrX pg32:u [vg381,-,s1,x0,f0,c-,8]
StrQ vf347:u [vg381,-,s1,x0,f0,c-,0]
StrX pg32:u [vg381,-,s1,x0,f0,c-,16]
StrX pg32:u [vg381,-,s1,x0,f0,c-,24]
StrQ vf348:u [vg381,-,s1,x0,f0,c-,16]
MoveConstant vg382:d #547 #1
MoveConstant vg383:d #7 #1
MoveConstant vg384:d #2 #1
OrrX vg385:d pg32:u pg28:u
OrrX vg386:d pg32:u pg27:u
CallStub #26 vg385:u vg386:u vg382:u vg383:u vg384:u #0 #0 #0 ?6 vg387:d vg388:d
TrapIfPending vg387:u
B ?3
LdrX vg367:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg368:d [vg367,-,s1,x0,f0,c-,0]
LdrW vg369:d [vg367,-,s1,x0,f0,c-,8]
LdrX vg370:d [vg367,-,s1,x0,f0,c-,16]
LdrX vg371:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg372:d [vg371,-,s1,x0,f0,c-,28]
UbfmX vg373:d vg364:u #32 #63
SubW vg374:d vg373:u vg369:u
AddImmediateX vg375:d vg374:u #4 #0
SubsX pg32:d vg375:u vg370:u
TrapIf #8 #28
AddExtendedX vg376:d vg368:u vg373:u #2
SturW vg372:u [vg376,-,s1,x0,f0,c-,0]
MoveConstant vg377:d #2 #0
AddImmediateX vg378:d vg374:u #12 #0
SubsX pg32:d vg378:u vg370:u
TrapIf #8 #28
SturW vg377:u [vg376,-,s1,x0,f0,c-,8]
AddImmediateX vg379:d vg374:u #32 #0
SubsX pg32:d vg379:u vg370:u
TrapIf #8 #28
SturQ vf347:u [vg376,-,s1,x0,f0,c-,16]
AddImmediateX vg380:d vg374:u #48 #0
SubsX pg32:d vg380:u vg370:u
TrapIf #8 #28
SturQ vf348:u [vg376,-,s1,x0,f0,c-,32]
B ?3
LdrX vg390:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg391:d #1 #0
AndsImmediateX pg32:d vg389:u #255
TrapIf #0 #25
LdrX vg392:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg393:d [vg392,-,s1,x0,f0,c-,0]
LdrW vg394:d [vg392,-,s1,x0,f0,c-,8]
LdrX vg395:d [vg392,-,s1,x0,f0,c-,16]
UbfmX vg396:d vg389:u #32 #63
SubW vg397:d vg396:u vg394:u
AddImmediateX vg398:d vg397:u #16 #0
SubsX pg32:d vg398:u vg395:u
TrapIf #8 #28
AddExtendedX vg399:d vg393:u vg396:u #2
LdrW vg400:d [vg399,-,s1,x0,f0,c-,8]
SubsW pg32:d vg391:u vg400:u
TrapIf #2 #23
CselW vg401:d vg391:u pg32:u #3
AddShiftedX vg402:d vg397:u vg401:u #0 #4
AddImmediateX vg403:d vg402:u #32 #0
SubsX pg32:d vg403:u vg395:u
TrapIf #8 #28
AddShiftedX vg404:d vg393:u vg401:u #0 #4
AddExtendedX vg405:d vg404:u vg396:u #2
LdurQ vf406:d [vg405,-,s1,x0,f0,c-,16]
UmovWord vg407:d vf406:u #2
AddW vg408:d vg346:u vg407:u
AddW vg409:d vg318:u vg408:u
AddW vg410:d vg296:u vg409:u
LdpX vg411:d vg412:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg413:d vg412:u #1 #0
AddImmediateX vg414:d vg411:u #10 #0
StpX vg414:u vg413:u [pg28,-,s1,x0,f0,c-,16]
Return vg410:u #0 #0 #0
)" },
    { "GcModule function 8, gc",
      isoline::compiler::testing::GcModule,
      8,
      GcSelection::Guarded,
      R"(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
MoveConstant vg2:d #3072 #1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #280 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #5 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #5 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 ?3
B ?3
MoveConstant vg31:d #540 #1
MoveConstant vg32:d #8 #1
MoveConstant vg33:d #0 #1
OrrX vg34:d pg32:u pg28:u
OrrX vg35:d pg32:u pg27:u
CallStub #26 vg34:u vg35:u vg31:u vg32:u vg33:u #0 #0 #0 ?6 vg36:d vg37:d
TrapIfPending vg36:u
B ?3
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
LdrX vg25:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg26:d [vg25,-,s1,x0,f0,c-,32]
UbfmX vg27:d vg18:u #32 #63
SubW vg28:d vg27:u vg23:u
AddImmediateX vg29:d vg28:u #4 #0
SubsX pg32:d vg29:u vg24:u
TrapIf #8 #28
AddExtendedX vg30:d vg22:u vg27:u #2
SturW vg26:u [vg30,-,s1,x0,f0,c-,0]
B ?3
LdrX vg39:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg40:d #540 #1
MoveConstant vg41:d #9 #1
MoveConstant vg42:d #0 #1
OrrX vg43:d pg32:u pg28:u
OrrX vg44:d pg32:u pg27:u
CallStub #26 vg43:u vg44:u vg40:u vg41:u vg42:u #0 #0 #0 ?6 vg45:d vg46:d
TrapIfPending vg45:u
LdrX vg47:d [pg28,-,s1,x0,f0,c-,8]
DupGeneralFourWords vf48:d vg1:u
AndsImmediateX pg32:d vg38:u #255
TrapIf #0 #24
LdrX vg49:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg50:d [vg49,-,s1,x0,f0,c-,0]
LdrW vg51:d [vg49,-,s1,x0,f0,c-,8]
LdrX vg52:d [vg49,-,s1,x0,f0,c-,16]
UbfmX vg53:d vg38:u #32 #63
SubW vg54:d vg53:u vg51:u
AddImmediateX vg55:d vg54:u #280 #0
SubsX pg32:d vg55:u vg52:u
TrapIf #8 #28
AddExtendedX vg56:d vg50:u vg53:u #2
AddImmediateX vg57:d vg56:u #264 #0
SturQ vf48:u [vg57,-,s1,x0,f0,c-,0]
AddImmediateW vg58:d vg1:u #1 #0
DupGeneralFourWords vf59:d vg58:u
AndsImmediateX pg32:d vg46:u #255
TrapIf #0 #24
UbfmX vg60:d vg46:u #32 #63
SubW vg61:d vg60:u vg51:u
AddImmediateX vg62:d vg61:u #544 #0
SubsX pg32:d vg62:u vg52:u
TrapIf #8 #28
AddExtendedX vg63:d vg50:u vg60:u #2
StrQ vf59:u [vg63,-,s1,x0,f0,c-,528]
AddImmediateX vg64:d vg56:u #264 #0
LdurQ vf65:d [vg64,-,s1,x0,f0,c-,0]
UmovWord vg66:d vf65:u #1
LdrQ vf67:d [vg63,-,s1,x0,f0,c-,528]
UmovWord vg68:d vf67:u #2
AddW vg69:d vg66:u vg68:u
LdpX vg70:d vg71:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg72:d vg71:u #1 #0
AddImmediateX vg73:d vg70:u #7 #0
StpX vg73:u vg72:u [pg28,-,s1,x0,f0,c-,16]
Return vg69:u #0 #0 #0
)" },
    { "Extra GC function 1, gc",
      ExtraGcModule,
      1,
      GcSelection::Guarded,
      R"(Entry #1 #2 #12
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
FmovD vf3:d pf0:u
FmovD vf4:d pf1:u
OrrX vg5:d pg32:u pg2:u
OrrX vg6:d pg32:u pg3:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #24
LdrX vg7:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg8:d [vg7,-,s1,x0,f0,c-,0]
LdrW vg9:d [vg7,-,s1,x0,f0,c-,8]
LdrX vg10:d [vg7,-,s1,x0,f0,c-,16]
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg9:u
AddImmediateX vg13:d vg12:u #9 #0
SubsX pg32:d vg13:u vg10:u
TrapIf #8 #28
AddExtendedX vg14:d vg8:u vg11:u #2
SturB vg2:u [vg14,-,s1,x0,f0,c-,8]
AddImmediateX vg15:d vg12:u #12 #0
SubsX pg32:d vg15:u vg10:u
TrapIf #8 #28
SturH vg2:u [vg14,-,s1,x0,f0,c-,10]
AddImmediateX vg16:d vg12:u #16 #0
SubsX pg32:d vg16:u vg10:u
TrapIf #8 #28
SturS vf3:u [vg14,-,s1,x0,f0,c-,12]
AddImmediateX vg17:d vg12:u #24 #0
SubsX pg32:d vg17:u vg10:u
TrapIf #8 #28
SturD vf4:u [vg14,-,s1,x0,f0,c-,16]
AddImmediateX vg18:d vg12:u #32 #0
SubsX pg32:d vg18:u vg10:u
TrapIf #8 #28
SturX vg5:u [vg14,-,s1,x0,f0,c-,24]
AddImmediateX vg19:d vg12:u #40 #0
SubsX pg32:d vg19:u vg10:u
TrapIf #8 #28
SturX vg6:u [vg14,-,s1,x0,f0,c-,32]
LdursbW vg20:d [vg14,-,s1,x0,f0,c-,8]
LdurH vg21:d [vg14,-,s1,x0,f0,c-,10]
AddW vg22:d vg20:u vg21:u
LdurS vf23:d [vg14,-,s1,x0,f0,c-,12]
FcmpS vf23:u vf23:u
CsincW vg24:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg24:u #0 #0
TrapIf #1 #3
MoveConstant vg26:d #3472883713 #0
FmovSW vf25:d vg26:u
MoveConstant vg28:d #1325400064 #0
FmovSW vf27:d vg28:u
FcmpS vf23:u vf25:u
CsincW vg29:d pg32:u pg32:u #13
FcmpS vf23:u vf27:u
CsincW vg30:d pg32:u pg32:u #5
AndW vg31:d vg29:u vg30:u
SubsImmediateW pg32:d vg31:u #0 #0
TrapIf #0 #2
FcmpS vf23:u vf23:u
TrapIf #6 #3
MoveConstant vg33:d #3472883713 #0
FmovSW vf32:d vg33:u
FcmpS vf23:u vf32:u
TrapIf #9 #2
MoveConstant vg35:d #1325400064 #0
FmovSW vf34:d vg35:u
FcmpS vf23:u vf34:u
TrapIf #10 #2
FcvtzsWS vg36:d vf23:u
LdurD vf37:d [vg14,-,s1,x0,f0,c-,16]
FcmpD vf37:u vf37:u
CsincW vg38:d pg32:u pg32:u #0
SubsImmediateW pg32:d vg38:u #0 #0
TrapIf #1 #3
MoveConstant vg40:d #-4476578029604175872 #1
FmovDX vf39:d vg40:u
MoveConstant vg42:d #4746794007248502784 #1
FmovDX vf41:d vg42:u
FcmpD vf37:u vf39:u
CsincW vg43:d pg32:u pg32:u #13
FcmpD vf37:u vf41:u
CsincW vg44:d pg32:u pg32:u #5
AndW vg45:d vg43:u vg44:u
SubsImmediateW pg32:d vg45:u #0 #0
TrapIf #0 #2
FcmpD vf37:u vf37:u
TrapIf #6 #3
MoveConstant vg47:d #-4476578029604175872 #1
FmovDX vf46:d vg47:u
FcmpD vf37:u vf46:u
TrapIf #9 #2
MoveConstant vg49:d #4746794007248502784 #1
FmovDX vf48:d vg49:u
FcmpD vf37:u vf48:u
TrapIf #10 #2
FcvtzsWD vg50:d vf37:u
LdurX vg51:d [vg14,-,s1,x0,f0,c-,24]
AndsImmediateX pg32:d vg51:u #255
CsincW vg52:d pg32:u pg32:u #1
LdurX vg53:d [vg14,-,s1,x0,f0,c-,32]
OrrW vg54:d pg32:u vg53:u
AddW vg55:d vg52:u vg54:u
AddW vg56:d vg50:u vg55:u
AddW vg57:d vg36:u vg56:u
AddW vg58:d vg22:u vg57:u
Return vg58:u #0 #0 #0
)" },
    { "Extra GC function 2, gc",
      ExtraGcModule,
      2,
      GcSelection::Guarded,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #24
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg1:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #9 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdurB vg10:d [vg9,-,s1,x0,f0,c-,8]
AddImmediateX vg11:d vg7:u #12 #0
SubsX pg32:d vg11:u vg5:u
TrapIf #8 #28
LdurshW vg12:d [vg9,-,s1,x0,f0,c-,10]
AddW vg13:d vg10:u vg12:u
Return vg13:u #0 #0 #0
)" },
    { "Extra GC function 3, gc",
      ExtraGcModule,
      3,
      GcSelection::Guarded,
      R"(Entry #1 #2 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,8]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,8]
UbfmX vg34:d vg1:u #0 #7
AddImmediateX vg35:d vg2:u #48 #0
SubImmediateW vg36:d vg34:u #4 #0
UbfmX vg37:d vg1:u #32 #63
SubW vg38:d vg37:u vg4:u
AddImmediateX vg39:d vg38:u #8 #0
AddExtendedX vg40:d vg3:u vg37:u #2
SubsImmediateW pg32:d vg36:u #1 #0
CselX vg41:d vg40:u vg35:u #9
CselX vg42:d vg39:u pg32:u #9
SubsX pg32:d vg42:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg36:u #1 #0
CsincW vg43:d pg32:u pg32:u #8
LdrW vg44:d [vg41,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
UbfmX vg57:d vg1:u #0 #7
MoveConstant vg59:d #17 #1
LsrvW vg58:d vg59:u vg57:u
AndImmediateW vg60:d vg58:u #1
UbfmX vg61:d vg1:u #0 #7
MoveConstant vg63:d #32 #1
LsrvW vg62:d vg63:u vg61:u
AndImmediateW vg64:d vg62:u #1
AddW vg65:d vg60:u vg64:u
AddW vg66:d vg56:u vg65:u
Return vg66:u #0 #0 #0
)" },
    { "Extra GC function 4, gc",
      ExtraGcModule,
      4,
      GcSelection::Guarded,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,12]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg10:d vg1:u #0 #7
AddImmediateX vg11:d vg2:u #48 #0
UbfmX vg12:d vg1:u #32 #63
AddShiftedX vg13:d vg8:u vg12:u #0 #5
SubsX pg32:d vg12:u vg9:u
CselX vg14:d vg13:u pg32:u #3
UbfmX vg15:d vg1:u #0 #7
SubsImmediateX pg32:d vg15:u #1 #0
CselX vg16:d vg14:u pg32:u #0
AddImmediateX vg17:d vg16:u #16 #0
SubsImmediateX pg32:d vg16:u #0 #0
CselX vg18:d vg17:u vg11:u #1
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg19:d pg32:u pg32:u #1
LdrW vg20:d [vg18,-,s1,x0,f0,c-,0]
LdrX vg21:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg22:d vg21:u vg20:u #0 #4
LdrW vg23:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg22,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg23:u #0 #0
CsincW vg25:d pg32:u pg32:u #3
MoveConstant vg26:d #0 #1
CselX vg27:d vg26:u pg32:u #2
LdrWRegister vg28:d [vg24,vg27,s4,x0,f0,c-,0]
SubsW pg32:d vg28:u vg7:u
CsincW vg29:d pg32:u pg32:u #1
AndW vg30:d vg25:u vg29:u
AndW vg31:d vg30:u vg19:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg32:d pg32:u pg32:u #1
OrrW vg33:d vg31:u vg32:u
LdrX vg34:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg35:d [vg34,-,s1,x0,f0,c-,12]
LdrX vg36:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg37:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg38:d vg1:u #0 #7
AddImmediateX vg39:d vg2:u #48 #0
UbfmX vg40:d vg1:u #32 #63
AddShiftedX vg41:d vg36:u vg40:u #0 #5
SubsX pg32:d vg40:u vg37:u
CselX vg42:d vg41:u pg32:u #3
UbfmX vg43:d vg1:u #0 #7
SubsImmediateX pg32:d vg43:u #1 #0
CselX vg44:d vg42:u pg32:u #0
AddImmediateX vg45:d vg44:u #16 #0
SubsImmediateX pg32:d vg44:u #0 #0
CselX vg46:d vg45:u vg39:u #1
SubsImmediateW pg32:d vg38:u #1 #0
CsincW vg47:d pg32:u pg32:u #1
LdrW vg48:d [vg46,-,s1,x0,f0,c-,0]
LdrX vg49:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg50:d vg49:u vg48:u #0 #4
LdrW vg51:d [vg50,-,s1,x0,f0,c-,8]
LdrX vg52:d [vg50,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg51:u #0 #0
CsincW vg53:d pg32:u pg32:u #3
MoveConstant vg54:d #0 #1
CselX vg55:d vg54:u pg32:u #2
LdrWRegister vg56:d [vg52,vg55,s4,x0,f0,c-,0]
SubsW pg32:d vg56:u vg35:u
CsincW vg57:d pg32:u pg32:u #1
AndW vg58:d vg53:u vg57:u
AndW vg59:d vg58:u vg47:u
AddW vg60:d vg33:u vg59:u
Return vg60:u #0 #0 #0
)" },
    { "Extra GC function 4, gc nospectre",
      ExtraGcModule,
      4,
      GcSelection::Unguarded,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,12]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
UbfmX vg9:d vg1:u #0 #7
AddImmediateX vg10:d vg2:u #48 #0
UbfmX vg11:d vg1:u #32 #63
AddShiftedX vg12:d vg8:u vg11:u #0 #5
UbfmX vg13:d vg1:u #0 #7
SubsImmediateX pg32:d vg13:u #1 #0
CselX vg14:d vg12:u pg32:u #0
AddImmediateX vg15:d vg14:u #16 #0
SubsImmediateX pg32:d vg14:u #0 #0
CselX vg16:d vg15:u vg10:u #1
SubsImmediateW pg32:d vg9:u #1 #0
CsincW vg17:d pg32:u pg32:u #1
LdrW vg18:d [vg16,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,12]
LdrX vg34:d [pg28,-,s1,x0,f0,c-,56]
UbfmX vg35:d vg1:u #0 #7
AddImmediateX vg36:d vg2:u #48 #0
UbfmX vg37:d vg1:u #32 #63
AddShiftedX vg38:d vg34:u vg37:u #0 #5
UbfmX vg39:d vg1:u #0 #7
SubsImmediateX pg32:d vg39:u #1 #0
CselX vg40:d vg38:u pg32:u #0
AddImmediateX vg41:d vg40:u #16 #0
SubsImmediateX pg32:d vg40:u #0 #0
CselX vg42:d vg41:u vg36:u #1
SubsImmediateW pg32:d vg35:u #1 #0
CsincW vg43:d pg32:u pg32:u #1
LdrW vg44:d [vg42,-,s1,x0,f0,c-,0]
LdrX vg45:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg46:d vg45:u vg44:u #0 #4
LdrW vg47:d [vg46,-,s1,x0,f0,c-,8]
LdrX vg48:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg49:d pg32:u pg32:u #3
MoveConstant vg50:d #0 #1
CselX vg51:d vg50:u pg32:u #2
LdrWRegister vg52:d [vg48,vg51,s4,x0,f0,c-,0]
SubsW pg32:d vg52:u vg33:u
CsincW vg53:d pg32:u pg32:u #1
AndW vg54:d vg49:u vg53:u
AndW vg55:d vg54:u vg43:u
AddW vg56:d vg31:u vg55:u
Return vg56:u #0 #0 #0
)" },
    { "Extra GC function 4, gc csdb",
      ExtraGcModule,
      4,
      GcSelection::Barrier,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,12]
LdrX vg8:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg9:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg10:d vg1:u #0 #7
AddImmediateX vg11:d vg2:u #48 #0
UbfmX vg12:d vg1:u #32 #63
AddShiftedX vg13:d vg8:u vg12:u #0 #5
SubsX pg32:d vg12:u vg9:u
CselX vg14:d vg13:u pg32:u #3
Csdb
UbfmX vg15:d vg1:u #0 #7
SubsImmediateX pg32:d vg15:u #1 #0
CselX vg16:d vg14:u pg32:u #0
Csdb
AddImmediateX vg17:d vg16:u #16 #0
SubsImmediateX pg32:d vg16:u #0 #0
CselX vg18:d vg17:u vg11:u #1
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg19:d pg32:u pg32:u #1
LdrW vg20:d [vg18,-,s1,x0,f0,c-,0]
LdrX vg21:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg22:d vg21:u vg20:u #0 #4
LdrW vg23:d [vg22,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg22,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg23:u #0 #0
CsincW vg25:d pg32:u pg32:u #3
MoveConstant vg26:d #0 #1
CselX vg27:d vg26:u pg32:u #2
LdrWRegister vg28:d [vg24,vg27,s4,x0,f0,c-,0]
SubsW pg32:d vg28:u vg7:u
CsincW vg29:d pg32:u pg32:u #1
AndW vg30:d vg25:u vg29:u
AndW vg31:d vg30:u vg19:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg32:d pg32:u pg32:u #1
OrrW vg33:d vg31:u vg32:u
LdrX vg34:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg35:d [vg34,-,s1,x0,f0,c-,12]
LdrX vg36:d [pg28,-,s1,x0,f0,c-,56]
LdrW vg37:d [pg28,-,s1,x0,f0,c-,92]
UbfmX vg38:d vg1:u #0 #7
AddImmediateX vg39:d vg2:u #48 #0
UbfmX vg40:d vg1:u #32 #63
AddShiftedX vg41:d vg36:u vg40:u #0 #5
SubsX pg32:d vg40:u vg37:u
CselX vg42:d vg41:u pg32:u #3
Csdb
UbfmX vg43:d vg1:u #0 #7
SubsImmediateX pg32:d vg43:u #1 #0
CselX vg44:d vg42:u pg32:u #0
Csdb
AddImmediateX vg45:d vg44:u #16 #0
SubsImmediateX pg32:d vg44:u #0 #0
CselX vg46:d vg45:u vg39:u #1
SubsImmediateW pg32:d vg38:u #1 #0
CsincW vg47:d pg32:u pg32:u #1
LdrW vg48:d [vg46,-,s1,x0,f0,c-,0]
LdrX vg49:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg50:d vg49:u vg48:u #0 #4
LdrW vg51:d [vg50,-,s1,x0,f0,c-,8]
LdrX vg52:d [vg50,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg51:u #0 #0
CsincW vg53:d pg32:u pg32:u #3
MoveConstant vg54:d #0 #1
CselX vg55:d vg54:u pg32:u #2
LdrWRegister vg56:d [vg52,vg55,s4,x0,f0,c-,0]
SubsW pg32:d vg56:u vg35:u
CsincW vg57:d pg32:u pg32:u #1
AndW vg58:d vg53:u vg57:u
AndW vg59:d vg58:u vg47:u
AddW vg60:d vg33:u vg59:u
Return vg60:u #0 #0 #0
)" },
    { "Extra GC function 5, gc",
      ExtraGcModule,
      5,
      GcSelection::Guarded,
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,8]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
AndsImmediateX pg32:d vg1:u #255
CsincW vg30:d pg32:u pg32:u #1
OrrW vg31:d vg29:u vg30:u
SubsImmediateW pg32:d vg31:u #0 #0
TrapIf #0 #22
Return vg1:u #0 #0 #0
)" },
    { "Extra GC function 6, gc",
      ExtraGcModule,
      6,
      GcSelection::Guarded,
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateX vg2:d vg1:u #-65281
MoveConstant vg3:d #1792 #1
MoveConstant vg4:d #3072 #1
AndsImmediateX pg32:d vg1:u #255
CselX vg5:d vg4:u vg3:u #0
OrrX vg6:d vg2:u vg5:u
AndImmediateX vg7:d vg6:u #-65281
MoveConstant vg8:d #256 #1
MoveConstant vg9:d #1024 #1
AndsImmediateX pg32:d vg6:u #255
CselX vg10:d vg9:u vg8:u #0
OrrX vg11:d vg7:u vg10:u
Return vg11:u #0 #0 #0
)" },
    { "Extra GC function 7, gc",
      ExtraGcModule,
      7,
      GcSelection::Guarded,
      R"(Entry #1 #2 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndImmediateX vg2:d vg1:u #-65281
MoveConstant vg3:d #256 #1
MoveConstant vg4:d #1024 #1
AndsImmediateX pg32:d vg1:u #255
CselX vg5:d vg4:u vg3:u #0
OrrX vg6:d vg2:u vg5:u
Return vg6:u #0 #0 #0
)" },
    { "Extra GC function 8, gc",
      ExtraGcModule,
      8,
      GcSelection::Guarded,
      R"(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,24]
LdrX vg4:d [vg2,-,s1,x0,f0,c-,32]
AddImmediateX vg5:d vg3:u #8 #0
SubsX pg32:d vg5:u vg4:u
CsincW vg6:d pg32:u pg32:u #8
LdrX vg7:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg7:u #1 #0
CsincW vg8:d pg32:u pg32:u #3
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg10:d [vg9,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg10:u #0 #0
CsincW vg11:d pg32:u pg32:u #1
AndW vg12:d vg6:u vg8:u
AndW vg13:d vg12:u vg11:u
MoveConstant vg14:d #1796 #1
AddShiftedX vg15:d vg14:u vg3:u #0 #32
SubImmediateX vg16:d vg7:u #1 #0
SubsImmediateW pg32:d vg13:u #0 #0
CselX vg17:d vg15:u pg32:u #1
CselX vg18:d vg5:u vg3:u #1
CselX vg19:d vg16:u vg7:u #1
StrX vg18:u [vg2,-,s1,x0,f0,c-,24]
StrX vg19:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg17:u #255
BCond #0 ?3
B ?3
MoveConstant vg30:d #540 #1
MoveConstant vg31:d #1 #1
MoveConstant vg32:d #0 #1
OrrX vg33:d pg32:u pg28:u
OrrX vg34:d pg32:u pg27:u
CallStub #26 vg33:u vg34:u vg30:u vg31:u vg32:u #0 #0 #0 ?6 vg35:d vg36:d
TrapIfPending vg35:u
B ?3
LdrX vg20:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg21:d [vg20,-,s1,x0,f0,c-,0]
LdrW vg22:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg23:d [vg20,-,s1,x0,f0,c-,16]
LdrX vg24:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg25:d [vg24,-,s1,x0,f0,c-,4]
UbfmX vg26:d vg17:u #32 #63
SubW vg27:d vg26:u vg22:u
AddImmediateX vg28:d vg27:u #4 #0
SubsX pg32:d vg28:u vg23:u
TrapIf #8 #28
AddExtendedX vg29:d vg21:u vg26:u #2
SturW vg25:u [vg29,-,s1,x0,f0,c-,0]
B ?3
LdrX vg38:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg39:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg40:d [vg39,-,s1,x0,f0,c-,24]
LdrX vg41:d [vg39,-,s1,x0,f0,c-,32]
AddImmediateX vg42:d vg40:u #8 #0
SubsX pg32:d vg42:u vg41:u
CsincW vg43:d pg32:u pg32:u #8
LdrX vg44:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg44:u #1 #0
CsincW vg45:d pg32:u pg32:u #3
LdrX vg46:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg47:d [vg46,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg47:u #0 #0
CsincW vg48:d pg32:u pg32:u #1
AndW vg49:d vg43:u vg45:u
AndW vg50:d vg49:u vg48:u
MoveConstant vg51:d #1796 #1
AddShiftedX vg52:d vg51:u vg40:u #0 #32
SubImmediateX vg53:d vg44:u #1 #0
SubsImmediateW pg32:d vg50:u #0 #0
CselX vg54:d vg52:u pg32:u #1
CselX vg55:d vg42:u vg40:u #1
CselX vg56:d vg53:u vg44:u #1
StrX vg55:u [vg39,-,s1,x0,f0,c-,24]
StrX vg56:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg54:u #255
BCond #0 ?3
B ?3
MoveConstant vg67:d #540 #1
MoveConstant vg68:d #1 #1
MoveConstant vg69:d #0 #1
OrrX vg70:d pg32:u pg28:u
OrrX vg71:d pg32:u pg27:u
CallStub #26 vg70:u vg71:u vg67:u vg68:u vg69:u #0 #0 #0 ?6 vg72:d vg73:d
TrapIfPending vg72:u
B ?3
LdrX vg57:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg58:d [vg57,-,s1,x0,f0,c-,0]
LdrW vg59:d [vg57,-,s1,x0,f0,c-,8]
LdrX vg60:d [vg57,-,s1,x0,f0,c-,16]
LdrX vg61:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg62:d [vg61,-,s1,x0,f0,c-,4]
UbfmX vg63:d vg54:u #32 #63
SubW vg64:d vg63:u vg59:u
AddImmediateX vg65:d vg64:u #4 #0
SubsX pg32:d vg65:u vg60:u
TrapIf #8 #28
AddExtendedX vg66:d vg58:u vg63:u #2
SturW vg62:u [vg66,-,s1,x0,f0,c-,0]
B ?3
LdrX vg75:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg76:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg77:d [vg76,-,s1,x0,f0,c-,24]
LdrX vg78:d [vg76,-,s1,x0,f0,c-,32]
AddImmediateX vg79:d vg77:u #16 #0
SubsX pg32:d vg79:u vg78:u
CsincW vg80:d pg32:u pg32:u #8
LdrX vg81:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg81:u #1 #0
CsincW vg82:d pg32:u pg32:u #3
LdrX vg83:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg84:d [vg83,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg84:u #0 #0
CsincW vg85:d pg32:u pg32:u #1
AndW vg86:d vg80:u vg82:u
AndW vg87:d vg86:u vg85:u
MoveConstant vg88:d #1797 #1
AddShiftedX vg89:d vg88:u vg77:u #0 #32
SubImmediateX vg90:d vg81:u #1 #0
SubsImmediateW pg32:d vg87:u #0 #0
CselX vg91:d vg89:u pg32:u #1
CselX vg92:d vg79:u vg77:u #1
CselX vg93:d vg90:u vg81:u #1
StrX vg92:u [vg76,-,s1,x0,f0,c-,24]
StrX vg93:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg91:u #255
BCond #0 ?3
B ?3
MoveConstant vg106:d #547 #1
MoveConstant vg107:d #5 #1
MoveConstant vg108:d #0 #1
OrrX vg109:d pg32:u pg28:u
OrrX vg110:d pg32:u pg27:u
CallStub #26 vg109:u vg110:u vg106:u vg107:u vg108:u #0 #0 #0 ?6 vg111:d vg112:d
TrapIfPending vg111:u
B ?3
LdrX vg94:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg95:d [vg94,-,s1,x0,f0,c-,0]
LdrW vg96:d [vg94,-,s1,x0,f0,c-,8]
LdrX vg97:d [vg94,-,s1,x0,f0,c-,16]
LdrX vg98:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg99:d [vg98,-,s1,x0,f0,c-,20]
UbfmX vg100:d vg91:u #32 #63
SubW vg101:d vg100:u vg96:u
AddImmediateX vg102:d vg101:u #4 #0
SubsX pg32:d vg102:u vg97:u
TrapIf #8 #28
AddExtendedX vg103:d vg95:u vg100:u #2
SturW vg99:u [vg103,-,s1,x0,f0,c-,0]
MoveConstant vg104:d #0 #0
AddImmediateX vg105:d vg101:u #12 #0
SubsX pg32:d vg105:u vg97:u
TrapIf #8 #28
SturW vg104:u [vg103,-,s1,x0,f0,c-,8]
B ?3
LdrX vg114:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg115:d #1 #0
MoveConstant vg116:d #2 #0
MoveConstant vg117:d #3 #0
LdrX vg118:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg119:d [vg118,-,s1,x0,f0,c-,24]
LdrX vg120:d [vg118,-,s1,x0,f0,c-,32]
AddImmediateX vg121:d vg119:u #24 #0
SubsX pg32:d vg121:u vg120:u
CsincW vg122:d pg32:u pg32:u #8
LdrX vg123:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg123:u #1 #0
CsincW vg124:d pg32:u pg32:u #3
LdrX vg125:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg126:d [vg125,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg126:u #0 #0
CsincW vg127:d pg32:u pg32:u #1
AndW vg128:d vg122:u vg124:u
AndW vg129:d vg128:u vg127:u
MoveConstant vg130:d #1797 #1
AddShiftedX vg131:d vg130:u vg119:u #0 #32
SubImmediateX vg132:d vg123:u #1 #0
SubsImmediateW pg32:d vg129:u #0 #0
CselX vg133:d vg131:u pg32:u #1
CselX vg134:d vg121:u vg119:u #1
CselX vg135:d vg132:u vg123:u #1
StrX vg134:u [vg118,-,s1,x0,f0,c-,24]
StrX vg135:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg133:u #255
BCond #0 ?3
B ?3
LdrX vg151:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg151,-,s1,x0,f0,c-,0]
StrX pg32:u [vg151,-,s1,x0,f0,c-,8]
StrW vg115:u [vg151,-,s1,x0,f0,c-,0]
StrX pg32:u [vg151,-,s1,x0,f0,c-,16]
StrX pg32:u [vg151,-,s1,x0,f0,c-,24]
StrW vg116:u [vg151,-,s1,x0,f0,c-,16]
StrX pg32:u [vg151,-,s1,x0,f0,c-,32]
StrX pg32:u [vg151,-,s1,x0,f0,c-,40]
StrW vg117:u [vg151,-,s1,x0,f0,c-,32]
MoveConstant vg152:d #547 #1
MoveConstant vg153:d #4 #1
MoveConstant vg154:d #3 #1
OrrX vg155:d pg32:u pg28:u
OrrX vg156:d pg32:u pg27:u
CallStub #26 vg155:u vg156:u vg152:u vg153:u vg154:u #0 #0 #0 ?6 vg157:d vg158:d
TrapIfPending vg157:u
B ?3
LdrX vg136:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg137:d [vg136,-,s1,x0,f0,c-,0]
LdrW vg138:d [vg136,-,s1,x0,f0,c-,8]
LdrX vg139:d [vg136,-,s1,x0,f0,c-,16]
LdrX vg140:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg141:d [vg140,-,s1,x0,f0,c-,16]
UbfmX vg142:d vg133:u #32 #63
SubW vg143:d vg142:u vg138:u
AddImmediateX vg144:d vg143:u #4 #0
SubsX pg32:d vg144:u vg139:u
TrapIf #8 #28
AddExtendedX vg145:d vg137:u vg142:u #2
SturW vg141:u [vg145,-,s1,x0,f0,c-,0]
MoveConstant vg146:d #3 #0
AddImmediateX vg147:d vg143:u #12 #0
SubsX pg32:d vg147:u vg139:u
TrapIf #8 #28
SturW vg146:u [vg145,-,s1,x0,f0,c-,8]
AddImmediateX vg148:d vg143:u #17 #0
SubsX pg32:d vg148:u vg139:u
TrapIf #8 #28
SturB vg115:u [vg145,-,s1,x0,f0,c-,16]
AddImmediateX vg149:d vg143:u #18 #0
SubsX pg32:d vg149:u vg139:u
TrapIf #8 #28
SturB vg116:u [vg145,-,s1,x0,f0,c-,17]
AddImmediateX vg150:d vg143:u #19 #0
SubsX pg32:d vg150:u vg139:u
TrapIf #8 #28
SturB vg117:u [vg145,-,s1,x0,f0,c-,18]
B ?3
LdrX vg160:d [pg28,-,s1,x0,f0,c-,8]
OrrW vg161:d pg32:u vg1:u
AddImmediateX vg162:d vg161:u #23 #0
AndImmediateX vg163:d vg162:u #-8
LdrX vg164:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg165:d [vg164,-,s1,x0,f0,c-,24]
LdrX vg166:d [vg164,-,s1,x0,f0,c-,32]
AddX vg167:d vg165:u vg163:u
SubsX pg32:d vg167:u vg166:u
CsincW vg168:d pg32:u pg32:u #8
AddImmediateX vg169:d vg163:u #63 #0
UbfmX vg170:d vg169:u #6 #63
LdrX vg171:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg171:u vg170:u
CsincW vg172:d pg32:u pg32:u #3
LdrX vg173:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg174:d [vg173,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg174:u #0 #0
CsincW vg175:d pg32:u pg32:u #1
AndW vg176:d vg168:u vg172:u
AndW vg177:d vg176:u vg175:u
MoveConstant vg178:d #1797 #1
AddShiftedX vg179:d vg178:u vg165:u #0 #32
SubX vg180:d vg171:u vg170:u
SubsImmediateW pg32:d vg177:u #0 #0
CselX vg181:d vg179:u pg32:u #1
CselX vg182:d vg167:u vg165:u #1
CselX vg183:d vg180:u vg171:u #1
StrX vg182:u [vg164,-,s1,x0,f0,c-,24]
StrX vg183:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg181:u #255
BCond #0 ?3
B ?3
LdrX vg195:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg195,-,s1,x0,f0,c-,0]
StrX pg32:u [vg195,-,s1,x0,f0,c-,8]
StrW vg1:u [vg195,-,s1,x0,f0,c-,0]
MoveConstant vg196:d #546 #1
MoveConstant vg197:d #4 #1
MoveConstant vg198:d #0 #1
OrrX vg199:d pg32:u pg28:u
OrrX vg200:d pg32:u pg27:u
CallStub #26 vg199:u vg200:u vg196:u vg197:u vg198:u #0 #0 #0 ?6 vg201:d vg202:d
TrapIfPending vg201:u
B ?3
LdrX vg184:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg185:d [vg184,-,s1,x0,f0,c-,0]
LdrW vg186:d [vg184,-,s1,x0,f0,c-,8]
LdrX vg187:d [vg184,-,s1,x0,f0,c-,16]
LdrX vg188:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg189:d [vg188,-,s1,x0,f0,c-,16]
UbfmX vg190:d vg181:u #32 #63
SubW vg191:d vg190:u vg186:u
AddImmediateX vg192:d vg191:u #4 #0
SubsX pg32:d vg192:u vg187:u
TrapIf #8 #28
AddExtendedX vg193:d vg185:u vg190:u #2
SturW vg189:u [vg193,-,s1,x0,f0,c-,0]
AddImmediateX vg194:d vg191:u #12 #0
SubsX pg32:d vg194:u vg187:u
TrapIf #8 #28
SturW vg1:u [vg193,-,s1,x0,f0,c-,8]
B ?3
LdrX vg204:d [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg203:u #255
TrapIf #0 #25
LdrX vg205:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg206:d [vg205,-,s1,x0,f0,c-,0]
LdrW vg207:d [vg205,-,s1,x0,f0,c-,8]
LdrX vg208:d [vg205,-,s1,x0,f0,c-,16]
UbfmX vg209:d vg203:u #32 #63
SubW vg210:d vg209:u vg207:u
AddImmediateX vg211:d vg210:u #16 #0
SubsX pg32:d vg211:u vg208:u
TrapIf #8 #28
AddExtendedX vg212:d vg206:u vg209:u #2
LdrW vg213:d [vg212,-,s1,x0,f0,c-,8]
LdpX vg214:d vg215:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg216:d vg215:u #1 #0
AddImmediateX vg217:d vg214:u #5 #0
StpX vg217:u vg216:u [pg28,-,s1,x0,f0,c-,16]
Return vg213:u #0 #0 #0
)" },
    { "Extra GC function 9, gc",
      ExtraGcModule,
      9,
      GcSelection::Guarded,
      R"(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #32 #63
SubW vg9:d vg8:u vg6:u
AddImmediateX vg10:d vg9:u #16 #0
SubsX pg32:d vg10:u vg7:u
TrapIf #8 #28
AddExtendedX vg11:d vg5:u vg8:u #2
LdrW vg12:d [vg11,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
CselW vg13:d vg3:u pg32:u #3
AddShiftedX vg14:d vg9:u vg13:u #0 #0
AddImmediateX vg15:d vg14:u #17 #0
SubsX pg32:d vg15:u vg7:u
TrapIf #8 #28
AddShiftedX vg16:d vg5:u vg13:u #0 #0
AddExtendedX vg17:d vg16:u vg8:u #2
LdurB vg18:d [vg17,-,s1,x0,f0,c-,16]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
CselW vg19:d vg3:u pg32:u #3
AddShiftedX vg20:d vg9:u vg19:u #0 #0
AddImmediateX vg21:d vg20:u #17 #0
SubsX pg32:d vg21:u vg7:u
TrapIf #8 #28
AddShiftedX vg22:d vg5:u vg19:u #0 #0
AddExtendedX vg23:d vg22:u vg8:u #2
LdursbW vg24:d [vg23,-,s1,x0,f0,c-,16]
AddW vg25:d vg18:u vg24:u
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
UbfmX vg26:d vg2:u #32 #63
SubW vg27:d vg26:u vg6:u
AddImmediateX vg28:d vg27:u #16 #0
SubsX pg32:d vg28:u vg7:u
TrapIf #8 #28
AddExtendedX vg29:d vg5:u vg26:u #2
LdrW vg30:d [vg29,-,s1,x0,f0,c-,8]
AddW vg31:d vg12:u vg30:u
AddW vg32:d vg25:u vg31:u
Return vg32:u #0 #0 #0
)" },
    { "Extra GC function 9, gc nospectre",
      ExtraGcModule,
      9,
      GcSelection::Unguarded,
      R"(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #32 #63
SubW vg9:d vg8:u vg6:u
AddImmediateX vg10:d vg9:u #16 #0
SubsX pg32:d vg10:u vg7:u
TrapIf #8 #28
AddExtendedX vg11:d vg5:u vg8:u #2
LdrW vg12:d [vg11,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
OrrW vg13:d pg32:u vg3:u
AddShiftedX vg14:d vg9:u vg13:u #0 #0
AddImmediateX vg15:d vg14:u #17 #0
SubsX pg32:d vg15:u vg7:u
TrapIf #8 #28
AddShiftedX vg16:d vg5:u vg13:u #0 #0
AddExtendedX vg17:d vg16:u vg8:u #2
LdurB vg18:d [vg17,-,s1,x0,f0,c-,16]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
OrrW vg19:d pg32:u vg3:u
AddShiftedX vg20:d vg9:u vg19:u #0 #0
AddImmediateX vg21:d vg20:u #17 #0
SubsX pg32:d vg21:u vg7:u
TrapIf #8 #28
AddShiftedX vg22:d vg5:u vg19:u #0 #0
AddExtendedX vg23:d vg22:u vg8:u #2
LdursbW vg24:d [vg23,-,s1,x0,f0,c-,16]
AddW vg25:d vg18:u vg24:u
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
UbfmX vg26:d vg2:u #32 #63
SubW vg27:d vg26:u vg6:u
AddImmediateX vg28:d vg27:u #16 #0
SubsX pg32:d vg28:u vg7:u
TrapIf #8 #28
AddExtendedX vg29:d vg5:u vg26:u #2
LdrW vg30:d [vg29,-,s1,x0,f0,c-,8]
AddW vg31:d vg12:u vg30:u
AddW vg32:d vg25:u vg31:u
Return vg32:u #0 #0 #0
)" },
    { "Extra GC function 9, gc csdb",
      ExtraGcModule,
      9,
      GcSelection::Barrier,
      R"(Entry #1 #2 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg4:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg5:d [vg4,-,s1,x0,f0,c-,0]
LdrW vg6:d [vg4,-,s1,x0,f0,c-,8]
LdrX vg7:d [vg4,-,s1,x0,f0,c-,16]
UbfmX vg8:d vg1:u #32 #63
SubW vg9:d vg8:u vg6:u
AddImmediateX vg10:d vg9:u #16 #0
SubsX pg32:d vg10:u vg7:u
TrapIf #8 #28
AddExtendedX vg11:d vg5:u vg8:u #2
LdrW vg12:d [vg11,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
CselW vg13:d vg3:u pg32:u #3
Csdb
AddShiftedX vg14:d vg9:u vg13:u #0 #0
AddImmediateX vg15:d vg14:u #17 #0
SubsX pg32:d vg15:u vg7:u
TrapIf #8 #28
AddShiftedX vg16:d vg5:u vg13:u #0 #0
AddExtendedX vg17:d vg16:u vg8:u #2
LdurB vg18:d [vg17,-,s1,x0,f0,c-,16]
SubsW pg32:d vg3:u vg12:u
TrapIf #2 #23
CselW vg19:d vg3:u pg32:u #3
Csdb
AddShiftedX vg20:d vg9:u vg19:u #0 #0
AddImmediateX vg21:d vg20:u #17 #0
SubsX pg32:d vg21:u vg7:u
TrapIf #8 #28
AddShiftedX vg22:d vg5:u vg19:u #0 #0
AddExtendedX vg23:d vg22:u vg8:u #2
LdursbW vg24:d [vg23,-,s1,x0,f0,c-,16]
AddW vg25:d vg18:u vg24:u
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
UbfmX vg26:d vg2:u #32 #63
SubW vg27:d vg26:u vg6:u
AddImmediateX vg28:d vg27:u #16 #0
SubsX pg32:d vg28:u vg7:u
TrapIf #8 #28
AddExtendedX vg29:d vg5:u vg26:u #2
LdrW vg30:d [vg29,-,s1,x0,f0,c-,8]
AddW vg31:d vg12:u vg30:u
AddW vg32:d vg25:u vg31:u
Return vg32:u #0 #0 #0
)" },
    { "Extra GC function 10, gc",
      ExtraGcModule,
      10,
      GcSelection::Guarded,
      R"(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #2
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #2
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #16383 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #62 #61
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #2
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #2
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u ?3
B ?3
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg67:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg68:d [vg67,-,s1,x0,f0,c-,0]
LdrW vg69:d [vg67,-,s1,x0,f0,c-,8]
LdrX vg70:d [vg67,-,s1,x0,f0,c-,16]
UbfmX vg71:d vg1:u #32 #63
SubW vg72:d vg71:u vg69:u
AddImmediateX vg73:d vg72:u #16 #0
SubsX pg32:d vg73:u vg70:u
TrapIf #8 #28
AddExtendedX vg74:d vg68:u vg71:u #2
LdrW vg75:d [vg74,-,s1,x0,f0,c-,8]
AddShiftedX vg76:d vg72:u vg75:u #0 #2
AddImmediateX vg77:d vg76:u #16 #0
SubsX pg32:d vg77:u vg70:u
TrapIf #8 #28
AddShiftedX vg78:d vg72:u vg75:u #0 #2
AddImmediateX vg79:d vg78:u #16 #0
SubsX pg32:d vg79:u vg70:u
TrapIf #8 #28
OrrW vg80:d pg32:u vg4:u
OrrW vg81:d pg32:u vg3:u
OrrW vg82:d pg32:u vg5:u
AddX vg83:d vg80:u vg82:u
SubsX pg32:d vg83:u vg75:u
CsincW vg84:d pg32:u pg32:u #8
AddX vg85:d vg81:u vg82:u
SubsX pg32:d vg85:u vg75:u
CsincW vg86:d pg32:u pg32:u #8
SubImmediateX vg87:d vg82:u #1 #0
MoveConstant vg88:d #16383 #1
SubsX pg32:d vg87:u vg88:u
CsincW vg89:d pg32:u pg32:u #8
LdrX vg90:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg90:u #0 #0
CsincW vg91:d pg32:u pg32:u #0
LdrX vg92:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg93:d [vg92,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg93:u #0 #0
CsincW vg94:d pg32:u pg32:u #1
AndW vg95:d vg84:u vg86:u
AndW vg96:d vg95:u vg89:u
AndW vg97:d vg96:u vg91:u
AndW vg98:d vg97:u vg94:u
SubX vg99:d vg90:u vg98:u
StrX vg99:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg100:d vg82:u #62 #61
SubsImmediateW pg32:d vg98:u #0 #0
CselX vg101:d vg100:u pg32:u #1
AddShiftedX vg102:d vg71:u vg80:u #0 #2
AddImmediateX vg103:d vg102:u #16 #0
AddShiftedX vg104:d vg71:u vg81:u #0 #2
AddImmediateX vg105:d vg104:u #16 #0
OrrX vg106:d pg32:u pg28:u
OrrX vg107:d pg32:u pg27:u
CallStub #29 vg106:u vg107:u vg103:u vg105:u vg101:u #0 #0 #0 ?6 vg108:d vg109:d
TrapIfPending vg108:u
CbnzW vg98:u ?3
B ?3
B ?3
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #5 #1
MoveConstant vg61:d #5 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B ?3
LdrX vg122:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg123:d vg124:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg125:d vg124:u #1 #0
AddImmediateX vg126:d vg123:u #11 #0
StpX vg126:u vg125:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B ?3
LdrX vg110:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg111:d vg1:u #0 #15
StrX vg111:u [vg110,-,s1,x0,f0,c-,0]
UbfmX vg112:d vg1:u #32 #63
StrX vg112:u [vg110,-,s1,x0,f0,c-,8]
StrX pg32:u [vg110,-,s1,x0,f0,c-,16]
StrX pg32:u [vg110,-,s1,x0,f0,c-,24]
StrW vg4:u [vg110,-,s1,x0,f0,c-,16]
UbfmX vg113:d vg1:u #0 #15
StrX vg113:u [vg110,-,s1,x0,f0,c-,32]
UbfmX vg114:d vg1:u #32 #63
StrX vg114:u [vg110,-,s1,x0,f0,c-,40]
StrX pg32:u [vg110,-,s1,x0,f0,c-,48]
StrX pg32:u [vg110,-,s1,x0,f0,c-,56]
StrW vg3:u [vg110,-,s1,x0,f0,c-,48]
StrX pg32:u [vg110,-,s1,x0,f0,c-,64]
StrX pg32:u [vg110,-,s1,x0,f0,c-,72]
StrW vg5:u [vg110,-,s1,x0,f0,c-,64]
MoveConstant vg115:d #556 #1
MoveConstant vg116:d #5 #1
MoveConstant vg117:d #5 #1
OrrX vg118:d pg32:u pg28:u
OrrX vg119:d pg32:u pg27:u
CallStub #27 vg118:u vg119:u vg115:u vg116:u vg117:u #0 #0 #0 ?6 vg120:d vg121:d
TrapIfPending vg120:u
B ?3
)" },
    { "Extra GC function 11, gc",
      ExtraGcModule,
      11,
      GcSelection::Guarded,
      R"(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #0
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #0
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #65535 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #0 #63
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #0
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #0
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u ?3
B ?3
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
MoveConstant vg67:d #7 #0
LdrX vg68:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg69:d vg1:u #0 #15
StrX vg69:u [vg68,-,s1,x0,f0,c-,0]
UbfmX vg70:d vg1:u #32 #63
StrX vg70:u [vg68,-,s1,x0,f0,c-,8]
StrX pg32:u [vg68,-,s1,x0,f0,c-,16]
StrX pg32:u [vg68,-,s1,x0,f0,c-,24]
StrW vg3:u [vg68,-,s1,x0,f0,c-,16]
StrX pg32:u [vg68,-,s1,x0,f0,c-,32]
StrX pg32:u [vg68,-,s1,x0,f0,c-,40]
StrW vg67:u [vg68,-,s1,x0,f0,c-,32]
StrX pg32:u [vg68,-,s1,x0,f0,c-,48]
StrX pg32:u [vg68,-,s1,x0,f0,c-,56]
StrW vg5:u [vg68,-,s1,x0,f0,c-,48]
MoveConstant vg71:d #555 #1
MoveConstant vg72:d #4 #1
MoveConstant vg73:d #0 #1
OrrX vg74:d pg32:u pg28:u
OrrX vg75:d pg32:u pg27:u
CallStub #27 vg74:u vg75:u vg71:u vg72:u vg73:u #0 #0 #0 ?6 vg76:d vg77:d
TrapIfPending vg76:u
LdrX vg78:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg79:d vg80:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg81:d vg80:u #1 #0
AddImmediateX vg82:d vg79:u #11 #0
StpX vg82:u vg81:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B ?3
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #4 #1
MoveConstant vg61:d #4 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B ?3
)" },
    { "Extra GC function 12, gc",
      ExtraGcModule,
      12,
      GcSelection::Guarded,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
LdrX vg6:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg7:d [vg6,-,s1,x0,f0,c-,8]
UbfmX vg8:d vg1:u #0 #7
AddImmediateX vg9:d vg2:u #48 #0
SubImmediateW vg10:d vg8:u #4 #0
UbfmX vg11:d vg1:u #32 #63
SubW vg12:d vg11:u vg4:u
AddImmediateX vg13:d vg12:u #8 #0
AddExtendedX vg14:d vg3:u vg11:u #2
SubsImmediateW pg32:d vg10:u #1 #0
CselX vg15:d vg14:u vg9:u #9
CselX vg16:d vg13:u pg32:u #9
SubsX pg32:d vg16:u vg5:u
TrapIf #8 #28
SubsImmediateW pg32:d vg10:u #1 #0
CsincW vg17:d pg32:u pg32:u #8
LdrW vg18:d [vg15,-,s1,x0,f0,c-,0]
LdrX vg19:d [vg2,-,s1,x0,f0,c-,40]
AddShiftedX vg20:d vg19:u vg18:u #0 #4
LdrW vg21:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg20,-,s1,x0,f0,c-,0]
SubsImmediateW pg32:d vg21:u #0 #0
CsincW vg23:d pg32:u pg32:u #3
MoveConstant vg24:d #0 #1
CselX vg25:d vg24:u pg32:u #2
LdrWRegister vg26:d [vg22,vg25,s4,x0,f0,c-,0]
SubsW pg32:d vg26:u vg7:u
CsincW vg27:d pg32:u pg32:u #1
AndW vg28:d vg23:u vg27:u
AndW vg29:d vg28:u vg17:u
CbzW vg29:u ?3
B ?3
MoveConstant vg39:d #0 #0
Return vg39:u #0 #0 #0
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #24
LdrX vg30:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg31:d [vg30,-,s1,x0,f0,c-,0]
LdrW vg32:d [vg30,-,s1,x0,f0,c-,8]
LdrX vg33:d [vg30,-,s1,x0,f0,c-,16]
UbfmX vg34:d vg1:u #32 #63
SubW vg35:d vg34:u vg32:u
AddImmediateX vg36:d vg35:u #12 #0
SubsX pg32:d vg36:u vg33:u
TrapIf #8 #28
AddExtendedX vg37:d vg31:u vg34:u #2
LdurW vg38:d [vg37,-,s1,x0,f0,c-,8]
Return vg38:u #0 #0 #0
)" },
    { "Extra GC function 13, gc",
      ExtraGcModule,
      13,
      GcSelection::Guarded,
      R"(Entry #1 #2 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B ?3
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #24
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,0]
LdrW vg4:d [vg2,-,s1,x0,f0,c-,8]
LdrX vg5:d [vg2,-,s1,x0,f0,c-,16]
UbfmX vg6:d vg1:u #32 #63
SubW vg7:d vg6:u vg4:u
AddImmediateX vg8:d vg7:u #12 #0
SubsX pg32:d vg8:u vg5:u
TrapIf #8 #28
AddExtendedX vg9:d vg3:u vg6:u #2
LdurW vg10:d [vg9,-,s1,x0,f0,c-,8]
LdurW vg11:d [vg9,-,s1,x0,f0,c-,8]
AddW vg12:d vg10:u vg11:u
Return vg12:u #0 #0 #0
)" },
});

} // namespace

TEST_CASE("Arm64Steps.garbageCollectionEmitsTheOldCode")
{
    for (auto const& oldCode: GarbageCollection)
    {
        INFO(oldCode.name);
        auto const selected = testing::selectOf(testing::bytesOf(oldCode.wat),
                                                gcOptionsOf(oldCode.codeIndex, oldCode.selection));
        CHECK(textOf(*selected->function) == oldCode.printed);
    }
}

TEST_CASE("Arm64Steps.secondFieldAccessReusesTheCheck")
{
    // Review Focus 2 of #528's stages 3 to 7: the second struct.get of an object in a stretch takes the
    // block's check (the CheckedObject memo, Fact::ObjectChecked), not a new one: one lsr of its word (ubfm),
    // one sub of the active half's start, one reach check (subs, HeapCorrupted) and one pointer (add uxtw)
    // for both loads; a field further on extends the check once more, and nothing else.
    constexpr auto Wat = std::string_view { R"((module
      (type $s (struct (field i32) (field i64)))
      (func (param (ref $s)) (result i32)
        (i32.add (struct.get $s 0 (local.get 0)) (struct.get $s 0 (local.get 0))))
      (func (param (ref $s)) (result i64)
        (i64.add (i64.extend_i32_u (struct.get $s 0 (local.get 0))) (struct.get $s 1 (local.get 0)))))
    )" };
    auto const countOf = [](machine::MachineFunction const& function, std::string_view name) {
        return std::ranges::count(testing::namesOf(function), name);
    };
    auto const same = testing::selectOf(testing::bytesOf(Wat), gcOptionsOf(0, GcSelection::Guarded));
    INFO(textOf(*same->function));
    CHECK(same->statistics.hitsOf(SelectionRowId::LoadField) == 2);
    CHECK(countOf(*same->function, "UbfmX") == 1);
    CHECK(countOf(*same->function, "SubW") == 1);
    CHECK(countOf(*same->function, "SubsX") == 1);
    CHECK(countOf(*same->function, "AddExtendedX") == 1);
    CHECK(countOf(*same->function, "LdurW") == 2);
    auto const further = testing::selectOf(testing::bytesOf(Wat), gcOptionsOf(1, GcSelection::Guarded));
    INFO(textOf(*further->function));
    CHECK(countOf(*further->function, "UbfmX") == 1);
    CHECK(countOf(*further->function, "SubW") == 1);
    CHECK(countOf(*further->function, "SubsX") == 2);
    CHECK(countOf(*further->function, "AddExtendedX") == 1);
}

namespace
{

/// Every instruction of @p function as textOf() prints it, a label by its block (L<n>) rather than by its
/// variant's index: what the stage 7 records (#541) print, whose rows name edges.
[[nodiscard]] std::string labelledTextOf(machine::MachineFunction const& function)
{
    auto text = std::string {};
    for (auto const& instruction: testing::instructionsOf(function))
    {
        text += instruction.name;
        for (auto const& operand: instruction.operands)
        {
            auto const* const label = std::get_if<machine::LabelOperand>(&operand);
            text += label != nullptr ? std::format(" L{}", std::to_underlying(label->block))
                                     : " " + operandText(operand);
        }
        text += '\n';
    }
    return text;
}

/// A case of a row stage 7's foundation converts (#541's F3): its module, the row it selects, and how.
struct StageSevenCase
{
    std::string_view name; ///< What it is, unique.
    SelectionRowId row;    ///< The row it selects.
    std::string_view wat;  ///< The module; its function 0 is selected.
    GcSelection selection; ///< The Spectre guard and the barrier.
};

/// The options of @p stageSeven: its function 0 with its frame, garbage collection lowered.
SelectionOptions optionsOf(StageSevenCase const& stageSeven)
{
    return gcOptionsOf(0, stageSeven.selection);
}

// clang-format off
constexpr auto IfElseWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2))))))" };
constexpr auto LoopWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (loop $l (br_if $l (i32.eqz (local.get 0)))) (local.get 0))))" };
constexpr auto SwitchWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (block $c (block $b (block $a (br_table $a $b $c (local.get 0))) (return (i32.const 1)))
            (return (i32.const 2)))
        (i32.const 3))))" };
constexpr auto SwitchSharedWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (block $b (block $a (br_table $a $a $b $a (local.get 0))) (return (i32.const 1)))
        (i32.const 3))))" };
constexpr auto EntryPollWat = std::string_view { R"((module
    (func (param i32) (result i32) (i32.add (local.get 0) (local.get 0)))))" };
constexpr auto CopyI8Wat = std::string_view { R"((module (type $a (array (mut i8)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopyI16Wat = std::string_view { R"((module (type $a (array (mut i16)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopyI32Wat = std::string_view { R"((module (type $a (array (mut i32)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopyF64Wat = std::string_view { R"((module (type $a (array (mut f64)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopyV128Wat = std::string_view { R"((module (type $a (array (mut v128)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopyCheckedWat = std::string_view { R"((module (type $a (array (mut i64)))
    (func (param (ref $a) (ref $a) i32 i32 i32) (result i32)
        (drop (array.len (local.get 0))) (drop (array.get $a (local.get 1) (local.get 2)))
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4))
        (array.len (local.get 1)))))" };
constexpr auto CopyOneCheckedWat = std::string_view { R"((module (type $a (array (mut i16)))
    (func (param (ref $a) (ref $a) i32 i32 i32)
        (drop (array.len (local.get 1)))
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
constexpr auto CopySameWat = std::string_view { R"((module (type $a (array (mut i32)))
    (func (param (ref $a) i32 i32 i32)
        (array.copy $a $a (local.get 0) (local.get 1) (local.get 0) (local.get 2) (local.get 3))
        (array.copy $a $a (local.get 0) (local.get 2) (local.get 0) (local.get 1) (local.get 3)))))" };
constexpr auto CopyConstantWat = std::string_view { R"((module (type $a (array (mut i8)))
    (func (param (ref $a) (ref $a) i32)
        (array.copy $a $a (local.get 0) (i32.const 0) (local.get 1) (i32.const 4) (local.get 2)))))" };
// clang-format on

/// A jump, a switch under the Spectre guard, without it and with the barrier, and the FunctionEntry poll.
constexpr auto ControlCases = std::to_array<StageSevenCase>({
    { "jump of an if", SelectionRowId::Jump, IfElseWat, GcSelection::Guarded },
    { "jump of a loop", SelectionRowId::Jump, LoopWat, GcSelection::Guarded },
    { "switch guarded", SelectionRowId::Switch, SwitchWat, GcSelection::Guarded },
    { "switch unguarded", SelectionRowId::Switch, SwitchWat, GcSelection::Unguarded },
    { "switch barrier", SelectionRowId::Switch, SwitchWat, GcSelection::Barrier },
    { "switch of shared edges", SelectionRowId::Switch, SwitchSharedWat, GcSelection::Guarded },
    { "entry poll", SelectionRowId::PollStoredAtEntry, EntryPollWat, GcSelection::Guarded },
});

/// array.copy's inline path: each element width, its arrays checked by the block before or not, the same
/// array twice, under the Spectre guard or not.
constexpr auto ArrayCopyCases = std::to_array<StageSevenCase>({
    { "copy i8", SelectionRowId::CopyArrayInline, CopyI8Wat, GcSelection::Guarded },
    { "copy i16", SelectionRowId::CopyArrayInline, CopyI16Wat, GcSelection::Guarded },
    { "copy i32", SelectionRowId::CopyArrayInline, CopyI32Wat, GcSelection::Guarded },
    { "copy i32 unguarded", SelectionRowId::CopyArrayInline, CopyI32Wat, GcSelection::Unguarded },
    { "copy i32 barrier", SelectionRowId::CopyArrayInline, CopyI32Wat, GcSelection::Barrier },
    { "copy f64", SelectionRowId::CopyArrayInline, CopyF64Wat, GcSelection::Guarded },
    { "copy v128", SelectionRowId::CopyArrayInline, CopyV128Wat, GcSelection::Guarded },
    { "copy both checked", SelectionRowId::CopyArrayInline, CopyCheckedWat, GcSelection::Guarded },
    { "copy source checked", SelectionRowId::CopyArrayInline, CopyOneCheckedWat, GcSelection::Guarded },
    { "copy within one array", SelectionRowId::CopyArrayInline, CopySameWat, GcSelection::Guarded },
    { "copy of constants", SelectionRowId::CopyArrayInline, CopyConstantWat, GcSelection::Guarded },
});

/// A case of a row that derives a code-emitting provider (#541's L9): its module, the row it selects, and
/// how.
struct ProviderCase
{
    std::string_view family; ///< The provider whose test checks it.
    std::string_view name;   ///< What it is, unique.
    SelectionRowId row;      ///< The row it selects.
    std::string_view wat;    ///< The module; its function 0 is selected.
    GcSelection selection;   ///< The Spectre guard and the barrier.
    /// Whether selection knows the memories' minimums: an index-clamped check needs them.
    testing::MemoryMinimums minimums = testing::MemoryMinimums::Unknown;
};

/// The options of @p provider: its function 0 with its frame, garbage collection lowered.
SelectionOptions optionsOf(ProviderCase const& provider)
{
    auto options = gcOptionsOf(0, provider.selection);
    options.minimums = provider.minimums;
    return options;
}

// clang-format off
constexpr auto LoadTwiceWat = std::string_view { R"((module (memory 1)
    (func (param i32) (result i32) (i32.add (i32.load (local.get 0)) (i32.load offset=4 (local.get 0))))))" };
constexpr auto LoadOfSumWat = std::string_view { R"((module (memory 1)
    (func (param i32 i32) (result i32)
        (i32.add (i32.load offset=4 (i32.add (local.get 0) (local.get 1))) (i32.load (i32.add (local.get 0) (local.get 1)))))))" };
constexpr auto LoadThriceWat = std::string_view { R"((module (memory 1)
    (func (param i32 i32) (result i32)
        (i32.add (i32.add (i32.load (local.get 0)) (i32.load (local.get 1))) (i32.load8_u (local.get 0))))))" };
constexpr auto LoadSizesWat = std::string_view { R"((module (memory 1)
    (func (param i32 i32) (result i64)
        (i64.add (i64.load (local.get 0))
            (i64.add (i64.extend_i32_u (i32.load (local.get 1))) (i64.load (local.get 1)))))))" };
constexpr auto LoadAcrossBlocksWat = std::string_view { R"((module (memory 1)
    (func (param i32) (result i32)
        (if (local.get 0) (then (return (i32.load (local.get 0)))))
        (i32.load offset=8 (local.get 0)))))" };
constexpr auto TableTwiceWat = std::string_view { R"((module (table 2 funcref)
    (func (param i32) (result i32)
        (i32.add (ref.is_null (table.get 0 (local.get 0))) (ref.is_null (table.get 0 (local.get 0)))))))" };
constexpr auto TableOneWat = std::string_view { R"((module (table 2 funcref) (table 3 funcref)
    (func (param i32) (result i32) (ref.is_null (table.get 1 (local.get 0))))))" };
constexpr auto TableSizesWat = std::string_view { R"((module (table 2 funcref) (table 3 funcref)
    (func (result i32) (i32.add (table.size 0) (table.size 1)))))" };
constexpr auto CallRefWat = std::string_view { R"((module (type $t (func (param i32) (result i32)))
    (elem declare func 0)
    (func (type $t) (call_ref $t (local.get 0) (ref.func 0)))))" };
constexpr auto TableSetWat = std::string_view { R"((module (table 2 funcref) (elem declare func 0)
    (func (param i32) (table.set 0 (local.get 0) (ref.func 0)))))" };
constexpr auto ArrayTwiceWat = std::string_view { R"((module (type $a (array (mut i32)))
    (func (param (ref $a) i32 i32) (result i32)
        (i32.add (array.get $a (local.get 0) (local.get 1)) (array.get $a (local.get 0) (local.get 2))))))" };
constexpr auto ArrayLengthAfterWat = std::string_view { R"((module (type $a (array (mut i32)))
    (func (param (ref $a) i32) (result i32)
        (i32.add (array.get $a (local.get 0) (local.get 1)) (array.len (local.get 0))))))" };
constexpr auto ArrayLengthWat = std::string_view { R"((module (type $a (array (mut i64)))
    (func (param (ref $a)) (result i32) (array.len (local.get 0)))))" };
constexpr auto ArraysWat = std::string_view { R"((module (type $a (array (mut i8)))
    (func (param (ref $a) (ref $a) i32) (result i32)
        (i32.add (array.get_u $a (local.get 0) (local.get 2)) (array.get_s $a (local.get 1) (local.get 2))))))" };
// clang-format on

/// The rows that derive a code-emitting provider, each family named after its provider: its block's memo
/// missed and hit, and each shape it emits.
constexpr auto ProviderCases = std::to_array<ProviderCase>({
    { "boundLess",
      "bound less thrice",
      SelectionRowId::CheckMemory,
      LoadThriceWat,
      GcSelection::Guarded,
      testing::MemoryMinimums::Declared },
    { "boundLess",
      "bound less thrice unguarded",
      SelectionRowId::CheckMemory,
      LoadThriceWat,
      GcSelection::Unguarded,
      testing::MemoryMinimums::Declared },
    { "boundLess",
      "bound less of sizes",
      SelectionRowId::CheckMemory,
      LoadSizesWat,
      GcSelection::Barrier,
      testing::MemoryMinimums::Declared },
    { "boundLess",
      "bound less across blocks",
      SelectionRowId::CheckMemory,
      LoadAcrossBlocksWat,
      GcSelection::Guarded,
      testing::MemoryMinimums::Declared },
    { "widenedIndex",
      "widened index twice",
      SelectionRowId::CheckMemory,
      LoadTwiceWat,
      GcSelection::Guarded },
    { "widenedIndex",
      "widened index twice clamped",
      SelectionRowId::CheckMemory,
      LoadTwiceWat,
      GcSelection::Guarded,
      testing::MemoryMinimums::Declared },
    { "widenedIndex",
      "widened index written",
      SelectionRowId::CheckMemory,
      LoadOfSumWat,
      GcSelection::Guarded },
    { "widenedIndex",
      "widened index thrice",
      SelectionRowId::CheckMemory,
      LoadThriceWat,
      GcSelection::Unguarded },
    { "widenedIndex",
      "widened index across blocks",
      SelectionRowId::CheckMemory,
      LoadAcrossBlocksWat,
      GcSelection::Guarded },
    { "tableView", "table view of table 0", SelectionRowId::CheckTable, TableTwiceWat, GcSelection::Guarded },
    { "tableView", "table view of table 1", SelectionRowId::CheckTable, TableOneWat, GcSelection::Barrier },
    { "tableView", "table sizes", SelectionRowId::TableSize, TableSizesWat, GcSelection::Guarded },
    { "dispatchRows",
      "dispatch rows of a call_ref",
      SelectionRowId::CheckFunctionReference,
      CallRefWat,
      GcSelection::Guarded },
    { "dispatchRows",
      "dispatch rows of a call_ref unguarded",
      SelectionRowId::CheckFunctionReference,
      CallRefWat,
      GcSelection::Unguarded },
    { "dispatchRows",
      "dispatch rows of a call_ref barrier",
      SelectionRowId::CheckFunctionReference,
      CallRefWat,
      GcSelection::Barrier },
    { "dispatchRows",
      "dispatch rows of table.set",
      SelectionRowId::StoreTableElement,
      TableSetWat,
      GcSelection::Guarded },
    { "dispatchRows",
      "dispatch rows of table.set unguarded",
      SelectionRowId::StoreTableElement,
      TableSetWat,
      GcSelection::Unguarded },
    { "checkedArray",
      "checked array twice",
      SelectionRowId::CheckArrayIndex,
      ArrayTwiceWat,
      GcSelection::Guarded },
    { "checkedArray",
      "checked array length after",
      SelectionRowId::ArrayLength,
      ArrayLengthAfterWat,
      GcSelection::Guarded },
    { "checkedArray",
      "checked array length",
      SelectionRowId::ArrayLength,
      ArrayLengthWat,
      GcSelection::Guarded },
    { "checkedArray", "checked arrays", SelectionRowId::CheckArrayIndex, ArraysWat, GcSelection::Unguarded },
});

/// One case's function as the old emitters selected it: its name and labelledTextOf() of it.
using StageSevenRecord = std::pair<std::string_view, std::string_view>;

/// What the old emitters of a jump, a switch and the FunctionEntry poll selected for ControlCases, captured
/// from the tree before their rows were converted (Arm64Steps.captureOldStageSevenEmissions at f35f397e6,
/// since removed).
constexpr auto OldControlEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldControlEmissions.inc>
});

/// What the old emitter of array.copy's inline path selected for ArrayCopyCases, captured from the tree
/// before its row was converted (Arm64Steps.captureOldStageSevenEmissions at f35f397e6, since removed).
constexpr auto OldArrayCopyEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldArrayCopyEmissions.inc>
});

/// What the rows that derive a code-emitting provider selected for ProviderCases, captured from the tree
/// before the providers were made steps (Arm64Steps.captureOldProviderEmissions at 774eeed6e, since removed).
constexpr auto OldProviderEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldProviderEmissions.inc>
});

/// Whether StepProviders.def's providers named @p names emit code: none of them does once it is steps.
bool providersEmitCode(std::initializer_list<std::string_view> names)
{
    return std::ranges::any_of(isoline::compiler::arm64::DerivationTable, [&](auto const& row) {
        return std::ranges::contains(names, row.name)
               && row.effect == isoline::compiler::machine::ProviderEffect::EmitsCode;
    });
}

/// Checks every case of ProviderCases of @p family against its record in OldProviderEmissions, and that the
/// providers @p providers emit no code: their emission is the rows' steps (#541's L9).
void checkProviderFamily(std::string_view family, std::initializer_list<std::string_view> providers)
{
    auto checked = 0;
    for (auto const& provider: ProviderCases)
    {
        if (provider.family != family)
            continue;
        INFO(provider.name);
        auto const record = std::ranges::find(OldProviderEmissions, provider.name, &StageSevenRecord::first);
        REQUIRE(record != OldProviderEmissions.end());
        auto const selected = testing::selectOf(testing::bytesOf(provider.wat), optionsOf(provider));
        CHECK(selected->statistics.hitsOf(provider.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record->second);
        ++checked;
    }
    CHECK(checked > 0);
    CHECK_FALSE(providersEmitCode(providers));
}

/// Whether a stage 7 case's row is steps yet.
enum class RowConversion : uint8_t
{
    Pending, ///< Still its C++ emitter: the record pins it until its lane converts it.
    Steps,   ///< Steps.
};

/// Checks each of @p cases whose row is @p row (or every one, for none) against its record in @p old, and
/// that the row is steps now where @p conversion says so.
void checkStageSevenCases(std::span<StageSevenCase const> cases,
                          std::span<StageSevenRecord const> old,
                          std::optional<SelectionRowId> row = std::nullopt,
                          RowConversion conversion = RowConversion::Steps)
{
    auto checked = 0;
    for (auto const& stageSeven: cases)
    {
        if (row && stageSeven.row != *row)
            continue;
        INFO(stageSeven.name);
        auto const record = std::ranges::find(old, stageSeven.name, &StageSevenRecord::first);
        REQUIRE(record != old.end());
        auto const selected = testing::selectOf(testing::bytesOf(stageSeven.wat), optionsOf(stageSeven));
        CHECK(selected->statistics.hitsOf(stageSeven.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record->second);
        if (conversion == RowConversion::Steps)
            CHECK(isoline::compiler::arm64::SelectionTable[std::to_underlying(stageSeven.row)].emitter.kind
                  == isoline::compiler::arm64::EmitterKind::Steps);
        ++checked;
    }
    CHECK(checked > 0);
}

} // namespace

TEST_CASE("Arm64Steps.boundLessEmitsTheOldCode")
{
    // An index-clamped check's limit, bound - size (BoundLess): its bound's definition's, the block's, or a
    // sub of its own.
    checkProviderFamily("boundLess", { "BoundLess" });
}

TEST_CASE("Arm64Steps.widenedIndexEmitsTheOldCode")
{
    // A 32-bit check's index zero-extended (WidenedIndex): a W write's register, or the W move its block's
    // checks of it share, made by the first.
    checkProviderFamily("widenedIndex", { "WidenedIndex" });
}

TEST_CASE("Arm64Steps.tableViewEmitsTheOldCode")
{
    // A table's view (TableView): table 0's from the instance context, any other's through its tables.
    checkProviderFamily("tableView", { "TableView" });
}

TEST_CASE("Arm64Steps.dispatchRowsEmitsTheOldCode")
{
    // The store's dispatch rows and, under the Spectre guard, their capacity (DispatchRows,
    // DispatchCapacity), through the execution state.
    checkProviderFamily("dispatchRows", { "DispatchRows", "DispatchCapacity" });
}

TEST_CASE("Arm64Steps.checkedArrayEmitsTheOldCode")
{
    // An array checked against its heap once per block, its length read (ArrayLength, ArrayRelative), and its
    // heap's base and bound (HeapBase, HeapBound).
    checkProviderFamily("checkedArray", { "ArrayLength", "ArrayRelative", "HeapBase", "HeapBound" });
}

TEST_CASE("Arm64Steps.jumpEmitsTheOldCode")
{
    // A jump (#541's E14): b to its edge's label, steps(Jump).
    checkStageSevenCases(ControlCases, OldControlEmissions, SelectionRowId::Jump);
}

TEST_CASE("Arm64Steps.switchEmitsTheOldCode")
{
    // A switch (#541's E14, E15): Pseudo::Switch of its index, its count of targets (a spread's count), the
    // barrier after its clamp (none without the Spectre guard), and every edge's label spread.
    checkStageSevenCases(ControlCases, OldControlEmissions, SelectionRowId::Switch);
}

TEST_CASE("Arm64Steps.entryPollEmitsTheOldCode")
{
    // The FunctionEntry poll (#541's E17): its Entry pseudo-instruction's operand 0 set to 1, emitting
    // nothing.
    checkStageSevenCases(ControlCases, OldControlEmissions, SelectionRowId::PollStoredAtEntry);
}

TEST_CASE("Arm64Steps.copyArrayInlineEmitsTheOldCode")
{
    // array.copy's inline path: both arrays checked (once per block), their extents, the ranges, the granule
    // and the poll's flags without a branch, the step charged, then the CopyElements stub call of the element
    // offsets and the byte count, its result the flag: steps(CopyArrayInline), the stub a StubCall step
    // (#541's E16 on arm64, L0).
    checkStageSevenCases(ArrayCopyCases, OldArrayCopyEmissions);
}

namespace
{

// clang-format off
constexpr auto CastAbstractWat = std::string_view { R"((module
    (func (param anyref funcref externref) (result i32)
        (i32.add (i32.add (i32.add (ref.test (ref null struct) (local.get 0)) (ref.test (ref array) (local.get 0)))
                          (i32.add (ref.test (ref i31) (local.get 0)) (ref.test (ref null eq) (local.get 0))))
                 (i32.add (i32.add (ref.test (ref none) (local.get 0)) (ref.test (ref null func) (local.get 1)))
                          (i32.add (ref.test (ref nofunc) (local.get 1)) (ref.test (ref null noextern) (local.get 2))))))))" };
constexpr auto CastStructWat = std::string_view { R"((module (type $s (sub (struct (field i32))))
    (func (param anyref) (result i32)
        (i32.add (ref.test (ref null $s) (local.get 0)) (ref.test (ref $s) (local.get 0))))))" };
constexpr auto CastDeepWat = std::string_view { R"((module (type $a (sub (struct))) (type $b (sub $a (struct)))
    (type $c (sub $b (struct (field i64))))
    (func (param anyref) (result i32) (ref.test (ref $c) (local.get 0)))))" };
constexpr auto CastArrayWat = std::string_view { R"((module (type $a (array (mut i8)))
    (func (param eqref) (result i32) (ref.test (ref null $a) (local.get 0)))))" };
constexpr auto CastFunctionWat = std::string_view { R"((module (type $f (func (result i32)))
    (func (param funcref) (result i32)
        (i32.add (ref.test (ref null $f) (local.get 0)) (ref.test (ref $f) (local.get 0))))))" };
constexpr auto CastTrapWat = std::string_view { R"((module (type $s (sub (struct (field i32))))
    (func (param anyref) (result anyref) (ref.cast (ref null $s) (local.get 0)))))" };
constexpr auto CastBranchWat = std::string_view { R"((module (type $s (sub (struct (field i32))))
    (func (param anyref) (result i32)
        (drop (block $l (result anyref) (return (struct.get $s 0 (br_on_cast_fail $l anyref (ref $s) (local.get 0))))))
        (i32.const 0))))" };
// clang-format on

/// A module of 4100 struct types and a test of a reference against the last, whose TypeId lies past ldr's
/// scaled reach of the instance context's TypeIds (its entry's offset made in a register).
[[nodiscard]] std::string_view castFarTypeWat()
{
    static auto const wat = [] {
        auto text = std::string { "(module" };
        for ([[maybe_unused]] auto const type: std::views::iota(0, 4100))
            text += " (type (sub (struct)))";
        text += " (func (param anyref) (result i32) (ref.test (ref null 4099) (local.get 0))))";
        return text;
    }();
    return wat;
}

/// ref.test and ref.cast's test (TestCast): to abstract heaps, to a defined struct, a deeper one, an array
/// and a function type, nullable or not, under the Spectre guard, without it and with the barrier; a
/// ref.cast's and a br_on_cast_fail's; and a type past the scaled reach of the TypeIds.
std::vector<StageSevenCase> const& castCases()
{
    static auto const cases = std::vector<StageSevenCase> {
        { "cast abstract", SelectionRowId::TestCast, CastAbstractWat, GcSelection::Guarded },
        { "cast struct guarded", SelectionRowId::TestCast, CastStructWat, GcSelection::Guarded },
        { "cast struct unguarded", SelectionRowId::TestCast, CastStructWat, GcSelection::Unguarded },
        { "cast struct barrier", SelectionRowId::TestCast, CastStructWat, GcSelection::Barrier },
        { "cast deep", SelectionRowId::TestCast, CastDeepWat, GcSelection::Guarded },
        { "cast array", SelectionRowId::TestCast, CastArrayWat, GcSelection::Guarded },
        { "cast function guarded", SelectionRowId::TestCast, CastFunctionWat, GcSelection::Guarded },
        { "cast function unguarded", SelectionRowId::TestCast, CastFunctionWat, GcSelection::Unguarded },
        { "cast function barrier", SelectionRowId::TestCast, CastFunctionWat, GcSelection::Barrier },
        { "cast of ref.cast", SelectionRowId::TestCast, CastTrapWat, GcSelection::Guarded },
        { "cast of br_on_cast_fail", SelectionRowId::TestCast, CastBranchWat, GcSelection::Guarded },
        { "cast past the scaled reach", SelectionRowId::TestCast, castFarTypeWat(), GcSelection::Guarded },
    };
    return cases;
}

} // namespace

namespace
{

/// What the old emitter of ref.test and ref.cast's test selected for castCases(), captured from the tree
/// before TestCast's row was converted (Arm64Steps.captureOldCastEmissions at 1448f9ae8, since removed).
constexpr auto OldCastEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldCastEmissions.inc>
});

} // namespace

TEST_CASE("Arm64Steps.testCastEmitsTheOldCode")
{
    // ref.test and ref.cast's test (#541's L0): a kind mask for an abstract heap, else the target's TypeId,
    // the referent's header (checked against the heap's bound) or dispatch row, and its supertype display,
    // without a branch: steps(TestCast), past MaxRowSteps' old 32 steps.
    checkStageSevenCases(castCases(), OldCastEmissions);
}

namespace
{

// clang-format off
constexpr auto BranchOnRegisterWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (if (result i32) (local.get 0) (then (i32.const 5)) (else (i32.const 6))))))" };
constexpr auto BranchOnBitWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (if (i32.and (local.get 0) (i32.const 8)) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnWrappedBitWat = std::string_view { R"((module
    (func (param i64) (result i32)
        (if (i32.wrap_i64 (i64.and (local.get 0) (i64.const 16))) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnClearBitWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (if (i32.eqz (i32.and (local.get 0) (i32.const 4))) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnHighBitWat = std::string_view { R"((module
    (func (param i64) (result i32)
        (if (i64.ne (i64.and (local.get 0) (i64.const 0x100000000)) (i64.const 0)) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnZeroWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (if (i32.eqz (local.get 0)) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnWideZeroWat = std::string_view { R"((module
    (func (param i64) (result i32)
        (if (i64.eqz (local.get 0)) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnNonZeroWat = std::string_view { R"((module
    (func (param i64) (result i32)
        (if (i64.ne (local.get 0) (i64.const 0)) (then (return (i32.const 1))))
        (i32.const 0))))" };
constexpr auto BranchOnComparisonWat = std::string_view { R"((module
    (func (param i32 i32) (result i32)
        (if (i32.lt_s (local.get 0) (local.get 1)) (then (return (i32.const 1))))
        (if (i32.gt_u (local.get 0) (i32.const 10)) (then (return (i32.const 2))))
        (i32.const 0))))" };
constexpr auto BranchOnOrderingWat = std::string_view { R"((module
    (func (param f64 f64 f32) (result i32)
        (if (f64.lt (local.get 0) (local.get 1)) (then (return (i32.const 1))))
        (if (f32.eq (local.get 2) (f32.const 1)) (then (return (i32.const 2))))
        (i32.const 0))))" };
constexpr auto TrapWat = std::string_view { R"((module
    (func (param i32) (result i32) (if (local.get 0) (then unreachable)) (i32.const 1))))" };
constexpr auto TrapInLoopWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (loop $l (if (i32.eq (local.get 0) (i32.const 7)) (then unreachable))
            (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (local.get 0))))" };
constexpr auto TrapIfTruncationWat = std::string_view { R"((module
    (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))" };
constexpr auto TrapIfSignatureWat = std::string_view { R"((module
    (type $f (func (param i32) (result i32)))
    (table $t 2 funcref)
    (func (param i32) (result i32) (call_indirect $t (type $f) (local.get 0) (local.get 0)))))" };
constexpr auto TrapIfDivisionWat = std::string_view { R"((module
    (func (param i32 i32) (result i32) (i32.div_s (local.get 0) (local.get 1)))))" };
// clang-format on

/// Branches on a register, a bit, a zero test, a comparison and a float ordering, traps and trap_ifs, each
/// under the Spectre guard (#541's L1).
constexpr auto BranchTrapCases = std::to_array<StageSevenCase>({
    { "branch on a register", SelectionRowId::Branch, BranchOnRegisterWat, GcSelection::Guarded },
    { "branch on a bit", SelectionRowId::BranchBitTest, BranchOnBitWat, GcSelection::Guarded },
    { "branch on a wrapped bit", SelectionRowId::BranchBitTest, BranchOnWrappedBitWat, GcSelection::Guarded },
    { "branch on a clear bit", SelectionRowId::BranchBitTest, BranchOnClearBitWat, GcSelection::Guarded },
    { "branch on a high bit", SelectionRowId::BranchBitTest, BranchOnHighBitWat, GcSelection::Guarded },
    { "branch on zero", SelectionRowId::BranchZeroTest, BranchOnZeroWat, GcSelection::Guarded },
    { "branch on a wide zero", SelectionRowId::BranchZeroTest, BranchOnWideZeroWat, GcSelection::Guarded },
    { "branch on non-zero", SelectionRowId::BranchZeroTest, BranchOnNonZeroWat, GcSelection::Guarded },
    { "branch on a comparison", SelectionRowId::BranchCompare, BranchOnComparisonWat, GcSelection::Guarded },
    { "branch on an ordering",
      SelectionRowId::BranchFloatCompare,
      BranchOnOrderingWat,
      GcSelection::Guarded },
    { "trap", SelectionRowId::Trap, TrapWat, GcSelection::Guarded },
    { "trap in a loop", SelectionRowId::Trap, TrapInLoopWat, GcSelection::Guarded },
    { "trap_if of a truncation", SelectionRowId::TrapIf, TrapIfTruncationWat, GcSelection::Guarded },
    { "trap_if of a signature", SelectionRowId::TrapIfCompare, TrapIfSignatureWat, GcSelection::Guarded },
    { "trap_if of a division", SelectionRowId::TrapIf, TrapIfDivisionWat, GcSelection::Guarded },
    { "trap_if compare of a truncation",
      SelectionRowId::TrapIfCompare,
      TrapIfTruncationWat,
      GcSelection::Guarded },
});

} // namespace

namespace
{

/// What the old emitters of the branches and traps selected for BranchTrapCases, captured from the tree
/// before their rows were converted (Arm64Steps.captureOldControlFamilyEmissions at 5e00982f3, since
/// removed).
constexpr auto OldBranchTrapEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldBranchTrapEmissions.inc>
});

} // namespace

TEST_CASE("Arm64Steps.controlFamiliesEmitTheOldCode")
{
    // A branch on a register (cbnz and b to its edges), on a bit (tbz or tbnz of the bit the selector folds,
    // and b), on a zero test (cbz or cbnz at the tested register's width, and b), on a comparison or a float
    // ordering (its flags, b.cond and b); a trap (no successors, Pseudo::Trap of its code) and a trap_if (its
    // condition compared with #0, or a folded comparison's flags, then Pseudo::TrapIf), each steps (#541's
    // L1).
    checkStageSevenCases(BranchTrapCases, OldBranchTrapEmissions);
}

namespace
{

// clang-format off
constexpr auto PollLoopWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
constexpr auto PollMemoryWat = std::string_view { R"((module (memory 1)
    (func (param i32) (result i32) (i32.load (local.get 0)))))" };
constexpr auto PollMemory64Wat = std::string_view { R"((module (memory i64 1)
    (func (param i64) (result i32) (i32.load (local.get 0)))))" };
constexpr auto PollMemorySizeWat = std::string_view { R"((module (memory 1)
    (func (result i32) (memory.size))))" };
constexpr auto PollCallWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (call $g (local.get 0)))
    (func $g (param i32) (result i32)
        (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
constexpr auto PollLeafCallWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (i32.add (call $leaf (local.get 0)) (call $leaf (local.get 0))))
    (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))))" };
constexpr auto PollLoopCallWat = std::string_view { R"((module
    (func (param i32) (result i32)
        (loop $l (br_if $l (call $g (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))) (local.get 0))
    (func $g (param i32) (result i32)
        (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
constexpr auto PollTrapCountdownWat = std::string_view { R"((module
    (func (param i32 i32) (result i32)
        (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
        (local.get 0))))" };
// clang-format on

/// The context values and polls (#541's L2): the step countdown loaded (in a loop, and bound to the entry
/// poll's register), memory 0's base and bound (one ldp of both), the countdown stored before a call, named
/// to a trap site and taken past a leaf callee's entry, the interrupt flag's address, a loop's poll and a
/// poll of the countdown alone, each under the Spectre guard. (A stored poll past the function's entry,
/// PollStored's own row, comes of no module: translation emits only the entry's.)
constexpr auto PollCases = std::to_array<StageSevenCase>({
    { "load countdown", SelectionRowId::LoadContext, PollLoopWat, GcSelection::Guarded },
    { "load memory", SelectionRowId::LoadContext, PollMemoryWat, GcSelection::Guarded },
    { "load memory64", SelectionRowId::LoadContext, PollMemory64Wat, GcSelection::Guarded },
    { "load memory bound", SelectionRowId::LoadContext, PollMemorySizeWat, GcSelection::Guarded },
    { "store countdown", SelectionRowId::StoreContext, PollCallWat, GcSelection::Guarded },
    { "trap countdown", SelectionRowId::TrapCountdown, PollTrapCountdownWat, GcSelection::Guarded },
    { "countdown past entry", SelectionRowId::CountdownPastEntry, PollLeafCallWat, GcSelection::Guarded },
    { "interrupt flag address", SelectionRowId::InterruptFlagAddress, PollLoopWat, GcSelection::Guarded },
    { "poll", SelectionRowId::Poll, PollLoopWat, GcSelection::Guarded },
    { "poll countdown", SelectionRowId::PollCountdown, PollLoopCallWat, GcSelection::Guarded },
});

} // namespace

namespace
{

/// What the old emitters of the context values and polls selected for PollCases, captured from the tree
/// before their rows were converted (Arm64Steps.captureOldPollFamilyEmissions at 977d365fc, since removed).
constexpr auto OldPollEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldPollEmissions.inc>
});

} // namespace

TEST_CASE("Arm64Steps.pollFamiliesEmitTheOldCode")
{
    // The context values and polls are steps (#541's L2): the step countdown loaded from the execution state,
    // or the entry poll's register bound; memory 0's base and bound through its view, two adjacent words by
    // one ldp; the countdown stored, named to the trap sites after it and taken past a leaf callee's entry
    // (subs #1, csel hs back); the interrupt flag's address loaded; and a poll's pseudo-instruction on the
    // countdown's own copy (and the flag's address), its site and the registers its slow path keeps, a call
    // site of one stub word.
    checkStageSevenCases(PollCases, OldPollEmissions);
}

namespace
{
/// Whether a frame case's function calls, and so charges its frame rather than only checks it.
enum class CallsAnother : uint8_t
{
    No,  ///< A leaf: its frame only checked (FrameAccounting::CheckedOnly).
    Yes, ///< It calls a leaf: its frame charged, and given back.
};

/// Whether a frame case keeps its FunctionEntry poll, with which its charge is the prologue's.
enum class EntryPollKept : uint8_t
{
    No,  ///< Taken out, its operation left before the charge: the charge is the function's own (EnterFrame).
    Yes, ///< The charge is the prologue's (EnterFrameAtEntry).
};

/// One frame case (#541's L3): its name, the row it selects, its locals, which its frame's cost counts,
/// whether it calls and whether it keeps its entry poll.
struct FrameCase
{
    std::string_view name; ///< What it is, unique.
    SelectionRowId row;    ///< The row it selects.
    uint32_t locals;       ///< Its i32 locals.
    CallsAnother calls;    ///< Whether it calls.
    EntryPollKept poll;    ///< Whether it keeps its entry poll.
};

/// The frames charged, checked and given back, at the entry and away from it, at a cost an arithmetic
/// immediate holds as it is, one it holds shifted by 12, and one that takes a constant.
constexpr auto FrameCases = std::to_array<FrameCase>({
    { "charge at entry", SelectionRowId::EnterFrameAtEntry, 3, CallsAnother::Yes, EntryPollKept::Yes },
    { "check at entry", SelectionRowId::EnterFrameAtEntry, 3, CallsAnother::No, EntryPollKept::Yes },
    { "charge at entry of a constant",
      SelectionRowId::EnterFrameAtEntry,
      5000,
      CallsAnother::Yes,
      EntryPollKept::Yes },
    { "charge", SelectionRowId::EnterFrame, 3, CallsAnother::Yes, EntryPollKept::No },
    { "check", SelectionRowId::EnterFrame, 3, CallsAnother::No, EntryPollKept::No },
    { "charge shifted", SelectionRowId::EnterFrame, 8189, CallsAnother::Yes, EntryPollKept::No },
    { "check shifted", SelectionRowId::EnterFrame, 8189, CallsAnother::No, EntryPollKept::No },
    { "charge constant", SelectionRowId::EnterFrame, 5000, CallsAnother::Yes, EntryPollKept::No },
    { "check constant", SelectionRowId::EnterFrame, 5000, CallsAnother::No, EntryPollKept::No },
    { "release", SelectionRowId::LeaveFrame, 3, CallsAnother::Yes, EntryPollKept::Yes },
    { "release shifted", SelectionRowId::LeaveFrame, 8189, CallsAnother::Yes, EntryPollKept::Yes },
    { "release constant", SelectionRowId::LeaveFrame, 5000, CallsAnother::Yes, EntryPollKept::Yes },
});

/// The function of @p frame selected, its frame's operations kept.
[[nodiscard]] std::unique_ptr<testing::Selected> selectedOf(FrameCase const& frame)
{
    auto wat = std::string { "(module (func (param i32) (result i32) (local" };
    for ([[maybe_unused]] auto const local: std::views::iota(uint32_t { 0 }, frame.locals))
        wat += " i32";
    wat += frame.calls == CallsAnother::Yes ? ") (call 1 (local.get 0)))" : ") (local.get 0))";
    wat += " (func (param i32) (result i32) (local.get 0)))";
    auto options = testing::SelectionOptions { .frame = testing::FrameRewrite::None };
    if (frame.poll == EntryPollKept::No)
        options.rewrite = [](isoline::compiler::intermediate::Function& function) {
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (function.instruction(index).operation
                    == isoline::compiler::intermediate::Operation::PollStored)
                    function.remove(index);
        };
    return testing::selectOf(testing::bytesOf(wat), options);
}
} // namespace

namespace
{
/// What the old emitters of the frame's rows selected for FrameCases, captured from the tree before their
/// rows were converted (Arm64Steps.captureOldFrameFamilyEmissions at 716eb284b, since removed).
constexpr auto OldFrameEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldFrameEmissions.inc>
});
} // namespace

TEST_CASE("Arm64Steps.frameFamiliesEmitTheOldCode")
{
    // A frame's charge is steps (#541's L3): the entry's, written into the Entry pseudo-instruction's
    // operands for the prologue; the function's own, the counts loaded as a pair, the call depth charged by
    // one and the stack values by the frame's cost, an immediate where it encodes, else a constant, each
    // trapping on a borrow, and stored where the frame is charged; and its release, both given back and
    // stored.
    REQUIRE(FrameCases.size() == OldFrameEmissions.size());
    for (auto const& [frame, record]: std::views::zip(FrameCases, OldFrameEmissions))
    {
        INFO(frame.name);
        CHECK(record.first == frame.name);
        auto const selected = selectedOf(frame);
        CHECK(selected->statistics.hitsOf(frame.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record.second);
        CHECK(isoline::compiler::arm64::SelectionTable[std::to_underlying(frame.row)].emitter.kind
              == isoline::compiler::arm64::EmitterKind::Steps);
    }
}

namespace
{
/// How a call case reaches its callee.
enum class CallKind : uint8_t
{
    Direct,    ///< call of a function of the module.
    Import,    ///< call of an import.
    Indirect,  ///< call_indirect.
    Reference, ///< call_ref.
};

/// Each kind: its name, and the row that selects it.
struct CallKindRow
{
    CallKind kind;         ///< The kind; equal to the row's index.
    std::string_view name; ///< How the record names it.
    SelectionRowId row;    ///< Its selection row.
};

constexpr auto CallKindTable = std::to_array<CallKindRow>({
    { .kind = CallKind::Direct, .name = "direct", .row = SelectionRowId::Call },
    { .kind = CallKind::Import, .name = "import", .row = SelectionRowId::CallImport },
    { .kind = CallKind::Indirect, .name = "indirect", .row = SelectionRowId::CallIndirect },
    { .kind = CallKind::Reference, .name = "reference", .row = SelectionRowId::CallReference },
});

/// One case of the calls and returns (#541's L4): its name, the row it selects and its module.
struct CallCase
{
    std::string name;   ///< What it is, unique.
    SelectionRowId row; ///< The row it selects.
    std::string wat;    ///< Its module; its first function of a body is selected.
};

/// @p count times @p text.
[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto whole = std::string {};
    for ([[maybe_unused]] auto const time: std::views::iota(std::size_t { 0 }, count))
        whole += text;
    return whole;
}

/// The module of a caller that passes @p count arguments of @p type, its own parameter each, to a callee of
/// @p results, which it returns, reached by @p kind.
[[nodiscard]] std::string callModuleOf(CallKind kind,
                                       std::string_view type,
                                       std::size_t count,
                                       std::string_view results)
{
    auto const passed = repeated(" (local.get 0)", count);
    auto const isImport = kind == CallKind::Import;
    auto const call = [&] {
        switch (kind)
        {
            case CallKind::Direct:
            case CallKind::Import: return std::string { " (call $callee)" };
            case CallKind::Indirect: return std::string { " (i32.const 0) (call_indirect $t (type $f))" };
            case CallKind::Reference: return std::string { " (ref.func $callee) (call_ref $f)" };
        }
        return std::string {};
    }();
    return std::format(
        "(module (type $f (func (param{}) (result {}))){} (table $t 1 funcref) (elem (table $t) "
        "(i32.const 0) func $callee) (func (param {}) (result {}){}{}){})",
        repeated(std::format(" {}", type), count),
        results,
        isImport ? R"( (import "h" "f" (func $callee (type $f))))" : "",
        type,
        results,
        passed,
        call,
        isImport ? "" : " (func $callee (type $f) unreachable)");
}

/// Every call and return the record covers: 0, 1, 7, 9 and 20 arguments of each class, by each kind of call;
/// results in registers, split over them and memory, and in memory alone; the stubs' calls with and without a
/// result; and returns of the same results.
[[nodiscard]] std::vector<CallCase> callCases()
{
    auto cases = std::vector<CallCase> {};
    auto const add = [&](CallKindRow const& kind,
                         std::string_view type,
                         std::size_t count,
                         std::string_view results) {
        cases.push_back(CallCase { .name = std::format("{} {} x{} -> {}", kind.name, type, count, results),
                                   .row = kind.row,
                                   .wat = callModuleOf(kind.kind, type, count, results) });
    };
    constexpr auto Results = std::to_array<std::string_view>({ "",
                                                               "i32",
                                                               "f64",
                                                               "v128",
                                                               "funcref",
                                                               "i32 i64 f32 f64",
                                                               "i32 i32 i32",
                                                               "f32 v128 f64 v128 i64 funcref i32 i64" });
    for (auto const& kind: CallKindTable)
    {
        for (auto const type: { "i32", "i64", "f32", "f64", "v128", "funcref" })
            for (auto const count: { std::size_t { 0 },
                                     std::size_t { 1 },
                                     std::size_t { 7 },
                                     std::size_t { 9 },
                                     std::size_t { 20 } })
                add(kind, type, count, "i64");
        for (auto const results: Results)
            add(kind, "i32", 10, results);
    }
    for (auto const& [name, wat]:
         { std::pair { "stub with a result",
                       "(module (memory 1) (func (param i32) (result i32) "
                       "(memory.grow (local.get 0))))" },
           std::pair { "stub without a result",
                       "(module (table $t 1 funcref) (func (param i32) "
                       "(table.fill $t (local.get 0) (ref.null func) (local.get 0))))" } })
        cases.push_back(CallCase { .name = name, .row = SelectionRowId::CallStub, .wat = wat });
    for (auto const results: Results)
    {
        auto wat = std::format("(module (func (param {}) (result {})", results, results);
        auto const count = results.empty() ? 0 : std::ranges::count(results, ' ') + 1;
        for (auto const position: std::views::iota(std::ptrdiff_t { 0 }, std::ptrdiff_t { count }))
            wat += std::format(" (local.get {})", position);
        cases.push_back(CallCase {
            .name = std::format("return {}", results), .row = SelectionRowId::Return, .wat = wat + "))" });
    }
    return cases;
}

/// The function of @p call selected, its frame and returns kept.
[[nodiscard]] std::unique_ptr<testing::Selected> selectedOf(CallCase const& call)
{
    return testing::selectOf(testing::bytesOf(call.wat), { .frame = testing::FrameRewrite::None });
}
} // namespace

namespace
{
/// What the old emitters of the calls and returns selected for callCases(), captured from the tree before
/// their rows were converted (Arm64Steps.captureOldCallFamilyEmissions at 3b5b03e7c, since removed).
constexpr auto OldCallEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldCallEmissions.inc>
});
} // namespace

TEST_CASE("Arm64Steps.callFamiliesEmitTheOldCode")
{
    // A call is a sequence of step rows over its arguments and results (#541's L4): its stack arguments
    // stored, its result area's address, its pseudo-instruction with a register argument or result at each
    // register's position, its results in memory loaded; a dispatched one's dispatch row and the caller's
    // context kept and restored around it; a stub's words and status; and a return's results to their
    // registers or the caller's area.
    auto const cases = callCases();
    REQUIRE(cases.size() == OldCallEmissions.size());
    for (auto const& [call, record]: std::views::zip(cases, OldCallEmissions))
    {
        INFO(call.name);
        CHECK(record.first == call.name);
        auto const selected = selectedOf(call);
        CHECK(selected->statistics.hitsOf(call.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record.second);
        CHECK(isoline::compiler::arm64::SelectionTable[std::to_underlying(call.row)].emitter.kind
              == isoline::compiler::arm64::EmitterKind::Steps);
    }
}

namespace
{
/// Where a tail call case stands: what the live step countdown is there, which it hands its callee's tail
/// entry.
enum class TailPlace : uint8_t
{
    Entry,     ///< First in its function: the countdown the entry poll left.
    AfterCall, ///< After a call: the countdown the state holds, or the value the call left.
    InLoop,    ///< In a loop after its poll: the loop's countdown.
};

/// The module of a function that tail-calls a callee of @p count arguments of @p type and @p results by @p
/// kind, at
/// @p place.
[[nodiscard]] std::string tailModuleOf(
    CallKind kind, std::string_view type, std::size_t count, std::string_view results, TailPlace place)
{
    auto const isImport = kind == CallKind::Import;
    auto const call = [&] {
        switch (kind)
        {
            case CallKind::Direct:
            case CallKind::Import: return std::string { " (return_call $callee)" };
            case CallKind::Indirect:
                return std::string { " (i32.const 0) (return_call_indirect $t (type $f))" };
            case CallKind::Reference: return std::string { " (ref.func $callee) (return_call_ref $f)" };
        }
        return std::string {};
    }();
    auto tail = repeated(" (local.get 0)", count) + call;
    auto const body = [&] {
        switch (place)
        {
            case TailPlace::Entry: return tail;
            case TailPlace::AfterCall: return " (call $leaf)" + tail;
            case TailPlace::InLoop:
                return " (loop $again (br_if $again (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))"
                       + tail;
        }
        return std::string {};
    }();
    return std::format(
        "(module (type $f (func (param{}) (result {}))){} (table $t 1 funcref) (elem (table $t) "
        "(i32.const 0) func $callee) (func (param {} i32) (result {}){}){} (func $leaf))",
        repeated(std::format(" {}", type), count),
        results,
        isImport ? R"( (import "h" "f" (func $callee (type $f))))" : "",
        type,
        results,
        body,
        isImport ? "" : " (func $callee (type $f) unreachable)");
}

/// Every tail call the record covers (#541's L5): 0, 1, 9 and 20 arguments of each class by each kind of
/// call, results in registers and in the caller's area, and each source of the countdown it hands on.
[[nodiscard]] std::vector<CallCase> tailCallCases()
{
    constexpr auto Rows = std::to_array<SelectionRowId>({ SelectionRowId::ReturnCall,
                                                          SelectionRowId::ReturnCallImport,
                                                          SelectionRowId::ReturnCallIndirect,
                                                          SelectionRowId::ReturnCallReference });
    auto cases = std::vector<CallCase> {};
    for (auto const& kind: CallKindTable)
    {
        auto const add = [&](std::string_view type,
                             std::size_t count,
                             std::string_view results,
                             TailPlace place) {
            cases.push_back(CallCase {
                .name = std::format(
                    "tail {} {} x{} -> {} at {}", kind.name, type, count, results, std::to_underlying(place)),
                .row = Rows[std::to_underlying(kind.kind)],
                .wat = tailModuleOf(kind.kind, type, count, results, place) });
        };
        for (auto const type: { "i32", "i64", "f32", "f64", "v128", "funcref" })
            for (auto const count:
                 { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 9 }, std::size_t { 20 } })
                add(type, count, "i64", TailPlace::Entry);
        for (auto const results: { "", "i32 i32 i32", "f32 v128 f64 v128 i64 funcref i32 i64" })
            add("i32", 10, results, TailPlace::Entry);
        for (auto const place: { TailPlace::AfterCall, TailPlace::InLoop })
            add("i32", 2, "i32", place);
    }
    return cases;
}
} // namespace

namespace
{
/// The tail calls' old emissions.
constexpr auto OldTailCallEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldTailCallEmissions.inc>
});
} // namespace

TEST_CASE("Arm64Steps.tailCallFamiliesEmitTheOldCode")
{
    // A tail call is a sequence of step rows over its arguments (#541's L5): the callee's index or its
    // dispatch row, the release it leaves pending with the callee's cost and the live countdown, its
    // arguments, the caller's result area and its trailing words.
    auto const cases = tailCallCases();
    REQUIRE(cases.size() == OldTailCallEmissions.size());
    for (auto const& [call, record]: std::views::zip(cases, OldTailCallEmissions))
    {
        INFO(call.name);
        CHECK(record.first == call.name);
        auto const selected = selectedOf(call);
        CHECK(selected->statistics.hitsOf(call.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record.second);
        CHECK(isoline::compiler::arm64::SelectionTable[std::to_underlying(call.row)].emitter.kind
              == isoline::compiler::arm64::EmitterKind::Steps);
    }
}

namespace
{
/// Every throw and caught value the record covers (#541's L6): payloads of 0, 1, 9 and 260 values of each
/// class, past what one access reaches of the host scratch's cells (256 of them); within no try_table, in one
/// and in two; throw_ref; and a caught value of each class first, tenth and past those cells.
[[nodiscard]] std::vector<CallCase> exceptionCases()
{
    auto cases = std::vector<CallCase> {};
    auto const add = [&](std::string name, SelectionRowId row, std::string wat) {
        cases.push_back(CallCase { .name = std::move(name), .row = row, .wat = std::move(wat) });
    };
    auto const thrown = [&](std::string_view type, std::size_t count, std::size_t handlers) {
        auto body = repeated(" (local.get 0)", count) + " (throw $e)";
        for ([[maybe_unused]] auto const handler: std::views::iota(std::size_t { 0 }, handlers))
            body = std::format(" (block $all (try_table (catch_all $all){}))", body);
        add(std::format("throw {} x{} in {}", type, count, handlers),
            SelectionRowId::Throw,
            std::format("(module (tag $e (param{})) (func (param {}){}))",
                        repeated(std::format(" {}", type), count),
                        type,
                        body));
    };
    auto const types =
        std::to_array<std::string_view>({ "i32", "i64", "f32", "f64", "v128", "funcref", "exnref" });
    for (auto const type: types)
        for (auto const count:
             { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 9 }, std::size_t { 260 } })
            thrown(type, count, 0);
    for (auto const handlers: { std::size_t { 1 }, std::size_t { 2 } })
        thrown("i32", 2, handlers);
    for (auto const handlers: { std::size_t { 0 }, std::size_t { 1 } })
        add(std::format("throw_ref in {}", handlers),
            SelectionRowId::ThrowReference,
            std::format("(module (func (param exnref){}))",
                        handlers == 0
                            ? " (local.get 0) (throw_ref)"
                            : " (block $all (try_table (catch_all $all) (local.get 0) (throw_ref)))"));
    for (auto const type: types)
        for (auto const before: { std::size_t { 0 }, std::size_t { 9 }, std::size_t { 259 } })
            add(std::format("caught {} at {}", type, before),
                SelectionRowId::CaughtValue,
                std::format(
                    "(module (tag $e (param{0} {1})) (func (result {1}) (local $r {1}) (block $h (result{0} "
                    "{1}) "
                    "(try_table (catch $e $h) (call $f)) (unreachable)) (local.set $r){2} (local.get $r)) "
                    "(func $f))",
                    repeated(" i32", before),
                    type,
                    repeated(" (drop)", before)));
    return cases;
}
} // namespace

TEST_CASE("Arm64Steps.exceptionFamiliesEmitTheOldCode")
{
    // A throw is a row of steps over its payload (#541's L6): each value to its cell of the host scratch, the
    // stub's call, the landing pads its block's successors, and its exit; a caught value one over the cell it
    // is read from.
    // Not constexpr: its text takes most of the steps a constant may.
    auto const oldEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldExceptionEmissions.inc>
    });
    auto const cases = exceptionCases();
    REQUIRE(cases.size() == oldEmissions.size());
    for (auto const& [thrown, record]: std::views::zip(cases, oldEmissions))
    {
        INFO(thrown.name);
        CHECK(record.first == thrown.name);
        auto const selected = selectedOf(thrown);
        CHECK(selected->statistics.hitsOf(thrown.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record.second);
        CHECK(isoline::compiler::arm64::SelectionTable[std::to_underlying(thrown.row)].emitter.kind
              == isoline::compiler::arm64::EmitterKind::Steps);
    }
}

namespace
{

/// The providers of a compiled row's equivalence test: each call logged, each register one of its own.
class LoggingProviders final: public isoline::compiler::arm64::StepProviders
{
  public:
    LoggingProviders(isoline::compiler::arm64::Writer const& writer, std::vector<std::string>& log):
        _writer { writer }, _log { log }
    {
    }

    [[nodiscard]] machine::VirtualRegister operandRegisterOf(std::size_t position) override
    {
        _log.push_back(std::format("operand {}", position));
        return _writer.create(machine::RegisterClass::General);
    }
    [[nodiscard]] machine::VirtualRegister callStub(isoline::compiler::RuntimeStub stub,
                                                    std::span<machine::VirtualRegister const> words) override
    {
        _log.push_back(std::format("stub {} of {}", std::to_underlying(stub), words.size()));
        return _writer.create(machine::RegisterClass::General);
    }
    void setEntryOperand(std::size_t position, machine::MachineOperand const& operand) override
    {
        _log.push_back(std::format("entry {} {}", position, operandText(operand)));
    }
    void trapsStore(machine::VirtualRegister countdown) override
    {
        _log.push_back(std::format("traps store {}", std::to_underlying(countdown)));
    }
    void addPollCallSite() override { _log.emplace_back("poll call site"); }
    void addCallSite(uint32_t outgoingBytes) override
    {
        _log.push_back(std::format("call site {}", outgoingBytes));
    }
    void addDiscardedSite() override { _log.emplace_back("discarded site"); }
    void setExceptionEdges() override { _log.emplace_back("exception edges"); }

  private:
    isoline::compiler::arm64::Writer const& _writer;
    std::vector<std::string>& _log;
};

/// @return Whether a step of @p steps is a Derive step of @p derivation.
[[nodiscard]] bool derives(std::span<machine::Step const> steps,
                           isoline::compiler::arm64::Derivation derivation)
{
    return std::ranges::any_of(steps, [&](machine::Step const& step) {
        return step.kind == machine::StepKind::Derive && step.derive == std::to_underlying(derivation);
    });
}

/// Which way a row emits: through the interpreter, the reference, or through its compiled function.
enum class EmissionPath : uint8_t
{
    Interpreted, ///< emitSteps() of its steps.
    Compiled,    ///< emitStepRow(), its function compiled at build time.
};

/// @return What the steps @p part of @p row emit under @p facts through @p path: the function's text, what
/// the steps
///         bound and the providers' calls, of every input a row may read (a call of two arguments and a
///         result, or the stub words and results its steps name; the heap, a checked object, a folded
///         comparison and shift, a limit, a widened index, a tested bit, two edges).
[[nodiscard]] std::string arm64EmissionOf(isoline::compiler::arm64::StepRowId row,
                                          isoline::compiler::arm64::StepRowPart part,
                                          machine::Facts facts,
                                          EmissionPath path)
{
    namespace arm64 = isoline::compiler::arm64;
    using isoline::compiler::intermediate::Type;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = machine::MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const edges = std::array { function.createBlock(isoline::compiler::intermediate::Hotness::Normal),
                                    function.createBlock(isoline::compiler::intermediate::Hotness::Normal) };
    auto const writer = arm64::Writer { function, block };
    auto const general = [&] {
        return writer.create(machine::RegisterClass::General);
    };
    auto const operands =
        std::array<std::optional<machine::VirtualRegister>, 4> { general(), general(), general(), general() };
    auto const folded = std::array<std::optional<machine::VirtualRegister>, 2> { general(), general() };
    auto const immediates = std::array<uint64_t, 6> { 1, 2, 0, 4, 1, 2 };
    auto constants = std::array<uint64_t, arm64::FoldedConstantBase + 2> { 3, 5, 7, 9, 2, 6 };
    auto selected = std::array<uint64_t, arm64::SelectedValueCount> {};
    for (auto const position: std::views::iota(std::size_t { 0 }, selected.size()))
        selected[position] = position + 1;
    auto const guarded = std::array<std::optional<arm64::IndexedAddress>, 4> {
        arm64::IndexedAddress { .base = general(), .index = general(), .offset = 16 },
        arm64::IndexedAddress { .base = general(), .index = general(), .offset = 24 },
        arm64::IndexedAddress { .base = general(), .index = general(), .offset = 32 },
        arm64::IndexedAddress { .base = general(), .index = general(), .offset = 40 },
    };
    auto const heap =
        arm64::HeapRegisters { .view = general(), .base = general(), .start = general(), .bound = general() };
    auto const checked = arm64::CheckedObject {
        .offset = general(), .relative = general(), .reach = 8, .pointer = general(), .length = general()
    };
    auto const steps = arm64::stepRow(row).used();
    auto call = arm64::CallSpreads { .arguments = std::pmr::vector<arm64::SpreadElement> { &memory },
                                     .results = std::pmr::vector<arm64::SpreadElement> { &memory },
                                     .payload = std::pmr::vector<arm64::SpreadElement> { &memory } };
    if (derives(steps, arm64::Derivation::StubWord))
        call.arguments.push_back({ .reg = std::nullopt, .type = Type::I64, .position = 0 });
    else
    {
        call.arguments.push_back({ .reg = general(), .type = Type::I64, .position = 0 });
        call.arguments.push_back(
            { .reg = general(), .type = Type::I32, .position = std::nullopt, .stackOffset = 8 });
    }
    call.results.push_back({ .reg = std::nullopt, .type = Type::I64, .position = 0 });
    if (derives(steps, arm64::Derivation::StubResult))
        call.results.push_back({ .reg = std::nullopt, .type = Type::I64, .position = 1 });
    call.payload.push_back(
        { .reg = general(), .type = Type::I64, .position = std::nullopt, .stackOffset = 16 });
    call.argumentPositions = 1;
    call.hasPointerPosition = true;
    call.resultPositions = call.results.size();
    call.stackBytes = 16;
    call.outgoingBytes = 32;
    call.resultAreaOffset = 48;
    call.row = general();
    call.context = general();
    call.resultArea = general();
    call.returnArea = general();
    call.pendingRelease = 64;
    call.calleeCost = 32;
    call.countdown = general();
    auto log = std::vector<std::string> {};
    auto providers = LoggingProviders { writer, log };
    auto const inputs = arm64::StepInputs { .operands = operands,
                                            .immediates = immediates,
                                            .constants = constants,
                                            .folded = folded,
                                            .foldedOperation = Operation::I64Shl,
                                            .foldedCondition = ConditionCode::CarrySet,
                                            .guarded = guarded,
                                            .resultType = Type::I64,
                                            .operandType = Type::I64,
                                            .providers = &providers,
                                            .form = Mnemonic::AddX,
                                            .alternate = Mnemonic::SubX,
                                            .laneBits = 8,
                                            .selected = selected,
                                            .heap = &heap,
                                            .checked = &checked,
                                            .sourceChecked = &checked,
                                            .limit = general(),
                                            .widened = general(),
                                            .tested = general(),
                                            .call = &call,
                                            .edges = edges };
    auto const interpreted = part == arm64::StepRowPart::Whole ? steps : arm64::comparisonFlagSteps(row);
    auto const bindings = path == EmissionPath::Compiled
                              ? arm64::emitStepRow(writer, row, part, facts, inputs)
                              : arm64::emitSteps(writer, interpreted, facts, inputs);
    auto text = textOf(function);
    for (auto const slot: std::views::iota(std::size_t { 0 }, machine::SlotCount))
        if (auto const& reg = bindings.registers[slot])
            text += std::format("slot {} = v{}\n", slot, std::to_underlying(*reg));
    for (auto const& result: std::span { bindings.results }.first(bindings.resultCount))
        text += std::format("result v{}\n", std::to_underlying(result));
    if (bindings.address)
        text += std::format("address v{} v{} {}\n",
                            std::to_underlying(bindings.address->base),
                            std::to_underlying(bindings.address->index),
                            bindings.address->offset);
    for (auto const& line: log)
        text += line + '\n';
    for (auto const& element: call.results)
        text += std::format("call result {}\n", element.reg ? std::to_underlying(*element.reg) : 0U);
    text += std::format("edges {}\n", function.edges(block).size());
    return text;
}

} // namespace

TEST_CASE("Arm64Steps.compiledRowsEmitWhatTheInterpreterDoes")
{
    // Each row is compiled at build time (#541's stage 7), and each comparison's flag steps. Every row emits
    // through its compiled function what the interpreter emits of its steps, binds what it binds and asks the
    // providers what it asks, under every combination of the facts its steps name that can hold (a spread
    // past 2^10 of them; the iteration's facts are each element's), of inputs that give whatever a row reads.
    namespace arm64 = isoline::compiler::arm64;
    using machine::Fact;
    auto rows = std::size_t { 0 };
    for (auto const& stepRow: arm64::StepRowTable)
    {
        INFO(std::to_underlying(stepRow.row));
        auto named = std::vector<Fact> {};
        for (auto const value:
             std::views::iota(std::size_t { 0 }, std::size_t { std::to_underlying(machine::LastFact) } + 1))
            if (stepRow.named.contains(static_cast<Fact>(value))
                && !machine::IterationFacts.contains(static_cast<Fact>(value)))
                named.push_back(static_cast<Fact>(value));
        auto parts = std::vector { arm64::StepRowPart::Whole };
        if (arm64::comparisonConditionOf(stepRow.row))
            parts.push_back(arm64::StepRowPart::ComparisonFlags);
        ++rows;
        auto const combinations =
            std::min<std::size_t>(std::size_t { 1 } << std::min<std::size_t>(named.size(), 20), 1024);
        for (auto const part: parts)
            for (auto const sample: std::views::iota(std::size_t { 0 }, combinations))
            {
                // Every combination below 2^10, else a fixed spread of them.
                auto const bits = named.size() <= 10 ? sample : (sample * 2654435761U) >> 3;
                auto facts = machine::Facts {};
                for (auto const position: std::views::iota(std::size_t { 0 }, named.size()))
                    if (((bits >> position) & 1U) != 0)
                        facts = facts.with(named[position]);
                // Only what some instruction can have (machine::isPossible()), as the selector computes it.
                if (!machine::isPossible(facts, stepRow.named))
                    continue;
                CHECK(arm64EmissionOf(stepRow.row, part, facts, EmissionPath::Compiled)
                      == arm64EmissionOf(stepRow.row, part, facts, EmissionPath::Interpreted));
            }
    }
    CHECK(rows == arm64::StepRowTable.size());
}

namespace
{
/// Every stub call a stub row makes on arm64 (#541's L6, StubRows.def): struct.new of a field of each class,
/// struct.new_default, each array allocation (array.new_fixed of 3 operands, and of 300, past what one access
/// reaches of the host scratch's cells), and each bulk array operation. arm64 has no v128 or float stubs; a
/// StubCall step's call (array.copy's CopyElements) is OldArrayCopyEmissions', a throw's
/// OldExceptionEmissions'.
[[nodiscard]] std::vector<CallCase> stubCallCases()
{
    auto cases = std::vector<CallCase> {};
    auto const add = [&](std::string name, SelectionRowId row, std::string wat) {
        cases.push_back(CallCase { .name = std::move(name), .row = row, .wat = std::move(wat) });
    };
    for (auto const type: { "i32", "i64", "f32", "f64", "v128", "anyref", "funcref" })
        add(std::format("struct.new {}", type),
            SelectionRowId::AllocateStruct,
            std::format(
                "(module (type $s (struct (field {0}) (field i32))) (func (param {0} i32) (result (ref "
                "$s)) (struct.new $s (local.get 0) (local.get 1))))",
                type));
    add("struct.new_default",
        SelectionRowId::AllocateStruct,
        "(module (type $s (struct (field i32) (field i64))) (func (result (ref $s)) (struct.new_default "
        "$s)))");
    constexpr auto Arrays = std::string_view { "(type $a (array (mut i32))) (type $f (array (mut funcref))) "
                                               "(data $d \"\\01\\02\\03\\04\\05\\06\\07\\08\") "
                                               "(elem $e func $g)" };
    auto const array = [&](std::string name,
                           SelectionRowId row,
                           std::string_view signature,
                           std::string body) {
        add(std::move(name), row, std::format("(module {} (func {} {}) (func $g))", Arrays, signature, body));
    };
    array("array.new",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $a))",
          "(array.new $a (local.get 0) (local.get 0))");
    array("array.new_default",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $a))",
          "(array.new_default $a (local.get 0))");
    array("array.new_fixed 3",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $a))",
          "(array.new_fixed $a 3" + repeated(" (local.get 0)", 3) + ")");
    array("array.new_fixed 300",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $a))",
          "(array.new_fixed $a 300" + repeated(" (local.get 0)", 300) + ")");
    array("array.new_data",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $a))",
          "(array.new_data $a $d (local.get 0) (local.get 0))");
    array("array.new_elem",
          SelectionRowId::AllocateArray,
          "(param i32) (result (ref $f))",
          "(array.new_elem $f $e (local.get 0) (local.get 0))");
    array("array.fill",
          SelectionRowId::BulkArray,
          "(param (ref $a) i32)",
          "(array.fill $a (local.get 0) (local.get 1) (local.get 1) (local.get 1))");
    array("array.init_data",
          SelectionRowId::BulkArray,
          "(param (ref $a) i32)",
          "(array.init_data $a $d (local.get 0) (local.get 1) (local.get 1) (local.get 1))");
    array("array.init_elem",
          SelectionRowId::BulkArray,
          "(param (ref $f) i32)",
          "(array.init_elem $f $e (local.get 0) (local.get 1) (local.get 1) (local.get 1))");
    return cases;
}
} // namespace

TEST_CASE("Arm64Steps.stubCallsEmitTheOldCode")
{
    // A stub row's call is L4's stub call rows (#541's L6): the operands a stub roots through the host
    // scratch's cells (PassPayload), the execution state's and the instance context's copies,
    // Pseudo::CallStub of its words, its status to the pending exit; its value the instruction's result where
    // the stub row says. Not constexpr: its text takes most of the steps a constant may.
    auto const oldEmissions = std::to_array<StageSevenRecord>({
#include <isoline/compiler/arm64/testing/OldStubCallEmissions.inc>
    });
    auto const cases = stubCallCases();
    REQUIRE(cases.size() == oldEmissions.size());
    for (auto const& [stub, record]: std::views::zip(cases, oldEmissions))
    {
        INFO(stub.name);
        CHECK(record.first == stub.name);
        auto const selected = selectedOf(stub);
        CHECK(selected->statistics.hitsOf(stub.row) >= 1);
        CHECK(labelledTextOf(*selected->function) == record.second);
    }
}

namespace
{

/// What emitSteps() makes of @p steps under no facts, their operands two General registers and @p call their
/// lists: the instructions' text, and what they ask of the providers.
[[nodiscard]] std::pair<std::string, std::vector<std::string>> arm64TextOf(
    std::span<machine::Step const> steps, isoline::compiler::arm64::CallSpreads* call = nullptr)
{
    namespace arm64 = isoline::compiler::arm64;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = machine::MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = arm64::Writer { function, block };
    auto const operands = std::array { std::optional { writer.create(machine::RegisterClass::General) },
                                       std::optional { writer.create(machine::RegisterClass::General) } };
    auto log = std::vector<std::string> {};
    auto providers = LoggingProviders { writer, log };
    std::ignore = arm64::emitSteps(writer,
                                   steps,
                                   machine::Facts {},
                                   arm64::StepInputs { .operands = operands,
                                                       .immediates = {},
                                                       .constants = {},
                                                       .folded = {},
                                                       .foldedOperation = std::nullopt,
                                                       .foldedCondition = std::nullopt,
                                                       .guarded = {},
                                                       .providers = &providers,
                                                       .call = call });
    return { textOf(function), std::move(log) };
}

} // namespace

TEST_CASE("Arm64Steps.physicalRegistersKeepTheirRole")
{
    // A step's physical register is read, written, or both, as its role says: a definition the register
    // allocator must see as one.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    using machine::OperandRole;
    using machine::Role;
    for (auto const& [role, expected]: { std::pair { Role::Use, OperandRole::Use },
                                         std::pair { Role::Def, OperandRole::Def },
                                         std::pair { Role::UseDef, OperandRole::UseDef },
                                         std::pair { Role::Early, OperandRole::Early } })
    {
        INFO(std::to_underlying(role));
        auto step =
            instruction(AddX, { physicalUse(arm64::GeneralRegister::X0), use(Operand0), use(Operand1) }).step;
        step.operands[0].role = role;
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = machine::MachineFunction { memory };
        auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
        auto const writer = arm64::Writer { function, block };
        auto const operand = std::optional { writer.create(machine::RegisterClass::General) };
        auto const operands = std::array { operand, operand };
        std::ignore = arm64::emitSteps(writer,
                                       std::span { &step, 1 },
                                       machine::Facts {},
                                       arm64::StepInputs { .operands = operands,
                                                           .immediates = {},
                                                           .constants = {},
                                                           .folded = {},
                                                           .foldedOperation = std::nullopt,
                                                           .foldedCondition = std::nullopt,
                                                           .guarded = {} });
        auto const instructions = function.instructions(block);
        REQUIRE(instructions.size() == 1);
        auto const& written = function.operands(instructions[0]).front();
        auto const* const reg = std::get_if<machine::RegisterOperand>(&written);
        REQUIRE(reg != nullptr);
        CHECK(reg->role == expected);
        CHECK(reg->name.kind == machine::RegisterKind::Physical);
    }
}

TEST_CASE("Arm64Steps.instructionsPlaceTheirSpreads")
{
    // An instruction's spread is its list's elements in their place, as if its row spelled each.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto call = arm64::CallSpreads { .arguments = std::pmr::vector<arm64::SpreadElement> { &memory },
                                     .results = std::pmr::vector<arm64::SpreadElement> { &memory } };
    for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { 2 }))
        call.arguments.push_back({ .reg = static_cast<machine::VirtualRegister>(position),
                                   .type = isoline::compiler::intermediate::Type::I64,
                                   .position = position });
    call.argumentPositions = 2;
    auto const spreading =
        instruction(AddX, { def(General0), machine::spread(machine::SpreadRule::WasmArguments) }).step;
    auto const spelled = instruction(AddX, { def(General0), use(Operand0), use(Operand1) }).step;
    CHECK(arm64TextOf(std::span { &spreading, 1 }, &call).first
          == arm64TextOf(std::span { &spelled, 1 }).first);
}

TEST_CASE("Arm64Steps.stubCallsBindTheirValue")
{
    // A stub call's value is the register its last operand names, which a later step reads.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    auto const steps = std::array {
        stubCall(isoline::compiler::RuntimeStub::PollSlow, { use(Operand0), use(Operand1) }, General0).step,
        instruction(AddX, { def(General1), use(General0), use(Operand0) }).step,
    };
    auto const [text, log] = arm64TextOf(steps);
    CHECK(log
          == std::vector {
              std::format("stub {} of 2", std::to_underlying(isoline::compiler::RuntimeStub::PollSlow)) });
    // The operands are registers 0 and 1, the stub's value 2, the sum 3.
    CHECK(text.contains("vg2:"));
    CHECK(text.contains("vg3:"));
}

TEST_CASE("Arm64Steps.slotsPastEachReachHaveTheirFact")
{
    // A stack element past a load's scaled immediate is one past the reach, and one past what an add and a
    // load give together has its whole offset in a register: each selects its own steps of a loop's body.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    using machine::Fact;
    auto const steps = std::array {
        forEachOf(machine::SpreadRule::WasmArguments).step,
        instruction(AddX, { def(General0), use(Operand0), use(Operand1) }).when(Fact::LocationPastReach).step,
        instruction(SubX, { def(General1), use(Operand0), use(Operand1) })
            .when(Fact::LocationPastAddress)
            .step,
        endForEach().step,
    };
    auto const instructionsOf = [&](uint32_t offset) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto call = arm64::CallSpreads { .arguments = std::pmr::vector<arm64::SpreadElement> { &memory },
                                         .results = std::pmr::vector<arm64::SpreadElement> { &memory } };
        call.arguments.push_back({ .reg = static_cast<machine::VirtualRegister>(0),
                                   .type = isoline::compiler::intermediate::Type::I64,
                                   .position = std::nullopt,
                                   .stackOffset = offset });
        auto const text = arm64TextOf(steps, &call).first;
        return std::ranges::count(text, '\n');
    };
    CHECK(instructionsOf(uint32_t { 1 } << 16U) == instructionsOf(8) + 1);
    CHECK(instructionsOf(uint32_t { 1 } << 24U) == instructionsOf(8) + 2);
}

TEST_CASE("Arm64Steps.transformsOfWhatDoesNotEncodeAreZero")
{
    // An immediate no row's pattern matched, or an end its fact does not say encodes, transforms to 0.
    namespace arm64 = isoline::compiler::arm64;
    using arm64::ImmediateTransform;
    constexpr auto Unencodable = uint64_t { 0x1234'5678 };
    for (auto const transform:
         { ImmediateTransform::ArithmeticImmediate12, ImmediateTransform::ArithmeticImmediateShift })
        CHECK(arm64::transformedImmediate(transform, Unencodable, 64) == 0);
    CHECK(arm64::transformedImmediate(ImmediateTransform::ArithmeticImmediate12, 0x123, 64) == 0x123);
    for (auto const transform: { ImmediateTransform::DivisionMultiplier, ImmediateTransform::Divisor })
        CHECK(arm64::transformedImmediate(transform, 0, 32) == 0);
    CHECK(arm64::transformedImmediate(ImmediateTransform::Divisor, 7, 32) == 7);
    for (auto const transform: { ImmediateTransform::StaticEnd12, ImmediateTransform::StaticEndShift })
        CHECK(arm64::pairedImmediate(transform, Unencodable, 1) == 0);
    CHECK(arm64::pairedImmediate(ImmediateTransform::StaticEnd12, 8, 4) == 12);
    // One of a pair of immediates, or of a folded shift, is none of a single immediate's.
    for (auto const transform: { ImmediateTransform::FoldedShiftType,
                                 ImmediateTransform::FoldedShiftAmount,
                                 ImmediateTransform::AlignmentRemainder,
                                 ImmediateTransform::StaticEnd,
                                 ImmediateTransform::StaticEnd12,
                                 ImmediateTransform::StaticEndShift })
        CHECK(arm64::transformedImmediate(transform, 40, 64) == 0);
    CHECK(
        arm64::foldedShiftImmediate(
            ImmediateTransform::FoldedShiftAmount, isoline::compiler::intermediate::Operation::I64Shl, 40, 64)
        == 40);
    CHECK(
        arm64::foldedShiftImmediate(
            ImmediateTransform::FoldedShiftAmount, isoline::compiler::intermediate::Operation::I64Add, 40, 64)
        == 0);
}

TEST_CASE("Arm64Steps.comparisonsAreFloatOrInteger")
{
    // A branch folds a float comparison and an integer one by different patterns: what reads a scalar float
    // register first is a float's; ref.is_null is its own kind, equal of its kind byte.
    namespace arm64 = isoline::compiler::arm64;
    using namespace arm64::stepRows;
    using arm64::Comparison;
    auto const comparisonOfRow = [](arm64::StepRowId row) {
        return arm64::comparisonOf(
            arm64::Emission { .kind = arm64::EmitterKind::Steps, .parameter = std::to_underlying(row) });
    };
    CHECK(comparisonOfRow(arm64::StepRowId::I32Eq) == Comparison::Integer);
    CHECK(comparisonOfRow(arm64::StepRowId::RefIsNull) == Comparison::RefIsNull);
    CHECK(comparisonOfRow(arm64::StepRowId::AnyTrue) == Comparison::None);
    CHECK(arm64::comparisonOf(arm64::Emission { .kind = arm64::EmitterKind::Nothing }) == Comparison::None);
    CHECK(arm64::conditionOf(arm64::Emission { .kind = arm64::EmitterKind::Steps,
                                               .parameter = std::to_underlying(arm64::StepRowId::RefIsNull) })
          == arm64::ConditionCode::Equal);
    CHECK_FALSE(arm64::conditionOf(arm64::Emission { .kind = arm64::EmitterKind::Nothing }).has_value());
    CHECK(arm64::readsFloatFirst(instruction(FcmpS, { use(Operand0), use(Operand1) }).step));
    CHECK_FALSE(arm64::readsFloatFirst(instruction(SubsX, { def(Zero), use(Operand0), use(Operand1) }).step));
    CHECK_FALSE(
        arm64::readsFloatFirst(pseudo(arm64::Pseudo::MoveConstant, { def(General0), imm(1), imm(0) }).step));
}

TEST_CASE("Arm64Steps.contextSlotAccessesAreOneMemoryInstruction")
{
    // A get is one ldr x of the whole slot, an i32's too, so that the last set's str x forwards to it; a set
    // is one str x, after a W move where the I32's high half may be dirty (a parameter's) and of its own
    // register where a W write left it zero (i32.add's). None is a fault site (#576).
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    struct Case
    {
        std::string_view name;
        isoline::runtime::ContextSlotDirection direction;
        isoline::runtime::ContextSlotWidth width;
        std::string_view wat;
        std::string_view printed; ///< With {} for the slot's displacement from x28.
    };
    auto const cases = std::to_array<Case>({
        { "get i32",
          Get,
          Bits32,
          R"((module (import "m" "f" (func $f (result i32))) (func (drop (call $f)))))",
          "Entry #0 #0 #0\nB ?3\nLdrX vg0:d [pg28,-,s1,x0,f0,c-,{}]\nB ?3\nB ?3\n" },
        { "get i64",
          Get,
          Bits64,
          R"((module (import "m" "f" (func $f (result i64))) (func (drop (call $f)))))",
          "Entry #0 #0 #0\nB ?3\nLdrX vg0:d [pg28,-,s1,x0,f0,c-,{}]\nB ?3\nB ?3\n" },
        { "set i32 of a parameter",
          Set,
          Bits32,
          R"((module (import "m" "f" (func $f (param i32))) (func (param i32) (call $f (local.get 0)))))",
          "Entry #0 #0 #0\nOrrX vg0:d pg32:u pg0:u\nB ?3\nOrrW vg1:d pg32:u vg0:u\n"
          "StrX vg1:u [pg28,-,s1,x0,f0,c-,{}]\nB ?3\nB ?3\n" },
        { "set i32 of a W write",
          Set,
          Bits32,
          R"((module (import "m" "f" (func $f (param i32)))
  (func (param i32) (call $f (i32.add (local.get 0) (local.get 0))))))",
          "Entry #0 #0 #0\nOrrX vg0:d pg32:u pg0:u\nB ?3\nAddW vg1:d vg0:u vg0:u\n"
          "StrX vg1:u [pg28,-,s1,x0,f0,c-,{}]\nB ?3\nB ?3\n" },
        { "set i64",
          Set,
          Bits64,
          R"((module (import "m" "f" (func $f (param i64))) (func (param i64) (call $f (local.get 0)))))",
          "Entry #0 #0 #0\nOrrX vg0:d pg32:u pg0:u\nB ?3\nStrX vg0:u [pg28,-,s1,x0,f0,c-,{}]\nB ?3\nB ?3\n" },
    });
    for (auto const& row: cases)
        for (auto const slot: { uint8_t { 0 }, uint8_t { 1 } })
        {
            INFO(row.name << " of slot " << int { slot });
            auto options = SelectionOptions {};
            options.translation.contextSlots =
                isoline::compiler::translation::testing::contextSlotOf(row.direction, row.width, slot);
            auto const selected = testing::selectOf(testing::bytesOf(row.wat), options);
            auto const displacement =
                layoutOf(ExecutionStateField::ContextSlots).offset + (std::size_t { 8 } * slot);
            CHECK(textOf(*selected->function)
                  == std::vformat(row.printed, std::make_format_args(displacement)));
        }
}

TEST_CASE("Arm64Steps.contextSlotGetOfAnI32MayHoldADirtyHighHalf")
{
    // ldr x leaves the slot's high half in the register, which an i64 set may have filled: the i32 is
    // zero-extended again wherever its high half is read, here by i64.extend_i32_u and by a set.
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    auto options = SelectionOptions {};
    options.translation.contextSlots = {
        { .function = 0, .access = { .direction = Get, .width = Bits32, .slot = 0 } },
        { .function = 1, .access = { .direction = Set, .width = Bits32, .slot = 1 } },
    };
    auto const selected = testing::selectOf(testing::bytesOf(R"((module
  (import "m" "get" (func $get (result i32))) (import "m" "set" (func $set (param i32)))
  (func (result i64) (local i32) (local.set 0 (call $get)) (call $set (local.get 0))
    (i64.extend_i32_u (local.get 0)))))"),
                                            options);
    auto const names = testing::namesOf(*selected->function);
    CHECK(std::ranges::count(names, "LdrX") == 1);
    CHECK(std::ranges::count(names, "StrX") == 1);
    CHECK(std::ranges::count(names, "OrrW") == 2);
}
