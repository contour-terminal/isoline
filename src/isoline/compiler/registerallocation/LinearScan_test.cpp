// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory_resource>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>
#include <isoline/compiler/machine/testing/ForwardingTarget.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/testing/AssignmentChecker.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/x86_64/testing/X64FakeTarget.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::CancellationInterruption;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CompileLimits;
using isoline::compiler::machine::BlockId;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::EdgeTo;
using isoline::compiler::machine::FrameLayout;
using isoline::compiler::machine::FrameRule;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::LocationKind;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::Move;
using isoline::compiler::machine::OperandRole;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::RegisterKind;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::VirtualRegister;
using isoline::compiler::machine::testing::def;
using isoline::compiler::machine::testing::early;
using isoline::compiler::machine::testing::FakeFrameRule;
using isoline::compiler::machine::testing::FakeOpcode;
using isoline::compiler::machine::testing::FakeSaves;
using isoline::compiler::machine::testing::FakeTarget;
using isoline::compiler::machine::testing::opcodeOf;
using isoline::compiler::machine::testing::terminate;
using isoline::compiler::machine::testing::use;
using isoline::compiler::machine::testing::useDef;
using isoline::compiler::registerallocation::LinearScanAllocator;
using isoline::compiler::registerallocation::ScanWork;
using isoline::compiler::registerallocation::testing::AssignmentFaultKind;
using isoline::compiler::registerallocation::testing::checkAssignment;
using isoline::compiler::x86_64::testing::X64FakeTarget;
using isoline::compiler::x86_64::testing::X64WindowsFakeTarget;

namespace
{
/// A compile never cancelled, as an allocation asks it.
CompileCancellation const neverCancelled {};
CancellationInterruption const neverInterrupted { neverCancelled };

/// General register @p number, as an operand's name.
RegisterName generalRegister(uint8_t number)
{
    return RegisterName::of(PhysicalRegister { .registerClass = RegisterClass::General, .number = number });
}

/// A physical operand of @p role naming @p reg.
MachineOperand physical(PhysicalRegister reg, OperandRole role)
{
    return RegisterOperand { .name = RegisterName::of(reg), .role = role };
}

/// The operands of a call under @p convention: its clobber set, which names the convention's row (the
/// registers it does not preserve, forEachClobbered()), never a list by hand.
std::vector<MachineOperand> clobbers(Convention convention = Convention::WasmInternal)
{
    return { isoline::compiler::machine::ClobberOperand { .convention = convention } };
}

/// The target a Builder derives its calls' clobbers from when a test names none.
FakeTarget const defaultTarget {};

/// A builder of machine functions of the fake opcodes, on @p target's register file.
class Builder
{
  public:
    explicit Builder(MachineFunction& function,
                     isoline::compiler::machine::ITarget const& target = defaultTarget):
        _function { function }, _target { target }
    {
    }

    VirtualRegister general() { return _function.createVirtualRegister(RegisterClass::General); }
    VirtualRegister floating() { return _function.createVirtualRegister(RegisterClass::Float); }
    /// A v128's virtual register: Float class, 16 bytes wide (P5b Decision D4).
    VirtualRegister vector()
    {
        return _function.createVirtualRegister(RegisterClass::Float,
                                               isoline::compiler::machine::ValueWidth::Vector);
    }

    uint32_t constant(BlockId block, VirtualRegister reg, int64_t value = 0)
    {
        return append(block, FakeOpcode::Constant, { def(_function, reg), Immediate { value } });
    }

    uint32_t add(BlockId block, VirtualRegister result, VirtualRegister left, VirtualRegister right)
    {
        return append(
            block, FakeOpcode::Add, { def(_function, result), use(_function, left), use(_function, right) });
    }

    uint32_t constantFloat(BlockId block, VirtualRegister result, int64_t bits = 0)
    {
        return append(block, FakeOpcode::ConstantFloat, { def(_function, result), Immediate { bits } });
    }

    uint32_t copyFloat(BlockId block, VirtualRegister result, VirtualRegister source)
    {
        return append(block, FakeOpcode::CopyFloat, { def(_function, result), use(_function, source) });
    }

    /// Reads @p value in one of the first sixteen Float registers: x86-64's vptest (P5b D26).
    uint32_t testFloat(BlockId block, VirtualRegister value)
    {
        return append(block, FakeOpcode::TestFloat, { use(_function, value) });
    }

    /// Stores @p value at [@p displacement]: a stack argument, or the host call's scratch.
    uint32_t store(BlockId block, VirtualRegister value, int32_t displacement = 0)
    {
        return append(block,
                      FakeOpcode::Store,
                      { use(_function, value), MemoryOperand { .displacement = displacement } });
    }

    /// Loads @p result from [@p displacement].
    uint32_t load(BlockId block, VirtualRegister result, int32_t displacement = 0)
    {
        return append(block,
                      FakeOpcode::Load,
                      { def(_function, result), MemoryOperand { .displacement = displacement } });
    }

    /// A call that clobbers every register.
    uint32_t call(BlockId block)
    {
        auto const operands = clobbers();
        return _function.append(block, opcodeOf(FakeOpcode::Call), operands);
    }

    /// A call with exception edges (P5b Decision D15): it clobbers every allocatable register, the ones its
    /// convention preserves included.
    uint32_t edgeCall(BlockId block)
    {
        auto const operands = std::to_array<MachineOperand>({ isoline::compiler::machine::ClobberOperand {
            .convention = Convention::WasmInternal,
            .scope = isoline::compiler::machine::ClobberScope::Everything } });
        return _function.append(block, opcodeOf(FakeOpcode::Call), operands);
    }

    /// An indirect call through @p target, its result @p result in g0, clobbering every other register.
    uint32_t callIndirect(BlockId block, VirtualRegister target, VirtualRegister result)
    {
        auto operands = clobbers();
        operands.push_back(def(_function, result));
        operands.insert(operands.begin(), use(_function, target));
        return _function.append(block, opcodeOf(FakeOpcode::CallIndirect), operands);
    }

    /// A poll, whose slow path calls the runtime: it clobbers the host convention's caller-saved registers.
    uint32_t poll(BlockId block)
    {
        auto const operands = clobbers(isoline::compiler::machine::hostConvention(_target.description()));
        return _function.append(block, opcodeOf(FakeOpcode::Poll), operands);
    }

    uint32_t append(BlockId block, FakeOpcode opcode, std::initializer_list<MachineOperand> operands)
    {
        return _function.append(block, opcodeOf(opcode), std::span { operands.begin(), operands.size() });
    }

    /// Returns: Return of @p value.
    void ret(BlockId block, VirtualRegister value) { terminate(_function, block, {}, value); }

    void jump(BlockId block, BlockId target, std::initializer_list<VirtualRegister> arguments = {})
    {
        auto const edge = std::to_array<EdgeTo>(
            { EdgeTo { .target = target, .arguments = std::span { arguments.begin(), arguments.size() } } });
        terminate(_function, block, edge);
    }

    void jumpWith(BlockId block, BlockId target, std::span<VirtualRegister const> arguments)
    {
        auto const edge = std::to_array<EdgeTo>({ EdgeTo { .target = target, .arguments = arguments } });
        terminate(_function, block, edge);
    }

    void branch(BlockId block, VirtualRegister condition, BlockId taken, BlockId other)
    {
        auto const edges = std::to_array<EdgeTo>({ EdgeTo { .target = taken }, EdgeTo { .target = other } });
        terminate(_function, block, edges, condition);
    }

    /// Adds every value of @p values into one, in order, and stores each running sum: keeps them all live up
    /// to their use.
    /// @param values At least one.
    VirtualRegister sum(BlockId block, std::span<VirtualRegister const> values)
    {
        // Folded over an optional, not values.front(): GCC 14 at -O2 reads front() of a span it cannot
        // prove non-empty as a possible null dereference (-Wnull-dereference).
        auto total = std::optional<VirtualRegister> {};
        for (auto const value: values)
        {
            if (!total)
            {
                total = value;
                continue;
            }
            auto const next = general();
            add(block, next, *total, value);
            total = next;
        }
        REQUIRE(total.has_value());
        return *total;
    }

    MachineFunction& function() { return _function; }

    /// The target the function is built for.
    [[nodiscard]] isoline::compiler::machine::ITarget const& target() const { return _target; }

  private:
    MachineFunction& _function;
    isoline::compiler::machine::ITarget const& _target;
};

/// A function built by a test: built twice, once to keep as selected and once to allocate.
using Build = std::function<void(Builder&)>;

/// An allocation of a built function, and its check.
struct Allocation
{
    MachineFunction before;
    MachineFunction after;
    std::expected<FrameLayout, CompileError> frame;
};

Allocation allocateBuilt(Build const& build,
                         isoline::compiler::machine::ITarget const& target,
                         uint64_t frameCost,
                         std::pmr::memory_resource& memory,
                         CompileCancellation const& cancellation = CompileCancellation {})
{
    auto result =
        Allocation { .before = MachineFunction { memory }, .after = MachineFunction { memory }, .frame = {} };
    auto beforeBuilder = Builder { result.before, target };
    build(beforeBuilder);
    auto afterBuilder = Builder { result.after, target };
    build(afterBuilder);
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    result.frame = LinearScanAllocator { CompileLimits {} }.allocate(
        result.after, target, frameCost, CancellationInterruption { cancellation }, *allocationArena);
    return result;
}

/// An allocation of @p build on @p target that asks @p interruption.
Allocation allocateAsking(Build const& build,
                          isoline::compiler::machine::ITarget const& target,
                          uint64_t frameCost,
                          std::pmr::memory_resource& memory,
                          isoline::compiler::intermediate::IInterruption const& interruption)
{
    auto result =
        Allocation { .before = MachineFunction { memory }, .after = MachineFunction { memory }, .frame = {} };
    auto beforeBuilder = Builder { result.before, target };
    build(beforeBuilder);
    auto afterBuilder = Builder { result.after, target };
    build(afterBuilder);
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    result.frame = LinearScanAllocator { CompileLimits {} }.allocate(
        result.after, target, frameCost, interruption, *allocationArena);
    return result;
}

/// Allocates @p build on @p target and checks the result with the AssignmentChecker.
Allocation allocateAndCheck(Build const& build,
                            std::pmr::memory_resource& memory,
                            isoline::compiler::machine::ITarget const& target = defaultTarget,
                            uint64_t frameCost = 64)
{
    auto result = allocateBuilt(build, target, frameCost, memory);
    if (!result.frame)
        UNSCOPED_INFO(isoline::compiler::describe(result.frame.error()));
    REQUIRE(result.frame.has_value());
    auto const checked =
        checkAssignment(result.before, result.after, target, *result.frame, frameCost, memory);
    if (!checked)
    {
        INFO("fault " << static_cast<int>(checked.error().kind) << " at instruction "
                      << checked.error().instruction.value_or(~0U) << " operand "
                      << checked.error().operand.value_or(~0U));
        CHECK(checked.has_value());
    }
    return result;
}

/// How many spill slots a frame has.
uint64_t spillSlots(FrameLayout const& frame)
{
    return frame.spillBytes / 8;
}

/// The register an operand of an allocated instruction names (Require: a register operand).
RegisterName nameOf(MachineFunction const& function, uint32_t instruction, std::size_t operand)
{
    return std::get<RegisterOperand>(function.operands(instruction)[operand]).name;
}

/// Every move of an allocated function, in instruction order.
std::vector<Move> allMoves(MachineFunction const& function)
{
    auto moves = std::vector<Move> {};
    for (auto const instruction: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        std::ranges::copy(function.movesBefore(instruction), std::back_inserter(moves));
    return moves;
}

/// A loop: entry → header(i, acc) → body → header, header → exit; @p pressure values live across the loop,
/// and a call in the body when @p withCall.
Build loopWith(uint32_t pressure, bool withCall)
{
    return [=](Builder& b) {
        auto& f = b.function();
        auto const entry = f.createBlock(Hotness::Normal);
        auto const header = f.createBlock(Hotness::Normal);
        auto const body = f.createBlock(Hotness::Normal);
        auto const exit = f.createBlock(Hotness::Normal);
        auto live = std::vector<VirtualRegister> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, pressure))
        {
            live.push_back(b.general());
            b.constant(entry, live.back(), index);
        }
        auto const i0 = b.general();
        auto const acc0 = b.general();
        b.constant(entry, i0, 10);
        b.constant(entry, acc0, 0);
        b.jump(entry, header, { i0, acc0 });
        auto const i = b.general();
        auto const acc = b.general();
        auto const parameters = std::to_array({ i, acc });
        f.setParameters(header, parameters);
        b.branch(header, i, body, exit);
        auto const next = b.general();
        auto const accNext = b.general();
        b.add(body, next, i, acc);
        if (withCall)
            b.call(body);
        b.add(body, accNext, acc, next);
        b.jump(body, header, { next, accNext });
        live.push_back(acc);
        b.ret(exit, b.sum(exit, live));
    };
}

/// Runs @p test on FakeTarget's two registers per class and on x86-64's register file (Task 10's allocator
/// tests on the file they allocate for, ledger carry to T11), each in a section of its own. The test takes
/// the target as an ITarget: MSVC 19.52 fails with an internal compiler error on these bodies as generic
/// lambdas.
template <typename Test>
void onEachRegisterFile(Test const& test)
{
    SECTION("two registers per class")
    {
        test(FakeTarget {});
    }
    SECTION("x86-64's register file")
    {
        test(X64FakeTarget {});
    }
    SECTION("x86-64's register file under a Microsoft x64 host")
    {
        test(X64WindowsFakeTarget {});
    }
}

/// The shadow space of @p target's host convention: what every frame's outgoing area holds at least, as its
/// entry poll's slow path calls the host.
uint32_t hostShadowOf(isoline::compiler::machine::ITarget const& target)
{
    return target.conventionRow(isoline::compiler::machine::hostConvention(target.description()))
        .shadowSpaceBytes;
}

/// How many registers of @p registerClass @p target allocates.
uint32_t registerCount(isoline::compiler::machine::ITarget const& target, RegisterClass registerClass)
{
    return static_cast<uint32_t>(target.allocatable(registerClass).size());
}

} // namespace

TEST_CASE("LinearScan.noSpillsUnderPressure")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        // As many live values of each class as registers: none is spilled.
        auto const generals = registerCount(target, RegisterClass::General);
        auto const floats = registerCount(target, RegisterClass::Float);
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto values = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0U, generals))
                {
                    values.push_back(b.general());
                    b.constant(block, values.back(), index);
                }
                auto floating = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0U, floats))
                {
                    floating.push_back(b.floating());
                    b.constantFloat(block, floating.back(), index);
                }
                for (auto const value: floating)
                    b.copyFloat(block, b.floating(), value);
                b.ret(block, b.sum(block, values));
            },
            memory,
            target);
        auto const& frame = *allocation.frame;
        CHECK(spillSlots(frame) == 0);
        CHECK(frame.outgoingBytes == hostShadowOf(target));
        // The host's shadow space, the frame pointer's save and the return address, and the saves of the
        // preserved registers taken.
        auto const stack = target.stackRule();
        auto const fixed = frame.outgoingBytes + stack.returnAddressBytes + stack.framePointerBytes
                           + stack.savedBytes(frame.calleeSaved);
        CHECK(frame.totalBytes == ((fixed + stack.alignment - 1) / stack.alignment) * stack.alignment);
    });
}

TEST_CASE("LinearScan.spillsBeyondPressure")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const registers = registerCount(target, RegisterClass::General);
        for (auto const count: { registers + 1, registers + 6, 40U })
        {
            INFO(count << " live values");
            auto const allocation = allocateAndCheck(
                [count](Builder& b) {
                    auto& f = b.function();
                    auto const block = f.createBlock(Hotness::Normal);
                    auto values = std::vector<VirtualRegister> {};
                    for (auto const index: std::views::iota(0U, count))
                    {
                        values.push_back(b.general());
                        b.constant(block, values.back(), index);
                    }
                    b.ret(block, b.sum(block, values));
                },
                memory,
                target);
            CHECK(spillSlots(*allocation.frame) >= count - registers);
            CHECK(spillSlots(*allocation.frame) <= count);
        }
    });
}

TEST_CASE("LinearScan.honoursFixedAndTiedOperands")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto divide = uint32_t { 0 };
        auto shift = uint32_t { 0 };
        auto earlyClobber = uint32_t { 0 };
        auto tied = uint32_t { 0 };
        auto selectorCopy = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const dividend = b.general();
                auto const divisor = b.general();
                auto const quotient = b.general();
                b.constant(block, dividend, 100);
                b.constant(block, divisor, 7);
                // quotient (g0) ← dividend (g0) / divisor; both inputs live on, so they are copied into g0.
                divide = b.append(
                    block, FakeOpcode::Divide, { def(f, quotient), use(f, dividend), use(f, divisor) });
                auto const count = b.general();
                b.constant(block, count, 3);
                // quotient <<= count (g1): tied, the count fixed.
                shift = b.append(block, FakeOpcode::Shift, { useDef(f, quotient), use(f, count) });
                auto const clobbered = b.general();
                earlyClobber =
                    b.append(block, FakeOpcode::EarlyClobber, { early(f, clobbered), use(f, dividend) });
                tied = b.append(block, FakeOpcode::AddTied, { useDef(f, clobbered), use(f, divisor) });
                // The selector's own copy into g1, read two instructions later: nothing may take g1 between.
                auto const pinned = b.general();
                b.add(block, pinned, quotient, clobbered);
                selectorCopy = b.append(
                    block,
                    FakeOpcode::Copy,
                    { physical({ .registerClass = RegisterClass::General, .number = 1 }, OperandRole::Def),
                      use(f, pinned) });
                auto const late = b.general();
                b.add(block, late, count, count);
                auto const fromPinned = b.general();
                b.append(
                    block,
                    FakeOpcode::Add,
                    { def(f, fromPinned),
                      physical({ .registerClass = RegisterClass::General, .number = 1 }, OperandRole::Use),
                      use(f, late) });
                b.ret(block, fromPinned);
            },
            memory,
            target);
        auto const& f = allocation.after;
        CHECK(nameOf(f, divide, 0) == generalRegister(0));
        CHECK(nameOf(f, divide, 1) == generalRegister(0));
        CHECK(nameOf(f, divide, 2) != generalRegister(0)); // not g0, which the fixed operands take
        CHECK(nameOf(f, shift, 1) == generalRegister(1));
        CHECK(nameOf(f, shift, 0) != generalRegister(1));
        CHECK(nameOf(f, earlyClobber, 0) != nameOf(f, earlyClobber, 1));
        CHECK(nameOf(f, tied, 0).kind == RegisterKind::Physical);
        CHECK(nameOf(f, selectorCopy, 0) == generalRegister(1));
        // The copies into and out of g0 around the divide.
        CHECK(std::ranges::any_of(f.movesBefore(divide), [](Move const& move) {
            return move.to.index == 0 && move.to.kind == LocationKind::Register;
        }));
    });
}

