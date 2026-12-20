// SPDX-License-Identifier: Apache-2.0
// arm64's lowering of garbage collection (P20b Task 24), Task 23's x86-64 lowering on P6's forms: the heap's
// accesses through the store's GC heap view (runtime::GcHeapView), each checked against the active half's
// bound (D12) and addressed as base + uxtw(offset); an array's index against its length, clamped by csel of
// the zero register and, under SpeculationBarrier::AfterClamp, csdb; casts by a kind mask or by the supertype
// display of the referent's TypeId (D11), without a branch; and i31, ref.eq and the view conversions on the
// Ref word alone (D2). What the selector's garbage-collection group emits (Selector.cpp); allocations and
// bulk operations are stub calls there.

#include <core/Assert.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::arm64
{

using machine::MachineOperand;
using machine::RegisterClass;
using machine::VirtualRegister;
using runtime::TrapCode;

namespace
{
    /// The offset of @p field in its record, as a displacement.
    template <typename Field>
    [[nodiscard]] constexpr int64_t offsetOf(Field field) noexcept
    {
        return static_cast<int64_t>(layoutOf(field).offset);
    }

    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    [[nodiscard]] MachineOperand conditionOperand(ConditionCode condition) noexcept
    {
        return immediate(std::to_underlying(condition));
    }

    /// The zero register, read or written (a comparison's discarded result).
    [[nodiscard]] MachineOperand zeroRegister(machine::OperandRole role) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(physical(GeneralRegister::Zero)),
                                          .role = role };
    }

    /// The shift type of an add shifted register's ArithmeticShiftType field: lsl.
    constexpr auto ShiftLeft = int64_t { 0 };

    /// The Ref word's bits that hold its view (heap.kind), which ref.eq ignores and convertView rewrites, as
    /// the 64-bit bit mask of an and that clears them: ~0xFF00, a logical immediate (a rotated run of ones).
    constexpr auto ClearView = ~(uint64_t { 0xFF } << intermediate::RefWordHeapKindShift);

    /// The highest displacement an unscaled access (ldur, stur) takes: imm9's.
    constexpr auto UnscaledHighest = uint64_t { 255 };
    /// The most units of its size a scaled access (ldr, str) reaches: imm12's.
    constexpr auto ScaledOffsetUnits = uint64_t { 4095 };

    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
    static_assert(std::to_underlying(runtime::RefKind::Array)
                      == std::to_underlying(runtime::RefKind::Struct) + 1,
                  "an object's kinds are adjacent: one unsigned compare tells them");
    static_assert(sizeof(runtime::DisplayEntry) == 16 && layoutOf(DisplayEntryField::Ancestors).offset == 0,
                  "a TypeId's display entry is 16 bytes, its ancestors first");

    /// @p constant synthesized into a new General register at 64 bits.
    [[nodiscard]] VirtualRegister constantOf(Writer const& writer, uint64_t constant)
    {
        auto const reg = writer.create(RegisterClass::General);
        writer.emit(Pseudo::MoveConstant,
                    { writer.def(reg),
                      immediate(static_cast<int64_t>(constant)),
                      immediate(std::to_underlying(OperandWidth::X64)) });
        return reg;
    }

    /// The flags of @p left compared with @p right at 64 bits: subs into the zero register.
    void compare(Writer const& writer, VirtualRegister left, VirtualRegister right)
    {
        writer.emit(Mnemonic::SubsX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(left), writer.use(right) });
    }

    /// The flags of @p value compared with @p constant (an imm12) at 32 bits.
    void compareWord(Writer const& writer, VirtualRegister value, uint64_t constant)
    {
        Require(constant < (uint64_t { 1 } << 12));
        writer.emit(Mnemonic::SubsImmediateW,
                    { zeroRegister(machine::OperandRole::Def),
                      writer.use(value),
                      immediate(static_cast<int64_t>(constant)),
                      immediate(0) });
    }

    /// cset of @p condition into a fresh W register: csinc of the zero register on its inverse.
    [[nodiscard]] VirtualRegister flagOf(Writer const& writer, ConditionCode condition)
    {
        auto const inverted = inverse(condition);
        Require(inverted.has_value());
        auto const flag = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CsincW,
                    { writer.def(flag),
                      zeroRegister(machine::OperandRole::Use),
                      zeroRegister(machine::OperandRole::Use),
                      conditionOperand(*inverted) });
        return flag;
    }

    /// @p value where @p keep holds of the flags before it, the zero register's 0 elsewhere (csel at 64
    /// bits).
    [[nodiscard]] VirtualRegister keptWhere(Writer const& writer, VirtualRegister value, ConditionCode keep)
    {
        auto const result = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(result),
                      writer.use(value),
                      zeroRegister(machine::OperandRole::Use),
                      conditionOperand(keep) });
        return result;
    }

    /// The Ref word's kind byte, zero-extended: uxtb, which is ubfm #0, #7.
    [[nodiscard]] VirtualRegister kindOf(Writer const& writer, VirtualRegister reference)
    {
        auto const kind = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::UbfmX, { writer.def(kind), writer.use(reference), immediate(0), immediate(7) });
        return kind;
    }

    /// The offset @p offset less the active half's start, in 32-bit arithmetic, which zero-extends it: below
    /// the bound exactly when the offset lies in the active half (D12).
    [[nodiscard]] VirtualRegister halfRelative(Writer const& writer,
                                               HeapRegisters const& heap,
                                               VirtualRegister offset)
    {
        auto const relative = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::SubW, { writer.def(relative), writer.use(offset), writer.use(heap.start) });
        return relative;
    }

    /// A trap (HeapCorrupted) where @p end passes the heap's bound.
    void checkEnd(Writer const& writer, HeapRegisters const& heap, VirtualRegister end)
    {
        compare(writer, end, heap.bound);
        trapIf(writer, ConditionCode::Higher, TrapCode::HeapCorrupted);
    }

    /// @p value + (@p index << @p shift), at 64 bits: add of a shifted register.
    [[nodiscard]] VirtualRegister addShifted(Writer const& writer,
                                             VirtualRegister value,
                                             VirtualRegister index,
                                             int shift)
    {
        auto const result = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddShiftedX,
                    { writer.def(result),
                      writer.use(value),
                      writer.use(index),
                      immediate(ShiftLeft),
                      immediate(shift) });
        return result;
    }
} // namespace

