// SPDX-License-Identifier: Apache-2.0
#pragma once

// A target for testing the machine layer and the register allocator without an instruction set: a handful
// of opcodes whose rows exercise each kind of constraint (plain, tied, fixed, early clobber, memory-capable,
// a call that clobbers every register its convention does not preserve), over a register file with its
// conventions and stack rule, and a frame rule. FakeTarget runs them on two registers per class; a real
// target's tests run them on its own file (x86_64/testing/X64FakeTarget.hpp). It selects and encodes
// nothing: tests build their machine functions by hand.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>

namespace isoline::compiler::machine::testing
{

/// FakeTarget's opcodes; each is the index of its row of FakeConstraintTable.
enum class FakeOpcode : uint8_t
{
    Constant,     ///< Def ← immediate.
    Copy,         ///< Def ← Use (General).
    CopyFloat,    ///< Def ← Use (Float).
    Add,          ///< Def ← Use + Use; the second operand may be memory.
    AddTied,      ///< UseDef += Use: a two-address form.
    Divide,       ///< Def (fixed g0) ← Use (fixed g0) / Use: x86-64's div in rax.
    Shift,        ///< UseDef <<= Use (fixed g1): x86-64's shift count in rcx.
    EarlyClobber, ///< Early Def ← Use: the result is written before the operand is read.
    Load,         ///< Def ← memory (a MemoryOperand).
    Call,   ///< A Wasm call: the internal convention's clobber set, then its result (if any) fixed to g0.
    Jump,   ///< To a label.
    Branch, ///< On a Use, to one of two labels.
    Return, ///< Returns its Use (fixed g0).
    Store,  ///< Stores its Use to memory (a MemoryOperand): a call's stack argument, a host call's scratch.
    Poll,   ///< A poll: its slow path calls the runtime, so the host convention's clobber set.
    CallIndirect,         ///< Calls through its Use, then as Call: x86-64's call r64.
    PassArguments,        ///< Reads two Uses fixed to g0 and g1: a call's argument registers.
    PassArgumentsSwapped, ///< PassArguments with its operands the other way round: g1, then g0.
    ConstantFloat,        ///< Def (Float) ← immediate.
    /// Reads a Use (Float) in the first sixteen registers (RegisterSubset::Low16): x86-64's vptest, whose
    /// encoding names no register past xmm15 (P5b D26).
    TestFloat,
};

/// The last FakeOpcode enumerator.
inline constexpr auto LastFakeOpcode = FakeOpcode::TestFloat;

/// FakeTarget's General registers.
inline constexpr auto FakeGeneralRegisters = std::to_array<PhysicalRegister>({
    { .registerClass = RegisterClass::General, .number = 0 },
    { .registerClass = RegisterClass::General, .number = 1 },
});

/// FakeTarget's Float registers.
inline constexpr auto FakeFloatRegisters = std::to_array<PhysicalRegister>({
    { .registerClass = RegisterClass::Float, .number = 0 },
    { .registerClass = RegisterClass::Float, .number = 1 },
});

/// FakeTarget's internal convention: both registers of each class carry arguments, the first of each a
/// result, the rest of the results in the caller's area; nothing is callee-saved.
inline constexpr auto FakeConvention = ConventionRow {
    .convention = Convention::WasmInternal,
    .integerArguments = FakeGeneralRegisters,
    .floatArguments = FakeFloatRegisters,
    .integerResults = std::span { FakeGeneralRegisters }.first(1),
    .floatResults = std::span { FakeFloatRegisters }.first(1),
    .calleeSaved = RegisterSet {},
    .preservedWidth = PreservedWidth::None,
    .slots = ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = StackArgumentCleanup::Callee,
    .stackAlignment = 16,
    .aggregateResults = AggregateResults::SplitAcrossRegisters,
    .aggregateRegisterBytes = 0,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = PointerReturned::No,
};

/// FakeTarget's internal convention with g1 callee-saved, for the tests of a frame's saved registers.
inline constexpr auto FakeSavingConvention = ConventionRow {
    .convention = Convention::WasmInternal,
    .integerArguments = FakeGeneralRegisters,
    .floatArguments = FakeFloatRegisters,
    .integerResults = std::span { FakeGeneralRegisters }.first(1),
    .floatResults = std::span { FakeFloatRegisters }.first(1),
    .calleeSaved = RegisterSet::of({ FakeGeneralRegisters[1] }),
    .preservedWidth = PreservedWidth::None,
    .slots = ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = StackArgumentCleanup::Callee,
    .stackAlignment = 16,
    .aggregateResults = AggregateResults::SplitAcrossRegisters,
    .aggregateRegisterBytes = 0,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = PointerReturned::No,
};

/// Which internal convention a FakeTarget has.
enum class FakeSaves : uint8_t
{
    Nothing,       ///< FakeConvention: nothing callee-saved.
    SecondGeneral, ///< FakeSavingConvention: g1 callee-saved.
};

/// FakeTarget's host convention, of System V's shape over its registers: g1 callee-saved, two words of
/// results in registers, a larger aggregate through a hidden pointer in g0, given back in g0.
inline constexpr auto FakeHostConvention = ConventionRow {
    .convention = Convention::SystemV,
    .integerArguments = FakeGeneralRegisters,
    .floatArguments = FakeFloatRegisters,
    .integerResults = FakeGeneralRegisters,
    .floatResults = FakeFloatRegisters,
    .calleeSaved = RegisterSet::of({ FakeGeneralRegisters[1] }),
    .preservedWidth = PreservedWidth::None,
    .slots = ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = StackArgumentCleanup::Caller,
    .stackAlignment = 16,
    .aggregateResults = AggregateResults::HiddenPointerBeyond,
    .aggregateRegisterBytes = 16,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = PointerReturned::Yes,
};

/// FakeTarget's stack rule: x86-64's.
inline constexpr auto FakeStackRule = StackRule {
    .alignment = 16,
    .returnAddressBytes = 8,
    .savedRegisterBytes = { 8, 16 },
    .framePointerBytes = 8,
    .saveAreaAlignment = 1,
};

/// FakeTarget's frame rule unless a test asks for another: x86-64's numbers.
inline constexpr auto FakeFrameRule =
    FrameRule { .bytesPerStackValue = 32, .bytesPerWideStackValue = 64, .frameOverhead = 256 };

/// A register file the fake opcodes run on: the registers the allocator assigns, per class, the internal
/// conventions a FakeSaves picks from, the host convention and the stack rule. Its General registers 0 and 1
/// are allocatable: the fixed rows name them (x86-64's rax and rcx, which its div and shifts fix too).
struct FakeRegisterFile
{
    std::span<PhysicalRegister const> general; ///< The allocatable General registers, in preference order.
    std::span<PhysicalRegister const> floats;  ///< The allocatable Float registers, in preference order.
    ConventionRow const* internal;             ///< The internal convention of FakeSaves::Nothing.
    ConventionRow const* savingInternal;       ///< The internal convention of FakeSaves::SecondGeneral.
    ConventionRow const* host;                 ///< The host convention (a poll's slow path).
    StackRule stack;                           ///< The stack rule.
    OperatingSystemAbi abi; ///< The ABI description() names, whose host convention is host's.
    /// The architecture whose host convention table row for abi is host's.
    Architecture architecture = Architecture::X64;
};

/// FakeTarget's register file: two registers per class and the Fake conventions.
inline constexpr auto TwoRegisterFile = FakeRegisterFile {
    .general = FakeGeneralRegisters,
    .floats = FakeFloatRegisters,
    .internal = &FakeConvention,
    .savingInternal = &FakeSavingConvention,
    .host = &FakeHostConvention,
    .stack = FakeStackRule,
    .abi = OperatingSystemAbi::SystemV,
};

namespace fake
{
    /// A General operand of @p role.
    constexpr OperandConstraint general(OperandRole role) noexcept
    {
        return OperandConstraint { .role = role, .registerClass = RegisterClass::General };
    }

