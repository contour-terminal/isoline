// SPDX-License-Identifier: Apache-2.0
#pragma once

// The guards StepRows.def writes as steps, run on a Writer from their operands, as the lowering tests call
// them: the facts the selector computes of a guard's instruction (factsOf()), made here from the operands'
// fields instead. Test support, linked into no shipped binary.

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The facts of a memory check of @p check, read from it and from @p writer as the selector reads them of an
/// instruction: the spectre guard and the clamp it names, its index's high half and the block's
/// zero-extending copy of it, its offset and span, and the block's bound - size (#541's L9).
[[nodiscard]] inline machine::Facts factsOf(Writer const& writer, MemoryCheck const& check)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (check.spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (writer.highHalfOf(check.index) == HighHalf::Zero)
        facts = facts.with(Fact::HighHalfZero);
    if (writer.highHalfOf(check.index) == HighHalf::Zero || writer.zeroExtensionOf(check.index))
        facts = facts.with(Fact::ZeroExtensionKnown);
    if (check.limit || writer.boundLessOf(check.bound, check.size))
        facts = facts.with(Fact::LimitKnown);
    if (check.offset == 0)
        facts = facts.with(Fact::OffsetIsZero);
    if (check.offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    if (!intermediate::staticEndOverflows(check.offset, check.size)
        && check.offset + check.size <= Int32Maximum)
        facts = facts.with(Fact::EndFitsDisplacement);
    if (check.clamp == intermediate::MemoryClamp::Index)
        facts = facts.with(Fact::IndexClamp);
    return facts;
}

/// StepRows.def's @p row of @p check: its operands index, base and bound, its immediates [memory 0, offset,
/// size].
/// @return The guarded address its Bind step made.
[[nodiscard]] inline GuardedAddress guardOf(Writer const& writer,
                                            StepRowId row,
                                            MemoryCheck const& check,
                                            machine::Facts more = {})
{
    auto const operands = std::array { check.index, check.base, check.bound };
    auto const immediates = std::array<uint64_t, 3> { 0, check.offset, check.size };
    auto const bindings = emitSteps(writer,
                                    stepsOf(row),
                                    StepInputs { .facts = factsOf(writer, check).unitedWith(more),
                                                 .operands = operands,
                                                 .immediates = immediates,
                                                 .sharedLimit = check.limit });
    return *bindings.address;
}

/// checkMemory of a 32-bit memory (StepRows.def's CheckMemory) of @p check.
[[nodiscard]] inline GuardedAddress checkMemory32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemory, check);
}

/// checkMemory of a 64-bit memory (StepRows.def's CheckMemory under Index64) of @p check.
[[nodiscard]] inline GuardedAddress checkMemory64(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemory, check, machine::Facts { machine::Fact::Index64 });
}

/// checkMemoryIndex of a 32-bit memory (StepRows.def's CheckMemoryIndex) of @p check.
[[nodiscard]] inline GuardedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::CheckMemoryIndex, check);
}

/// StepRows.def's @p row, which reads no immediate, of the operands @p operands, run on @p writer under no
/// fact.
/// @return The register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister resultOf(Writer const& writer,
                                                       StepRowId row,
                                                       std::span<machine::VirtualRegister const> operands)
{
    auto const bindings = emitSteps(writer, stepsOf(row), StepInputs { .operands = operands });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// StepRows.def's @p row, which reads no immediate, of the operands @p operands into a Float register (a
/// scalar float's), its row forms @p form and @p alternate, run on @p writer under @p facts.
/// @return The register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister floatResultOf(
    Writer const& writer,
    StepRowId row,
    std::span<machine::VirtualRegister const> operands,
    Mnemonic form = Mnemonic::Ud2,
    Mnemonic alternate = Mnemonic::Ud2,
    machine::Facts facts = {})
{
    auto const bindings = emitSteps(writer,
                                    stepsOf(row),
                                    StepInputs { .facts = facts,
                                                 .operands = operands,
                                                 .form = form,
                                                 .alternate = alternate,
                                                 .result = ResultClass::Float });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// unguardedAddress of a 32-bit memory (StepRows.def's UnguardedAddress) of @p check: its bound and spectre
/// are not read.
[[nodiscard]] inline GuardedAddress unguardedAddress32(Writer const& writer, MemoryCheck const& check)
{
    return guardOf(writer, StepRowId::UnguardedAddress, check);
}

/// inBoundsAddress (StepRows.def's InBoundsAddress) of @p base and @p offset: @p base itself for an offset
/// of 0, else the register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister inBoundsAddress(Writer const& writer,
                                                              machine::VirtualRegister base,
                                                              uint64_t offset)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (offset == 0)
        facts = facts.with(Fact::OffsetIsZero);
    if (offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    auto const operands = std::array { base };
    auto const immediates = std::array<uint64_t, 3> { 0, offset, 0 };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::InBoundsAddress),
                  StepInputs { .facts = facts, .operands = operands, .immediates = immediates });
    if (bindings.address)
        return pointerOf(writer, *bindings.address);
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// guardAddress (StepRows.def's GuardAddress) of the register @p address, not a folded one: @p address +
/// @p offset, kept 0 where @p address is 0 under SpectreGuard::Enabled.
/// @return The register its steps bound to the result.
[[nodiscard]] inline machine::VirtualRegister guardAddress(Writer const& writer,
                                                           machine::VirtualRegister address,
                                                           uint64_t offset,
                                                           SpectreGuard spectre)
{
    using machine::Fact;
    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };
    auto facts = machine::Facts {};
    if (spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (offset <= Int32Maximum)
        facts = facts.with(Fact::OffsetFitsDisplacement);
    auto const operands = std::array { address };
    auto const immediates = std::array { offset };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::GuardAddress),
                  StepInputs { .facts = facts, .operands = operands, .immediates = immediates });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// clampAddress of a 32-bit memory (StepRows.def's ClampAddress): [@p base + the index of @p dominating, a
