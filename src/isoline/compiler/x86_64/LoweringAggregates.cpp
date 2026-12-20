// SPDX-License-Identifier: Apache-2.0
// x86-64's lowering of garbage collection (P20b Task 23): the heap's accesses through the store's GC heap
// view (runtime::GcHeapView), each checked against the active half's bound (D12); an array's index against
// its length, clamped under misspeculation; casts by a kind mask or by the supertype display of the
// referent's TypeId (D11), without a branch; and i31, ref.eq and the view conversions on the Ref word alone
// (D2). What the selector's garbage-collection group emits (Selector.cpp); allocations and bulk operations
// are stub calls there.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::x86_64
{

using machine::MachineOperand;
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

    /// The Ref word's bits that hold its view (heap.kind), which ref.eq ignores and convertView rewrites, as
    /// the sign-extended imm32 of an and that clears them: ~0xFF00.
    constexpr auto ClearView = ~(int64_t { 0xFF } << intermediate::RefWordHeapKindShift);

    static_assert(ClearView >= INT32_MIN && ClearView <= INT32_MAX, "the mask is an imm32");
    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
    static_assert(std::to_underlying(runtime::RefKind::Array)
                      == std::to_underlying(runtime::RefKind::Struct) + 1,
                  "an object's kinds are adjacent: one unsigned compare tells them");
    static_assert(sizeof(runtime::DisplayEntry) == 16 && layoutOf(DisplayEntryField::Ancestors).offset == 0,
                  "a TypeId's display entry is 16 bytes, its ancestors first");

    /// A branch to a trap site of @p code on @p condition.
    void trapIf(Writer const& writer, ConditionCode condition, TrapCode code)
    {
        writer.emitTrap(
            Pseudo::TrapIf,
            { conditionOperand(condition), immediate(static_cast<int64_t>(std::to_underlying(code))) });
    }

    /// cmovcc @p into, 0 at 64 bits, the 0 the function's constant (Writer::clampZero()).
    void zeroWhere(Writer const& writer, ConditionCode condition, VirtualRegister into)
    {
        writer.emit(
            Mnemonic::Cmovcc64RM,
            { conditionOperand(condition), writer.useDef(into), MachineOperand { writer.clampZero() } });
    }

    /// setcc of @p condition into a fresh register, zero-extended.
    [[nodiscard]] VirtualRegister flagOf(Writer const& writer, ConditionCode condition)
    {
        auto const flag = writer.general();
        writer.emit(Mnemonic::Setcc8R, { conditionOperand(condition), writer.def(flag) });
        auto const value = writer.general();
        writer.emit(Mnemonic::Movzx32R8, { writer.def(value), writer.use(flag) });
        return value;
    }

    /// A 64-bit copy of @p reg.
    [[nodiscard]] VirtualRegister copyOf(Writer const& writer, VirtualRegister reg)
    {
        auto const copy = writer.general();
        writer.emit(Mnemonic::Mov64RR, { writer.def(copy), writer.use(reg) });
        return copy;
    }

    /// The Ref word's kind byte, zero-extended.
    [[nodiscard]] VirtualRegister kindOf(Writer const& writer, VirtualRegister reference)
    {
        auto const kind = writer.general();
        writer.emit(Mnemonic::Movzx32R8, { writer.def(kind), writer.use(reference) });
        return kind;
    }

    /// The offset @p offset less the active half's start, in 32-bit arithmetic, zero-extended: below the
    /// bound exactly when the offset lies in the active half (D12).
    [[nodiscard]] VirtualRegister halfRelative(Writer const& writer,
                                               HeapRegisters const& heap,
                                               VirtualRegister offset)
    {
        auto const relative = writer.general();
        writer.emit(Mnemonic::Mov32RR, { writer.def(relative), writer.use(offset) });
        writer.emit(Mnemonic::Sub32RR, { writer.useDef(relative), writer.use(heap.start) });
        return relative;
    }

    /// A trap (HeapCorrupted) where [@p relative + @p reach] passes the heap's bound.
    void checkReach(Writer const& writer, HeapRegisters const& heap, MachineOperand const& reach)
    {
        auto const end = writer.general();
        writer.emit(Mnemonic::Lea64RM, { writer.def(end), reach });
        writer.emit(Mnemonic::Cmp64RR, { writer.use(end), writer.use(heap.bound) });
        trapIf(writer, ConditionCode::Above, TrapCode::HeapCorrupted);
    }
} // namespace