TEST_CASE("LinearScan.isDeterministic")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto build = loopWith(5, true);
        auto first = std::pmr::monotonic_buffer_resource {};
        auto second = std::pmr::monotonic_buffer_resource {};
        auto const one = allocateAndCheck(build, first, target);
        auto const two = allocateAndCheck(build, second, target);
        CHECK(*one.frame == *two.frame);
        REQUIRE(one.after.instructionCount() == two.after.instructionCount());
        for (auto const instruction: std::views::iota(uint32_t { 0 }, one.after.instructionCount()))
        {
            CHECK(std::ranges::equal(one.after.operands(instruction), two.after.operands(instruction)));
            CHECK(std::ranges::equal(one.after.movesBefore(instruction), two.after.movesBefore(instruction)));
        }
        CHECK(one.after.moveCount() > 0);
    });
}

TEST_CASE("LinearScan.wideCallsKeepTheBound")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        static constexpr auto Width = 1'000U;
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const bound = [](uint64_t frameCost) {
            return (32 * frameCost) + 256;
        };

        SECTION("1'000 live i64 loads marshalled into a 1'000-parameter host import")
        {
            // A host call's arguments go through the ExecutionState's scratch, not the frame: its outgoing
            // area is the host convention's shadow space only. The loads all live up to the marshalling.
            auto const allocation = allocateAndCheck(
                [](Builder& b) {
                    auto& f = b.function();
                    auto const block = f.createBlock(Hotness::Normal);
                    auto values = std::vector<VirtualRegister> {};
                    for (auto const index: std::views::iota(0U, Width))
                    {
                        values.push_back(b.general());
                        b.load(block, values.back(), static_cast<int32_t>(index * 8));
                    }
                    for (auto const index: std::views::iota(0U, Width))
                        b.store(block, values[index], static_cast<int32_t>(index * 8));
                    b.call(block);
                    auto const result = b.general();
                    b.load(block, result);
                    b.ret(block, result);
                },
                memory,
                target,
                Width);
            CHECK(allocation.frame->totalBytes <= bound(Width));
            CHECK(spillSlots(*allocation.frame) >= Width - registerCount(target, RegisterClass::General));
        }

        SECTION("a 1'000-parameter, 1'000-result Wasm callee")
        {
            auto const types = std::vector<isoline::compiler::intermediate::Type>(
                Width, isoline::compiler::intermediate::Type::I64);
            auto const assignment = isoline::compiler::machine::assignCall(
                target.conventionRow(Convention::WasmInternal), types, types, memory);
            auto const outgoing = assignment.arguments.memoryBytes + assignment.results.memoryBytes;
            REQUIRE(outgoing > 0);
            auto call = uint32_t { 0 };
            auto const allocation = allocateAndCheck(
                [&](Builder& b) {
                    auto& f = b.function();
                    auto const block = f.createBlock(Hotness::Normal);
                    auto arguments = std::vector<VirtualRegister> {};
                    for (auto const index: std::views::iota(0U, Width))
                    {
                        arguments.push_back(b.general());
                        b.load(block, arguments.back(), static_cast<int32_t>(index * 8));
                    }
                    for (auto const index: std::views::iota(0U, Width))
                        b.store(block, arguments[index], static_cast<int32_t>(index * 8));
                    call = b.call(block);
                    f.addCallSite(call, outgoing);
                    auto results = std::vector<VirtualRegister> {};
                    for (auto const index: std::views::iota(0U, Width))
                    {
                        results.push_back(b.general());
                        b.load(block, results.back(), static_cast<int32_t>(index * 8));
                    }
                    b.ret(block, b.sum(block, results));
                },
                memory,
                target,
                Width);
            auto const& frame = *allocation.frame;
            CHECK(frame.outgoingBytes == std::max(outgoing, hostShadowOf(target)));
            CHECK(frame.spillOffset >= frame.outgoingBytes);
            CHECK(frame.totalBytes <= bound(Width));
            // The arguments' slots are free once the call has read them: the results take them again.
            CHECK(spillSlots(frame) <= Width + 1);
        }
    });
}

TEST_CASE("LinearScan.refusesPastTheFrameRule")
{
    auto const check = [](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateBuilt(loopWith(6, true), target, 4, memory);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().code == CompileErrorCode::FrameTooLarge);
        CHECK(allocation.frame.error().limit == 4);
        CHECK(allocation.frame.error().requested > 4);
    };
    auto const tight = FrameRule { .bytesPerStackValue = 1, .frameOverhead = 0 };
    SECTION("two registers per class")
    {
        check(FakeTarget { tight });
    }
    SECTION("x86-64's register file")
    {
        check(X64FakeTarget { tight });
    }
    SECTION("x86-64's register file under a Microsoft x64 host")
    {
        check(X64WindowsFakeTarget { tight });
    }
}

namespace
{

/// @p count values live at once: every one spilled but as many as there are registers.
Build manyLiveValues(uint32_t count)
{
    return [count](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        auto values = std::vector<VirtualRegister> {};
        for (auto const index: std::views::iota(0U, count))
        {
            values.push_back(b.general());
            b.constant(block, values.back(), index);
        }
        for (auto const value: values)
            b.store(block, value);
        auto const result = b.general();
        b.constant(block, result);
        b.ret(block, result);
    };
}

/// How long allocating @p count live values on @p target takes, and checks it spilled them.
std::chrono::nanoseconds timeManyLiveValues(isoline::compiler::machine::ITarget const& target, uint32_t count)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const build = manyLiveValues(count);
    auto const started = std::chrono::steady_clock::now();
    auto const allocation = allocateBuilt(build, target, count, memory);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE(allocation.frame.has_value());
    CHECK(spillSlots(*allocation.frame) >= count - registerCount(target, RegisterClass::General));
    return elapsed;
}

} // namespace

TEST_CASE("LinearScan.manySpillsAreNLogN", "[.perf]")
{
    // 50'000 spilled intervals well under a second, and four times the values in not much more than four
    // times the time: each slot comes off the heap (first-fit packing is quadratic here).
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto const quarter = timeManyLiveValues(target, 12'500);
        auto const full = timeManyLiveValues(target, 50'000);
        INFO("12'500: " << quarter.count() << " ns, 50'000: " << full.count() << " ns");
        CHECK(full < std::chrono::milliseconds { 500 });
        CHECK(full < quarter * 8);
    });
}

namespace
{

/// @p locals values live across a body of @p temporaries short ones, and one used early and then only past
/// them all: its rest is placed far from its next use, against registers whose holders need them sooner.
Build localsOverTemporaries(uint32_t locals, uint32_t temporaries)
{
    return [=](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        auto values = std::vector<VirtualRegister> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, locals))
        {
            values.push_back(b.general());
            b.constant(block, values.back());
        }
        auto const far = b.general();
        b.constant(block, far);
        b.store(block, far);
        for ([[maybe_unused]] auto const index: std::views::iota(0U, temporaries))
        {
            auto const temporary = b.general();
            b.constant(block, temporary);
            b.store(block, temporary);
        }
        for (auto const value: values)
            b.store(block, value);
        b.store(block, far);
        auto const result = b.general();
        b.constant(block, result);
        b.ret(block, result);
    };
}

/// The scan's work on @p build, which it allocates.
uint64_t scanWorkOf(Build const& build, uint64_t frameCost)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto builder = Builder { function };
    build(builder);
    auto work = ScanWork {};
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = LinearScanAllocator { CompileLimits {}, work }.allocate(
        function, FakeTarget {}, frameCost, neverInterrupted, *allocationArena);
    REQUIRE(frame.has_value());
    return work.steps;
}

} // namespace

TEST_CASE("LinearScan.rankingIsLinearInTheHolders")
{
    // Counted rather than timed: K locals live across N short temporaries, K growing with N, and a rest far
    // from its next use. Each register's ranking stops at the first holder that needs it by the use, so four
    // times the function is about four times the work, not sixteen.
    auto const workOf = [](uint32_t temporaries) {
        return scanWorkOf(localsOverTemporaries(temporaries / 8, temporaries), temporaries);
    };
    auto const quarter = workOf(1'000);
    auto const full = workOf(4'000);
    INFO("1'000: " << quarter << " steps, 4'000: " << full << " steps");
    CHECK(full < quarter * 5);
}

TEST_CASE("LinearScan.validatesAssignment")
{
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto build = loopWith(4, true);
        auto allocation = allocateAndCheck(build, memory, target);
        auto const& frame = *allocation.frame;
        auto const check = [&](FrameLayout const& checked) {
            return checkAssignment(allocation.before, allocation.after, target, checked, 64, memory);
        };
        REQUIRE(check(frame).has_value());

        SECTION("a read from the wrong register")
        {
            // The first read of a value moved to the other register reads what that one holds instead.
            auto& f = allocation.after;
            auto tampered = false;
            for (auto const instruction: std::views::iota(uint32_t { 0 }, f.instructionCount()))
            {
                if (f.instruction(instruction).opcode != opcodeOf(FakeOpcode::Add) || tampered)
                    continue;
                auto& operand = std::get<RegisterOperand>(f.operands(instruction)[1]);
                operand.name.number ^= 1U;
                tampered = true;
            }
            REQUIRE(tampered);
            auto const checked = check(frame);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::WrongValue);
        }

        SECTION("an outgoing area smaller than a call's")
        {
            allocation.after.addCallSite(0, 64);
            auto const checked = check(frame);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::OutgoingTooSmall);
        }

        SECTION("a misaligned frame")
        {
            auto misaligned = frame;
            misaligned.totalBytes += 8;
            auto const checked = check(misaligned);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::FrameRefused);
        }

        SECTION("a slot outside the spill area")
        {
            auto shrunk = frame;
            REQUIRE(shrunk.spillBytes > 0);
            shrunk.spillBytes = 0;
            auto const checked = check(shrunk);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::BadPlace);
        }

        SECTION("an allocated operand off its row")
        {
            // The return's operand is fixed to g0; naming g1 there breaks the row, whatever g1 holds.
            auto& f = allocation.after;
            auto tampered = false;
            for (auto const instruction: std::views::iota(uint32_t { 0 }, f.instructionCount()))
                if (f.instruction(instruction).opcode == opcodeOf(FakeOpcode::Return))
                {
                    std::get<RegisterOperand>(f.operands(instruction)[0]).name = generalRegister(1);
                    tampered = true;
                }
            REQUIRE(tampered);
            auto const checked = check(frame);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::ConstraintBroken);
        }

        SECTION("an unallocated function")
        {
            auto const checked =
                checkAssignment(allocation.before, allocation.before, target, frame, 64, memory);
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().kind == AssignmentFaultKind::VirtualLeft);
        }
    });
}

TEST_CASE("LinearScan.callsClobberAcrossSplits")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // Two values live across two calls, one of them read between: each call splits them into their slots,
    // and the read between reloads.
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            auto const y = b.general();
            b.constant(block, x, 1);
            b.constant(block, y, 2);
            b.call(block);
            auto const between = b.general();
            b.add(block, between, x, x);
            b.call(block);
            auto const z = b.general();
            b.add(block, z, x, y);
            auto const w = b.general();
            b.add(block, w, z, between);
            b.ret(block, w);
        },
        memory);
    CHECK(spillSlots(*allocation.frame) >= 3);
    auto const moves = allMoves(allocation.after);
    CHECK(std::ranges::any_of(moves, [](Move const& move) { return move.from.kind == LocationKind::Slot; }));
    CHECK(std::ranges::any_of(moves, [](Move const& move) { return move.to.kind == LocationKind::Slot; }));
}

TEST_CASE("LinearScan.edgeMovesAreParallel")
{
    auto memory = std::pmr::monotonic_buffer_resource {};

    SECTION("a back edge that swaps two parameters")
    {
        auto const allocation = allocateAndCheck(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const a0 = b.general();
                auto const b0 = b.general();
                b.constant(entry, a0, 1);
                b.constant(entry, b0, 2);
                b.jump(entry, header, { a0, b0 });
                auto const a = b.general();
                auto const c = b.general();
                f.setParameters(header, std::to_array({ a, c }));
                b.branch(header, a, latch, exit);
                b.jump(latch, header, { c, a });
                auto const out = b.general();
                b.add(exit, out, a, c);
                b.ret(exit, out);
            },
            memory);
        // Both stay in registers, so the swap is a cycle broken through the scratch slot.
        CHECK(spillSlots(*allocation.frame) == 1);
    }

    SECTION("a rotation of three parameters, under pressure")
    {
        auto const allocation = allocateAndCheck(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto initial = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0, 3))
                {
                    initial.push_back(b.general());
                    b.constant(entry, initial.back(), index);
                }
                b.jump(entry, header, { initial[0], initial[1], initial[2] });
                auto const x = b.general();
                auto const y = b.general();
                auto const z = b.general();
                f.setParameters(header, std::to_array({ x, y, z }));
                b.branch(header, x, latch, exit);
                b.jump(latch, header, { y, z, x });
                auto const values = std::to_array({ x, y, z });
                b.ret(exit, b.sum(exit, values));
            },
            memory);
        CHECK(allocation.frame.has_value());
    }

    SECTION("a branch whose targets take arguments in their own blocks")
    {
        std::ignore = allocateAndCheck(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const left = f.createBlock(Hotness::Normal);
                auto const right = f.createBlock(Hotness::Cold);
                auto const join = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                auto const y = b.general();
                b.constant(entry, x, 1);
                b.constant(entry, y, 2);
                b.branch(entry, x, left, right);
                b.jump(left, join, { x, y });
                b.jump(right, join, { y, x });
                auto const p = b.general();
                auto const q = b.general();
                f.setParameters(join, std::to_array({ p, q }));
                auto const out = b.general();
                b.add(join, out, p, q);
                b.ret(join, out);
            },
            memory);
    }
}

TEST_CASE("LinearScan.prefersAPartnersRegister")
{
    // A value copied from another (a register copy, or an edge's argument and its parameter) prefers the
    // other's register when it has taken none itself, so that the copy is onto itself and the edge needs no
    // move: the two-address copies and loop-entry shuffles the compiled code paid for. In each, a value
    // stored just before frees the first register, which the copy would take on the register order alone.
    auto memory = std::pmr::monotonic_buffer_resource {};
    using isoline::compiler::machine::RegisterOperand;
    SECTION("a copy of a value that dies at it")
    {
        auto copyAt = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const stored = b.general();
                auto const source = b.general();
                auto const copy = b.general();
                auto const out = b.general();
                b.constant(entry, stored, 1);
                b.constant(entry, source, 2);
                b.store(entry, stored);
                copyAt = b.append(entry, FakeOpcode::Copy, { def(f, copy), use(f, source) });
                b.add(entry, out, copy, copy);
                b.ret(entry, out);
            },
            memory);
        REQUIRE(allocation.frame.has_value());
        auto const operands = allocation.after.operands(copyAt);
        CHECK(std::get<RegisterOperand>(operands[0]).name == std::get<RegisterOperand>(operands[1]).name);
    }
    SECTION("a loop's entry argument")
    {
        auto entryJump = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const stored = b.general();
                auto const initial = b.general();
                b.constant(entry, stored, 1);
                b.constant(entry, initial, 2);
                b.store(entry, stored);
                b.jump(entry, header, { initial });
                entryJump = f.instructionCount() - 1;
                auto const counter = b.general();
                f.setParameters(header, std::to_array({ counter }));
                b.branch(header, counter, latch, exit);
                auto const next = b.general();
                b.add(latch, next, counter, counter);
                b.jump(latch, header, { next });
                // Returned through a sum, so that the return register's fixed use does not end the counter.
                auto const out = b.general();
                b.add(exit, out, counter, counter);
                b.ret(exit, out);
            },
            memory);
        REQUIRE(allocation.frame.has_value());
        CHECK(allocation.after.movesBefore(entryJump).empty());
    }
}

TEST_CASE("LinearScan.spillsAndReloadsAroundPollsAndTraps")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // A loop polling on its back edge, a value live across the poll, and a cold trap block reading a value
    // that was spilled across a call.
    auto poll = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const header = f.createBlock(Hotness::Normal);
            auto const body = f.createBlock(Hotness::Normal);
            auto const latch = f.createBlock(Hotness::Normal);
            auto const trap = f.createBlock(Hotness::Cold);
            auto const exit = f.createBlock(Hotness::Normal);
            auto const kept = b.general();
            auto const i0 = b.general();
            b.constant(entry, kept, 42);
            b.constant(entry, i0, 10);
            b.call(entry);
            b.jump(entry, header, { i0 });
            auto const i = b.general();
            f.setParameters(header, std::to_array({ i }));
            b.branch(header, i, body, exit);
            auto const next = b.general();
            b.add(body, next, i, kept);
            poll = b.poll(body);
            b.branch(body, next, latch, trap);
            b.jump(latch, header, { next });
            b.store(trap, kept);
            b.ret(trap, kept);
            b.ret(exit, kept);
        },
        memory);
    // Whatever was in g0 before the poll is not read from it after (the checker), and the poll keeps its
    // clobber set through the allocation.
    CHECK(allocation.frame.has_value());
    CHECK(allocation.after.operands(poll)[0]
          == MachineOperand {
              isoline::compiler::machine::ClobberOperand { .convention = Convention::SystemV } });
}

