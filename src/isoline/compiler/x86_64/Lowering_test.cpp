// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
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

#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/ParallelMoves.hpp>
#include <isoline/compiler/testing/DispatchSamples.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/CanonicalEpilogue.hpp>
#include <isoline/compiler/x86_64/testing/Evaluator.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/StepGuards.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

namespace
{

/// A compile that is not cancelled, for the encoder's polls.
isoline::compiler::CompileCancellation const notCancelled {};
/// notCancelled, as the encoder asks it.
isoline::compiler::CancellationInterruption const running { notCancelled };

using isoline::binary::FuncType;
using isoline::binary::testing::call;
using isoline::binary::testing::code;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::memoryAccess;
using isoline::compiler::SpectreGuard;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::testing::EdgeOutcome;
using isoline::compiler::machine::BlockId;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CodeLabel;
using isoline::compiler::machine::FrameLayout;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::ModuleLabels;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::VirtualRegister;
using isoline::compiler::translation::testing::Bytes;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::x86_64::Assembler;
using isoline::compiler::x86_64::CallConventions;
using isoline::compiler::x86_64::ConditionFlags;
using isoline::compiler::x86_64::FloatWidth;
using isoline::compiler::x86_64::FunctionEmitter;
using isoline::compiler::x86_64::IntegerWidth;
using isoline::compiler::x86_64::Mnemonic;
using isoline::compiler::x86_64::Writer;
using isoline::compiler::x86_64::testing::evaluate;
using isoline::compiler::x86_64::testing::findRun;
using isoline::compiler::x86_64::testing::joined;
using isoline::compiler::x86_64::testing::MemoryMinimums;
using isoline::compiler::x86_64::testing::namesOf;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::runtime::TrapCode;
namespace x64 = isoline::compiler::x86_64;
namespace runtime = isoline::runtime;

using Names = std::vector<std::string_view>;

/// A scratch function one sequence is written into.
struct Scratch
{
    std::pmr::monotonic_buffer_resource memory {};
    MachineFunction function { memory };
    BlockId block = function.createBlock(Hotness::Normal);
    Writer writer { function, block };
};

/// The address @p address names after @p evaluation: base + index + displacement.
uint64_t effectiveOf(isoline::compiler::x86_64::testing::Evaluation const& evaluation,
                     x64::GuardedAddress const& address)
{
    auto const index = address.index ? evaluation.valueOf(*address.index) : 0;
    return evaluation.valueOf(address.base) + index + static_cast<uint64_t>(address.displacement);
}

/// The conventions under a System V host.
CallConventions systemV()
{
    return CallConventions { .internal = x64::WasmInternalConvention,
                             .host = x64::SystemVConvention,
                             .floats = x64::AllocatableFloat };
}

/// The names @p write appends to a scratch block.
Names shapeOf(std::function<void(Writer const&)> const& write)
{
    auto scratch = Scratch {};
    write(scratch.writer);
    return namesOf(scratch.function, scratch.block);
}

/// The rows @p builder's function encodes to under @p options: selected, allocated, encoded and resolved.
std::vector<std::string_view> encodedNamesOf(ModuleBuilder const& builder,
                                             SelectionOptions const& options = {})
{
    auto const selected = selectOf(builder, options);
    auto const trace = x64::testing::encodedOf(*selected);
    return namesOf(std::span<x64::TraceEntry const> { trace });
}

/// A module of one function (param i32 i32 i32) with @p body and a memory of @p pages pages.
/// @param locals The function's locals past its parameters.
ModuleBuilder moduleOf(Bytes const& body,
                       uint64_t pages = 1,
                       std::vector<isoline::binary::ValueType> const& locals = {})
{
    auto builder = ModuleBuilder {};
    auto const i32 = isoline::binary::I32;
    builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
    builder.function(0, locals, body);
    builder.memory(isoline::binary::MemoryType {
        .limits = isoline::binary::Limits {
            .min = pages, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 } });
    return builder;
}

/// @p builder's function selected and allocated under the default limits (REQUIREd to allocate).
std::unique_ptr<x64::testing::Selected> allocatedOf(ModuleBuilder const& builder)
{
    auto selected = selectOf(builder);
    auto& memory = selected->translated->memory;
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto arena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = allocator.allocate(*selected->function,
                                          *selected->target,
                                          selected->translated->module->frameCost(selected->codeIndex),
                                          x64::testing::neverInterrupted,
                                          *arena);
    REQUIRE(frame.has_value());
    return selected;
}

/// The blocks of @p function's loops: every block that polls, and the loop header its back edge enters.
std::vector<BlockId> loopBlocksOf(MachineFunction const& function)
{
    auto blocks = std::vector<BlockId> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
    {
        auto const block = BlockId { index };
        auto const polls = std::ranges::any_of(function.instructions(block), [&](uint32_t instruction) {
            return function.instruction(instruction).opcode == x64::opcodeOf(x64::Pseudo::Poll);
        });
        if (!polls)
            continue;
        blocks.push_back(block);
        for (auto const& edge: function.edges(block))
            if (std::to_underlying(edge.target) <= index)
                blocks.push_back(edge.target);
    }
    return blocks;
}

/// A Return's operands where it returns nothing and pops nothing: its four result positions and its popped
/// bytes, Immediates.
inline constexpr auto ReturnOperands = std::to_array<isoline::compiler::machine::MachineOperand>(
    { x64::immediate(0), x64::immediate(0), x64::immediate(0), x64::immediate(0), x64::immediate(0) });

/// An encode-time harness: a function of one block, a buffer and an emitter over @p frame, its rows traced.
struct EncodeHarness
{
    explicit EncodeHarness(FrameLayout frame = FrameLayout { .totalBytes = 16 }): frame { frame } {}

    std::pmr::monotonic_buffer_resource memory {};
    MachineFunction function { memory };
    BlockId block = function.createBlock(Hotness::Normal);
    FrameLayout frame;
    CodeBuffer buffer { memory };
    std::vector<CodeLabel> blockLabels { buffer.createLabel() };
    std::vector<CodeLabel> functions { buffer.createLabel() };
    ModuleLabels labels { .functions = functions, .trapExit = buffer.createLabel() };
    std::pmr::vector<x64::TraceEntry> trace { &memory };
    Assembler assembler { buffer, blockLabels, &trace };
    FunctionEmitter emitter { assembler, function, frame, systemV(), labels, memory };

    [[nodiscard]] Names names() const
    {
        auto const all = namesOf(std::span<x64::TraceEntry const> { trace });
        return { all.begin(), all.end() };
    }
};

} // namespace

TEST_CASE("Lowering.switchTableClampsTheIndex")
{
    // br_table 0 1 2 inside three blocks: a jump table of three targets and the fallback.
    auto const body = code({ { 0x02, 0x40, 0x02, 0x40, 0x02, 0x40 },
                             localGet(0),
                             { 0x0E, 0x02, 0x00, 0x01, 0x02 },
                             { 0x0B, 0x0B, 0x0B } });
    SECTION("SpectreGuard::Enabled: cmovae to the fallback's entry before the table load")
    {
        auto const names = encodedNamesOf(moduleOf(body));
        INFO(joined(names));
        auto const clamped = Names { "Mov32RR", "Mov32RI",     "Cmp64RR", "Cmovcc64RR.ae",
                                     "Lea64RM", "Movsxd64M32", "Add64RR", "NotrackJmp" };
        CHECK(findRun(names, clamped).has_value());
    }
    SECTION("SpectreGuard::Disabled: a bound check branches to the fallback")
    {
        auto const names =
            encodedNamesOf(moduleOf(body), SelectionOptions { .spectre = SpectreGuard::Disabled });
        INFO(joined(names));
        auto const checked =
            Names { "Mov32RR", "Cmp32RI", "Jcc.ae", "Lea64RM", "Movsxd64M32", "Add64RR", "NotrackJmp" };
        CHECK(findRun(names, checked).has_value());
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Cmovcc64RR.ae" }));
    }
}

TEST_CASE("Lowering.countersAreAdjustedInPlace")
{
    // An execution-state counter is adjusted by one read-modify-write instruction, its amount the smallest
    // immediate that holds it, or a register past INT32_MAX.
    using x64::CounterAdjustment;
    using x64::IntegerWidth;
    using x64::Mnemonic;
    constexpr auto Past32 = uint64_t { std::numeric_limits<int32_t>::max() } + 1;
    struct Row
    {
        IntegerWidth width;
        CounterAdjustment adjustment;
        uint64_t amount;
        Mnemonic mnemonic;
        std::optional<int64_t> immediate;
    };
    auto const rows = std::to_array<Row>({
        { IntegerWidth::Bits32, CounterAdjustment::Subtract, 1, Mnemonic::Sub32MI8, 1 },
        { IntegerWidth::Bits32, CounterAdjustment::Add, 1, Mnemonic::Add32MI8, 1 },
        { IntegerWidth::Bits64, CounterAdjustment::Subtract, 127, Mnemonic::Sub64MI8, 127 },
        { IntegerWidth::Bits64, CounterAdjustment::Subtract, 128, Mnemonic::Sub64MI, 128 },
        { IntegerWidth::Bits64, CounterAdjustment::Add, 128, Mnemonic::Add64MI, 128 },
        { IntegerWidth::Bits32, CounterAdjustment::Add, 128, Mnemonic::Add32MI, 128 },
        { IntegerWidth::Bits32, CounterAdjustment::Subtract, 128, Mnemonic::Sub32MI, 128 },
        { IntegerWidth::Bits64,
          CounterAdjustment::Add,
          Past32 - 1,
          Mnemonic::Add64MI,
          int64_t { Past32 - 1 } },
        { IntegerWidth::Bits64, CounterAdjustment::Add, Past32, Mnemonic::Add64MR, std::nullopt },
        { IntegerWidth::Bits64, CounterAdjustment::Subtract, Past32, Mnemonic::Sub64MR, std::nullopt },
        { IntegerWidth::Bits32, CounterAdjustment::Add, Past32, Mnemonic::Add32MR, std::nullopt },
        { IntegerWidth::Bits32, CounterAdjustment::Subtract, Past32, Mnemonic::Sub32MR, std::nullopt },
    });
    for (auto const& row: rows)
    {
        INFO(row.amount);
        auto const step = x64::counterStepOf(row.width, row.adjustment, row.amount);
        CHECK(step.mnemonic == row.mnemonic);
        CHECK(step.immediate == row.immediate);
    }
}

TEST_CASE("Lowering.pollCountsDownWithoutWrapping")
{
    // A loop's back edge polls its countdown in a register: an interrupt (non-zero flag) and an empty
    // countdown each take the slow path, the empty one found by its decrement's borrow (sub 1, jb), which the
    // slow path undoes (add 1) before it stores the countdown; the entry polls the stored one, decremented
    // and tested in place.
    auto const names = encodedNamesOf(moduleOf(code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00, 0x0B } })));
    INFO(joined(names));
    auto const inRegister = Names { "Mov64RM", "Cmp8MI", "Jcc.ne", "Sub64RI8", "Jcc.b" };
    auto const stored = Names { "Mov64RM", "Cmp8MI", "Jcc.ne", "Sub64MI8", "Jcc.b" };
    CHECK(findRun(names, inRegister).has_value());
    CHECK(findRun(names, stored).has_value());
    // A stored poll in the body, not the prologue's: the same tests, in place too.
    auto late = ModuleBuilder {};
    late.type(FuncType {});
    late.function(0, {}, {});
    auto const inBody = encodedNamesOf(
        late, SelectionOptions { .rewrite = [](isoline::compiler::intermediate::Function& function) {
            auto replacement = isoline::compiler::intermediate::Function { function.memory() };
            auto builder = isoline::compiler::intermediate::Builder { replacement };
            builder.switchTo(builder.createBlock());
            auto const site = std::to_underlying(isoline::runtime::PollSite::LoopBackEdge);
            std::ignore = builder.emit(isoline::compiler::intermediate::Operation::PollStored,
                                       {},
                                       {},
                                       std::array { static_cast<uint64_t>(site) });
            builder.ret({});
            function = std::move(replacement);
        } });
    INFO(joined(inBody));
    CHECK(findRun(inBody, stored).has_value());
    CHECK_FALSE(std::ranges::contains(inBody, std::string_view { "Sub32MI8" }));
    // Its slow path undoes the borrow in place, and has no register to store: straight to the saves.
    CHECK(findRun(inBody, Names { "Add64MI8", "Sub64RI", "MovapsMR" }).has_value());
    // The slow path undoes an exhausted countdown's borrow (the interrupt's entry is past it), stores the
    // countdown, keeps what the host call clobbers but the poll's scratch (System
    // V: eight General registers, all sixteen Float ones, those whole), calls PollSlow, leaves on a failed
    // status, restores them and only then reloads the countdown, which may be one of them.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const kept = x64::pollKeptRegisters(systemV(), memory);
    auto const floats = static_cast<std::size_t>(std::ranges::count(
        kept, isoline::compiler::machine::RegisterClass::Float, &PhysicalRegister::registerClass));
    REQUIRE(kept.size() == 8 + 16);
    REQUIRE(floats == 16);
    auto slow = Names { "Add64RI8", "Mov64MR", "Sub64RI" };
    slow.insert(slow.end(), floats, "MovapsMR");
    slow.insert(slow.end(), kept.size() - floats, "Mov64MR");
    slow.insert(slow.end(), { "Mov64RR", "Mov64RR", "Mov64RI", "Mov64RM", "Call64M", "Test64RR", "Jcc.ne" });
    slow.insert(slow.end(), floats, "MovapsRM");
    slow.insert(slow.end(), kept.size() - floats, "Mov64RM");
    slow.insert(slow.end(), { "Add64RI", "Mov64RM", "Jmp" });
    CHECK(findRun(names, slow).has_value());
}

TEST_CASE("Lowering.aBackEdgeACallCoversTestsNoFlag")
{
    // #42 item 1: in Production code a loop that calls function 0 on every path charges its back edge (sub 1,
    // jb) but leaves the flag to the callee's entry poll: the only flag test left is the entry's, on the
    // stored countdown. Deterministic code tests it at the back edge too.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {});
    builder.function(0, {}, {});
    builder.function(0, {}, code({ { 0x03, 0x40 }, call(0), { 0x0C, 0x00, 0x0B } }));
    for (auto const mode:
         { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
    {
        auto const names =
            encodedNamesOf(builder, SelectionOptions { .translation = { .mode = mode, .codeIndex = 1 } });
        INFO(joined(names));
        auto const deterministic = mode == isoline::runtime::ExecutionMode::Deterministic;
        CHECK(std::ranges::count(names, std::string_view { "Cmp8MI" }) == (deterministic ? 2 : 1));
        CHECK(findRun(names, Names { "Sub64RI8", "Jcc.b" }).has_value());
    }
}

TEST_CASE("Lowering.loopValuesStayInRegistersAcrossThePoll")
{
    // Six i64 values carried around a loop, its countdown and its condition: more than the three registers
    // the host call preserves, fewer than the allocatable ones but the poll's scratch. As the poll clobbers
    // its scratch alone (the Safepoint convention: its slow path keeps the rest), no value of the loop goes
    // through a stack slot; a poll clobbering what the host call does would spill the values past rbx, r12
    // and r13 at every back edge.
    using namespace isoline::binary::testing;
    constexpr auto Carried = uint32_t { 6 };
    constexpr auto First = uint32_t { 3 }; // past the three i32 parameters
    auto initial = Bytes {};
    auto step = Bytes {};
    auto sum = code({ i32Const(0), localGet(First) });
    for (auto const local: std::views::iota(First, First + Carried))
    {
        initial = code({ initial, i64Const(local), localSet(local) });
        step = code({ step, localGet(local), i64Const(1), { 0x7C }, localSet(local) });
        if (local != First)
            sum = code({ sum, localGet(local), { 0x7C } });
    }
    auto builder = ModuleBuilder {};
    auto const i32 = isoline::binary::I32;
    builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
    builder.function(
        0,
        std::vector<isoline::binary::ValueType>(Carried, isoline::binary::I64),
        code({ initial, loop(code({ step, localGet(0), brIf(0) })), sum, memoryAccess(0x37, 3, 0) }));
    builder.memory(isoline::binary::MemoryType {
        .limits = isoline::binary::Limits {
            .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 } });
    auto const selected = allocatedOf(builder);
    // The loop: every block that polls, and the block its back edge enters. No move the allocator placed
    // there touches a stack slot.
    auto const& function = *selected->function;
    auto const loopBlocks = loopBlocksOf(function);
    REQUIRE(loopBlocks.size() >= 2);
    auto slotMoves = std::size_t { 0 };
    for (auto const block: loopBlocks)
        for (auto const instruction: function.instructions(block))
            for (auto const& move: function.movesBefore(instruction))
                if (move.from.kind == isoline::compiler::machine::LocationKind::Slot
                    || move.to.kind == isoline::compiler::machine::LocationKind::Slot)
                    ++slotMoves;
    CHECK(slotMoves == 0);
}

TEST_CASE("Lowering.innerLoopsLeaveTheValuesTheyDoNotTouchInTheirSlots")
{
    // An outer loop carries six i64 values that its inner loop neither reads nor writes; halfway through each
    // inner iteration five temporaries are live at once, with the inner loop's counter, bound, address and
    // countdown and the memory's base and bound. The six are evicted there, and an eviction inside a loop
    // that does not touch the value cuts it at the loop's entry: it rests in its slot for the whole inner
    // loop, stored once on the way in (base64's decoder stored six such values in every iteration and
    // reloaded them at the back edge). No move the allocator places in the inner loop's blocks touches a
    // slot.
    using namespace isoline::binary::testing;
    constexpr auto Values = uint32_t { 6 };
    constexpr auto Temporaries = uint32_t { 5 };
    constexpr auto Outer = uint32_t { 3 }; // past the three i32 parameters
    constexpr auto Counter = Outer + Values;
    auto initial = Bytes {};
    auto outerStep = Bytes {};
    auto sum = code({ i32Const(0), localGet(Outer) });
    for (auto const index: std::views::iota(uint32_t { 0 }, Values))
    {
        initial = code({ initial, i64Const(Outer + index), localSet(Outer + index) });
        outerStep =
            code({ outerStep, localGet(Outer + index), i64Const(1), { 0x7C }, localSet(Outer + index) });
        if (index != 0)
            sum = code({ sum, localGet(Outer + index), { 0x7C } });
    }
    // The address, then the temporaries pushed together (counter × 3, × 5, …) and summed: all live at once.
    auto temporaries = code({ localGet(2) });
    for (auto const index: std::views::iota(uint32_t { 0 }, Temporaries))
        temporaries = code({ temporaries,
                             localGet(Counter),
                             i32Const(static_cast<int32_t>((2 * index) + 3)),
                             { 0x6C } }); // i32.mul
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 1 }, Temporaries))
        temporaries = code({ temporaries, { 0x6A } });
    auto const innerLoop = loop(code({ temporaries,
                                       memoryAccess(0x36, 2, 0), // i32.store
                                       localGet(Counter),
                                       i32Const(1),
                                       { 0x6A },
                                       localSet(Counter),
                                       localGet(Counter),
                                       localGet(1),
                                       { 0x49 }, // i32.lt_u
                                       brIf(0) }));
    auto const outerLoop =
        loop(code({ i32Const(0), localSet(Counter), innerLoop, outerStep, localGet(0), brIf(0) }));
    auto locals = std::vector<isoline::binary::ValueType>(Values, isoline::binary::I64);
    locals.push_back(isoline::binary::I32);
    auto builder = ModuleBuilder {};
    auto const i32 = isoline::binary::I32;
    builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
    builder.function(0, std::move(locals), code({ initial, outerLoop, sum, memoryAccess(0x37, 3, 0) }));
    builder.memory(isoline::binary::MemoryType {
        .limits = isoline::binary::Limits {
            .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 } });
    auto const selected = allocatedOf(builder);
    auto const& function = *selected->function;
    // The inner loop: the polling block whose back edge enters the latest header, and the blocks from that
    // header to it (a loop is laid out contiguously from its header).
    auto header = std::optional<uint32_t> {};
    auto latch = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
    {
        auto const block = BlockId { index };
        auto const polls = std::ranges::any_of(function.instructions(block), [&](uint32_t instruction) {
            return function.instruction(instruction).opcode == x64::opcodeOf(x64::Pseudo::Poll);
        });
        if (!polls)
            continue;
        for (auto const& edge: function.edges(block))
            if (auto const target = std::to_underlying(edge.target);
                target <= index && (!header || target > *header))
            {
                header = target;
                latch = index;
            }
    }
    REQUIRE(header.has_value());
    auto slotMoves = std::size_t { 0 };
    for (auto const index: std::views::iota(*header, latch + 1))
        for (auto const instruction: function.instructions(BlockId { index }))
            for (auto const& move: function.movesBefore(instruction))
                if (move.from.kind == isoline::compiler::machine::LocationKind::Slot
                    || move.to.kind == isoline::compiler::machine::LocationKind::Slot)
                    ++slotMoves;
    CHECK(slotMoves == 0);
}

