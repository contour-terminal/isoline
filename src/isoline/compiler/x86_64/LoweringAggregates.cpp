// SPDX-License-Identifier: Apache-2.0
// x86-64's lowering of garbage collection (P20b Task 23): the heap's accesses through the store's GC heap
// view (runtime::GcHeapView), each checked against the active half's bound (D12); an array's index against
// its length, clamped under misspeculation; casts by a kind mask or by the supertype display of the
// referent's TypeId (D11), without a branch; and i31, ref.eq and the view conversions on the Ref word alone
// (D2). What the selector's garbage-collection group emits (Selector.cpp); allocations and bulk operations
// are stub calls there.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::x86_64
{

using machine::MachineOperand;
using machine::VirtualRegister;
using runtime::TrapCode;

namespace
{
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

    /// A 64-bit copy of @p reg.
    [[nodiscard]] VirtualRegister copyOf(Writer const& writer, VirtualRegister reg)
    {
        auto const copy = writer.general();
        writer.emit(Mnemonic::Mov64RR, { writer.def(copy), writer.use(reg) });
        return copy;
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

} // namespace isoline::compiler::x86_64