HeapRegisters loadHeap(Writer const& writer)
{
    auto const heap = HeapRegisters { .view = writer.create(RegisterClass::General),
                                      .base = writer.create(RegisterClass::General),
                                      .start = writer.create(RegisterClass::General),
                                      .bound = writer.create(RegisterClass::General) };
    writer.emit(
        Mnemonic::LdrX,
        { writer.def(heap.view),
          machine::MemoryOperand { .base = machine::RegisterName::of(physical(ExecutionStateRegister)),
                                   .displacement = offsetOf(ExecutionStateField::GcHeap) } });
    writer.emit(Mnemonic::LdrX,
                { writer.def(heap.base), writer.at(heap.view, offsetOf(GcHeapViewField::Base)) });
    writer.emit(Mnemonic::LdrW,
                { writer.def(heap.start), writer.at(heap.view, offsetOf(GcHeapViewField::ActiveHalfStart)) });
    writer.emit(Mnemonic::LdrX,
                { writer.def(heap.bound), writer.at(heap.view, offsetOf(GcHeapViewField::Bound)) });
    return heap;
}

VirtualRegister objectOffsetOf(Writer const& writer, VirtualRegister reference)
{
    // lsr #32, which is ubfm #32, #63: the word's address, zero-extended.
    auto const offset = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(offset),
                  writer.use(reference),
                  immediate(intermediate::RefWordAddressShift),
                  immediate(63) });
    return offset;
}

VirtualRegister checkedObjectOffset(Writer const& writer,
                                    HeapRegisters const& heap,
                                    VirtualRegister reference,
                                    uint64_t reach)
{
    return checkObject(writer, heap, reference, reach).offset;
}

CheckedObject checkObject(Writer const& writer,
                          HeapRegisters const& heap,
                          VirtualRegister reference,
                          uint64_t reach)
{
    auto const offset = objectOffsetOf(writer, reference);
    auto const relative = halfRelative(writer, heap, offset);
    checkEnd(writer, heap, addConstant(writer, relative, reach));
    return CheckedObject { .offset = offset,
                           .relative = relative,
                           .reach = reach,
                           .pointer = std::nullopt,
                           .length = std::nullopt };
}