TEST_CASE("Lowering.aPollTakesOneRegisterFromItsLoop")
{
    // A poll's fast path needs one scratch register, for the interrupt flag's pointer (PollScratch): a loop
    // keeps every other allocatable register across it. Nine i64 values rotated into each other every
    // iteration, the loop's counter and the step countdown are eleven of the twelve, all live at the poll;
    // none is moved through a slot in the loop. (A poll that also clobbered rcx put one of them in a slot at
    // each back edge, and the ChaCha-style rounds of seqhash and xchacha20 shuffled theirs there.)
    using namespace isoline::binary::testing;
    constexpr auto Values = uint32_t { 9 };
    constexpr auto First = uint32_t { 3 }; // past the three i32 parameters
    static_assert(Values + 2 + 1 == x64::AllocatableGeneral.size());
    auto rotation = Bytes {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Values))
        rotation = code({ rotation,
                          localGet(First + index),
                          localGet(First + ((index + 1) % Values)),
                          { 0x7C }, // i64.add
                          localSet(First + index) });
    auto sum = code({ localGet(First) });
    for (auto const index: std::views::iota(uint32_t { 1 }, Values))
        sum = code({ sum, localGet(First + index), { 0x7C } });
    auto const body = code({ loop(code({ rotation,
                                         localGet(0),
                                         i32Const(1),
                                         { 0x6B }, // i32.sub
                                         localSet(0),
                                         localGet(0),
                                         brIf(0) })),
                             i32Const(0),
                             sum,
                             memoryAccess(0x37, 3, 0) });
    auto const selected =
        allocatedOf(moduleOf(body, 1, std::vector<isoline::binary::ValueType>(Values, isoline::binary::I64)));
    auto const& function = *selected->function;
    auto const loopBlocks = loopBlocksOf(function);
    REQUIRE(loopBlocks.size() >= 2);
    auto slotMoves = std::size_t { 0 };
    for (auto const block: loopBlocks)
        for (auto const instruction: function.instructions(block))
            for (auto const& move: function.movesBefore(instruction))
                if (move.from.kind == isoline::compiler::machine::LocationKind::Slot
                    || move.to.kind == isoline::compiler::machine::LocationKind::Slot)
                    ++slotMoves;
    CHECK(slotMoves == 0);
}

TEST_CASE("Lowering.loopsCarryTheirValuesWithoutMoves")
{
    // A loop's values, its step countdown among them, take registers that last the whole iteration: no move
    // the allocator places in the loop's blocks, and no register copy between two registers there but the
    // row's (a two-address operation whose source stays live). The countdown is copied into the poll's
    // register: its parameter takes one the poll does not clobber (its loop partner's), so the copy is onto
    // itself and the back edge moves nothing.
    using namespace isoline::binary::testing;
    constexpr auto I = uint32_t { 3 }; // the first local, past the three i32 parameters
    constexpr auto Sum = I + 1;
    struct Row
    {
        std::string_view name;
        Bytes body;
        std::size_t copies; ///< Register copies between two registers left in the loop.
    };
    auto const rows = std::to_array<Row>({
        { .name = "a loop storing a byte at a stride (sieve's inner loop)",
          .body = loop(code({ localGet(2),
                              localGet(I),
                              { 0x6A },
                              i32Const(0),
                              memoryAccess(0x3A, 0, 0),
                              localGet(I),
                              localGet(1),
                              { 0x6A },
                              localSet(I),
                              localGet(I),
                              localGet(0),
                              { 0x49 },
                              brIf(0) })),
          // The address's add is a lea: the base, which stays live, is not copied.
          .copies = 0 },
        { .name = "a loop summing its counter",
          .body = code({ loop(code({ localGet(Sum),
                                     localGet(I),
                                     { 0x6A },
                                     localSet(Sum),
                                     localGet(I),
                                     i32Const(1),
                                     { 0x6A },
                                     localSet(I),
                                     localGet(I),
                                     localGet(0),
                                     { 0x49 },
                                     brIf(0) })),
                         i32Const(0),
                         localGet(Sum),
                         memoryAccess(0x36, 2, 0) }),
          .copies = 0 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const selected = allocatedOf(
            moduleOf(row.body, 1, std::vector<isoline::binary::ValueType>(2, isoline::binary::I32)));
        auto const& function = *selected->function;
        auto const loopBlocks = loopBlocksOf(function);
        REQUIRE(loopBlocks.size() >= 2);
        auto moves = std::size_t { 0 };
        auto copies = std::size_t { 0 };
        for (auto const block: loopBlocks)
            for (auto const instruction: function.instructions(block))
            {
                moves += function.movesBefore(instruction).size();
                auto const operands = function.operands(instruction);
                if (selected->target->copiesRegister(function.instruction(instruction).opcode)
                    && operands.size() == 2 && operands[0] != operands[1]
                    && std::get<isoline::compiler::machine::RegisterOperand>(operands[0]).name
                           != std::get<isoline::compiler::machine::RegisterOperand>(operands[1]).name)
                    ++copies;
            }
        CHECK(moves == 0);
        CHECK(copies == row.copies);
    }
}

namespace
{

/// Where the rel32 jcc or jmp traced at @p entry of @p encoding lands; none for any other row.
[[nodiscard]] std::optional<uint64_t> jumpTargetOf(x64::testing::Encoding const& encoding,
                                                   x64::TraceEntry const& entry)
{
    auto length = uint64_t { 0 };
    if (entry.mnemonic == Mnemonic::Jcc)
        length = 6;
    else if (entry.mnemonic == Mnemonic::Jmp)
        length = 5;
    if (length == 0)
        return std::nullopt;
    REQUIRE(entry.offset + length <= encoding.bytes.size());
    auto displacement = uint32_t { 0 };
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 4 }))
        displacement |= uint32_t { encoding.bytes[entry.offset + length - 4 + index] } << (8U * index);
    return entry.offset + length
           + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(displacement)));
}

} // namespace

TEST_CASE("Lowering.everyExitIsCanonical")
{
    // Every way a function leaves: each return through the canonical epilogue (an unwinder recognizes it
    // anywhere in it), every pop part of one; each exit taken before the pushes from the pre-frame range,
    // whose description pops nothing the prologue did not push, and none taken after them from it. Bodies
    // with several returns, traps (a shared site, one with a subject), a frame past a page, and the entry's
    // poll and charge.
    auto const many = std::vector<Bytes> {
        // block block block (br_table 0 1 2) return end return end end: three returns.
        code({ { 0x02, 0x40, 0x02, 0x40, 0x02, 0x40 },
               localGet(0),
               { 0x0E, 0x02, 0x00, 0x01, 0x02, 0x0B, 0x0F, 0x0B, 0x0F, 0x0B } }),
        // if (unreachable) end; i32.div_s; drop.
        code({ localGet(0), { 0x04, 0x40, 0x00, 0x0B }, localGet(1), localGet(2), { 0x6D, 0x1A } }),
    };
    auto const i32 = isoline::binary::I32;
    for (auto const& [index, locals]:
         std::to_array<std::pair<std::size_t, std::size_t>>({ { 0, 0 }, { 1, 0 }, { 0, 5'000 } }))
    {
        CAPTURE(index, locals);
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { i32, i32, i32 }, .results = {} });
        builder.function(0, std::vector<isoline::binary::ValueType>(locals, i32), many[index]);
        auto const selected = selectOf(builder);
        auto const returns = std::ranges::count(namesOf(*selected->function), std::string_view { "return" });
        auto const encoding = x64::testing::encodingOf(*selected);
        REQUIRE(encoding.frames.size() == 2);
        auto const& function = encoding.frames[0];
        auto const& preFrame = encoding.frames[1];
        CHECK(preFrame.prologueBytes == 0);
        REQUIRE(function.functionOffset + function.functionBytes == preFrame.functionOffset);
        auto const epilogue = x64::testing::canonicalEpilogueOf(
            std::span { encoding.unwindRecords }.subspan(function.firstRecord, function.recordCount));
        auto const prologueEnd = uint64_t { function.functionOffset } + function.prologueBytes;
        auto const bodyEnd = uint64_t { preFrame.functionOffset };
        auto rets = std::size_t { 0 };
        auto epilogueBytes = std::vector<std::pair<uint64_t, uint64_t>> {};
        for (auto const& entry: encoding.trace)
        {
            CAPTURE(entry.offset, x64::encodingRow(entry.mnemonic).name);
            if (entry.mnemonic == Mnemonic::Ret)
            {
                ++rets;
                // In the function's range, the canonical epilogue ending here.
                REQUIRE(entry.offset + 1 >= epilogue.size());
                auto const start = entry.offset + 1 - epilogue.size();
                CHECK(start >= prologueEnd);
                CHECK(entry.offset < bodyEnd);
                CHECK(std::ranges::equal(std::span { encoding.bytes }.subspan(start, epilogue.size()),
                                         epilogue));
                epilogueBytes.emplace_back(start, entry.offset + 1);
            }
            auto const target = jumpTargetOf(encoding, entry);
            if (!target || *target >= encoding.bytes.size())
                continue; // the trap exit, the other functions: bound after the code
            auto const inPreFrame = [&](uint64_t offset) {
                return offset >= preFrame.functionOffset;
            };
            // A frame that pushes and allocates nothing past rbp's is described as its pre-frame range is,
            // all of it.
            auto const prePushEnd = function.recordCount > 2 ? prologueEnd : bodyEnd;
            auto const inPrologue = [&](uint64_t offset) {
                return offset >= function.functionOffset && offset < prePushEnd;
            };
            if (inPrologue(entry.offset) || inPreFrame(entry.offset))
                CHECK((inPrologue(*target) || inPreFrame(*target)));
            else
                CHECK_FALSE(inPreFrame(*target));
        }
        CHECK(std::cmp_equal(rets, returns));
        CHECK(rets != 0);
        // Every pop lies in an epilogue: no other instruction moves rsp back past the pushes.
        for (auto const& entry: encoding.trace)
            if (entry.mnemonic == Mnemonic::Pop64R)
                CHECK(std::ranges::any_of(epilogueBytes, [&](auto const& range) {
                    return entry.offset >= range.first && entry.offset < range.second;
                }));
    }
}

TEST_CASE("Lowering.epiloguesReachThePushesFromRsp")
{
    // An epilogue moves rsp back to the pushes from rsp itself: `add rsp, k` over the k bytes the prologue
    // allocated below them, nothing where it allocated none; never `lea rsp, [rbp − 8n]`, an rsp written from
    // the frame pointer just before the pops and the ret that read through it (#248: shootout-fib2 15 %
    // slower on Zen 5). Frames without pushes, with pushes (a value kept across a call), and past a page.
    auto const i32 = isoline::binary::I32;
    struct Row
    {
        std::size_t locals; ///< The function's i32 locals.
        Bytes body;         ///< Its body, of (param i32) (result i32).
    };
    auto const rows = std::to_array<Row>({
        { .locals = 0, .body = localGet(0) },
        { .locals = 0, .body = code({ localGet(0), localGet(0), { 0x10, 0x00, 0x6A } }) },
        { .locals = 5'000, .body = localGet(0) },
    });
    auto allocatedFrames = std::size_t { 0 };
    auto bareFrames = std::size_t { 0 };
    for (auto const& [index, row]: core::views::enumerate(rows))
    {
        CAPTURE(index);
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { i32 }, .results = { i32 } });
        builder.function(0, std::vector<isoline::binary::ValueType>(row.locals, i32), row.body);
        auto const selected = selectOf(builder);
        auto const encoding = x64::testing::encodingOf(*selected);
        REQUIRE_FALSE(encoding.frames.empty());
        auto const& function = encoding.frames[0];
        auto const records =
            std::span { encoding.unwindRecords }.subspan(function.firstRecord, function.recordCount);
        auto const pushes = std::ranges::count_if(records, [](auto const& record) {
            return record.operation == isoline::compiler::UnwindOperation::PushNonvolatile;
        });
        auto const allocated =
            isoline::compiler::frameBodyBytes(records) - (uint64_t { 8 } * static_cast<uint64_t>(pushes - 1));
        ++(allocated != 0 ? allocatedFrames : bareFrames);
        auto const& trace = encoding.trace;
        auto returns = std::size_t { 0 };
        for (auto const [at, entry]: core::views::enumerate(trace))
        {
            if (entry.mnemonic != Mnemonic::Ret)
                continue;
            ++returns;
            // The pops before the ret, rbp's included; then what moved rsp to them.
            auto first = at;
            while (first != 0 && trace[first - 1].mnemonic == Mnemonic::Pop64R)
                --first;
            CHECK(std::cmp_equal(at - first, pushes));
            REQUIRE(first != 0);
            CHECK(trace[first - 1].mnemonic != Mnemonic::Lea64RM);
            CHECK((trace[first - 1].mnemonic == Mnemonic::Add64RI) == (allocated != 0));
        }
        CHECK(returns != 0);
    }
    CHECK(allocatedFrames != 0);
    CHECK(bareFrames != 0);
}

namespace
{
/// What the leaf tests read of an encoding, kept past the arena it was made in.
struct EncodedFunction
{
    Names names;                ///< The rows, in order.
    std::vector<uint8_t> bytes; ///< Their bytes.
    uint64_t frameBytes = 0;    ///< The frame the allocator laid out.
};

/// Function @p codeIndex encoded, of a module whose function 0 calls function 1, a leaf of body @p leaf.
[[nodiscard]] EncodedFunction encodedInCallingModule(uint32_t codeIndex, Bytes const& leaf = localGet(0))
{
    auto const i32 = isoline::binary::I32;
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { i32 }, .results = { i32 } });
    builder.function(0, {}, code({ localGet(0), call(1) }));
    builder.function(0, { i32 }, leaf);
    auto options = SelectionOptions {};
    options.translation.codeIndex = codeIndex;
    auto const selected = selectOf(builder, options);
    auto const encoding = x64::testing::encodingOf(*selected);
    return EncodedFunction { .names = namesOf(std::span<x64::TraceEntry const> { encoding.trace }),
                             .bytes = encoding.bytes,
                             .frameBytes = encoding.frame.totalBytes };
}

/// A leaf's body that keeps @p values distinct i32s live at once: each computed from the one before and
/// left on the stack, then all added up.
[[nodiscard]] Bytes manyLiveValues(int32_t values)
{
    auto body = Bytes {};
    auto const append = [&](Bytes const& piece) {
        std::ranges::copy(piece, std::back_inserter(body));
    };
    for (auto const value: std::views::iota(0, values))
        append(code({ localGet(1), localGet(0), { 0x6C }, i32Const(value + 1), { 0x73, 0x22, 0x01 } }));
    for ([[maybe_unused]] auto const addition: std::views::iota(1, values))
        append({ 0x6A });
    return body;
}

/// Whether @p function reads the native stack floor: mov rax, [r15 + floor] or cmp rsp, [r15 + floor].
[[nodiscard]] bool checksNativeStack(EncodedFunction const& function)
{
    auto const floor = static_cast<uint8_t>(
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::NativeStackFloor).offset);
    auto const reads = [&](std::array<uint8_t, 4> const& instruction) {
        return !std::ranges::search(function.bytes, instruction).empty();
    };
    return reads({ 0x49, 0x8b, 0x47, floor }) || reads({ 0x49, 0x3b, 0x67, floor });
}
} // namespace

TEST_CASE("Lowering.leafChecksItsFrameWithoutCharging")
{
    // A function that runs no other code while its frame lives (FrameAccounting::CheckedOnly) tests the two
    // counts where a charge would trap and stores neither: the call depth left against 0, the stack values
    // left against the frame's cost. Nothing is given back before its ret. Its caller charges and releases.
    auto const has = [](Names const& names, Names const& run) {
        return !std::ranges::search(names, run).empty();
    };
    auto const check = Names { "Mov32RM", "Test32RR", "Jcc.e", "Mov64RI", "Cmp64RM", "Jcc.a" };
    auto const charge = Names { "Sub32MI8", "Jcc.b", "Sub64MI8", "Jcc.b" };
    auto const release = Names { "Add32MI8", "Add64MI8" };

    auto const leaf = encodedInCallingModule(1).names;
    CAPTURE(leaf);
    CHECK(has(leaf, check));
    CHECK_FALSE(has(leaf, charge));
    CHECK_FALSE(has(leaf, release));

    auto const caller = encodedInCallingModule(0).names;
    CAPTURE(caller);
    CHECK_FALSE(has(caller, check));
    CHECK(has(caller, charge));
    CHECK(has(caller, release));
}

TEST_CASE("Lowering.aSmallCheckedFrameHasNoNativeCheck")
{
    // A leaf's frame within machine::UncheckedLeafFrameBytes needs no native stack check of its own: every
    // way into it ran one that kept StubReserveBytes free. A larger one checks, and so does a caller.
    auto const small = encodedInCallingModule(1);
    REQUIRE(small.frameBytes <= isoline::compiler::machine::UncheckedLeafFrameBytes);
    CHECK_FALSE(checksNativeStack(small));
    auto const large = encodedInCallingModule(1, manyLiveValues(400));
    REQUIRE(large.frameBytes > isoline::compiler::machine::UncheckedLeafFrameBytes);
    CHECK(checksNativeStack(large));
    CHECK(checksNativeStack(encodedInCallingModule(0)));
}

