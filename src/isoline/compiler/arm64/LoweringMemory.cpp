// SPDX-License-Identifier: Apache-2.0
// arm64's selection-time sequences of memories, tables and references (P6 Task 11): Lowering.hpp's bounds
// checks with their Spectre clamp of the final address, the guards of tables and dispatch rows, and the reads
// and writes of a table element field by field.
#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using machine::RegisterClass;
    using machine::VirtualRegister;
    using runtime::TrapCode;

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

    /// The largest value an int64_t holds, as an unsigned count.
    constexpr auto Int64Maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

    /// The trap codes whose trap names the guarded index as its subject (runtime::Trap::subject).
    constexpr auto SubjectTrapCodes =
        std::to_array({ TrapCode::UndefinedElement, TrapCode::UninitializedElement });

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

    /// The flags of @p left compared with @p right, at 64 bits: subs into the zero register.
    void compare(Writer const& writer, VirtualRegister left, VirtualRegister right)
    {
        writer.emit(Mnemonic::SubsX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(left), writer.use(right) });
    }

    /// The speculation barrier after a clamp's select: csdb under SpeculationBarrier::AfterClamp, nothing
    /// under None.
    void barrierAfterClamp(Writer const& writer, SpeculationBarrier barrier)
    {
        if (barrier == SpeculationBarrier::AfterClamp)
            writer.emit(Mnemonic::Csdb, {});
    }

    /// @p value where @p keep holds of the flags before it, 0 elsewhere (csel), then under
    /// SpeculationBarrier::AfterClamp csdb: no later instruction consumes a value speculated ahead of the
    /// select. The default is the csel alone (ruling 2026-12-12, arm64's clamp without csdb).
    [[nodiscard]] VirtualRegister clamped(Writer const& writer,
                                          VirtualRegister value,
                                          ConditionCode keep,
                                          SpeculationBarrier barrier)
    {
        auto const result = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(result),
                      writer.use(value),
                      zeroRegister(machine::OperandRole::Use),
                      conditionOperand(keep) });
        barrierAfterClamp(writer, barrier);
        return result;
    }

    /// A branch to a trap site of @p code on @p condition, naming @p subject when the code has one.
    void trapNaming(Writer const& writer, ConditionCode condition, TrapCode code, VirtualRegister subject)
    {
        if (std::ranges::find(SubjectTrapCodes, code) == SubjectTrapCodes.end())
        {
            trapIf(writer, condition, code);
            return;
        }
        writer.emitTrap(
            Pseudo::TrapIfSubject,
            { conditionOperand(condition), immediate(std::to_underlying(code)), writer.use(subject) });
    }

    /// An index of @p type as a guard reads it: an I32's low 32 bits zero-extended by a W move (orr from the
    /// zero register) unless @p highHalf says they are already, an I64 as it is.
    [[nodiscard]] VirtualRegister guardedIndex(Writer const& writer,
                                               intermediate::Type type,
                                               VirtualRegister index,
                                               IndexHighHalf highHalf)
    {
        if (type != intermediate::Type::I32 || highHalf == IndexHighHalf::Zero)
            return index;
        auto const low = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::OrrW,
                    { writer.def(low), zeroRegister(machine::OperandRole::Use), writer.use(index) });
        return low;
    }

    /// The end of a memory check, compared with its bound (`cmp end, bound; b.hi trap`), then its pointer:
    /// base + end, clamped under SpectreGuard::Enabled on ls, the trap's condition inverted.
    [[nodiscard]] std::optional<VirtualRegister> boundedPointer(Writer const& writer,
                                                                MemoryCheck const& check,
                                                                VirtualRegister end)
    {
        compare(writer, end, check.bound);
        trapIf(writer, ConditionCode::Higher, TrapCode::OutOfBoundsMemoryAccess);
        if (check.address == AddressUse::FoldedIntoUser)
            return std::nullopt;
        auto const pointer = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddX, { writer.def(pointer), writer.use(check.base), writer.use(end) });
        if (check.spectre == SpectreGuard::Disabled)
            return pointer;
        return clamped(writer, pointer, ConditionCode::LowerOrSame, check.barrier);
    }

    /// One load or store field width's forms: the field reads of loadField().
    struct FieldForms
    {
        std::size_t bytes; ///< The field's bytes.
        Mnemonic scaled;   ///< ldr* [record, #offset], the offset a multiple of bytes up to 4095 of them.
        Mnemonic registerOffset; ///< ldr* [record, xOffset].
    };

    constexpr auto FieldFormTable = std::to_array<FieldForms>({
        { .bytes = 1, .scaled = Mnemonic::LdrB, .registerOffset = Mnemonic::LdrBRegister },
        { .bytes = 2, .scaled = Mnemonic::LdrH, .registerOffset = Mnemonic::LdrHRegister },
        { .bytes = 4, .scaled = Mnemonic::LdrW, .registerOffset = Mnemonic::LdrWRegister },
        { .bytes = 8, .scaled = Mnemonic::LdrX, .registerOffset = Mnemonic::LdrXRegister },
    });

    /// The highest displacement an unscaled access (ldur, stur) encodes: its signed 9-bit immediate's.
    constexpr auto UnscaledHighest = uint64_t { 255 };

    /// How many of its units a scaled unsigned offset reaches.
    constexpr auto ScaledOffsetUnits = uint64_t { 4095 };
} // namespace

