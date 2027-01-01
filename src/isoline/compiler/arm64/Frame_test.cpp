// SPDX-License-Identifier: Apache-2.0
// arm64's frames, polls, stub calls, jump tables and trampoline, read back from the code the Compiler emits
// for arm64 on any host (P6 Task 9): every word decoded to its encoding row by the rows' own patterns
// (Encoder.hpp's RowPatterns), so that a shape is checked on the bytes that run, not on a model of them.

#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/testing/DispatchSamples.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::CompiledCode;
using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
using isoline::compiler::arm64::encodingRow;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::machine::Architecture;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::moduleOf;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// A stretch of code, word by word, with each word's row.
struct Disassembly
{
    std::vector<uint32_t> words;
    std::vector<std::optional<Mnemonic>> rows;
    std::vector<isoline::compiler::UnwindRecord> unwind {}; ///< The unwind records, where the code had any.

    /// The positions of every word of @p mnemonic.
    [[nodiscard]] std::vector<std::size_t> positionsOf(Mnemonic mnemonic) const
    {
        auto positions = std::vector<std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, rows.size()))
            if (rows[index] == mnemonic)
                positions.push_back(index);
        return positions;
    }

    /// The rows' names from @p begin on, @p count of them, for a failure's message.
    [[nodiscard]] std::string text(std::size_t begin = 0, std::size_t count = SIZE_MAX) const
    {
        auto out = std::string {};
        for (auto const index:
             std::views::iota(begin, std::min(rows.size(), begin + std::min(count, rows.size()))))
            out += (rows[index] ? std::string { encodingRow(*rows[index]).name } : std::string { "?" }) + ' ';
        return out;
    }

    /// Whether the rows from @p at are @p expected.
    [[nodiscard]] bool hasAt(std::size_t at, std::span<Mnemonic const> expected) const
    {
        if (at + expected.size() > rows.size())
            return false;
        return std::ranges::equal(
            expected,
            std::span { rows }.subspan(at, expected.size()),
            [](Mnemonic mnemonic, std::optional<Mnemonic> row) { return row == mnemonic; });
    }

    /// The first position from which the rows are @p expected; none if they never are.
    [[nodiscard]] std::optional<std::size_t> find(std::span<Mnemonic const> expected,
                                                  std::size_t from = 0) const
    {
        for (auto const index: std::views::iota(from, rows.size()))
            if (hasAt(index, expected))
                return index;
        return std::nullopt;
    }
};

/// The words of @p code.
[[nodiscard]] Disassembly disassembled(std::span<std::byte const> code)
{
    REQUIRE(code.size() % 4 == 0);
    auto disassembly = Disassembly {};
    for (auto const index: std::views::iota(std::size_t { 0 }, code.size() / 4))
    {
        auto const word = isoline::compiler::arm64::codeWordAt(code, index * 4);
        disassembly.words.push_back(word);
        disassembly.rows.push_back(isoline::compiler::arm64::mnemonicOfWord(word));
    }
    return disassembly;
}

/// The words of @p code from @p begin to @p end.
[[nodiscard]] Disassembly disassembled(CompiledCode const& code, std::size_t begin, std::size_t end)
{
    REQUIRE(begin % 4 == 0);
    REQUIRE(begin <= end);
    REQUIRE(end <= code.code.size());
    return disassembled(std::span { code.code }.subspan(begin, end - begin));
}

/// The function of code index @p codeIndex of @p code: up to the next function, or to the trampoline.
/// The word of @p code at @p offset.
[[nodiscard]] uint32_t codeWordAt(CompiledCode const& code, std::size_t offset)
{
    auto word = uint32_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
        word |= std::to_integer<uint32_t>(code.code[offset + index]) << (8 * index);
    return word;
}

/// Where function @p codeIndex's tail entries (FunctionLowering::tailEntry()) begin: the first range of its
/// code whose first word, past the call target's hardening, loads the interrupt flag's address into x16 or
/// the frame counts' pair into x12 and x13; its code's end where it has none.
[[nodiscard]] std::size_t tailEntryOffsetOf(CompiledCode const& code, uint32_t codeIndex)
{
    auto const begin = code.functionOffsets[codeIndex];
    auto const end = codeIndex + 1 < code.functionOffsets.size() ? code.functionOffsets[codeIndex + 1]
                                                                 : code.trampolineOffset;
    auto const flag =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::InterruptFlag).offset;
    auto const pair =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StackValuesLeft).offset;
    auto const loadFlag = uint32_t { 0xF940'0000U } | static_cast<uint32_t>(flag / 8) << 10 | 28U << 5 | 16U;
    auto const loadPair =
        uint32_t { 0xA940'0000U } | static_cast<uint32_t>(pair / 8) << 15 | 13U << 10 | 28U << 5 | 12U;
    auto found = std::size_t { end };
    for (auto const& frame: code.frames)
    {
        auto offset = std::size_t { frame.functionOffset };
        if (offset <= begin || offset >= end)
            continue;
        while (offset + 4 <= end
               && (codeWordAt(code, offset) == 0xD503'245FU || codeWordAt(code, offset) == 0xD503'233FU))
            offset += 4;
        if (offset + 4 <= end
            && (codeWordAt(code, offset) == loadFlag || codeWordAt(code, offset) == loadPair))
            found = std::min(found, std::size_t { frame.functionOffset });
    }
    return found;
}

/// Function @p codeIndex of @p code: its entry, body and out-of-line paths, up to its tail entry.
[[nodiscard]] Disassembly functionOf(CompiledCode const& code, uint32_t codeIndex)
{
    return disassembled(code, code.functionOffsets[codeIndex], tailEntryOffsetOf(code, codeIndex));
}

/// The trampoline of @p code: up to the first adapter.
[[nodiscard]] Disassembly trampolineOf(CompiledCode const& code)
{
    REQUIRE_FALSE(code.adapterOffsets.empty());
    return disassembled(code, code.trampolineOffset, code.adapterOffsets.front());
}

/// @p wat compiled for Linux arm64 in @p mode with @p spectre and @p barrier.
[[nodiscard]] CompiledCode compiled(std::string_view wat,
                                    isoline::runtime::ExecutionMode mode = Deterministic,
                                    SpectreGuard spectre = SpectreGuard::Enabled,
                                    SpeculationBarrier barrier = SpeculationBarrier::None)
{
    auto config = configFor(Architecture::Arm64, mode, {});
    config.target.abi = isoline::compiler::machine::OperatingSystemAbi::SystemV;
    config.spectre = spectre;
    config.speculationBarrier = barrier;
    auto const code = compileModule(*moduleOf(wat), config);
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
}

/// A register field of @p word: bits @p low … @p low + 4.
[[nodiscard]] constexpr uint32_t registerAt(uint32_t word, uint32_t low) noexcept
{
    return (word >> low) & 0x1F;
}

/// The constant a movz and the movk after it write into x@p destination from position @p at of @p code, and
/// how many words they take.
[[nodiscard]] std::pair<uint64_t, std::size_t> constantAt(Disassembly const& code,
                                                          std::size_t at,
                                                          uint32_t destination)
{
    REQUIRE(at < code.rows.size());
    REQUIRE(code.rows[at] == Mnemonic::MovzX);
    auto value = uint64_t { 0 };
    auto count = std::size_t { 0 };
    while (at + count < code.rows.size()
           && (code.rows[at + count] == (count == 0 ? Mnemonic::MovzX : Mnemonic::MovkX)))
    {
        auto const word = code.words[at + count];
        REQUIRE(registerAt(word, 0) == destination);
        value |= uint64_t { (word >> 5) & 0xFFFF } << (16 * ((word >> 21) & 3));
        ++count;
    }
    return { value, count };
}

/// Every kind of move the register allocator inserts (machine::Move), one each: register to register of
/// either file, and a reload, a spill and a slot to a slot at each reach of a slot's offset (the scaled
/// 12-bit field, past it through `add x16, sp, #hi, lsl #12`, past 16 MiB through movz, movk and an add),
/// a reload and a spill of either file.
[[nodiscard]] std::vector<isoline::compiler::machine::Move> allocatorMoveKinds()
{
    using isoline::compiler::arm64::FloatRegister;
    using isoline::compiler::arm64::GeneralRegister;
    using isoline::compiler::arm64::physical;
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::RegisterClass;
    auto const x0 = Location::of(physical(GeneralRegister::X0));
    auto const x1 = Location::of(physical(GeneralRegister::X1));
    auto const d0 = Location::of(physical(FloatRegister::V0));
    auto const d1 = Location::of(physical(FloatRegister::V1));
    auto moves = std::vector { Move { .from = x0, .to = x1 }, Move { .from = d0, .to = d1 } };
    for (auto const offset: { uint32_t { 8 }, uint32_t { 0x1'0000 }, uint32_t { 0x200'0000 } })
    {
        auto const slot = Location::slot(RegisterClass::General, offset);
        auto const other = Location::slot(RegisterClass::General, offset + 8);
        auto const floatSlot = Location::slot(RegisterClass::Float, offset + 16);
        moves.insert(moves.end(),
                     { Move { .from = slot, .to = x0 },
                       Move { .from = x1, .to = slot },
                       Move { .from = slot, .to = other },
                       Move { .from = floatSlot, .to = d0 },
                       Move { .from = d1, .to = floatSlot } });
    }
    return moves;
}

/// The rows arm64's move expansion (expandMove()) emits for allocatorMoveKinds(), each once, in the order
/// they first appear, as the disassembly reads them back.
[[nodiscard]] std::vector<Mnemonic> allocatorMoveRows()
{
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = isoline::compiler::arm64::BufferAssembler { buffer, {}, arena };
    for (auto const& move: allocatorMoveKinds())
        isoline::compiler::arm64::expandMove(assembler, move);
    auto rows = std::vector<Mnemonic> {};
    for (auto const& row: disassembled(std::as_bytes(buffer.bytes())).rows)
    {
        REQUIRE(row.has_value());
        if (!std::ranges::contains(rows, *row))
            rows.push_back(*row);
    }
    return rows;
}

} // namespace

TEST_CASE("Arm64Lowering.pollSubtractsTheStepWord")
{
    // A loop's poll on the countdown's register (Deterministic): the step word at the address a register
    // holds (Operation::InterruptFlagAddress, loaded from the execution state ahead of the loop), subtracted
    // from the countdown, and b.ls to the slow path, which adds the same register back before it stores the
    // countdown.
    auto const code = compiled("(module (func (loop $l (br $l))))");
    auto const function = functionOf(code, 0);
    INFO(function.text());
    auto const poll = std::to_array({ Mnemonic::LdrX, Mnemonic::SubsX, Mnemonic::BCond });
    auto const at = function.find(poll);
    REQUIRE(at.has_value());
    // The countdown is subtracted in place, and the word subtracted is the one loaded.
    auto const subtraction = function.words[*at + 1];
    auto const countdown = registerAt(subtraction, 0);
    CHECK(countdown != 31);
    CHECK(registerAt(subtraction, 5) == countdown);
    CHECK(registerAt(subtraction, 16) == 16);
    // Lower or same: lower alone would go on from an interrupt at a countdown of 2^64 - 1.
    auto const branch = function.words[*at + 2];
    CHECK((branch & 0xFU) == std::to_underlying(isoline::compiler::arm64::ConditionCode::LowerOrSame));
    // The slow path undoes the subtraction with the same x16, then stores the countdown.
    auto const slow = *at + 2 + ((branch >> 5) & 0x7'FFFFU);
    REQUIRE(slow + 1 < function.rows.size());
    CHECK(function.rows[slow] == Mnemonic::AddX);
    CHECK(registerAt(function.words[slow], 0) == countdown);
    CHECK(registerAt(function.words[slow], 5) == countdown);
    CHECK(registerAt(function.words[slow], 16) == 16);
    CHECK(function.rows[slow + 1] == Mnemonic::StrX);
    CHECK(registerAt(function.words[slow + 1], 0) == countdown);
    // The word is read into x16 from an allocatable register, which an ldr from the execution state (x28)
    // set before it.
    auto const flag = registerAt(function.words[*at], 5);
    CHECK(registerAt(function.words[*at], 0) == 16);
    CHECK(flag != 16);
    auto const loadsTheAddress =
        std::ranges::any_of(std::views::iota(std::size_t { 0 }, *at), [&](std::size_t index) {
            return function.rows[index] == Mnemonic::LdrX && registerAt(function.words[index], 5) == 28
                   && registerAt(function.words[index], 0) == flag;
        });
    CHECK(loadsTheAddress);
    SECTION("the entry poll too, on the stored countdown")
    {
        auto const entry = std::to_array({ Mnemonic::LdrX,
                                           Mnemonic::LdrB,
                                           Mnemonic::CbnzW,
                                           Mnemonic::LdrX,
                                           Mnemonic::CbzX,
                                           Mnemonic::SubImmediateX,
                                           Mnemonic::StrX });
        // After the Linux row's paciasp, the function's first instruction.
        CHECK(function.rows[0] == Mnemonic::Paciasp);
        CHECK(function.hasAt(1, entry));
        // In x15 (EntryCountdown), which the body takes over: the countdown is loaded into another register
        // only by the loop poll's slow path, after the stub; the entry's slow path loads it into x15 again.
        for (auto const offset: { 4, 5, 6, 7 })
            CHECK(registerAt(function.words[static_cast<std::size_t>(offset)], 0) == 15);
        auto const stepsLeft =
            isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StepsLeft).offset;
        auto loads = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, function.rows.size()))
            if (auto const word = function.words[index];
                function.rows[index] == Mnemonic::LdrX && registerAt(word, 5) == 28
                && std::size_t { (word >> 10) & 0xFFF } * 8 == stepsLeft)
                loads.push_back(registerAt(word, 0));
        CHECK(std::ranges::count(loads, 15U) == 2);
        CHECK(loads.size() == 3);
    }
}