TEST_CASE("LinearScan.usesLifetimeHoles")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // v lives only into the right arm; the left arm's w takes its register through v's hole.
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const left = f.createBlock(Hotness::Normal);
            auto const right = f.createBlock(Hotness::Normal);
            auto const join = f.createBlock(Hotness::Normal);
            auto const u = b.general();
            auto const v = b.general();
            b.constant(entry, u, 1);
            b.constant(entry, v, 2);
            b.branch(entry, u, left, right);
            auto const w = b.general();
            b.constant(left, w, 3);
            b.store(left, w);
            b.jump(left, join);
            b.store(right, v);
            b.jump(right, join);
            b.ret(join, u);
        },
        memory);
    CHECK(spillSlots(*allocation.frame) == 0);
}

TEST_CASE("LinearScan.recordsTheCalleeSavedRegisters")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const target = FakeTarget { FakeFrameRule, FakeSaves::SecondGeneral };
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            auto const y = b.general();
            b.constant(block, x, 1);
            b.constant(block, y, 2);
            auto const z = b.general();
            b.add(block, z, x, y);
            b.ret(block, z);
        },
        memory,
        target);
    auto const g1 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 };
    CHECK(allocation.frame->calleeSaved.contains(g1));
    CHECK(allocation.frame->calleeSaved.countIn(RegisterClass::General) == 1);
    CHECK(allocation.frame->totalBytes == 32); // 8 saved, 8 frame pointer, 8 return address, aligned
}

TEST_CASE("LinearScan.outgoingAreaCoversEveryCall")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.store(block, x, 40); // a stack argument
            f.addCallSite(b.call(block), 48);
            f.addCallSite(b.call(block), 16);
            auto const y = b.general();
            b.constant(block, y, 2);
            b.ret(block, y);
        },
        memory);
    CHECK(allocation.frame->outgoingBytes == 48);
    CHECK(allocation.frame->spillOffset == 48);
    CHECK(allocation.frame->totalBytes % 16 == 0);
}

TEST_CASE("LinearScan.hostCallStackArgumentsReachTheFrame")
{
    // A call under the real Microsoft x64 row with six integer arguments: four in rcx, rdx, r8 and r9, two on
    // the stack above the 32 bytes of shadow space. The selector records the call's need from assignCall()
    // (shadow space included) and the frame's outgoing area covers it; the host's shadow space alone is the
    // frame's floor (ledger carries to T10/T11).
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const target = X64WindowsFakeTarget {};
    auto const types =
        std::vector<isoline::compiler::intermediate::Type>(6, isoline::compiler::intermediate::Type::I64);
    auto const assignment = isoline::compiler::machine::assignCall(
        target.conventionRow(Convention::Windows64), types, {}, memory);
    REQUIRE(assignment.arguments.memoryBytes == 48);
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.store(block, x, 32); // the fifth argument
            b.store(block, x, 40); // the sixth
            f.addCallSite(b.poll(block), assignment.arguments.memoryBytes);
            b.ret(block, x);
        },
        memory,
        target);
    auto const& frame = *allocation.frame;
    CHECK(frame.outgoingBytes == assignment.arguments.memoryBytes);
    CHECK(frame.spillOffset >= frame.outgoingBytes);
    CHECK(frame.totalBytes % 16 == 0);

    // With no call of its own, the frame still holds the host's shadow space: its entry poll calls the host.
    auto const leaf = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.ret(block, x);
        },
        memory,
        target);
    CHECK(leaf.frame->outgoingBytes == 32);
}

TEST_CASE("LinearScan.refusesWhatItCannotAllocate")
{
    auto memory = std::pmr::monotonic_buffer_resource {};

    SECTION("a critical edge")
    {
        auto const allocation = allocateBuilt(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const middle = f.createBlock(Hotness::Normal);
                auto const join = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.constant(entry, x, 1);
                b.branch(entry, x, middle, join); // entry → join is critical: join has two predecessors
                b.jump(middle, join);
                b.ret(join, x);
            },
            FakeTarget {},
            64,
            memory);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().code == CompileErrorCode::InternalVerificationFailed);
        CHECK(allocation.frame.error().pass == "register-allocation");
    }

    SECTION("an instruction asking for more registers than there are")
    {
        auto const allocation = allocateBuilt(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                auto const y = b.general();
                auto const z = b.general();
                b.constant(block, x, 1);
                b.constant(block, y, 2);
                b.constant(block, z, 3);
                auto const result = b.general();
                b.append(
                    block,
                    FakeOpcode::Add,
                    { def(f, result), use(f, x), MemoryOperand { .base = f.name(y), .index = f.name(z) } });
                b.ret(block, result);
            },
            FakeTarget {},
            64,
            memory);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().code == CompileErrorCode::InternalVerificationFailed);
    }

    SECTION("a function the machine verifier refuses")
    {
        auto const allocation = allocateBuilt(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.append(block, FakeOpcode::Constant, { use(f, x), Immediate { 1 } }); // a Def row read
                b.ret(block, x);
            },
            FakeTarget {},
            64,
            memory);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().pass == "machine-verifier");
    }
}

TEST_CASE("LinearScan.honoursCancellation")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto cancellation = CompileCancellation {};
    cancellation.cancel();
    SECTION("at the first interval")
    {
        auto const allocation = allocateBuilt(loopWith(3, false), FakeTarget {}, 64, memory, cancellation);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().code == CompileErrorCode::Cancelled);
    }
    SECTION("past 4'096 intervals, in one block liveness takes without a poll")
    {
        auto const allocation =
            allocateBuilt(manyLiveValues(5'000), FakeTarget {}, 5'000, memory, cancellation);
        REQUIRE_FALSE(allocation.frame.has_value());
        CHECK(allocation.frame.error().code == CompileErrorCode::Cancelled);
    }
}

namespace
{

/// A fixed sequence of 64-bit words (splitmix64), the same on every host and run.
class SplitMix
{
  public:
    explicit SplitMix(uint64_t state) noexcept: _state { state } {}

    /// The next word below @p bound (non-zero).
    uint64_t below(uint64_t bound) noexcept
    {
        _state += 0x9E37'79B9'7F4A'7C15ULL;
        auto mix = _state;
        mix = (mix ^ (mix >> 30U)) * 0xBF58'476D'1CE4'E5B9ULL;
        mix = (mix ^ (mix >> 27U)) * 0x94D0'49BB'1331'11EBULL;
        return (mix ^ (mix >> 31U)) % bound;
    }

  private:
    uint64_t _state;
};

/// Whether a RandomFunction's calls list roots.
enum class RootListings : uint8_t
{
    None,   ///< No call is a safepoint.
    Random, ///< Each call is a safepoint, listing a random few of the values in scope defined once.
};

/// A generator of random, well-formed FakeTarget functions: straight runs of every kind of instruction
/// (fixed, tied, early, calls, polls, memory), diamonds whose arms pass arguments to the join, and loops
/// whose back edges pass arguments to the header, nested, over a pool of values long enough to spill.
class RandomFunction
{
  public:
    RandomFunction(Builder& builder, uint64_t seed, RootListings listings = RootListings::None):
        _b { builder }, _random { seed }, _listings { listings }
    {
    }

    void build()
    {
        auto& f = _b.function();
        _current = f.createBlock(Hotness::Normal);
        auto pool = Pool {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 3))
        {
            pool.general.push_back(_b.general());
            _b.constant(_current, pool.general.back(), 7);
            pool.floats.push_back(_b.floating());
            _b.constantFloat(_current, pool.floats.back());
        }
        region(pool, 3);
        auto const picks = std::to_array({ pick(pool.general), pick(pool.general), pick(pool.general) });
        _b.ret(_current, _b.sum(_current, picks));
    }

  private:
    /// The values in scope, by class.
    struct Pool
    {
        std::vector<VirtualRegister> general;
        std::vector<VirtualRegister> floats;
    };

    VirtualRegister pick(std::vector<VirtualRegister> const& values)
    {
        return values[_random.below(values.size())];
    }

    void region(Pool& pool, uint32_t depth)
    {
        auto const parts = 1 + _random.below(3);
        for ([[maybe_unused]] auto const part: std::views::iota(uint64_t { 0 }, parts))
        {
            straight(pool, 1 + static_cast<uint32_t>(_random.below(6)));
            if (depth == 0)
                continue;
            switch (_random.below(3))
            {
                case 0: diamond(pool, depth - 1); break;
                case 1: loop(pool, depth - 1); break;
                default: break;
            }
        }
    }

    void straight(Pool& pool, uint32_t count)
    {
        auto& f = _b.function();
        auto& values = pool.general;
        for ([[maybe_unused]] auto const index: std::views::iota(0U, count))
        {
            if (_random.below(3) == 0)
            {
                // A Float value: a copy of one in scope, or a constant; calls and polls clobber them too.
                auto const result = _b.floating();
                if (_random.below(4) == 0)
                    _b.constantFloat(_current, result);
                else
                    _b.copyFloat(_current, result, pick(pool.floats));
                pool.floats.push_back(result);
                continue;
            }
            auto const result = _b.general();
            switch (_random.below(12))
            {
                case 0: _b.constant(_current, result, 1); break;
                case 1: _b.add(_current, result, pick(values), pick(values)); break;
                case 2:
                    _b.append(_current,
                              FakeOpcode::Divide,
                              { def(f, result), use(f, pick(values)), use(f, pick(values)) });
                    break;
                case 3:
                    _b.append(_current, FakeOpcode::Copy, { def(f, result), use(f, pick(values)) });
                    _b.append(_current, FakeOpcode::Shift, { useDef(f, result), use(f, pick(values)) });
                    _writtenTwice.push_back(result);
                    break;
                case 4:
                    _b.append(_current, FakeOpcode::EarlyClobber, { early(f, result), use(f, pick(values)) });
                    break;
                case 5:
                    _b.append(_current, FakeOpcode::Copy, { def(f, result), use(f, pick(values)) });
                    _b.append(_current, FakeOpcode::AddTied, { useDef(f, result), use(f, pick(values)) });
                    _writtenTwice.push_back(result);
                    break;
                case 6:
                    listRoots(_b.call(_current), values);
                    _b.load(_current, result);
                    break;
                case 7:
                    _b.poll(_current);
                    _b.add(_current, result, pick(values), pick(values));
                    break;
                case 8:
                    _b.store(_current, pick(values));
                    _b.load(_current, result, 8);
                    break;
                case 9:
                    // A call's arguments in g0 and g1, either operand order.
                    _b.append(_current,
                              _random.below(2) == 0 ? FakeOpcode::PassArguments
                                                    : FakeOpcode::PassArgumentsSwapped,
                              { use(f, pick(values)), use(f, pick(values)) });
                    _b.add(_current, result, pick(values), pick(values));
                    break;
                case 10:
                    // An indirect call reads its target from a register while it clobbers every one.
                    _b.callIndirect(_current, pick(values), result);
                    break;
                default: _b.constant(_current, result, 2); break;
            }
            values.push_back(result);
        }
    }

    /// Makes the call at @p call a safepoint listing about a third of @p values, each once, as RootListings
    /// has it: a root is defined once (verifyRootCells()), so none written twice.
    void listRoots(uint32_t call, std::vector<VirtualRegister> const& values)
    {
        if (_listings == RootListings::None)
            return;
        auto roots = std::vector<VirtualRegister> {};
        for (auto const value: values)
            if (!std::ranges::contains(_writtenTwice, value) && !std::ranges::contains(roots, value)
                && _random.below(3) == 0)
                roots.push_back(value);
        _b.function().addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = call },
                                   std::span<VirtualRegister const> { roots });
    }

    /// The arguments an edge passes: two General values and one Float, picked from @p pool.
    std::array<VirtualRegister, 3> arguments(Pool const& pool)
    {
        return { pick(pool.general), pick(pool.general), pick(pool.floats) };
    }

    /// Gives @p block the parameters arguments() passes, and adds them to @p pool.
    void parameters(BlockId block, Pool& pool)
    {
        auto const values = std::to_array({ _b.general(), _b.general(), _b.floating() });
        _b.function().setParameters(block, values);
        pool.general.push_back(values[0]);
        pool.general.push_back(values[1]);
        pool.floats.push_back(values[2]);
    }

    void diamond(Pool& pool, uint32_t depth)
    {
        auto& f = _b.function();
        auto const left = f.createBlock(Hotness::Normal);
        auto const right = f.createBlock(_random.below(2) == 0 ? Hotness::Normal : Hotness::Cold);
        auto const join = f.createBlock(Hotness::Normal);
        _b.branch(_current, pick(pool.general), left, right);
        for (auto const arm: { left, right })
        {
            _current = arm;
            auto armPool = pool;
            region(armPool, depth);
            _b.jumpWith(_current, join, arguments(armPool));
        }
        parameters(join, pool);
        _current = join;
    }

    void loop(Pool& pool, uint32_t depth)
    {
        auto& f = _b.function();
        auto const header = f.createBlock(Hotness::Normal);
        auto const body = f.createBlock(Hotness::Normal);
        auto const exit = f.createBlock(Hotness::Normal);
        _b.jumpWith(_current, header, arguments(pool));
        auto inner = pool;
        parameters(header, inner);
        auto const counter = inner.general[inner.general.size() - 2];
        _b.branch(header, counter, body, exit);
        _current = body;
        region(inner, depth);
        _b.jumpWith(_current, header, arguments(inner));
        _current = exit;
        // After the loop: what was in scope before it, and the header's parameters.
        auto const header0 = f.parameters(header);
        pool.general.push_back(header0[0]);
        pool.general.push_back(header0[1]);
        pool.floats.push_back(header0[2]);
    }

    Builder& _b;
    SplitMix _random;
    RootListings _listings;
    std::vector<VirtualRegister> _writtenTwice; ///< The values a copy and a tied instruction write.
    BlockId _current {};
};

} // namespace