    /// A General operand of @p role fixed to register @p number.
    constexpr OperandConstraint fixedGeneral(OperandRole role, uint8_t number) noexcept
    {
        return OperandConstraint { .role = role, .registerClass = RegisterClass::General, .fixed = number };
    }

    /// A Float operand of @p role fixed to register @p number.
    constexpr OperandConstraint fixedFloat(OperandRole role, uint8_t number) noexcept
    {
        return OperandConstraint { .role = role, .registerClass = RegisterClass::Float, .fixed = number };
    }

    inline constexpr auto Constant = std::to_array({ general(OperandRole::Def), general(OperandRole::Use) });
    inline constexpr auto Copy = std::to_array({ general(OperandRole::Def), general(OperandRole::Use) });
    inline constexpr auto CopyFloat = std::to_array({
        OperandConstraint { .role = OperandRole::Def, .registerClass = RegisterClass::Float },
        OperandConstraint { .role = OperandRole::Use, .registerClass = RegisterClass::Float },
    });
    inline constexpr auto Add = std::to_array({
        general(OperandRole::Def),
        general(OperandRole::Use),
        OperandConstraint {
            .role = OperandRole::Use, .registerClass = RegisterClass::General, .memory = AllowsMemory::Yes },
    });
    inline constexpr auto AddTied =
        std::to_array({ general(OperandRole::UseDef), general(OperandRole::Use) });
    inline constexpr auto Divide = std::to_array({
        fixedGeneral(OperandRole::Def, 0),
        fixedGeneral(OperandRole::Use, 0),
        general(OperandRole::Use),
    });
    inline constexpr auto Shift = std::to_array({
        general(OperandRole::UseDef),
        fixedGeneral(OperandRole::Use, 1),
    });
    inline constexpr auto EarlyClobber =
        std::to_array({ general(OperandRole::Early), general(OperandRole::Use) });
    inline constexpr auto Load = std::to_array({
        general(OperandRole::Def),
        OperandConstraint {
            .role = OperandRole::Use, .registerClass = RegisterClass::General, .memory = AllowsMemory::Yes },
    });
    /// A call's clobber position: it takes a ClobberOperand naming the call's convention.
    inline constexpr auto Clobber = OperandConstraint { .role = OperandRole::Clobber };
    /// A Wasm call's rows: its clobber set, then its result fixed to g0.
    inline constexpr auto Call = std::to_array({ Clobber, fixedGeneral(OperandRole::Def, 0) });
    /// A poll's rows: its clobber set.
    inline constexpr auto Poll = std::to_array({ Clobber });
    /// An indirect call's rows: its target's Use, then Call's.
    inline constexpr auto CallIndirect =
        std::to_array({ general(OperandRole::Use), Clobber, fixedGeneral(OperandRole::Def, 0) });