namespace
{
    /// The highest value of a word.
    constexpr auto WordOnes = uint64_t { std::numeric_limits<uint32_t>::max() };

    /// @p check's offset + size as an add immediate, unnegated; none where it encodes as none.
    [[nodiscard]] std::optional<ArithmeticImmediate> spanImmediateOf(MemoryCheck const& check) noexcept
    {
        auto const span = check.offset + check.size;
        auto const encoded = encodeArithmeticImmediate(static_cast<int64_t>(span));
        if (!encoded || encoded->sign != ImmediateSign::AsIs || span > WordOnes)
            return std::nullopt;
        return encoded;
    }

    /// Whether @p check's end is one W add of its index: its span encodes, and the index's bound keeps the
    /// sum below 2^32. The span is tested against 2^32 − 1 before it is subtracted from it, which an
    /// encodable span alone (at most 0xFFF000) would leave to the immediate's range.
    [[nodiscard]] bool endIsAWordAdd(MemoryCheck const& check) noexcept
    {
        return spanImmediateOf(check) && check.indexMaximum <= WordOnes - (check.offset + check.size);
    }
} // namespace

bool takesAWidenedIndex(MemoryCheck const& check) noexcept
{
    return spanImmediateOf(check) && !endIsAWordAdd(check);
}

namespace
{
    /// An index-clamped checkMemory32 (indexClampsOf()): the pointer base + uxtw(index), formed beside
    /// `cmp limit, wIndex, uxtw` (limit − uxtw(index), limit = bound − size) rather than after it; the trap
    /// taken on a borrow (lo: the index past the limit); then under SpectreGuard::Enabled the pointer clamped
    /// to the base by `csel …, base, hs`, which reads the memory's first size bytes, its minimum holding
    /// them. The pointer's bias is 0, and its load waits on the compare and the add side by side, then one
    /// csel.
    [[nodiscard]] VirtualRegister indexClampedPointer(Writer const& writer, MemoryCheck const& check)
    {
        Require(check.limit.has_value());
        auto const index =
            check.widenedIndex
                ? *check.widenedIndex
                : guardedIndex(writer, intermediate::Type::I32, check.index, IndexHighHalf::Unknown);
        auto const pointer = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddX, { writer.def(pointer), writer.use(check.base), writer.use(index) });
        writer.emit(Mnemonic::SubsX,
                    { zeroRegister(machine::OperandRole::Def), writer.use(*check.limit), writer.use(index) });
        trapIf(writer, ConditionCode::CarryClear, TrapCode::OutOfBoundsMemoryAccess);
        if (check.spectre == SpectreGuard::Disabled)
            return pointer;
        auto const clamped = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::CselX,
                    { writer.def(clamped),
                      writer.use(pointer),
                      writer.use(check.base),
                      conditionOperand(ConditionCode::CarrySet) });
        barrierAfterClamp(writer, check.barrier);
        return clamped;
    }
} // namespace