TEST_CASE("LinearScan.stopsAtEveryPoll")
{
    // Asked at every step, not every 65'536, a Stop answered to each question in turn lands at every poll of
    // a small function's allocation, each of its walks, tables, counts and tails included: a loop of values
    // live across a call, which spill on FakeTarget's two registers per class, copy into and out of fixed
    // registers and move on the loop's edges. Each run ends Cancelled at the question that stopped it, and
    // the run no answer stops allocates.
    auto const interruptionAt = [](uint64_t continues) {
        return isoline::compiler::intermediate::testing::StoppingInterruption { continues, 1 };
    };
    for (auto const continues: std::views::iota(uint64_t { 0 }))
    {
        INFO("stopped at question " << continues + 1);
        REQUIRE(continues < 100'000);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const interruption = interruptionAt(continues);
        auto const allocation = allocateAsking(loopWith(6, true), FakeTarget {}, 64, memory, interruption);
        if (allocation.frame.has_value())
        {
            CHECK(continues > 100);
            CHECK(interruption.questions() <= continues);
            break;
        }
        CHECK(allocation.frame.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
}

TEST_CASE("LinearScan.stopsAtEveryPollOfARootsStores")
{
    // As stopsAtEveryPoll, over a function with a root (P5b Decision D16): a value in a safepoint's root
    // set, values live across the call. A Stop lands at every poll of the allocation, the walk that stores
    // each root into its cell included, and the run no answer stops allocates.
    auto root = VirtualRegister {};
    auto const build = [&root](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        root = b.general();
        b.constant(block, root, 7);
        auto values = std::vector<VirtualRegister> {};
        for (auto const index: std::views::iota(0, 4))
        {
            values.push_back(b.general());
            b.constant(block, values.back(), index);
        }
        auto const call = b.call(block);
        f.addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = call, .opaqueCount = 4 },
                       std::array { root });
        b.ret(block, b.sum(block, values));
    };
    for (auto const continues: std::views::iota(uint64_t { 0 }))
    {
        INFO("stopped at question " << continues + 1);
        REQUIRE(continues < 100'000);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const interruption =
            isoline::compiler::intermediate::testing::StoppingInterruption { continues, 1 };
        auto const allocation = allocateAsking(build, FakeTarget {}, 64, memory, interruption);
        if (allocation.frame.has_value())
        {
            CHECK(continues > 10);
            CHECK(allocation.after.rootCell(root) != isoline::compiler::machine::NoRootCell);
            break;
        }
        CHECK(allocation.frame.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
}

TEST_CASE("LinearScan.randomFunctionsCheck")
{
    // Each seed's function is allocated and re-simulated by the AssignmentChecker: every read finds its
    // value.
    auto spilled = uint64_t { 0 };
    auto moves = uint64_t { 0 };
    auto scratched = 0;
    for (auto const seed: std::views::iota(uint64_t { 1 }, uint64_t { 401 }))
    {
        INFO("seed " << seed);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [seed](Builder& b) { RandomFunction { b, seed }.build(); }, memory, FakeTarget {}, 100'000);
        spilled += spillSlots(*allocation.frame);
        moves += allocation.after.moveCount();
        auto const all = allMoves(allocation.after);
        auto const scratch = allocation.frame->spillOffset + allocation.frame->spillBytes - 8;
        if (std::ranges::any_of(all, [&](Move const& move) {
                return move.to.kind == LocationKind::Slot && move.to.index == scratch;
            }))
            ++scratched;
    }
    // The shapes reach what they are for: spills, moves, and cycles broken through the scratch slot.
    CHECK(spilled > 1'000);
    CHECK(moves > 10'000);
    CHECK(scratched > 0);
}

namespace
{

/// The FakeTarget a FakeForwardingTarget forwards to: its first base, so constructed before the forwarding.
struct HeldFake
{
    FakeTarget fake {}; ///< The target forwarded to.
};

/// A target that forwards to a FakeTarget of its own, for test targets that change one answer of it. It
/// forwards to its own member, so it is neither copied nor moved.
class FakeForwardingTarget: private HeldFake, public isoline::compiler::machine::testing::ForwardingTarget
{
  public:
    FakeForwardingTarget() noexcept: isoline::compiler::machine::testing::ForwardingTarget { fake } {}
    FakeForwardingTarget(FakeForwardingTarget const&) = delete;
    FakeForwardingTarget(FakeForwardingTarget&&) = delete;
    FakeForwardingTarget& operator=(FakeForwardingTarget const&) = delete;
    FakeForwardingTarget& operator=(FakeForwardingTarget&&) = delete;
    ~FakeForwardingTarget() override = default;
};

/// FakeTarget without Float registers: a target bug the allocator refuses rather than trusts.
class NoFloatTarget final: public FakeForwardingTarget
{
  public:
    [[nodiscard]] std::span<PhysicalRegister const> allocatable(
        RegisterClass registerClass) const noexcept override
    {
        return registerClass == RegisterClass::Float ? std::span<PhysicalRegister const> {}
                                                     : FakeForwardingTarget::allocatable(registerClass);
    }
};

/// FakeTarget that cancels @p cancellation at the scan's @p after-th placement: the scan asks for the
/// registers of each child it places, and nothing before the scan does.
class CancellingTarget final: public FakeForwardingTarget
{
  public:
    CancellingTarget(CompileCancellation& cancellation, uint32_t after) noexcept:
        _cancellation { &cancellation }, _after { after }
    {
    }

    [[nodiscard]] std::span<PhysicalRegister const> allocatable(
        RegisterClass registerClass) const noexcept override
    {
        if (++_asked == _after)
            _cancellation->cancel();
        return FakeForwardingTarget::allocatable(registerClass);
    }

    [[nodiscard]] uint32_t asked() const noexcept { return _asked; }

  private:
    CompileCancellation* _cancellation;
    uint32_t _after;
    mutable uint32_t _asked = 0; ///< How often the scan asked: the test's probe, not the target's state.
};

/// Allocates @p build on @p target under @p limits, without the check.
std::expected<FrameLayout, CompileError> allocateOn(Build const& build,
                                                    isoline::compiler::machine::ITarget const& target,
                                                    std::pmr::memory_resource& memory,
                                                    CompileLimits const& limits = CompileLimits {})
{
    auto function = MachineFunction { memory };
    auto builder = Builder { function };
    build(builder);
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    return LinearScanAllocator { limits }.allocate(function, target, 64, neverInterrupted, *allocationArena);
}

/// Whether @p result is the allocator's refusal of a function it cannot take.
bool isRefusedAsIllFormed(std::expected<FrameLayout, CompileError> const& result)
{
    return !result.has_value() && result.error().code == CompileErrorCode::InternalVerificationFailed
           && result.error().pass == "register-allocation";
}

} // namespace

TEST_CASE("LinearScan.refusesWhatTheSelectorMustNotMake")
{
    auto memory = std::pmr::monotonic_buffer_resource {};

    SECTION("a fixed definition no instruction follows: its copy out has no gap")
    {
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const result = b.general();
                auto operands = clobbers();
                operands.push_back(def(f, result)); // the call's result, fixed to g0, as the block's last one
                std::ignore = f.append(block, opcodeOf(FakeOpcode::Call), operands);
            },
            FakeTarget {},
            memory);
        CHECK(isRefusedAsIllFormed(result));
    }

    SECTION("a jump that reads a register, into a block of two predecessors: its edge moves fit neither")
    {
        // The moves of a block's only edge go before its terminator, unless the terminator reads a register
        // (a switch whose entries all take one edge reads its index); then they go into the target, which
        // needs the edge as its only way in. Here the target has two.
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const left = f.createBlock(Hotness::Normal);
                auto const right = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                auto const y = b.general();
                b.constant(entry, x, 1);
                b.constant(entry, y, 2);
                b.branch(entry, x, left, right);
                auto const arguments = std::to_array({ x });
                auto const edge =
                    std::to_array<EdgeTo>({ EdgeTo { .target = exit, .arguments = arguments } });
                f.setEdges(left, edge);
                b.append(
                    left, FakeOpcode::Jump, { use(f, x), isoline::compiler::machine::testing::label(exit) });
                b.jump(right, exit, { y });
                auto const p = b.general();
                f.setParameters(exit, std::to_array({ p }));
                b.ret(exit, p);
            },
            FakeTarget {},
            memory);
        CHECK(isRefusedAsIllFormed(result));
    }

    SECTION("a jump that reads a register, into a block it alone enters: its edge moves go into the target")
    {
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.constant(entry, x, 1);
                auto const edge = std::to_array<EdgeTo>({ EdgeTo { .target = exit } });
                f.setEdges(entry, edge);
                b.append(
                    entry, FakeOpcode::Jump, { use(f, x), isoline::compiler::machine::testing::label(exit) });
                b.ret(exit, x);
            },
            FakeTarget {},
            memory);
        CHECK(result.has_value());
    }

    SECTION("an edge into a block without instructions")
    {
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const empty = f.createBlock(Hotness::Normal);
                auto const other = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.constant(entry, x, 1);
                b.branch(entry, x, empty, other);
                b.ret(other, x);
            },
            FakeTarget {},
            memory);
        CHECK(isRefusedAsIllFormed(result));
    }

    SECTION("a class without registers")
    {
        auto const target = NoFloatTarget {};
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const p = b.floating();
                auto const q = b.floating();
                b.copyFloat(block, p, q);
                auto const x = b.general();
                b.constant(block, x, 1);
                b.ret(block, x);
            },
            target,
            memory);
        CHECK(isRefusedAsIllFormed(result));
    }
}

TEST_CASE("LinearScan.refusesPastItsCaps")
{
    auto memory = std::pmr::monotonic_buffer_resource {};

    SECTION("liveness past maxLiveInEntries")
    {
        auto limits = CompileLimits {};
        limits.maxLiveInEntries = 1;
        auto const result = allocateOn(loopWith(2, false), FakeTarget {}, memory, limits);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == CompileErrorCode::LiveSetTooLarge);
    }

    SECTION("an outgoing area past 32 bits")
    {
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                f.addCallSite(b.call(block), std::numeric_limits<uint32_t>::max());
                auto const x = b.general();
                b.constant(block, x, 1);
                b.ret(block, x);
            },
            FakeTarget {},
            memory);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == CompileErrorCode::FrameTooLarge);
        CHECK(result.error().requested > std::numeric_limits<uint32_t>::max());
    }

    SECTION("spill slots past 32 bits of offset")
    {
        auto const result = allocateOn(
            [](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.constant(block, x, 1);
                f.addCallSite(b.call(block), std::numeric_limits<uint32_t>::max() - 15);
                auto const y = b.general();
                b.add(block, y, x, x);
                b.ret(block, y);
            },
            FakeTarget {},
            memory);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().code == CompileErrorCode::FrameTooLarge);
    }
}

TEST_CASE("LinearScan.keepsPhysicalRegistersFromEntryToRead")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // The entry block reads g0 and g1 as the convention's arguments before anything defines them, and a load
    // addresses through g1: nothing may take g0 before its read, nor g1 before the load.
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const argument = b.general();
            b.append(
                block,
                FakeOpcode::Copy,
                { def(f, argument),
                  physical({ .registerClass = RegisterClass::General, .number = 0 }, OperandRole::Use) });
            auto const x = b.general();
            b.constant(block, x, 1);
            auto const loaded = b.general();
            b.append(
                block, FakeOpcode::Load, { def(f, loaded), MemoryOperand { .base = generalRegister(1) } });
            auto const sum = b.general();
            b.add(block, sum, x, argument);
            auto const total = b.general();
            b.add(block, total, sum, loaded);
            b.ret(block, total);
        },
        memory);
    // x is defined while g1 still holds the load's base: it takes g0 from the argument, which spills.
    auto const moves = allMoves(allocation.after);
    CHECK(spillSlots(*allocation.frame) >= 1);
    CHECK(std::ranges::any_of(moves, [](Move const& move) { return move.to.kind == LocationKind::Slot; }));
}

namespace
{

/// A value that calls evict at once, then read between each two of @p reads calls: each read reloads it, and
/// going back to its slot after it asks whether the slot still holds it.
Build readsBetweenCalls(uint32_t reads)
{
    return [=](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        auto const value = b.general();
        b.constant(block, value, 5);
        for ([[maybe_unused]] auto const read: std::views::iota(0U, reads))
        {
            b.call(block);
            auto const sum = b.general();
            b.add(block, sum, value, value);
            b.store(block, sum);
        }
        b.ret(block, value);
    };
}

/// A value copied in each of @p arms blocks that a chain of branches reaches, and dead after its copy there:
/// a live range per arm, and every copy has it for its loop partner, which ranks each register the copy may
/// take.
Build copiesInArms(uint32_t arms)
{
    return [=](Builder& b) {
        auto& f = b.function();
        auto current = f.createBlock(Hotness::Normal);
        auto const exit = f.createBlock(Hotness::Normal);
        auto const value = b.general();
        b.constant(current, value, 5);
        auto const condition = b.general();
        b.constant(current, condition, 1);
        for ([[maybe_unused]] auto const index: std::views::iota(0U, arms))
        {
            auto const arm = f.createBlock(Hotness::Normal);
            auto const next = f.createBlock(Hotness::Normal);
            b.branch(current, condition, arm, next);
            auto const copy = b.general();
            b.append(arm, FakeOpcode::Copy, { def(f, copy), use(f, value) });
            b.store(arm, copy);
            auto const tail = b.general();
            b.constant(arm, tail);
            b.store(arm, tail);
            b.jump(arm, exit);
            current = next;
        }
        b.jump(current, exit);
        auto const result = b.general();
        b.constant(exit, result);
        b.ret(exit, result);
    };
}

/// The work the gap moves of an allocation of @p build do to leave out stores.
uint64_t moveWorkOf(Build const& build)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto builder = Builder { function };
    build(builder);
    auto work = ScanWork {};
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = LinearScanAllocator { CompileLimits {}, work }.allocate(
        function, FakeTarget {}, 64, neverInterrupted, *allocationArena);
    REQUIRE(frame.has_value());
    return work.moveSteps;
}

} // namespace

TEST_CASE("LinearScan.slotRefillsAreLinearInTheReads")
{
    // Counted rather than timed: whether a value's slot still holds it after a read looks only at the uses
    // and fixed copies between its reload and its return to the slot, so four times the reads are about four
    // times the work, not sixteen.
    auto const quarter = moveWorkOf(readsBetweenCalls(1'000));
    auto const full = moveWorkOf(readsBetweenCalls(4'000));
    CHECK(quarter >= 1'000); // each read's return to the slot is looked at
    INFO("1'000: " << quarter << " steps, 4'000: " << full << " steps");
    CHECK(full < quarter * 5);
}

TEST_CASE("LinearScan.slotRefillsOfManyReadsAreQuick", "[.perf]")
{
    // A value evicted early and read 100'000 times later: well under a second.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const started = std::chrono::steady_clock::now();
    auto const allocation = allocateBuilt(readsBetweenCalls(100'000), FakeTarget {}, 64, memory);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    REQUIRE(allocation.frame.has_value());
    INFO(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms");
    CHECK(elapsed < std::chrono::milliseconds { 1'000 });
}

TEST_CASE("LinearScan.loopPartnerRankingIsLinearInItsRanges")
{
    // Counted rather than timed: N copies of one value whose live ranges are N arms. Whether a fixed range
    // takes a register while the loop partner lives is read off once per partner, not walked over its N
    // ranges at each copy's placement, so four times the arms are about four times the work, not sixteen.
    auto const quarter = scanWorkOf(copiesInArms(250), 64);
    auto const full = scanWorkOf(copiesInArms(1'000), 64);
    INFO("250: " << quarter << " steps, 1'000: " << full << " steps");
    CHECK(full < quarter * 5);
}

TEST_CASE("LinearScan.storesAValueToItsSlotOnlyWhenItChanged")
{
    // A value live across calls, which clobber every register, waits in its slot and is reloaded around each
    // use: stored once, after its definition. Going back to the slot after a use writes what the slot holds
    // already, so it is not stored again; nor across a block entry, nor after a tied operand or a definition
    // fixed to a register rewrote it (each a store more), and the assignment checker sees the slot hold the
    // value wherever it is read from it.
    enum class Rewrite : uint8_t
    {
        None,  ///< Nothing rewrites the value.
        Tied,  ///< A tied add rewrites it after its second use.
        Fixed, ///< A division, its result fixed to g0, rewrites it after its second use.
    };
    struct Row
    {
        std::string_view name;
        Rewrite rewrite;
        bool jumps; ///< Whether a block boundary lies between its second use and the next call.
        std::ptrdiff_t stores;
    };
    auto const rows = std::to_array<Row>({
        { "used between calls", Rewrite::None, false, 1 },
        { "rewritten in place", Rewrite::Tied, false, 2 },
        { "rewritten by a fixed definition", Rewrite::Fixed, false, 2 },
        { "reloaded in another block", Rewrite::None, true, 2 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto block = f.createBlock(Hotness::Normal);
                auto const value = b.general();
                b.constant(block, value, 5);
                for (auto const round: std::views::iota(0, 4))
                {
                    b.call(block);
                    auto const sum = b.general();
                    b.add(block, sum, value, value);
                    b.store(block, sum);
                    if (round == 1 && row.rewrite == Rewrite::Tied)
                        b.append(block, FakeOpcode::AddTied, { useDef(f, value), use(f, value) });
                    if (round == 1 && row.rewrite == Rewrite::Fixed)
                        b.append(block, FakeOpcode::Divide, { def(f, value), use(f, value), use(f, value) });
                    if (round == 1 && row.jumps)
                    {
                        auto const next = f.createBlock(Hotness::Normal);
                        b.jump(block, next, {});
                        block = next;
                        auto const again = b.general();
                        b.add(block, again, value, value);
                        b.store(block, again);
                    }
                }
                b.ret(block, value);
            },
            memory);
        // Every store is the value's: no other value lives across a call.
        auto const moves = allMoves(allocation.after);
        auto const stores = std::ranges::count_if(moves, [](Move const& move) {
            return move.to.kind == LocationKind::Slot && move.from.kind != LocationKind::Slot;
        });
        CHECK(stores == row.stores);
    }
}

TEST_CASE("LinearScan.storesAValueAFixedDefinitionRewrote")
{
    // A value waits in its slot past two fixed arguments that take both registers, is reloaded before its
    // read and kept in a register up to a call, read once more after a division whose result is fixed to g0
    // rewrote it in between: going back to the slot before the call must store it, though no use in between
    // writes it (the fixed definition writes it through its copy out of g0). The checker sees the value read
    // after the call from the slot.
    auto memory = std::pmr::monotonic_buffer_resource {};
    allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const value = b.general();
            b.constant(block, value, 7);
            auto const first = b.general();
            auto const second = b.general();
            b.constant(block, first, 1);
            b.constant(block, second, 2);
            b.append(block, FakeOpcode::PassArguments, { use(f, first), use(f, second) });
            auto const sum = b.general();
            b.add(block, sum, value, value);
            b.store(block, sum);
            b.append(block, FakeOpcode::Divide, { def(f, value), use(f, value), use(f, value) });
            auto const quotient = b.general();
            b.add(block, quotient, value, value);
            b.store(block, quotient);
            b.call(block);
            auto const again = b.general();
            b.add(block, again, value, value);
            b.store(block, again);
            b.ret(block, value);
        },
        memory,
        FakeTarget {});
}

TEST_CASE("LinearScan.loopCarriedValuesShareTheirParametersSlots")
{
    // Six values a loop carries across a call, which clobbers every register: each waits in its slot, and
    // each argument takes its parameter's (its edge partner's), whose lifetime ends before the argument's
    // begins. The back edge
    // then moves nothing from one slot to another (a load and a store on every pass, on the chain the next
    // pass reads), and the checker sees every slot hold its value.
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto initial = std::vector<VirtualRegister> {};
                auto parameters = std::vector<VirtualRegister> {};
                auto arguments = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0, 6))
                {
                    initial.push_back(b.general());
                    b.constant(entry, initial.back(), index);
                    parameters.push_back(b.general());
                    arguments.push_back(b.general());
                }
                b.jumpWith(entry, header, initial);
                f.setParameters(header, parameters);
                b.call(header);
                // Each parameter is copied before it is read, and each argument is a copy rewritten in place,
                // as two-address code has them: their copies' partners come first among the loop's, so only
                // the edge pairs a parameter with its argument. The arguments are made in the reverse order
                // of the parameters' last reads, so that no slot freed first lands on its partner by chance.
                auto sums = std::vector<VirtualRegister> {};
                for (auto const parameter: parameters)
                {
                    auto const copied = b.general();
                    b.append(header, FakeOpcode::Copy, { def(f, copied), use(f, parameter) });
                    sums.push_back(b.general());
                    b.add(header, sums.back(), copied, copied);
                }
                for (auto const index:
                     std::views::iota(std::size_t { 0 }, parameters.size()) | std::views::reverse)
                {
                    b.append(header, FakeOpcode::Copy, { def(f, arguments[index]), use(f, sums[index]) });
                    b.append(
                        header, FakeOpcode::AddTied, { useDef(f, arguments[index]), use(f, sums[index]) });
                }
                auto const condition = b.general();
                b.constant(header, condition, 1);
                b.branch(header, condition, latch, exit);
                b.jumpWith(latch, header, arguments);
                b.ret(exit, b.sum(exit, arguments));
            },
            memory,
            target);
        auto const moves = allMoves(allocation.after);
        auto const slotToSlot = std::ranges::count_if(moves, [](Move const& move) {
            return move.from.kind == LocationKind::Slot && move.to.kind == LocationKind::Slot;
        });
        CHECK(slotToSlot == 0);
    });
}

TEST_CASE("LinearScan.slotToSlotMovesGoThroughAFreeRegister")
{
    // Six values a loop rotates (each parameter takes the next one's value) across a call, which clobbers
    // every register: all wait in their slots, and the back edge moves each from one slot to another, which
    // no slot sharing can avoid, the values being live at once. No register holds anything there, so each
    // such move goes through one, a load and a store, rather than memory to memory; the checker sees every
    // value arrive.
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto initial = std::vector<VirtualRegister> {};
                auto parameters = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0, 6))
                {
                    initial.push_back(b.general());
                    b.constant(entry, initial.back(), index);
                    parameters.push_back(b.general());
                }
                b.jumpWith(entry, header, initial);
                f.setParameters(header, parameters);
                b.call(header);
                auto const condition = b.general();
                b.constant(header, condition, 1);
                b.branch(header, condition, latch, exit);
                auto rotated = std::vector<VirtualRegister> { parameters.begin() + 1, parameters.end() };
                rotated.push_back(parameters.front());
                b.jumpWith(latch, header, rotated);
                b.ret(exit, b.sum(exit, parameters));
            },
            memory,
            target);
        auto const moves = allMoves(allocation.after);
        CHECK(std::ranges::none_of(moves, [](Move const& move) {
            return move.from.kind == LocationKind::Slot && move.to.kind == LocationKind::Slot;
        }));
    });
}