    inline constexpr auto Jump = std::to_array({ general(OperandRole::Use) });
    inline constexpr auto Branch = std::to_array({
        general(OperandRole::Use),
        general(OperandRole::Use),
        general(OperandRole::Use),
    });
    inline constexpr auto Return = std::to_array({ fixedGeneral(OperandRole::Use, 0) });
    inline constexpr auto Store = std::to_array({
        general(OperandRole::Use),
        OperandConstraint {
            .role = OperandRole::Use, .registerClass = RegisterClass::General, .memory = AllowsMemory::Yes },
    });
    inline constexpr auto PassArguments =
        std::to_array({ fixedGeneral(OperandRole::Use, 0), fixedGeneral(OperandRole::Use, 1) });
    inline constexpr auto PassArgumentsSwapped =
        std::to_array({ fixedGeneral(OperandRole::Use, 1), fixedGeneral(OperandRole::Use, 0) });
    inline constexpr auto ConstantFloat = std::to_array({
        OperandConstraint { .role = OperandRole::Def, .registerClass = RegisterClass::Float },
        general(OperandRole::Use),
    });
    inline constexpr auto TestFloat = std::to_array({ OperandConstraint {
        .role = OperandRole::Use, .registerClass = RegisterClass::Float, .subset = RegisterSubset::Low16 } });
} // namespace fake

/// One FakeOpcode's constraints.
struct FakeConstraintRow
{
    FakeOpcode opcode;                           ///< The opcode; equal to the row's index.
    std::span<OperandConstraint const> operands; ///< Its operands' constraints, by position.
};

/// The constraint rows of the fake opcodes on @p File; which registers a call's or a poll's clobber set holds
/// is the File's conventions' (forEachClobbered()).
template <FakeRegisterFile const& File>
struct FakeConstraints
{
    /// Every FakeOpcode's constraints, in enumerator order.
    static constexpr auto Table = std::to_array<FakeConstraintRow>({
        { .opcode = FakeOpcode::Constant, .operands = fake::Constant },
        { .opcode = FakeOpcode::Copy, .operands = fake::Copy },
        { .opcode = FakeOpcode::CopyFloat, .operands = fake::CopyFloat },
        { .opcode = FakeOpcode::Add, .operands = fake::Add },
        { .opcode = FakeOpcode::AddTied, .operands = fake::AddTied },
        { .opcode = FakeOpcode::Divide, .operands = fake::Divide },
        { .opcode = FakeOpcode::Shift, .operands = fake::Shift },
        { .opcode = FakeOpcode::EarlyClobber, .operands = fake::EarlyClobber },
        { .opcode = FakeOpcode::Load, .operands = fake::Load },
        { .opcode = FakeOpcode::Call, .operands = fake::Call },
        { .opcode = FakeOpcode::Jump, .operands = fake::Jump },
        { .opcode = FakeOpcode::Branch, .operands = fake::Branch },
        { .opcode = FakeOpcode::Return, .operands = fake::Return },
        { .opcode = FakeOpcode::Store, .operands = fake::Store },
        { .opcode = FakeOpcode::Poll, .operands = fake::Poll },
        { .opcode = FakeOpcode::CallIndirect, .operands = fake::CallIndirect },
        { .opcode = FakeOpcode::PassArguments, .operands = fake::PassArguments },
        { .opcode = FakeOpcode::PassArgumentsSwapped, .operands = fake::PassArgumentsSwapped },
        { .opcode = FakeOpcode::ConstantFloat, .operands = fake::ConstantFloat },
        { .opcode = FakeOpcode::TestFloat, .operands = fake::TestFloat },
    });