HeapRegisters loadHeap(Writer const& writer)
{
    auto const heap = HeapRegisters { .view = writer.general(),
                                      .base = writer.general(),
                                      .start = writer.general(),
                                      .bound = writer.general() };
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(heap.view), at(Gpr::R15, offsetOf(ExecutionStateField::GcHeap)) });
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(heap.base), writer.at(heap.view, offsetOf(GcHeapViewField::Base)) });
    writer.emit(Mnemonic::Mov32RM,
                { writer.def(heap.start), writer.at(heap.view, offsetOf(GcHeapViewField::ActiveHalfStart)) });
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(heap.bound), writer.at(heap.view, offsetOf(GcHeapViewField::Bound)) });
    return heap;
}

VirtualRegister objectOffsetOf(Writer const& writer, VirtualRegister reference)
{
    auto const offset = copyOf(writer, reference);
    writer.emit(Mnemonic::Shr64RI8, { writer.useDef(offset), immediate(intermediate::RefWordAddressShift) });
    return offset;
}

CheckedObject checkObject(Writer const& writer,
                          HeapRegisters const& heap,
                          VirtualRegister reference,
                          uint64_t reach)
{
    Require(reach <= static_cast<uint64_t>(INT32_MAX));
    auto const offset = objectOffsetOf(writer, reference);
    auto const relative = halfRelative(writer, heap, offset);
    checkReach(writer, heap, writer.at(relative, static_cast<int64_t>(reach)));
    return CheckedObject { .offset = offset, .relative = relative, .reach = reach, .length = std::nullopt };
}

void extendObjectReach(Writer const& writer, HeapRegisters const& heap, CheckedObject& object, uint64_t reach)
{
    Require(reach <= static_cast<uint64_t>(INT32_MAX));
    if (reach <= object.reach)
        return;
    checkReach(writer, heap, writer.at(object.relative, static_cast<int64_t>(reach)));
    object.reach = reach;
}

VirtualRegister checkedObjectOffset(Writer const& writer,
                                    HeapRegisters const& heap,
                                    VirtualRegister reference,
                                    uint64_t reach)
{
    return checkObject(writer, heap, reference, reach).offset;
}

VirtualRegister checkedArrayLength(Writer const& writer, HeapRegisters const& heap, CheckedObject& array)
{
    extendObjectReach(writer, heap, array, garbagecollection::ArrayHeaderBytes);
    if (!array.length)
    {
        auto const length = writer.general();
        writer.emit(Mnemonic::Mov32RM,
                    { writer.def(length),
                      writer.indexed(heap.base, array.offset, 1, garbagecollection::ArrayLengthOffset) });
        array.length = length;
    }
    return *array.length;
}

VirtualRegister checkArrayIndex(Writer const& writer, ArrayIndexCheck const& check)
{
    Require(check.elementBytes == 1 || check.elementBytes == 2 || check.elementBytes == 4
            || check.elementBytes == 8 || check.elementBytes == 16);
    auto const& heap = check.heap;
    auto const& array = *check.array;
    Require(array.length.has_value() && array.reach >= garbagecollection::ArrayHeaderBytes);
    auto const relative = array.relative;
    auto const length = *array.length;
    // The index zero-extended: an I32's register may hold anything above bit 31.
    auto const index = writer.general();
    writer.emit(Mnemonic::Mov32RR, { writer.def(index), writer.use(check.index) });
    writer.emit(Mnemonic::Cmp32RR, { writer.use(index), writer.use(length) });
    trapIf(writer, ConditionCode::AboveOrEqual, check.code);
    // Past the length only under misspeculation: there the element read is the first (D12).
    if (check.spectre == SpectreGuard::Enabled)
        zeroWhere(writer, ConditionCode::AboveOrEqual, index);
    // A 16-byte element has no scale: its index is shifted instead.
    auto scale = static_cast<uint8_t>(check.elementBytes);
    if (check.elementBytes == 16)
    {
        writer.emit(Mnemonic::Shl64RI8, { writer.useDef(index), immediate(4) });
        scale = 1;
    }
    // The element's end against the bound too: a length no valid heap holds reaches no byte past it.
    checkReach(
        writer,
        heap,
        writer.indexed(relative,
                       index,
                       scale,
                       static_cast<int64_t>(garbagecollection::ArrayHeaderBytes + check.elementBytes)));
    auto const address = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(address), writer.indexed(heap.base, index, scale) });
    return address;
}