TEST_CASE("LinearScan.slotToSlotMovesGoThroughAFreeFloatRegister")
{
    // #42 (chacha20's rounds loop): a loop keeps as many values as there are General registers, which it
    // reads in every iteration, and rotates three more it never reads, which wait in their slots. Its back
    // edge moves each of those from one slot to another while every General register is taken; a Float
    // register none holds carries the word instead (a load and a store, not a push and a pop of memory
    // operands). The checker sees every value arrive.
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto initial = std::vector<VirtualRegister> {};
                auto parameters = std::vector<VirtualRegister> {};
                auto const kept = registerCount(target, RegisterClass::General);
                for (auto const index: std::views::iota(uint32_t { 0 }, kept + 3))
                {
                    initial.push_back(b.general());
                    b.constant(entry, initial.back(), index);
                    parameters.push_back(b.general());
                }
                b.jumpWith(entry, header, initial);
                f.setParameters(header, parameters);
                auto const keptValues = std::span { parameters }.first(kept);
                for (auto const value: keptValues)
                    b.store(header, value);
                b.branch(header, parameters.front(), latch, exit);
                auto passed = std::vector<VirtualRegister> { keptValues.begin(), keptValues.end() };
                passed.push_back(parameters[kept + 1]);
                passed.push_back(parameters[kept + 2]);
                passed.push_back(parameters[kept]);
                b.jumpWith(latch, header, passed);
                b.ret(exit, b.sum(exit, parameters));
            },
            memory,
            target);
        auto const moves = allMoves(allocation.after);
        for (auto const& move: moves)
            UNSCOPED_INFO(static_cast<int>(move.from.kind)
                          << ":" << static_cast<int>(move.from.registerClass) << ":" << move.from.index
                          << " -> " << static_cast<int>(move.to.kind) << ":"
                          << static_cast<int>(move.to.registerClass) << ":" << move.to.index);
        CHECK(std::ranges::none_of(moves, [](Move const& move) {
            return move.from.kind == LocationKind::Slot && move.to.kind == LocationKind::Slot;
        }));
    });
}

TEST_CASE("LinearScan.aLoopParameterLivePastALaterCallSharesItsPartnersRegister")
{
    // #42 (micro-memory's countdown after #413): a loop's parameter, which its header tests before the body
    // copies it, lives past a call after the loop, so no register is free for it throughout; its value comes
    // in from a divide, in g0, which hints g0. In the body its partner, the value the back edge passes, lives
    // across a divide, which takes g0. Among the registers free as long, the parameter takes one its partner
    // can keep too, not the hint: the back edge moves nothing, rather than a move into it on every
    // iteration. Five values live across the loop and the call take the registers the call preserves. The
    // checker sees every value arrive.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const header = f.createBlock(Hotness::Normal);
            auto const body = f.createBlock(Hotness::Normal);
            auto const exit = f.createBlock(Hotness::Normal);
            auto kept = std::vector<VirtualRegister> {};
            for (auto const index: std::views::iota(0, 5))
            {
                kept.push_back(b.general());
                b.constant(entry, kept.back(), index);
            }
            auto const hundred = b.general();
            b.constant(entry, hundred, 100);
            auto const seven = b.general();
            b.constant(entry, seven, 7);
            auto const initial = b.general();
            b.append(entry, FakeOpcode::Divide, { def(f, initial), use(f, hundred), use(f, seven) });
            b.jumpWith(entry, header, std::vector<VirtualRegister> { initial });
            auto const carried = b.general();
            f.setParameters(header, std::vector<VirtualRegister> { carried });
            b.branch(header, carried, body, exit);
            auto const step = b.general();
            b.append(body, FakeOpcode::Copy, { def(f, step), use(f, carried) });
            auto const quotient = b.general();
            b.append(body, FakeOpcode::Divide, { def(f, quotient), use(f, hundred), use(f, seven) });
            b.append(body, FakeOpcode::AddTied, { useDef(f, step), use(f, quotient) });
            b.jumpWith(body, header, std::vector<VirtualRegister> { step });
            b.call(exit);
            auto values = kept;
            values.push_back(carried);
            b.ret(exit, b.sum(exit, values));
        },
        memory,
        X64FakeTarget {});
    // The back edge's moves: none where the partners share a register.
    auto const& after = allocation.after;
    auto const jump = after.instructions(BlockId { 2 }).back();
    CHECK(after.movesBefore(jump).empty());
}

TEST_CASE("LinearScan.loopParametersALoopDoesNotTouchStayInTheirSlots")
{
    // A loop carries a value it neither reads nor writes, and passes two arguments in every iteration,
    // fixed to g0 and g1, which evict the value the header gave a register. The eviction cuts it at the
    // loop's entry, which is its own start: rather than taking a register at every back edge and being
    // stored again before the arguments, the parameter waits in its slot through the loop (base64's decoder
    // loaded and stored such values in every iteration): no move in the loop touches a slot. The checker
    // sees the value arrive after the loop.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const header = f.createBlock(Hotness::Normal);
            auto const latch = f.createBlock(Hotness::Normal);
            auto const exit = f.createBlock(Hotness::Normal);
            auto const initial = b.general();
            b.constant(entry, initial, 7);
            auto const carried = b.general();
            b.jumpWith(entry, header, std::vector<VirtualRegister> { initial });
            f.setParameters(header, std::vector<VirtualRegister> { carried });
            auto const first = b.general();
            auto const second = b.general();
            b.constant(header, second, 2);
            b.constant(header, first, 1);
            b.append(header, FakeOpcode::PassArguments, { use(f, first), use(f, second) });
            auto const condition = b.general();
            b.constant(header, condition, 1);
            b.branch(header, condition, latch, exit);
            b.jumpWith(latch, header, std::vector<VirtualRegister> { carried });
            b.ret(exit, carried);
        },
        memory,
        FakeTarget {});
    auto const& after = allocation.after;
    auto slotMoves = std::size_t { 0 };
    for (auto const block: { BlockId { 1 }, BlockId { 2 } })
        for (auto const instruction: after.instructions(block))
            for (auto const& move: after.movesBefore(instruction))
                if (move.from.kind == LocationKind::Slot || move.to.kind == LocationKind::Slot)
                    ++slotMoves;
    CHECK(slotMoves == 0);
}

TEST_CASE("LinearScan.moveCyclesGoThroughAFreeRegister")
{
    // Two values a loop swaps on its back edge, with a register to spare: the edge's parallel moves are a
    // cycle, broken through a register no value holds around the gap (three register moves), not through
    // the scratch slot (a store and a load); the checker sees both values arrive.
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto initial = std::vector<VirtualRegister> {};
                auto parameters = std::vector<VirtualRegister> {};
                for (auto const index: std::views::iota(0, 2))
                {
                    initial.push_back(b.general());
                    b.constant(entry, initial.back(), index);
                    parameters.push_back(b.general());
                }
                b.jumpWith(entry, header, initial);
                f.setParameters(header, parameters);
                auto const condition = b.general();
                b.constant(header, condition, 1);
                b.branch(header, condition, latch, exit);
                b.jumpWith(latch, header, std::vector<VirtualRegister> { parameters[1], parameters[0] });
                b.ret(exit, b.sum(exit, parameters));
            },
            memory,
            target);
        // With two registers, both hold a value, and the cycle takes the scratch slot.
        auto const spare = target.allocatable(RegisterClass::General).size() > 2;
        auto const moves = allMoves(allocation.after);
        CHECK(std::ranges::none_of(moves,
                                   [](Move const& move) {
                                       return move.from.kind == LocationKind::Slot
                                              || move.to.kind == LocationKind::Slot;
                                   })
              == spare);
    });
}

TEST_CASE("LinearScan.loopCarriedValuesTakeTheirParametersRegisters")
{
    // A sum and a bound a loop carries, the bound read in the body and reloaded on the back edge (as a shared
    // memory's is after an atomic access), the sum's operands both dying where the next sum is made: the next
    // sum takes the sum parameter's register and the reloaded bound the bound's, so that the back edge moves
    // nothing. Placed by the register order alone, they crossed, and the edge was a three-move swap cycle.
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto backEdge = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const initialSum = b.general();
                auto const initialBound = b.general();
                b.constant(entry, initialSum, 0);
                b.load(entry, initialBound);
                b.jump(entry, header, { initialSum, initialBound });
                auto const sum = b.general();
                auto const bound = b.general();
                f.setParameters(header, std::to_array({ sum, bound }));
                auto const checked = b.general();
                b.add(header, checked, bound, bound);
                auto const loaded = b.general();
                b.load(header, loaded);
                auto const next = b.general();
                b.add(header, next, sum, loaded);
                b.branch(header, checked, latch, exit);
                auto const reloaded = b.general();
                b.load(latch, reloaded, 8);
                b.jump(latch, header, { next, reloaded });
                backEdge = f.instructionCount() - 1;
                b.ret(exit, next);
            },
            memory,
            target);
        REQUIRE(allocation.frame.has_value());
        CHECK(allocation.after.movesBefore(backEdge).empty());
    });
}

TEST_CASE("LinearScan.aValueCopiedOutOfALoopKeepsItsHint")
{
    // A parameter of the block after a loop, given a value the loop made and, from another path, a constant,
    // and returned: it takes the return register its copy at the return goes to, not the loop value's, which
    // only an exit edge joins it to and which would cost a move on the way out (shootout-fib2's base case).
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto returned = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const base = f.createBlock(Hotness::Normal);
                auto const preheader = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                auto const after = f.createBlock(Hotness::Normal);
                auto const initial = b.general();
                auto const taken = b.general();
                b.load(entry, initial);
                b.load(entry, taken, 8);
                b.branch(entry, taken, preheader, base);
                auto const one = b.general();
                b.constant(base, one, 1);
                b.jump(base, after, { one });
                b.jump(preheader, header, { initial });
                auto const counter = b.general();
                f.setParameters(header, std::to_array({ counter }));
                auto const next = b.general();
                b.add(header, next, counter, counter);
                auto const again = b.general();
                b.load(header, again, 16);
                b.branch(header, again, latch, exit);
                b.jump(latch, header, { next });
                b.jump(exit, after, { next });
                auto const result = b.general();
                f.setParameters(after, std::to_array({ result }));
                b.ret(after, result);
                returned = f.instructionCount() - 1;
            },
            memory,
            target);
        REQUIRE(allocation.frame.has_value());
        CHECK(allocation.after.movesBefore(returned).empty());
    });
}

TEST_CASE("LinearScan.readsAnIndirectCallsTargetFromARegister")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // The target lives on past the call, which clobbers every register: it is read from one at the call and
    // stored to its slot in the gap before, then reloaded after.
    auto call = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const target = b.general();
            b.constant(block, target, 64);
            auto const returned = b.general();
            call = b.callIndirect(block, target, returned);
            auto const total = b.general();
            b.add(block, total, returned, target);
            b.ret(block, total);
        },
        memory);
    CHECK(nameOf(allocation.after, call, 0).kind == RegisterKind::Physical);
    CHECK(std::ranges::any_of(allocation.after.movesBefore(call),
                              [](Move const& move) { return move.to.kind == LocationKind::Slot; }));
}

TEST_CASE("LinearScan.leavesUnreachableBlocksAlone")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto orphan = uint32_t { 0 };
    auto const allocation = allocateBuilt(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const unreachable = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            b.constant(entry, x, 1);
            b.ret(entry, x);
            auto const y = b.general();
            orphan = b.constant(unreachable, y, 2);
            b.ret(unreachable, y);
        },
        FakeTarget {},
        64,
        memory);
    REQUIRE(allocation.frame.has_value());
    // linearize() leaves the block out: it is never encoded, and keeps its virtual registers.
    CHECK(nameOf(allocation.after, orphan, 0).kind == RegisterKind::Virtual);
}

TEST_CASE("LinearScan.fixedCopiesDoNotDependOnOperandOrder")
{
    // Two copies into fixed registers in one gap, collected in operand order: the same call, its operands the
    // other way round, gets the same moves (std::sort leaves equal keys in an order each standard library
    // picks differently, so the order the copies come in must not decide it).
    auto const build = [](FakeOpcode opcode) {
        return [opcode](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            auto const y = b.general();
            b.constant(block, x, 1);
            b.constant(block, y, 2);
            // x into g0 and y into g1 either way: the swapped row lists g1 first. Then the other way round,
            // so that copies are needed whichever registers x and y hold.
            if (opcode == FakeOpcode::PassArguments)
            {
                b.append(block, opcode, { use(f, x), use(f, y) });
                b.append(block, opcode, { use(f, y), use(f, x) });
            }
            else
            {
                b.append(block, opcode, { use(f, y), use(f, x) });
                b.append(block, opcode, { use(f, x), use(f, y) });
            }
            auto const z = b.general();
            b.add(block, z, x, y);
            b.ret(block, z);
        };
    };
    auto first = std::pmr::monotonic_buffer_resource {};
    auto second = std::pmr::monotonic_buffer_resource {};
    auto const inOrder = allocateAndCheck(build(FakeOpcode::PassArguments), first);
    auto const swapped = allocateAndCheck(build(FakeOpcode::PassArgumentsSwapped), second);
    CHECK(*inOrder.frame == *swapped.frame);
    REQUIRE(inOrder.after.instructionCount() == swapped.after.instructionCount());
    auto copies = std::size_t { 0 };
    for (auto const instruction: std::views::iota(uint32_t { 0 }, inOrder.after.instructionCount()))
    {
        CHECK(std::ranges::equal(inOrder.after.movesBefore(instruction),
                                 swapped.after.movesBefore(instruction)));
        copies += inOrder.after.movesBefore(instruction).size();
    }
    CHECK(copies >= 2);
}

TEST_CASE("LinearScan.valuesCopiedIntoAFixedOperandTakeItsRegister")
{
    // Two values copied into an instruction's fixed operands, defined in the order that would hand the first
    // one g0, the register the second one's copy takes: each is given the register its copy goes to, so the
    // instruction needs no move, whether the values end there or one lives on past it (PassArguments only
    // reads its registers). A value that lives on past a Call, which clobbers its register, still goes to its
    // slot and back.
    /// What becomes of the value copied into g1 after the instruction.
    enum class Afterwards : uint8_t
    {
        Ends,            ///< Nothing reads it again.
        LivesOn,         ///< Read again after the instruction.
        LivesAcrossCall, ///< Read again after a Call that follows the instruction.
    };
    struct Row
    {
        std::string_view name;
        Afterwards afterwards;
        std::size_t moves; ///< The moves the whole function takes.
    };
    for (auto const& [name, afterwards, moves]:
         { Row { "both end there", Afterwards::Ends, 0 },
           Row { "one lives on", Afterwards::LivesOn, 0 },
           Row { "one lives across a call", Afterwards::LivesAcrossCall, 2 } })
    {
        INFO(name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto definitions = std::array<uint32_t, 2> {};
        auto pass = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const intoG1 = b.general();
                auto const intoG0 = b.general();
                definitions[0] = b.constant(block, intoG1, 1);
                definitions[1] = b.constant(block, intoG0, 2);
                pass = b.append(block, FakeOpcode::PassArguments, { use(f, intoG0), use(f, intoG1) });
                if (afterwards == Afterwards::LivesAcrossCall)
                    b.call(block);
                auto const result = b.general();
                if (afterwards != Afterwards::Ends)
                    b.add(block, result, intoG1, intoG1);
                else
                    b.constant(block, result, 3);
                b.ret(block, result);
            },
            memory);
        auto const& f = allocation.after;
        CHECK(nameOf(f, definitions[0], 0) == generalRegister(1));
        CHECK(nameOf(f, definitions[1], 0) == generalRegister(0));
        CHECK(f.movesBefore(pass).empty());
        auto total = std::size_t { 0 };
        for (auto const instruction: std::views::iota(uint32_t { 0 }, f.instructionCount()))
            total += f.movesBefore(instruction).size();
        CHECK(total == moves);
    }
}

TEST_CASE("LinearScan.aCopysSourceTakesTheRegisterItsCopyGoesTo")
{
    // A value copied, and the copy passed in g1, as the selector widens a stub's operand: the value, placed
    // before its copy, takes the register the copy's fixed operand goes to, so that both the copy and the
    // fixed operand's move vanish. Defined first, it would otherwise take g0.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto definition = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const value = b.general();
            definition = b.constant(block, value, 1);
            auto const copied = b.general();
            b.append(block, FakeOpcode::Copy, { def(f, copied), use(f, value) });
            auto const other = b.general();
            b.constant(block, other, 2);
            b.append(block, FakeOpcode::PassArguments, { use(f, other), use(f, copied) });
            auto const result = b.general();
            b.constant(block, result, 3);
            b.ret(block, result);
        },
        memory);
    auto const& f = allocation.after;
    CHECK(nameOf(f, definition, 0) == generalRegister(1));
    auto moves = std::size_t { 0 };
    for (auto const instruction: std::views::iota(uint32_t { 0 }, f.instructionCount()))
        moves += f.movesBefore(instruction).size();
    CHECK(moves == 0);
}

TEST_CASE("LinearScan.aCopyOfAnImmediatePairsNothing")
{
    // A copy opcode whose source is not a register (the verifier reads no row at an immediate's position)
    // gives its result no partner to share a register with: it allocates as a constant would.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto copy = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const copied = b.general();
            copy = b.append(block, FakeOpcode::Copy, { def(f, copied), Immediate { 7 } });
            b.ret(block, copied);
        },
        memory);
    CHECK(nameOf(allocation.after, copy, 0) == generalRegister(0));
}