void extendObjectReach(Writer const& writer, HeapRegisters const& heap, CheckedObject& object, uint64_t reach)
{
    if (reach <= object.reach)
        return;
    checkEnd(writer, heap, addConstant(writer, object.relative, reach));
    object.reach = reach;
}

VirtualRegister objectPointer(Writer const& writer, VirtualRegister base, VirtualRegister offset)
{
    auto const pointer = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AddExtendedX,
                { writer.def(pointer), writer.use(base), writer.use(offset), immediate(UnsignedExtendWord) });
    return pointer;
}

FieldOperand fieldOperand(Writer const& writer, VirtualRegister pointer, uint64_t displacement, uint8_t size)
{
    Require(std::has_single_bit(size) && size <= 16);
    if (displacement <= UnscaledHighest)
        return FieldOperand { .operand = writer.at(pointer, static_cast<int64_t>(displacement)),
                              .form = AccessForm::Unscaled };
    if (displacement % size == 0 && displacement / size <= ScaledOffsetUnits)
        return FieldOperand { .operand = writer.at(pointer, static_cast<int64_t>(displacement)),
                              .form = AccessForm::Scaled };
    return FieldOperand { .operand = writer.at(addConstant(writer, pointer, displacement)),
                          .form = AccessForm::Unscaled };
}

VirtualRegister checkedArrayLength(Writer const& writer, HeapRegisters const& heap, CheckedObject& array)
{
    extendObjectReach(writer, heap, array, garbagecollection::ArrayHeaderBytes);
    if (!array.length)
    {
        if (!array.pointer)
            array.pointer = objectPointer(writer, heap.base, array.offset);
        auto const length = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrW,
                    { writer.def(length), writer.at(*array.pointer, garbagecollection::ArrayLengthOffset) });
        array.length = length;
    }
    return *array.length;
}

VirtualRegister checkArrayIndex(Writer const& writer, ArrayIndexCheck const& check)
{
    Require(std::has_single_bit(check.elementBytes) && check.elementBytes <= 16);
    auto const& heap = check.heap;
    auto const shift = std::countr_zero(check.elementBytes);
    auto const& array = *check.array;
    Require(array.length.has_value() && array.reach >= garbagecollection::ArrayHeaderBytes);
    auto const relative = array.relative;
    auto const length = *array.length;
    // The index's low 32 bits against the length: an I32's register may hold anything above them.
    writer.emit(Mnemonic::SubsW,
                { zeroRegister(machine::OperandRole::Def), writer.use(check.index), writer.use(length) });
    trapIf(writer, ConditionCode::CarrySet, check.code);
    // The index the element's address is formed from, zero-extended by its W write: past the length only
    // under misspeculation, where csel leaves 0, the first element (D12), and csdb under
    // SpeculationBarrier::AfterClamp keeps every later instruction off a value speculated ahead of it.
    auto const index = writer.create(RegisterClass::General);
    if (check.spectre == SpectreGuard::Enabled)
    {
        writer.emit(Mnemonic::CselW,
                    { writer.def(index),
                      writer.use(check.index),
                      zeroRegister(machine::OperandRole::Use),
                      conditionOperand(ConditionCode::CarryClear) });
        if (check.barrier == SpeculationBarrier::AfterClamp)
            writer.emit(Mnemonic::Csdb, {});
    }
    else
        writer.emit(Mnemonic::OrrW,
                    { writer.def(index), zeroRegister(machine::OperandRole::Use), writer.use(check.index) });
    // The element's end against the bound too: a length no valid heap holds reaches no byte past it.
    checkEnd(writer,
             heap,
             addConstant(writer,
                         addShifted(writer, relative, index, shift),
                         garbagecollection::ArrayHeaderBytes + check.elementBytes));
    return addShifted(writer, heap.base, index, shift);
}

namespace
{
    /// The I32 in @p value zero-extended into a register of its own: its W write.
    [[nodiscard]] VirtualRegister zeroExtended(Writer const& writer, VirtualRegister value)
    {
        auto const extended = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::OrrW,
                    { writer.def(extended), zeroRegister(machine::OperandRole::Use), writer.use(value) });
        return extended;
    }

    /// The heap offset of element @p index of @p array, of 2^@p shift bytes each: its offset, its header and
    /// the elements before.
    [[nodiscard]] VirtualRegister elementOffsetOf(Writer const& writer,
                                                  CheckedObject const& array,
                                                  VirtualRegister index,
                                                  int shift)
    {
        return addConstant(
            writer, addShifted(writer, array.offset, index, shift), garbagecollection::ArrayHeaderBytes);
    }
} // namespace