namespace
{
    /// The array whose length @p array holds whole against the heap's bound (D12): its header and its
    /// elements of @p elementBytes each, which a valid heap always holds.
    void checkArrayExtent(Writer const& writer,
                          HeapRegisters const& heap,
                          CheckedObject const& array,
                          uint64_t elementBytes)
    {
        auto length = *array.length;
        auto scale = static_cast<uint8_t>(elementBytes);
        // A 16-byte element has no scale: its length is shifted instead.
        if (elementBytes == 16)
        {
            length = copyOf(writer, length);
            writer.emit(Mnemonic::Shl64RI8, { writer.useDef(length), immediate(4) });
            scale = 1;
        }
        checkReach(
            writer,
            heap,
            writer.indexed(
                array.relative, length, scale, static_cast<int64_t>(garbagecollection::ArrayHeaderBytes)));
    }

    /// The I32 in @p value zero-extended into a register of its own.
    [[nodiscard]] VirtualRegister zeroExtended(Writer const& writer, VirtualRegister value)
    {
        auto const extended = writer.general();
        writer.emit(Mnemonic::Mov32RR, { writer.def(extended), writer.use(value) });
        return extended;
    }

    /// The heap offset of element @p index of @p array, of @p elementBytes each: its offset, its header and
    /// the elements before.
    [[nodiscard]] VirtualRegister elementOffsetOf(Writer const& writer,
                                                  CheckedObject const& array,
                                                  VirtualRegister index,
                                                  uint64_t elementBytes)
    {
        auto scaled = index;
        auto scale = static_cast<uint8_t>(elementBytes);
        if (elementBytes == 16)
        {
            scaled = copyOf(writer, index);
            writer.emit(Mnemonic::Shl64RI8, { writer.useDef(scaled), immediate(4) });
            scale = 1;
        }
        auto const offset = writer.general();
        writer.emit(
            Mnemonic::Lea64RM,
            { writer.def(offset),
              writer.indexed(
                  array.offset, scaled, scale, static_cast<int64_t>(garbagecollection::ArrayHeaderBytes)) });
        return offset;
    }
} // namespace