/// guarded address that folds one, + @p offset], with no instruction of its own.
/// @return The guarded address its Bind step made.
[[nodiscard]] inline GuardedAddress clampAddress32(Writer const& writer,
                                                   GuardedAddress const& dominating,
                                                   machine::VirtualRegister base,
                                                   uint64_t offset)
{
    auto const operands = std::array { machine::VirtualRegister {}, base, machine::VirtualRegister {} };
    auto const addresses =
        std::array<std::optional<GuardedAddress>, 3> { std::nullopt, std::nullopt, dominating };
    auto const immediates = std::array<uint64_t, 3> { 0, offset, 0 };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::ClampAddress),
                  StepInputs { .operands = operands, .immediates = immediates, .addresses = addresses });
    return *bindings.address;
}

/// The registers a guard row's Derive steps take from the selection, given: an operand's (OperandRegister), a
/// block's check of an array (CheckedArray), a heap's (HeapOf) and a checked object's (CheckedObject). A row
/// that folds a load or a comparison is not run with it, nor one that keeps an array's check.
class GivenSelection final: public IStepSelection
{
  public:
    /// The selection whose operands are @p operand, whose block checked @p array and whose heap is @p heap.
    explicit GivenSelection(machine::VirtualRegister operand,
                            CheckedArrayRegisters array = {},
                            HeapRegisters heap = {},
                            CheckedObject object = {}) noexcept:
        _operand { operand }, _array { array }, _heap { heap }, _object { object }
    {
    }

    [[nodiscard]] machine::MachineOperand foldedLoadAt(std::size_t /*position*/) override
    {
        Require(false); // no guard row folds a load
        return immediate(0);
    }

    /// A comparison of the operand with itself: a provider's test reads one, no guard row does.
    [[nodiscard]] FoldedComparisonRegisters foldedComparisonAt(std::size_t /*position*/) override
    {
        return FoldedComparisonRegisters { .left = _operand,
                                           .right = _operand,
                                           .condition = ConditionCode::Equal };
    }

    [[nodiscard]] machine::MachineOperand floatConstantAt(std::size_t /*position*/) override
    {
        Require(false); // no guard row reads a float constant
        return immediate(0);
    }

    [[nodiscard]] HeapRegisters heapOf() override { return _heap; }

    [[nodiscard]] CheckedObject checkedObjectOf() override { return _object; }

    [[nodiscard]] machine::MachineOperand accessAt(std::size_t /*position*/) override
    {
        Require(false); // no guard row accesses memory through its address
        return immediate(0);
    }

    [[nodiscard]] CheckedArrayRegisters checkedArrayOf(std::size_t /*position*/) override { return _array; }

    void keepCheckedArray(std::size_t /*position*/, CheckedArrayRegisters const& /*array*/) override
    {
        Require(false); // run with the block's check given (Fact::ArrayChecked), a row keeps none
    }

    /// The operand's register stands in for any operand's: a provider's test reads one, no guard row does.
    [[nodiscard]] machine::VirtualRegister operandRegisterOf(std::size_t /*position*/) override
    {
        return _operand;
    }

    [[nodiscard]] machine::VirtualRegister callStub(
        RuntimeStub /*stub*/, std::span<machine::VirtualRegister const> /*words*/) override
    {
        Require(false); // no guard row calls a stub
        return _operand;
    }

    void setEntryOperand(std::size_t /*position*/, machine::MachineOperand const& /*operand*/) override
    {
        Require(false); // no guard row writes the Entry pseudo-instruction
    }