std::optional<VirtualRegister> checkMemory32(Writer const& writer, MemoryCheck const& check)
{
    if (indexClampsOf(check.clamp, check.offset, check.address))
        return indexClampedPointer(writer, check);
    // An I32 index is its low 32 bits, zero-extended (uxtw), whatever its register's high half holds; the end
    // stays below 2^33 + 8 and never wraps (offset < 2^32, size ≤ 8). A W add reads those bits alone too, and
    // writes the high half 0: where the index's bound keeps the sum below 2^32 it is the same end, without
    // the reach in a register of its own. A widened index (a W move's, the high half 0) is those bits
    // zero-extended already: an X add of the span is the same end too.
    auto const span = check.offset + check.size;
    auto const end = writer.create(RegisterClass::General);
    auto const addImmediate = [&](Mnemonic form, VirtualRegister index, ArithmeticImmediate const& encoded) {
        writer.emit(form,
                    { writer.def(end),
                      writer.use(index),
                      immediate(encoded.immediate12),
                      immediate(encoded.shift == ImmediateShift::Lsl12 ? 1 : 0) });
        return boundedPointer(writer, check, end);
    };
    if (endIsAWordAdd(check))
        return addImmediate(Mnemonic::AddImmediateW, check.index, *spanImmediateOf(check));
    // Otherwise of the index zero-extended by a W move (the check's shared widening, or one of its own): a
    // plain add, never an extended-register one, which takes two cycles on the access's path on Apple's cores
    // (an add of xIndex, uxtw cost wide-bignum-mul 7 %).
    auto const widened =
        check.widenedIndex
            ? *check.widenedIndex
            : guardedIndex(writer, intermediate::Type::I32, check.index, IndexHighHalf::Unknown);
    if (auto const encoded = spanImmediateOf(check))
        return addImmediate(Mnemonic::AddImmediateX, widened, *encoded);
    writer.emit(Mnemonic::AddX,
                { writer.def(end), writer.use(constantOf(writer, span)), writer.use(widened) });
    return boundedPointer(writer, check, end);
}

std::optional<VirtualRegister> checkMemory64(Writer const& writer, MemoryCheck const& check)
{
    // An offset + size past 2^64 − 1 (which translation makes an unconditional trap) saturates: every index
    // then carries or ends at all ones, past every bound.
    auto const reach = intermediate::staticEndOverflows(check.offset, check.size) ? ~uint64_t { 0 }
                                                                                  : check.offset + check.size;
    auto const sum = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AddsX,
                { writer.def(sum), writer.use(check.index), writer.use(constantOf(writer, reach)) });
    // A carry out of the sum means an end past 2^64 − 1: all ones (csinv of the zero register), which the one
    // compare finds past every bound, so that no wrapped end reaches the pointer under misspeculation.
    auto const end = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::CsinvX,
                { writer.def(end),
                  writer.use(sum),
                  zeroRegister(machine::OperandRole::Use),
                  conditionOperand(ConditionCode::CarryClear) });
    return boundedPointer(writer, check, end);
}

VirtualRegister guardAddress(Writer const& writer,
                             VirtualRegister pointer,
                             uint64_t offset,
                             SpectreGuard spectre,
                             SpeculationBarrier barrier)
{
    auto const moved = addConstant(writer, pointer, offset);
    if (spectre == SpectreGuard::Disabled)
        return moved;
    // A clamped pointer stays 0: the offset is added past the dominating check's clamp, so it is clamped
    // again.
    writer.emit(Mnemonic::SubsImmediateX,
                { zeroRegister(machine::OperandRole::Def), writer.use(pointer), immediate(0), immediate(0) });
    return clamped(writer, moved, ConditionCode::NotEqual, barrier);
}

IndexedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check)
{
    // bound − uxtw(index): the trap is taken where the bound is at most the index (ls), a bound of 2^32 bytes
    // included, which no W compare could hold.
    writer.emit(Mnemonic::SubsExtendedX,
                { zeroRegister(machine::OperandRole::Def),
                  writer.use(check.bound),
                  writer.use(check.index),
                  immediate(UnsignedExtendWord) });
    trapIf(writer, ConditionCode::LowerOrSame, TrapCode::OutOfBoundsMemoryAccess);
    if (check.spectre == SpectreGuard::Disabled)
        return IndexedAddress { .base = check.base, .index = check.index, .offset = check.offset };
    // The index is clamped, not the address: a W csel of its own, which zero-extends it, then csdb under
    // SpeculationBarrier::AfterClamp. A misspeculated access reads base + offset, which the guard holds.
    auto const index = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::CselW,
                { writer.def(index),
                  writer.use(check.index),
                  zeroRegister(machine::OperandRole::Use),
                  conditionOperand(ConditionCode::Higher) });
    barrierAfterClamp(writer, check.barrier);
    return IndexedAddress { .base = check.base, .index = index, .offset = check.offset };
}

IndexedAddress clampAddress32(IndexedAddress const& dominating,
                              VirtualRegister base,
                              uint64_t offset) noexcept
{
    return IndexedAddress { .base = base, .index = dominating.index, .offset = offset };
}

IndexedAddress unguardedAddress32(VirtualRegister base, VirtualRegister index, uint64_t offset) noexcept
{
    return IndexedAddress { .base = base, .index = index, .offset = offset };
}

IndexedOperand indexedAccess(Writer const& writer,
                             IndexedAddress const& address,
                             uint32_t memory,
                             uint8_t size)
{
    auto access = IndexedOperand { .operand = {}, .form = AccessForm::RegisterOffset };
    if (address.offset == 0)
    {
        access.operand = std::get<machine::MemoryOperand>(writer.indexed(address.base, address.index, 1));
        access.operand.extension = machine::IndexExtension::ZeroExtend32;
    }
    else
    {
        auto sum = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddExtendedX,
                    { writer.def(sum),
                      writer.use(address.base),
                      writer.use(address.index),
                      immediate(UnsignedExtendWord) });
        auto displacement = static_cast<int64_t>(address.offset);
        access.form = AccessForm::Unscaled;
        if (address.offset > UnscaledHighest)
        {
            if (address.offset % size == 0 && address.offset / size <= ScaledOffsetUnits)
                access.form = AccessForm::Scaled;
            else
            {
                sum = addConstant(writer, sum, address.offset);
                displacement = 0;
            }
        }
        access.operand = std::get<machine::MemoryOperand>(writer.at(sum, displacement));
    }
    access.operand.faultMode = FaultMode::MayFault;
    access.operand.memory = memory;
    access.operand.countdown = writer.trapCountdownName();
    return access;
}

VirtualRegister inBoundsAddress(Writer const& writer, VirtualRegister base, uint64_t offset)
{
    if (offset == 0)
        return base;
    return addConstant(writer, base, offset);
}

VirtualRegister addConstant(Writer const& writer, VirtualRegister value, uint64_t constant)
{
    auto const result = writer.create(RegisterClass::General);
    auto const encoded =
        constant <= Int64Maximum ? encodeArithmeticImmediate(static_cast<int64_t>(constant)) : std::nullopt;
    if (encoded && encoded->sign == ImmediateSign::AsIs)
    {
        writer.emit(Mnemonic::AddImmediateX,
                    { writer.def(result),
                      writer.use(value),
                      immediate(encoded->immediate12),
                      immediate(encoded->shift == ImmediateShift::Lsl12 ? 1 : 0) });
        return result;
    }
    writer.emit(Mnemonic::AddX,
                { writer.def(result), writer.use(value), writer.use(constantOf(writer, constant)) });
    return result;
}

LoadForm const& loadFormOf(intermediate::Type type, uint8_t size, intermediate::Extension extension) noexcept
{
    auto const form = std::ranges::find_if(LoadFormTable, [&](LoadForm const& candidate) {
        return candidate.type == type && candidate.size == size && candidate.extension == extension;
    });
    ISOLINE_INVARIANT(form != LoadFormTable.end());
    return *form;
}

StoreForm const& storeFormOf(intermediate::Type type, uint8_t size) noexcept
{
    auto const form = std::ranges::find_if(StoreFormTable, [&](StoreForm const& candidate) {
        return candidate.type == type && candidate.size == size;
    });
    ISOLINE_INVARIANT(form != StoreFormTable.end());
    return *form;
}