ArrayCopyPlan checkArrayCopy(Writer const& writer, ArrayCopyCheck const& check)
{
    Require(std::has_single_bit(check.elementBytes) && check.elementBytes <= 16);
    auto const& heap = check.heap;
    auto const shift = std::countr_zero(check.elementBytes);
    auto const& destination = *check.destination;
    auto const& source = *check.source;
    Require(destination.length.has_value() && source.length.has_value());
    // Each array whole against the heap's bound (D12): its header and elements, which a valid heap holds.
    for (auto const* array: { &destination, &source })
        checkEnd(writer,
                 heap,
                 addConstant(writer,
                             addShifted(writer, array->relative, *array->length, shift),
                             garbagecollection::ArrayHeaderBytes));
    // Offsets and count zero-extended: each end below 2^33, so no sum wraps.
    auto const destinationOffset = zeroExtended(writer, check.destinationOffset);
    auto const sourceOffset = zeroExtended(writer, check.sourceOffset);
    auto const count = zeroExtended(writer, check.count);
    // Both ranges within their lengths.
    auto const within = [&](VirtualRegister offset, CheckedObject const& array) {
        auto const end = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddX, { writer.def(end), writer.use(offset), writer.use(count) });
        compare(writer, end, *array.length);
        return flagOf(writer, ConditionCode::LowerOrSame);
    };
    auto const toWithin = within(destinationOffset, destination);
    auto const fromWithin = within(sourceOffset, source);
    // One granule: count - 1 below its elements (a count of 0 wraps past them).
    auto const before = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::SubImmediateX,
                { writer.def(before), writer.use(count), immediate(1), immediate(0) });
    compare(writer, before, constantOf(writer, (runtime::BulkPollBytes / check.elementBytes) - 1));
    auto const granule = flagOf(writer, ConditionCode::LowerOrSame);
    // The granule's step in the stored countdown, and no interrupt flagged (D5): the BulkGranule poll's.
    auto const state = [](ExecutionStateField field) {
        return machine::MemoryOperand { .base = machine::RegisterName::of(physical(ExecutionStateRegister)),
                                        .displacement = offsetOf(field) };
    };
    auto const steps = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrX, { writer.def(steps), state(ExecutionStateField::StepsLeft) });
    writer.emit(Mnemonic::SubsImmediateX,
                { zeroRegister(machine::OperandRole::Def), writer.use(steps), immediate(0), immediate(0) });
    auto const charged = flagOf(writer, ConditionCode::NotEqual);
    auto const flagAddress = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrX, { writer.def(flagAddress), state(ExecutionStateField::InterruptFlag) });
    auto const flag = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrB, { writer.def(flag), writer.at(flagAddress) });
    compareWord(writer, flag, 0);
    auto const quiet = flagOf(writer, ConditionCode::Equal);
    auto copied = toWithin;
    for (auto const each: { fromWithin, granule, charged, quiet })
    {
        auto const both = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AndW, { writer.def(both), writer.use(copied), writer.use(each) });
        copied = both;
    }
    // The step charged where the copy runs.
    auto const left = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::SubX, { writer.def(left), writer.use(steps), writer.use(copied) });
    writer.emit(Mnemonic::StrX, { writer.use(left), state(ExecutionStateField::StepsLeft) });
    // count << shift, as ubfm #(64 - shift) % 64, #(63 - shift); the bytes 0 where the checks failed.
    auto const scaled = writer.create(RegisterClass::General);
    writer.emit(
        Mnemonic::UbfmX,
        { writer.def(scaled), writer.use(count), immediate((64 - shift) % 64), immediate(63 - shift) });
    compareWord(writer, copied, 0);
    auto const bytes = keptWhere(writer, scaled, ConditionCode::NotEqual);
    return ArrayCopyPlan { .copied = copied,
                           .destination = elementOffsetOf(writer, destination, destinationOffset, shift),
                           .source = elementOffsetOf(writer, source, sourceOffset, shift),
                           .bytes = bytes };
}