TEST_CASE("LinearScan.keepsNothingInACallerSavedRegisterAcrossAPoll")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // A poll clobbers what the host convention does not preserve: g0, f0 and f1 (g1 is callee-saved there).
    // A General value lives across it in g1, untouched; a Float one has no register to live in, so its slot.
    auto definition = uint32_t { 0 };
    auto read = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const kept = b.general();
            definition = b.constant(block, kept, 5);
            auto const real = b.floating();
            b.constantFloat(block, real);
            b.poll(block);
            auto const copied = b.floating();
            b.copyFloat(block, copied, real);
            auto const sum = b.general();
            read = b.add(block, sum, kept, kept);
            b.ret(block, sum);
        },
        memory);
    CHECK(nameOf(allocation.after, definition, 0) == generalRegister(1));
    CHECK(nameOf(allocation.after, read, 1) == generalRegister(1));
    CHECK(spillSlots(*allocation.frame) == 1);
    auto const host =
        isoline::compiler::machine::callerSavedRegisters(FakeTarget {}, Convention::SystemV, memory);
    CHECK(host.size() == 3);
    CHECK(std::ranges::find(host, PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 })
          == host.end());
}

TEST_CASE("LinearScan.framePointerKeepsCallsAligned")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    // One spill slot, the frame pointer's save and the return address: 24 bytes, aligned to 32, so the
    // prologue's push of the frame pointer leaves every call aligned. Without the frame pointer's row the
    // frame would be 16, and a call after `push rbp` would leave 8 off.
    auto const allocation = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.call(block);
            auto const y = b.general();
            b.add(block, y, x, x);
            b.ret(block, y);
        },
        memory);
    auto const& frame = *allocation.frame;
    auto const stack = isoline::compiler::machine::testing::FakeStackRule;
    CHECK(spillSlots(frame) == 1);
    CHECK(frame.totalBytes == 32);
    CHECK(frame.totalBytes % stack.alignment == 0);
    CHECK(frame.spillOffset + frame.spillBytes + stack.framePointerBytes + stack.returnAddressBytes
          <= frame.totalBytes);
}

TEST_CASE("LinearScan.honoursCancellationMidScan")
{
    // Cancelled at the scan's tenth placement, long after liveness and the facts: the scan's next poll, at
    // 4'096 intervals, stops it.
    auto const run = [](uint32_t after) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto cancellation = CompileCancellation {};
        auto const target = CancellingTarget { cancellation, after };
        auto function = MachineFunction { memory };
        auto builder = Builder { function };
        manyLiveValues(5'000)(builder);
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const result = LinearScanAllocator { CompileLimits {} }.allocate(
            function, target, 5'000, CancellationInterruption { cancellation }, *allocationArena);
        return std::pair { result.has_value() ? std::optional<CompileErrorCode> {}
                                              : std::optional { result.error().code },
                           target.asked() };
    };
    auto const [whole, placements] = run(0); // never cancelled: every placement
    CHECK_FALSE(whole.has_value());
    auto const [cancelled, asked] = run(10);
    CHECK(cancelled == CompileErrorCode::Cancelled);
    CHECK(asked > 10);
    CHECK(asked < placements);
}

TEST_CASE("LinearScan.checkerRefusesAnUnsavedCalleeSavedRegister")
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const target = FakeTarget { FakeFrameRule, FakeSaves::SecondGeneral };
    auto const build = [](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        auto const x = b.general();
        auto const y = b.general();
        b.constant(block, x, 1);
        b.constant(block, y, 2);
        auto const z = b.general();
        b.add(block, z, x, y);
        b.ret(block, z);
    };
    auto const allocation = allocateAndCheck(build, memory, target);
    auto unsaved = *allocation.frame;
    REQUIRE(unsaved.calleeSaved.countIn(RegisterClass::General) == 1);
    unsaved.calleeSaved = {}; // the frame still keeps its rules: the register is what is missing
    auto const checked = checkAssignment(allocation.before, allocation.after, target, unsaved, 64, memory);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().kind == AssignmentFaultKind::UnsavedRegister);
}

TEST_CASE("FrameLayout.contextSlotOnlyWhereCrossInstanceTailCallsExist")
{
    // P5b Decisions D6 and D7: a function keeps its InstanceContext in a frame slot only in a module with a
    // cross-instance tail call (return_call_indirect, return_call_ref, a return_call of an import), which may
    // return to it with another instance's context in the register. A module whose only tail calls are
    // return_calls of its own functions, or that makes only P5's calls, keeps P5's frames, with no slot.
    using isoline::compiler::machine::ContextReload;
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        ContextReload reload;
    };
    auto const rows = std::to_array<Row>({
        { .name = "P5's calls",
          .wat = R"((module (import "m" "f" (func $f)) (type $t (func)) (table 1 funcref)
                      (func $g (call $f) (call_indirect (type $t) (i32.const 0)))))",
          .reload = ContextReload::None },
        { .name = "only same-module return_calls",
          .wat = R"((module (import "m" "f" (func $f)) (func $g (call $f)) (func (return_call $g))))",
          .reload = ContextReload::None },
        { .name = "a return_call of an import",
          .wat = R"((module (import "m" "f" (func $f)) (func (return_call $f))))",
          .reload = ContextReload::AfterEveryCall },
        { .name = "a return_call_indirect",
          .wat = R"((module (type $t (func)) (table 1 funcref)
                      (func (return_call_indirect (type $t) (i32.const 0)))))",
          .reload = ContextReload::AfterEveryCall },
        { .name = "a return_call_ref, in dead code",
          .wat = R"((module (type $t (func))
                      (func (param (ref null $t)) (return) (return_call_ref $t (local.get 0)))))",
          .reload = ContextReload::AfterEveryCall },
    });
    auto const frameOf = [](ContextReload reload) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { memory, reload };
        auto builder = Builder { function, defaultTarget };
        auto const block = function.createBlock(Hotness::Normal);
        auto const x = builder.general();
        builder.constant(block, x, 1);
        builder.ret(block, x);
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const cancellation = CompileCancellation {};
        auto frame = LinearScanAllocator { CompileLimits {} }.allocate(
            function, defaultTarget, 64, CancellationInterruption { cancellation }, *allocationArena);
        REQUIRE(frame.has_value());
        return *frame;
    };
    auto const plain = frameOf(ContextReload::None);
    CHECK(plain.contextSlotBytes == 0);
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const bytes = isoline::text::compileText(row.wat, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = isoline::validate::ValidatedModule::load(
            *bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(module.has_value());
        auto const reload = isoline::compiler::translation::contextReloadOf(**module);
        CHECK(reload == row.reload);
        auto const frame = frameOf(reload);
        CHECK(frame.contextSlotBytes == isoline::compiler::machine::contextSlotBytesOf(row.reload));
        // The slot is part of the frame: it grows by the slot, aligned, and by nothing else.
        auto const alignment = uint64_t { defaultTarget.stackRule().alignment };
        CHECK(frame.totalBytes % alignment == 0);
        CHECK(frame.totalBytes >= plain.totalBytes + frame.contextSlotBytes);
        CHECK(frame.totalBytes < plain.totalBytes + frame.contextSlotBytes + alignment);
        CHECK(frame.spillOffset == plain.spillOffset);
        CHECK(frame.calleeSaved == plain.calleeSaved);
    }
}

TEST_CASE("FrameLayout.contextSlotKeptWithoutTheReloadRow")
{
    // The frame's context slot is the function's own (MachineFunction::contextSlotBytes()), not its module's
    // ContextReload's: a function may keep the slot without reloading its context after every call (P5b-b's
    // try_table functions, whose landing pads read it), and its frame then has the slot as a reloading one's
    // does, while its saves are the plain WasmInternal row's. A frame sized by the reload alone would leave
    // such a function's slot to its saved registers.
    using isoline::compiler::machine::ContextReload;
    using isoline::compiler::machine::ContextSlot;
    auto const frameOf = [](ContextReload reload, ContextSlot slot) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { memory, reload, slot };
        CHECK(function.contextSlotBytes() == isoline::compiler::machine::contextSlotBytesOf(slot));
        auto builder = Builder { function, defaultTarget };
        auto const block = function.createBlock(Hotness::Normal);
        auto const x = builder.general();
        builder.constant(block, x, 1);
        builder.ret(block, x);
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const cancellation = CompileCancellation {};
        auto frame = LinearScanAllocator { CompileLimits {} }.allocate(
            function, defaultTarget, 64, CancellationInterruption { cancellation }, *allocationArena);
        REQUIRE(frame.has_value());
        return *frame;
    };
    auto const plain = frameOf(ContextReload::None, ContextSlot::None);
    auto const reloading = frameOf(ContextReload::AfterEveryCall, ContextSlot::Kept);
    auto const kept = frameOf(ContextReload::None, ContextSlot::Kept);
    CHECK(plain.contextSlotBytes == 0);
    CHECK(kept.contextSlotBytes == isoline::compiler::machine::ContextSlotBytes);
    CHECK(kept.contextSlotBytes == reloading.contextSlotBytes);
    CHECK(kept.totalBytes == reloading.totalBytes);
    CHECK(kept.calleeSaved == plain.calleeSaved);
    // The one-argument constructor keeps the slot exactly where the module reloads.
    auto memory = std::pmr::monotonic_buffer_resource {};
    CHECK(MachineFunction { memory, ContextReload::AfterEveryCall }.contextSlotBytes()
          == isoline::compiler::machine::ContextSlotBytes);
    CHECK(MachineFunction { memory, ContextReload::None }.contextSlotBytes() == 0);
}

namespace
{

/// @p count values of the Float class live at once, each of @p width, and a general result.
Build floatsLiveAtOnce(uint32_t count, isoline::compiler::machine::ValueWidth width)
{
    return [count, width](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        auto values = std::vector<VirtualRegister> {};
        for (auto const index: std::views::iota(0U, count))
        {
            values.push_back(f.createVirtualRegister(RegisterClass::Float, width));
            b.constantFloat(block, values.back(), index);
        }
        for (auto const value: values)
            b.copyFloat(block, f.createVirtualRegister(RegisterClass::Float, width), value);
        auto const result = b.general();
        b.constant(block, result);
        b.ret(block, result);
    };
}

} // namespace

TEST_CASE("LinearScan.vectorSpillsTakeSixteenByteSlotsWithinTheWideBound")
{
    // A v128 spilled takes a 16-byte slot, at a 16-byte offset from the frame's bottom: the spill area starts
    // 16-aligned once any such slot exists, and a word never shares one (P5b Decision D4; Task 2's review). A
    // function that involves a v128 is held to the frame rule's wide rate, one of words only to the narrow
    // one (D5).
    using isoline::compiler::machine::LocationKind;
    using isoline::compiler::machine::ValueWidth;
    onEachRegisterFile([&](isoline::compiler::machine::ITarget const& target) {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const spilled = 3U;
        auto const count = registerCount(target, RegisterClass::Float) + spilled;
        auto const allocation =
            allocateAndCheck(floatsLiveAtOnce(count, ValueWidth::Vector), memory, target, 64);
        auto const& frame = *allocation.frame;
        CHECK(frame.spillOffset % 16 == 0);
        CHECK(frame.spillBytes >= uint64_t { 16 } * spilled);
        auto vectorSlots = 0;
        for (auto const& move: allMoves(allocation.after))
            for (auto const& location: { move.from, move.to })
            {
                if (location.kind != LocationKind::Slot || location.width != ValueWidth::Vector)
                    continue;
                ++vectorSlots;
                CHECK(location.index % 16 == 0);
                CHECK(location.index >= frame.spillOffset);
                CHECK(location.index + 16 <= frame.spillOffset + frame.spillBytes);
            }
        CHECK(vectorSlots >= 2 * static_cast<int>(spilled)); // each stored and reloaded
    });
    SECTION("the wide rate bounds a function of v128 values, the narrow one a function of words")
    {
        auto const rule =
            FrameRule { .bytesPerStackValue = 4, .bytesPerWideStackValue = 64, .frameOverhead = 0 };
        auto const target = FakeTarget { rule };
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const count = registerCount(target, RegisterClass::Float) + 3;
        auto const vectors = allocateBuilt(floatsLiveAtOnce(count, ValueWidth::Vector), target, 4, memory);
        CHECK(vectors.frame.has_value());
        auto const words = allocateBuilt(floatsLiveAtOnce(count, ValueWidth::Word), target, 4, memory);
        REQUIRE_FALSE(words.frame.has_value());
        CHECK(words.frame.error().code == CompileErrorCode::FrameTooLarge);
        CHECK(words.frame.error().limit == 16);
    }
}

TEST_CASE("LinearScan.exceptionEdgeCallClobbersEverything")
{
    // A call with exception edges clobbers every allocatable register (P5b Decision D15): a value live across
    // it waits in its slot even where an ordinary call's callee-saved register would keep it, and the frame
    // saves every callee-saved register, which the call wrote, whether a value used it or not.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const target = FakeTarget { FakeFrameRule, FakeSaves::SecondGeneral };
    auto const g1 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 };
    enum class CallKind : uint8_t
    {
        Ordinary,  ///< Its convention's unpreserved registers only.
        WithEdges, ///< Every register.
    };
    auto const across = [&](CallKind kind) {
        return allocateAndCheck(
            [kind](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const x = b.general();
                b.constant(block, x, 1);
                std::ignore = kind == CallKind::WithEdges ? b.edgeCall(block) : b.call(block);
                auto const y = b.general();
                b.add(block, y, x, x);
                b.ret(block, y);
            },
            memory,
            target);
    };
    auto const reloads = [](Allocation const& allocation) {
        auto const moves = allMoves(allocation.after);
        return std::ranges::any_of(moves,
                                   [](Move const& move) { return move.from.kind == LocationKind::Slot; });
    };
    // An ordinary call keeps x in g1, which its convention preserves; one with edges sends it to its slot.
    auto const ordinary = across(CallKind::Ordinary);
    CHECK_FALSE(reloads(ordinary));
    auto const withEdges = across(CallKind::WithEdges);
    CHECK(reloads(withEdges));
    CHECK(spillSlots(*withEdges.frame) >= 1);
    CHECK(withEdges.frame->calleeSaved.contains(g1));

    // No value lives across it, and still the frame saves g1, which the call wrote.
    auto const alone = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            std::ignore = b.edgeCall(block);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.ret(block, x);
        },
        memory,
        target);
    CHECK(alone.frame->calleeSaved.contains(g1));
    auto const plain = allocateAndCheck(
        [](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            std::ignore = b.call(block);
            auto const x = b.general();
            b.constant(block, x, 1);
            b.ret(block, x);
        },
        memory,
        target);
    CHECK_FALSE(plain.frame->calleeSaved.contains(g1));
}

TEST_CASE("LinearScan.rootSetValueKeepsItsSlot")
{
    // An exnref that no instruction reads again but that is in a safepoint's root set keeps a root cell of
    // its own (P5b Decision D16): stored once, in the gap after its definition, inside the spill area, and no
    // other value is ever moved into it, however many slots the values around it take and free.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto root = VirtualRegister {};
    auto definition = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            root = b.general();
            definition = b.constant(block, root, 7); // dead in SSA: nothing reads it
            // Values live across calls, in slots, which free and are reused around the root's cell.
            auto values = std::vector<VirtualRegister> {};
            for (auto const index: std::views::iota(0, 6))
            {
                values.push_back(b.general());
                b.constant(block, values.back(), index);
            }
            auto const first = b.call(block);
            f.addSafepoint(
                isoline::compiler::machine::MachineSafepoint { .instruction = first, .opaqueCount = 6 },
                std::array { root });
            auto const sum = b.sum(block, values);
            auto more = std::vector<VirtualRegister> { sum };
            for (auto const index: std::views::iota(0, 6))
            {
                more.push_back(b.general());
                b.constant(block, more.back(), index);
            }
            auto const second = b.call(block);
            f.addSafepoint(
                isoline::compiler::machine::MachineSafepoint { .instruction = second, .opaqueCount = 7 },
                std::array { root });
            b.ret(block, b.sum(block, more));
        },
        memory);
    auto const& function = allocation.after;
    auto const cell = function.rootCell(root);
    REQUIRE(cell != isoline::compiler::machine::NoRootCell);
    auto const& frame = *allocation.frame;
    CHECK(cell >= frame.spillOffset);
    CHECK(uint64_t { cell } + 8 <= frame.spillOffset + frame.spillBytes);
    // The one move into the cell is the store right after the definition.
    auto writes = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& move: function.movesBefore(index))
            if (move.to.kind == LocationKind::Slot && move.to.index == cell)
                writes.push_back(index);
    CHECK(writes == std::vector { definition + 1 });
    // Nothing reads it back: it is dead in SSA, kept for the sweep alone.
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        for (auto const& move: function.movesBefore(index))
            CHECK_FALSE((move.from.kind == LocationKind::Slot && move.from.index == cell));
}

TEST_CASE("LinearScan.rootSplitIntoItsCellAtItsDefinitionIsStored")
{
    // A root live across a call whose split into its slot falls in the gap right after its definition: the
    // child there is the root cell itself, so the store must come from where it was defined, in the split.
    // Without it the cell is never written (the verifier refuses the function), for an ordinary call and for
    // one with exception edges alike.
    enum class CallKind : uint8_t
    {
        Ordinary,  ///< Its convention's unpreserved registers only.
        WithEdges, ///< Every register.
    };
    for (auto const kind: { CallKind::Ordinary, CallKind::WithEdges })
    {
        INFO("call kind " << static_cast<int>(kind));
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto root = VirtualRegister {};
        auto definition = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                root = b.general();
                definition = b.constant(block, root, 1);
                auto const call = kind == CallKind::WithEdges ? b.edgeCall(block) : b.call(block);
                f.addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = call },
                               std::array { root });
                auto const y = b.general();
                b.add(block, y, root, root);
                b.ret(block, y);
            },
            memory);
        auto const& function = allocation.after;
        auto const cell = function.rootCell(root);
        REQUIRE(cell != isoline::compiler::machine::NoRootCell);
        auto const moves = function.movesBefore(definition + 1);
        CHECK(std::ranges::any_of(moves, [cell](Move const& move) {
            return move.to.kind == LocationKind::Slot && move.to.index == cell
                   && move.from.kind == LocationKind::Register;
        }));
    }
}