    /// Whether Table holds one row per FakeOpcode, at its enumerator's index, over a file whose General
    /// registers 0 and 1 (the fixed rows') are allocatable and whose ABI's host convention is its host's.
    [[nodiscard]] static constexpr bool isComplete() noexcept
    {
        auto index = std::size_t { 0 };
        for (auto const& row: Table)
        {
            if (static_cast<std::size_t>(row.opcode) != index)
                return false;
            ++index;
        }
        auto const allocatable = [](uint8_t number) {
            for (auto const reg: File.general)
                if (reg.number == number)
                    return true;
            return false;
        };
        auto hostAgrees = false;
        for (auto const& row: HostConventionTable)
            if (row.architecture == File.architecture && row.abi == File.abi)
                hostAgrees = row.convention == File.host->convention;
        return index == static_cast<std::size_t>(LastFakeOpcode) + 1 && allocatable(0) && allocatable(1)
               && hostAgrees;
    }
};

/// FakeTarget's constraints: every FakeOpcode's on TwoRegisterFile, in enumerator order.
inline constexpr auto const& FakeConstraintTable = FakeConstraints<TwoRegisterFile>::Table;

static_assert(FakeConstraints<TwoRegisterFile>::isComplete(),
              "FakeConstraintTable must hold one row per FakeOpcode, at the index of its enumerator");

/// @p opcode as a machine opcode.
[[nodiscard]] constexpr uint16_t opcodeOf(FakeOpcode opcode) noexcept
{
    return static_cast<uint16_t>(opcode);
}

/// A register operand reading @p reg of @p function.
[[nodiscard]] inline MachineOperand use(MachineFunction const& function, VirtualRegister reg)
{
    return RegisterOperand { .name = function.name(reg), .role = OperandRole::Use };
}

/// A register operand writing @p reg of @p function.
[[nodiscard]] inline MachineOperand def(MachineFunction const& function, VirtualRegister reg)
{
    return RegisterOperand { .name = function.name(reg), .role = OperandRole::Def };
}

/// A register operand reading and writing @p reg of @p function (tied).
[[nodiscard]] inline MachineOperand useDef(MachineFunction const& function, VirtualRegister reg)
{
    return RegisterOperand { .name = function.name(reg), .role = OperandRole::UseDef };
}

/// A register operand writing @p reg of @p function before the uses are read.
[[nodiscard]] inline MachineOperand early(MachineFunction const& function, VirtualRegister reg)
{
    return RegisterOperand { .name = function.name(reg), .role = OperandRole::Early };
}

/// A label operand naming @p block.
[[nodiscard]] inline MachineOperand label(BlockId block)
{
    return LabelOperand { .block = block };
}

/// Ends @p block with @p edges and a terminator that names their targets: Return (of @p value, if given)
/// for none, Jump for one, and Branch on @p value (Require: given) to the first two for two.
inline void terminate(MachineFunction& function,
                      BlockId block,
                      std::span<EdgeTo const> edges,
                      std::optional<VirtualRegister> value = std::nullopt)
{
    Require(edges.size() <= 2);
    function.setEdges(block, edges);
    auto operands = std::vector<MachineOperand> {};
    if (edges.empty())
    {
        if (value)
            operands.push_back(use(function, *value));
        std::ignore = function.append(block, opcodeOf(FakeOpcode::Return), operands);
        return;
    }
    if (edges.size() == 2)
    {
        Require(value.has_value());
        operands.push_back(use(function, *value));
    }
    for (auto const& edge: edges)
        operands.push_back(label(edge.target));
    std::ignore =
        function.append(block, opcodeOf(edges.size() == 1 ? FakeOpcode::Jump : FakeOpcode::Branch), operands);
}

/// The loops of a machine function: its control-flow graph, dominator tree and loop nesting, built in
/// that order, as linearize() and computeLiveIntervals() take them.
struct LoopsOf
{
    /// The loops of @p function.
    LoopsOf(MachineFunction const& function, std::pmr::memory_resource& memory):
        graph { controlFlowGraphOf(function, memory) },
        dominators { graph, memory },
        loops { graph, dominators, memory }
    {
    }