TEST_CASE("Lowering.enterFrameChecksBeforeAllocating")
{
    SECTION("a small frame: the native check, then one sub")
    {
        auto harness = EncodeHarness { FrameLayout { .totalBytes = 64 } };
        x64::enterFrame(harness.emitter);
        CHECK(harness.names()
              == Names {
                  "Endbr64", "Push64R", "Mov64RR", "Mov64RM", "Add64RI8", "Cmp64RR", "Jcc.b", "Sub64RI" });
        // The floor (the limit with the stubs' reserve folded in) plus the frame's body (the sub rsp, imm32
        // that allocates it): add rax, imm8, the body alone, which rsp must stay at or above.
        auto const bytes = harness.buffer.bytes();
        auto const allocation = std::ranges::search(bytes, std::to_array<uint8_t>({ 0x48, 0x81, 0xec }));
        REQUIRE(std::distance(allocation.end(), bytes.end()) >= 4);
        auto body = uint32_t { 0 };
        for (auto const index: std::views::iota(0, 4))
            body |= static_cast<uint32_t>(allocation.end()[index]) << (8 * index);
        REQUIRE(body <= 0x7F);
        auto const add = std::to_array<uint8_t>({ 0x48, 0x83, 0xc0, static_cast<uint8_t>(body) });
        CHECK_FALSE(std::ranges::search(bytes, add).empty());
        // The floor is ExecutionState::nativeStackFloor: mov rax, [r15 + its offset].
        auto const floor = static_cast<uint8_t>(
            isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::NativeStackFloor).offset);
        CHECK_FALSE(std::ranges::search(bytes, std::to_array<uint8_t>({ 0x49, 0x8b, 0x47, floor })).empty());
    }
    SECTION("no frame body: rsp against the floor in memory, nothing added")
    {
        auto harness = EncodeHarness { FrameLayout { .totalBytes = 16 } };
        x64::enterFrame(harness.emitter);
        CHECK(harness.names() == Names { "Endbr64", "Push64R", "Mov64RR", "Cmp64RM", "Jcc.b" });
    }
    SECTION("a frame past a page: the native check, the probe loop through rax, then one sub")
    {
        // The loop walks rax down a page at a time and touches each page; rsp moves once, after it, so an
        // unwinder stopped in the loop finds rsp where the pushes left it.
        auto harness = EncodeHarness { FrameLayout { .totalBytes = 16 + (3 * x64::ProbePageBytes) + 32 } };
        x64::enterFrame(harness.emitter);
        CHECK(harness.names()
              == Names { "Endbr64",
                         "Push64R",
                         "Mov64RR",
                         "Mov64RM",
                         "Add64RI",
                         "Cmp64RR",
                         "Jcc.b",
                         "Mov64RI",
                         "Mov64RR",
                         "Sub64RI",
                         "Test64MR",
                         "Dec64R",
                         "Jcc.ne",
                         "Sub64RI" });
    }
    SECTION("a frame at a page's edge: the new rsp is touched when what lies below it passes the page")
    {
        // Below the frame a poll's slow path takes its area and a call pushes its return address, before any
        // of the frame is touched: with the frame's rest, more than a page below the last touch would skip
        // Windows' guard page. Then the new rsp is touched too, after one sub or after the loop's rest.
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const conventions = systemV();
        auto const below = x64::pollPathBytes(conventions, memory) + 8;
        auto const check = std::to_array<std::string_view>(
            { "Endbr64", "Push64R", "Mov64RR", "Mov64RM", "Add64RI", "Cmp64RR", "Jcc.b" });
        auto const loop = std::to_array<std::string_view>(
            { "Mov64RI", "Mov64RR", "Sub64RI", "Test64MR", "Dec64R", "Jcc.ne" });
        struct Row
        {
            std::string_view name;
            uint64_t body;
            std::vector<std::string_view> allocation;
        };
        for (auto const& row: std::vector<Row>({
                 { "within a page with what lies below", x64::ProbePageBytes - below - 8, { "Sub64RI" } },
                 { "past it by 8", x64::ProbePageBytes - below + 8, { "Sub64RI", "Test64MR" } },
                 { "a whole page", x64::ProbePageBytes, { "Sub64RI", "Test64MR" } },
                 { "a page and a small rest", x64::ProbePageBytes + 16, { "Sub64RI" } },
                 { "a page and a rest at the edge",
                   (2 * x64::ProbePageBytes) - 16,
                   { "Sub64RI", "Test64MR" } },
             }))
        {
            INFO(row.name);
            auto harness = EncodeHarness { FrameLayout { .totalBytes = 16 + row.body } };
            x64::enterFrame(harness.emitter);
            auto expected = Names { check.begin(), check.end() };
            if (row.body > x64::ProbePageBytes)
                expected.insert(expected.end(), loop.begin(), loop.end());
            expected.insert(expected.end(), row.allocation.begin(), row.allocation.end());
            CHECK(harness.names() == expected);
        }
    }
    SECTION("saved registers pushed below the frame pointer, then the rest of the frame allocated")
    {
        // Pushed, not stored: Windows' unwind information describes no save below a frame pointer
        // established before it; the slots are the ones the stores took (the top of the frame body).
        auto const rbx = x64::physical(x64::Gpr::Rbx);
        auto harness = EncodeHarness { FrameLayout {
            .totalBytes = 32, .calleeSaved = isoline::compiler::machine::RegisterSet::of({ rbx }) } };
        x64::enterFrame(harness.emitter);
        CHECK(harness.names()
              == Names { "Endbr64",
                         "Push64R",
                         "Mov64RR",
                         "Mov64RM",
                         "Add64RI8",
                         "Cmp64RR",
                         "Jcc.b",
                         "Push64R",
                         "Sub64RI" });
        // The canonical epilogue: rsp back to the pushes over the allocation (from rsp, not rbp: #248), the
        // pops, ret.
        auto epilogue = EncodeHarness { harness.frame };
        x64::leaveFrame(epilogue.emitter, 0);
        CHECK(epilogue.names() == Names { "Add64RI", "Pop64R", "Pop64R", "Ret" });
    }
    SECTION("a function's entry: the poll, the depth, the stack values, then the native check and the frame")
    {
        // A callee of 5'000 locals: its frame cost is past any small maxStackValues, so its stack charge
        // traps; it must do so after the FunctionEntry poll (an interrupt pending wins) and before the native
        // check, as the reference orders them (Review Focus 1). It calls, so its frame is charged, not only
        // checked (FrameAccounting::Charged).
        auto const i32 = isoline::binary::I32;
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        builder.function(0, std::vector<isoline::binary::ValueType>(5'000, i32), call(0));
        auto const names = encodedNamesOf(builder);
        INFO(joined(names));
        // Each count is adjusted in place, its borrow tested by the jb that follows; with no frame body, the
        // native check compares rsp with the floor in memory.
        auto const prologue =
            Names { "Endbr64", "Push64R",  "Mov64RR", "Mov64RM", "Cmp8MI", "Jcc.ne",  "Sub64MI8",
                    "Jcc.b",   "Sub32MI8", "Jcc.b",   "Sub64MI", "Jcc.b",  "Cmp64RM", "Jcc.b" };
        REQUIRE(names.size() > prologue.size());
        CHECK(std::ranges::equal(std::span { names }.first(prologue.size()), prologue));
        // Nothing of the entry is left in the body: one depth charge, one interrupt test.
        CHECK(std::ranges::count(names, std::string_view { "Sub32MI8" }) == 1);
        CHECK(std::ranges::count(names, std::string_view { "Cmp8MI" }) == 1);
        // The entry poll's slow path undoes an exhausted countdown's borrow first (the interrupt's entry is
        // past it), then keeps every argument register on the reserve around PollSlow, the Float ones whole
        // and first.
        auto saves = Names { "Add64MI8", "Sub64RI" };
        saves.insert(saves.end(), 8, "MovapsMR");
        saves.insert(saves.end(), 6, "Mov64MR");
        CHECK(findRun(names, saves).has_value());
        auto const call =
            Names { "Mov64RR", "Mov64RR", "Mov64RI", "Mov64RM", "Call64M", "Test64RR", "Jcc.ne" };
        CHECK(findRun(names, call).has_value());
        auto restores = Names(8, "MovapsRM");
        restores.insert(restores.end(), 6, "Mov64RM");
        restores.insert(restores.end(), { "Add64RI", "Jmp" });
        CHECK(findRun(names, restores).has_value());
        // The selected function holds the Entry pseudo-instruction first, and no poll or charge of its own.
        auto const selected = selectOf(builder);
        auto const selectedNames = namesOf(*selected->function);
        REQUIRE_FALSE(selectedNames.empty());
        CHECK(selectedNames.front() == "entry");
        CHECK_FALSE(std::ranges::contains(selectedNames, std::string_view { "poll-stored" }));
        CHECK(selected->statistics.hitsOf(x64::SelectionRowId::PollStoredAtEntry) == 1);
        CHECK(selected->statistics.hitsOf(x64::SelectionRowId::EnterFrameAtEntry) == 1);
    }
    SECTION("a frame and a cost past INT32_MAX: each through a register")
    {
        auto harness = EncodeHarness { FrameLayout { .totalBytes = 16 + (uint64_t { 3 } << 30U) } };
        auto const entry =
            std::array { x64::immediate(0), x64::immediate(1), x64::immediate(int64_t { 1 } << 33U) };
        std::ignore = harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Entry), entry);
        x64::enterFrame(harness.emitter);
        auto const names = harness.names();
        INFO(joined(names));
        auto const charge = Names { "Sub32MI8", "Jcc.b", "Mov64RI", "Sub64MR", "Jcc.b" };
        CHECK(findRun(names, charge).has_value());
        auto const native = Names { "Mov64RR", "Mov64RI", "Sub64RR", "Jcc.b", "Cmp64RM", "Jcc.b", "Mov64RI" };
        CHECK(findRun(names, native).has_value());
        // The allocation past INT32_MAX: the probe loop, then one sub through a register.
        auto const allocation =
            Names { "Mov64RI", "Mov64RR", "Sub64RI", "Test64MR", "Dec64R", "Jcc.ne", "Mov64RI", "Sub64RR" };
        CHECK(findRun(names, allocation).has_value());
        CHECK(std::ranges::equal(std::span { names }.last(2), Names { "Mov64RI", "Sub64RR" }));
        // No FunctionEntry poll was asked for.
        CHECK_FALSE(std::ranges::contains(names, std::string_view { "Cmp8MI" }));
        // The epilogue gives it back through rbp, as no add's immediate holds it: lea rsp, [rbp - pushed].
        x64::leaveFrame(harness.emitter, 0);
        auto const epilogue = harness.names();
        INFO(joined(epilogue));
        CHECK(std::ranges::equal(std::span { epilogue }.last(3), Names { "Lea64RM", "Pop64R", "Ret" }));
    }
    SECTION("everything before the frame fits the reserve every caller keeps below its own")
    {
        // A callee runs its entry on the StubReserveBytes its caller's native check left free: the return
        // address, the saved rbp, the slow path's saves and outgoing area, and the stub's own stack.
        auto memory = std::pmr::monotonic_buffer_resource {};
        for (auto const* host: { &x64::SystemVConvention, &x64::Windows64Convention })
        {
            auto const conventions = CallConventions { .internal = x64::WasmInternalConvention,
                                                       .host = *host,
                                                       .floats = x64::AllocatableFloat };
            auto const bytes = x64::entryPathBytes(conventions, memory);
            CHECK(bytes % 16 == 0);
            CHECK(bytes >= 16 + (8 * 14));
            CHECK(bytes + x64::StubStackBudgetBytes <= x64::StubReserveBytes);
        }
    }
    SECTION("a poll's slow path keeps what its host call clobbers, within the reserve below the frame")
    {
        // Every allocatable register the host call clobbers but the poll's scratch, so that the poll clobbers
        // only those; its slots below the frame, with the stub's own stack, fit the reserve. xmm16 to xmm31
        // among them where they are allocated (P5b D26).
        auto memory = std::pmr::monotonic_buffer_resource {};
        for (auto const* host: { &x64::SystemVConvention, &x64::Windows64Convention })
            for (auto const floats: { std::span<PhysicalRegister const> { x64::AllocatableFloat },
                                      std::span<PhysicalRegister const> { x64::AllocatableFloatWithUpper } })
            {
                auto const conventions = CallConventions { .internal = x64::WasmInternalConvention,
                                                           .host = *host,
                                                           .floats = floats };
                auto const kept = x64::pollKeptRegisters(conventions, memory);
                auto clobbered = std::vector<PhysicalRegister> {};
                isoline::compiler::machine::forEachCallerSaved(
                    *host, x64::AllocatableGeneral, floats, [&](PhysicalRegister reg) {
                        if (!std::ranges::contains(x64::PollScratch, reg))
                            clobbered.push_back(reg);
                    });
                CHECK(std::vector<PhysicalRegister>(kept.begin(), kept.end()) == clobbered);
                CHECK(std::ranges::contains(kept, x64::physical(x64::Xmm::Xmm16)) == (floats.size() > 16));
                auto const bytes = x64::pollPathBytes(conventions, memory);
                CHECK(bytes % 16 == 0);
                CHECK(bytes + x64::StubStackBudgetBytes <= x64::StubReserveBytes);
            }
    }
}