TEST_CASE("LinearScan.rootCopiedOutIntoItsCellIsStoredOnce")
{
    // A call's result that is a root and lives across a call with exception edges: the allocator may place
    // it in its slot, the root cell, straight from the copy out of its fixed register. The copy out is then
    // the store into the cell, and the root's own store adds no second move into it, which the gap's parallel
    // moves would refuse (two moves into one place).
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto root = VirtualRegister {};
    auto definition = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const target = b.general();
            b.constant(block, target, 1);
            root = b.general();
            definition = b.callIndirect(block, target, root);
            auto const call = b.edgeCall(block);
            f.addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = call },
                           std::array { root });
            auto const y = b.general();
            b.add(block, y, root, root);
            b.ret(block, y);
        },
        memory);
    auto const& function = allocation.after;
    auto const cell = function.rootCell(root);
    REQUIRE(cell != isoline::compiler::machine::NoRootCell);
    auto const intoCell =
        std::ranges::count_if(function.movesBefore(definition + 1), [cell](Move const& move) {
            return move.to.kind == LocationKind::Slot && move.to.index == cell;
        });
    CHECK(intoCell == 1);
}

namespace
{

/// An allocation of @p build on @p target in a function whose safepoint roots are @p roots, checked with the
/// AssignmentChecker.
Allocation allocateRooted(Build const& build,
                          std::pmr::memory_resource& memory,
                          isoline::compiler::SafepointRoots roots,
                          isoline::compiler::machine::ITarget const& target,
                          uint64_t frameCost = 64)
{
    auto const functionOf = [&] {
        return MachineFunction { memory,
                                 isoline::compiler::machine::ContextReload::None,
                                 isoline::compiler::machine::contextSlotOf(
                                     isoline::compiler::machine::ContextReload::None),
                                 isoline::compiler::SpeculationBarrier::None,
                                 isoline::compiler::RowContextEntry::SameInstanceKept,
                                 roots };
    };
    auto result = Allocation { .before = functionOf(), .after = functionOf(), .frame = {} };
    auto beforeBuilder = Builder { result.before, target };
    build(beforeBuilder);
    auto afterBuilder = Builder { result.after, target };
    build(afterBuilder);
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    result.frame =
        LinearScanAllocator { CompileLimits {} }.allocate(result.after,
                                                          target,
                                                          frameCost,
                                                          CancellationInterruption { CompileCancellation {} },
                                                          *allocationArena);
    if (!result.frame)
        UNSCOPED_INFO(isoline::compiler::describe(result.frame.error()));
    REQUIRE(result.frame.has_value());
    auto const checked =
        checkAssignment(result.before, result.after, target, *result.frame, frameCost, memory);
    CHECK(checked.has_value());
    return result;
}

/// A root live across an ordinary call, read after it: the shape of a reference a callee may move.
/// @param root Where the root's register goes.
/// @param call Where the call's index goes.
/// @param use Where the index of the instruction that reads the root after the call goes.
[[nodiscard]] Build rootAcrossACall(VirtualRegister& root, uint32_t& call, uint32_t& use)
{
    return [&root, &call, &use](Builder& b) {
        auto& f = b.function();
        auto const block = f.createBlock(Hotness::Normal);
        root = b.general();
        b.constant(block, root, 1);
        call = b.call(block);
        f.addSafepoint(isoline::compiler::machine::MachineSafepoint { .instruction = call },
                       std::array { root });
        auto const y = b.general();
        use = b.add(block, y, root, root);
        b.ret(block, y);
    };
}

} // namespace

TEST_CASE("CompiledGc.calleeSavedHoldsNoReference")
{
    // A root live across a call its convention preserves g1 through (P20b Task 22). An exnref, which no
    // collection moves (SafepointRoots::Fixed, P5b's), may stay in g1 across it, and the frame saves g1. A
    // reference to an object, which the callee may collect and move (Moving under either root policy), may
    // not: past the call its value is its root cell's, which the collection updated, so it is reloaded from
    // the cell before the read, no register holds it across the call, and the frame saves no g1.
    auto const target = FakeTarget { FakeFrameRule, FakeSaves::SecondGeneral };
    auto const g1 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 };
    auto const allocated = [&](isoline::compiler::SafepointRoots roots, std::pmr::memory_resource& memory) {
        auto root = VirtualRegister {};
        auto call = uint32_t { 0 };
        auto use = uint32_t { 0 };
        auto allocation = allocateRooted(rootAcrossACall(root, call, use), memory, roots, target);
        auto const cell = allocation.after.rootCell(root);
        REQUIRE(cell != isoline::compiler::machine::NoRootCell);
        // A reload from the cell between the call and the read.
        auto reloads = false;
        for (auto const index: std::views::iota(call + 1, use + 1))
            for (auto const& move: allocation.after.movesBefore(index))
                reloads = reloads || (move.from.kind == LocationKind::Slot && move.from.index == cell);
        return std::pair { allocation.frame->calleeSaved.contains(g1), reloads };
    };
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const [savesG1, reloads] = allocated(isoline::compiler::SafepointRoots::Fixed, memory);
        CHECK(savesG1);
        CHECK_FALSE(reloads);
    }
    for (auto const roots:
         { isoline::compiler::SafepointRoots::MovingLive, isoline::compiler::SafepointRoots::MovingEvery })
    {
        INFO(isoline::compiler::safepointRootsRow(roots).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const [savesG1, reloads] = allocated(roots, memory);
        CHECK_FALSE(savesG1);
        CHECK(reloads);
    }
}

TEST_CASE("LinearScan.liveRootPolicyCountsTheDeadRoots")
{
    // Two roots of one call, one read after it and one dead past it (P20 Decision D6). MovingEvery, the
    // abstract stack, keeps both in the call's map and a cell each; MovingLive keeps the live one alone and
    // counts the dead one among the opaque items, which keeps the logical root count; the dead one then needs
    // no cell, so nothing stores it.
    auto const target = FakeTarget { FakeFrameRule, FakeSaves::SecondGeneral };
    auto const allocated = [&](isoline::compiler::SafepointRoots roots, std::pmr::memory_resource& memory) {
        auto live = VirtualRegister {};
        auto dead = VirtualRegister {};
        auto allocation = allocateRooted(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                live = b.general();
                b.constant(block, live, 1);
                dead = b.general();
                b.constant(block, dead, 2);
                auto const call = b.call(block);
                f.addSafepoint(
                    isoline::compiler::machine::MachineSafepoint { .instruction = call, .opaqueCount = 3 },
                    std::array { dead, live });
                auto const y = b.general();
                b.add(block, y, live, live);
                b.ret(block, y);
            },
            memory,
            roots,
            target);
        auto const& safepoint = allocation.after.safepoints().front();
        auto const kept = allocation.after.roots(safepoint);
        return std::tuple { std::vector<VirtualRegister>(kept.begin(), kept.end()),
                            safepoint.opaqueCount,
                            allocation.after.rootCell(dead) != isoline::compiler::machine::NoRootCell,
                            live,
                            dead };
    };
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const [kept, opaque, deadHasACell, live, dead] =
            allocated(isoline::compiler::SafepointRoots::MovingEvery, memory);
        CHECK(kept == std::vector { dead, live });
        CHECK(opaque == 3);
        CHECK(deadHasACell);
    }
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const [kept, opaque, deadHasACell, live, dead] =
            allocated(isoline::compiler::SafepointRoots::MovingLive, memory);
        CHECK(kept == std::vector { live });
        CHECK(opaque == 4);
        CHECK_FALSE(deadHasACell);
    }
}

namespace
{

/// The root cells of @p roots in @p function, in order.
[[nodiscard]] std::vector<uint32_t> cellsOf(MachineFunction const& function,
                                            std::span<VirtualRegister const> roots)
{
    auto cells = std::vector<uint32_t> {};
    for (auto const root: roots)
        cells.push_back(function.rootCell(root));
    return cells;
}

/// The safepoint of a call in @p block that lists @p roots, a reference's whole root set.
void callListing(Builder& b, BlockId block, std::initializer_list<VirtualRegister> roots)
{
    auto const call = b.call(block);
    b.function().addSafepoint(
        isoline::compiler::machine::MachineSafepoint { .instruction = call, .opaqueCount = 0 },
        std::span { roots.begin(), roots.size() });
}

} // namespace

TEST_CASE("LinearScan.rootsOneAfterAnotherShareACell")
{
    // A reference made, listed by the one call after it and dead from there, then the next: the shape of a
    // loop of struct.new into one local, translated without the loop. Each root keeps its cell from its
    // definition to the last safepoint that lists it, and no longer, so the roots take turns in one cell
    // rather than a cell each: the roots' cells grow with the roots alive together, not with the definitions,
    // which kept a frame of many short-lived references past its frame rule (P20b's campaign, FrameTooLarge
    // where the reference ran the module). The checker sees each root in its cell at every call that lists
    // it, in either way of keeping dead roots in the maps.
    constexpr auto Roots = 16;
    for (auto const kind:
         { isoline::compiler::SafepointRoots::Fixed, isoline::compiler::SafepointRoots::MovingEvery })
    {
        INFO(isoline::compiler::safepointRootsRow(kind).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto roots = std::vector<VirtualRegister> {};
        auto const allocation = allocateRooted(
            [&](Builder& b) {
                roots.clear();
                auto const block = b.function().createBlock(Hotness::Normal);
                for (auto const index: std::views::iota(0, Roots))
                {
                    roots.push_back(b.general());
                    b.constant(block, roots.back(), index);
                    callListing(b, block, { roots.back() });
                }
                auto const result = b.general();
                b.constant(block, result, 0);
                b.ret(block, result);
            },
            memory,
            kind,
            FakeTarget {});
        auto const cells = cellsOf(allocation.after, roots);
        CHECK(std::ranges::none_of(
            cells, [](uint32_t cell) { return cell == isoline::compiler::machine::NoRootCell; }));
        CHECK(std::ranges::all_of(cells, [&](uint32_t cell) { return cell == cells.front(); }));
        CHECK(allocation.frame->spillBytes <= 16);
    }
}

TEST_CASE("LinearScan.rootListedLaterInItsBlockKeepsItsCell")
{
    // Two dead roots made one after the other in one block, the second listed by the call after both, the
    // first by a call after that: the first's cell must hold it from its definition to its listing, so the
    // second, whose span in the layout lies between them, may not take it, or its store overwrites the first
    // before the call that lists the first (DeadRoots::Kept: the exnrefs' maps and the abstract stack's).
    for (auto const kind:
         { isoline::compiler::SafepointRoots::Fixed, isoline::compiler::SafepointRoots::MovingEvery })
    {
        INFO(isoline::compiler::safepointRootsRow(kind).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto first = VirtualRegister {};
        auto second = VirtualRegister {};
        auto const allocation = allocateRooted(
            [&](Builder& b) {
                auto const block = b.function().createBlock(Hotness::Normal);
                first = b.general();
                b.constant(block, first, 1);
                second = b.general();
                b.constant(block, second, 2);
                callListing(b, block, { second });
                callListing(b, block, { first });
                auto const result = b.general();
                b.constant(block, result, 0);
                b.ret(block, result);
            },
            memory,
            kind,
            FakeTarget {});
        CHECK(allocation.after.rootCell(first) != allocation.after.rootCell(second));
    }
}

TEST_CASE("LinearScan.rootKeptAroundALoopKeepsItsCell")
{
    // A dead root made before a loop and listed by a call in it (DeadRoots::Kept: the abstract stack keeps a
    // local the loop never writes): its cell must hold it on every iteration, so a root made in the loop past
    // that call, which the next iteration's call comes back to, may not take it, though in the layout the
    // later root's span starts past the earlier root's last listing.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto kept = VirtualRegister {};
    auto made = VirtualRegister {};
    auto const allocation = allocateRooted(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const header = f.createBlock(Hotness::Normal);
            auto const body = f.createBlock(Hotness::Normal);
            auto const exit = f.createBlock(Hotness::Normal);
            kept = b.general();
            b.constant(entry, kept, 1);
            auto const i0 = b.general();
            b.constant(entry, i0, 10);
            b.jump(entry, header, { i0 });
            auto const i = b.general();
            f.setParameters(header, std::to_array({ i }));
            b.branch(header, i, body, exit);
            callListing(b, body, { kept });
            made = b.general();
            b.constant(body, made, 2);
            callListing(b, body, { made });
            auto const next = b.general();
            b.add(body, next, i, i);
            b.jump(body, header, { next });
            b.ret(exit, i);
        },
        memory,
        isoline::compiler::SafepointRoots::MovingEvery,
        FakeTarget {});
    CHECK(allocation.after.rootCell(kept) != allocation.after.rootCell(made));
}

TEST_CASE("LinearScan.rootKeptPastAColdBlockKeepsItsCell")
{
    // A dead root listed by a call after a join, where one way to the join runs through a cold block that
    // linearize() lays out after the join: a root made and listed in that block, whose span in the layout
    // lies wholly past the first root's last listing, still runs between the first root's definition and
    // that listing, so the two may not share a cell.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto kept = VirtualRegister {};
    auto made = VirtualRegister {};
    auto const allocation = allocateRooted(
        [&](Builder& b) {
            auto& f = b.function();
            auto const entry = f.createBlock(Hotness::Normal);
            auto const cold = f.createBlock(Hotness::Cold);
            auto const hot = f.createBlock(Hotness::Normal);
            auto const join = f.createBlock(Hotness::Normal);
            kept = b.general();
            b.constant(entry, kept, 1);
            auto const condition = b.general();
            b.constant(entry, condition, 0);
            b.branch(entry, condition, cold, hot);
            b.jump(hot, join);
            made = b.general();
            b.constant(cold, made, 2);
            callListing(b, cold, { made });
            b.jump(cold, join);
            callListing(b, join, { kept });
            auto const result = b.general();
            b.constant(join, result, 0);
            b.ret(join, result);
        },
        memory,
        isoline::compiler::SafepointRoots::MovingEvery,
        FakeTarget {});
    CHECK(allocation.after.rootCell(kept) != allocation.after.rootCell(made));
}

TEST_CASE("LinearScan.randomRootedFunctionsCheck")
{
    // randomFunctionsCheck's functions with roots: each call lists a random few of the values in scope,
    // across diamonds, loops and their parameters. Under every SafepointRoots, each seed's function is
    // allocated, every root's cell written at its definition alone (verifyRootCells()), and the checker finds
    // each root in its cell at every call that lists it, though roots share cells.
    for (auto const kind: { isoline::compiler::SafepointRoots::Fixed,
                            isoline::compiler::SafepointRoots::MovingEvery,
                            isoline::compiler::SafepointRoots::MovingLive })
        for (auto const seed: std::views::iota(uint64_t { 1 }, uint64_t { 101 }))
        {
            INFO(isoline::compiler::safepointRootsRow(kind).name << " seed " << seed);
            auto memory = std::pmr::monotonic_buffer_resource {};
            std::ignore = allocateRooted(
                [seed](Builder& b) { RandomFunction { b, seed, RootListings::Random }.build(); },
                memory,
                kind,
                FakeTarget {},
                100'000);
        }
}

TEST_CASE("LinearScan.unreachableBlocksRootsTakeNoCell")
{
    // A block no edge reaches, whose parameter a call in it lists: linearize() leaves the block out, so the
    // listing never runs and no edge delivers the parameter to a cell. Its safepoint keeps no root under any
    // SafepointRoots, as RootPolicy::Live's narrowing already had it, and the root takes no cell; keeping it,
    // as the abstract stack's and the exnrefs' maps did, gave it a cell nothing wrote, which
    // verifyRootCells() refused (InternalVerificationFailed). Selection lays out every block it makes, so
    // only a function built by hand has one.
    for (auto const kind: { isoline::compiler::SafepointRoots::Fixed,
                            isoline::compiler::SafepointRoots::MovingEvery,
                            isoline::compiler::SafepointRoots::MovingLive })
    {
        INFO(isoline::compiler::safepointRootsRow(kind).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto parameter = VirtualRegister {};
        auto const allocation = allocateRooted(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const unreached = f.createBlock(Hotness::Normal);
                auto const result = b.general();
                b.constant(entry, result, 0);
                b.ret(entry, result);
                parameter = b.general();
                f.setParameters(unreached, std::to_array({ parameter }));
                callListing(b, unreached, { parameter });
                b.ret(unreached, parameter);
            },
            memory,
            kind,
            FakeTarget {});
        CHECK(allocation.after.roots(allocation.after.safepoints().front()).empty());
        CHECK(allocation.after.rootCell(parameter) == isoline::compiler::machine::NoRootCell);
    }
}

TEST_CASE("LinearScan.rootDefinedNowhereIsRefused")
{
    // A root a laid-out call lists that no instruction defines and no block takes as a parameter: ill-formed,
    // with no store to write its cell. Where the maps keep the dead roots, the allocation refuses it
    // (InternalVerificationFailed) as it gathers the roots' cells; RootPolicy::Live's narrowing drops it as
    // dead, and the allocation goes on without it.
    for (auto const kind: { isoline::compiler::SafepointRoots::Fixed,
                            isoline::compiler::SafepointRoots::MovingEvery,
                            isoline::compiler::SafepointRoots::MovingLive })
    {
        INFO(isoline::compiler::safepointRootsRow(kind).name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const build = [](Builder& b) {
            auto const block = b.function().createBlock(Hotness::Normal);
            callListing(b, block, { b.general() });
            auto const result = b.general();
            b.constant(block, result, 0);
            b.ret(block, result);
        };
        auto function = MachineFunction { memory,
                                          isoline::compiler::machine::ContextReload::None,
                                          isoline::compiler::machine::contextSlotOf(
                                              isoline::compiler::machine::ContextReload::None),
                                          isoline::compiler::SpeculationBarrier::None,
                                          isoline::compiler::RowContextEntry::SameInstanceKept,
                                          kind };
        auto builder = Builder { function, defaultTarget };
        build(builder);
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const frame = LinearScanAllocator { CompileLimits {} }.allocate(
            function,
            defaultTarget,
            64,
            CancellationInterruption { CompileCancellation {} },
            *allocationArena);
        if (isoline::compiler::safepointRootsRow(kind).deadRoots == isoline::compiler::DeadRoots::Kept)
        {
            REQUIRE_FALSE(frame.has_value());
            CHECK(frame.error().code == CompileErrorCode::InternalVerificationFailed);
            CHECK(frame.error().pass == "register-allocation");
        }
        else
            CHECK(frame.has_value());
    }
}

TEST_CASE("LinearScan.checkerFindsARootInAnotherRootsCell")
{
    // Two roots of one call, each in its cell; one named the other's cell: the stack map would read the other
    // root as it, which the checker reports at that call.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto first = VirtualRegister {};
    auto second = VirtualRegister {};
    auto call = uint32_t { 0 };
    auto allocation = allocateRooted(
        [&](Builder& b) {
            auto const block = b.function().createBlock(Hotness::Normal);
            first = b.general();
            b.constant(block, first, 1);
            second = b.general();
            b.constant(block, second, 2);
            call = b.call(block);
            b.function().addSafepoint(
                isoline::compiler::machine::MachineSafepoint { .instruction = call, .opaqueCount = 0 },
                std::array { first, second });
            auto const result = b.general();
            b.constant(block, result, 0);
            b.ret(block, result);
        },
        memory,
        isoline::compiler::SafepointRoots::MovingEvery,
        FakeTarget {});
    auto& after = allocation.after;
    REQUIRE(after.rootCell(first) != after.rootCell(second));
    after.setRootCell(second, after.rootCell(first));
    auto const checked =
        checkAssignment(allocation.before, after, FakeTarget {}, *allocation.frame, 64, memory);
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().kind == AssignmentFaultKind::RootCellLost);
    CHECK(checked.error().instruction == call);
}

namespace
{

/// FakeConvention, but preserving f1 in part (AAPCS64's low 64 bits of v8–v15, PreservedWidth::Low64): the
/// shape of arm64's WasmInternal row on the two-register file, which no x86-64 row has (#210's review, S4).
inline constexpr auto LowHalfConvention = [] {
    auto row = isoline::compiler::machine::testing::FakeConvention;
    row.calleeSaved = row.calleeSaved.with(isoline::compiler::machine::testing::FakeFloatRegisters[1]);
    row.preservedWidth = isoline::compiler::machine::PreservedWidth::Low64;
    return row;
}();

/// The two-register file under LowHalfConvention.
inline constexpr auto LowHalfFile = [] {
    auto file = isoline::compiler::machine::testing::TwoRegisterFile;
    file.internal = &LowHalfConvention;
    file.savingInternal = &LowHalfConvention;
    return file;
}();

} // namespace

TEST_CASE("LinearScan.vectorLeavesAPartlyPreservedRegisterAcrossACall")
{
    // A v128 and an f64 both live across a call of a convention that preserves f1's low 64 bits alone: in a
    // function of vectors neither stays in f1 across it (the per-function rule, P5b Decision D4), so the
    // vector, which f0 cannot keep either, is spilled; the checker, which drops a vector from a partly
    // preserved register at a clobber, accepts the result. In a function of words the f64 may stay in f1.
    auto const target = isoline::compiler::machine::testing::BasicFakeTarget<LowHalfFile> {};
    auto memory = std::pmr::monotonic_buffer_resource {};
    // The vector alone across the call, which f1 would keep but for the rule; then beside an f64.
    for (auto const withScalar: { false, true })
    {
        auto const acrossACall = [withScalar](isoline::compiler::machine::ValueWidth width) {
            return [width, withScalar](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const vector = f.createVirtualRegister(RegisterClass::Float, width);
                b.constantFloat(block, vector, 1);
                auto const scalar = b.floating();
                b.constantFloat(block, scalar, 2);
                if (!withScalar)
                    b.copyFloat(block, b.floating(), scalar);
                b.call(block);
                if (withScalar)
                    b.copyFloat(block, b.floating(), scalar);
                b.copyFloat(block, f.createVirtualRegister(RegisterClass::Float, width), vector);
                auto const result = b.general();
                b.constant(block, result);
                b.ret(block, result);
            };
        };
        auto const wide =
            allocateAndCheck(acrossACall(isoline::compiler::machine::ValueWidth::Vector), memory, target);
        auto vectorSlots = 0;
        for (auto const& move: allMoves(wide.after))
            for (auto const& location: { move.from, move.to })
                if (location.kind == isoline::compiler::machine::LocationKind::Slot
                    && location.width == isoline::compiler::machine::ValueWidth::Vector)
                    ++vectorSlots;
        CHECK(vectorSlots >= 2); // the vector stored before the call and loaded after it
        auto const narrow =
            allocateAndCheck(acrossACall(isoline::compiler::machine::ValueWidth::Word), memory, target);
        CHECK(narrow.frame->calleeSaved.contains(isoline::compiler::machine::testing::FakeFloatRegisters[1]));
    }
}

namespace
{

/// A Float register past RegisterSubset::Low16's sixteen: x86-64's xmm16 (P5b D26).
inline constexpr auto UpperFloat = PhysicalRegister { .registerClass = RegisterClass::Float, .number = 16 };

/// The two-register file's Float registers f0 and f16, in that order of preference: one inside Low16, one
/// outside it.
inline constexpr auto LowThenUpperFloats = std::to_array<PhysicalRegister>(
    { isoline::compiler::machine::testing::FakeFloatRegisters[0], UpperFloat });

/// The same two, f16 preferred.
inline constexpr auto UpperThenLowFloats = std::to_array<PhysicalRegister>(
    { UpperFloat, isoline::compiler::machine::testing::FakeFloatRegisters[0] });

/// The two-register file with LowThenUpperFloats as its Float registers.
inline constexpr auto LowThenUpperFile = [] {
    auto file = isoline::compiler::machine::testing::TwoRegisterFile;
    file.floats = LowThenUpperFloats;
    return file;
}();

/// The two-register file with UpperThenLowFloats as its Float registers.
inline constexpr auto UpperThenLowFile = [] {
    auto file = isoline::compiler::machine::testing::TwoRegisterFile;
    file.floats = UpperThenLowFloats;
    return file;
}();

} // namespace

TEST_CASE("LinearScan.low16ConstraintIsHonoured")
{
    // P5b D26: an operand of a row without an EVEX form (vptest) takes one of the first sixteen registers,
    // never xmm16 to xmm31, on a file of one register inside RegisterSubset::Low16 (f0) and one past it
    // (f16).
    auto memory = std::pmr::monotonic_buffer_resource {};
    SECTION("preferred or not, the upper register never reaches the operand")
    {
        // A value read only by the test, on a file that prefers f16: it takes f0 from its definition.
        auto const target = isoline::compiler::machine::testing::BasicFakeTarget<UpperThenLowFile> {};
        auto test = uint32_t { 0 };
        auto value = VirtualRegister {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                value = b.floating();
                b.constantFloat(block, value, 1);
                test = b.testFloat(block, value);
                auto const result = b.general();
                b.constant(block, result);
                b.ret(block, result);
            },
            memory,
            target);
        CHECK(nameOf(allocation.after, test, 0).number == 0);
        CHECK(nameOf(allocation.after, 0, 0).number == 0); // defined there: no copy
        CHECK(allMoves(allocation.after).empty());
    }
    SECTION("a value that lives high is copied into a low register at the use")
    {
        // a takes f0 and lives past the test; b, defined while a holds f0, lives in f16 until the gap before
        // the test, where it is copied into f0 (a leaving it for its slot), as a fixed operand's value is.
        auto const target = isoline::compiler::machine::testing::BasicFakeTarget<LowThenUpperFile> {};
        auto test = uint32_t { 0 };
        auto definition = uint32_t { 0 };
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const block = f.createBlock(Hotness::Normal);
                auto const a = b.floating();
                b.constantFloat(block, a, 1);
                auto const value = b.floating();
                definition = b.constantFloat(block, value, 2);
                b.constant(block, b.general(), 3);
                test = b.testFloat(block, value);
                b.copyFloat(block, b.floating(), a);
                auto const result = b.general();
                b.constant(block, result);
                b.ret(block, result);
            },
            memory,
            target);
        CHECK(nameOf(allocation.after, definition, 0).physicalRegister() == UpperFloat);
        CHECK(nameOf(allocation.after, test, 0).number < 16);
        auto const intoLow = std::ranges::count_if(allocation.after.movesBefore(test), [](Move const& move) {
            return move.from.kind == LocationKind::Register && move.from.physicalRegister() == UpperFloat
                   && move.to.kind == LocationKind::Register && move.to.physicalRegister().number < 16;
        });
        CHECK(intoLow == 1);
    }
    SECTION("the verifier refuses the upper register at the operand")
    {
        // The allocation's check, by the machine verifier: the test naming f16 breaks its row.
        auto const target = isoline::compiler::machine::testing::BasicFakeTarget<LowThenUpperFile> {};
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(Hotness::Normal);
        auto const operand = std::to_array<MachineOperand>({ physical(UpperFloat, OperandRole::Use) });
        std::ignore = function.append(block, opcodeOf(FakeOpcode::TestFloat), operand);
        CHECK_FALSE(isoline::compiler::machine::verifyAllocatedMachineFunction(function, target).has_value());
        auto const low = std::to_array<MachineOperand>(
            { physical(isoline::compiler::machine::testing::FakeFloatRegisters[0], OperandRole::Use) });
        auto lowFunction = MachineFunction { memory };
        std::ignore = lowFunction.append(
            lowFunction.createBlock(Hotness::Normal), opcodeOf(FakeOpcode::TestFloat), low);
        CHECK(isoline::compiler::machine::verifyAllocatedMachineFunction(lowFunction, target).has_value());
    }
}