TEST_CASE("Arm64Lowering.aBackEdgeACallCoversTestsNoFlag")
{
    // #42 item 1: in Production code a loop that calls $f on every path charges its back edge (cbz, sub #1)
    // but leaves the flag to $f's entry poll: the function's only flag test is its own entry's. Deterministic
    // code tests it at the back edge too, by the step word it subtracts.
    constexpr auto Wat = std::string_view { "(module (func $f) (func (loop $l (call $f) (br $l))))" };
    for (auto const mode: { isoline::runtime::ExecutionMode::Production, Deterministic })
    {
        auto const function = functionOf(compiled(Wat, mode), 1);
        INFO(function.text());
        CHECK(std::ranges::count(function.rows, Mnemonic::LdrB) == 1);
        // Past the entry's own cbz and sub #1.
        auto const charges = std::to_array({ Mnemonic::CbzX, Mnemonic::SubImmediateX });
        auto const entry = function.find(charges);
        REQUIRE(entry.has_value());
        auto const chargesAgain =
            std::ranges::any_of(std::views::iota(*entry + 1, function.rows.size()),
                                [&](std::size_t index) { return function.hasAt(index, charges); });
        CHECK(chargesAgain == (mode != Deterministic));
        auto const subtractsTheWord =
            function.find(std::to_array({ Mnemonic::LdrX, Mnemonic::SubsX, Mnemonic::BCond })).has_value();
        CHECK(subtractsTheWord == (mode == Deterministic));
    }
}

TEST_CASE("Arm64Lowering.allocatorMovesTakeTheirForms")
{
    // Every kind of move the allocator inserts: orr from the zero register and fmov between registers, ldr
    // and str of either file, a slot to a slot through x17, and a slot's address past the scaled offset's
    // reach in x16: an add of its upper bits, or past 16 MiB movz, movk and an add of the offset's word.
    auto const rows = allocatorMoveRows();
    CHECK(rows
          == std::vector { Mnemonic::OrrX,
                           Mnemonic::FmovD,
                           Mnemonic::LdrX,
                           Mnemonic::StrX,
                           Mnemonic::LdrD,
                           Mnemonic::StrD,
                           Mnemonic::AddImmediateX,
                           Mnemonic::MovzW,
                           Mnemonic::MovkW,
                           Mnemonic::AddExtendedX });
}

TEST_CASE("Arm64Lowering.vectorSlotToSlotMovesBothWords")
{
    // A V128's move from a slot to a slot (P5b Decision D4) carries its 16 bytes as two words through x17:
    // ldr and str of the low word, then of the high one, each at its slot's offset and 8 past it.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::RegisterClass;
    using isoline::compiler::machine::ValueWidth;
    constexpr auto From = uint32_t { 32 };
    constexpr auto To = uint32_t { 64 };
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = isoline::compiler::arm64::BufferAssembler { buffer, {}, arena };
    isoline::compiler::arm64::expandMove(
        assembler,
        Move { .from = Location::slot(RegisterClass::Float, From, ValueWidth::Vector),
               .to = Location::slot(RegisterClass::Float, To, ValueWidth::Vector) });
    auto const code = disassembled(std::as_bytes(buffer.bytes()));
    CHECK(code.rows
          == std::vector<std::optional<Mnemonic>> {
              Mnemonic::LdrX, Mnemonic::StrX, Mnemonic::LdrX, Mnemonic::StrX });
    REQUIRE(code.words.size() == 4);
    auto const offsets = std::to_array({ From, To, From + 8, To + 8 });
    for (auto const [index, word]: core::views::enumerate(code.words))
    {
        INFO(index);
        CHECK(registerAt(word, 0) == 17);
        CHECK(registerAt(word, 5) == 31);                    // sp
        CHECK(((word >> 10) & 0xFFF) * 8 == offsets[index]); // the scaled 12-bit offset
    }
}

TEST_CASE("Arm64Lowering.carryChainUnbroken")
{
    // add128 and sub128 are one flags chain each (P5b Decision D9): adds then adc, subs then sbc, with no
    // instruction that writes the flags between them. Where values live across them press the halves out of
    // their registers, only the rows the allocator's moves expand to (allocatorMoveRows(), none of which
    // writes the flags) may come between, and some do: the right value's high half, which adc or sbc alone
    // reads, is the one evicted, and is reloaded right before it. mul_wide's high half is umulh or smulh of
    // the same factors as its low half's madd.
    auto const between = allocatorMoveRows();
    struct Chain
    {
        std::string_view instruction; ///< The WebAssembly instruction.
        Mnemonic low;                 ///< The row of its low halves, which sets the carry.
        Mnemonic high;                ///< The row of its high halves, which reads it.
    };
    auto unpressedStores = std::size_t { 0 };
    for (auto const& chain: { Chain { "i64.add128", Mnemonic::AddsX, Mnemonic::AdcX },
                              Chain { "i64.sub128", Mnemonic::SubsX, Mnemonic::SbcX } })
        for (auto const live: { uint64_t { 0 }, uint64_t { 40 } })
        {
            INFO(chain.instruction << " with " << live << " values live across");
            // live values (local.get 0 xor'd with distinct constants), summed before the instruction of the
            // four parameters: each value's next use comes before the instruction, so the parameter it next
            // needs latest, local 3, read by its second row alone, is the one the allocator evicts. The high
            // half set aside, the low xor'd with the sum and down through the values, the high pushed back.
            auto wat = std::string { "(module (func (param i64 i64 i64 i64) (result i64 i64) (local i64)" };
            for ([[maybe_unused]] auto const value: std::views::iota(uint64_t { 0 }, live))
                wat += " (local i64)";
            for (auto const value: std::views::iota(uint64_t { 0 }, live))
                wat += std::format(" (local.set {} (i64.xor (local.get 0) (i64.const {})))",
                                   5 + value,
                                   (value + 1) * 0x9E37'79B9);
            for (auto const value: std::views::iota(uint64_t { 0 }, live))
                wat += std::format(" local.get {}{}", 5 + value, value == 0 ? "" : " i64.add");
            wat += std::format(" local.get 0 local.get 1 local.get 2 local.get 3 {} local.set 4{}",
                               chain.instruction,
                               live == 0 ? "" : " i64.xor");
            for (auto const value: std::views::iota(uint64_t { 0 }, live))
                wat += std::format(" local.get {} i64.xor", 5 + value);
            wat += " local.get 4))";
            auto const function = functionOf(compiled(wat), 0);
            INFO(function.text());
            auto const highs = function.positionsOf(chain.high);
            REQUIRE(highs.size() == 1);
            auto const before = std::views::reverse(std::span { function.rows }.first(highs[0]));
            auto const setter = std::ranges::find_if(before, [&](std::optional<Mnemonic> const& row) {
                return !row || !std::ranges::contains(between, *row);
            });
            REQUIRE(setter != before.end());
            CHECK(*setter == chain.low);
            // Under the pressure, the evicted high half's reload lies between the two.
            if (live != 0)
                CHECK(setter != before.begin());
            // The pressure is real: the values live across spill, past the stores the function makes anyway.
            auto const stores = function.positionsOf(Mnemonic::StrX).size();
            if (live == 0)
                unpressedStores = stores;
            else
                CHECK(stores > unpressedStores);
        }
    SECTION("mul_wide's halves read the same factors")
    {
        for (auto const& [instruction, high]: { std::pair { "i64.mul_wide_s", Mnemonic::SmulhX },
                                                std::pair { "i64.mul_wide_u", Mnemonic::UmulhX } })
        {
            INFO(instruction);
            auto const function =
                functionOf(compiled(std::format(
                               "(module (func (param i64 i64) (result i64 i64) local.get 0 local.get 1 {}))",
                               instruction)),
                           0);
            INFO(function.text());
            auto const highs = function.positionsOf(high);
            auto const lows = function.positionsOf(Mnemonic::MaddX);
            REQUIRE(highs.size() == 1);
            REQUIRE(lows.size() == 1);
            auto const product = function.words[lows[0]];
            auto const upper = function.words[highs[0]];
            CHECK(registerAt(product, 5) == registerAt(upper, 5));
            CHECK(registerAt(product, 16) == registerAt(upper, 16));
            CHECK(registerAt(product, 10) == 31); // the zero register as the addend: mul
            // Neither factor's register is the low half's, which the high half's instruction reads after.
            CHECK(registerAt(product, 0) != registerAt(product, 5));
            CHECK(registerAt(product, 0) != registerAt(product, 16));
        }
    }
}

TEST_CASE("Arm64Lowering.pollSlowPathKeepsWhatTheHostClobbers")
{
    // A poll clobbers nothing (the Safepoint convention): its slow path stores the countdown, takes 320 bytes
    // below the frame, keeps x0–x15 and the 24 Float registers AAPCS64 clobbers there in pairs around the
    // stub's call, gives the bytes back and reloads the countdown the stub left.
    auto const code = compiled("(module (func (loop $l (br $l))))");
    auto const function = functionOf(code, 0);
    INFO(function.text());
    auto save = std::vector<Mnemonic> { Mnemonic::StrX, Mnemonic::SubImmediateX };
    save.insert(save.end(), 8, Mnemonic::StpX);
    save.insert(save.end(), 12, Mnemonic::StpD);
    auto const saved = function.find(save);
    REQUIRE(saved.has_value());
    CHECK(registerAt(function.words[*saved + 1], 0) == 31);
    CHECK(((function.words[*saved + 1] >> 10) & 0xFFF) == 320);
    auto restore = std::vector<Mnemonic> {};
    restore.insert(restore.end(), 8, Mnemonic::LdpX);
    restore.insert(restore.end(), 12, Mnemonic::LdpD);
    for (auto const last: { Mnemonic::AddImmediateX, Mnemonic::LdrX, Mnemonic::B })
        restore.push_back(last);
    auto const restored = function.find(restore);
    REQUIRE(restored.has_value());
    CHECK(*restored > *saved);
    auto const give = function.words[*restored + 20];
    CHECK(registerAt(give, 0) == 31);
    CHECK(((give >> 10) & 0xFFF) == 320);
}

TEST_CASE("Arm64Lowering.trapPathsStoreTheCountdown")
{
    // A division in a loop, after the loop's poll counted down: the countdown is stored on the trap path
    // alone. The division's cbz goes to a site that stores it to StepsLeft first, and no store of it runs
    // on the path that does not trap (the entry poll stores the one it decremented, and the loop poll's slow
    // path stores it only as it calls the stub).
    using isoline::compiler::ExecutionStateField;
    auto const code = compiled(
        "(module (func (param i32 i32) (loop $l (drop (i32.div_u (local.get 0) (local.get 1))) (br $l))))");
    auto const function = functionOf(code, 0);
    INFO(function.text());
    auto const stepsLeft = isoline::compiler::layoutOf(ExecutionStateField::StepsLeft).offset;
    auto const storesTheCountdown = [&](std::size_t index) {
        auto const word = function.words[index];
        return function.rows[index] == Mnemonic::StrX && registerAt(word, 5) == 28
               && std::size_t { (word >> 10) & 0xFFF } * 8 == stepsLeft;
    };
    auto divisions = 0;
    for (auto const index: std::views::iota(std::size_t { 0 }, function.rows.size()))
    {
        if (function.rows[index] != Mnemonic::CbzW)
            continue;
        ++divisions;
        // cbz's imm19, in words, from itself.
        auto const offset = static_cast<int32_t>(function.words[index] << 8) >> 13;
        auto const site = static_cast<std::size_t>(static_cast<int64_t>(index) + offset);
        REQUIRE(site < function.rows.size());
        CHECK(storesTheCountdown(site));
        // The countdown the site stores is the one the loop's poll subtracts the step word from.
        auto const poll = function.find(std::to_array({ Mnemonic::LdrX, Mnemonic::SubsX, Mnemonic::BCond }));
        REQUIRE(poll.has_value());
        CHECK(registerAt(function.words[site], 0) == registerAt(function.words[*poll + 1], 0));
    }
    CHECK(divisions == 1);
    // Stored by the entry poll, on the trap path and on the loop poll's slow path only.
    auto const stores =
        std::ranges::count_if(std::views::iota(std::size_t { 0 }, function.rows.size()), storesTheCountdown);
    CHECK(stores == 3);
}

TEST_CASE("Arm64Lowering.storesOfZeroUseTheZeroRegister")
{
    // An integer zero is stored from wzr or xzr, at every width: no register is set to 0 for it.
    auto const code =
        compiled("(module (memory 1) (func (param i32)"
                 " (i32.store (local.get 0) (i32.const 0)) (i64.store offset=8 (local.get 0) (i64.const 0))"
                 " (i32.store8 offset=16 (local.get 0) (i32.const 0))"
                 " (i64.store16 offset=18 (local.get 0) (i64.const 0))))");
    auto const function = functionOf(code, 0);
    INFO(function.text());
    auto const stores = std::to_array({ Mnemonic::SturW, Mnemonic::SturX, Mnemonic::SturB, Mnemonic::SturH });
    for (auto const store: stores)
    {
        CAPTURE(store);
        auto const at = std::ranges::find(function.rows, std::optional<Mnemonic> { store });
        REQUIRE(at != function.rows.end());
        CHECK(registerAt(function.words[static_cast<std::size_t>(at - function.rows.begin())], 0) == 31);
    }
    // No constant of 0 is synthesized in the body, up to its ret (the entry poll's slow path after it passes
    // its site, 0, to the stub).
    auto const ret = std::ranges::find(function.rows, std::optional<Mnemonic> { Mnemonic::Ret });
    REQUIRE(ret != function.rows.end());
    for (auto const index:
         std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(ret - function.rows.begin())))
        if (function.rows[index] == Mnemonic::MovzW || function.rows[index] == Mnemonic::MovzX)
            CHECK(((function.words[index] >> 5) & 0xFFFF) != 0);
}