VirtualRegister testKinds(Writer const& writer, VirtualRegister reference, uint32_t kinds)
{
    auto const kind = kindOf(writer, reference);
    auto const shifted = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LsrvW,
                { writer.def(shifted), writer.use(constantOf(writer, kinds)), writer.use(kind) });
    auto const result = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AndImmediateW, { writer.def(result), writer.use(shifted), immediate(1) });
    return result;
}

VirtualRegister testDefinedCast(Writer const& writer, DefinedCast const& cast)
{
    auto const& heap = cast.heap;
    auto const kind = kindOf(writer, cast.reference);
    auto const zero = addConstant(writer, heap.view, layoutOf(GcHeapViewField::Zero).offset);
    // Where the referent's TypeId lies: its header or its dispatch row, else the view's zero word.
    auto pointer = VirtualRegister {};
    auto isReferent = VirtualRegister {};
    if (cast.referent == CastReferent::Object)
    {
        // kind - Struct, unsigned: at most 1 for a struct or an array.
        auto const objectKind = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::SubImmediateW,
                    { writer.def(objectKind),
                      writer.use(kind),
                      immediate(std::to_underlying(runtime::RefKind::Struct)),
                      immediate(0) });
        auto const offset = objectOffsetOf(writer, cast.reference);
        auto const reach =
            addConstant(writer, halfRelative(writer, heap, offset), garbagecollection::ObjectHeaderBytes);
        auto const header = objectPointer(writer, heap.base, offset);
        compareWord(writer, objectKind, 1);
        pointer = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(pointer),
                      writer.use(header),
                      writer.use(zero),
                      conditionOperand(ConditionCode::LowerOrSame) });
        // Only an object's header is checked against the heap's bound (D12): any other kind reaches nothing.
        checkEnd(writer, heap, keptWhere(writer, reach, ConditionCode::LowerOrSame));
        compareWord(writer, objectKind, 1);
        isReferent = flagOf(writer, ConditionCode::LowerOrSame);
    }
    else
    {
        // A function's row, or 0 for any other kind (slotRowOf()).
        auto const row = slotRowOf(writer,
                                   RefStore { .word = cast.reference,
                                              .rows = cast.rows,
                                              .capacity = cast.capacity,
                                              .spectre = cast.spectre,
                                              .barrier = cast.barrier });
        auto const typeId = addConstant(writer, row, layoutOf(FunctionDispatchField::TypeId).offset);
        writer.emit(Mnemonic::SubsImmediateX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(row), immediate(0), immediate(0) });
        pointer = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(pointer),
                      writer.use(typeId),
                      writer.use(zero),
                      conditionOperand(ConditionCode::NotEqual) });
        compareWord(writer, kind, std::to_underlying(runtime::RefKind::Func));
        isReferent = flagOf(writer, ConditionCode::Equal);
    }
    auto const actual = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrW, { writer.def(actual), writer.at(pointer) });
    // Its display entry: 16 bytes a TypeId.
    auto const displays = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrX,
                { writer.def(displays), writer.at(heap.view, offsetOf(GcHeapViewField::Displays)) });
    auto const entry = addShifted(writer, displays, actual, std::countr_zero(sizeof(runtime::DisplayEntry)));
    auto const depth = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrW, { writer.def(depth), writer.at(entry, offsetOf(DisplayEntryField::Depth)) });
    auto const ancestors = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrX,
                { writer.def(ancestors), writer.at(entry, offsetOf(DisplayEntryField::Ancestors)) });
    // The ancestor at the target's depth, where the display is that deep; its first otherwise, never past
    // its end, and the test fails on the depth alone.
    compareWord(writer, depth, cast.depth);
    auto const result = flagOf(writer, ConditionCode::CarrySet);
    auto const at = keptWhere(writer, constantOf(writer, cast.depth), ConditionCode::CarrySet);
    auto const ancestor = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrWRegister,
                { writer.def(ancestor), writer.indexed(ancestors, at, sizeof(runtime::TypeId)) });
    writer.emit(Mnemonic::SubsW,
                { zeroRegister(machine::OperandRole::Def), writer.use(ancestor), writer.use(cast.target) });
    auto const matches = flagOf(writer, ConditionCode::Equal);
    auto const both = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AndW, { writer.def(both), writer.use(result), writer.use(matches) });
    auto passes = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AndW, { writer.def(passes), writer.use(both), writer.use(isReferent) });
    if (cast.nullable == binary::Nullable::Yes)
    {
        writer.emit(Mnemonic::AndsImmediateX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(cast.reference), immediate(0xFF) });
        auto const isNull = flagOf(writer, ConditionCode::Equal);
        auto const either = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::OrrW, { writer.def(either), writer.use(passes), writer.use(isNull) });
        passes = either;
    }
    return passes;
}