TEST_CASE("LinearScan.eachChildMeetsItsOwnSubsetUses")
{
    // P5b D26: a value read by two vptests, evicted before them by two values defined after it and read
    // first, on a file of f0 inside RegisterSubset::Low16 and f16 past it. Each window of the value is held
    // to the narrow uses up to its own end, the later test's being its later window's: both tests read f0.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const target = isoline::compiler::machine::testing::BasicFakeTarget<LowThenUpperFile> {};
    auto first = uint32_t { 0 };
    auto second = uint32_t { 0 };
    auto const allocation = allocateAndCheck(
        [&](Builder& b) {
            auto& f = b.function();
            auto const block = f.createBlock(Hotness::Normal);
            auto const value = b.floating();
            b.constantFloat(block, value, 1);
            auto const left = b.floating();
            b.constantFloat(block, left, 2);
            auto const right = b.floating();
            b.constantFloat(block, right, 3);
            std::ignore = b.testFloat(block, left);
            std::ignore = b.testFloat(block, right);
            first = b.testFloat(block, value);
            second = b.testFloat(block, value);
            auto const result = b.general();
            b.constant(block, result);
            b.ret(block, result);
        },
        memory,
        target);
    CHECK(nameOf(allocation.after, first, 0).number == 0);
    CHECK(nameOf(allocation.after, second, 0).number == 0);
}

TEST_CASE("LinearScan.spilledConstantsAreEmittedAgainNotStored")
{
    // A loop defines a constant at its top that is read only past its exit, and calls, which clobber every
    // register: the constant is spilled across the call. Noted as a constant (noteRegisterConstant()), it
    // takes no slot: nothing in the loop stores it, and the exit's edge emits it again (a Constant move), as
    // shootout-base64's decoder's ret = 0 was stored on every iteration (#42). Unnoted, or rewritten by a
    // second definition, it is stored in the loop as before. The checker sees the value arrive at the exit.
    enum class Note : uint8_t
    {
        None,      ///< No note: an ordinary spill.
        Noted,     ///< Noted, defined once.
        Rewritten, ///< Noted, then rewritten in place by a tied add.
    };
    struct Row
    {
        std::string_view name;
        Note note;
        std::ptrdiff_t loopStores;
        std::ptrdiff_t constantMoves;
    };
    auto const rows = std::to_array<Row>({
        { "unnoted", Note::None, 1, 0 },
        { "noted", Note::Noted, 0, 1 },
        { "rewritten", Note::Rewritten, 1, 0 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const allocation = allocateAndCheck(
            [&](Builder& b) {
                auto& f = b.function();
                auto const entry = f.createBlock(Hotness::Normal);
                auto const header = f.createBlock(Hotness::Normal);
                auto const latch = f.createBlock(Hotness::Normal);
                auto const exit = f.createBlock(Hotness::Normal);
                b.jump(entry, header);
                auto const zero = b.general();
                b.constant(header, zero, 0);
                if (row.note != Note::None)
                    f.noteRegisterConstant(zero, 0);
                if (row.note == Note::Rewritten)
                    b.append(header, FakeOpcode::AddTied, { useDef(f, zero), use(f, zero) });
                b.call(header);
                auto const condition = b.general();
                b.load(header, condition);
                b.branch(header, condition, latch, exit);
                b.jump(latch, header);
                b.ret(exit, zero);
            },
            memory);
        auto const& after = allocation.after;
        auto const movesOf = [&](BlockId block) {
            auto moves = std::vector<Move> {};
            for (auto const instruction: after.instructions(block))
                for (auto const& move: after.movesBefore(instruction))
                    moves.push_back(move);
            return moves;
        };
        auto const loop = movesOf(BlockId { 1 });
        CHECK(std::ranges::count_if(loop, [](Move const& move) { return move.to.kind == LocationKind::Slot; })
              == row.loopStores);
        auto const exit = movesOf(BlockId { 3 });
        CHECK(std::ranges::count_if(exit,
                                    [](Move const& move) { return move.from.kind == LocationKind::Constant; })
              == row.constantMoves);
    }
}

namespace
{

/// An allocation of @p build on FakeTarget in a function whose safepoint roots are @p roots, asking
/// @p interruption; unchecked.
Allocation allocateRootedAsking(Build const& build,
                                isoline::compiler::SafepointRoots roots,
                                std::pmr::memory_resource& memory,
                                isoline::compiler::intermediate::IInterruption const& interruption)
{
    auto const functionOf = [&] {
        return MachineFunction { memory,
                                 isoline::compiler::machine::ContextReload::None,
                                 isoline::compiler::machine::contextSlotOf(
                                     isoline::compiler::machine::ContextReload::None),
                                 isoline::compiler::SpeculationBarrier::None,
                                 isoline::compiler::RowContextEntry::SameInstanceKept,
                                 roots };
    };
    auto result = Allocation { .before = functionOf(), .after = functionOf(), .frame = {} };
    auto beforeBuilder = Builder { result.before, defaultTarget };
    build(beforeBuilder);
    auto afterBuilder = Builder { result.after, defaultTarget };
    build(afterBuilder);
    auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
    result.frame = LinearScanAllocator { CompileLimits {} }.allocate(
        result.after, defaultTarget, 64, interruption, *allocationArena);
    return result;
}

/// A loop whose roots a collection may move: one defined before the loop and listed at the calls in it and
/// before it, read by the last of those (an indirect call's target) in the gap it starts in after the first;
/// one a loop header's parameter; one dead past its call. A block no path reaches passes its own parameter,
/// a root defined nowhere laid out, to the header.
void movingRootsLoop(Builder& b)
{
    using isoline::compiler::machine::MachineSafepoint;
    auto& f = b.function();
    auto const entry = f.createBlock(Hotness::Normal);
    auto const header = f.createBlock(Hotness::Normal);
    auto const body = f.createBlock(Hotness::Normal);
    auto const exit = f.createBlock(Hotness::Normal);
    auto const orphan = f.createBlock(Hotness::Normal);
    auto const outer = b.general();
    b.constant(entry, outer, 7);
    auto const target = b.general();
    b.constant(entry, target, 11);
    auto const first = b.call(entry);
    f.addSafepoint(MachineSafepoint { .instruction = first }, std::array { outer, target });
    auto const called = b.general();
    auto const indirect = b.callIndirect(entry, target, called);
    f.addSafepoint(MachineSafepoint { .instruction = indirect }, std::array { outer, target });
    b.jump(entry, header, { called });
    auto const looped = b.general();
    f.setParameters(header, std::array { looped });
    b.branch(header, looped, body, exit);
    auto const dead = b.general();
    b.constant(body, dead, 1);
    auto const call = b.call(body);
    f.addSafepoint(MachineSafepoint { .instruction = call }, std::array { looped, outer, dead });
    auto const next = b.general();
    b.add(body, next, looped, outer);
    b.jump(body, header, { next });
    b.ret(exit, b.sum(exit, std::array { outer, looped, target }));
    auto const ghost = b.general();
    f.setParameters(orphan, std::array { ghost });
    auto const unreached = b.call(orphan);
    f.addSafepoint(MachineSafepoint { .instruction = unreached }, std::array { ghost });
    b.jump(orphan, header, { ghost });
}

} // namespace

TEST_CASE("LinearScan.stopsAtEveryPollOfMovingRoots")
{
    // As stopsAtEveryPollOfARootsStores, where a collection may move what the roots refer to and the maps
    // keep the live ones alone (SafepointRoots::MovingLive, P20b), over movingRootsLoop(): the edges into a
    // root parameter's block covered, a listing walked back to its root's definition, two roots placed in
    // the cells, the safepoints' roots narrowed and read by position. A Stop lands at every poll of the
    // allocation, and the run no answer stops allocates.
    for (auto const continues: std::views::iota(uint64_t { 0 }))
    {
        INFO("stopped at question " << continues + 1);
        REQUIRE(continues < 100'000);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const interruption =
            isoline::compiler::intermediate::testing::StoppingInterruption { continues, 1 };
        auto const allocation = allocateRootedAsking(
            movingRootsLoop, isoline::compiler::SafepointRoots::MovingLive, memory, interruption);
        if (allocation.frame.has_value())
        {
            CHECK(continues > 10);
            break;
        }
        CHECK(allocation.frame.error().code == CompileErrorCode::Cancelled);
        CHECK(interruption.questions() == continues + 1);
    }
}

TEST_CASE("LinearScan.movingRootsLoopChecks")
{
    // movingRootsLoop() allocated whole where the maps keep the live roots alone
    // (SafepointRoots::MovingLive), and re-simulated by the AssignmentChecker: every read finds its value,
    // the moved roots reloaded from their cells.
    auto memory = std::pmr::monotonic_buffer_resource {};
    std::ignore =
        allocateRooted(movingRootsLoop, memory, isoline::compiler::SafepointRoots::MovingLive, defaultTarget);
}