namespace
{
/// A module whose function 0 calls: its frame is charged, not only checked.
constexpr auto CallingModule = std::string_view { "(module (func (param i32) (result i32) (call 1 (local.get "
                                                  "0))) (func (param i32) (result i32) (local.get 0)))" };

/// A module of one function whose loop polls at its back edge: its frame is charged, not only checked.
constexpr auto PollingModule = std::string_view {
    "(module (func (param i32) (result i32) (loop (br_if 0 (local.get 0))) (local.get 0)))"
};
} // namespace

TEST_CASE("Arm64Lowering.leafChecksItsFrameWithoutCharging")
{
    // A function that runs no other code while its frame lives (FrameAccounting::CheckedOnly) checks the two
    // counts where a charge would trap, and stores nothing: no stp at entry, no release before its ret. The
    // call depth left is tested for 0 (cbz w17) rather than charged, the stack values by b.lo, both into the
    // one CallStackExhausted trap. Its caller charges and releases.
    auto const code = compiled(CallingModule);
    auto const leaf = functionOf(code, 1);
    INFO(leaf.text());
    auto const check =
        std::to_array({ Mnemonic::LdpX, Mnemonic::CbzW, Mnemonic::SubsImmediateX, Mnemonic::BCond });
    auto const checked = leaf.find(check);
    REQUIRE(checked.has_value());
    CHECK(leaf.rows[*checked + check.size()] != std::optional<Mnemonic> { Mnemonic::StpX });
    CHECK(registerAt(leaf.words[*checked + 1], 0) == 17);
    CHECK((leaf.words[*checked + 3] & 0xFU) == 3U); // lo
    // imm19, in words, from each branch: the same trap.
    auto const targetOf = [&](std::size_t position) {
        return static_cast<std::ptrdiff_t>(position)
               + (static_cast<int32_t>(leaf.words[position] << 8) >> 13);
    };
    CHECK(targetOf(*checked + 1) == targetOf(*checked + 3));
    auto const release =
        std::to_array({ Mnemonic::LdpX, Mnemonic::AddImmediateW, Mnemonic::AddImmediateX, Mnemonic::StpX });
    CHECK_FALSE(leaf.find(release).has_value());
    auto const caller = functionOf(code, 0);
    INFO(caller.text());
    CHECK(caller
              .find(std::to_array({ Mnemonic::LdpX,
                                    Mnemonic::SubsImmediateW,
                                    Mnemonic::BCond,
                                    Mnemonic::SubsImmediateX,
                                    Mnemonic::BCond,
                                    Mnemonic::StpX }))
              .has_value());
    CHECK(caller.find(release).has_value());
}

TEST_CASE("Arm64Lowering.enterFrameChecksBeforeAllocating")
{
    // The entry in the reference's order: the FunctionEntry poll, the call depth, the stack values, the
    // native stack; only then does sp move (the frame record's pre-indexed stp). Every check traps by b.lo.
    // The two counts are one pair of words: one ldp, each charged, one stp. The function calls, so its frame
    // is charged (FrameAccounting::Charged).
    auto const code = compiled(CallingModule);
    auto const function = functionOf(code, 0);
    INFO(function.text());
    auto const push = function.positionsOf(Mnemonic::StpXPreIndex);
    REQUIRE_FALSE(push.empty());
    auto const charge = std::to_array({ Mnemonic::LdpX,
                                        Mnemonic::SubsImmediateW,
                                        Mnemonic::BCond,
                                        Mnemonic::SubsImmediateX,
                                        Mnemonic::BCond,
                                        Mnemonic::StpX });
    auto const charged = function.find(charge);
    REQUIRE(charged.has_value());
    // At the execution state (x28): the stack values into x16, the call depth into x17, by one word each.
    for (auto const position: { *charged, *charged + 5 })
    {
        auto const word = function.words[position];
        CHECK(registerAt(word, 5) == 28);
        CHECK(registerAt(word, 0) == 16);
        CHECK(registerAt(word, 10) == 17);
        CHECK(std::size_t { (word >> 15) & 0x7F } * 8
              == isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StackValuesLeft).offset);
    }
    CHECK(registerAt(function.words[*charged + 1], 0) == 17);
    CHECK(registerAt(function.words[*charged + 3], 0) == 16);
    // The native check: x16 = floor + frame, the floor being the limit with the reserve folded in, by an add
    // immediate of the frame's bytes; then sp compared with x16 itself (cmp sp, x16), no copy of sp; lo
    // traps. The sum cannot wrap, so no borrow is tested.
    auto const start = *charged + charge.size();
    auto const check =
        std::to_array({ Mnemonic::LdrX, Mnemonic::AddImmediateX, Mnemonic::CmpStackX, Mnemonic::BCond });
    CHECK(function.hasAt(start, check));
    CHECK(start + check.size() == push.front());
    CHECK(registerAt(function.words[start], 5) == 28); // the floor is the execution state's
    CHECK(std::size_t { (function.words[start] >> 10) & 0xFFF } * 8
          == isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::NativeStackFloor).offset);
    CHECK(registerAt(function.words[start + 2], 16) == 16); // sp against x16
    // The frame's bytes alone, a multiple of 16, unshifted.
    auto const added = (function.words[start + 1] >> 10) & 0xFFF;
    CHECK(((function.words[start + 1] >> 22) & 1) == 0);
    CHECK(added < isoline::compiler::machine::StubReserveBytes);
    CHECK(added % 16 == 0);
    for (auto const position: { *charged + 2, *charged + 4, start + 3 })
        CHECK((function.words[position] & 0xF) == 3); // lo
    // Nothing before the push writes sp.
    for (auto const index: std::views::iota(std::size_t { 0 }, push.front()))
    {
        auto const row = function.rows[index];
        REQUIRE(row.has_value());
        auto const isAdd = *row == Mnemonic::AddImmediateX || *row == Mnemonic::SubImmediateX;
        if (isAdd)
            CHECK(registerAt(function.words[index], 0) != 31);
    }
    SECTION("a frame past 4 KiB is probed a page at a time")
    {
        // 600 i64 arguments: 4'736 bytes of them on the outgoing stack.
        auto params = std::string {};
        auto args = std::string {};
        for (auto const index: std::views::iota(0, 600))
        {
            params += " i64";
            args += std::format(" (i64.const {})", index);
        }
        auto const wat = std::format("(module (func $f (param{})) (func (call $f{})))", params, args);
        auto const large = compiled(wat);
        auto const caller = functionOf(large, 1);
        // The probe loop: sub sp, sp, #4096; str xzr, [sp]; subs x17, x17, #1; b.ne.
        auto const probe = std::to_array(
            { Mnemonic::SubImmediateX, Mnemonic::StrX, Mnemonic::SubsImmediateX, Mnemonic::BCond });
        auto const probing = caller.find(probe);
        REQUIRE(probing.has_value());
        CHECK(((caller.words[*probing] >> 10) & 0xFFF) == 1); // #1, lsl #12: one page
        CHECK(registerAt(caller.words[*probing + 1], 0) == 31);
        CHECK(*probing > caller.positionsOf(Mnemonic::StpXPreIndex).front());
    }
}

TEST_CASE("Arm64Lowering.switchTableClampsTheIndex")
{
    // Review Focus 3: the index is clamped to the fallback's entry (cmp, csel lo) and, under
    // SpectreGuard::Enabled with SpeculationBarrier::AfterClamp, csdb follows, before the table's entry is
    // loaded (ruling 2026-12-12: none by default); the table holds count + 1 entries, directly after the br.
    constexpr auto Switch = std::string_view { R"((module (func (param i32) (result i32)
  (block (block (block (br_table 0 1 2 (local.get 0))) (return (i32.const 10))) (return (i32.const 11)))
  (i32.const 12)))
)" };
    auto const barrier = GENERATE(SpeculationBarrier::None, SpeculationBarrier::AfterClamp);
    for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
    {
        INFO("spectre " << int { std::to_underlying(spectre) } << " barrier "
                        << int { std::to_underlying(barrier) });
        auto const code = compiled(Switch, Deterministic, spectre, barrier);
        auto const function = functionOf(code, 0);
        INFO(function.text());
        auto const fenced = spectre == SpectreGuard::Enabled && barrier == SpeculationBarrier::AfterClamp;
        auto const dispatch =
            fenced ? std::vector { Mnemonic::SubsW,         Mnemonic::CselW, Mnemonic::Csdb, Mnemonic::Adr,
                                   Mnemonic::LdrswRegister, Mnemonic::AddX,  Mnemonic::Br }
                   : std::vector { Mnemonic::SubsW,         Mnemonic::CselW, Mnemonic::Adr,
                                   Mnemonic::LdrswRegister, Mnemonic::AddX,  Mnemonic::Br };
        auto const at = function.find(dispatch);
        REQUIRE(at.has_value());
        CHECK(function.positionsOf(Mnemonic::Csdb).empty() == !fenced);
        // csel w16, wIndex, w17, lo: the index below the count, else the count.
        auto const select = function.words[*at + 1];
        CHECK(((select >> 12) & 0xF) == 3);
        CHECK(registerAt(select, 16) == 17);
        auto const compare = function.words[*at];
        CHECK(registerAt(compare, 16) == 17);
        CHECK(registerAt(select, 5) == registerAt(compare, 5));
        // The table: count + 1 (here 3) word offsets after the br, each to a block of the function.
        auto const table = *at + dispatch.size();
        auto const adr = function.words[*at + dispatch.size() - 4];
        CHECK((((adr >> 5) & 0x7FFFF) * 4) + ((adr >> 29) & 3) == 16);
        for (auto const entry: std::views::iota(table, table + 3))
        {
            auto const offset = std::bit_cast<int32_t>(function.words[entry]);
            auto const target = (static_cast<int64_t>(table) * 4) + offset;
            CHECK(target > 0);
            CHECK(target < static_cast<int64_t>(function.words.size()) * 4);
            CHECK(target % 4 == 0);
        }
    }
}