namespace
{
    /// The steps a reservation of the bytes in @p bytes charges, ⌈bytes / AllocationStepBytes⌉ (D5), into a
    /// new register: an add and a shift right.
    [[nodiscard]] VirtualRegister stepsOfBytes(Writer const& writer, VirtualRegister bytes)
    {
        static_assert(std::has_single_bit(runtime::AllocationStepBytes), "a step's bytes are a shift");
        constexpr auto Shift = std::countr_zero(runtime::AllocationStepBytes);
        auto const rounded = addConstant(writer, bytes, runtime::AllocationStepBytes - 1);
        auto const steps = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::UbfmX,
                    { writer.def(steps), writer.use(rounded), immediate(Shift), immediate(63) });
        return steps;
    }

    /// The inline fast path of an allocation, without a branch: of @p reservation's bytes and steps where
    /// @p bytes is none (reserveObject), else of the bytes that register holds and the steps worked out from
    /// them (reserveArray). @p reservation's kind bits make the Ref word either way.
    [[nodiscard]] VirtualRegister reserve(Writer const& writer,
                                          ObjectReservation const& reservation,
                                          std::optional<VirtualRegister> bytes)
    {
        // The steps an inline allocation charges stay within an imm12: a window's bytes, a step per 64 of
        // them.
        Require(reservation.steps < (uint64_t { 1 } << 12));
        auto const state = [](ExecutionStateField field) {
            return machine::MemoryOperand { .base =
                                                machine::RegisterName::of(physical(ExecutionStateRegister)),
                                            .displacement = offsetOf(field) };
        };
        auto const view = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrX, { writer.def(view), state(ExecutionStateField::GcHeap) });
        auto const bump = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrX, { writer.def(bump), writer.at(view, offsetOf(GcHeapViewField::Bump)) });
        auto const limit = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrX, { writer.def(limit), writer.at(view, offsetOf(GcHeapViewField::Limit)) });
        auto end = VirtualRegister {};
        if (bytes)
        {
            end = writer.create(RegisterClass::General);
            writer.emit(Mnemonic::AddX, { writer.def(end), writer.use(bump), writer.use(*bytes) });
        }
        else
            end = addConstant(writer, bump, reservation.bytes);
        // Room before the limit, the steps in the countdown, no interrupt flagged: all three, or the runtime.
        compare(writer, end, limit);
        auto const fits = flagOf(writer, ConditionCode::LowerOrSame);
        auto const needed = bytes ? std::optional { stepsOfBytes(writer, *bytes) } : std::nullopt;
        auto const steps = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrX, { writer.def(steps), state(ExecutionStateField::StepsLeft) });
        if (needed)
            compare(writer, steps, *needed);
        else
            writer.emit(Mnemonic::SubsImmediateX,
                        { zeroRegister(machine::OperandRole::Def),
                          writer.use(steps),
                          immediate(static_cast<int64_t>(reservation.steps)),
                          immediate(0) });
        auto const charged = flagOf(writer, ConditionCode::CarrySet);
        auto const flagAddress = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrX, { writer.def(flagAddress), state(ExecutionStateField::InterruptFlag) });
        auto const flag = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::LdrB, { writer.def(flag), writer.at(flagAddress) });
        compareWord(writer, flag, 0);
        auto const quiet = flagOf(writer, ConditionCode::Equal);
        auto const both = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AndW, { writer.def(both), writer.use(fits), writer.use(charged) });
        auto const ok = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AndW, { writer.def(ok), writer.use(both), writer.use(quiet) });
        // The object's word: its offset above its kind and view.
        auto const word = addShifted(
            writer, constantOf(writer, reservation.kindBits), bump, intermediate::RefWordAddressShift);
        auto const left = writer.create(RegisterClass::General);
        if (needed)
            writer.emit(Mnemonic::SubX, { writer.def(left), writer.use(steps), writer.use(*needed) });
        else
            writer.emit(Mnemonic::SubImmediateX,
                        { writer.def(left),
                          writer.use(steps),
                          immediate(static_cast<int64_t>(reservation.steps)),
                          immediate(0) });
        // Elsewhere the word is a null's, and the bump pointer and the countdown are stored as they were.
        compareWord(writer, ok, 0);
        auto const result = keptWhere(writer, word, ConditionCode::NotEqual);
        auto const bumped = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(bumped),
                      writer.use(end),
                      writer.use(bump),
                      conditionOperand(ConditionCode::NotEqual) });
        auto const counted = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(counted),
                      writer.use(left),
                      writer.use(steps),
                      conditionOperand(ConditionCode::NotEqual) });
        writer.emit(Mnemonic::StrX, { writer.use(bumped), writer.at(view, offsetOf(GcHeapViewField::Bump)) });
        writer.emit(Mnemonic::StrX, { writer.use(counted), state(ExecutionStateField::StepsLeft) });
        return result;
    }
} // namespace