VirtualRegister loadField(Writer const& writer, VirtualRegister record, uint64_t offset, std::size_t bytes)
{
    auto const forms = std::ranges::find_if(
        FieldFormTable, [&](FieldForms const& candidate) { return candidate.bytes == bytes; });
    Require(forms != FieldFormTable.end());
    auto const value = writer.create(RegisterClass::General);
    if (offset % bytes == 0 && offset / bytes <= ScaledOffsetUnits)
    {
        writer.emit(forms->scaled, { writer.def(value), writer.at(record, static_cast<int64_t>(offset)) });
        return value;
    }
    writer.emit(forms->registerOffset,
                { writer.def(value), writer.indexed(record, constantOf(writer, offset), 1) });
    return value;
}

VirtualRegister checkTable(Writer const& writer, TableCheck const& check)
{
    static_assert(std::has_single_bit(RefBytes), "a table element is addressed by a shift");
    auto const index = guardedIndex(writer, check.indexType, check.index, check.indexHighHalf);
    compare(writer, index, check.size);
    trapNaming(writer, ConditionCode::CarrySet, check.code, index);
    auto const pointer = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::AddShiftedX,
                { writer.def(pointer),
                  writer.use(check.data),
                  writer.use(index),
                  immediate(0),
                  immediate(std::countr_zero(RefBytes)) });
    if (check.spectre == SpectreGuard::Disabled)
        return pointer;
    return clamped(writer, pointer, ConditionCode::CarryClear, check.barrier);
}

VirtualRegister dispatchRowOf(Writer const& writer, VirtualRegister view, VirtualRegister address)
{
    static_assert(std::has_single_bit(runtime::DispatchChunkRows));
    constexpr auto ChunkShift = std::countr_zero(runtime::DispatchChunkRows);
    auto const chunks = loadField(
        writer, view, layoutOf(DispatchViewField::Chunks).offset, layoutOf(DispatchViewField::Chunks).size);
    // lsr #k is ubfm #k, #63.
    auto const chunk = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(chunk), writer.use(address), immediate(ChunkShift), immediate(63) });
    auto const rows = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdrXRegister, { writer.def(rows), writer.indexed(chunks, chunk, 8) });
    // The row within the chunk, times the row's size, plus the chunk's rows.
    auto const within = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(within), writer.use(address), immediate(0), immediate(ChunkShift - 1) });
    auto const size = constantOf(writer, sizeof(runtime::FunctionDispatch));
    auto const pointer = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::MaddX,
                { writer.def(pointer), writer.use(within), writer.use(size), writer.use(rows) });
    return pointer;
}

namespace
{
    /// The dispatch row of @p address under SpectreGuard::Enabled: the flags hold the compare of @p address
    /// with @p rows, and an address at or past the rows selects row 0 of chunk 0 and returns 0 for its
    /// pointer (checkDispatch's and checkFunctionReference's selects).
    /// @param writer Where the instructions go.
    /// @param view The dispatch view.
    /// @param address The reference's address.
    /// @param rows The view's row count.
    /// @param barrier Whether each select is followed by csdb.
    /// @return The row's pointer, or 0.
    [[nodiscard]] VirtualRegister clampedDispatchRowOf(Writer const& writer,
                                                       VirtualRegister view,
                                                       VirtualRegister address,
                                                       VirtualRegister rows,
                                                       SpeculationBarrier barrier)
    {
        auto const pointer =
            dispatchRowOf(writer, view, clamped(writer, address, ConditionCode::CarryClear, barrier));
        // The compare is repeated for the second select rather than trusted across the chunk walk.
        compare(writer, address, rows);
        return clamped(writer, pointer, ConditionCode::CarryClear, barrier);
    }
} // namespace