ArrayCopyPlan checkArrayCopy(Writer const& writer, ArrayCopyCheck const& check)
{
    Require(check.elementBytes == 1 || check.elementBytes == 2 || check.elementBytes == 4
            || check.elementBytes == 8 || check.elementBytes == 16);
    auto const& heap = check.heap;
    auto const& destination = *check.destination;
    auto const& source = *check.source;
    Require(destination.length.has_value() && source.length.has_value());
    checkArrayExtent(writer, heap, destination, check.elementBytes);
    checkArrayExtent(writer, heap, source, check.elementBytes);
    // Offsets and count zero-extended: each end below 2^33, so no sum wraps.
    auto const destinationOffset = zeroExtended(writer, check.destinationOffset);
    auto const sourceOffset = zeroExtended(writer, check.sourceOffset);
    auto const count = zeroExtended(writer, check.count);
    // Both ranges within their lengths.
    auto const within = [&](VirtualRegister offset, CheckedObject const& array) {
        auto const end = writer.general();
        writer.emit(Mnemonic::Lea64RM, { writer.def(end), writer.indexed(offset, count, 1) });
        writer.emit(Mnemonic::Cmp64RR, { writer.use(end), writer.use(*array.length) });
        return flagOf(writer, ConditionCode::BelowOrEqual);
    };
    auto const copied = within(destinationOffset, destination);
    auto const fromWithin = within(sourceOffset, source);
    // One granule: count - 1 below its elements (a count of 0 wraps past them).
    auto const before = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(before), writer.at(count, -1) });
    writer.emit(Mnemonic::Cmp64RI,
                { writer.use(before),
                  immediate(static_cast<int64_t>((runtime::BulkPollBytes / check.elementBytes) - 1)) });
    auto const granule = flagOf(writer, ConditionCode::BelowOrEqual);
    // The granule's step in the stored countdown, and no interrupt flagged (D5): the BulkGranule poll's.
    auto const steps = writer.general();
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(steps), at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)) });
    writer.emit(Mnemonic::Test64RR, { writer.use(steps), writer.use(steps) });
    auto const charged = flagOf(writer, ConditionCode::NotEqual);
    auto const flagAddress = writer.general();
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(flagAddress), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
    auto const flag = writer.general();
    writer.emit(Mnemonic::Movzx32M8, { writer.def(flag), writer.at(flagAddress) });
    writer.emit(Mnemonic::Test32RR, { writer.use(flag), writer.use(flag) });
    auto const quiet = flagOf(writer, ConditionCode::Equal);
    for (auto const each: { fromWithin, granule, charged, quiet })
        writer.emit(Mnemonic::And32RR, { writer.useDef(copied), writer.use(each) });
    // The step charged where the copy runs.
    writer.emit(Mnemonic::Sub64RR, { writer.useDef(steps), writer.use(copied) });
    writer.emit(Mnemonic::Mov64MR,
                { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), writer.use(steps) });
    auto const bytes = copyOf(writer, count);
    if (check.elementBytes != 1)
        writer.emit(Mnemonic::Shl64RI8,
                    { writer.useDef(bytes), immediate(std::countr_zero(check.elementBytes)) });
    writer.emit(Mnemonic::Test32RR, { writer.use(copied), writer.use(copied) });
    zeroWhere(writer, ConditionCode::Equal, bytes);
    return ArrayCopyPlan { .copied = copied,
                           .destination =
                               elementOffsetOf(writer, destination, destinationOffset, check.elementBytes),
                           .source = elementOffsetOf(writer, source, sourceOffset, check.elementBytes),
                           .bytes = bytes };
}

VirtualRegister testKinds(Writer const& writer, VirtualRegister reference, uint32_t kinds)
{
    auto const kind = kindOf(writer, reference);
    auto const mask = writer.general();
    writer.emit(Mnemonic::Mov32RI, { writer.def(mask), immediate(kinds) });
    writer.emit(Mnemonic::Shr32RCl, { writer.useDef(mask), writer.use(kind) });
    writer.emit(Mnemonic::And32RI8, { writer.useDef(mask), immediate(1) });
    return mask;
}

