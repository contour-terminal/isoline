// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/EncodingSamples.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::CancellationPoll;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::arm64::BranchForm;
using isoline::compiler::arm64::BranchLayout;
using isoline::compiler::arm64::BufferAssembler;
using isoline::compiler::arm64::ConditionCode;
using isoline::compiler::arm64::emitBody;
using isoline::compiler::arm64::EncodeLabels;
using isoline::compiler::arm64::FallbackPasses;
using isoline::compiler::arm64::FloatRegister;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::layoutBranches;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::opcodeOf;
using isoline::compiler::arm64::OperandWidth;
using isoline::compiler::arm64::physical;
using isoline::compiler::arm64::ProbePageBytes;
using isoline::compiler::arm64::Pseudo;
using isoline::compiler::arm64::RelaxationTable;
using isoline::compiler::intermediate::WalkControl;
using isoline::compiler::intermediate::testing::FixedInterruption;
using isoline::compiler::intermediate::testing::StoppingInterruption;
using isoline::compiler::machine::BlockId;
using isoline::compiler::machine::BlockOrder;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::LabelOperand;
using isoline::compiler::machine::Location;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::Move;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;

namespace
{

/// The reach of b.cond, cbz and cbnz (Branch19): −2^20 … 2^20 − 4; and of tbz and tbnz (Branch14).
constexpr auto ConditionalReach = int64_t { 1 } << 20;
constexpr auto TestReach = int64_t { 1 } << 15;

MachineOperand reg(GeneralRegister general)
{
    return RegisterOperand { .name = RegisterName::of(physical(general)) };
}

MachineOperand immediate(int64_t value)
{
    return isoline::compiler::machine::Immediate { .value = value };
}

/// @p function's layout in @p order, allocated from @p memory, its passes never cancelled.
std::expected<BranchLayout, isoline::compiler::CompileError> uncancelledLayout(
    MachineFunction const& function,
    BlockOrder const& order,
    std::pmr::memory_resource& memory,
    isoline::compiler::arm64::IPseudoExpander* lowering = nullptr)
{
    auto const interruption = FixedInterruption { WalkControl::Continue };
    auto poll = CancellationPoll { interruption };
    return layoutBranches(function, order, memory, poll, lowering);
}

/// A function under construction: blocks in creation order, instructions appended to them.
struct Function
{
    std::pmr::monotonic_buffer_resource memory {};
    MachineFunction function { memory };
    std::vector<BlockId> blocks {};

    BlockId block()
    {
        blocks.push_back(function.createBlock(Hotness::Normal));
        return blocks.back();
    }

    /// @p count one-word instructions (isb, which takes no operand) in @p block.
    void filler(BlockId block, int64_t count)
    {
        for ([[maybe_unused]] auto const index: std::views::iota(int64_t { 0 }, count))
            std::ignore = function.append(block, opcodeOf(Mnemonic::Isb), {});
    }

    /// A conditional branch of @p mnemonic from @p block to @p target; its instruction index.
    uint32_t branch(BlockId block, Mnemonic mnemonic, BlockId target)
    {
        auto const label = MachineOperand { LabelOperand { .block = target } };
        switch (mnemonic)
        {
            case Mnemonic::BCond: {
                auto const operands =
                    std::to_array({ immediate(std::to_underlying(ConditionCode::NotEqual)), label });
                return function.append(block, opcodeOf(mnemonic), operands);
            }
            case Mnemonic::Tbz:
            case Mnemonic::Tbnz: {
                auto const operands = std::to_array({ reg(GeneralRegister::X3), immediate(5), label });
                return function.append(block, opcodeOf(mnemonic), operands);
            }
            default: {
                auto const operands = std::to_array({ reg(GeneralRegister::X3), label });
                return function.append(block, opcodeOf(mnemonic), operands);
            }
        }
    }

    BlockOrder order()
    {
        return BlockOrder { std::pmr::vector<BlockId>(blocks.begin(), blocks.end(), &memory),
                            function.blockCount(),
                            memory };
    }

    BranchLayout layout()
    {
        auto const blockOrder = order();
        auto result = uncancelledLayout(function, blockOrder, memory);
        REQUIRE(result.has_value());
        return std::move(*result);
    }
};

/// Encodes @p function with @p layout's forms and checks it agrees with the layout: the bytes, every
/// block's offset, and every fixup in range.
void checkEncodingAgrees(Function& function, BranchLayout const& layout)
{
    auto buffer = CodeBuffer { function.memory };
    auto labels = std::vector<isoline::compiler::machine::CodeLabel> {};
    for ([[maybe_unused]] auto const block: std::views::iota(uint32_t { 0 }, function.function.blockCount()))
        labels.push_back(buffer.createLabel());
    auto assembler = BufferAssembler { buffer, labels, function.memory };
    auto const order = function.order();
    emitBody(function.function, order, layout.forms, assembler, nullptr, function.memory);
    CHECK(buffer.offset() == layout.codeBytes);
    CHECK(assembler.offset() == layout.codeBytes);
    for (auto const block: function.blocks)
        CHECK(buffer.labelOffset(labels[std::to_underlying(block)])
              == layout.blockOffsets[std::to_underlying(block)]);
    CHECK(buffer.resolve().has_value());
}

/// The form of a forward branch of @p mnemonic to a block @p distance bytes past it.
BranchForm forwardForm(Mnemonic mnemonic, int64_t distance)
{
    auto function = Function {};
    auto const from = function.block();
    auto const gap = function.block();
    auto const target = function.block();
    auto const branch = function.branch(from, mnemonic, target);
    function.filler(gap, (distance - 4) / 4);
    function.filler(target, 1);
    auto const layout = function.layout();
    CHECK(layout.blockOffsets[std::to_underlying(target)] - layout.blockOffsets[std::to_underlying(from)]
          == (layout.forms[branch] == BranchForm::Short ? distance : distance + 4));
    checkEncodingAgrees(function, layout);
    return layout.forms[branch];
}

/// The form of a backward branch of @p mnemonic to a block @p distance (negative) bytes before it.
BranchForm backwardForm(Mnemonic mnemonic, int64_t distance)
{
    auto function = Function {};
    auto const target = function.block();
    auto const from = function.block();
    function.filler(target, -distance / 4);
    auto const branch = function.branch(from, mnemonic, target);
    auto const layout = function.layout();
    CHECK(int64_t { layout.blockOffsets[std::to_underlying(from)] } == -distance);
    checkEncodingAgrees(function, layout);
    return layout.forms[branch];
}

/// A chain of @p count b.ne at the function's start, the k-th from the end reaching 4·(k − 1) bytes short of
/// its limit, so that relaxing it pushes the one before it out of range: k passes relax them all.
std::pair<Function*, std::vector<uint32_t>> chainOf(Function& function, int64_t count)
{
    auto const branches = function.block();
    auto const gap = function.block();
    auto targets = std::vector<BlockId> {};
    for ([[maybe_unused]] auto const index: std::views::iota(int64_t { 0 }, count))
        targets.push_back(function.block());
    // The branch nearest the gap (the last) is k = 1, targeting the last block; the first is k = count.
    auto indices = std::vector<uint32_t> {};
    for (auto const position: std::views::iota(int64_t { 0 }, count))
        indices.push_back(
            function.branch(branches, Mnemonic::BCond, targets[static_cast<std::size_t>(position)]));
    // T_k lies at 2^20 + 4·count − 8·k + 4; the first target is T_count, after 4·count bytes of branches.
    function.filler(gap, (ConditionalReach - (8 * count) + 4) / 4);
    for (auto const position: std::views::iota(int64_t { 0 }, count))
        function.filler(targets[static_cast<std::size_t>(position)], position + 1 == count ? 1 : 2);
    return { &function, indices };
}

} // namespace