VirtualRegister checkDispatch(Writer const& writer, DispatchCheck const& check)
{
    auto const rows = loadField(
        writer, check.view, layoutOf(DispatchViewField::Rows).offset, layoutOf(DispatchViewField::Rows).size);
    auto const address = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(address),
                  writer.use(check.reference),
                  immediate(intermediate::RefWordAddressShift),
                  immediate(63) });
    auto const subject = guardedIndex(writer, check.indexType, check.index, check.indexHighHalf);
    compare(writer, address, rows);
    trapNaming(writer, ConditionCode::CarrySet, check.code, subject);
    if (check.spectre == SpectreGuard::Disabled)
        return dispatchRowOf(writer, check.view, address);
    // Misspeculated past the trap, the chunk is loaded for address 0, and the row's address is 0.
    return clampedDispatchRowOf(writer, check.view, address, rows, check.barrier);
}

VirtualRegister checkFunctionReference(Writer const& writer, FunctionReferenceCheck const& check)
{
    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
    writer.emit(Mnemonic::AndsImmediateX,
                { zeroRegister(machine::OperandRole::Def), writer.use(check.reference), immediate(0xFF) });
    trapIf(writer, ConditionCode::Equal, check.code);
    auto const address = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(address),
                  writer.use(check.reference),
                  immediate(intermediate::RefWordAddressShift),
                  immediate(63) });
    if (check.spectre == SpectreGuard::Disabled)
        return dispatchRowOf(writer, check.view, address);
    // checkDispatch's selects without its trap: an address past the rows loads the chunk of address 0, and
    // its row's address is 0.
    auto const rows = loadField(
        writer, check.view, layoutOf(DispatchViewField::Rows).offset, layoutOf(DispatchViewField::Rows).size);
    compare(writer, address, rows);
    return clampedDispatchRowOf(writer, check.view, address, rows, check.barrier);
}

VirtualRegister dispatchAddressOf(Writer const& writer,
                                  VirtualRegister row,
                                  VirtualRegister reference,
                                  SpectreGuard spectre,
                                  SpeculationBarrier barrier)
{
    auto const address = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UbfmX,
                { writer.def(address),
                  writer.use(reference),
                  immediate(intermediate::RefWordAddressShift),
                  immediate(63) });
    if (spectre == SpectreGuard::Disabled)
        return address;
    // A real row never lies at address 0.
    writer.emit(Mnemonic::SubsImmediateX,
                { zeroRegister(machine::OperandRole::Def), writer.use(row), immediate(0), immediate(0) });
    return clamped(writer, address, ConditionCode::NotEqual, barrier);
}

VirtualRegister loadRef(Writer const& writer, VirtualRegister pointer, RefOffsets const& offsets)
{
    auto const kind = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdurB, { writer.def(kind), writer.at(pointer, offsets.kind) });
    auto const heap = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdurB, { writer.def(heap), writer.at(pointer, offsets.heapKind) });
    auto const kinds = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::OrrShiftedW,
                { writer.def(kinds),
                  writer.use(kind),
                  writer.use(heap),
                  immediate(0),
                  immediate(intermediate::RefWordHeapKindShift) });
    auto const address = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::LdurW, { writer.def(address), writer.at(pointer, offsets.address) });
    auto const word = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::OrrShiftedX,
                { writer.def(word),
                  writer.use(kinds),
                  writer.use(address),
                  immediate(0),
                  immediate(intermediate::RefWordAddressShift) });
    return word;
}

void storeRef(Writer const& writer, VirtualRegister pointer, VirtualRegister word, RefOffsets const& offsets)
{
    // lsr #n is ubfm #n, #63; a byte store writes the register's low byte.
    auto const shifted = [&](uint32_t shift) {
        auto const result = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::UbfmX,
                    { writer.def(result), writer.use(word), immediate(shift), immediate(63) });
        return result;
    };
    writer.emit(Mnemonic::SturB, { writer.use(word), writer.at(pointer, offsets.kind) });
    writer.emit(
        Mnemonic::SturB,
        { writer.use(shifted(intermediate::RefWordHeapKindShift)), writer.at(pointer, offsets.heapKind) });
    writer.emit(Mnemonic::SturW,
                { zeroRegister(machine::OperandRole::Use), writer.at(pointer, offsets.heapTypeIndex) });
    writer.emit(
        Mnemonic::SturW,
        { writer.use(shifted(intermediate::RefWordAddressShift)), writer.at(pointer, offsets.address) });
}

} // namespace isoline::compiler::arm64
