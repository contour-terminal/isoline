// SPDX-License-Identifier: Apache-2.0
// arm64's lowering of garbage collection (P20b Task 24), Task 23's x86-64 lowering on P6's forms: the block's
// checks of an object or an array through the store's GC heap view (runtime::GcHeapView), each against the
// active half's bound (D12), its pointer base + uxtw(offset), which the selector's checkedObject() and the
// ArrayCheck rows keep per block. The rest of the garbage-collection group is steps (StepRows.def: casts and
// array.copy's inline path since #541's L0); allocations and bulk operations are stub calls.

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
    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    /// The zero register, read or written (a comparison's discarded result).
    [[nodiscard]] MachineOperand zeroRegister(machine::OperandRole role) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(physical(GeneralRegister::Zero)),
                                          .role = role };
    }

    /// The flags of @p left compared with @p right at 64 bits: subs into the zero register.
    void compare(Writer const& writer, VirtualRegister left, VirtualRegister right)
    {
        writer.emit(Mnemonic::SubsX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(left), writer.use(right) });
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
} // namespace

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

} // namespace isoline::compiler::arm64