TEST_CASE("Arm64Lowering.stubStatusTestsTheFullWord")
{
    // After every blr to a stub, its status is tested whole: cbnz of a W register (the uint32_t), never a
    // byte or a bit.
    auto const code = compiled(R"((module (memory 1)
  (func (param i32) (result i32) (memory.grow (local.get 0)))
  (func (loop $l (br $l))))
)");
    for (auto const codeIndex: { 0U, 1U })
    {
        auto const function = functionOf(code, codeIndex);
        INFO(function.text());
        auto const calls = function.positionsOf(Mnemonic::Blr);
        REQUIRE_FALSE(calls.empty());
        for (auto const call: calls)
        {
            auto const next = std::ranges::find_if(
                std::views::iota(call + 1, function.rows.size()), [&](std::size_t index) {
                    auto const row = function.rows[index];
                    return row == Mnemonic::CbnzW || row == Mnemonic::CbnzX || row == Mnemonic::CbzW
                           || row == Mnemonic::Tbz || row == Mnemonic::Tbnz || row == Mnemonic::LdrB
                           || row == Mnemonic::AndsImmediateW;
                });
            REQUIRE(next != std::views::iota(call + 1, function.rows.size()).end());
            CHECK(function.rows[*next] == Mnemonic::CbnzW);
            // The status is the host's first result register.
            CHECK(registerAt(function.words[*next], 0) == 0);
        }
    }
}

TEST_CASE("Arm64Trampoline.entryContextSynchronizes")
{
    // The isb, the context-synchronizing event after acquiring code (P5 amendment F5), comes before the first
    // branch into generated code: the blr of the adapter. Only the Linux row's call-target placement
    // (paciasp, Arm64Hardening.*) precedes it.
    auto const code = compiled("(module (func))");
    auto const trampoline = trampolineOf(code);
    INFO(trampoline.text());
    auto const isb = trampoline.positionsOf(Mnemonic::Isb);
    auto const calls = trampoline.positionsOf(Mnemonic::Blr);
    REQUIRE(isb.size() == 1);
    REQUIRE(calls.size() == 1);
    REQUIRE(trampoline.rows.size() > 2);
    CHECK(trampoline.rows[0] == Mnemonic::Paciasp);
    CHECK(isb.front() == 1);
    CHECK(isb.front() < calls.front());
    CHECK(registerAt(trampoline.words[calls.front()], 5) == 2); // blr x2
    // The frame record, then x19–x28 and d8–d15 in pairs, before the pinned registers are set.
    CHECK(trampoline.rows[2] == Mnemonic::StpXPreIndex);
    CHECK(trampoline.positionsOf(Mnemonic::StpX).size() == 5);
    CHECK(trampoline.positionsOf(Mnemonic::StpD).size() == 4);
}

TEST_CASE("Arm64Trampoline.trapExitRestoresByShape")
{
    // Offline, the trap exit's exact steps: sp back to the entry's (ldr x16, [x28, #entryStackPointer];
    // mov sp, x16), the GCS row's unwind (ShadowStack.arm64TrampolineEmitsTheRow), the Pending status into
    // w0, then a b to the restores both ways out share: the shadow-stack slot released (add sp, sp, #16), 5
    // ldp x (x19–x28) and 4 ldp d (d8–d15), the frame record, the Linux row's autiasp, ret.
    auto const code = compiled("(module (func))");
    auto const trampoline = trampolineOf(code);
    INFO(trampoline.text());
    auto const returns = trampoline.positionsOf(Mnemonic::Ret);
    REQUIRE(returns.size() == 1);
    REQUIRE(trampoline.rows.back() == Mnemonic::B);
    auto const jump = trampoline.words.size() - 1;
    auto const displacement = static_cast<int32_t>(trampoline.words[jump] << 6) >> 6; // imm26, in words
    auto const restore = static_cast<std::size_t>(static_cast<int64_t>(jump) + displacement);
    REQUIRE(restore < returns.front());
    auto restores = std::vector<std::optional<Mnemonic>> {};
    for (auto const index: std::views::iota(restore, returns.front() + 1))
        restores.push_back(trampoline.rows[index]);
    auto expected = std::vector<std::optional<Mnemonic>> { Mnemonic::AddImmediateX };
    expected.insert(expected.end(), 5, Mnemonic::LdpX);
    expected.insert(expected.end(), 4, Mnemonic::LdpD);
    expected.emplace_back(Mnemonic::LdpXPostIndex);
    expected.emplace_back(Mnemonic::Autiasp);
    expected.emplace_back(Mnemonic::Ret);
    CHECK(restores == expected);
    // The exit itself, after the ret.
    auto const exit = returns.front() + 1;
    REQUIRE(exit + 3 <= jump);
    CHECK(trampoline.rows[exit] == Mnemonic::LdrX);
    CHECK(registerAt(trampoline.words[exit], 5) == 28);
    CHECK(trampoline.rows[exit + 1] == Mnemonic::AddImmediateX); // mov sp, x16
    CHECK(registerAt(trampoline.words[exit + 1], 0) == 31);
    CHECK(registerAt(trampoline.words[exit + 1], 5) == 16);
    auto const unwindWords =
        isoline::compiler::machine::shadowStackRow(isoline::compiler::machine::Architecture::Arm64)
            .unwindCode.size()
        / 4;
    REQUIRE(exit + 2 + unwindWords < jump);
    for (auto const index: std::views::iota(exit + 2 + unwindWords, jump))
        CHECK(registerAt(trampoline.words[index], 0) == 0); // the status, into w0
}

namespace
{

/// The save area of @p function: what its prologue's stp x29, x30, [sp, #-N]! pushes (N).
[[nodiscard]] int64_t saveAreaOf(Disassembly const& function)
{
    auto const push = function.positionsOf(Mnemonic::StpXPreIndex);
    REQUIRE_FALSE(push.empty());
    auto const frame = function.words[push.front()];
    auto const preIndex = static_cast<int32_t>(frame << 10) >> 25; // imm7, scaled by 8
    return int64_t { -preIndex } * 8;
}

/// The largest save area of a function without a context slot: the frame record and every callee-saved
/// register the allocator may use, x19–x26 and d8–d15, one word each.
constexpr auto MaximalSlotlessSaveArea = int64_t { 16 + (16 * 8) };

/// The largest save area: MaximalSlotlessSaveArea and the context slot (P5b Decision D7), the area rounded to
/// 16 as a whole; what a function with a call with exception edges (which saves every callee-saved register)
/// in a module with a try_table (which keeps the slot) reaches.
constexpr auto MaximalSaveArea = int64_t { 16 + (((16 * 8) + 8 + 15) / 16 * 16) };

} // namespace