VirtualRegister testDefinedCast(Writer const& writer, DefinedCast const& cast)
{
    auto const& heap = cast.heap;
    auto const kind = kindOf(writer, cast.reference);
    auto const zero = writer.general();
    writer.emit(Mnemonic::Lea64RM,
                { writer.def(zero), writer.at(heap.view, offsetOf(GcHeapViewField::Zero)) });
    // Where the referent's TypeId lies: its header or its dispatch row, else the view's zero word.
    auto const pointer = writer.general();
    auto isReferent = VirtualRegister {};
    if (cast.referent == CastReferent::Object)
    {
        // kind - Struct, unsigned: at most 1 for a struct or an array.
        auto const objectKind = writer.general();
        writer.emit(Mnemonic::Lea32RM,
                    { writer.def(objectKind),
                      writer.at(kind, -static_cast<int64_t>(std::to_underlying(runtime::RefKind::Struct))) });
        auto const offset = objectOffsetOf(writer, cast.reference);
        auto const relative = halfRelative(writer, heap, offset);
        auto const reach = writer.general();
        writer.emit(Mnemonic::Lea64RM,
                    { writer.def(reach), writer.at(relative, garbagecollection::ObjectHeaderBytes) });
        writer.emit(Mnemonic::Lea64RM, { writer.def(pointer), writer.indexed(heap.base, offset, 1) });
        writer.emit(Mnemonic::Cmp32RI8, { writer.use(objectKind), immediate(1) });
        writer.emit(Mnemonic::Cmovcc64RR,
                    { conditionOperand(ConditionCode::Above), writer.useDef(pointer), writer.use(zero) });
        zeroWhere(writer, ConditionCode::Above, reach);
        // Only an object's header is checked against the heap's bound (D12): any other kind reaches nothing.
        writer.emit(Mnemonic::Cmp64RR, { writer.use(reach), writer.use(heap.bound) });
        trapIf(writer, ConditionCode::Above, TrapCode::HeapCorrupted);
        writer.emit(Mnemonic::Cmp32RI8, { writer.use(objectKind), immediate(1) });
        isReferent = flagOf(writer, ConditionCode::BelowOrEqual);
    }
    else
    {
        // A function's row, or 0 for any other kind (slotRowOf()).
        auto const row = slotRowOf(writer, cast.reference, cast.rows, cast.spectre);
        writer.emit(Mnemonic::Lea64RM,
                    { writer.def(pointer), writer.at(row, offsetOf(FunctionDispatchField::TypeId)) });
        writer.emit(Mnemonic::Test64RR, { writer.use(row), writer.use(row) });
        writer.emit(Mnemonic::Cmovcc64RR,
                    { conditionOperand(ConditionCode::Equal), writer.useDef(pointer), writer.use(zero) });
        writer.emit(Mnemonic::Cmp32RI8,
                    { writer.use(kind), immediate(std::to_underlying(runtime::RefKind::Func)) });
        isReferent = flagOf(writer, ConditionCode::Equal);
    }
    auto const actual = writer.general();
    writer.emit(Mnemonic::Mov32RM, { writer.def(actual), writer.at(pointer) });
    // Its display entry: 16 bytes a TypeId.
    auto const displays = writer.general();
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(displays), writer.at(heap.view, offsetOf(GcHeapViewField::Displays)) });
    writer.emit(Mnemonic::Shl64RI8, { writer.useDef(actual), immediate(4) });
    auto const entry = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(entry), writer.indexed(displays, actual, 1) });
    auto const depth = writer.general();
    writer.emit(Mnemonic::Mov32RM,
                { writer.def(depth), writer.at(entry, offsetOf(DisplayEntryField::Depth)) });
    auto const ancestors = writer.general();
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(ancestors), writer.at(entry, offsetOf(DisplayEntryField::Ancestors)) });
    // The ancestor at the target's depth, where the display is that deep; its first otherwise, never past
    // its end, and the test fails on the depth alone.
    auto const at = writer.general();
    writer.emit(Mnemonic::Mov32RI, { writer.def(at), immediate(cast.depth) });
    writer.emit(Mnemonic::Cmp32RI, { writer.use(depth), immediate(cast.depth) });
    auto const result = flagOf(writer, ConditionCode::AboveOrEqual);
    zeroWhere(writer, ConditionCode::Below, at);
    auto const ancestor = writer.general();
    writer.emit(Mnemonic::Mov32RM,
                { writer.def(ancestor), writer.indexed(ancestors, at, sizeof(runtime::TypeId)) });
    writer.emit(Mnemonic::Cmp32RR, { writer.use(ancestor), writer.use(cast.target) });
    auto const matches = flagOf(writer, ConditionCode::Equal);
    writer.emit(Mnemonic::And32RR, { writer.useDef(result), writer.use(matches) });
    writer.emit(Mnemonic::And32RR, { writer.useDef(result), writer.use(isReferent) });
    if (cast.nullable == binary::Nullable::Yes)
    {
        writer.emit(Mnemonic::Test8RR, { writer.use(cast.reference), writer.use(cast.reference) });
        auto const isNull = flagOf(writer, ConditionCode::Equal);
        writer.emit(Mnemonic::Or32RR, { writer.useDef(result), writer.use(isNull) });
    }
    return result;
}