TEST_CASE("BranchLayout.shortWhenInRange")
{
    // A 10 KiB function whose branches all reach: one pass, every branch Short, the size the sum of its
    // words.
    auto function = Function {};
    auto const entry = function.block();
    auto const middle = function.block();
    auto const last = function.block();
    auto const branches = std::to_array({ function.branch(entry, Mnemonic::BCond, last),
                                          function.branch(entry, Mnemonic::CbzX, middle),
                                          function.branch(entry, Mnemonic::Tbnz, last) });
    function.filler(entry, 1'000);
    function.filler(middle, 1'000);
    auto const back = function.branch(last, Mnemonic::CbnzW, entry);
    function.filler(last, 557);
    auto const layout = function.layout();
    CHECK(layout.passes == 1);
    for (auto const branch: branches)
        CHECK(layout.forms[branch] == BranchForm::Short);
    CHECK(layout.forms[back] == BranchForm::Short);
    CHECK(layout.codeBytes == 4 * (3 + 1'000 + 1'000 + 1 + 557));
    CHECK(layout.blockOffsets[std::to_underlying(middle)] == 4 * 1'003);
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.relaxesAtBothEnds")
{
    // b.cond and cbz reach −2^20 … 2^20 − 4.
    for (auto const mnemonic: { Mnemonic::BCond, Mnemonic::CbzX, Mnemonic::CbnzW })
    {
        INFO(isoline::compiler::arm64::encodingRow(mnemonic).name);
        CHECK(forwardForm(mnemonic, ConditionalReach - 4) == BranchForm::Short);
        CHECK(forwardForm(mnemonic, ConditionalReach) == BranchForm::Relaxed);
        CHECK(backwardForm(mnemonic, -ConditionalReach) == BranchForm::Short);
        CHECK(backwardForm(mnemonic, -ConditionalReach - 4) == BranchForm::Relaxed);
    }
}

TEST_CASE("BranchLayout.tbzRelaxesAtThirtyTwoKibibytes")
{
    // tbz and tbnz reach −2^15 … 2^15 − 4.
    for (auto const mnemonic: { Mnemonic::Tbz, Mnemonic::Tbnz })
    {
        INFO(isoline::compiler::arm64::encodingRow(mnemonic).name);
        CHECK(forwardForm(mnemonic, TestReach - 4) == BranchForm::Short);
        CHECK(forwardForm(mnemonic, TestReach) == BranchForm::Relaxed);
        CHECK(backwardForm(mnemonic, -TestReach) == BranchForm::Short);
        CHECK(backwardForm(mnemonic, -TestReach - 4) == BranchForm::Relaxed);
    }
}

TEST_CASE("BranchLayout.chainConvergesInFourPasses")
{
    // Three branches, each pushed out of range by the relaxation of the next: three passes relax one each,
    // the fourth finds the fixed point.
    auto function = Function {};
    auto const [unused, branches] = chainOf(function, 3);
    auto const layout = function.layout();
    CHECK(layout.passes == 4);
    for (auto const branch: branches)
        CHECK(layout.forms[branch] == BranchForm::Relaxed);
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.longChainFallsBackToAllRelaxed")
{
    // Twenty in a chain would take 21 passes: past MaximumRelaxationPasses every relaxable branch is relaxed,
    // the ones still in range among them, one more pass sizes that, and the buffer resolves.
    auto function = Function {};
    auto const [unused, branches] = chainOf(function, 20);
    auto const near = function.branch(function.blocks.front(), Mnemonic::Tbz, function.blocks[1]);
    // A pseudo-instruction is no relaxable branch: the fallback leaves it Short (an empty allocation emits
    // nothing, so the chain's distances stay).
    auto const allocation = std::to_array({ immediate(0) });
    auto const pseudo =
        function.function.append(function.blocks.back(), opcodeOf(Pseudo::AllocateStack), allocation);
    auto const layout = function.layout();
    CHECK(layout.passes == FallbackPasses);
    CHECK(layout.forms[pseudo] == BranchForm::Short);
    for (auto const branch: branches)
        CHECK(layout.forms[branch] == BranchForm::Relaxed);
    CHECK(layout.forms[near] == BranchForm::Relaxed);
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.sizesIncludeEveryExpandedForm")
{
    // Synthesized constants, x16 spills and slot-to-slot moves, the probe loop: the layout's offsets are
    // the encoder's, and their sizes the expansions' words.
    auto function = Function {};
    auto const entry = function.block();
    auto const next = function.block();
    auto const constant = [&](uint64_t value, OperandWidth width) {
        auto const operands = std::to_array({ reg(GeneralRegister::X5),
                                              immediate(static_cast<int64_t>(value)),
                                              immediate(std::to_underlying(width)) });
        std::ignore = function.function.append(entry, opcodeOf(Pseudo::MoveConstant), operands);
    };
    constant(0, OperandWidth::X64);                     // movz: 1
    constant(0x0807'FFFF, OperandWidth::X64);           // movn w: 1
    constant(0x1234'5678'9ABC'DEF0, OperandWidth::X64); // movz + 3 movk: 4
    constant(0xFFFF'FFFF, OperandWidth::W32);           // movn w: 1
    auto const allocate = [&](uint64_t bytes) {
        auto const operands = std::to_array({ immediate(static_cast<int64_t>(bytes)) });
        std::ignore = function.function.append(entry, opcodeOf(Pseudo::AllocateStack), operands);
    };
    allocate(0);                         // nothing
    allocate(48);                        // sub: 1
    allocate(ProbePageBytes);            // sub #1, lsl #12: 1
    allocate((3 * ProbePageBytes) + 48); // mov x16, sp; mov x17, #3; loop of 4; sub #3, lsl #12; sub #48: 8
    allocate(5 * ProbePageBytes);        // mov x16, sp; mov x17, #5; loop of 4; sub #5, lsl #12: 7
    auto const slotGeneral = [](uint32_t offset) {
        return Location::slot(RegisterClass::General, offset);
    };
    auto const general = [](GeneralRegister r) {
        return Location::of(physical(r));
    };
    auto const moves = std::to_array<Move>({
        { .from = general(GeneralRegister::X1), .to = general(GeneralRegister::X2) }, // orr: 1
        { .from = Location::of(physical(FloatRegister::V1)),
          .to = Location::of(physical(FloatRegister::V9)) },                  // 1
        { .from = general(GeneralRegister::X1), .to = slotGeneral(8) },       // str: 1
        { .from = general(GeneralRegister::X1), .to = slotGeneral(32'760) },  // str: 1
        { .from = general(GeneralRegister::X1), .to = slotGeneral(32'768) },  // add, str: 2
        { .from = slotGeneral(400'008), .to = general(GeneralRegister::X3) }, // add, ldr: 2
        { .from = Location::slot(RegisterClass::Float, 16),
          .to = Location::of(physical(FloatRegister::V2)) }, // 1
        { .from = Location::of(physical(FloatRegister::V2)),
          .to = Location::slot(RegisterClass::Float, 65'536) },     // 2
        { .from = slotGeneral(24), .to = slotGeneral(40) },         // ldr, str: 2
        { .from = slotGeneral(24), .to = slotGeneral(80'000) },     // ldr, add, str: 3
        { .from = slotGeneral(90'000), .to = slotGeneral(80'000) }, // 4
    });
    auto const carrier = function.function.append(entry, opcodeOf(Mnemonic::Isb), {}); // 1
    function.function.setMovesBefore(carrier, moves);
    auto const far = function.branch(entry, Mnemonic::CbzX, next); // relaxed: 2
    function.filler(entry, ConditionalReach / 4);
    function.filler(next, 1);
    auto const layout = function.layout();
    CHECK(layout.forms[far] == BranchForm::Relaxed);
    auto const constantWords = 1 + 1 + 4 + 1;
    auto const allocationWords = 0 + 1 + 1 + 8 + 7;
    auto const moveWords = 1 + 1 + 1 + 1 + 2 + 2 + 1 + 2 + 2 + 3 + 4;
    auto const entryWords = constantWords + allocationWords + moveWords + 1 + 2 + (ConditionalReach / 4);
    CHECK(layout.blockOffsets[std::to_underlying(next)] == 4 * entryWords);
    CHECK(layout.codeBytes == 4 * (entryWords + 1));
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.relaxedBranchesBranchWhereTheShortOneWould")
{
    // The inverse skips the b (displacement 8) exactly when the branch is not taken; the b reaches the block.
    struct Case
    {
        Mnemonic mnemonic;
        std::vector<MachineOperand> operands;
        char const* inverse; // the inverse's word, little-endian
    };
    auto const label = MachineOperand { LabelOperand {} };
    auto const cases = std::to_array<Case>({
        { .mnemonic = Mnemonic::BCond,
          .operands = { immediate(std::to_underlying(ConditionCode::NotEqual)), label },
          .inverse = "40 00 00 54" }, // b.ne → b.eq
        { .mnemonic = Mnemonic::CbzX,
          .operands = { reg(GeneralRegister::X3), label },
          .inverse = "43 00 00 b5" },
        { .mnemonic = Mnemonic::Tbz,
          .operands = { reg(GeneralRegister::X3), immediate(5), label },
          .inverse = "43 00 28 37" }, // tbz → tbnz w3, #5
    });
    for (auto const& entry: cases)
    {
        INFO(isoline::compiler::arm64::encodingRow(entry.mnemonic).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto buffer = CodeBuffer { memory };
        auto const labels = std::to_array({ buffer.createLabel() });
        auto assembler = BufferAssembler { buffer, labels, memory };
        isoline::compiler::arm64::expandBranch(
            assembler, entry.mnemonic, entry.operands, BranchForm::Relaxed);
        REQUIRE(buffer.offset() == 8);
        buffer.emit(std::vector<uint8_t>(4096 - 8, uint8_t { 0 }));
        buffer.bind(labels[0]);
        REQUIRE(buffer.resolve().has_value());
        CHECK(isoline::compiler::arm64::hexOf(buffer.bytes().first(4)) == entry.inverse);
        CHECK(isoline::compiler::arm64::hexOf(buffer.bytes().subspan(4, 4)) == "ff 03 00 14"); // b #4092
    }
}

TEST_CASE("BranchLayout.branchToTheNextBlockOverABInverts")
{
    // b.cond next; b other; next: is b.!cond other; next: one word fewer, the branch to the b's block, sized
    // and relaxed as that branch.
    struct Case
    {
        Mnemonic mnemonic;
        char const* inverse; // the inverse's word to other (displacement 8), little-endian
    };
    for (auto const& entry: std::to_array<Case>({ { .mnemonic = Mnemonic::BCond, .inverse = "40 00 00 54" },
                                                  { .mnemonic = Mnemonic::CbzX, .inverse = "43 00 00 b5" },
                                                  { .mnemonic = Mnemonic::Tbnz, .inverse = "43 00 28 36" } }))
    {
        INFO(isoline::compiler::arm64::encodingRow(entry.mnemonic).name);
        auto function = Function {};
        auto const from = function.block();
        auto const next = function.block();
        auto const other = function.block();
        auto const branch = function.branch(from, entry.mnemonic, next);
        auto const jump = std::to_array({ MachineOperand { LabelOperand { .block = other } } });
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jump);
        function.filler(next, 1);
        function.filler(other, 1);
        auto const layout = function.layout();
        CHECK(layout.forms[branch] == BranchForm::Short);
        CHECK(layout.codeBytes == 12);
        CHECK(layout.blockOffsets[std::to_underlying(next)] == 4);
        CHECK(layout.blockOffsets[std::to_underlying(other)] == 8);
        checkEncodingAgrees(function, layout);
        auto buffer = CodeBuffer { function.memory };
        auto const labels =
            std::to_array({ buffer.createLabel(), buffer.createLabel(), buffer.createLabel() });
        auto assembler = BufferAssembler { buffer, labels, function.memory };
        auto const order = function.order();
        emitBody(function.function, order, layout.forms, assembler, nullptr, function.memory);
        REQUIRE(buffer.resolve().has_value());
        CHECK(isoline::compiler::arm64::hexOf(buffer.bytes().first(4)) == entry.inverse);
    }
    SECTION("out of reach, the inverted branch relaxes")
    {
        auto function = Function {};
        auto const from = function.block();
        auto const next = function.block();
        auto const other = function.block();
        auto const branch = function.branch(from, Mnemonic::BCond, next);
        auto const jump = std::to_array({ MachineOperand { LabelOperand { .block = other } } });
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jump);
        function.filler(next, ConditionalReach / 4);
        function.filler(other, 1);
        auto const layout = function.layout();
        CHECK(layout.forms[branch] == BranchForm::Relaxed);
        CHECK(layout.codeBytes == 8 + ConditionalReach + 4);
        checkEncodingAgrees(function, layout);
    }
    SECTION("an instruction between them keeps both branches")
    {
        // Only a b that directly follows the branch may become its target: b.ne next; isb; b other stays.
        auto function = Function {};
        auto const from = function.block();
        auto const next = function.block();
        auto const other = function.block();
        std::ignore = function.branch(from, Mnemonic::BCond, next);
        function.filler(from, 1);
        auto const jump = std::to_array({ MachineOperand { LabelOperand { .block = other } } });
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jump);
        function.filler(next, 1);
        function.filler(other, 1);
        auto const layout = function.layout();
        CHECK(layout.codeBytes == 20);
        checkEncodingAgrees(function, layout);
    }
}

TEST_CASE("BranchLayout.branchPastForwardingBlocksFallsThrough")
{
    // from: isb; b target / forward: b target / forward2: b target / target: isb. Both forwarding blocks
    // emit nothing (each b falls through), so from's b falls through too: two words. With a word in a
    // forwarding block, the b before it stays.
    auto const jumpTo = [](BlockId block) {
        return std::to_array({ MachineOperand { LabelOperand { .block = block } } });
    };
    SECTION("past two forwarding blocks")
    {
        auto function = Function {};
        auto const from = function.block();
        auto const forward = function.block();
        auto const forward2 = function.block();
        auto const target = function.block();
        function.filler(from, 1);
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jumpTo(target));
        std::ignore = function.function.append(forward, opcodeOf(Mnemonic::B), jumpTo(target));
        std::ignore = function.function.append(forward2, opcodeOf(Mnemonic::B), jumpTo(target));
        function.filler(target, 1);
        auto const layout = function.layout();
        CHECK(layout.codeBytes == 8);
        CHECK(layout.blockOffsets[std::to_underlying(target)] == 4);
        checkEncodingAgrees(function, layout);
    }
    SECTION("a conditional branch over them inverts")
    {
        auto function = Function {};
        auto const from = function.block();
        auto const forward = function.block();
        auto const target = function.block();
        auto const other = function.block();
        std::ignore = function.branch(from, Mnemonic::BCond, target);
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jumpTo(other));
        std::ignore = function.function.append(forward, opcodeOf(Mnemonic::B), jumpTo(target));
        function.filler(target, 1);
        function.filler(other, 1);
        auto const layout = function.layout();
        CHECK(layout.codeBytes == 12);
        checkEncodingAgrees(function, layout);
    }
    SECTION("a forwarding block with a word keeps the b before it")
    {
        auto function = Function {};
        auto const from = function.block();
        auto const between = function.block();
        auto const target = function.block();
        function.filler(from, 1);
        std::ignore = function.function.append(from, opcodeOf(Mnemonic::B), jumpTo(target));
        function.filler(between, 1);
        std::ignore = function.function.append(between, opcodeOf(Mnemonic::B), jumpTo(target));
        function.filler(target, 1);
        auto const layout = function.layout();
        CHECK(layout.codeBytes == 16);
        checkEncodingAgrees(function, layout);
    }
}

TEST_CASE("BranchLayout.selfCopiesEmitNothing")
{
    // orr x3, xzr, x3 and fmov d3, d3 copy a register onto itself: no word. A W copy clears the upper word,
    // and a copy between two registers copies: one word each.
    auto function = Function {};
    auto const block = function.block();
    auto const zero = reg(GeneralRegister::Zero);
    auto const x3 = reg(GeneralRegister::X3);
    auto const x4 = reg(GeneralRegister::X4);
    auto const d3 =
        MachineOperand { RegisterOperand { .name = RegisterName::of(physical(FloatRegister::V3)) } };
    std::ignore = function.function.append(block, opcodeOf(Mnemonic::OrrX), std::to_array({ x3, zero, x3 }));
    std::ignore = function.function.append(block, opcodeOf(Mnemonic::FmovD), std::to_array({ d3, d3 }));
    std::ignore = function.function.append(block, opcodeOf(Mnemonic::OrrW), std::to_array({ x3, zero, x3 }));
    std::ignore = function.function.append(block, opcodeOf(Mnemonic::OrrX), std::to_array({ x4, zero, x3 }));
    auto const layout = function.layout();
    CHECK(layout.codeBytes == 8);
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.registerListsEmitTheirExplicitOperands")
{
    // tbl v0.16b, { v30.16b, v31.16b }, v2.16b: v31 is an operand of the machine instruction, a fixed Use
    // (constraintsOf()), but no operand of the word, which names it through v30.
    auto function = Function {};
    auto const block = function.block();
    auto const vector = [](FloatRegister reg) {
        return MachineOperand { RegisterOperand { .name = RegisterName::of(physical(reg)) } };
    };
    std::ignore = function.function.append(block,
                                           opcodeOf(Mnemonic::TblTwoRegisters),
                                           std::to_array({ vector(FloatRegister::V0),
                                                           vector(FloatRegister::V30),
                                                           vector(FloatRegister::V2),
                                                           vector(FloatRegister::V31) }));
    auto const layout = function.layout();
    CHECK(layout.codeBytes == 4);
    checkEncodingAgrees(function, layout);
}

TEST_CASE("BranchLayout.everyRelaxableBranchInvertsToItsPair")
{
    // Each relaxable row's relaxed form starts with its inverse: the pair named here, of the same operand
    // width, and for b.cond each of the 14 conditions with its low bit flipped; encoded independently.
    struct Pair
    {
        Mnemonic branch;
        Mnemonic inverse;
    };
    auto const pairs = std::to_array<Pair>({
        { .branch = Mnemonic::BCond, .inverse = Mnemonic::BCond },
        { .branch = Mnemonic::CbzW, .inverse = Mnemonic::CbnzW },
        { .branch = Mnemonic::CbnzW, .inverse = Mnemonic::CbzW },
        { .branch = Mnemonic::CbzX, .inverse = Mnemonic::CbnzX },
        { .branch = Mnemonic::CbnzX, .inverse = Mnemonic::CbzX },
        { .branch = Mnemonic::Tbz, .inverse = Mnemonic::Tbnz },
        { .branch = Mnemonic::Tbnz, .inverse = Mnemonic::Tbz },
    });
    REQUIRE(pairs.size() == RelaxationTable.size());
    for (auto const& relaxation: RelaxationTable)
    {
        INFO(isoline::compiler::arm64::encodingRow(relaxation.branch).name);
        auto const pair = std::ranges::find(pairs, relaxation.branch, &Pair::branch);
        REQUIRE(pair != pairs.end());
        CHECK(relaxation.inverse == pair->inverse);
    }
    auto const label = MachineOperand { LabelOperand {} };
    auto const firstWordOf = [&](auto const& emitInto) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto buffer = CodeBuffer { memory };
        auto const labels = std::to_array({ buffer.createLabel() });
        emitInto(buffer, labels);
        buffer.emit(std::vector<uint8_t>(4096 - buffer.offset(), uint8_t { 0 }));
        buffer.bind(labels[0]);
        REQUIRE(buffer.resolve().has_value());
        return isoline::compiler::arm64::hexOf(buffer.bytes().first(4));
    };
    auto const check = [&](Pair const& pair,
                           std::vector<MachineOperand> const& operands,
                           std::vector<MachineOperand> const& inverseOperands) {
        auto const relaxed = firstWordOf(
            [&](CodeBuffer& buffer, std::span<isoline::compiler::machine::CodeLabel const> labels) {
                auto assembler = BufferAssembler { buffer, labels, *std::pmr::new_delete_resource() };
                isoline::compiler::arm64::expandBranch(assembler, pair.branch, operands, BranchForm::Relaxed);
            });
        // The inverse skips the b: its displacement is 8, so its own label is bound two words on.
        auto const expected =
            firstWordOf([&](CodeBuffer& buffer, std::span<isoline::compiler::machine::CodeLabel const>) {
                auto const skip = buffer.createLabel();
                auto const skipLabels = std::to_array({ skip });
                REQUIRE(isoline::compiler::arm64::encode(
                            pair.inverse, inverseOperands, EncodeLabels { .blocks = skipLabels }, buffer)
                            .has_value());
                buffer.emit(std::vector<uint8_t>(4, uint8_t { 0 }));
                buffer.bind(skip);
            });
        CHECK(relaxed == expected);
    };
    for (auto const& pair: pairs)
    {
        INFO(isoline::compiler::arm64::encodingRow(pair.branch).name);
        switch (pair.branch)
        {
            case Mnemonic::BCond:
                for (auto const condition:
                     std::views::iota(0, int { std::to_underlying(ConditionCode::Always) }))
                {
                    INFO("condition " << condition);
                    check(pair, { immediate(condition), label }, { immediate(condition ^ 1), label });
                }
                break;
            case Mnemonic::Tbz:
            case Mnemonic::Tbnz: {
                auto const operands = std::vector { reg(GeneralRegister::X3), immediate(37), label };
                check(pair, operands, operands);
                break;
            }
            default: {
                auto const operands = std::vector { reg(GeneralRegister::X3), label };
                check(pair, operands, operands);
                break;
            }
        }
    }
}

TEST_CASE("BranchLayout.conditionsInvertByTheirLowBit")
{
    for (auto const condition: std::views::iota(0, int { std::to_underlying(ConditionCode::Always) }))
    {
        INFO("condition " << condition);
        auto const inverted = isoline::compiler::arm64::inverse(static_cast<ConditionCode>(condition));
        REQUIRE(inverted.has_value());
        CHECK(std::to_underlying(*inverted) == (condition ^ 1));
    }
    CHECK_FALSE(isoline::compiler::arm64::inverse(ConditionCode::Always).has_value());
    CHECK_FALSE(isoline::compiler::arm64::inverse(ConditionCode::Never).has_value());
}

TEST_CASE("BranchLayout.refusesAnUnconditionalConditionalBranch")
{
    // b.al and b.nv branch always, and so does their inverse: relaxing one would never reach its block.
    for (auto const condition: { ConditionCode::Always, ConditionCode::Never })
    {
        auto function = Function {};
        auto const entry = function.block();
        auto const target = function.block();
        auto const operands = std::to_array({ immediate(std::to_underlying(condition)),
                                              MachineOperand { LabelOperand { .block = target } } });
        std::ignore = function.function.append(entry, opcodeOf(Mnemonic::BCond), operands);
        function.filler(target, 1);
        auto const order = function.order();
        auto const result = uncancelledLayout(function.function, order, function.memory);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == CompileErrorCode::InternalVerificationFailed);
        CHECK(result.error().pass == "branch-layout");
    }
}

TEST_CASE("BranchLayout.expansionsAreTheirRows")
{
    // A row without a label field is no relaxable branch; an assembler is destroyed through its interface.
    CHECK_FALSE(isoline::compiler::arm64::labelFieldOf(isoline::compiler::arm64::encodingRow(Mnemonic::AddX))
                    .has_value());
    CHECK(isoline::compiler::arm64::labelFieldOf(isoline::compiler::arm64::encodingRow(Mnemonic::B))
          == isoline::compiler::arm64::Field::Immediate26);
    auto assembler = std::unique_ptr<isoline::compiler::arm64::IAssembler> {
        std::make_unique<isoline::compiler::arm64::SizingAssembler>()
    };
    assembler->emit(Mnemonic::Isb, {});
    CHECK(assembler->offset() == 4);
}

namespace
{

/// Whether a layout reaches its fixed point within the cap.
enum class Convergence : uint8_t
{
    FixedPoint, ///< It does.
    Fallback,   ///< It does not: a 20-chain ahead of the branches needs more passes than the cap.
};

/// A layout to time at two sizes: how it converges, its passes, its bound.
struct ScalingShape
{
    char const* name;
    Convergence convergence;
    uint8_t passes;
    std::chrono::milliseconds bound; // at the larger size, in a release build
};

/// Appends @p branches cbz to @p function, each to the next block, after a 20-chain when @p convergence
/// falls back.
void appendBranches(Function& function, Convergence convergence, int branches)
{
    if (convergence == Convergence::Fallback)
        std::ignore = chainOf(function, 20);
    auto blocks = std::vector<BlockId> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, branches + 1))
        blocks.push_back(function.block());
    for (auto const index: std::views::iota(std::size_t { 0 }, blocks.size() - 1))
        std::ignore = function.branch(blocks[index], Mnemonic::CbzX, blocks[index + 1]);
    function.filler(blocks.back(), 1);
}

/// The layout's time for @p shape with @p branches branches.
std::chrono::steady_clock::duration layoutTimeOf(ScalingShape const& shape, int branches)
{
    auto function = Function {};
    appendBranches(function, shape.convergence, branches);
    auto const start = std::chrono::steady_clock::now();
    auto const layout = function.layout();
    auto const elapsed = std::chrono::steady_clock::now() - start;
    CHECK(layout.passes == shape.passes);
    return elapsed;
}

/// A memory resource that counts the bytes allocated from it.
class CountingResource final: public std::pmr::memory_resource
{
  public:
    [[nodiscard]] std::size_t allocatedBytes() const noexcept { return _allocatedBytes; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        _allocatedBytes += bytes;
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    std::size_t _allocatedBytes = 0;
};

/// The bytes a layout of @p branches branches converging as @p convergence allocates.
std::size_t layoutBytesOf(Convergence convergence, int branches, uint8_t passes)
{
    auto function = Function {};
    appendBranches(function, convergence, branches);
    auto const order = function.order();
    auto counting = CountingResource {};
    auto const layout = uncancelledLayout(function.function, order, counting);
    REQUIRE(layout.has_value());
    CHECK(layout->passes == passes);
    return counting.allocatedBytes();
}

} // namespace

TEST_CASE("BranchLayout.isLinearPerPass", "[.perf][performance]")
{
    // Each pass is O(n): four times the branches take about four times as long (under 8, which a quadratic
    // pass's 16 exceeds), the fixed point in one pass and the fallback in all of them, and 1'000'000
    // branches lay out within the bound (release).
    auto const shapes = std::to_array<ScalingShape>({
        { .name = "fixed point",
          .convergence = Convergence::FixedPoint,
          .passes = 1,
          .bound = std::chrono::milliseconds { 1'000 } },
        { .name = "fallback",
          .convergence = Convergence::Fallback,
          .passes = FallbackPasses,
          .bound = std::chrono::milliseconds { 5'000 } },
    });
    constexpr auto SmallerSize = 250'000;
    constexpr auto LargerSize = 4 * SmallerSize;
    for (auto const& shape: shapes)
    {
        INFO(shape.name);
        auto const smaller = layoutTimeOf(shape, SmallerSize);
        auto const larger = layoutTimeOf(shape, LargerSize);
        INFO("smaller " << std::chrono::duration<double>(smaller).count() << " s, larger "
                        << std::chrono::duration<double>(larger).count() << " s");
        CHECK(larger < 8 * smaller);
        CHECK(larger < shape.bound);
    }
}

TEST_CASE("BranchLayout.passesShareTheirScratch")
{
    // Every pass sizes into the same observer: the fallback's nine passes allocate about what the fixed
    // point's one does (its 20-chain adds a MiB of instructions, a byte of form each), not nine times as
    // much.
    constexpr auto Branches = 100'000;
    auto const fixedPoint = layoutBytesOf(Convergence::FixedPoint, Branches, 1);
    auto const fallback = layoutBytesOf(Convergence::Fallback, Branches, FallbackPasses);
    INFO("fixed point " << fixedPoint << " B, fallback " << fallback << " B");
    CHECK(fallback < 2 * fixedPoint);
}

TEST_CASE("BranchLayout.pollsItsCancellationEveryPass")
{
    // Each pass walks every instruction and polls as it ends: past the poll's interval of instructions (the
    // 20-chain's MiB of them), the fallback's passes ask once each, and a Stop at any pass's question ends
    // the layout Cancelled there.
    auto function = Function {};
    appendBranches(function, Convergence::Fallback, 1);
    REQUIRE(function.function.instructionCount()
            >= isoline::compiler::intermediate::InterruptionPoll::Interval);
    auto const order = function.order();
    for (auto const continues: std::views::iota(uint64_t { 0 }, uint64_t { FallbackPasses }))
    {
        INFO("stopped at question " << continues + 1);
        auto const interruption = StoppingInterruption { continues };
        auto poll = CancellationPoll { interruption };
        auto const stopped = layoutBranches(function.function, order, function.memory, poll);
        REQUIRE_FALSE(stopped.has_value());
        CHECK(stopped.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
    auto const interruption = FixedInterruption { WalkControl::Continue };
    auto poll = CancellationPoll { interruption };
    auto const layout = layoutBranches(function.function, order, function.memory, poll);
    REQUIRE(layout.has_value());
    CHECK(layout->passes == FallbackPasses);
    CHECK(interruption.questions() == FallbackPasses);
}

TEST_CASE("Contract.BranchLayout.branchToABlockLeftOut", "[.contract]")
{
    // Every block a branch reaches is laid out: one left out would have no offset to branch to.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    auto const entry = function.block();
    auto const target = function.function.createBlock(Hotness::Normal); // not in the order
    std::ignore = function.branch(entry, Mnemonic::CbzX, target);
    auto const order = function.order();
    std::ignore = uncancelledLayout(function.function, order, function.memory);
    FAIL("SURVIVED: a branch to a block the order leaves out");
}

TEST_CASE("Contract.BranchLayout.conditionIsAnImmediate", "[.contract]")
{
    // A b.cond's condition is an Immediate (ConditionCode); a register there is a selector bug.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    auto const entry = function.block();
    auto const target = function.block();
    auto const operands =
        std::to_array({ reg(GeneralRegister::X1), MachineOperand { LabelOperand { .block = target } } });
    std::ignore = function.function.append(entry, opcodeOf(Mnemonic::BCond), operands);
    function.filler(target, 1);
    auto const order = function.order();
    std::ignore = uncancelledLayout(function.function, order, function.memory);
    FAIL("SURVIVED: a b.cond whose condition is no Immediate");
}

namespace
{

/// Whether a FarPaths lowering binds a path's label.
enum class LabelBinding : uint8_t
{
    Bound,   ///< After the path's words.
    Unbound, ///< Never: a far branch to nowhere.
};

/// How many far branches a FarPaths prologue emits, call after call.
enum class FarBranchCount : uint8_t
{
    Fixed,        ///< One per path, every call.
    GrowsPerCall, ///< One per path, and one more to the first path's label for every earlier call.
};

/// One far branch of a FarPaths lowering: its row, how many one-word instructions its finish emits before it
/// binds the branch's label, a b.cond's condition, and whether the label is bound at all.
struct FarPath
{
    Mnemonic mnemonic;
    int64_t words;
    ConditionCode condition = ConditionCode::NotEqual;
    LabelBinding binding = LabelBinding::Bound;
};

/// The explicit operands a far branch of @p path's row takes: a b.cond its condition, a cbz x3, a tbz x3's
/// bit 5; the label stood in for.
std::vector<MachineOperand> operandsOf(FarPath const& path)
{
    auto const label = MachineOperand { LabelOperand {} };
    switch (path.mnemonic)
    {
        case Mnemonic::BCond: return { immediate(std::to_underlying(path.condition)), label };
        case Mnemonic::Tbz:
        case Mnemonic::Tbnz: return { reg(GeneralRegister::X3), immediate(5), label };
        default: return { reg(GeneralRegister::X3), label };
    }
}

/// A lowering whose prologue branches out of line, one far branch per path (IAssembler::farBranchTo()), and
/// whose finish binds each path's label after its words: what a function's trap sites and slow paths are to
/// the branches before them.
class FarPaths final: public isoline::compiler::arm64::IPseudoExpander
{
  public:
    explicit FarPaths(std::vector<FarPath> paths, FarBranchCount count = FarBranchCount::Fixed):
        _paths { std::move(paths) }, _count { count }
    {
    }

    void prologue(isoline::compiler::arm64::IAssembler& assembler) override
    {
        _labels.clear();
        for (auto const& path: _paths)
        {
            _labels.push_back(assembler.label());
            assembler.farBranchTo(path.mnemonic, operandsOf(path), _labels.back());
        }
        if (_count == FarBranchCount::GrowsPerCall)
            for ([[maybe_unused]] auto const call: std::views::iota(uint32_t { 0 }, _calls))
                assembler.farBranchTo(_paths.front().mnemonic, operandsOf(_paths.front()), _labels.front());
        ++_calls;
    }

    void beginBody() override {}

    void enterBlock(isoline::compiler::arm64::IAssembler& /*assembler*/, BlockId /*block*/) override {}

    [[nodiscard]] bool entersWithCode(BlockId /*block*/) const override { return false; }

    void expand(isoline::compiler::arm64::IAssembler& /*assembler*/,
                uint32_t /*instruction*/,
                Pseudo /*pseudo*/,
                std::span<MachineOperand const> /*operands*/) override
    {
    }

    void finish(isoline::compiler::arm64::IAssembler& assembler) override
    {
        for (auto const [index, path]: core::views::enumerate(_paths))
        {
            for ([[maybe_unused]] auto const word: std::views::iota(int64_t { 0 }, path.words))
                assembler.emit(Mnemonic::Isb, {});
            if (path.binding == LabelBinding::Bound)
                assembler.bind(_labels[index]);
        }
    }

  private:
    std::vector<FarPath> _paths;
    FarBranchCount _count;
    uint32_t _calls = 0;
    std::vector<isoline::compiler::arm64::LocalLabel> _labels;
};

/// The first word of @p mnemonic with @p operands, its label @p displacement bytes on: encoded on its own.
std::string wordTo(Mnemonic mnemonic, std::span<MachineOperand const> operands, int64_t displacement)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto const labels = std::to_array({ buffer.createLabel() });
    REQUIRE(isoline::compiler::arm64::encode(mnemonic, operands, EncodeLabels { .blocks = labels }, buffer)
                .has_value());
    buffer.emit(std::vector<uint8_t>(static_cast<std::size_t>(displacement - 4), uint8_t { 0 }));
    buffer.bind(labels[0]);
    REQUIRE(buffer.resolve().has_value());
    return isoline::compiler::arm64::hexOf(buffer.bytes().first(4));
}

/// The far branch @p lowering's prologue emits in @p form, encoded with its labels bound by its finish.
/// @return The code; or the code buffer's refusal.
std::expected<std::vector<uint8_t>, isoline::compiler::CompileError> encodedFarPaths(FarPaths& lowering,
                                                                                     BranchForm form)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto inner = BufferAssembler { buffer, {}, memory };
    auto const forms = std::to_array({ form });
    auto far = isoline::compiler::arm64::FarBranchAssembler { inner, forms, nullptr };
    lowering.prologue(far);
    lowering.finish(far);
    CHECK(far.farBranches() == 1);
    return buffer.resolve().transform(
        [&] { return std::vector<uint8_t>(buffer.bytes().begin(), buffer.bytes().end()); });
}

} // namespace

TEST_CASE("BranchLayout.relaxesOutOfLineBranchesPastTheirReach")
{
    // A branch to an out-of-line path or a trap site, laid out after the body, is relaxed exactly as a
    // block's: per far branch, by its own row's fixup range (Branch19 ±1 MiB, Branch14 ±32 KiB). tbz to the
    // first label, within its reach, stays short; cbz to a label 1 MiB on relaxes, and so do tbnz and b.cond,
    // whose labels follow it.
    // Encoded with those forms the code resolves, the body where the layout put it; every far branch short,
    // the code buffer refuses it, never truncating a displacement.
    auto function = Function {};
    auto const entry = function.block();
    function.filler(entry, 4);
    auto const leftOut = function.function.createBlock(Hotness::Normal); // not in the order: offset 0
    auto lowering = FarPaths { {
        { .mnemonic = Mnemonic::Tbz, .words = 0 },
        { .mnemonic = Mnemonic::CbzX, .words = ConditionalReach / 4 },
        { .mnemonic = Mnemonic::Tbnz, .words = TestReach / 4 },
        { .mnemonic = Mnemonic::BCond, .words = 16 },
    } };
    auto const order = function.order();
    auto const layout = uncancelledLayout(function.function, order, function.memory, &lowering);
    REQUIRE(layout.has_value());
    CHECK(layout->farForms
          == std::pmr::vector<BranchForm> {
              BranchForm::Short, BranchForm::Relaxed, BranchForm::Relaxed, BranchForm::Relaxed });
    CHECK(layout->codeBytes == 16);
    CHECK(layout->blockOffsets[std::to_underlying(entry)] == 0);
    CHECK(layout->blockOffsets[std::to_underlying(leftOut)] == 0);

    auto const encode = [&](std::span<BranchForm const> farForms) {
        auto buffer = CodeBuffer { function.memory };
        auto labels = std::vector<isoline::compiler::machine::CodeLabel> { buffer.createLabel() };
        auto assembler = BufferAssembler { buffer, labels, function.memory };
        auto const extent = isoline::compiler::arm64::emitFunctionWith(function.function,
                                                                       order,
                                                                       layout->forms,
                                                                       farForms,
                                                                       assembler,
                                                                       nullptr,
                                                                       function.memory,
                                                                       &lowering);
        CHECK(extent.bytes == layout->codeBytes);
        CHECK(buffer.labelOffset(labels[0]) == extent.start);
        return buffer.resolve();
    };
    CHECK(encode(layout->farForms).has_value());
    auto const allShort = std::vector<BranchForm>(layout->farForms.size(), BranchForm::Short);
    auto const unrelaxed = encode(allShort);
    REQUIRE_FALSE(unrelaxed.has_value());
    CHECK(unrelaxed.error().code == CompileErrorCode::BranchOutOfRange);
}

TEST_CASE("BranchLayout.aStubsLongChainFallsBackToAllRelaxed")
{
    // A stub's far branches relax to a fixed point as a function's branches do. After one within its reach,
    // a chain: the last branch is out of reach by one instruction, and each one before it once the next is
    // relaxed. Three take three passes, and the near one stays short; twenty have no fixed point within
    // MaximumRelaxationPasses, so every one is relaxed, the near one too.
    auto const formsOf = [](int64_t count) {
        auto paths = std::vector<FarPath> { { .mnemonic = Mnemonic::Tbz, .words = 0 } };
        for (auto const index: std::views::iota(int64_t { 0 }, count))
            paths.push_back(
                { .mnemonic = Mnemonic::Tbz, .words = index == 0 ? (TestReach / 4) - (2 * count) + 1 : 2 });
        auto lowering = FarPaths { std::move(paths) };
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const forms = isoline::compiler::arm64::layoutStubBranches(
            [&](isoline::compiler::arm64::IAssembler& assembler, isoline::compiler::arm64::LocalLabel entry) {
                assembler.bind(entry);
                lowering.prologue(assembler);
                lowering.finish(assembler);
            },
            memory);
        return std::vector<BranchForm>(forms.begin(), forms.end());
    };
    CHECK(
        formsOf(3)
        == std::vector { BranchForm::Short, BranchForm::Relaxed, BranchForm::Relaxed, BranchForm::Relaxed });
    CHECK(formsOf(20) == std::vector<BranchForm>(21, BranchForm::Relaxed));
}

TEST_CASE("BranchLayout.relaxedFarBranchesBranchWhereTheShortOneWould")
{
    // A far branch's relaxed form is the inverse over a b to the same label, for every relaxable row: the
    // layout relaxes a tbz or tbnz 512 KiB short of its label and keeps a b.cond, cbz or cbnz short; encoded,
    // the short form is the row itself to the label, and the relaxed one the inverse row (b.ne's inverse
    // b.eq) skipping exactly the b (displacement 8), then a b to the label.
    for (auto const& row: RelaxationTable)
    {
        INFO(isoline::compiler::arm64::encodingRow(row.branch).name);
        auto function = Function {};
        std::ignore = function.block();
        auto lowering = FarPaths { { { .mnemonic = row.branch, .words = ConditionalReach / 8 } } };
        auto const order = function.order();
        auto const layout = uncancelledLayout(function.function, order, function.memory, &lowering);
        REQUIRE(layout.has_value());
        REQUIRE(layout->farForms.size() == 1);
        auto const reachesHalfAMebibyte = row.branch != Mnemonic::Tbz && row.branch != Mnemonic::Tbnz;
        CHECK(layout->farForms[0] == (reachesHalfAMebibyte ? BranchForm::Short : BranchForm::Relaxed));

        // 1'022 words after the branch: the label 4'092 bytes past the short form, 4'092 past the relaxed b.
        auto const path = FarPath { .mnemonic = row.branch, .words = 1'022 };
        auto near = FarPaths { { path } };
        auto const operands = operandsOf(path);
        auto const shortCode = encodedFarPaths(near, BranchForm::Short);
        REQUIRE(shortCode.has_value());
        CHECK(shortCode->size() == 4 + 4'088);
        CHECK(isoline::compiler::arm64::hexOf(std::span { *shortCode }.first(4))
              == wordTo(row.branch, operands, 4'092));
        auto const relaxedCode = encodedFarPaths(near, BranchForm::Relaxed);
        REQUIRE(relaxedCode.has_value());
        CHECK(relaxedCode->size() == 8 + 4'088);
        auto inverseOperands = operands;
        if (row.inversion == isoline::compiler::arm64::Inversion::Condition)
            inverseOperands.front() = immediate(std::to_underlying(ConditionCode::Equal));
        CHECK(isoline::compiler::arm64::hexOf(std::span { *relaxedCode }.first(4))
              == wordTo(row.inverse, inverseOperands, 8));
        CHECK(isoline::compiler::arm64::hexOf(std::span { *relaxedCode }.subspan(4, 4)) == "ff 03 00 14");
    }
}

TEST_CASE("BranchLayout.assemblersNoLayoutDrivesEmitFarBranchesShort")
{
    // An assembler no layout drives emits a far branch as it is, as branchTo() does: one word, the row itself
    // to the label.
    auto const path = FarPath { .mnemonic = Mnemonic::CbzX, .words = 1 };
    auto const operands = operandsOf(path);
    auto sizing = isoline::compiler::arm64::SizingAssembler {};
    sizing.farBranchTo(path.mnemonic, operands, sizing.label());
    CHECK(sizing.offset() == 4);
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto assembler = BufferAssembler { buffer, {}, memory };
    auto const label = assembler.label();
    assembler.farBranchTo(path.mnemonic, operands, label);
    assembler.emit(Mnemonic::Isb, {});
    assembler.bind(label);
    REQUIRE(buffer.resolve().has_value());
    CHECK(isoline::compiler::arm64::hexOf(buffer.bytes().first(4)) == wordTo(path.mnemonic, operands, 8));
}

TEST_CASE("BranchLayout.relaxesAFarBranchThatAlwaysBranchesIntoItsB")
{
    // b.al and b.nv (which A64 executes as al) always branch and have no inverse: past their reach, a far one
    // relaxes into the b alone, one word as its short form is. Both labels lie 1 MiB + 8 past their branch,
    // at 0 and 4.
    auto function = Function {};
    std::ignore = function.block();
    auto lowering = FarPaths { {
        { .mnemonic = Mnemonic::BCond, .words = ConditionalReach / 4, .condition = ConditionCode::Always },
        { .mnemonic = Mnemonic::BCond, .words = 1, .condition = ConditionCode::Never },
    } };
    auto const order = function.order();
    auto const layout = uncancelledLayout(function.function, order, function.memory, &lowering);
    REQUIRE(layout.has_value());
    CHECK(layout->farForms == std::pmr::vector<BranchForm> { BranchForm::Relaxed, BranchForm::Relaxed });
    auto buffer = CodeBuffer { function.memory };
    auto const labels = std::to_array({ buffer.createLabel() });
    auto inner = BufferAssembler { buffer, labels, function.memory };
    std::ignore = isoline::compiler::arm64::emitFunctionWith(function.function,
                                                             order,
                                                             layout->forms,
                                                             layout->farForms,
                                                             inner,
                                                             nullptr,
                                                             function.memory,
                                                             &lowering);
    REQUIRE(buffer.resolve().has_value());
    CHECK(buffer.offset() == 8 + ConditionalReach + 4);
    CHECK(isoline::compiler::arm64::hexOf(buffer.bytes().first(8))
          == "02 00 04 14 02 00 04 14"); // b #0x100008
}

TEST_CASE("BranchLayout.relaxingABlockBranchPushesAFarBranchOutOfReach")
{
    // The prologue's cbz reaches its label exactly (1 MiB − 4) past a body whose tbz reaches its block 32 KiB
    // on, one word too far: the first pass relaxes the tbz, which grows the body by a word and so moves the
    // label out of the cbz's reach; the second relaxes the cbz; the third changes nothing.
    auto function = Function {};
    auto const entry = function.block();
    auto const gap = function.block();
    auto const target = function.block();
    auto const branch = function.branch(entry, Mnemonic::Tbz, target);
    function.filler(gap, (TestReach / 4) - 1);
    function.filler(target, 1);
    // The cbz at 0, then the body from 4 (TestReach + 4 bytes while the tbz is short): the label at 1 MiB
    // − 4.
    auto lowering =
        FarPaths { { { .mnemonic = Mnemonic::CbzX, .words = (ConditionalReach - TestReach - 12) / 4 } } };
    auto const order = function.order();
    auto const layout = uncancelledLayout(function.function, order, function.memory, &lowering);
    REQUIRE(layout.has_value());
    CHECK(layout->forms[branch] == BranchForm::Relaxed);
    CHECK(layout->farForms == std::pmr::vector<BranchForm> { BranchForm::Relaxed });
    CHECK(layout->passes == 3);
    CHECK(layout->codeBytes == TestReach + 8);

    auto buffer = CodeBuffer { function.memory };
    auto labels = std::vector<isoline::compiler::machine::CodeLabel> {};
    for ([[maybe_unused]] auto const block: function.blocks)
        labels.push_back(buffer.createLabel());
    auto assembler = BufferAssembler { buffer, labels, function.memory };
    std::ignore = isoline::compiler::arm64::emitFunctionWith(function.function,
                                                             order,
                                                             layout->forms,
                                                             layout->farForms,
                                                             assembler,
                                                             nullptr,
                                                             function.memory,
                                                             &lowering);
    CHECK(buffer.resolve().has_value());
}

TEST_CASE("Contract.BranchLayout.farBranchToALabelNeverBound", "[.contract]")
{
    // Every far branch's label is bound by the function's end: one never bound has no offset to branch to.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    std::ignore = function.block();
    auto lowering =
        FarPaths { { { .mnemonic = Mnemonic::CbzX, .words = 1, .binding = LabelBinding::Unbound } } };
    auto const order = function.order();
    std::ignore = uncancelledLayout(function.function, order, function.memory, &lowering);
    FAIL("SURVIVED: a far branch to a label never bound");
}

TEST_CASE("Contract.BranchLayout.farBranchesCountTheSameEveryPass", "[.contract]")
{
    // A pass counts the same far branches whatever their forms: a lowering that emits one more each pass
    // would leave the forms of one pass to the branches of another.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    std::ignore = function.block();
    auto lowering = FarPaths { { { .mnemonic = Mnemonic::CbzX, .words = ConditionalReach / 4 } },
                               FarBranchCount::GrowsPerCall };
    auto const order = function.order();
    std::ignore = uncancelledLayout(function.function, order, function.memory, &lowering);
    FAIL("SURVIVED: a far branch more in the second pass than in the first");
}

TEST_CASE("Contract.BranchLayout.farBranchWithoutAForm", "[.contract]")
{
    // Emitted without a layout watching, every far branch has its form: one past the forms was never laid
    // out.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    std::ignore = function.block();
    auto lowering = FarPaths { { { .mnemonic = Mnemonic::CbzX, .words = 1 } } };
    auto const order = function.order();
    auto sizing = isoline::compiler::arm64::SizingAssembler {};
    std::ignore = isoline::compiler::arm64::emitFunctionWith(
        function.function, order, {}, {}, sizing, nullptr, function.memory, &lowering);
    FAIL("SURVIVED: a far branch past its layout's forms");
}

TEST_CASE("BranchLayout.recordsTakeNoBytes")
{
    // What an emission records of a frame is no code: the sizing pass's offset stays.
    auto sizing = isoline::compiler::arm64::SizingAssembler {};
    sizing.emitCode(std::array { std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 } });
    REQUIRE(sizing.offset() == 4);
    sizing.recordFrame(isoline::compiler::ReturnAddressSigning::None);
    sizing.recordUnwind(isoline::compiler::UnwindOperation::AllocateSmall, 0, 16);
    sizing.recordReturnAddress(0);
    CHECK(sizing.offset() == 4);
}

TEST_CASE("Contract.BranchLayout.farFormWithoutABranch", "[.contract]")
{
    // Emitted without a layout watching, every form has its far branch: forms left over belong to another
    // function, or another lowering.
    isoline::runtime::testing::endAtContractViolation();
    auto function = Function {};
    std::ignore = function.block();
    auto lowering = FarPaths { { { .mnemonic = Mnemonic::CbzX, .words = 1 } } };
    auto const order = function.order();
    auto sizing = isoline::compiler::arm64::SizingAssembler {};
    auto const farForms = std::to_array({ BranchForm::Short, BranchForm::Short });
    std::ignore = isoline::compiler::arm64::emitFunctionWith(
        function.function, order, {}, farForms, sizing, nullptr, function.memory, &lowering);
    FAIL("SURVIVED: a far form no branch took");
}

TEST_CASE("BranchLayout.rawCodeSizesAndPassesThrough")
{
    // Raw code (a row's encoded sequence, IAssembler::emitCode()) takes its bytes in the sizing pass, and a
    // far branch assembler hands it to the assembler it wraps unchanged.
    auto const code = std::to_array<std::byte>({ std::byte { 0x1F },
                                                 std::byte { 0x20 },
                                                 std::byte { 0x03 },
                                                 std::byte { 0xD5 },
                                                 std::byte { 0x1F },
                                                 std::byte { 0x20 },
                                                 std::byte { 0x03 },
                                                 std::byte { 0xD5 } });
    auto sizing = isoline::compiler::arm64::SizingAssembler {};
    sizing.emitCode(code);
    CHECK(sizing.offset() == code.size());
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = CodeBuffer { memory };
    auto inner = BufferAssembler { buffer, {}, memory };
    auto far = isoline::compiler::arm64::FarBranchAssembler { inner, {}, nullptr };
    far.emitCode(code);
    CHECK(far.offset() == code.size());
    REQUIRE(buffer.resolve().has_value());
    CHECK(std::ranges::equal(
        buffer.bytes(), code, {}, {}, [](std::byte byte) { return std::to_integer<uint8_t>(byte); }));
}