TEST_CASE("Arm64Frame.overheadWithinTheRule")
{
    // The frame rule's overhead holds the largest real prologue: the frame record, every callee-saved
    // register the allocator may use (x19–x26, d8–d15), the alignment; sp stays 16-aligned (frameShapeOf()
    // Requires both). The pressure function reaches the maximal 144 bytes without a context slot, 160 with
    // one (a function of exception handling's spec binaries); every function of the committed
    // spec binaries that compiles for arm64 stays within it. And the entry's path before its frame fits the
    // stub reserve beside a stub's budget.
    static_assert(MaximalSaveArea
                  <= static_cast<int64_t>(isoline::compiler::arm64::FrameRuleRow.frameOverhead) - 15);
    SECTION("the pressure function saves every callee-saved register")
    {
        // Ten i64 values and the eight f64 parameters live across a call, all read after it.
        constexpr auto Pressure = std::string_view { R"((module
  (func $g)
  (func (param i64 f64 f64 f64 f64 f64 f64 f64 f64) (result i64)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (local.set 9 (i64.add (local.get 0) (i64.const 1))) (local.set 10 (i64.add (local.get 9) (i64.const 2)))
    (local.set 11 (i64.add (local.get 10) (i64.const 3))) (local.set 12 (i64.add (local.get 11) (i64.const 4)))
    (local.set 13 (i64.add (local.get 12) (i64.const 5))) (local.set 14 (i64.add (local.get 13) (i64.const 6)))
    (local.set 15 (i64.add (local.get 14) (i64.const 7))) (local.set 16 (i64.add (local.get 15) (i64.const 8)))
    (local.set 17 (i64.add (local.get 16) (i64.const 9))) (local.set 18 (i64.add (local.get 17) (i64.const 10)))
    (call $g)
    (i64.add (i64.extend_i32_u (i32.add (i32.add (i32.add (f64.lt (local.get 1) (f64.const 0))
                                                          (f64.lt (local.get 2) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 3) (f64.const 0))
                                                          (f64.lt (local.get 4) (f64.const 0))))
                                        (i32.add (i32.add (f64.lt (local.get 5) (f64.const 0))
                                                          (f64.lt (local.get 6) (f64.const 0)))
                                                 (i32.add (f64.lt (local.get 7) (f64.const 0))
                                                          (f64.lt (local.get 8) (f64.const 0))))))
    (i64.add (local.get 9) (i64.add (local.get 10) (i64.add (local.get 11) (i64.add (local.get 12)
      (i64.add (local.get 13) (i64.add (local.get 14) (i64.add (local.get 15) (i64.add (local.get 16)
      (i64.add (local.get 17) (local.get 18)))))))))))))
)" };
        auto const function = functionOf(compiled(Pressure), 1);
        INFO(function.text());
        CHECK(saveAreaOf(function) == MaximalSlotlessSaveArea);
        // Every save is a pair between the push and the body's allocation: eight of them.
        CHECK(function.positionsOf(Mnemonic::StpX).size() + function.positionsOf(Mnemonic::StpD).size() >= 8);
    }
    SECTION("no function of the spec binaries saves more")
    {
        auto binaries = std::vector<std::filesystem::path> {};
        for (auto const& entry: std::filesystem::recursive_directory_iterator {
                 std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec" })
            if (entry.is_regular_file() && entry.path().extension() == ".wasm")
                binaries.push_back(entry.path());
        std::ranges::sort(binaries);
        auto config = configFor(Architecture::Arm64, Deterministic, {});
        config.target.abi = isoline::compiler::machine::OperatingSystemAbi::SystemV;
        auto functions = std::size_t { 0 };
        auto largest = int64_t { 0 };
        for (auto const& path: binaries)
        {
            auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
            REQUIRE(bytes.has_value());
            auto const loaded = isoline::validate::ValidatedModule::load(std::as_bytes(std::span { *bytes }),
                                                                         isoline::FeatureSet::all(),
                                                                         isoline::binary::DecodeLimits {});
            if (!loaded)
                continue;
            auto const code = compileModule(**loaded, config); // refused where a pending row is needed
            if (!code)
                continue;
            auto const& compiledCode = (*code)->compiled();
            for (auto const index: std::views::iota(std::size_t { 0 }, compiledCode.functionOffsets.size()))
            {
                auto const saveArea = saveAreaOf(functionOf(compiledCode, static_cast<uint32_t>(index)));
                INFO(path.string() << ": function " << index);
                CHECK(saveArea % 16 == 0);
                CHECK(saveArea <= MaximalSaveArea);
                largest = std::max(largest, saveArea);
                ++functions;
            }
        }
        INFO(functions << " functions");
        CHECK(functions > 1'000);
        CHECK(largest > 16);
    }
    using isoline::compiler::machine::WideValues;
    for (auto const wide: { WideValues::No, WideValues::Yes })
    {
        INFO("wide " << std::to_underlying(wide));
        CHECK(isoline::compiler::arm64::entryPathBytes(wide)
                  + isoline::compiler::machine::stubStackBudgetBytes(Architecture::Arm64)
              <= isoline::compiler::machine::StubReserveBytes);
        CHECK(isoline::compiler::arm64::entryPathBytes(wide) <= 2'560);
        CHECK(isoline::compiler::arm64::entryPathBytes(wide) % 16 == 0);
        CHECK(isoline::compiler::arm64::pollPathBytes(wide)
                  + isoline::compiler::machine::stubStackBudgetBytes(Architecture::Arm64)
              <= isoline::compiler::machine::StubReserveBytes);
    }
    // The entry path keeps x0–x8 and the frame record in words, v0–v7 in words, or as q in a function of
    // vectors (#210's review, S2).
    CHECK(isoline::compiler::arm64::entryPathBytes(WideValues::No) == 160);
    CHECK(isoline::compiler::arm64::entryPathBytes(WideValues::Yes) == 96 + 128);
    // A poll's slow path below the frame: a word per register the host call clobbers (x0–x15, v0–v7 and
    // v16–v31), with the stub's own stack within the reserve; in a function of vectors every Float register
    // as a q, v8–v15 too, whose upper halves the host call clobbers (S1).
    auto memory = std::pmr::monotonic_buffer_resource {};
    CHECK(isoline::compiler::arm64::pollKeptRegisters(memory, WideValues::No).size() == 40);
    CHECK(isoline::compiler::arm64::pollPathBytes(WideValues::No) == 320);
    CHECK(isoline::compiler::arm64::pollKeptRegisters(memory, WideValues::Yes).size() == 48);
    CHECK(isoline::compiler::arm64::pollPathBytes(WideValues::Yes) == 128 + 512);
}

TEST_CASE("Arm64Frame.oddSaveInsideTheSaveArea")
{
    // Seven callee-saved registers: three pairs and one alone, all stored inside the pushed area (16 + 8 × 7,
    // padded to 80) before the body's sub, relative to sp: the one contiguous prologue P7's unwind
    // descriptions take (Windows .xdata among them).
    auto locals = std::string {};
    auto sets = std::string {};
    auto sum = std::string { "(local.get 1)" };
    for (auto const index: std::views::iota(1, 8))
    {
        locals += " i64";
        sets += std::format(" (local.set {} (i64.add (local.get 0) (i64.const {})))", index, index);
        if (index > 1)
            sum = std::format("(i64.add {} (local.get {}))", sum, index);
    }
    auto const wat =
        std::format("(module (func $g (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64))"
                    " (func (param i64) (result i64) (local{}){}"
                    " (call $g (i64.const 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4)"
                    "  (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9)) {}))",
                    locals,
                    sets,
                    sum);
    auto const function = functionOf(compiled(wat), 1);
    INFO(function.text());
    CHECK(saveAreaOf(function) == 80);
    auto const push = function.positionsOf(Mnemonic::StpXPreIndex).front();
    // The saves follow the push, then mov x29, sp and the body's sub (the call's two stack arguments give
    // the body an outgoing area).
    auto const isSave = [](std::optional<Mnemonic> row) {
        return row == Mnemonic::StpX || row == Mnemonic::StpD || row == Mnemonic::StrX
               || row == Mnemonic::StrD;
    };
    auto saves = std::vector<std::optional<Mnemonic>> {};
    auto last = push;
    for (auto const index: std::views::iota(push + 1, function.rows.size()))
    {
        if (!isSave(function.rows[index]))
            break;
        saves.push_back(function.rows[index]);
        CHECK(registerAt(function.words[index], 5) == 31); // [sp, #…]
        last = index;
    }
    CHECK(saves
          == std::vector<std::optional<Mnemonic>> {
              Mnemonic::StpX, Mnemonic::StpX, Mnemonic::StpX, Mnemonic::StrX });
    CHECK(((function.words[last] >> 10) & 0xFFF) * 8 == 64);   // the seventh, at [sp, #64]
    CHECK(function.rows[last + 1] == Mnemonic::AddImmediateX); // mov x29, sp
    CHECK(function.positionsOf(Mnemonic::SturX).empty());
}

TEST_CASE("Arm64Lowering.lowersEveryValueShapeOfACall")
{
    // What the executed suites leave to other hosts' coverage, lowered here on every host: Ref and float
    // values through a direct call, a host import and the entry adapter, with arguments and results past
    // their registers; a jump table whose targets repeat; a result area past the 12-bit reach of an add.
    auto const sameTypes = [](std::string_view type, int count) {
        auto types = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, count))
            types += std::format(" {}", type);
        return types;
    };
    auto const repeated = [](std::string_view value, int count) {
        auto values = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, count))
            values += std::format(" ({})", value);
        return values;
    };
    SECTION("Ref and float values past their registers")
    {
        auto const wat =
            std::format("(module (import \"host\" \"h\" (func $h (param externref{0}{1})"
                        " (result externref i64 f64 i64 i64 i64 f64 f64 f64)))"
                        " (func $g (param externref f64 f64) (result externref f64 f64)"
                        "  (local.get 0) (local.get 2) (local.get 1))"
                        " (func (param externref f64) (result externref i64 f64 i64 i64 i64 f64 f64 f64)"
                        "  (call $g (local.get 0) (local.get 1) (local.get 1)) (drop) (drop) (drop)"
                        "  (call $h (local.get 0){2}{3})))",
                        sameTypes("i64", 9),
                        sameTypes("f64", 9),
                        repeated("i64.const 1", 9),
                        repeated("local.get 1", 9));
        auto const code = compiled(wat);
        CHECK(code.functionOffsets.size() == 2);
        CHECK_FALSE(functionOf(code, 1).positionsOf(Mnemonic::Blr).empty());
    }
    SECTION("a jump table whose targets repeat")
    {
        auto const code = compiled(R"((module (func (param i32) (result i32)
  (block (block (br_table 0 1 0 1 (local.get 0))) (return (i32.const 1))) (i32.const 2)))
)");
        CHECK_FALSE(functionOf(code, 0).positionsOf(Mnemonic::Br).empty());
    }
    SECTION("a result area past an add's 12-bit reach")
    {
        // 600 i64 arguments on the outgoing stack (4'720 bytes past x0–x7), then the results' area.
        auto const wat = std::format("(module (func $callee (param{0}) (result i64 i64 i64 i64)"
                                     "  (local.get 0) (local.get 1) (local.get 2) (local.get 3))"
                                     " (func (result i64 i64 i64 i64) (call $callee{1})))",
                                     sameTypes("i64", 600),
                                     repeated("i64.const 7", 600));
        auto const function = functionOf(compiled(wat), 1);
        INFO(function.text());
        // add x?, sp, #hi, lsl #12: the high part of the result area's address.
        auto const adds = function.positionsOf(Mnemonic::AddImmediateX);
        CHECK(std::ranges::any_of(adds, [&](std::size_t at) {
            auto const word = function.words[at];
            return ((word >> 22) & 1) == 1 && registerAt(word, 5) == 31;
        }));
    }
}

namespace
{

/// The function of `(func (param i32) (result i32) (local.get 0))` selected for @p options, allocated for
/// a frame cost of @p cost, its frame made @p frameBytes where given, and encoded.
[[nodiscard]] Disassembly encodedOf(
    isoline::compiler::arm64::testing::SelectionOptions options,
    uint64_t cost,
    std::optional<uint64_t> frameBytes,
    std::string_view wat = "(module (func (param i32) (result i32) (local.get 0)))")
{
    options.translation.mode = Deterministic;
    auto selected =
        isoline::compiler::arm64::testing::selectOf(isoline::compiler::arm64::testing::bytesOf(wat), options);
    auto const target = isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(isoline::compiler::machine::CpuFeatures {}));
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto allocationArena = isoline::compiler::testing::AllocationArena { selected->translated->memory };
    auto frame = allocator.allocate(*selected->function,
                                    target,
                                    cost,
                                    isoline::compiler::arm64::testing::neverInterrupted,
                                    *allocationArena);
    REQUIRE(frame.has_value());
    if (frameBytes)
    {
        REQUIRE(frame->totalBytes <= *frameBytes);
        frame->totalBytes = *frameBytes;
    }
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const labels = std::array { buffer.createLabel(), buffer.createLabel() };
    REQUIRE(target
                .encode(*selected->function,
                        *frame,
                        isoline::compiler::machine::ModuleLabels { .functions = std::span { labels }.first(1),
                                                                   .trapExit = labels[1] },
                        buffer,
                        isoline::compiler::arm64::testing::neverInterrupted)
                .has_value());
    auto encoded = disassembled(std::as_bytes(buffer.bytes()));
    encoded.unwind.assign(buffer.unwindRecords().begin(), buffer.unwindRecords().end());
    return encoded;
}

/// The same function encoded with its charges given @p cost after translation and its frame @p frameBytes
/// after allocation, where given: sizes no function a test can afford to compile reaches, or whose
/// alignment the allocator decides rather than the test.
[[nodiscard]] Disassembly encodedWithFrame(
    uint64_t cost,
    std::optional<uint64_t> frameBytes,
    std::string_view wat = "(module (func (param i32) (result i32) (local.get 0)))")
{
    return encodedOf(
        isoline::compiler::arm64::testing::SelectionOptions {
            .frame = isoline::compiler::arm64::testing::FrameRewrite::None,
            .rewrite =
                [cost](isoline::compiler::intermediate::Function& function) {
                    auto builder = isoline::compiler::intermediate::Builder { function };
                    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                    {
                        auto const operation = function.instruction(index).operation;
                        if (operation == isoline::compiler::intermediate::Operation::EnterFrame
                            || operation == isoline::compiler::intermediate::Operation::LeaveFrame)
                            builder.replaceImmediates(index, std::array { cost });
                    }
                },
        },
        cost,
        frameBytes,
        wat);
}

} // namespace