    /// The operand's register, as memory 0's view (a provider's sample: no guard row loads a context value).
    [[nodiscard]] machine::VirtualRegister memoryView() override { return _operand; }

    /// Nothing: no guard row names the countdown (a provider's sample runs it).
    void trapsStore(machine::VirtualRegister /*countdown*/) override {}

    /// Nothing: no guard row polls (a provider's sample runs it).
    void addPollCallSite() override {}

    /// The operand's register: no guard row copies memory.
    [[nodiscard]] machine::VirtualRegister narrowedRegisterOf(std::size_t /*position*/) override
    {
        return _operand;
    }

    /// 0: no guard row names a memory as an operand.
    [[nodiscard]] int64_t operandConstantOf(std::size_t /*position*/) override { return 0; }

    /// System V's: no guard row calls the host.
    [[nodiscard]] machine::Convention hostConvention() override { return machine::Convention::SystemV; }

    void addCallSite(uint32_t /*outgoingBytes*/) override {}

    void addDiscardedSite() override {}
    void setExceptionEdges() override {}

    [[nodiscard]] std::size_t spreadSizeOf(isoline::compiler::machine::SpreadRule /*rule*/) override
    {
        return 0;
    }

    [[nodiscard]] SpreadElement spreadElementOf(isoline::compiler::machine::SpreadRule /*rule*/,
                                                std::size_t /*element*/) override
    {
        return SpreadElement { .reg = _operand };
    }

    [[nodiscard]] machine::MachineOperand resultRegisterOperand(std::size_t /*position*/) override
    {
        return machine::Immediate { .value = 0 };
    }

    [[nodiscard]] uint32_t poppedBytes() override { return 0; }

    [[nodiscard]] machine::VirtualRegister resultArea() override { return _operand; }

  private:
    machine::VirtualRegister _operand;
    CheckedArrayRegisters _array;
    HeapRegisters _heap;
    CheckedObject _object;
};

/// Where an evaluation (Evaluator.hpp, which takes a physical register for 0) reads table 0's view from: its
/// entry in the instance context, which checkTable's row loads first (Fact::TableIsZero).
inline constexpr auto TableViewAt = uint64_t { layoutOf(InstanceContextField::Table0).offset };

/// Where it reads the store's dispatch rows from: their entry in the execution state, which
/// checkFunctionReference's row loads first.
inline constexpr auto DispatchRowsAt = uint64_t { layoutOf(ExecutionStateField::DispatchRows).offset };

/// Whether trap code @p code names its guard's index as the trap's subject, as the selector's
/// TrapNamesSubject reads it.
[[nodiscard]] constexpr bool namesSubject(runtime::TrapCode code) noexcept
{
    return code == runtime::TrapCode::UndefinedElement || code == runtime::TrapCode::UninitializedElement;
}

/// One checkTable's operands: the index of table 0, whose view the row loads from the instance context
/// (TableViewAt).
struct TableCheck
{
    machine::VirtualRegister index {};                      ///< The index.
    intermediate::Type indexType = intermediate::Type::I32; ///< I32 for a 32-bit table, I64 for a 64-bit one.
    runtime::TrapCode code =
        runtime::TrapCode::Unreachable; ///< The trap: UndefinedElement names the index as its subject.
    SpectreGuard spectre = SpectreGuard::Enabled; ///< Whether the pointer is clamped.
};