    intermediate::ControlFlowGraph graph;   ///< The control-flow graph.
    intermediate::DominatorTree dominators; ///< Its dominator tree.
    intermediate::LoopNesting loops;        ///< Its loops.
};

/// A fake target: the fake opcodes on the register file @p File.
template <FakeRegisterFile const& File>
class BasicFakeTarget final: public ITarget
{
  public:
    /// A fake target bounding frames by @p rule.
    /// @param rule Its frame rule; a test of the frame bound passes a tighter one.
    /// @param saves Which internal convention it has.
    explicit BasicFakeTarget(FrameRule rule = FakeFrameRule, FakeSaves saves = FakeSaves::Nothing) noexcept:
        _rule { rule }, _saves { saves }
    {
    }

    [[nodiscard]] TargetDescription const& description() const noexcept override { return _description; }

    [[nodiscard]] FrameRule frameRule() const noexcept override { return _rule; }

    [[nodiscard]] StackRule stackRule() const noexcept override { return File.stack; }

    /// The fake encodes nothing, so it bounds a module's code as x86-64 does: rel32's reach.
    [[nodiscard]] uint64_t codeLimit() const noexcept override
    {
        return static_cast<uint64_t>(maximumDisplacement(fixupKindRow(FixupKind::Rel32)));
    }

    /// The fake places no landing pads.
    [[nodiscard]] BranchTargetEnforcement branchTargets() const noexcept override
    {
        return BranchTargetEnforcement::None;
    }

    /// The fake compiles what its description's backend does.
    [[nodiscard]] FeatureSet loweredFeatures() const noexcept override
    {
        return moduleFeatures(description().architecture);
    }