TEST_CASE("Arm64Lowering.aDispatchedTailCallWithoutTailEntriesEntersTheRowsCode")
{
    // Where no tail entry can take this frame's release (a lowering outside a module's compile, whose labels
    // name none), or none is left pending, a return_call_indirect enters through its row's code, never its
    // tailCode: a pending release is given back here first, as D7's leaveFrame would have (one stp more of
    // the two counts), and a frame whose leaveFrame is gone gives nothing back.
    using isoline::compiler::FunctionDispatchField;
    using isoline::compiler::intermediate::Function;
    using isoline::compiler::intermediate::Operation;
    static constexpr auto Wat = std::string_view {
        "(module (type $t (func (param i32) (result i32))) (table 1 funcref) (func (type $t)"
        " (return_call_indirect (type $t) (local.get 0) (i32.const 0))))"
    };
    auto const encodedWith = [](void (*rewrite)(Function&)) {
        return encodedOf(
            isoline::compiler::arm64::testing::SelectionOptions {
                .frame = isoline::compiler::arm64::testing::FrameRewrite::None, .rewrite = rewrite },
            1,
            std::nullopt,
            Wat);
    };
    auto const pending = encodedWith([](Function&) {});
    auto const released = encodedWith([](Function& function) {
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            if (function.instruction(index).operation == Operation::LeaveFrame)
                function.remove(index);
    });
    // ldr x11, [x9, #field]: the row's field into the tail call's target.
    auto const loadsOf = [](Disassembly const& code, FunctionDispatchField field) {
        auto const word = uint32_t { 0xF940'0000U }
                          | static_cast<uint32_t>(isoline::compiler::layoutOf(field).offset / 8) << 10
                          | 9U << 5 | 11U;
        return std::ranges::count(code.words, word);
    };
    for (auto const* const code: { &pending, &released })
    {
        INFO(code->text());
        CHECK(loadsOf(*code, FunctionDispatchField::Code) == 1);
        CHECK(loadsOf(*code, FunctionDispatchField::TailCode) == 0);
    }
    CHECK(pending.positionsOf(Mnemonic::StpX).size() == released.positionsOf(Mnemonic::StpX).size() + 1);
}

TEST_CASE("Arm64Frame.allocatesPastTwentyFourBits")
{
    // A frame's body past 16 MiB is past what two sub immediates reach (12 bits, shifted by 12, and 12 more):
    // after the probe loop, which leaves x16 at the last page it touched, the rest goes below x16 and sp
    // moves there at once, the instruction the one AllocateStack record names (alloc_l on Windows). The body
    // below it still takes the two subs. A caller's stack argument past 16 MiB above sp is reached through
    // its offset in w16: movz, movk, add x16, sp, w16, uxtw. The function takes 40 i64 parameters, so that
    // its last ones are on the stack.
    auto parameters = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 40))
        parameters += " i64";
    auto const wat = std::format("(module (func (param{}) (result i64) (local.get 39)))", parameters);
    auto const allocationsOf = [](Disassembly const& function) {
        auto sizes = std::vector<uint32_t> {};
        for (auto const& record: function.unwind)
            if (record.operation == isoline::compiler::UnwindOperation::AllocateStack)
                sizes.push_back(record.size);
        return sizes;
    };
    // The frame's own moves of sp: not the return's pop of the 32 stack arguments right before its ret
    // (StackArgumentCleanup::Callee).
    auto const movesOfStackPointer = [](Disassembly const& function) {
        auto words = std::vector<uint32_t> {};
        auto const returns = function.positionsOf(Mnemonic::Ret);
        for (auto const mnemonic: { Mnemonic::SubImmediateX, Mnemonic::AddImmediateX })
            for (auto const at: function.positionsOf(mnemonic))
                if (registerAt(function.words[at], 0) == 31 && registerAt(function.words[at], 5) != 29
                    && !std::ranges::contains(returns, at + 1))
                    words.push_back(function.words[at]);
        return words;
    };

    SECTION("the largest body two subs reach")
    {
        auto const function = encodedWithFrame(1, uint64_t { 1 } << 24, wat);
        INFO(function.text());
        auto const allocations = allocationsOf(function);
        REQUIRE(allocations.size() == 2);
        CHECK(allocations[0] + allocations[1] < (uint32_t { 1 } << 24));
        CHECK(movesOfStackPointer(function).size() == 2); // sub sp, sp, #hi, lsl #12; sub sp, sp, #lo
    }

    SECTION("a body of 16 MiB and more")
    {
        constexpr auto FrameBytes = (uint64_t { 1 } << 24) + 16;
        auto const function = encodedWithFrame(1, FrameBytes, wat);
        INFO(function.text());
        auto const allocations = allocationsOf(function);
        REQUIRE(allocations.size() == 1);
        CHECK(allocations[0] >= (uint32_t { 1 } << 24));
        CHECK(allocations[0] < FrameBytes);
        // sp moves once, by add sp, x16, #0, after the probe loop's b.ne.
        auto const moves = movesOfStackPointer(function);
        REQUIRE(moves.size() == 1);
        CHECK(registerAt(moves[0], 5) == 16);
        CHECK(((moves[0] >> 10) & 0xFFF) == 0);
        auto const move = std::ranges::find(function.words, moves[0]);
        auto const loop = function.positionsOf(Mnemonic::BCond);
        CHECK(std::ranges::any_of(loop, [&](std::size_t at) {
            return static_cast<std::ptrdiff_t>(at) < std::distance(function.words.begin(), move);
        }));
        // The stack argument: movz w16, movk w16, lsl #16; add x16, sp, w16, uxtw; ldr [x16].
        auto const reach =
            function.find(std::to_array({ Mnemonic::MovzW, Mnemonic::MovkW, Mnemonic::AddExtendedX }));
        REQUIRE(reach.has_value());
        auto const offset =
            ((function.words[*reach] >> 5) & 0xFFFF) | (((function.words[*reach + 1] >> 5) & 0xFFFF) << 16);
        CHECK(offset >= FrameBytes); // the first stack argument lies at the frame's top
        CHECK(registerAt(function.words[*reach + 2], 0) == 16);
        CHECK(registerAt(function.words[*reach + 2], 5) == 31);
        CHECK(registerAt(function.words[*reach + 2], 16) == 16);
        CHECK(((function.words[*reach + 2] >> 13) & 7) == 0b010); // uxtw
    }

    SECTION("a body past 16 MiB that is no whole number of pages")
    {
        // The rest below the last probed page: sub x16, x16, #rest, then add sp, x16, #0.
        constexpr auto FrameBytes = (uint64_t { 1 } << 24) + 16 + 32;
        auto const function = encodedWithFrame(1, FrameBytes, wat);
        INFO(function.text());
        auto const allocations = allocationsOf(function);
        REQUIRE(allocations.size() == 1);
        CHECK(allocations[0] % isoline::compiler::arm64::ProbePageBytes != 0);
        auto const moves = movesOfStackPointer(function);
        REQUIRE(moves.size() == 1);
        auto const move = static_cast<std::size_t>(
            std::distance(function.words.begin(), std::ranges::find(function.words, moves[0])));
        REQUIRE(move > 0);
        auto const rest = function.words[move - 1];
        CHECK(function.rows[move - 1] == Mnemonic::SubImmediateX);
        CHECK(registerAt(rest, 0) == 16);
        CHECK(registerAt(rest, 5) == 16);
        CHECK(((rest >> 10) & 0xFFF) == allocations[0] % isoline::compiler::arm64::ProbePageBytes);
    }
}

TEST_CASE("Arm64Frame.epilogueMovesSpOnlyOverABody")
{
    // A frame is left with sp at its body's bottom: mov sp, x29 (add sp, x29, #0) moves it back to the save
    // area, once per exit, the return's and the self tail call's alike. A frame without a body has sp there
    // already, and leaves without it: no write of sp on the way to its ret (#248's arm64 counterpart).
    constexpr auto Wat = std::string_view {
        "(module (func (param i32) (result i32)"
        " (if (local.get 0) (then (return_call 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0)))"
    };
    auto const movesFromFramePointer = [](Disassembly const& function) {
        return std::ranges::count_if(function.positionsOf(Mnemonic::AddImmediateX), [&](std::size_t at) {
            auto const word = function.words[at];
            return registerAt(word, 0) == 31 && registerAt(word, 5) == 29 && ((word >> 10U) & 0xFFFU) == 0;
        });
    };
    SECTION("a frame of the frame record alone")
    {
        auto const function = encodedWithFrame(1, 16, Wat);
        INFO(function.text());
        CHECK(function.positionsOf(Mnemonic::Ret).size() == 1);
        CHECK(movesFromFramePointer(function) == 0);
    }
    SECTION("a frame with a body")
    {
        auto const function = encodedWithFrame(1, 16 + 64, Wat);
        INFO(function.text());
        CHECK(function.positionsOf(Mnemonic::Ret).size() == 1);
        CHECK(movesFromFramePointer(function) == 2); // the return's and the tail call's
    }
}

TEST_CASE("Arm64Lowering.entryWithoutAPollHasNoSlowPath")
{
    // An entry that neither polls nor charges (withoutFrame(): IR no translation emits, which keeps the
    // FunctionEntry poll) encodes its frame alone: no flag or countdown test, so no entry slow path and no
    // pending exit after the body. The translated function, as the control, has both.
    auto const polled = encodedWithFrame(1, std::nullopt);
    INFO(polled.text());
    CHECK_FALSE(polled.positionsOf(Mnemonic::CbzX).empty());
    CHECK_FALSE(polled.positionsOf(Mnemonic::CbnzW).empty());
    auto const bare = encodedOf(
        { .frame = isoline::compiler::arm64::testing::FrameRewrite::WithoutFrame }, 0, std::nullopt);
    INFO(bare.text());
    CHECK(bare.positionsOf(Mnemonic::CbzX).empty());
    CHECK(bare.positionsOf(Mnemonic::CbnzW).empty());
    CHECK(bare.words.size() < polled.words.size());
}

TEST_CASE("Arm64Lowering.aSmallCheckedFrameHasNoNativeCheck")
{
    // A function whose frame is only checked (a leaf: no call, stub or poll but its entry's) builds a frame
    // within machine::UncheckedLeafFrameBytes without a native stack check of its own: every way into it ran
    // one that kept StubReserveBytes free. A function that calls still checks. Both modes.
    auto const floor = static_cast<uint32_t>(
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::NativeStackFloor).offset);
    auto const checks = [&](Disassembly const& function) {
        return std::ranges::any_of(function.positionsOf(Mnemonic::LdrX), [&](std::size_t at) {
            auto const word = function.words[at];
            return registerAt(word, 5) == 28 && ((word >> 10) & 0xFFF) * 8 == floor;
        });
    };
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $caller (param i32) (result i32) (call $leaf (local.get 0))))
)" };
    for (auto const mode: { Deterministic, isoline::runtime::ExecutionMode::Production })
    {
        CAPTURE(static_cast<int>(mode));
        auto const code = compiled(Wat, mode);
        auto const leaf = functionOf(code, 0);
        INFO(leaf.text());
        CHECK_FALSE(checks(leaf));
        auto const caller = functionOf(code, 1);
        INFO(caller.text());
        CHECK(checks(caller));
    }
    static_assert(isoline::compiler::machine::UncheckedLeafFrameBytes
                  < isoline::compiler::machine::StubReserveBytes);
}

TEST_CASE("Arm64Frame.aLeafKeepsNoContextSlot")
{
    // A module with a cross-instance tail call keeps each function's context (x27) in its frame's slot and
    // reloads it after every call (machine::ContextReload::AfterEveryCall), where it needs to: a function
    // that catches nothing and whose direct calls all reach functions that return with its context
    // (machine::ContextOnReturn::Kept) keeps no slot, and stores no x27: the leaf, and $middle, which calls
    // it. The function that calls one that tail-calls through the table keeps its own.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 1 funcref)
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $middle (param i32) (result i32)
    (return_call_indirect (type $t) (call $leaf (local.get 0)) (i32.const 0)))
  (func $caller (param i32) (result i32) (i32.add (call $middle (local.get 0)) (i32.const 1))))
)" };
    auto const storesContext = [](Disassembly const& function) {
        return std::ranges::any_of(function.positionsOf(Mnemonic::StrX), [&](std::size_t at) {
            return registerAt(function.words[at], 0) == 27 && registerAt(function.words[at], 5) == 29;
        });
    };
    auto const code = compiled(Wat);
    for (auto const& [codeIndex, keeps]:
         std::to_array<std::pair<uint32_t, bool>>({ { 0, false }, { 1, false }, { 2, true } }))
    {
        CAPTURE(codeIndex);
        auto const function = functionOf(code, codeIndex);
        INFO(function.text());
        CHECK(storesContext(function) == keeps);
    }
}

TEST_CASE("Arm64Frame.aCallReloadsTheContextOnlyWhereItsCalleeMayLeaveAnother")
{
    // In a module that reloads its context after every call (a cross-instance tail call keeps it in the frame
    // slot), a direct call of a function that returns with its caller's context (ContextOnReturn::Kept: a
    // leaf here) is followed by no reload of x27 from the slot, and one of a function that tail-calls through
    // the table (MayBeForeign) by one.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 1 funcref)
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $foreign (param i32) (result i32) (return_call_indirect (type $t) (local.get 0) (i32.const 0)))
  (func $caller (param i32) (result i32) (call $foreign (call $leaf (local.get 0)))))
)" };
    auto const slot = static_cast<uint32_t>(
        isoline::compiler::contextSlot(isoline::compiler::machine::Architecture::Arm64).frameOffset);
    auto const reloadsContext = [&](uint32_t word) {
        return word == (uint32_t { 0xF940'0000U } | (slot / 8) << 10 | 29U << 5 | 27U);
    };
    auto const code = compiled(Wat);
    auto const caller = functionOf(code, 2);
    INFO(caller.text());
    CHECK(std::ranges::count_if(caller.words, reloadsContext) == 1);
    // The reload follows the second bl, the call of $foreign; none follows the first.
    auto const calls = caller.positionsOf(Mnemonic::Bl);
    REQUIRE(calls.size() == 2);
    CHECK_FALSE(reloadsContext(caller.words[calls[0] + 1]));
    CHECK(reloadsContext(caller.words[calls[1] + 1]));
}

TEST_CASE("Arm64Lowering.aMoveIntoARegisterHoldingItsValueIsLeftOut")
{
    // A value live across a call is copied out of its argument register into a callee-saved one at the
    // entry; passed to the call, it is moved back into x0, which still holds it: the encoding leaves that
    // move out, across the entry block's fall-through into the body too. A value the body changed in between
    // is moved: the second call's argument, x0 the first call's result by then.
    constexpr auto Wat = std::string_view { R"((module
  (func $f (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32)
    (i32.add (call $f (local.get 0)) (call $f (local.get 0)))))
)" };
    auto const code = compiled(Wat);
    auto const function = functionOf(code, 1);
    INFO(function.text());
    auto const calls = function.positionsOf(Mnemonic::Bl);
    REQUIRE(calls.size() == 2);
    // mov x0, xN (orr x0, xzr, xN) right before each bl.
    auto const movesIntoX0 = [&](std::size_t at) {
        auto const word = function.words[at - 1];
        return function.rows[at - 1] == Mnemonic::OrrX && registerAt(word, 0) == 0
               && registerAt(word, 5) == 31;
    };
    CHECK_FALSE(movesIntoX0(calls[0]));
    CHECK(movesIntoX0(calls[1]));
}