VirtualRegister reserveObject(Writer const& writer, ObjectReservation const& reservation)
{
    return reserve(writer, reservation, std::nullopt);
}

VirtualRegister reserveArray(Writer const& writer, VirtualRegister bytes, uint64_t kindBits)
{
    return reserve(writer, ObjectReservation { .kindBits = kindBits }, bytes);
}

VirtualRegister referencesEqual(Writer const& writer, VirtualRegister lhs, VirtualRegister rhs)
{
    Require(encodeLogicalImmediate(ClearView, OperandWidth::X64).has_value());
    auto const difference = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::EorX, { writer.def(difference), writer.use(lhs), writer.use(rhs) });
    writer.emit(Mnemonic::AndsImmediateX,
                { zeroRegister(machine::OperandRole::Def),
                  writer.use(difference),
                  immediate(static_cast<int64_t>(ClearView)) });
    return flagOf(writer, ConditionCode::Equal);
}

VirtualRegister boxI31(Writer const& writer, VirtualRegister value)
{
    constexpr auto I31Bits = uint64_t { std::to_underlying(runtime::RefKind::I31) }
                             | (uint64_t { std::to_underlying(binary::AbstractHeapType::Any) }
                                << intermediate::RefWordHeapKindShift);
    // ubfiz #32, #31, which is ubfm #32, #30: the low 31 bits moved into the address, every other bit 0.
    auto const payload = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(payload),
                  writer.use(value),
                  immediate(64 - intermediate::RefWordAddressShift),
                  immediate(30) });
    auto const word = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::OrrX,
                { writer.def(word), writer.use(payload), writer.use(constantOf(writer, I31Bits)) });
    return word;
}

VirtualRegister unboxI31(Writer const& writer, VirtualRegister reference, intermediate::Extension extension)
{
    auto const payload = objectOffsetOf(writer, reference);
    if (extension != intermediate::Extension::Sign)
        return payload;
    // sbfx #0, #31 of the W register, which is sbfm #0, #30: bit 30 copied up, the upper word zeroed.
    auto const extended = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::SbfmW, { writer.def(extended), writer.use(payload), immediate(0), immediate(30) });
    return extended;
}

VirtualRegister convertView(Writer const& writer,
                            VirtualRegister reference,
                            binary::AbstractHeapType top,
                            binary::AbstractHeapType bottom)
{
    Require(encodeLogicalImmediate(ClearView, OperandWidth::X64).has_value());
    auto const cleared = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AndImmediateX,
                { writer.def(cleared), writer.use(reference), immediate(static_cast<int64_t>(ClearView)) });
    auto const view =
        constantOf(writer, uint64_t { std::to_underlying(top) } << intermediate::RefWordHeapKindShift);
    auto const nullView =
        constantOf(writer, uint64_t { std::to_underlying(bottom) } << intermediate::RefWordHeapKindShift);
    writer.emit(Mnemonic::AndsImmediateX,
                { zeroRegister(machine::OperandRole::Def), writer.use(reference), immediate(0xFF) });
    auto const chosen = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::CselX,
                { writer.def(chosen),
                  writer.use(nullView),
                  writer.use(view),
                  conditionOperand(ConditionCode::Equal) });
    auto const word = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::OrrX, { writer.def(word), writer.use(cleared), writer.use(chosen) });
    return word;
}

} // namespace isoline::compiler::arm64