/// checkTable (StepRows.def's CheckTable) of @p check.
/// @return The register its steps bound to the result: the element's address, 0 under SpectreGuard::Enabled
///         where the index is at or past the size.
[[nodiscard]] inline machine::VirtualRegister checkTable(Writer const& writer, TableCheck const& check)
{
    using machine::Fact;
    auto facts = machine::Facts { Fact::TableIsZero };
    if (check.spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (check.indexType == intermediate::Type::I64)
        facts = facts.with(Fact::Index64);
    if (namesSubject(check.code))
        facts = facts.with(Fact::TrapNamesSubject);
    auto selection = GivenSelection { machine::VirtualRegister {} };
    auto const operands = std::array { check.index };
    auto const immediates = std::array<uint64_t, 2> { 0, std::to_underlying(check.code) };
    auto const bindings = emitSteps(
        writer,
        stepsOf(StepRowId::CheckTable),
        StepInputs {
            .facts = facts, .operands = operands, .immediates = immediates, .selection = &selection });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// One loadTableRow's operands.
struct TableRowLoad
{
    machine::VirtualRegister slot {};  ///< The slot: checkTable's guarded address.
    machine::VirtualRegister index {}; ///< The slot's index, which the trap names as it is.
    int64_t rowOffset = 0;             ///< Where the slot's row lies (runtime::RefSlotLayout::rowOffset).
    runtime::TrapCode code =
        runtime::TrapCode::Unreachable; ///< The trap of a null row: UninitializedElement.
};

/// loadTableRow (StepRows.def's LoadTableRow) of @p load, its index named as it is (as an i64's, Index64:
/// no zero-extending copy).
/// @return The register its steps bound to the result: the row.
[[nodiscard]] inline machine::VirtualRegister loadTableRow(Writer const& writer, TableRowLoad const& load)
{
    using machine::Fact;
    auto facts = machine::Facts { Fact::Index64 };
    if (namesSubject(load.code))
        facts = facts.with(Fact::TrapNamesSubject);
    auto const operands = std::array { load.slot, load.index };
    auto const immediates =
        std::array<uint64_t, 3> { 0, static_cast<uint64_t>(load.rowOffset), std::to_underlying(load.code) };
    auto const bindings =
        emitSteps(writer,
                  stepsOf(StepRowId::LoadTableRow),
                  StepInputs { .facts = facts, .operands = operands, .immediates = immediates });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// One checkFunctionReference's operands; the store's dispatch rows the row loads from the execution state
/// (DispatchRowsAt).
struct FunctionReferenceCheck
{
    machine::VirtualRegister reference {};                   ///< The Ref's word, null or not.
    runtime::TrapCode code = runtime::TrapCode::Unreachable; ///< The trap of a null reference.
    SpectreGuard spectre = SpectreGuard::Enabled;            ///< Whether the row is clamped.
    /// What translation proved of the reference: NonNull omits the test, whose trap could never fire.
    intermediate::Nullness nullness = intermediate::Nullness::MaybeNull;
};

/// checkFunctionReference (StepRows.def's CheckFunctionReference) of @p check.
/// @return The register its steps bound to the result: the reference's dispatch row, 0 under
///         SpectreGuard::Enabled at or past the rows' capacity.
[[nodiscard]] inline machine::VirtualRegister checkFunctionReference(Writer const& writer,
                                                                     FunctionReferenceCheck const& check)
{
    using machine::Fact;
    auto facts = machine::Facts {};
    if (check.spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (check.nullness == intermediate::Nullness::NonNull)
        facts = facts.with(Fact::ReferenceTypedNonNull);
    auto selection = GivenSelection { machine::VirtualRegister {} };
    auto const operands = std::array { check.reference };
    auto const immediates =
        std::array<uint64_t, 2> { std::to_underlying(check.code), std::to_underlying(check.nullness) };
    auto const bindings = emitSteps(
        writer,
        stepsOf(StepRowId::CheckFunctionReference),
        StepInputs {
            .facts = facts, .operands = operands, .immediates = immediates, .selection = &selection });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

/// An array its block checked (Fact::ArrayChecked), and its heap's registers.
struct GivenArray
{
    machine::VirtualRegister relative {}; ///< Its offset less the active half's start.
    machine::VirtualRegister length {};   ///< Its length.
    machine::VirtualRegister base {};     ///< The heap's base.
    machine::VirtualRegister bound {};    ///< The heap's bound.
};

/// checkArrayIndex (StepRows.def's CheckArrayIndex) of @p index into the array @p array its block checked, of
/// elements of @p elementBytes, its trap @p code, clamped under @p spectre.
/// @return The register its steps bound to the result: the element's address, heap base + index × width.
[[nodiscard]] inline machine::VirtualRegister checkArrayIndex(Writer const& writer,
                                                              GivenArray const& array,
                                                              machine::VirtualRegister index,
                                                              uint64_t elementBytes,
                                                              runtime::TrapCode code,
                                                              SpectreGuard spectre)
{
    using machine::Fact;
    auto facts = machine::Facts { Fact::ArrayChecked, Fact::ArrayLengthRead };
    if (spectre == SpectreGuard::Enabled)
        facts = facts.with(Fact::SpectreGuard);
    if (elementBytes == 16)
        facts = facts.with(Fact::WideElement);
    auto selection =
        GivenSelection { machine::VirtualRegister {},
                         CheckedArrayRegisters {
                             .offset = writer.general(), .relative = array.relative, .length = array.length },
                         HeapRegisters { .view = machine::VirtualRegister {},
                                         .base = array.base,
                                         .start = machine::VirtualRegister {},
                                         .bound = array.bound } };
    auto const operands = std::array { machine::VirtualRegister {}, machine::VirtualRegister {}, index };
    auto const immediates = std::array<uint64_t, 2> { elementBytes, std::to_underlying(code) };
    auto const bindings = emitSteps(
        writer,
        stepsOf(StepRowId::CheckArrayIndex),
        StepInputs {
            .facts = facts, .operands = operands, .immediates = immediates, .selection = &selection });
    return *bindings.registers[std::to_underlying(machine::Slot::Result)];
}

} // namespace isoline::compiler::x86_64::testing