TEST_CASE("Arm64Lowering.nativeCheckAddsTheFrameByItsParts")
{
    // The native check loads the floor (the limit with StubReserveBytes folded in) and adds the frame's bytes
    // alone by one add immediate per part: the 4 KiB multiples (lsl #12), then the rest, which a frame of a
    // 4 KiB multiple has none of; then cmp sp, x16 directly, and b.lo. A function that calls, whose frame is
    // charged: a small frame only checked has no native check (aSmallCheckedFrameHasNoNativeCheck).
    auto const additionsOf = [](uint64_t frameBytes) {
        auto const function = encodedWithFrame(
            1, frameBytes, "(module (func (param i32) (result i32) (call 0 (local.get 0))))");
        INFO(function.text());
        auto const floor = static_cast<uint32_t>(
            isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::NativeStackFloor).offset);
        auto const loads = function.positionsOf(Mnemonic::LdrX);
        auto const load = std::ranges::find_if(loads, [&](std::size_t at) {
            auto const word = function.words[at];
            return registerAt(word, 5) == 28 && registerAt(word, 0) == 16
                   && ((word >> 10) & 0xFFF) * 8 == floor;
        });
        REQUIRE(load != loads.end());
        auto parts = std::vector<std::pair<uint32_t, uint32_t>> {};
        while (function.rows[*load + 1 + parts.size()] == Mnemonic::AddImmediateX
               && registerAt(function.words[*load + 1 + parts.size()], 0) == 16)
        {
            auto const word = function.words[*load + 1 + parts.size()];
            parts.emplace_back((word >> 10) & 0xFFF, (word >> 22) & 1);
        }
        // sp compared with x16 itself (subs xzr, sp, x16, uxtx), no copy of sp first; a borrow traps.
        auto const compare = *load + 1 + parts.size();
        CHECK(function.hasAt(compare, std::to_array({ Mnemonic::CmpStackX, Mnemonic::BCond })));
        CHECK(registerAt(function.words[compare], 16) == 16);
        CHECK((function.words[compare + 1] & 0xF) == 3); // lo
        return parts;
    };
    using Parts = std::vector<std::pair<uint32_t, uint32_t>>;
    CHECK(additionsOf(16) == Parts { { 16, 0 } });
    CHECK(additionsOf(4096) == Parts { { 1, 1 } });
    CHECK(additionsOf(4096 + 4080) == Parts { { 1, 1 }, { 4080, 0 } });
}

TEST_CASE("Arm64Lowering.entryChecksPastTwentyFourBits")
{
    // A frame cost past 24 bits (16 Mi stack values) or a frame past them (16 MiB) is past what one or two
    // add or subs immediates reach; it takes 2 Mi locals and more, far past the default DecodeLimits, so the
    // function's charges are given such a cost after translation and its frame such a size after allocation.
    // The charge then goes one count at a time (the call depth by its ldr, subs, b.lo, str; the stack values
    // by theirs, the cost a constant in x17), and the native check adds the frame's bytes through x17.
    constexpr auto Cost = (uint64_t { 1 } << 24) + 3;
    constexpr auto FrameBytes = uint64_t { 1 } << 24;
    auto const function = encodedWithFrame(Cost, FrameBytes, PollingModule);
    INFO(function.text());
    auto const stateOffset = [](isoline::compiler::ExecutionStateField field, uint32_t scale) {
        return static_cast<uint32_t>(isoline::compiler::layoutOf(field).offset) / scale;
    };
    // The call depth: ldr w16, [x28, #depth]; subs w16, w16, #1; b.lo; str w16, [x28, #depth].
    auto const depth = function.find(
        std::to_array({ Mnemonic::LdrW, Mnemonic::SubsImmediateW, Mnemonic::BCond, Mnemonic::StrW }));
    REQUIRE(depth.has_value());
    for (auto const position: { *depth, *depth + 3 })
    {
        CHECK(registerAt(function.words[position], 0) == 16);
        CHECK(registerAt(function.words[position], 5) == 28);
        CHECK(((function.words[position] >> 10) & 0xFFF)
              == stateOffset(isoline::compiler::ExecutionStateField::CallDepthLeft, 4));
    }
    CHECK(((function.words[*depth + 1] >> 10) & 0xFFF) == 1);
    CHECK((function.words[*depth + 2] & 0xF) == 3); // lo
    // The stack values: ldr x16, [x28, #values]; the cost into x17; subs x16, x16, x17; b.lo; str.
    auto const values = *depth + 4;
    REQUIRE(function.rows[values] == Mnemonic::LdrX);
    CHECK(((function.words[values] >> 10) & 0xFFF)
          == stateOffset(isoline::compiler::ExecutionStateField::StackValuesLeft, 8));
    auto const [cost, costWords] = constantAt(function, values + 1, 17);
    CHECK(cost == Cost);
    auto const charge = values + 1 + costWords;
    REQUIRE(function.hasAt(charge, std::to_array({ Mnemonic::SubsX, Mnemonic::BCond, Mnemonic::StrX })));
    CHECK(registerAt(function.words[charge], 0) == 16);
    CHECK(registerAt(function.words[charge], 5) == 16);
    CHECK(registerAt(function.words[charge], 16) == 17);
    CHECK((function.words[charge + 1] & 0xF) == 3);
    CHECK(((function.words[charge + 2] >> 10) & 0xFFF)
          == stateOffset(isoline::compiler::ExecutionStateField::StackValuesLeft, 8));
    // The native check: ldr x16, [x28, #floor]; the frame's bytes into x17; add x16, x16, x17; then sp
    // against it.
    auto const floor = charge + 3;
    REQUIRE(function.rows[floor] == Mnemonic::LdrX);
    CHECK(((function.words[floor] >> 10) & 0xFFF)
          == stateOffset(isoline::compiler::ExecutionStateField::NativeStackFloor, 8));
    auto const [frame, frameWords] = constantAt(function, floor + 1, 17);
    CHECK(frame == FrameBytes);
    auto const sum = floor + 1 + frameWords;
    REQUIRE(function.rows[sum] == Mnemonic::AddX);
    CHECK(registerAt(function.words[sum], 0) == 16);
    CHECK(registerAt(function.words[sum], 5) == 16);
    CHECK(registerAt(function.words[sum], 16) == 17);
    CHECK(function.hasAt(sum + 1, std::to_array({ Mnemonic::CmpStackX, Mnemonic::BCond })));
}

namespace
{

/// The adapter of code index @p codeIndex of @p code: up to the next adapter, or to the last one's end.
[[nodiscard]] Disassembly adapterOf(CompiledCode const& code, uint32_t codeIndex)
{
    auto const begin = code.adapterOffsets[codeIndex];
    auto const end = codeIndex + 1 < code.adapterOffsets.size()
                         ? code.adapterOffsets[codeIndex + 1]
                         : isoline::execution::testing::adaptersEndOf(code);
    return disassembled(code, begin, end);
}

/// How many times @p code advances @p base by a cell window: add base, base, #(CellWindow × CellBytes).
[[nodiscard]] std::size_t cellAdvancesOf(Disassembly const& code, uint32_t base)
{
    constexpr auto Advance = isoline::compiler::arm64::CellWindow * isoline::compiler::arm64::CellBytes;
    return static_cast<std::size_t>(
        std::ranges::count_if(code.positionsOf(Mnemonic::AddImmediateX), [&](std::size_t at) {
            auto const word = code.words[at];
            return registerAt(word, 0) == base && registerAt(word, 5) == base
                   && ((word >> 10) & 0xFFF) == Advance && ((word >> 22) & 1) == 0;
        }));
}

/// @p wat compiled for arm64 (SystemV) past the default DecodeLimits: loaded with 4'000 parameters and
/// results allowed, under the cap its shape derives (ArtifactExpansionTable). The refusal, if any, is
/// reported.
[[nodiscard]] auto compiledRaised(std::string const& wat)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto limits = isoline::binary::DecodeLimits {};
    limits.maxParams = 4'000;
    limits.maxResults = 4'000;
    auto const loaded = isoline::validate::ValidatedModule::load(*bytes, isoline::FeatureSet::all(), limits);
    REQUIRE(loaded.has_value());
    auto config = configFor(Architecture::Arm64, Deterministic, {});
    config.target.abi = isoline::compiler::machine::OperatingSystemAbi::SystemV;
    auto code = compileModule(**loaded, config);
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    return code;
}

/// @p count copies of @p item, each after a space.
[[nodiscard]] std::string repeated(std::string_view item, int count)
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, count))
        text += std::format(" {}", item);
    return text;
}

} // namespace