TEST_CASE("Lowering.sequencesHaveTheExpectedShape")
{
    struct Case
    {
        std::string_view name;
        std::function<void(Writer const&)> write;
        Names shape;
    };
    // A Ref conversion's emit and registers over a Writer.
    auto const refEmit = [](Writer const& w) {
        return [&w](Mnemonic mnemonic,
                    std::initializer_list<isoline::compiler::machine::MachineOperand> operands) {
            w.emit(mnemonic, operands);
        };
    };
    auto const refRegister = [](Writer const& w, std::array<VirtualRegister, 3> const& registers) {
        return [&w, registers](x64::RefRegister which, isoline::compiler::machine::OperandRole role) {
            auto const reg = registers[static_cast<std::size_t>(which)];
            switch (role)
            {
                case isoline::compiler::machine::OperandRole::Def: return w.def(reg);
                case isoline::compiler::machine::OperandRole::UseDef: return w.useDef(reg);
                default: return w.use(reg);
            }
        };
    };
    auto const general = [](Writer const& w) {
        return w.general();
    };
    auto const vector = [](Writer const& w) {
        return w.vector();
    };
    auto const cases = std::vector<Case> {
        { "floatMin (single)",
          [&](Writer const& w) { std::ignore = x64::floatMin(w, FloatWidth::Single, vector(w), vector(w)); },
          { "MovapsRR",
            "MinssRR",
            "MovapsRR",
            "MinssRR",
            "OrpsRR",
            "MovapsRR",
            "AddssRR",
            "MovdRX",
            "MovdRX",
            "UcomissRR",
            "Cmovcc32RR",
            "MovdXR" } },
        { "floatMax (double)",
          [&](Writer const& w) { std::ignore = x64::floatMax(w, FloatWidth::Double, vector(w), vector(w)); },
          { "MovapsRR",
            "MaxsdRR",
            "MovapsRR",
            "MaxsdRR",
            "AndpsRR",
            "MovapsRR",
            "AddsdRR",
            "MovqRX",
            "MovqRX",
            "UcomisdRR",
            "Cmovcc64RR",
            "MovqXR" } },
        { "nearestSse41",
          [&](Writer const& w) {
              std::ignore = x64::nearestSse41(w, FloatWidth::Single, x64::RoundingMode::Nearest, vector(w));
          },
          { "RoundssRRI" } },
        { "nearestBaseline (System V)",
          [&](Writer const& w) {
              std::ignore = x64::nearestBaseline(w,
                                                 systemV(),
                                                 FloatWidth::Double,
                                                 isoline::compiler::FloatRoundOperation::F64Nearest,
                                                 vector(w));
          },
          { "MovqRX",
            "Mov32RI",
            "Mov64RR",
            "Mov64RR",
            "call-stub",
            "Test64RR",
            "trap-if-pending",
            "MovqXR" } },
        { "nearestBaseline (Microsoft x64: the bits on the stack, the result through a hidden pointer)",
          [&](Writer const& w) {
              std::ignore = x64::nearestBaseline(w,
                                                 CallConventions { .internal = x64::WasmInternalConvention,
                                                                   .host = x64::Windows64Convention,
                                                                   .floats = x64::AllocatableFloat },
                                                 FloatWidth::Double,
                                                 isoline::compiler::FloatRoundOperation::F64Nearest,
                                                 vector(w));
          },
          { "MovqRX",
            "Mov32RI",
            "Mov64RR",
            "Mov64RR",
            "Mov64MR",
            "Lea64RM",
            "call-stub",
            "Mov64RM",
            "Mov64RM",
            "Test64RR",
            "trap-if-pending",
            "MovqXR" } },
        { "truncToI32Checked (single, signed)",
          [&](Writer const& w) {
              std::ignore = x64::truncToI32Checked(w, FloatWidth::Single, x64::Signedness::Signed, vector(w));
          },
          { "UcomissRR",
            "trap-if",
            "Mov32RI",
            "MovdXR",
            "UcomissRR",
            "trap-if",
            "Mov32RI",
            "MovdXR",
            "UcomissRR",
            "trap-if",
            "Cvttss2si32" } },
        { "truncSatF64ToU64",
          [&](Writer const& w) { std::ignore = x64::truncSatF64ToU64(w, vector(w)); },
          { "Mov64RI", "MovqXR",    "Cvttsd2si64", "MovapsRR",   "SubsdRR",   "Cvttsd2si64", "Mov64RI",
            "Xor64RR", "UcomisdRR", "Cmovcc64RR",  "Mov64RI",    "MovqXR",    "Mov64RI32",   "Mov32RI",
            "Mov32RI", "MovqXR",    "UcomisdRR",   "Cmovcc64RR", "UcomisdRR", "Cmovcc64RR" } },
        { "convertU64ToF32",
          [&](Writer const& w) { std::ignore = x64::convertU64ToF32(w, general(w)); },
          { "Mov64RR",
            "Shr64RI8",
            "Mov64RR",
            "And64RI8",
            "Or64RR",
            "Cvtsi2ss64",
            "AddssRR",
            "Cvtsi2ss64",
            "MovdRX",
            "MovdRX",
            "Test64RR",
            "Cmovcc32RR",
            "MovdXR" } },
        { "popcntBaseline (32)",
          [&](Writer const& w) {
              std::ignore =
                  x64::testing::resultOf(w, x64::StepRowId::PopcntBaseline32, std::array { general(w) });
          },
          { "Mov32RR",
            "Shr32RI8",
            "And32RI",
            "Mov32RR",
            "Sub32RR",
            "Mov64RR",
            "Shr32RI8",
            "And32RI",
            "And32RI",
            "Add32RR",
            "Mov64RR",
            "Shr32RI8",
            "Add32RR",
            "And32RI",
            "Imul32RRI",
            "Shr32RI8" } },
        { "clzBaseline (32)",
          [&](Writer const& w) {
              std::ignore =
                  x64::testing::resultOf(w, x64::StepRowId::ClzBaseline32, std::array { general(w) });
          },
          { "Mov32RI", "Bsr32RR", "Cmovcc32RR", "Xor32RI8" } },
        { "ctzBaseline (64)",
          [&](Writer const& w) {
              std::ignore =
                  x64::testing::resultOf(w, x64::StepRowId::CtzBaseline64, std::array { general(w) });
          },
          { "Mov32RI", "Bsf64RR", "Cmovcc64RR" } },
        { "divSigned (32)",
          [&](Writer const& w) {
              std::ignore = x64::testing::resultOf(
                  w, x64::StepRowId::DivSigned32, std::array { general(w), general(w) });
          },
          { "Test32RR",
            "trap-if",
            "Mov32RR",
            "Xor32RI",
            "Mov32RR",
            "Add32RI8",
            "Or32RR",
            "trap-if",
            "Mov32RR",
            "Cdq",
            "Idiv32R" } },
        { "remSigned (64): a divisor of -1 replaced by 1 before idiv, which never faults",
          [&](Writer const& w) {
              std::ignore = x64::testing::resultOf(
                  w, x64::StepRowId::RemSigned64, std::array { general(w), general(w) });
          },
          { "Test64RR",
            "trap-if",
            "Mov64RR",
            "Mov32RI",
            "Cmp64RI8",
            "Cmovcc64RR",
            "Mov64RR",
            "Cqo",
            "Idiv64R" } },
        { "canonicalizeNan (single)",
          [&](Writer const& w) { std::ignore = x64::canonicalizeNan(w, FloatWidth::Single, vector(w)); },
          { "MovdRX", "Mov32RI", "UcomissRR", "Cmovcc32RR", "MovdXR" } },
        { "checkMemory32 (Enabled)",
          [&](Writer const& w) {
              std::ignore = x64::testing::checkMemory32(
                  w,
                  x64::MemoryCheck {
                      .index = general(w), .base = general(w), .bound = general(w), .offset = 8, .size = 4 });
          },
          { "Mov32RR", "Lea64RM", "Lea64RM", "Cmp64RR", "trap-if", "Cmovcc64RM" } },
        { "checkMemory32 (Disabled)",
          [&](Writer const& w) {
              std::ignore =
                  x64::testing::checkMemory32(w,
                                              x64::MemoryCheck { .index = general(w),
                                                                 .base = general(w),
                                                                 .bound = general(w),
                                                                 .offset = 8,
                                                                 .size = 4,
                                                                 .spectre = SpectreGuard::Disabled });
          },
          { "Mov32RR", "Lea64RM", "Lea64RM", "Cmp64RR", "trap-if" } },
        { "checkMemory32 of an offset past INT32_MAX: mov imm and add, never a lea",
          [&](Writer const& w) {
              std::ignore = x64::testing::checkMemory32(w,
                                                        x64::MemoryCheck { .index = general(w),
                                                                           .base = general(w),
                                                                           .bound = general(w),
                                                                           .offset = 0x8000'0000U,
                                                                           .size = 4 });
          },
          { "Mov32RR",
            "Mov64RR",
            "Mov32RI",
            "Add64RR",
            "Mov64RR",
            "Add64RR",
            "Mov32RI",
            "Add64RR",
            "Cmp64RR",
            "trap-if",
            "Cmovcc64RM" } },
        { "checkMemory64 (Enabled): the carry folded into the one compare",
          [&](Writer const& w) {
              std::ignore = x64::testing::checkMemory64(
                  w,
                  x64::MemoryCheck {
                      .index = general(w), .base = general(w), .bound = general(w), .offset = 8, .size = 4 });
          },
          { "Lea64RM",
            "Mov64RR",
            "Add64RI",
            "Mov64RI32",
            "Cmovcc64RR",
            "Cmp64RR",
            "trap-if",
            "Cmovcc64RM" } },
        { "checkMemoryIndex32 (Enabled): the index clamped",
          [&](Writer const& w) {
              std::ignore = x64::testing::checkMemoryIndex32(
                  w,
                  x64::MemoryCheck {
                      .index = general(w), .base = general(w), .bound = general(w), .offset = 8, .size = 4 });
          },
          { "Mov32RR", "Cmp64RR", "trap-if", "Cmovcc64RM" } },
        { "checkMemoryIndex32 (Disabled)",
          [&](Writer const& w) {
              std::ignore =
                  x64::testing::checkMemoryIndex32(w,
                                                   x64::MemoryCheck { .index = general(w),
                                                                      .base = general(w),
                                                                      .bound = general(w),
                                                                      .offset = 8,
                                                                      .size = 4,
                                                                      .spectre = SpectreGuard::Disabled });
          },
          { "Mov32RR", "Cmp64RR", "trap-if" } },
        { "clampAddress32: the dominating guard's selected index, no instruction of its own",
          [&](Writer const& w) {
              std::ignore = x64::testing::clampAddress32(
                  w,
                  x64::GuardedAddress { .base = general(w), .index = general(w), .displacement = 4 },
                  general(w),
                  8);
          },
          {} },
        { "unguardedAddress32: the zero-extended index, the address folded into the access",
          [&](Writer const& w) {
              std::ignore = x64::testing::unguardedAddress32(
                  w, x64::MemoryCheck { .index = general(w), .base = general(w), .offset = 8, .size = 4 });
          },
          { "Mov32RR" } },
        { "guardAddress (Enabled)",
          [&](Writer const& w) {
              std::ignore = x64::testing::guardAddress(w, general(w), 4, SpectreGuard::Enabled);
          },
          { "Lea64RM", "Test64RR", "Cmovcc64RR" } },
        { "guardAddress (Disabled)",
          [&](Writer const& w) {
              std::ignore = x64::testing::guardAddress(w, general(w), 4, SpectreGuard::Disabled);
          },
          { "Lea64RM" } },
        { "inBoundsAddress",
          [&](Writer const& w) { std::ignore = x64::testing::inBoundsAddress(w, general(w), 0x7FFF'FFFF); },
          { "Lea64RM" } },
        { "inBoundsAddress of an offset past INT32_MAX (ledger carry from T8)",
          [&](Writer const& w) { std::ignore = x64::testing::inBoundsAddress(w, general(w), 0x8000'0000U); },
          { "Mov64RR", "Mov32RI", "Add64RR" } },
        { "inBoundsAddress of an offset past 2^32",
          [&](Writer const& w) {
              std::ignore = x64::testing::inBoundsAddress(w, general(w), 0x1'0000'0010U);
          },
          { "Mov64RR", "Mov64RI", "Add64RR" } },
        { "checkTable (UndefinedElement, Enabled)",
          [&](Writer const& w) {
              std::ignore = x64::checkTable(w,
                                            x64::TableCheck { .index = general(w),
                                                              .indexType = Type::I32,
                                                              .view = general(w),
                                                              .code = TrapCode::UndefinedElement });
          },
          { "Mov32RR",
            "Mov64RM",
            "Mov64RR",
            "Shl64RI8",
            "Lea64RM",
            "Cmp64RM",
            "trap-if-subject",
            "Cmovcc64RM" } },
        { "checkTable (OutOfBoundsTableAccess): no subject",
          [&](Writer const& w) {
              std::ignore = x64::checkTable(w,
                                            x64::TableCheck { .index = general(w),
                                                              .indexType = Type::I64,
                                                              .view = general(w),
                                                              .code = TrapCode::OutOfBoundsTableAccess });
          },
          { "Mov64RM", "Mov64RR", "Shl64RI8", "Lea64RM", "Cmp64RM", "trap-if", "Cmovcc64RM" } },
        { "loadTableRow: the slot's row, its null test naming the index",
          [&](Writer const& w) {
              std::ignore = x64::loadTableRow(w,
                                              x64::TableRowLoad { .slot = general(w),
                                                                  .index = general(w),
                                                                  .rowOffset = 8,
                                                                  .code = TrapCode::UninitializedElement });
          },
          { "Mov64RM", "Test64RR", "trap-if-subject" } },
        { "checkFunctionReference (Enabled): the null test, the row of the address clamped against the "
          "capacity",
          [&](Writer const& w) {
              std::ignore = x64::checkFunctionReference(
                  w,
                  x64::FunctionReferenceCheck { .reference = general(w),
                                                .rows = general(w),
                                                .code = TrapCode::NullFunctionReference,
                                                .spectre = SpectreGuard::Enabled });
          },
          { "Test8RR", "trap-if", "Mov64RR", "Shr64RI8", "Lea64RM", "Lea64RM", "Cmp32RM", "Cmovcc64RM" } },
        { "checkFunctionReference (Disabled)",
          [&](Writer const& w) {
              std::ignore = x64::checkFunctionReference(
                  w,
                  x64::FunctionReferenceCheck { .reference = general(w),
                                                .rows = general(w),
                                                .code = TrapCode::NullFunctionReference,
                                                .spectre = SpectreGuard::Disabled });
          },
          { "Test8RR", "trap-if", "Mov64RR", "Shr64RI8", "Lea64RM", "Lea64RM" } },
        { "checkFunctionReference (Disabled) of a reference proved not null: no test, no trap",
          [&](Writer const& w) {
              std::ignore = x64::checkFunctionReference(
                  w,
                  x64::FunctionReferenceCheck { .reference = general(w),
                                                .rows = general(w),
                                                .code = TrapCode::NullFunctionReference,
                                                .spectre = SpectreGuard::Disabled,
                                                .nullness =
                                                    isoline::compiler::intermediate::Nullness::NonNull });
          },
          { "Mov64RR", "Shr64RI8", "Lea64RM", "Lea64RM" } },
        { "loadRef: the slot's word, one load",
          [&](Writer const& w) {
              std::ignore = x64::loadRef(w, general(w), x64::RefSlotOffsets { .word = 0, .row = 8 });
          },
          { "Mov64RM" } },
        { "storeRef: the word, then its row clamped, kept for a function's kind (Enabled)",
          [&](Writer const& w) {
              x64::storeRef(w,
                            x64::RefStore { .pointer = general(w),
                                            .word = general(w),
                                            .rows = general(w),
                                            .offsets = x64::RefSlotOffsets { .word = 0, .row = 8 },
                                            .spectre = SpectreGuard::Enabled });
          },
          { "Mov64MR",
            "Mov64RR",
            "Shr64RI8",
            "Lea64RM",
            "Lea64RM",
            "Cmp32RM",
            "Cmovcc64RM",
            "Movzx32R8",
            "Cmp32RI8",
            "Cmovcc64RM",
            "Mov64MR" } },
        { "storeRef (Disabled)",
          [&](Writer const& w) {
              x64::storeRef(w,
                            x64::RefStore { .pointer = general(w),
                                            .word = general(w),
                                            .rows = general(w),
                                            .offsets = x64::RefSlotOffsets { .word = 0, .row = 8 },
                                            .spectre = SpectreGuard::Disabled });
          },
          { "Mov64MR",
            "Mov64RR",
            "Shr64RI8",
            "Lea64RM",
            "Lea64RM",
            "Movzx32R8",
            "Cmp32RI8",
            "Cmovcc64RM",
            "Mov64MR" } },
        { "chargeFrame",
          [&](Writer const& w) { x64::chargeFrame(w, 5); },
          { "Sub32MI8", "trap-if", "Sub64MI8", "trap-if" } },
        { "releaseFrame", [&](Writer const& w) { x64::releaseFrame(w, 5); }, { "Add32MI8", "Add64MI8" } },
        { "refWordFromCell",
          [&](Writer const& w) {
              auto const registers = std::array { general(w), general(w), general(w) };
              x64::refWordFromCell(
                  refEmit(w), refRegister(w, registers), w.at(registers[0]), w.at(registers[0], 8));
          },
          { "Movzx32M16", "Mov32RM", "Shl64RI8", "Or64RR" } },
        { "refWordToCell",
          [&](Writer const& w) {
              auto const registers = std::array { general(w), general(w), general(w) };
              x64::refWordToCell(
                  refEmit(w), refRegister(w, registers), w.at(registers[0]), w.at(registers[0], 8));
          },
          { "Movzx32R16", "Mov64MR", "Mov64RR", "Shr64RI8", "Mov64MR" } },
        { "chargeFrame past INT32_MAX",
          [&](Writer const& w) { x64::chargeFrame(w, uint64_t { 1 } << 33U); },
          { "Sub32MI8", "trap-if", "Mov64RI", "Sub64MR", "trap-if" } },
        { "chargeFrame past an 8-bit immediate",
          [&](Writer const& w) { x64::chargeFrame(w, 128); },
          { "Sub32MI8", "trap-if", "Sub64MI", "trap-if" } },
        { "releaseFrame past INT32_MAX",
          [&](Writer const& w) { x64::releaseFrame(w, uint64_t { 1 } << 33U); },
          { "Add32MI8", "Mov64RI", "Add64MR" } },
    };
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto const shape = shapeOf(entry.write);
        INFO(joined(shape));
        CHECK(shape == entry.shape);
    }
    SECTION("operands and rows looked up at run time")
    {
        // No truncation row for another operation; a Float register's operand names that register.
        for (auto const operation: { isoline::compiler::intermediate::Operation::I32Add,
                                     isoline::compiler::intermediate::Operation::I32TruncF32S })
            CHECK(x64::truncationOf(operation).has_value()
                  == (operation == isoline::compiler::intermediate::Operation::I32TruncF32S));
        for (auto const reg: { x64::Xmm::Xmm0, x64::Xmm::Xmm15 })
        {
            auto const operand = x64::physicalOperand(reg);
            CHECK(std::get<isoline::compiler::machine::RegisterOperand>(operand).name.physicalRegister()
                  == x64::physical(reg));
        }
    }
    SECTION("trap sites write pending in one store, after the countdown a site names")
    {
        auto harness = EncodeHarness {};
        x64::trapSite(harness.emitter, TrapCode::Unreachable, std::nullopt, std::nullopt);
        x64::trapSite(
            harness.emitter, TrapCode::UndefinedElement, x64::physical(x64::Gpr::Rcx), std::nullopt);
        x64::trapSite(harness.emitter, TrapCode::Unreachable, std::nullopt, x64::physical(x64::Gpr::Rdx));
        CHECK(harness.names()
              == Names { "Mov32MI", "Jmp", "Mov32MI", "Mov64MR", "Jmp", "Mov64MR", "Mov32MI", "Jmp" });
    }
}

TEST_CASE("Lowering.guardsHoldOnEveryEdgeRow")
{
    // Every GuardTable row's lowering executed on every edge row of intermediate/testing/GuardEdges.hpp, past
    // its trap as a mispredicted branch would run: the trap where the contract traps, and under
    // SpectreGuard::Enabled the pointer its select leaves, 0 there (ledger carry from T6).
    constexpr auto Base = uint64_t { 0x10'0000 };
    SECTION("checkMemory")
    {
        for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
            for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
            {
                INFO("index " << edge.index << " offset " << edge.offset << " size " << edge.size << " bound "
                              << edge.bound << " spectre " << static_cast<int>(spectre));
                auto scratch = Scratch {};
                auto const index = scratch.writer.general();
                auto const base = scratch.writer.general();
                auto const bound = scratch.writer.general();
                auto const check = x64::MemoryCheck { .index = index,
                                                      .base = base,
                                                      .bound = bound,
                                                      .offset = edge.offset,
                                                      .size = edge.size,
                                                      .spectre = spectre };
                auto const address = edge.indexType == Type::I32
                                         ? x64::testing::checkMemory32(scratch.writer, check)
                                         : x64::testing::checkMemory64(scratch.writer, check);
                auto const evaluation = evaluate(scratch.function,
                                                 scratch.block,
                                                 { { std::to_underlying(index), edge.index },
                                                   { std::to_underlying(base), Base },
                                                   { std::to_underlying(bound), edge.bound } });
                CHECK(evaluation.misunderstood == 0);
                if (edge.outcome == EdgeOutcome::Traps)
                {
                    CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
                    if (spectre == SpectreGuard::Enabled)
                        CHECK(effectiveOf(evaluation, address) == 0);
                }
                else
                {
                    CHECK_FALSE(evaluation.trap.has_value());
                    CHECK(effectiveOf(evaluation, address) == Base + edge.fits);
                }
            }
    }
    SECTION("checkMemoryIndex and clampAddress")
    {
        for (auto const& edge: isoline::compiler::intermediate::testing::MemoryIndexGuardEdges)
            for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
                for (auto const clamp: { false, true })
                {
                    INFO("index " << edge.index << " offset " << edge.offset << " bound " << edge.bound
                                  << " spectre " << static_cast<int>(spectre) << " clamp " << clamp);
                    auto scratch = Scratch {};
                    auto const index = scratch.writer.general();
                    auto const base = scratch.writer.general();
                    auto const bound = scratch.writer.general();
                    auto const check = x64::MemoryCheck { .index = index,
                                                          .base = base,
                                                          .bound = bound,
                                                          .offset = edge.offset,
                                                          .size = 4,
                                                          .spectre = spectre };
                    // clampAddress takes the selected index of a dominating checkMemoryIndex of the same
                    // index at another offset, which traps where it would have.
                    auto const address =
                        clamp ? x64::testing::clampAddress32(
                                    scratch.writer,
                                    x64::testing::checkMemoryIndex32(scratch.writer,
                                                                     x64::MemoryCheck { .index = index,
                                                                                        .base = base,
                                                                                        .bound = bound,
                                                                                        .offset = 0,
                                                                                        .size = 1,
                                                                                        .spectre = spectre }),
                                    base,
                                    edge.offset)
                              : x64::testing::checkMemoryIndex32(scratch.writer, check);
                    auto const evaluation = evaluate(scratch.function,
                                                     scratch.block,
                                                     { { std::to_underlying(index), edge.index },
                                                       { std::to_underlying(base), Base },
                                                       { std::to_underlying(bound), edge.bound } });
                    CHECK(evaluation.misunderstood == 0);
                    auto const traps = edge.outcome == EdgeOutcome::Traps;
                    CHECK(evaluation.trap.has_value() == traps);
                    // Misspeculated past the trap, the index is 0: the access reads base + offset, which
                    // the guard holds (StrategyRule::BeyondTheGuard), never a guest-chosen index past it.
                    if (traps && spectre == SpectreGuard::Enabled)
                    {
                        REQUIRE(address.index.has_value());
                        CHECK(evaluation.valueOf(*address.index) == 0);
                        CHECK(effectiveOf(evaluation, address) == Base + edge.offset);
                        CHECK(edge.offset + 4 <= runtime::MaximumGuardBytes);
                    }
                    if (!traps)
                        CHECK(effectiveOf(evaluation, address) == Base + edge.fits);
                }
    }
    SECTION("guardAddress: 0 stays 0")
    {
        for (auto const address: { uint64_t { 0 }, Base })
            for (auto const offset: { uint64_t { 4 }, uint64_t { 0x9000'0000 } })
            {
                auto scratch = Scratch {};
                auto const input = scratch.writer.general();
                auto const moved =
                    x64::testing::guardAddress(scratch.writer, input, offset, SpectreGuard::Enabled);
                auto const evaluation =
                    evaluate(scratch.function, scratch.block, { { std::to_underlying(input), address } });
                CHECK(evaluation.misunderstood == 0);
                CHECK(evaluation.valueOf(moved) == (address == 0 ? 0 : address + offset));
            }
    }
    SECTION("checkTable")
    {
        constexpr auto Data = uint64_t { 0x2000'0000 };
        constexpr auto View = uint64_t { 0x1000'0000 };
        for (auto const& edge: isoline::compiler::intermediate::testing::TableGuardEdges)
            for (auto const code: { TrapCode::UndefinedElement, TrapCode::OutOfBoundsTableAccess })
            {
                INFO("index " << edge.index << " size " << edge.size);
                auto scratch = Scratch {};
                auto const index = scratch.writer.general();
                auto const view = scratch.writer.general();
                auto const pointer = x64::checkTable(
                    scratch.writer,
                    x64::TableCheck {
                        .index = index, .indexType = edge.indexType, .view = view, .code = code });
                // The view's two fields, read through it: the size by the cmp itself.
                auto const read = [&](uint64_t at, uint32_t bytes) -> uint64_t {
                    REQUIRE(bytes == 8);
                    if (at
                        == View + isoline::compiler::layoutOf(isoline::compiler::TableViewField::Data).offset)
                        return Data;
                    REQUIRE(
                        at
                        == View
                               + isoline::compiler::layoutOf(isoline::compiler::TableViewField::Size).offset);
                    return edge.size;
                };
                auto const evaluation = evaluate(
                    scratch.function,
                    scratch.block,
                    { { std::to_underlying(index), edge.index }, { std::to_underlying(view), View } },
                    read);
                CHECK(evaluation.misunderstood == 0);
                if (edge.outcome == EdgeOutcome::Traps)
                {
                    CHECK(evaluation.trap == code);
                    CHECK(evaluation.valueOf(pointer) == 0);
                    // UndefinedElement names the guarded index: an I32's low 32 bits.
                    if (code == TrapCode::UndefinedElement)
                        CHECK(evaluation.subject
                              == isoline::compiler::intermediate::guardedIndexOf(edge.indexType, edge.index));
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
        // the index; any other is the row, selected by nothing, as the store formed it within its rows. A
        // slot pointer of 0, which checkTable's select leaves ahead of a mispredicted check, reads the first
        // page.
        constexpr auto Rows = uint64_t { 0x3000'0000 };
        constexpr auto RowOffset = int64_t { 8 };
        constexpr auto Data = uint64_t { 0x2000'0000 };
        for (auto const slotAt: { uint64_t { 0 }, Data })
            for (auto const row: { uint64_t { 0 }, Rows, Rows + (7 * sizeof(runtime::FunctionDispatch)) })
            {
                INFO("slot " << slotAt << " row " << row);
                auto scratch = Scratch {};
                auto const slot = scratch.writer.general();
                auto const index = scratch.writer.general();
                auto const loaded =
                    x64::loadTableRow(scratch.writer,
                                      x64::TableRowLoad { .slot = slot,
                                                          .index = index,
                                                          .rowOffset = RowOffset,
                                                          .code = TrapCode::UninitializedElement });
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

TEST_CASE("Lowering.inBoundsAddressTakesWideOffsets")
{
    // A memory of at least 2 GiB and a constant index past INT32_MAX: bounds-check elimination proves it
    // in bounds, and its address is base + offset by mov imm and add, never a lea of a wrapped displacement
    // (ledger carry from T8).
    auto const body =
        code({ i32Const(static_cast<int32_t>(0x8000'0010U)), memoryAccess(0x28, 0, 0), { 0x1A } });
    auto const selected = selectOf(
        moduleOf(body, 32'769),
        SelectionOptions { .optimization = isoline::compiler::x86_64::testing::Optimization::Passes });
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    CHECK(selected->statistics.hitsOf(x64::SelectionRowId::InBoundsAddress) == 1);
    CHECK(findRun(names, Names { "Mov64RR", "Mov32RI", "Add64RR", "Mov32RM" }).has_value());
    // A large memarg offset on a checked access evaluates exactly: index 0x10 + offset 0xFFFF'FFF0 lies past
    // 2^32, within a bound past it.
    auto scratch = Scratch {};
    auto const index = scratch.writer.general();
    auto const base = scratch.writer.general();
    auto const bound = scratch.writer.general();
    auto const address = x64::testing::checkMemory32(
        scratch.writer,
        x64::MemoryCheck { .index = index, .base = base, .bound = bound, .offset = 0xFFFF'FFF0U, .size = 4 });
    auto const evaluation = evaluate(scratch.function,
                                     scratch.block,
                                     { { std::to_underlying(index), 0x10 },
                                       { std::to_underlying(base), 0x1000 },
                                       { std::to_underlying(bound), 0x1'0000'0004U } });
    CHECK(evaluation.misunderstood == 0);
    CHECK_FALSE(evaluation.trap.has_value());
    CHECK(effectiveOf(evaluation, address) == 0x1000 + 0x1'0000'0000U);
}

namespace
{
/// One access an index-clamped checkMemory guards (intermediate::MemoryClamp::Index).
struct ClampedShape
{
    Type indexType;  ///< The memory's address type.
    uint64_t offset; ///< The static offset.
    uint64_t size;   ///< The access's width.
    uint64_t bound;  ///< The memory's bytes now: its minimum or more.
};

/// The shapes the index clamp is executed on: every edge row's that a minimum may contain, and the paths of
/// their own (an offset of 0, past INT32_MAX, past 2^32, a bound past 4 GiB).
constexpr auto ClampedShapes = std::to_array<ClampedShape>({
    { Type::I32, 0, 1, 1 },
    { Type::I32, 0, 4, 65'536 },
    { Type::I32, 65'532, 4, 65'536 },
    { Type::I32, 16, 8, 65'536 },
    { Type::I32, 0x8000'0010U, 4, 0x1'0000'0000U },
    { Type::I32, 0xFFFF'FFF0U, 4, 0x1'0000'0004U },
    { Type::I32, 0xFFFF'FFFFU, 8, 0x2'0000'0000U },
    { Type::I64, 0, 1, 1 },
    { Type::I64, 0, 8, 8 },
    { Type::I64, 0, 8, 65'536 },
    { Type::I64, 12, 4, 0x2'0000 },
    { Type::I64, 0x9000'0000U, 1, 0x1'0000'0000U },
    { Type::I64, 0x1'0000'0000U, 8, 0x3'0000'0000U },
});
} // namespace

TEST_CASE("Lowering.indexClampStaysWithinTheMinimum")
{
    // Every lowering that clamps the index (checkMemory32 and checkMemory64 under MemoryClamp::Index, and
    // guardAddress moving such an address on, movedOn()), executed past its trap as a mispredicted branch
    // would run it, on every minimum the clamp may be taken at (offset + size <= minimum <= bound): where the
    // access fits it reads base + index + offset; where it traps, the access it makes anyway lies within
    // [base, base + minimum), the guest's own memory.
    constexpr auto Base = uint64_t { 0x10'0000 };
    using isoline::compiler::intermediate::MemoryClamp;
    for (auto const& shape: ClampedShapes)
    {
        auto const reach = shape.offset + shape.size;
        REQUIRE(reach <= shape.bound);
        auto const indices = std::to_array<uint64_t>({ 0,
                                                       1,
                                                       shape.bound - reach,
                                                       shape.bound - reach + 1,
                                                       shape.bound,
                                                       0x7FFF'FFFF,
                                                       0xFFFF'FFFF,
                                                       0x1'0000'0000U,
                                                       0xFFFF'FFFF'0000'0004U,
                                                       uint64_t { 1 } << 63U,
                                                       ~uint64_t { 0 } - 3,
                                                       ~uint64_t { 0 } });
        for (auto const minimum: { reach, shape.bound })
        {
            REQUIRE(isoline::compiler::intermediate::memoryClampOf(shape.offset, shape.size, minimum)
                    == MemoryClamp::Index);
            for (auto const indexBits: indices)
                for (auto const delta: std::views::iota(uint64_t { 0 }, shape.size))
                {
                    // The dominated access a guardAddress of delta serves: covered by the check's bytes.
                    auto const width = shape.size - delta;
                    INFO("type " << static_cast<int>(shape.indexType) << " offset " << shape.offset
                                 << " size " << shape.size << " bound " << shape.bound << " minimum "
                                 << minimum << " index " << indexBits << " delta " << delta);
                    auto scratch = Scratch {};
                    auto const index = scratch.writer.general();
                    auto const base = scratch.writer.general();
                    auto const bound = scratch.writer.general();
                    auto const check = x64::MemoryCheck { .index = index,
                                                          .base = base,
                                                          .bound = bound,
                                                          .offset = shape.offset,
                                                          .size = shape.size,
                                                          .clamp = MemoryClamp::Index };
                    auto const checked = shape.indexType == Type::I32
                                             ? x64::testing::checkMemory32(scratch.writer, check)
                                             : x64::testing::checkMemory64(scratch.writer, check);
                    auto const address = delta == 0 ? checked : x64::movedOn(checked, delta);
                    auto const evaluation = evaluate(scratch.function,
                                                     scratch.block,
                                                     { { std::to_underlying(index), indexBits },
                                                       { std::to_underlying(base), Base },
                                                       { std::to_underlying(bound), shape.bound } });
                    CHECK(evaluation.misunderstood == 0);
                    auto const effective = effectiveOf(evaluation, address);
                    auto const fits = isoline::compiler::intermediate::guardMemoryAccess(
                        shape.indexType, indexBits, shape.offset, shape.size, shape.bound);
                    if (fits)
                    {
                        CHECK_FALSE(evaluation.trap.has_value());
                        CHECK(effective == Base + *fits + delta);
                    }
                    else
                    {
                        CHECK(evaluation.trap == TrapCode::OutOfBoundsMemoryAccess);
                        CHECK(effective >= Base);
                        CHECK(effective - Base <= minimum - width);
                    }
                }
        }
    }
}

TEST_CASE("Lowering.indexClampFoldsThePointer")
{
    // An index-clamped check makes no pointer of its own: one lea of index + offset, compared against the
    // bound less the size, which the block makes once per size, and the access reads [base + reach].
    using isoline::compiler::intermediate::MemoryClamp;
    auto scratch = Scratch {};
    auto const index = scratch.writer.general();
    auto const base = scratch.writer.general();
    auto const bound = scratch.writer.general();
    for (auto const offset: { uint64_t { 8 }, uint64_t { 12 } })
        std::ignore = x64::testing::checkMemory32(scratch.writer,
                                                  x64::MemoryCheck { .index = index,
                                                                     .base = base,
                                                                     .bound = bound,
                                                                     .offset = offset,
                                                                     .size = 4,
                                                                     .clamp = MemoryClamp::Index });
    auto const names = namesOf(scratch.function, scratch.block);
    INFO(joined(names));
    CHECK(names
          == Names { "Mov32RR",
                     "Lea64RM",
                     "Lea64RM",
                     "Cmp64RR",
                     "trap-if",
                     "Cmovcc64RM",
                     "Lea64RM",
                     "Cmp64RR",
                     "trap-if",
                     "Cmovcc64RM" });
}

TEST_CASE("Lowering.encodeRefusesWhatTheEncoderRefuses")
{
    // A row the encoder refuses (an immediate past its field) fails the function as a verification failure.
    auto harness = EncodeHarness {};
    auto const operands =
        std::array { x64::physicalOperand(x64::Gpr::Rax), x64::immediate(int64_t { 1 } << 40U) };
    std::ignore = harness.function.append(harness.block, x64::opcodeOf(Mnemonic::Cmp64RI), operands);
    std::ignore = harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Return), ReturnOperands);
    auto const encoded = x64::encodeFunction(harness.function,
                                             harness.frame,
                                             systemV(),
                                             x64::VectorEncoding::Legacy,
                                             harness.labels,
                                             harness.buffer,
                                             running,
                                             nullptr,
                                             harness.memory);
    REQUIRE_FALSE(encoded.has_value());
    CHECK(encoded.error().code == isoline::compiler::CompileErrorCode::InternalVerificationFailed);
    CHECK(encoded.error().pass == "encoder");
}

namespace
{

/// Every kind of move the register allocator inserts (machine::Move), one each: register to register, a
/// reload, a spill and a slot to a slot, of either register file.
std::vector<isoline::compiler::machine::Move> allocatorMoveKinds()
{
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::RegisterClass;
    auto const rax = Location::of(x64::physical(x64::Gpr::Rax));
    auto const rcx = Location::of(x64::physical(x64::Gpr::Rcx));
    auto const xmm0 = Location::of(x64::physical(x64::Xmm::Xmm0));
    auto const xmm1 = Location::of(x64::physical(x64::Xmm::Xmm1));
    auto const slot0 = Location::slot(RegisterClass::General, 0);
    auto const slot8 = Location::slot(RegisterClass::General, 8);
    auto const floatSlot = Location::slot(RegisterClass::Float, 16);
    return { Move { .from = rax, .to = rcx },       Move { .from = slot0, .to = rax },
             Move { .from = rcx, .to = slot8 },     Move { .from = slot0, .to = slot8 },
             Move { .from = xmm0, .to = xmm1 },     Move { .from = floatSlot, .to = xmm0 },
             Move { .from = xmm1, .to = floatSlot } };
}

/// The rows the encoder's move expansion (emitMove()) emits for allocatorMoveKinds(), in their order: the
/// rows of a function whose one return has them before it, less those of the same function without them.
Names allocatorMoveRows()
{
    auto const encoded = [](std::span<isoline::compiler::machine::Move const> moves) {
        auto harness = EncodeHarness {};
        auto const instruction =
            harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Return), ReturnOperands);
        harness.function.setMovesBefore(instruction, moves);
        auto const result = x64::encodeFunction(harness.function,
                                                FrameLayout { .totalBytes = 48, .spillBytes = 24 },
                                                systemV(),
                                                x64::VectorEncoding::Legacy,
                                                harness.labels,
                                                harness.buffer,
                                                running,
                                                &harness.trace,
                                                harness.memory);
        REQUIRE(result.has_value());
        return harness.names();
    };
    auto const moves = allocatorMoveKinds();
    auto const with = encoded(moves);
    auto const without = encoded({});
    REQUIRE(with.size() > without.size());
    auto const prefix = static_cast<std::size_t>(std::ranges::mismatch(with, without).in1 - with.begin());
    REQUIRE(prefix <= without.size());
    return { with.begin() + static_cast<std::ptrdiff_t>(prefix),
             with.end() - static_cast<std::ptrdiff_t>(without.size() - prefix) };
}

} // namespace

TEST_CASE("Lowering.allocatorMovesTakeTheirForms")
{
    // Every kind of move the allocator inserts: register to register, a reload, a spill, and a slot to a slot
    // (push m64, pop m64), of either register file.
    auto const rows = allocatorMoveRows();
    INFO(joined(rows));
    CHECK(
        rows
        == Names { "Mov64RR", "Mov64RM", "Mov64MR", "Push64M", "Pop64M", "MovapsRR", "MovsdRM", "MovsdMR" });
}

TEST_CASE("Lowering.constantMovesEmitTheirConstant")
{
    // A spilled constant the allocator emits again (LocationKind::Constant): into a register as
    // materializeInteger() writes it, the shortest mov that holds it and never an xor, which would clobber
    // the flags a gap move keeps; into a slot as one 64-bit store of a sign-extended immediate where that
    // reaches it, else as its two halves.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::RegisterClass;
    auto harness = EncodeHarness {};
    auto const constants = std::to_array<uint64_t>(
        { 0, 0xFFFF'FFFF, 0xFFFF'FFFF'FFFF'FFFE, 0x1'0000'0002, 5, 0xFFFF'FFFF'FFFF'FFFE, 0x8000'0000 });
    for (auto const bits: constants)
        harness.function.noteRegisterConstant(harness.function.createVirtualRegister(RegisterClass::General),
                                              bits);
    auto const rax = Location::of(x64::physical(x64::Gpr::Rax));
    auto const r9 = Location::of(x64::physical(x64::Gpr::R9));
    auto const slot8 = Location::slot(RegisterClass::General, 8);
    auto const moves = std::to_array({ Move { .from = Location::constant(0), .to = rax },
                                       Move { .from = Location::constant(1), .to = r9 },
                                       Move { .from = Location::constant(2), .to = rax },
                                       Move { .from = Location::constant(3), .to = rax },
                                       Move { .from = Location::constant(4), .to = slot8 },
                                       Move { .from = Location::constant(5), .to = slot8 },
                                       Move { .from = Location::constant(6), .to = slot8 } });
    auto const instruction =
        harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Return), ReturnOperands);
    harness.function.setMovesBefore(instruction, moves);
    auto const result = x64::encodeFunction(harness.function,
                                            FrameLayout { .totalBytes = 48, .spillBytes = 24 },
                                            systemV(),
                                            x64::VectorEncoding::Legacy,
                                            harness.labels,
                                            harness.buffer,
                                            running,
                                            &harness.trace,
                                            harness.memory);
    REQUIRE(result.has_value());
    auto const names = harness.names();
    INFO(joined(names));
    CHECK(findRun(names,
                  Names { "Mov32RI",
                          "Mov32RI",
                          "Mov64RI32",
                          "Mov64RI",
                          "Mov64MI32",
                          "Mov64MI32",
                          "Mov32MI",
                          "Mov32MI" })
              .has_value());
    auto const bytes = std::vector<uint8_t>(harness.buffer.bytes().begin(), harness.buffer.bytes().end());
    auto const expected = std::to_array<uint8_t>({
        0xB8, 0x00, 0x00, 0x00, 0x00,                               // mov eax, 0
        0x41, 0xB9, 0xFF, 0xFF, 0xFF, 0xFF,                         // mov r9d, 0xffffffff
        0x48, 0xC7, 0xC0, 0xFE, 0xFF, 0xFF, 0xFF,                   // mov rax, -2
        0x48, 0xB8, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, // movabs rax, 0x100000002
        0x48, 0xC7, 0x44, 0x24, 0x08, 0x05, 0x00, 0x00, 0x00,       // mov qword [rsp+8], 5
        0x48, 0xC7, 0x44, 0x24, 0x08, 0xFE, 0xFF, 0xFF, 0xFF,       // mov qword [rsp+8], -2
        0xC7, 0x44, 0x24, 0x08, 0x00, 0x00, 0x00, 0x80,             // mov dword [rsp+8], 0x80000000
        0xC7, 0x44, 0x24, 0x0C, 0x00, 0x00, 0x00, 0x00,             // mov dword [rsp+12], 0
    });
    CHECK(!std::ranges::search(bytes, expected).empty());
}

TEST_CASE("Lowering.swapOfAVectorAndAFloatKeepsTheVectorWhole")
{
    // The parallel moves {v128 in A → B, f64 in B → A}, a cycle the allocator breaks through its scratch slot
    // (sequentializeParallelMoves()), then encoded as the encoder expands each move (emitMove()): B must end
    // with both halves of A's vector, and A with B's low half. The macOS session's arm64 differential fuzzer
    // found the scratch saved at one value's width and restored at the other's, so that a vector's high half
    // was lost. Here between xmm0 and xmm1 (legacy and VEX code), and between xmm16 and xmm17 in AVX-512
    // code, where the Float file's upper half makes such swaps likelier (P5b D26).
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::LocationKind;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::ValueWidth;
    struct Swap
    {
        x64::Xmm a;                   ///< Holds the vector.
        x64::Xmm b;                   ///< Holds the double.
        x64::VectorEncoding encoding; ///< The code's.
    };
    for (auto const& swap:
         std::to_array<Swap>({ { x64::Xmm::Xmm0, x64::Xmm::Xmm1, x64::VectorEncoding::Legacy },
                               { x64::Xmm::Xmm0, x64::Xmm::Xmm1, x64::VectorEncoding::Vex },
                               { x64::Xmm::Xmm16, x64::Xmm::Xmm17, x64::VectorEncoding::Evex } }))
    {
        INFO("xmm" << static_cast<int>(swap.a) << ", xmm" << static_cast<int>(swap.b) << ", encoding "
                   << static_cast<int>(swap.encoding));
        auto const a = x64::physical(swap.a);
        auto const b = x64::physical(swap.b);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const vectorMove =
            Move { .from = Location::of(a, ValueWidth::Vector), .to = Location::of(b, ValueWidth::Vector) };
        auto const floatMove =
            Move { .from = Location::of(b, ValueWidth::Word), .to = Location::of(a, ValueWidth::Word) };
        auto const scratch = Location::slot(isoline::compiler::machine::RegisterClass::General, 16);
        // Both orders: the cycle is broken at its lowest-indexed move, so each value is the saved one once.
        for (auto const& parallel:
             { std::array { vectorMove, floatMove }, std::array { floatMove, vectorMove } })
        {
            INFO("the vector's move first: " << (parallel[0].from.width == ValueWidth::Vector));
            auto const sequential =
                isoline::compiler::registerallocation::sequentializeParallelMoves(parallel, scratch, memory);
            // Each place as two 8-byte halves; a move copies its width's bytes, a Word the low half.
            auto places = std::map<std::pair<LocationKind, uint32_t>, std::array<uint64_t, 2>> {};
            auto const key = [](Location const& location) {
                return std::pair { location.kind, location.index };
            };
            places[key(Location::of(a))] = { 0xA0, 0xA1 };
            places[key(Location::of(b))] = { 0xB0, 0xB1 };
            for (auto const& move: sequential)
            {
                auto const from = places[key(move.from)];
                auto& to = places[key(move.to)];
                to[0] = from[0];
                if (move.from.width == ValueWidth::Vector && move.to.width == ValueWidth::Vector)
                    to[1] = from[1];
            }
            CHECK(places[key(Location::of(b))] == std::array<uint64_t, 2> { 0xA0, 0xA1 });
            CHECK(places[key(Location::of(a))][0] == 0xB0);
            // Encoded: every move takes its width's form, so the vector's round trip moves 16 bytes each way.
            auto harness = EncodeHarness { FrameLayout { .totalBytes = 48, .spillBytes = 32 } };
            auto const instruction =
                harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Return), ReturnOperands);
            harness.function.setMovesBefore(instruction, sequential);
            REQUIRE(x64::encodeFunction(harness.function,
                                        FrameLayout { .totalBytes = 48, .spillBytes = 32 },
                                        systemV(),
                                        swap.encoding,
                                        harness.labels,
                                        harness.buffer,
                                        running,
                                        &harness.trace,
                                        harness.memory)
                        .has_value());
            auto const rows = harness.names();
            INFO(joined(rows));
            auto const sixteenByte = [](std::string_view name) {
                return name.contains("movups") || name.contains("Movups") || name.contains("movaps")
                       || name.contains("Movaps");
            };
            // The scratch is saved and restored at one width, at least the widest its readers need: whichever
            // value the cycle saves comes back whole (8 bytes for the double, 16 for the vector).
            auto saved = std::vector<ValueWidth> {};
            auto restored = std::vector<ValueWidth> {};
            for (auto const& move: sequential)
            {
                if (move.to.samePlace(scratch))
                {
                    saved.push_back(move.to.width);
                    // At least as wide as any parallel move reads the saved place.
                    for (auto const& reader: parallel)
                        if (reader.from.samePlace(move.from))
                            CHECK(isoline::compiler::machine::bytesOf(move.to.width)
                                  >= isoline::compiler::machine::bytesOf(reader.from.width));
                }
                if (move.from.samePlace(scratch))
                    restored.push_back(move.from.width);
            }
            CHECK(saved == restored);
            // The vector's own move is 16 bytes, encoded.
            CHECK(std::ranges::count_if(rows, sixteenByte) >= 1);
        }
    }
}

TEST_CASE("Lowering.selfCopiesOfAWholeRegisterAreNotEncoded")
{
    // A two-address copy whose source and destination the allocator put in one register: mov r64, r64 and
    // movaps x, x change nothing and are left out; mov r32, r32 onto itself clears the upper half and stays,
    // as do copies between two registers. The function encodes as the one without the left-out copies.
    using isoline::compiler::machine::MachineOperand;
    struct Copy
    {
        Mnemonic mnemonic;   ///< The copy.
        MachineOperand to;   ///< Its destination.
        MachineOperand from; ///< Its source.
        bool encoded;        ///< Whether it is encoded.
    };
    auto const copies = std::to_array<Copy>({
        { Mnemonic::Mov64RR,
          x64::physicalOperand(x64::Gpr::Rdi),
          x64::physicalOperand(x64::Gpr::Rdi),
          false },
        { Mnemonic::MovapsRR,
          x64::physicalOperand(x64::Xmm::Xmm3),
          x64::physicalOperand(x64::Xmm::Xmm3),
          false },
        { Mnemonic::Mov32RR, x64::physicalOperand(x64::Gpr::Rax), x64::physicalOperand(x64::Gpr::Rax), true },
        { Mnemonic::Mov64RR, x64::physicalOperand(x64::Gpr::Rcx), x64::physicalOperand(x64::Gpr::Rax), true },
        { Mnemonic::MovapsRR,
          x64::physicalOperand(x64::Xmm::Xmm1),
          x64::physicalOperand(x64::Xmm::Xmm0),
          true },
    });
    auto const encodedNames = [&](bool onlyEncoded) {
        auto harness = EncodeHarness {};
        for (auto const& copy: copies)
            if (copy.encoded || !onlyEncoded)
                std::ignore = harness.function.append(
                    harness.block, x64::opcodeOf(copy.mnemonic), std::array { copy.to, copy.from });
        std::ignore =
            harness.function.append(harness.block, x64::opcodeOf(x64::Pseudo::Return), ReturnOperands);
        auto const encoded = x64::encodeFunction(harness.function,
                                                 harness.frame,
                                                 systemV(),
                                                 x64::VectorEncoding::Legacy,
                                                 harness.labels,
                                                 harness.buffer,
                                                 running,
                                                 &harness.trace,
                                                 harness.memory);
        REQUIRE(encoded.has_value());
        return std::pair { harness.names(), harness.buffer.offset() };
    };
    auto const all = encodedNames(false);
    auto const kept = encodedNames(true);
    INFO(joined(all.first));
    CHECK(all == kept);
    CHECK(findRun(all.first, Names { "Mov32RR", "Mov64RR", "MovapsRR" }).has_value());
}

TEST_CASE("Lowering.aNarrowCopyWidensOnlyAVirtualSourceOfAZeroHighHalf")
{
    // mov r32, r32 of a value whose high half a 32-bit write zeroed is written whole (mov r64, r64); of a
    // physical register, whose high half the writer does not know, it stays narrow.
    CHECK(shapeOf([](Writer const& writer) {
              auto const narrow = writer.general();
              auto const copy = writer.general();
              writer.emit(Mnemonic::Mov32RI,
                          { writer.def(narrow), isoline::compiler::machine::Immediate { 1 } });
              writer.emit(Mnemonic::Mov32RR, { writer.def(copy), writer.use(narrow) });
          })
          == Names { "Mov32RI", "Mov64RR" });
    CHECK(shapeOf([](Writer const& writer) {
              writer.emit(Mnemonic::Mov32RR,
                          { writer.def(writer.general()), x64::physicalOperand(x64::Gpr::Rax) });
          })
          == Names { "Mov32RR" });
}

TEST_CASE("Lowering.memoryCopyOfAConstantCountIsInline")
{
    // memory.copy within a 32-bit memory takes the inline copy whether its count is a local or a constant:
    // the constant's widening to the stub's word folds into an I64 constant below 2^32, which the copy
    // narrows as it narrows a zero-extended I32. Its fast path clamps the count to 0 past the memory's end (a
    // cmova from the function's constant 0) only under the Spectre guard: one, on the further of the two
    // ends, which a cmovb picks from registers, so that the count the copy reads waits on one cmova only.
    for (auto const& [name, count]:
         { std::pair { "a local count", localGet(2) }, std::pair { "a constant count", i32Const(8) } })
    {
        INFO(name);
        auto const body = code({ localGet(0), localGet(1), count, { 0xFC, 0x0A, 0x00, 0x00 } });
        auto const selected = selectOf(
            moduleOf(body),
            SelectionOptions { .optimization = isoline::compiler::x86_64::testing::Optimization::Passes });
        auto const names = namesOf(*selected->function);
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "copy-memory" }) == 1);
    }
    for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
    {
        INFO((spectre == SpectreGuard::Enabled ? "guarded" : "unguarded"));
        auto const names = encodedNamesOf(
            moduleOf(code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0A, 0x00, 0x00 } })),
            SelectionOptions { .spectre = spectre });
        INFO(joined(names));
        CHECK(std::ranges::count(names, std::string_view { "Cmovcc64RM.a" })
              == (spectre == SpectreGuard::Enabled ? 1 : 0));
        CHECK(std::ranges::count(names, std::string_view { "Cmovcc64RR.b" }) == 1);
    }
}

TEST_CASE("Lowering.copyOffsetSpansLieWithinTheMinimum")
{
    // An inline copy's masked offsets and count reach at most S - 1 + CopyCountSpan - 1 bytes in (S its
    // offset span): within the declared minimum, wherever a span is taken. Neither mask changes what the copy
    // takes inline: a count of 1 to BulkPollBytes, and offsets below S.
    using x64::CopyCountSpan;
    using x64::copyOffsetSpanOf;
    STATIC_CHECK(CopyCountSpan > isoline::runtime::BulkPollBytes);
    STATIC_CHECK(std::has_single_bit(CopyCountSpan));
    STATIC_CHECK(copyOffsetSpanOf(0) == 0);
    STATIC_CHECK(copyOffsetSpanOf(CopyCountSpan - 1) == 0);
    STATIC_CHECK(copyOffsetSpanOf(CopyCountSpan) == 1);
    STATIC_CHECK(copyOffsetSpanOf(uint64_t { 3 } * 65536) == 65536);
    STATIC_CHECK(copyOffsetSpanOf((uint64_t { 1 } << 31U) + CopyCountSpan - 2) == uint64_t { 1 } << 30U);
    STATIC_CHECK(copyOffsetSpanOf((uint64_t { 1 } << 31U) + CopyCountSpan - 1) == uint64_t { 1 } << 31U);
    STATIC_CHECK(copyOffsetSpanOf(uint64_t { 1 } << 48U) == uint64_t { 1 } << 31U);
    for (auto const pages: std::views::iota(uint64_t { 0 }, uint64_t { 65537 }))
    {
        auto const minimum = pages * 65536;
        auto const span = copyOffsetSpanOf(minimum);
        if (span == 0)
            continue;
        INFO(pages << " pages");
        REQUIRE(std::has_single_bit(span));
        REQUIRE((span - 1) + (CopyCountSpan - 1) <= minimum);
        REQUIRE(span <= uint64_t { 1 } << 31U);
    }
}

TEST_CASE("Lowering.copiesWithinTheOffsetSpanReadNoBound")
{
    // memory.copy tests its two ends against its offset span (copyOffsetSpanOf()) first, through their
    // bitwise or: within it, the branch waits on no load and, under the Spectre guard, the offsets and the
    // count are masked (three ands), so the count the copy reads waits on neither end. The memories' bytes
    // are read only out of line, for a copy past the span; a memory of no span checks them inline, clamping
    // the count.
    struct Row
    {
        std::string_view name;       ///< The memories.
        std::vector<uint64_t> pages; ///< Their minimums.
        uint8_t source;              ///< The copy's source memory (its destination is memory 0).
        int64_t span;                ///< The span the copy is selected with.
    };
    auto const rows = std::to_array<Row>({
        { "three pages", { 3 }, 0, 65536 },
        { "no minimum", { 0 }, 0, 0 },
        { "a minimum below the count's span", { 1 }, 0, 0 },
        { "two memories, the smaller minimum", { 8, 4 }, 1, int64_t { 2 } * 65536 },
        { "a minimum past an imm32", { 32770 }, 0, int64_t { 1 } << 31U },
    });
    for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
        for (auto const& row: rows)
        {
            INFO(row.name << (spectre == SpectreGuard::Enabled ? ", guarded" : ", unguarded"));
            auto builder =
                moduleOf(code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0A, 0x00, row.source } }),
                         row.pages.front());
            for (auto const pages: row.pages | std::views::drop(1))
                builder.memory(isoline::binary::MemoryType {
                    .limits = isoline::binary::Limits { .min = pages,
                                                        .max = std::nullopt,
                                                        .addressType = isoline::binary::AddressType::I32 } });
            auto const options = SelectionOptions { .spectre = spectre };
            auto const selected = selectOf(builder, options);
            auto const& function = *selected->function;
            auto spans = std::vector<int64_t> {};
            for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
                for (auto const instruction: function.instructions(BlockId { index }))
                    if (function.instruction(instruction).opcode == x64::opcodeOf(x64::Pseudo::CopyMemory))
                        spans.push_back(
                            std::get<isoline::compiler::machine::Immediate>(function.operands(instruction)[3])
                                .value);
            CHECK(spans == std::vector<int64_t> { row.span });
            auto const names = encodedNamesOf(builder, options);
            INFO(joined(names));
            auto unread = Names { "Lea64RM", "Lea64RM", "Or64RR", "Test64RI", "Jcc.ne" };
            if (spectre == SpectreGuard::Enabled)
                unread.insert(unread.end(), { "And32RI", "And32RI", "And32RI" });
            unread.emplace_back("Sub64MI8");
            CHECK(findRun(names, unread).has_value() == (row.span > 0));
            CHECK(findRun(names, Names { "Cmovcc64RR.b", "Cmp64RM", "Jcc.a" }).has_value()
                  == (row.pages.size() == 1));
            // One bound check per memory, and the native check of the prologue, whose frame has no body.
            CHECK(std::ranges::count(names, std::string_view { "Cmp64RM" })
                  == static_cast<long>(row.pages.size()) + 1);
            CHECK(std::ranges::count(names, std::string_view { "Cmovcc64RM.a" })
                  == (spectre == SpectreGuard::Enabled ? static_cast<long>(row.pages.size()) : 0));
        }
    // A selection told no minimums has no span to take: it checks the memories' bytes.
    auto const selected =
        selectOf(moduleOf(code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0A, 0x00, 0x00 } }), 3),
                 SelectionOptions { .minimums = MemoryMinimums::Unknown });
    auto const& function = *selected->function;
    auto spans = std::vector<int64_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const instruction: function.instructions(BlockId { index }))
            if (function.instruction(instruction).opcode == x64::opcodeOf(x64::Pseudo::CopyMemory))
                spans.push_back(
                    std::get<isoline::compiler::machine::Immediate>(function.operands(instruction)[3]).value);
    CHECK(spans == std::vector<int64_t> { 0 });
}

TEST_CASE("Lowering.memoryCopyOfI32OperandsIsInline")
{
    // Translation widens every stub operand to a word (RuntimeStub); a rewrite that hands memory.copy's
    // stub call the I32s themselves still takes the inline copy, the I32s read as they are.
    using isoline::compiler::intermediate::Function;
    using isoline::compiler::intermediate::Operation;
    using isoline::compiler::intermediate::ValueId;
    auto const unwidened = [](Function& function) {
        auto const operandOf = [&](ValueId value) {
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (auto const& widening = function.instruction(index);
                    widening.operation == Operation::I64ExtendI32U
                    && function.operands(widening.results).front() == value)
                    return function.operands(widening.operands).front();
            return value;
        };
        auto builder = isoline::compiler::intermediate::Builder { function };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const& instruction = function.instruction(index);
            if (instruction.operation != Operation::CallStub
                || function.immediates(instruction.immediates).front()
                       != std::to_underlying(isoline::compiler::RuntimeStub::MemoryCopy))
                continue;
            auto const stubOperands = function.operands(instruction.operands);
            auto operands = std::vector<ValueId>(stubOperands.begin(), stubOperands.end());
            for (auto& operand: operands | std::views::drop(2))
                operand = operandOf(operand);
            builder.replaceOperands(index, operands);
        }
    };
    auto const selected =
        selectOf(moduleOf(code({ localGet(0), localGet(1), localGet(2), { 0xFC, 0x0A, 0x00, 0x00 } })),
                 SelectionOptions { .rewrite = unwidened });
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    CHECK(std::ranges::count(names, std::string_view { "copy-memory" }) == 1);
    CHECK_FALSE(x64::testing::encodedOf(*selected).empty());
}

TEST_CASE("Lowering.dispatchedCallsReserveTheHostCallsArea")
{
    // A dispatched call may reach an import through its host-call path, which calls CallHost under the host
    // convention from the same frame bottom: its call site records that stub's outgoing area at least.
    auto memory = std::pmr::monotonic_buffer_resource {};
    for (auto const abi: { isoline::compiler::machine::OperatingSystemAbi::SystemV,
                           isoline::compiler::machine::OperatingSystemAbi::Windows })
    {
        auto const samples = isoline::compiler::translation::testing::everyCompiledOpcode(
            isoline::compiler::translation::testing::Placement::Body,
            isoline::compiler::x86_64::testing::sampledFeatures());
        auto const sample = std::ranges::find_if(samples, [](auto const& candidate) {
            return candidate.info->opcode == isoline::binary::Opcode::CallIndirect;
        });
        REQUIRE(sample != samples.end());
        auto const selected = selectOf(sample->module, SelectionOptions { .abi = abi });
        auto const& function = *selected->function;
        auto const host = selected->target->conventions().host;
        auto const needed = x64::stubOutgoingBytes(host, 1, memory);
        auto dispatched = 0;
        for (auto const& site: function.callSites())
        {
            if (function.instruction(site.instruction).opcode != x64::opcodeOf(x64::Pseudo::CallDispatched))
                continue;
            ++dispatched;
            CHECK(site.outgoingBytes >= needed);
        }
        CHECK(dispatched == 1);
    }
}

TEST_CASE("Lowering.branchesFallThroughWhereTheyCan")
{
    // A two-way branch: an inverted jcc when its taken target follows, a jcc alone when its other target
    // follows, and a jcc then a jmp when neither does.
    std::pmr::monotonic_buffer_resource memory {};
    auto function = MachineFunction { memory };
    auto const entry = function.createBlock(Hotness::Normal);
    auto const ifTrue = function.createBlock(Hotness::Normal);
    auto const ifFalse = function.createBlock(Hotness::Normal);
    auto const other = function.createBlock(Hotness::Normal);
    auto const operands = std::array<isoline::compiler::machine::MachineOperand, 3> {
        x64::physicalOperand(x64::Gpr::Rax),
        isoline::compiler::machine::LabelOperand { .block = ifTrue },
        isoline::compiler::machine::LabelOperand { .block = ifFalse }
    };
    auto const branch = function.append(entry, x64::opcodeOf(x64::Pseudo::Branch), operands);
    struct Case
    {
        std::optional<BlockId> next;
        Names names;
    };
    for (auto const& [next, names]: { Case { .next = ifTrue, .names = { "Test32RR", "Jcc.e" } },
                                      Case { .next = ifFalse, .names = { "Test32RR", "Jcc.ne" } },
                                      Case { .next = other, .names = { "Test32RR", "Jcc.ne", "Jmp" } } })
    {
        auto buffer = CodeBuffer { memory };
        auto blockLabels = std::vector<CodeLabel> {};
        for ([[maybe_unused]] auto const block: std::views::iota(0, 4))
            blockLabels.push_back(buffer.createLabel());
        auto const functions = std::vector<CodeLabel> {};
        auto const labels = ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
        auto trace = std::pmr::vector<x64::TraceEntry> { &memory };
        auto assembler = Assembler { buffer, blockLabels, &trace };
        auto const frame = FrameLayout { .totalBytes = 16 };
        auto emitter = FunctionEmitter { assembler, function, frame, systemV(), labels, memory };
        emitter.expand(branch, next, ConditionFlags::Unknown);
        auto const traced = namesOf(std::span<x64::TraceEntry const> { trace });
        CHECK(Names { traced.begin(), traced.end() } == names);
    }
}

TEST_CASE("Lowering.indexOnlyClampsTheIndex")
{
    // An access under a capped layout, selected: a zero-extending copy of the index, compared alone, the
    // trap, the select of that copy (by a constant 0), and the load through [base + index + offset]: a
    // mispredicted path reads base + offset, which the guard holds, never the guest's index past the end.
    auto options = SelectionOptions {};
    options.translation.guardLayout = runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                              .guardBytes = uint64_t { 32 } << 20 };
    auto const selected =
        selectOf(moduleOf(code({ localGet(0), memoryAccess(0x28, 0, 8), { 0x1A } })), options);
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    CHECK(selected->statistics.hitsOf(x64::SelectionRowId::CheckMemoryIndex) == 1);
    CHECK(findRun(names, Names { "Mov32RR", "Cmp64RR", "trap-if", "Cmovcc64RM", "Mov32RM" }).has_value());
    // The load's memory operand is [base + clamped + 8]: its index the cmov's destination, scaled by 1.
    auto const& function = *selected->function;
    auto clamped = std::optional<isoline::compiler::machine::RegisterName> {};
    auto checked = 0;
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            auto const name = x64::testing::opcodeName(function.instruction(index).opcode);
            auto const operands = function.operands(index);
            if (name == "Cmovcc64RM")
            {
                // Its destination: the register it reads and writes.
                for (auto const& operand: operands)
                    if (auto const* reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&operand);
                        reg && reg->role == isoline::compiler::machine::OperandRole::UseDef)
                        clamped = reg->name;
                REQUIRE(clamped.has_value());
            }
            else if (name == "Mov32RM" && clamped)
            {
                auto const memoryOperand = std::ranges::find_if(operands, [](auto const& operand) {
                    return std::holds_alternative<isoline::compiler::machine::MemoryOperand>(operand);
                });
                REQUIRE(memoryOperand != operands.end());
                auto const& at = std::get<isoline::compiler::machine::MemoryOperand>(*memoryOperand);
                CHECK(at.index == *clamped);
                CHECK(at.base != *clamped);
                CHECK(at.scale == 1);
                CHECK(at.displacement == 8);
                ++checked;
                clamped.reset(); // the access right after the select; later loads read the context
            }
        }
    CHECK(checked == 1);
}

TEST_CASE("Lowering.elidedAccessFoldsItsAddress")
{
    // Under Wasmtime's layout nothing is compared: the index zero-extended and the load through
    // [base + index + offset], with no lea between.
    auto options = SelectionOptions {};
    options.translation.guardLayout = runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                              .guardBytes = uint64_t { 32 } << 20 };
    auto const selected =
        selectOf(moduleOf(code({ localGet(0), memoryAccess(0x28, 0, 8), { 0x1A } })), options);
    auto const names = namesOf(*selected->function);
    INFO(joined(names));
    CHECK(selected->statistics.hitsOf(x64::SelectionRowId::UnguardedAddress) == 1);
    CHECK(findRun(names, Names { "Mov32RR", "Mov32RM" }).has_value());
    CHECK_FALSE(findRun(names, Names { "Lea64RM", "Mov32RM" }).has_value());
    CHECK_FALSE(findRun(names, Names { "trap-if" }).has_value());
}

TEST_CASE("Lowering.foldedOffsetIsNeverNegative")
{
    // The largest offset a guard holds, 2^31 - 8, is a positive displacement: the address is base + index +
    // 0x7FFF'FFF8, never an address below the base.
    auto scratch = Scratch {};
    auto const index = scratch.writer.general();
    auto const base = scratch.writer.general();
    auto const address = x64::testing::unguardedAddress32(
        scratch.writer, x64::MemoryCheck { .index = index, .base = base, .offset = 0x7FFF'FFF8, .size = 8 });
    auto const evaluation = evaluate(
        scratch.function,
        scratch.block,
        { { std::to_underlying(index), 0xFFFF'FFFF'0000'0010U }, { std::to_underlying(base), 0x1000 } });
    CHECK(evaluation.misunderstood == 0);
    CHECK(address.displacement == 0x7FFF'FFF8);
    CHECK(effectiveOf(evaluation, address) == uint64_t { 0x1000 + 0x10 } + 0x7FFF'FFF8U);
}

TEST_CASE("Contract.Lowering.foldedOffsetFitsADisplacement", "[.contract]")
{
    // An offset of 2^31 would be a negative displacement: no guard holds it, and the lowering refuses it.
    isoline::runtime::testing::endAtContractViolation();
    auto scratch = Scratch {};
    std::ignore = x64::testing::unguardedAddress32(scratch.writer,
                                                   x64::MemoryCheck { .index = scratch.writer.general(),
                                                                      .base = scratch.writer.general(),
                                                                      .offset = 0x8000'0000U,
                                                                      .size = 1 });
    FAIL("SURVIVED");
}

TEST_CASE("TypedReferences.dispatchClampHoldsUnderSpectre")
{
    // checkFunctionReference (P5b Decision D8): a null reference traps NullFunctionReference, a non-null one
    // is never compared to trap, and under SpectreGuard::Enabled an address at or past the rows' capacity,
    // which only a misspeculated path forms, leaves a row of 0, as checkFunctionReference's own select does
    // (DispatchGuardEdges: the same edges).
    constexpr auto Rows = uint64_t { 0x3000'0000 };
    constexpr auto FunctionKind = uint64_t { 1 };
    auto const capacityAt = uint64_t {
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::DispatchCapacity).offset
    };
    using isoline::compiler::intermediate::Nullness;
    for (auto const& edge: isoline::compiler::intermediate::testing::DispatchGuardEdges)
        for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
            for (auto const& [isNull, nullness]: { std::pair { false, Nullness::MaybeNull },
                                                   std::pair { true, Nullness::MaybeNull },
                                                   std::pair { false, Nullness::NonNull } })
            {
                auto const address = edge.reference >> isoline::compiler::intermediate::RefWordAddressShift;
                auto const word =
                    isNull ? (address << isoline::compiler::intermediate::RefWordAddressShift)
                           : isoline::compiler::intermediate::testing::refWordOf(address, FunctionKind);
                INFO("address " << address << " capacity " << edge.capacity << " null " << isNull
                                << " spectre " << static_cast<int>(spectre) << " nullness "
                                << static_cast<int>(nullness));
                auto scratch = Scratch {};
                auto const reference = scratch.writer.general();
                auto const rows = scratch.writer.general();
                auto const pointer = x64::checkFunctionReference(
                    scratch.writer,
                    x64::FunctionReferenceCheck { .reference = reference,
                                                  .rows = rows,
                                                  .code = TrapCode::NullFunctionReference,
                                                  .spectre = spectre,
                                                  .nullness = nullness });
                auto const read = [&](uint64_t at, uint32_t /*bytes*/) -> uint64_t {
                    REQUIRE(at == capacityAt);
                    return edge.capacity;
                };
                auto const evaluation =
                    evaluate(scratch.function,
                             scratch.block,
                             { { std::to_underlying(reference), word }, { std::to_underlying(rows), Rows } },
                             read);
                CHECK(evaluation.misunderstood == 0);
                CHECK_FALSE(evaluation.subject.has_value());
                if (isNull)
                    CHECK(evaluation.trap == TrapCode::NullFunctionReference);
                else
                    CHECK_FALSE(evaluation.trap.has_value());
                auto const row = Rows + (address * sizeof(runtime::FunctionDispatch));
                if (address < edge.capacity || spectre == SpectreGuard::Disabled)
                    CHECK(evaluation.valueOf(pointer) == row);
                else
                    CHECK(evaluation.valueOf(pointer) == 0);
            }
}

TEST_CASE("TypedReferences.slotRowClampHoldsUnderSpectre")
{
    // storeTableElement's row (slotRowOf(), P5b-a flat dispatch T3, review finding 1): a function's word
    // gives its row, any other kind none, and under SpectreGuard::Enabled an address at or past the rows'
    // capacity, which only a misspeculated path forms, gives none either, as checkFunctionReference's select
    // does (DispatchGuardEdges: the same edges). The word comes from a register a guest chose.
    constexpr auto Rows = uint64_t { 0x3000'0000 };
    auto const capacityAt = uint64_t {
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::DispatchCapacity).offset
    };
    for (auto const& edge: isoline::compiler::intermediate::testing::DispatchGuardEdges)
        for (auto const spectre: { SpectreGuard::Enabled, SpectreGuard::Disabled })
            for (auto const kind:
                 { runtime::RefKind::Null, runtime::RefKind::Func, runtime::RefKind::Extern })
            {
                auto const address = edge.reference >> isoline::compiler::intermediate::RefWordAddressShift;
                auto const word =
                    isoline::compiler::intermediate::testing::refWordOf(address, std::to_underlying(kind));
                INFO("address " << address << " capacity " << edge.capacity << " kind "
                                << static_cast<int>(kind) << " spectre " << static_cast<int>(spectre));
                auto scratch = Scratch {};
                auto const reference = scratch.writer.general();
                auto const rows = scratch.writer.general();
                auto const row = x64::slotRowOf(scratch.writer, reference, rows, spectre);
                auto const read = [&](uint64_t at, uint32_t /*bytes*/) -> uint64_t {
                    REQUIRE(at == capacityAt);
                    return edge.capacity;
                };
                auto const evaluation =
                    evaluate(scratch.function,
                             scratch.block,
                             { { std::to_underlying(reference), word }, { std::to_underlying(rows), Rows } },
                             read);
                CHECK(evaluation.misunderstood == 0);
                CHECK_FALSE(evaluation.trap.has_value());
                auto const formed = kind == runtime::RefKind::Func
                                    && (address < edge.capacity || spectre == SpectreGuard::Disabled);
                CHECK(evaluation.valueOf(row)
                      == (formed ? Rows + (address * sizeof(runtime::FunctionDispatch)) : 0));
            }
}

TEST_CASE("Lowering.carryChainUnbroken")
{
    // add128 and sub128 are one flags chain each (P5b Decision D9): add then adc, sub then sbb, with no
    // instruction that writes the flags between them. Where values live across them press the halves out of
    // their registers, only the rows the allocator's moves expand to (allocatorMoveRows(), none of which
    // writes the flags) may come between, and some do: the right value's high half, which adc or sbb alone
    // reads, is the one evicted, and is reloaded right before it.
    REQUIRE(isoline::compiler::moduleFeatures().has(isoline::Feature::WideArithmetic));
    using isoline::binary::Opcode;
    using isoline::binary::testing::i64Const;
    using isoline::binary::testing::localSet;
    auto const i64 = isoline::binary::I64;
    auto const between = allocatorMoveRows();
    INFO("between: " << joined(between));
    struct Chain
    {
        Opcode opcode;         ///< The instruction.
        std::string_view low;  ///< The row of its low halves, which sets the carry.
        std::string_view high; ///< The row of its high halves, which reads it.
    };
    auto const xorBytes = Bytes { 0x85 };   // i64.xor
    auto const addBytes = Bytes { 0x7C };   // i64.add
    constexpr auto High = uint32_t { 4 };   // the local the high half is set aside in
    constexpr auto Values = uint32_t { 5 }; // the first local of the live values
    auto unpressedStores = std::ptrdiff_t { 0 };
    for (auto const& chain: { Chain { Opcode::I64Add128, "Add64RR", "Adc64RR" },
                              Chain { Opcode::I64Sub128, "Sub64RR", "Sbb64RR" } })
        for (auto const live: { uint32_t { 0 }, uint32_t { 24 } })
        {
            INFO(isoline::binary::opcodeInfo(chain.opcode).text << " with " << live << " values live across");
            // live values (local.get 0 xor'd with distinct constants), summed before the instruction of the
            // four parameters: each value's next use comes before the instruction, so the parameter it next
            // needs latest, local 3, read by its second row alone, is the one the allocator evicts. The high
            // half set aside, the low xor'd with the sum and down through the values, the high pushed back.
            auto body = Bytes {};
            for (auto const value: std::views::iota(uint32_t { 0 }, live))
                body = code({ body,
                              localGet(0),
                              i64Const(static_cast<int64_t>((value + 1) * uint64_t { 0x9E37'79B9 })),
                              xorBytes,
                              localSet(Values + value) });
            for (auto const value: std::views::iota(uint32_t { 0 }, live))
                body = code({ body, localGet(Values + value), value == 0 ? Bytes {} : addBytes });
            body = code({ body,
                          localGet(0),
                          localGet(1),
                          localGet(2),
                          localGet(3),
                          isoline::compiler::translation::testing::opcodeBytes(chain.opcode),
                          localSet(High),
                          live == 0 ? Bytes {} : xorBytes });
            for (auto const value: std::views::iota(uint32_t { 0 }, live))
                body = code({ body, localGet(Values + value), xorBytes });
            body = code({ body, localGet(High) });
            auto builder = ModuleBuilder {};
            builder.type(FuncType { .params = { i64, i64, i64, i64 }, .results = { i64, i64 } });
            builder.function(0, std::vector(std::size_t { 1 } + live, i64), body);
            auto const names = encodedNamesOf(builder);
            INFO(joined(names));
            auto chains = std::size_t { 0 };
            for (auto const position: std::views::iota(std::size_t { 0 }, names.size()))
            {
                if (names[position] != chain.high)
                    continue;
                ++chains;
                // Back from the high half's row, past move rows only, to the low half's.
                auto const before = std::views::reverse(std::span { names }.first(position));
                auto const setter = std::ranges::find_if(
                    before, [&](std::string_view row) { return !std::ranges::contains(between, row); });
                REQUIRE(setter != before.end());
                CHECK(*setter == chain.low);
                // Under the pressure, the evicted high half's reload lies between the two.
                if (live != 0)
                    CHECK(setter != before.begin());
            }
            CHECK(chains == 1);
            // The pressure is real: the values live across spill, past the stores the function makes anyway.
            auto const stores = std::ranges::count(names, std::string_view { "Mov64MR" });
            if (live == 0)
                unpressedStores = stores;
            else
                CHECK(stores > unpressedStores);
        }
}

namespace
{

/// Function 0 of @p wat compiled for x86-64 in Production mode under @p spectre, decoded: each instruction's
/// row name, and its text for a failure's message. The pad past the function (zero bytes) is not decoded.
/// For System V on every host: Windows' host convention returns a stub's result through a pointer, which adds
/// instructions around each stub's call.
struct DecodedFunction
{
    Names names;      ///< Each instruction's row name, in order.
    std::string text; ///< Each instruction's row name and text, a line each.
};

DecodedFunction decodedFunctionOf(std::string_view wat, SpectreGuard spectre)
{
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto config = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    config.spectre = spectre;
    config.target.abi = isoline::compiler::machine::OperatingSystemAbi::SystemV;
    auto const target = x64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32U, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const code = isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*module);
    REQUIRE(code.has_value());
    REQUIRE_FALSE(code->functionOffsets.empty());
    auto const begin = std::size_t { code->functionOffsets[0] };
    auto end =
        code->functionOffsets.size() > 1 ? std::size_t { code->functionOffsets[1] } : code->trampolineOffset;
    // The function's constants (a Spectre clamp's zero) are data: its instructions end where they start, less
    // the rets that align them to 8 bytes (x86-64's emitConstants()). No case here ends in a ret of its own.
    auto const constants = std::ranges::find_if(
        code->dataRanges, [&](auto const& data) { return data.offset > begin && data.offset < end; });
    if (constants != code->dataRanges.end())
        end = constants->offset;
    auto bytes = std::vector<uint8_t> {};
    for (auto const byte: std::span { code->code }.subspan(begin, end - begin))
        bytes.push_back(std::to_integer<uint8_t>(byte));
    constexpr auto Ret = uint8_t { 0xC3 };
    auto padding = std::size_t { 0 };
    while (constants != code->dataRanges.end() && padding < 7 && !bytes.empty() && bytes.back() == Ret)
    {
        bytes.pop_back();
        ++padding;
    }
    auto const remaining = [&](std::size_t at) {
        return std::span<uint8_t const> { bytes }.subspan(at);
    };
    auto decoded = DecodedFunction {};
    auto at = std::size_t { 0 };
    while (std::ranges::any_of(remaining(at), [](uint8_t byte) { return byte != 0; }))
    {
        auto const instruction = x64::decodeInstruction(remaining(at));
        REQUIRE(instruction.has_value());
        auto const name = x64::encodingRow(instruction->mnemonic).name;
        decoded.names.push_back(name);
        decoded.text += std::string { name } + ": " + x64::textOf(*instruction) + '\n';
        at += instruction->length;
    }
    return decoded;
}

} // namespace

TEST_CASE("Lowering.dispatchSequencesAreGolden")
{
    // The whole of a function that makes one dispatched call, Spectre on and off (P5b-a flat dispatch, T0):
    // each later change of the dispatch shows as a diff of these. x86-64 ignores the speculation barrier
    // (SpeculationBarrier: its clamp is a cmov), so the Spectre modes are the whole space.
    struct Golden
    {
        std::string_view sample; ///< DispatchSamples' row.
        SpectreGuard spectre;    ///< The guard.
        Names names;             ///< The function's rows, in order.
    };
    auto const goldens = std::to_array<Golden>({
        { "call_indirect",
          SpectreGuard::Enabled,
          { "Endbr64",    "Push64R",  "Mov64RR",  "Mov64RM",  "Cmp8MI",   "Jcc",        "Sub64MI8",
            "Jcc",        "Sub32MI8", "Jcc",      "Sub64MI8", "Jcc",      "Mov64RM",    "Add64RI8",
            "Cmp64RR",    "Jcc",      "Push64R",  "Sub64RI",  "Mov64RM",  "Mov32RR",    "Mov64RM",
            "Mov64RR",    "Shl64RI8", "Lea64RM",  "Cmp64RM",  "Jcc",      "Cmovcc64RM", "Mov32RR",
            "Mov64RM",    "Test64RR", "Jcc",      "Mov64RM",  "Mov32RM",  "Cmp32RM",    "Jcc",
            "Mov64RR",    "Mov64RM",  "Test64RR", "Jcc",      "Cmp64RM",  "Jcc",        "Mov64RM",
            "Call64R",    "Mov64RR",  "Add32MI8", "Add64MI8", "Add64RI",  "Pop64R",     "Pop64R",
            "Ret",        "Mov32MI",  "Mov64MR",  "Jmp",      "Mov32MI",  "Mov64MR",    "Jmp",
            "Mov64RM",    "Test64RR", "Jcc",      "Test64RI", "Jcc",      "Lea64RM",    "Mov64MR",
            "Mov64MR",    "Call",     "Test64RR", "Jcc",      "Jmp",      "Cmp64RI8",   "Jcc",
            "Cmp64RI8",   "Jcc",      "Mov64RI",  "Jmp",      "Mov64RM",  "MovdXM",     "Mov64MI32",
            "Mov64MI32",  "Mov32MR",  "MovqRX",   "Mov64RR",  "Mov64RR",  "Mov64RR",    "Lea64RM",
            "Mov64MR",    "Mov64MR",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",        "Mov64RM",
            "Mov32RM",    "Jmp",      "Cmp64RI8", "Jcc",      "Mov32RM",  "Xor32RR",    "Rdsspq",
            "Test64RR",   "Jcc",      "Test64RR", "Jcc",      "Mov32RI",  "Cmp64RR",    "Jcc",
            "Incsspq",    "Sub64RR",  "Jmp",      "Incsspq",  "Mov64RM",  "Mov64RM",    "Mov64RM",
            "RexWJmp64R", "Mov32MI",  "Jmp",      "Jmp",      "Add64MI8", "Sub64RI",    "MovapsMR",
            "MovapsMR",   "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR",   "MovapsMR",
            "Mov64MR",    "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",    "Mov64RR",
            "Mov64RR",    "Mov64RI",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",        "MovapsRM",
            "MovapsRM",   "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM",   "MovapsRM",
            "Mov64RM",    "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",    "Add64RI",
            "Jmp",        "Mov32MI",  "Jmp",      "Jmp" } },
        { "call_indirect",
          SpectreGuard::Disabled,
          { "Endbr64",  "Push64R",  "Mov64RR",  "Mov64RM",  "Cmp8MI",   "Jcc",       "Sub64MI8",
            "Jcc",      "Sub32MI8", "Jcc",      "Sub64MI8", "Jcc",      "Mov64RM",   "Add64RI8",
            "Cmp64RR",  "Jcc",      "Push64R",  "Sub64RI",  "Mov64RM",  "Mov32RR",   "Mov64RM",
            "Mov64RR",  "Shl64RI8", "Lea64RM",  "Cmp64RM",  "Jcc",      "Mov32RR",   "Mov64RM",
            "Test64RR", "Jcc",      "Mov64RM",  "Mov32RM",  "Cmp32RM",  "Jcc",       "Mov64RR",
            "Mov64RM",  "Test64RR", "Jcc",      "Cmp64RM",  "Jcc",      "Mov64RM",   "Call64R",
            "Mov64RR",  "Add32MI8", "Add64MI8", "Add64RI",  "Pop64R",   "Pop64R",    "Ret",
            "Mov32MI",  "Mov64MR",  "Jmp",      "Mov32MI",  "Mov64MR",  "Jmp",       "Mov64RM",
            "Test64RR", "Jcc",      "Test64RI", "Jcc",      "Lea64RM",  "Mov64MR",   "Mov64MR",
            "Call",     "Test64RR", "Jcc",      "Jmp",      "Cmp64RI8", "Jcc",       "Cmp64RI8",
            "Jcc",      "Mov64RI",  "Jmp",      "Mov64RM",  "MovdXM",   "Mov64MI32", "Mov64MI32",
            "Mov32MR",  "MovqRX",   "Mov64RR",  "Mov64RR",  "Mov64RR",  "Lea64RM",   "Mov64MR",
            "Mov64MR",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",      "Mov64RM",   "Mov32RM",
            "Jmp",      "Cmp64RI8", "Jcc",      "Mov32RM",  "Xor32RR",  "Rdsspq",    "Test64RR",
            "Jcc",      "Test64RR", "Jcc",      "Mov32RI",  "Cmp64RR",  "Jcc",       "Incsspq",
            "Sub64RR",  "Jmp",      "Incsspq",  "Mov64RM",  "Mov64RM",  "Mov64RM",   "RexWJmp64R",
            "Mov32MI",  "Jmp",      "Jmp",      "Add64MI8", "Sub64RI",  "MovapsMR",  "MovapsMR",
            "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR",  "Mov64MR",
            "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64RR",   "Mov64RR",
            "Mov64RI",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",      "MovapsRM",  "MovapsRM",
            "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM",  "Mov64RM",
            "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Add64RI",   "Jmp",
            "Mov32MI",  "Jmp",      "Jmp" } },
        { "return_call_indirect",
          SpectreGuard::Enabled,
          { "Endbr64",    "Push64R",  "Mov64RR",  "Mov64RM",    "Cmp8MI",    "Jcc",        "Sub64MI8",
            "Jcc",        "Sub32MI8", "Jcc",      "Sub64MI8",   "Jcc",       "Mov64RM",    "Add64RI8",
            "Cmp64RR",    "Jcc",      "Push64R",  "Sub64RI",    "Mov64RM",   "Mov32RR",    "Mov64RM",
            "Mov64RR",    "Shl64RI8", "Lea64RM",  "Cmp64RM",    "Jcc",       "Cmovcc64RM", "Mov32RR",
            "Mov64RM",    "Test64RR", "Jcc",      "Mov64RM",    "Mov32RM",   "Cmp32RM",    "Jcc",
            "Add32MI8",   "Add64MI8", "Mov64RM",  "Test64RR",   "Jcc",       "Cmp64RM",    "Jcc",
            "Mov64RM",    "Lea64RM",  "Pop64R",   "RexWJmp64R", "Mov32MI",   "Mov64MR",    "Jmp",
            "Mov32MI",    "Mov64MR",  "Jmp",      "Mov64RM",    "Test64RR",  "Jcc",        "Test64RI",
            "Jcc",        "Jmp",      "Call",     "Test64RR",   "Jcc",       "Add64RI",    "Pop64R",
            "Pop64R",     "Ret",      "Cmp64RI8", "Jcc",        "Cmp64RI8",  "Jcc",        "Mov64RI",
            "Jmp",        "Mov64RM",  "MovdXM",   "Mov64MI32",  "Mov64MI32", "Mov32MR",    "MovqRX",
            "Mov64RR",    "Mov64RR",  "Mov64RR",  "Lea64RM",    "Mov64MR",   "Mov64MR",    "Mov64RM",
            "Call64M",    "Test64RR", "Jcc",      "Mov64RM",    "Mov32RM",   "Add64RI",    "Pop64R",
            "Pop64R",     "Ret",      "Cmp64RI8", "Jcc",        "Mov32RM",   "Xor32RR",    "Rdsspq",
            "Test64RR",   "Jcc",      "Test64RR", "Jcc",        "Mov32RI",   "Cmp64RR",    "Jcc",
            "Incsspq",    "Sub64RR",  "Jmp",      "Incsspq",    "Mov64RM",   "Mov64RM",    "Mov64RM",
            "RexWJmp64R", "Mov32MI",  "Jmp",      "Jmp",        "Add64MI8",  "Sub64RI",    "MovapsMR",
            "MovapsMR",   "MovapsMR", "MovapsMR", "MovapsMR",   "MovapsMR",  "MovapsMR",   "MovapsMR",
            "Mov64MR",    "Mov64MR",  "Mov64MR",  "Mov64MR",    "Mov64MR",   "Mov64MR",    "Mov64RR",
            "Mov64RR",    "Mov64RI",  "Mov64RM",  "Call64M",    "Test64RR",  "Jcc",        "MovapsRM",
            "MovapsRM",   "MovapsRM", "MovapsRM", "MovapsRM",   "MovapsRM",  "MovapsRM",   "MovapsRM",
            "Mov64RM",    "Mov64RM",  "Mov64RM",  "Mov64RM",    "Mov64RM",   "Mov64RM",    "Add64RI",
            "Jmp",        "Mov32MI",  "Jmp",      "Jmp" } },
        { "return_call_indirect",
          SpectreGuard::Disabled,
          { "Endbr64",  "Push64R",  "Mov64RR",    "Mov64RM",   "Cmp8MI",   "Jcc",      "Sub64MI8",
            "Jcc",      "Sub32MI8", "Jcc",        "Sub64MI8",  "Jcc",      "Mov64RM",  "Add64RI8",
            "Cmp64RR",  "Jcc",      "Push64R",    "Sub64RI",   "Mov64RM",  "Mov32RR",  "Mov64RM",
            "Mov64RR",  "Shl64RI8", "Lea64RM",    "Cmp64RM",   "Jcc",      "Mov32RR",  "Mov64RM",
            "Test64RR", "Jcc",      "Mov64RM",    "Mov32RM",   "Cmp32RM",  "Jcc",      "Add32MI8",
            "Add64MI8", "Mov64RM",  "Test64RR",   "Jcc",       "Cmp64RM",  "Jcc",      "Mov64RM",
            "Lea64RM",  "Pop64R",   "RexWJmp64R", "Mov32MI",   "Mov64MR",  "Jmp",      "Mov32MI",
            "Mov64MR",  "Jmp",      "Mov64RM",    "Test64RR",  "Jcc",      "Test64RI", "Jcc",
            "Jmp",      "Call",     "Test64RR",   "Jcc",       "Add64RI",  "Pop64R",   "Pop64R",
            "Ret",      "Cmp64RI8", "Jcc",        "Cmp64RI8",  "Jcc",      "Mov64RI",  "Jmp",
            "Mov64RM",  "MovdXM",   "Mov64MI32",  "Mov64MI32", "Mov32MR",  "MovqRX",   "Mov64RR",
            "Mov64RR",  "Mov64RR",  "Lea64RM",    "Mov64MR",   "Mov64MR",  "Mov64RM",  "Call64M",
            "Test64RR", "Jcc",      "Mov64RM",    "Mov32RM",   "Add64RI",  "Pop64R",   "Pop64R",
            "Ret",      "Cmp64RI8", "Jcc",        "Mov32RM",   "Xor32RR",  "Rdsspq",   "Test64RR",
            "Jcc",      "Test64RR", "Jcc",        "Mov32RI",   "Cmp64RR",  "Jcc",      "Incsspq",
            "Sub64RR",  "Jmp",      "Incsspq",    "Mov64RM",   "Mov64RM",  "Mov64RM",  "RexWJmp64R",
            "Mov32MI",  "Jmp",      "Jmp",        "Add64MI8",  "Sub64RI",  "MovapsMR", "MovapsMR",
            "MovapsMR", "MovapsMR", "MovapsMR",   "MovapsMR",  "MovapsMR", "MovapsMR", "Mov64MR",
            "Mov64MR",  "Mov64MR",  "Mov64MR",    "Mov64MR",   "Mov64MR",  "Mov64RR",  "Mov64RR",
            "Mov64RI",  "Mov64RM",  "Call64M",    "Test64RR",  "Jcc",      "MovapsRM", "MovapsRM",
            "MovapsRM", "MovapsRM", "MovapsRM",   "MovapsRM",  "MovapsRM", "MovapsRM", "Mov64RM",
            "Mov64RM",  "Mov64RM",  "Mov64RM",    "Mov64RM",   "Mov64RM",  "Add64RI",  "Jmp",
            "Mov32MI",  "Jmp",      "Jmp" } },
        { "call_ref",
          SpectreGuard::Enabled,
          { "Endbr64",   "Push64R",    "Mov64RR",  "Mov64RM",  "Cmp8MI",   "Jcc",      "Sub64MI8",
            "Jcc",       "Sub32MI8",   "Jcc",      "Sub64MI8", "Jcc",      "Mov64RM",  "Add64RI8",
            "Cmp64RR",   "Jcc",        "Push64R",  "Sub64RI",  "Mov64RR",  "Mov64RR",  "Mov64RM",
            "Test8RR",   "Jcc",        "Shr64RI8", "Lea64RM",  "Lea64RM",  "Cmp32RM",  "Cmovcc64RM",
            "Mov64RR",   "Mov64RM",    "Test64RR", "Jcc",      "Cmp64RM",  "Jcc",      "Mov64RM",
            "Call64R",   "Mov64RR",    "Add32MI8", "Add64MI8", "Add64RI",  "Pop64R",   "Pop64R",
            "Ret",       "Mov64RM",    "Test64RR", "Jcc",      "Test64RI", "Jcc",      "Lea64RM",
            "Mov64MR",   "Mov64MR",    "Call",     "Test64RR", "Jcc",      "Jmp",      "Cmp64RI8",
            "Jcc",       "Cmp64RI8",   "Jcc",      "Mov64RI",  "Jmp",      "Mov64RM",  "MovdXM",
            "Mov64MI32", "Mov64MI32",  "Mov32MR",  "MovqRX",   "Mov64RR",  "Mov64RR",  "Mov64RR",
            "Lea64RM",   "Mov64MR",    "Mov64MR",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",
            "Mov64RM",   "Mov32RM",    "Jmp",      "Cmp64RI8", "Jcc",      "Mov32RM",  "Xor32RR",
            "Rdsspq",    "Test64RR",   "Jcc",      "Test64RR", "Jcc",      "Mov32RI",  "Cmp64RR",
            "Jcc",       "Incsspq",    "Sub64RR",  "Jmp",      "Incsspq",  "Mov64RM",  "Mov64RM",
            "Mov64RM",   "RexWJmp64R", "Mov32MI",  "Jmp",      "Jmp",      "Add64MI8", "Sub64RI",
            "MovapsMR",  "MovapsMR",   "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR",
            "MovapsMR",  "Mov64MR",    "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",
            "Mov64RR",   "Mov64RR",    "Mov64RI",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",
            "MovapsRM",  "MovapsRM",   "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM",
            "MovapsRM",  "Mov64RM",    "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",
            "Add64RI",   "Jmp",        "Mov32MI",  "Jmp",      "Jmp" } },
        { "call_ref",
          SpectreGuard::Disabled,
          { "Endbr64",  "Push64R",  "Mov64RR",  "Mov64RM",  "Cmp8MI",   "Jcc",       "Sub64MI8",
            "Jcc",      "Sub32MI8", "Jcc",      "Sub64MI8", "Jcc",      "Mov64RM",   "Add64RI8",
            "Cmp64RR",  "Jcc",      "Push64R",  "Sub64RI",  "Mov64RR",  "Mov64RR",   "Mov64RM",
            "Test8RR",  "Jcc",      "Shr64RI8", "Lea64RM",  "Lea64RM",  "Mov64RR",   "Mov64RM",
            "Test64RR", "Jcc",      "Cmp64RM",  "Jcc",      "Mov64RM",  "Call64R",   "Mov64RR",
            "Add32MI8", "Add64MI8", "Add64RI",  "Pop64R",   "Pop64R",   "Ret",       "Mov64RM",
            "Test64RR", "Jcc",      "Test64RI", "Jcc",      "Lea64RM",  "Mov64MR",   "Mov64MR",
            "Call",     "Test64RR", "Jcc",      "Jmp",      "Cmp64RI8", "Jcc",       "Cmp64RI8",
            "Jcc",      "Mov64RI",  "Jmp",      "Mov64RM",  "MovdXM",   "Mov64MI32", "Mov64MI32",
            "Mov32MR",  "MovqRX",   "Mov64RR",  "Mov64RR",  "Mov64RR",  "Lea64RM",   "Mov64MR",
            "Mov64MR",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",      "Mov64RM",   "Mov32RM",
            "Jmp",      "Cmp64RI8", "Jcc",      "Mov32RM",  "Xor32RR",  "Rdsspq",    "Test64RR",
            "Jcc",      "Test64RR", "Jcc",      "Mov32RI",  "Cmp64RR",  "Jcc",       "Incsspq",
            "Sub64RR",  "Jmp",      "Incsspq",  "Mov64RM",  "Mov64RM",  "Mov64RM",   "RexWJmp64R",
            "Mov32MI",  "Jmp",      "Jmp",      "Add64MI8", "Sub64RI",  "MovapsMR",  "MovapsMR",
            "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR", "MovapsMR",  "Mov64MR",
            "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64MR",  "Mov64RR",   "Mov64RR",
            "Mov64RI",  "Mov64RM",  "Call64M",  "Test64RR", "Jcc",      "MovapsRM",  "MovapsRM",
            "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM", "MovapsRM",  "Mov64RM",
            "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Mov64RM",  "Add64RI",   "Jmp",
            "Mov32MI",  "Jmp",      "Jmp" } },
    });
    for (auto const& golden: goldens)
    {
        using isoline::compiler::testing::DispatchSamples;
        auto const sample = std::ranges::find(
            DispatchSamples, golden.sample, &isoline::compiler::testing::DispatchSample::name);
        REQUIRE(sample != DispatchSamples.end());
        auto const decoded = decodedFunctionOf(sample->wat, golden.spectre);
        INFO(golden.sample << (golden.spectre == SpectreGuard::Enabled ? " (Spectre on)" : " (Spectre off)")
                           << "\n"
                           << decoded.text);
        CHECK(decoded.names == golden.names);
    }
}

TEST_CASE("Lowering.directCallsReloadTheContextOnlyWhereTheCalleeMayChangeIt")
{
    // In a module that reloads its context after every call (P5b Decision D7), a direct call reloads r14 from
    // the context slot only where its callee may return with another instance's
    // (translation::contextOnReturnOf()): a leaf, and a cycle of direct tail calls, return with the caller's;
    // a function that ends in return_call_indirect, or tail-calls one that does, may not. Function 0 calls
    // the one named.
    struct Case
    {
        std::string_view callee; ///< The function function 0 calls.
        std::size_t reloads;     ///< The reloads after its call.
    };
    for (auto const [callee, reloads]:
         std::to_array<Case>({ { "$leaf", 0 }, { "$ping", 0 }, { "$crosses", 1 }, { "$chain", 1 } }))
    {
        INFO(callee);
        auto const wat = std::format(R"((module
  (type $t (func (result i32)))
  (table 1 funcref)
  (func (result i32) (i32.add (call {}) (i32.const 1)))
  (func $leaf (result i32) (i32.const 1))
  (func $ping (result i32) (return_call $pong))
  (func $pong (result i32) (return_call $ping))
  (func $crosses (result i32) (return_call_indirect (type $t) (i32.const 0)))
  (func $chain (result i32) (return_call $crosses)))
)",
                                     callee);
        auto const decoded = decodedFunctionOf(wat, SpectreGuard::Enabled);
        INFO(decoded.text);
        auto count = std::size_t { 0 };
        for (auto const line: decoded.text | std::views::split('\n'))
            if (std::string_view { line.begin(), line.end() }.contains("mov r14, qword ptr [rbp - 8]"))
                ++count;
        CHECK(count == reloads);
    }
}