    [[nodiscard]] ConventionRow const& conventionRow(Convention convention) const override
    {
        Require(convention == Convention::WasmInternal || convention == File.host->convention);
        if (convention != Convention::WasmInternal)
            return *File.host;
        return _saves == FakeSaves::Nothing ? *File.internal : *File.savingInternal;
    }

    /// The fake has one internal row, which pins no context register: every module's.
    [[nodiscard]] ConventionRow const& internalConventionRow(ContextReload /*reload*/) const noexcept override
    {
        return _saves == FakeSaves::Nothing ? *File.internal : *File.savingInternal;
    }

    [[nodiscard]] std::span<PhysicalRegister const> allocatable(
        RegisterClass registerClass) const noexcept override
    {
        return registerClass == RegisterClass::General ? File.general : File.floats;
    }

    /// The fake's instructions write every register they name.
    [[nodiscard]] RegisterSet discardedRegisters() const noexcept override { return {}; }

    /// The fake's calls write only the allocatable registers their convention does not preserve.
    [[nodiscard]] RegisterSet unallocatedClobbers() const noexcept override { return {}; }

    [[nodiscard]] std::span<OperandConstraint const> constraints(uint16_t machineOpcode) const override
    {
        Require(machineOpcode < FakeConstraints<File>::Table.size());
        return FakeConstraints<File>::Table[machineOpcode].operands;
    }

    /// Copy and CopyFloat.
    [[nodiscard]] bool copiesRegister(uint16_t machineOpcode) const noexcept override
    {
        return machineOpcode == std::to_underlying(FakeOpcode::Copy)
               || machineOpcode == std::to_underlying(FakeOpcode::CopyFloat);
    }

    /// Selects nothing: an empty function. Tests build machine functions by hand.
    [[nodiscard]] std::expected<MachineFunction, CompileError> select(
        intermediate::Function const& /*function*/, SelectionContext const& context) const override
    {
        return MachineFunction { context.memory, context.contextReload };
    }

    /// Encodes nothing.
    [[nodiscard]] std::expected<void, CompileError> encode(
        MachineFunction const& /*function*/,
        FrameLayout const& /*frame*/,
        ModuleLabels const& /*labels*/,
        CodeBuffer& /*buffer*/,
        intermediate::IInterruption const& /*interruption*/) const override
    {
        return {};
    }

    /// Emits nothing.
    [[nodiscard]] std::expected<void, CompileError> emitEntryAdapter(binary::FuncType const& /*type*/,
                                                                     CodeBuffer& /*buffer*/) const override
    {
        return {};
    }

    /// No adapter, no area.
    [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& /*type*/) const override
    {
        return 0;
    }

    /// Binds @p trapExit and emits nothing else.
    void emitEntryTrampoline(CodeBuffer& buffer, CodeLabel trapExit) const override { buffer.bind(trapExit); }

    void emitTypedEntry(binary::FuncType const& /*type*/,
                        CodeBuffer& /*buffer*/,
                        CodeLabel /*trapExit*/) const override
    {
    }

    /// It has none: it generates for no machine a host could call it on.
    [[nodiscard]] bool hasTypedEntry(binary::FuncType const& /*type*/) const override { return false; }

    /// Binds @p label and emits nothing else: its lowering reaches no adapter.
    void emitHostAdapter(std::span<intermediate::Type const> /*parameters*/,
                         std::span<intermediate::Type const> /*results*/,
                         CodeBuffer& buffer,
                         CodeLabel label) const override
    {
        buffer.recordFrame(ReturnAddressSigning::None);
        buffer.bind(label);
    }

  private:
    /// A placeholder (x86-64, the file's ABI): the fake target generates for no machine.
    TargetDescription _description { .abi = File.abi };
    FrameRule _rule;
    FakeSaves _saves;
};

/// The fake target on two registers per class.
using FakeTarget = BasicFakeTarget<TwoRegisterFile>;

} // namespace isoline::compiler::machine::testing