TEST_CASE("Arm64Lowering.cellsPastTheImmediateReach")
{
    // A signature's RawValue cells are reached from a base the adapter advances every 32 cells, so that no
    // access passes its form's immediate (stp's 504, ldrh's 8'190, ldr w's 16'380): an adapter's 33 results
    // and 513 Ref parameters, a host import's 33 parameters and results, and past raised DecodeLimits
    // 2'100 i32 parameters.
    SECTION("an adapter of 33 results")
    {
        auto const wat =
            std::format("(module (func (result{}){}))", repeated("i32", 33), repeated("(i32.const 7)", 33));
        auto const code = compiled(wat);
        CHECK(cellAdvancesOf(adapterOf(code, 0), 9) == 1);
    }
    SECTION("an adapter of 513 Ref parameters")
    {
        auto const wat = std::format("(module (func (param{})))", repeated("externref", 513));
        auto const code = compiled(wat);
        CHECK(cellAdvancesOf(adapterOf(code, 0), 9) == 16);
    }
    SECTION("a host import of 33 parameters and 33 results")
    {
        auto const wat = std::format("(module (import \"host\" \"h\" (func $h (param{0}) (result{0})))"
                                     " (func (result{0}) (call $h{1})))",
                                     repeated("i64", 33),
                                     repeated("(i64.const 3)", 33));
        auto const function = functionOf(compiled(wat), 0);
        INFO(function.text());
        CHECK(cellAdvancesOf(function, 11) == 2); // one past the arguments' 32nd cell, one past the results'
    }
    SECTION("2'100 parameters past raised decode limits")
    {
        auto const code = compiledRaised(std::format("(module (func (param{})))", repeated("i32", 2'100)));
        REQUIRE(code.has_value());
        CHECK(cellAdvancesOf(adapterOf((*code)->compiled(), 0), 9) == 2'099 / 32);
    }
}

TEST_CASE("Arm64Lowering.hostStackPastTheImmediateReach")
{
    // A host import's stack arguments are read, and its stack results written, sp-relative: past ldr w's
    // 16'380 and str x's 32'760 they are reached through x16, not refused by the encoder. An
    // import of 2'060 i32 parameters puts its last arguments past the first; one of 4'000 i64 parameters and
    // 4'000 results its results past the second, beyond the result area. The adapter of the latter puts its
    // out-of-line context entry past tbnz's 32 KiB: its tag test is relaxed into a tbz over a b
    // (layoutStubBranches()), and only where the tbnz would not reach.
    struct Row
    {
        std::string_view name;
        std::string_view type;
        int parameters;
        int results;
        std::string_view constant;
        int relaxedTagTests; ///< Of the import's one host adapter: 1 where its tag test is relaxed.
    };
    constexpr auto TbnzReachWords = std::ptrdiff_t { 32 * 1024 / 4 };
    for (auto const& row: std::to_array<Row>({
             { "2'060 i32 parameters", "i32", 2'060, 0, "(i32.const 3)", 0 },
             { "4'000 i64 parameters and results", "i64", 4'000, 4'000, "(i64.const 3)", 1 },
         }))
    {
        INFO(row.name);
        auto const results =
            row.results == 0 ? std::string {} : std::format(" (result{})", repeated(row.type, row.results));
        auto const wat =
            std::format(R"((module (import "host" "h" (func $h (param{}){})) (func{} (call $h{}))))",
                        repeated(row.type, row.parameters),
                        results,
                        results,
                        repeated(row.constant, row.parameters));
        auto const code = compiledRaised(wat);
        REQUIRE(code.has_value());
        auto const& compiled = (*code)->compiled();
        REQUIRE(compiled.hostAdapterOffsets.size() == 1);
        auto relaxedTagTests = 0;
        for (auto const offset: compiled.hostAdapterOffsets)
        {
            // Each host adapter lies in a frame of its own.
            auto const frame = std::ranges::find(
                compiled.frames, offset, &isoline::compiler::FrameDescription::functionOffset);
            REQUIRE(frame != compiled.frames.end());
            auto const adapter = disassembled(compiled, offset, offset + frame->functionBytes);
            auto const shortTests = adapter.positionsOf(Mnemonic::Tbnz);
            auto const relaxedTests = adapter.positionsOf(Mnemonic::Tbz);
            REQUIRE(shortTests.size() + relaxedTests.size() == 1);
            for (auto const at: relaxedTests)
            {
                // The b after the tbz reaches the context entry, which the tbnz would not have.
                REQUIRE(adapter.rows.at(at + 1) == Mnemonic::B);
                auto const word = adapter.words[at + 1];
                auto const displacement = static_cast<std::ptrdiff_t>(
                    static_cast<int32_t>((word & 0x03FF'FFFFU) << 6U) >> 6); // imm26, in words
                CHECK(displacement + 1 >= TbnzReachWords);
                ++relaxedTagTests;
            }
        }
        CHECK(relaxedTagTests == row.relaxedTagTests);
    }
}

TEST_CASE("Arm64Lowering.dispatchSequencesAreGolden")
{
    // The whole of a function that makes one dispatched call (P5b-a flat dispatch, T0), under each Spectre
    // mode arm64 has: no clamp; the clamps alone (SpeculationBarrier::None); and the clamps each followed by
    // csdb (SpeculationBarrier::AfterClamp). Each enters the dispatch row's context as the default
    // RowContextEntry (SameInstanceKept) does: moved only where it differs, and loaded unconditionally under
    // AfterClamp. Each later change of the dispatch shows as a diff of these.
    struct Golden
    {
        std::string_view sample;             ///< DispatchSamples' row.
        SpectreGuard spectre;                ///< The guard.
        SpeculationBarrier barrier;          ///< The barrier after each clamp.
        std::vector<std::string_view> names; ///< The function's rows, in order.
    };
    constexpr auto On = SpectreGuard::Enabled;
    constexpr auto Off = SpectreGuard::Disabled;
    constexpr auto None = SpeculationBarrier::None;
    constexpr auto AfterClamp = SpeculationBarrier::AfterClamp;
    auto const goldens = std::to_array<Golden>({
        { "call_indirect",
          Off,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "call_indirect",
          On,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "CselX",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "call_indirect",
          On,
          AfterClamp,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "CselX",
            "Csdb",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "return_call_indirect",
          Off,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "AddImmediateX",
            "OrrX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "LdrX",
            "CbzX",
            "MovzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "LdpXPostIndex",
            "Autiasp",
            "OrrX",
            "Br",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbnz",
            "Bl",
            "CbnzX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "StpXPreIndex",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpXPostIndex",
            "LdrX",
            "LdrW",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzX",
            "LdpX",
            "AddX",
            "AddImmediateW",
            "StpX",
            "LdrX",
            "CbzX",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "return_call_indirect",
          On,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "AddImmediateX",
            "OrrX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "CselX",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "LdrX",
            "CbzX",
            "MovzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "LdpXPostIndex",
            "Autiasp",
            "OrrX",
            "Br",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbnz",
            "Bl",
            "CbnzX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "StpXPreIndex",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpXPostIndex",
            "LdrX",
            "LdrW",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzX",
            "LdpX",
            "AddX",
            "AddImmediateW",
            "StpX",
            "LdrX",
            "CbzX",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "return_call_indirect",
          On,
          AfterClamp,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "AddImmediateX",
            "OrrX",
            "LdrX",
            "LdpX",
            "OrrW",
            "SubsX",
            "BCond",
            "AddShiftedX",
            "CselX",
            "Csdb",
            "LdurX",
            "CbzX",
            "LdrW",
            "LdrX",
            "LdrW",
            "SubsW",
            "BCond",
            "LdrX",
            "CbzX",
            "MovzX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "OrrX",
            "Br",
            "MovzW",
            "MovkW",
            "StrW",
            "StrX",
            "B",
            "MovzW",
            "MovkW",
            "StrW",
            "OrrW",
            "StrX",
            "B",
            "LdrX",
            "CbzX",
            "Tbnz",
            "Bl",
            "CbnzX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "StpXPreIndex",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpXPostIndex",
            "LdrX",
            "LdrW",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "MovzX",
            "LdpX",
            "AddX",
            "AddImmediateW",
            "StpX",
            "LdrX",
            "CbzX",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "call_ref",
          Off,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "AndsImmediateX",
            "BCond",
            "UbfmX",
            "AddShiftedX",
            "OrrX",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "call_ref",
          On,
          None,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "LdrW",
            "AndsImmediateX",
            "BCond",
            "UbfmX",
            "AddShiftedX",
            "SubsX",
            "CselX",
            "OrrX",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "SubsX",
            "BCond",
            "OrrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
        { "call_ref",
          On,
          AfterClamp,
          { "Paciasp",
            "LdrX",
            "LdrB",
            "CbnzW",
            "LdrX",
            "CbzX",
            "SubImmediateX",
            "StrX",
            "LdpX",
            "SubsImmediateW",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "StpX",
            "LdrX",
            "AddImmediateX",
            "CmpStackX",
            "BCond",
            "StpXPreIndex",
            "StrX",
            "AddImmediateX",
            "LdrX",
            "LdrW",
            "AndsImmediateX",
            "BCond",
            "UbfmX",
            "AddShiftedX",
            "SubsX",
            "CselX",
            "Csdb",
            "OrrX",
            "OrrX",
            "LdrX",
            "CbzX",
            "LdrX",
            "Blr",
            "OrrX",
            "LdpX",
            "AddImmediateW",
            "AddImmediateX",
            "StpX",
            "LdrX",
            "LdpXPostIndex",
            "Autiasp",
            "Ret",
            "LdrX",
            "CbzX",
            "Tbz",
            "Adr",
            "StpX",
            "Bl",
            "CbnzX",
            "B",
            "SubsImmediateX",
            "BCond",
            "SubsImmediateX",
            "BCond",
            "MovzX",
            "B",
            "LdrW",
            "LdrX",
            "StpX",
            "StrW",
            "OrrX",
            "OrrX",
            "OrrX",
            "Adr",
            "StpX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdrX",
            "LdrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "MovzW",
            "StrW",
            "B",
            "SubsImmediateW",
            "BCond",
            "LdrW",
            "MovzX",
            "?",
            "Tbnz",
            "CbzW",
            "?",
            "SubImmediateW",
            "B",
            "LdrX",
            "AddImmediateX",
            "LdrX",
            "LdrX",
            "Br",
            "B",
            "StpXPreIndex",
            "AddImmediateX",
            "StpX",
            "StpX",
            "StpX",
            "StpX",
            "StrX",
            "StpD",
            "StpD",
            "StpD",
            "StpD",
            "OrrX",
            "OrrX",
            "MovzX",
            "LdrX",
            "LdrX",
            "Blr",
            "CbnzW",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdpX",
            "LdrX",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpD",
            "LdpXPostIndex",
            "LdrX",
            "B" } },
    });
    for (auto const& golden: goldens)
    {
        using isoline::compiler::testing::DispatchSamples;
        auto const sample = std::ranges::find(
            DispatchSamples, golden.sample, &isoline::compiler::testing::DispatchSample::name);
        REQUIRE(sample != DispatchSamples.end());
        auto const code = compiled(
            sample->wat, isoline::runtime::ExecutionMode::Production, golden.spectre, golden.barrier);
        auto const function = functionOf(code, 0);
        auto names = std::vector<std::string_view> {};
        for (auto const& row: function.rows)
            names.push_back(row ? encodingRow(*row).name : std::string_view { "?" });
        // The pad past the function: zero words, which decode to no row.
        while (!names.empty() && names.back() == "?" && function.words[names.size() - 1] == 0)
            names.pop_back();
        auto text = std::string {};
        for (auto const name: names)
            text += std::string { name } + '\n';
        INFO(golden.sample << " spectre " << int { std::to_underlying(golden.spectre) } << " barrier "
                           << int { std::to_underlying(golden.barrier) } << "\n"
                           << text);
        CHECK(names == golden.names);
    }
}

TEST_CASE("Arm64Lowering.constantMovesEmitTheirConstant")
{
    // A spilled constant the allocator emits again (LocationKind::Constant): into a register as
    // expandConstant() synthesizes it, a 32-bit one through its w form (zero-extending, as the selector's
    // MoveConstant wrote it); into a slot through x17, then stored, as a slot-to-slot move's word travels.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::PhysicalRegister;
    using isoline::compiler::machine::RegisterClass;
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = isoline::compiler::arm64::BufferAssembler { buffer, {}, arena };
    auto const x3 = Location::of(PhysicalRegister { .registerClass = RegisterClass::General, .number = 3 });
    isoline::compiler::arm64::expandConstantMove(assembler, 0x1234, x3, arena);
    isoline::compiler::arm64::expandConstantMove(
        assembler, 0x5678, Location::slot(RegisterClass::General, 24), arena);
    auto const code = disassembled(std::as_bytes(buffer.bytes()));
    CHECK(code.rows
          == std::vector<std::optional<Mnemonic>> { Mnemonic::MovzW, Mnemonic::MovzW, Mnemonic::StrX });
    REQUIRE(code.words.size() == 3);
    CHECK(registerAt(code.words[0], 0) == 3);
    CHECK(((code.words[0] >> 5) & 0xFFFF) == 0x1234);
    CHECK(registerAt(code.words[1], 0) == 17);
    CHECK(((code.words[1] >> 5) & 0xFFFF) == 0x5678);
    CHECK(registerAt(code.words[2], 0) == 17);
    CHECK(registerAt(code.words[2], 5) == 31);        // sp
    CHECK(((code.words[2] >> 10) & 0xFFF) * 8 == 24); // the scaled 12-bit offset
}

TEST_CASE("Arm64Lowering.hostAdapterMovesAVectorBehindAFloat")
{
    // A typed leaf host adapter's V128 argument behind an f32: the internal convention passes the f32 in v0
    // and the V128 in v1, the thunk the f32 as a word in a general register and the V128 natively in v0, so
    // the adapter moves the vector down (orr v0.16b, v1.16b, v1.16b), after the f32 has left v0.
    auto const code = compiled(R"((module
      (import "env" "h" (func $h (param f32 v128) (result v128)))
      (func (export "f") (param f32 v128) (result v128) (call $h (local.get 0) (local.get 1))))
    )");
    REQUIRE(code.hostAdapterOffsets.size() == 1);
    constexpr auto OrrV0FromV1 = uint32_t { 0x4EA1'1C20 };
    auto const words = std::views::iota(std::size_t { code.hostAdapterOffsets[0] } / 4, code.code.size() / 4);
    CHECK(std::ranges::any_of(words,
                              [&](std::size_t word) { return codeWordAt(code, word * 4) == OrrV0FromV1; }));
}