namespace
{
    /// The inline fast path of an allocation, without a branch: of @p reservation's bytes and steps where
    /// @p bytes is none (reserveObject), else of the bytes that register holds and the steps worked out from
    /// them (reserveArray). @p reservation's kind bits make the Ref word either way.
    [[nodiscard]] VirtualRegister reserve(Writer const& writer,
                                          ObjectReservation const& reservation,
                                          std::optional<VirtualRegister> bytes)
    {
        Require(reservation.bytes <= static_cast<uint64_t>(INT32_MAX)
                && reservation.steps <= static_cast<uint64_t>(INT32_MAX));
        auto const view = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(view), at(Gpr::R15, offsetOf(ExecutionStateField::GcHeap)) });
        auto const bump = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(bump), writer.at(view, offsetOf(GcHeapViewField::Bump)) });
        auto end = VirtualRegister {};
        auto needed = std::optional<VirtualRegister> {};
        if (bytes)
        {
            end = copyOf(writer, bump);
            writer.emit(Mnemonic::Add64RR, { writer.useDef(end), writer.use(*bytes) });
            // ⌈bytes / AllocationStepBytes⌉ (D5): an add and a shift right.
            static_assert(std::has_single_bit(runtime::AllocationStepBytes), "a step's bytes are a shift");
            needed = copyOf(writer, *bytes);
            writer.emit(Mnemonic::Add64RI,
                        { writer.useDef(*needed),
                          immediate(static_cast<int64_t>(runtime::AllocationStepBytes - 1)) });
            writer.emit(
                Mnemonic::Shr64RI8,
                { writer.useDef(*needed), immediate(std::countr_zero(runtime::AllocationStepBytes)) });
        }
        else
        {
            end = writer.general();
            writer.emit(Mnemonic::Lea64RM,
                        { writer.def(end), writer.at(bump, static_cast<int64_t>(reservation.bytes)) });
        }
        // Room before the limit, the steps in the countdown, no interrupt flagged: all three, or the runtime.
        writer.emit(Mnemonic::Cmp64RM,
                    { writer.use(end), writer.at(view, offsetOf(GcHeapViewField::Limit)) });
        auto const fits = flagOf(writer, ConditionCode::BelowOrEqual);
        auto const steps = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(steps), at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)) });
        if (needed)
            writer.emit(Mnemonic::Cmp64RR, { writer.use(steps), writer.use(*needed) });
        else
            writer.emit(Mnemonic::Cmp64RI,
                        { writer.use(steps), immediate(static_cast<int64_t>(reservation.steps)) });
        auto const charged = flagOf(writer, ConditionCode::AboveOrEqual);
        auto const flagAddress = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(flagAddress), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
        auto const flag = writer.general();
        writer.emit(Mnemonic::Movzx32M8, { writer.def(flag), writer.at(flagAddress) });
        writer.emit(Mnemonic::Test32RR, { writer.use(flag), writer.use(flag) });
        auto const quiet = flagOf(writer, ConditionCode::Equal);
        writer.emit(Mnemonic::And32RR, { writer.useDef(fits), writer.use(charged) });
        writer.emit(Mnemonic::And32RR, { writer.useDef(fits), writer.use(quiet) });
        // The object's word: its offset above its kind and view.
        auto const word = copyOf(writer, bump);
        writer.emit(Mnemonic::Shl64RI8,
                    { writer.useDef(word), immediate(intermediate::RefWordAddressShift) });
        writer.emit(Mnemonic::Or64RI,
                    { writer.useDef(word), immediate(static_cast<int64_t>(reservation.kindBits)) });
        auto const left = copyOf(writer, steps);
        if (needed)
            writer.emit(Mnemonic::Sub64RR, { writer.useDef(left), writer.use(*needed) });
        else
            writer.emit(Mnemonic::Sub64RI,
                        { writer.useDef(left), immediate(static_cast<int64_t>(reservation.steps)) });
        // Elsewhere the word is a null's, and the bump pointer and the countdown are stored as they were.
        writer.emit(Mnemonic::Test32RR, { writer.use(fits), writer.use(fits) });
        zeroWhere(writer, ConditionCode::Equal, word);
        writer.emit(Mnemonic::Cmovcc64RR,
                    { conditionOperand(ConditionCode::Equal), writer.useDef(end), writer.use(bump) });
        writer.emit(Mnemonic::Cmovcc64RR,
                    { conditionOperand(ConditionCode::Equal), writer.useDef(left), writer.use(steps) });
        writer.emit(Mnemonic::Mov64MR, { writer.at(view, offsetOf(GcHeapViewField::Bump)), writer.use(end) });
        writer.emit(Mnemonic::Mov64MR,
                    { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), writer.use(left) });
        return word;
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
    auto const left = copyOf(writer, lhs);
    writer.emit(Mnemonic::And64RI, { writer.useDef(left), immediate(ClearView) });
    auto const right = copyOf(writer, rhs);
    writer.emit(Mnemonic::And64RI, { writer.useDef(right), immediate(ClearView) });
    writer.emit(Mnemonic::Cmp64RR, { writer.use(left), writer.use(right) });
    return flagOf(writer, ConditionCode::Equal);
}

VirtualRegister boxI31(Writer const& writer, VirtualRegister value)
{
    constexpr auto PayloadMask = int64_t { 0x7FFF'FFFF };
    constexpr auto I31Bits = int64_t { std::to_underlying(runtime::RefKind::I31) }
                             | (int64_t { std::to_underlying(binary::AbstractHeapType::Any) }
                                << intermediate::RefWordHeapKindShift);
    auto const word = writer.general();
    writer.emit(Mnemonic::Mov32RR, { writer.def(word), writer.use(value) });
    writer.emit(Mnemonic::And32RI, { writer.useDef(word), immediate(PayloadMask) });
    writer.emit(Mnemonic::Shl64RI8, { writer.useDef(word), immediate(intermediate::RefWordAddressShift) });
    writer.emit(Mnemonic::Or64RI, { writer.useDef(word), immediate(I31Bits) });
    return word;
}

VirtualRegister unboxI31(Writer const& writer, VirtualRegister reference, intermediate::Extension extension)
{
    auto const payload = objectOffsetOf(writer, reference);
    if (extension == intermediate::Extension::Sign)
    {
        writer.emit(Mnemonic::Shl32RI8, { writer.useDef(payload), immediate(1) });
        writer.emit(Mnemonic::Sar32RI8, { writer.useDef(payload), immediate(1) });
    }
    return payload;
}

VirtualRegister convertView(Writer const& writer,
                            VirtualRegister reference,
                            binary::AbstractHeapType top,
                            binary::AbstractHeapType bottom)
{
    auto const word = copyOf(writer, reference);
    writer.emit(Mnemonic::And64RI, { writer.useDef(word), immediate(ClearView) });
    auto const view = writer.general();
    writer.emit(Mnemonic::Mov32RI,
                { writer.def(view),
                  immediate(int64_t { std::to_underlying(top) } << intermediate::RefWordHeapKindShift) });
    auto const nullView = writer.general();
    writer.emit(Mnemonic::Mov32RI,
                { writer.def(nullView),
                  immediate(int64_t { std::to_underlying(bottom) } << intermediate::RefWordHeapKindShift) });
    writer.emit(Mnemonic::Test8RR, { writer.use(reference), writer.use(reference) });
    writer.emit(Mnemonic::Cmovcc32RR,
                { conditionOperand(ConditionCode::Equal), writer.useDef(view), writer.use(nullView) });
    writer.emit(Mnemonic::Or64RR, { writer.useDef(word), writer.use(view) });
    return word;
}

} // namespace isoline::compiler::x86_64
