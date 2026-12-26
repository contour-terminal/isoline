// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Lowering.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <ranges>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/HostAdapterTable.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/registerallocation/ParallelMoves.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>

namespace isoline::compiler::x86_64
{

using intermediate::Type;
using machine::CodeLabel;
using machine::ConventionRow;
using machine::MachineOperand;
using machine::OperandRole;
using machine::PhysicalRegister;
using machine::RegisterClass;
using machine::RegisterName;
using machine::RegisterOperand;
using machine::VirtualRegister;
using runtime::TrapCode;

namespace
{
    /// Which register files a call's argument positions cover.
    enum class ArgumentFiles : uint8_t
    {
        General,         ///< General only: a stub, whose operands and results are all words.
        GeneralAndFloat, ///< General, then Float: a Wasm call, its arguments and its results.
    };

    constexpr auto Int32Maximum = uint64_t { std::numeric_limits<int32_t>::max() };

    /// The 32- or 64-bit form, by @p width.
    [[nodiscard]] constexpr Mnemonic pick(IntegerWidth width, Mnemonic bits32, Mnemonic bits64) noexcept
    {
        return width == IntegerWidth::Bits32 ? bits32 : bits64;
    }

    /// The ss or sd form, by @p width.
    [[nodiscard]] constexpr Mnemonic pick(FloatWidth width, Mnemonic single, Mnemonic doubled) noexcept
    {
        return width == FloatWidth::Single ? single : doubled;
    }

    /// The integer width of a float's bits.
    [[nodiscard]] constexpr IntegerWidth bitsOf(FloatWidth width) noexcept
    {
        return width == FloatWidth::Single ? IntegerWidth::Bits32 : IntegerWidth::Bits64;
    }

    /// The bits of @p value as a float of @p width (every value used is exact in both).
    [[nodiscard]] uint64_t floatBits(FloatWidth width, double value) noexcept
    {
        if (width == FloatWidth::Single)
            return std::bit_cast<uint32_t>(static_cast<float>(value));
        return std::bit_cast<uint64_t>(value);
    }

    /// The byte offset of @p field, as a displacement.
    template <typename Field>
    [[nodiscard]] constexpr int64_t offsetOf(Field field) noexcept
    {
        return static_cast<int64_t>(layoutOf(field).offset);
    }

    /// A physical register operand of @p role.
    [[nodiscard]] constexpr MachineOperand physicalAs(PhysicalRegister reg, OperandRole role) noexcept
    {
        return RegisterOperand { .name = RegisterName::of(reg), .role = role };
    }

    /// The physical register of @p operand (Require: a register operand).
    [[nodiscard]] PhysicalRegister registerOf(MachineOperand const& operand) noexcept
    {
        auto const* reg = std::get_if<RegisterOperand>(&operand);
        ISOLINE_INVARIANT(reg != nullptr && reg->name.kind == machine::RegisterKind::Physical);
        return reg->name.physicalRegister();
    }

    /// @p operand's Immediate (Require: one).
    [[nodiscard]] int64_t immediateOf(MachineOperand const& operand) noexcept
    {
        auto const* value = std::get_if<machine::Immediate>(&operand);
        ISOLINE_INVARIANT(value != nullptr);
        return value->value;
    }

    /// The register operand of physical @p reg.
    [[nodiscard]] constexpr MachineOperand operandOf(PhysicalRegister reg) noexcept
    {
        return physicalAs(reg, OperandRole::Use);
    }

    /// A copy of @p a in a new General register: mov r32 (zero-extending) or mov r64.
    VirtualRegister copyInteger(Writer const& writer, IntegerWidth width, VirtualRegister a)
    {
        auto const copy = writer.general();
        writer.emit(pick(width, Mnemonic::Mov32RR, Mnemonic::Mov64RR), { writer.def(copy), writer.use(a) });
        return copy;
    }

    /// @p a with its high half zero, to be read only: @p a itself when the block last wrote it with a 32-bit
    /// form, or the row of the value it holds did in any block (Writer::highHalfOf()), else the block's
    /// zero-extending copy of it (Writer::zeroExtensionOf()), made here the first time.
    VirtualRegister zeroExtended(Writer const& writer, VirtualRegister a)
    {
        if (writer.highHalfOf(a) == HighHalf::Zero)
            return a;
        if (auto const copy = writer.zeroExtensionOf(a))
            return *copy;
        auto const copy = copyInteger(writer, IntegerWidth::Bits32, a);
        writer.zeroExtendedInto(a, copy);
        return copy;
    }

    /// A copy of @p a in a new Float register.
    VirtualRegister copyFloat(Writer const& writer, VirtualRegister a)
    {
        auto const copy = writer.vector();
        writer.emit(Mnemonic::MovapsRR, { writer.def(copy), writer.use(a) });
        return copy;
    }

    /// The bits of float @p a in a new General register.
    VirtualRegister bitsInGeneral(Writer const& writer, FloatWidth width, VirtualRegister a)
    {
        auto const bits = writer.general();
        writer.emit(pick(width, Mnemonic::MovdRX, Mnemonic::MovqRX), { writer.def(bits), writer.use(a) });
        return bits;
    }

    /// A float of the bits in General @p bits, in a new Float register.
    VirtualRegister bitsInFloat(Writer const& writer, FloatWidth width, VirtualRegister bits)
    {
        auto const value = writer.vector();
        writer.emit(pick(width, Mnemonic::MovdXR, Mnemonic::MovqXR), { writer.def(value), writer.use(bits) });
        return value;
    }

    /// ucomiss/ucomisd @p a, @p b.
    void compareFloats(Writer const& writer, FloatWidth width, VirtualRegister a, VirtualRegister b)
    {
        writer.emit(pick(width, Mnemonic::UcomissRR, Mnemonic::UcomisdRR), { writer.use(a), writer.use(b) });
    }

    /// cmovcc @p into, @p from at @p width: @p into becomes @p from where @p condition holds.
    void conditionalMove(Writer const& writer,
                         IntegerWidth width,
                         ConditionCode condition,
                         VirtualRegister into,
                         VirtualRegister from)
    {
        writer.emit(pick(width, Mnemonic::Cmovcc32RR, Mnemonic::Cmovcc64RR),
                    { conditionOperand(condition), writer.useDef(into), writer.use(from) });
    }

    /// cmovcc @p into, 0 at 64 bits: @p into becomes 0 where @p condition holds, the 0 read from the
    /// function's constant (Writer::clampZero()). A Spectre clamp's select.
    void clampToZero(Writer const& writer, ConditionCode condition, VirtualRegister into)
    {
        writer.emit(
            Mnemonic::Cmovcc64RM,
            { conditionOperand(condition), writer.useDef(into), MachineOperand { writer.clampZero() } });
    }

    /// A branch to a trap site of @p code on @p condition.
    void trapIf(Writer const& writer, ConditionCode condition, TrapCode code)
    {
        writer.emitTrap(
            Pseudo::TrapIf,
            { conditionOperand(condition), immediate(static_cast<int64_t>(std::to_underlying(code))) });
    }

    /// @p target += @p value at 64 bits: an imm32 add, or mov imm64 and add.
    void addConstant(Writer const& writer, VirtualRegister target, uint64_t value)
    {
        if (value <= Int32Maximum)
        {
            writer.emit(Mnemonic::Add64RI, { writer.useDef(target), immediate(static_cast<int64_t>(value)) });
            return;
        }
        auto const constant = materializeInteger(writer, IntegerWidth::Bits64, value);
        writer.emit(Mnemonic::Add64RR, { writer.useDef(target), writer.use(constant) });
    }

    /// @p base + @p index + @p offset in a new register: one lea when the offset fits a displacement, else
    /// mov, add and an imm64 add.
    VirtualRegister effectiveAddress(Writer const& writer,
                                     VirtualRegister base,
                                     std::optional<VirtualRegister> index,
                                     uint64_t offset)
    {
        auto const address = writer.general();
        if (offset <= Int32Maximum)
        {
            auto const operand = index ? writer.indexed(base, *index, 1, static_cast<int64_t>(offset))
                                       : writer.at(base, static_cast<int64_t>(offset));
            writer.emit(Mnemonic::Lea64RM, { writer.def(address), operand });
            return address;
        }
        writer.emit(Mnemonic::Mov64RR, { writer.def(address), writer.use(base) });
        if (index)
            writer.emit(Mnemonic::Add64RR, { writer.useDef(address), writer.use(*index) });
        addConstant(writer, address, offset);
        return address;
    }
} // namespace

// --- Writer -----------------------------------------------------------------------------------------------

Type typeOf(binary::ValueType const& type) noexcept
{
    switch (type.kind)
    {
        case binary::ValueKind::I32: return Type::I32;
        case binary::ValueKind::I64: return Type::I64;
        case binary::ValueKind::F32: return Type::F32;
        case binary::ValueKind::F64: return Type::F64;
        case binary::ValueKind::Ref: return Type::Ref;
        case binary::ValueKind::V128: return Type::V128;
    }
    ISOLINE_INVARIANT(false); // uncovered(value-kind-without-case)
    return Type::I64;         // uncovered(value-kind-without-case)
}

VirtualRegister Writer::general() const
{
    return _function->createVirtualRegister(RegisterClass::General);
}

VirtualRegister Writer::vector() const
{
    return _function->createVirtualRegister(RegisterClass::Float);
}

VirtualRegister Writer::wide() const
{
    return _function->createVirtualRegister(RegisterClass::Float, machine::ValueWidth::Vector);
}

VirtualRegister Writer::create(Type type) const
{
    return _function->createVirtualRegister(machine::registerClassOf(type), machine::valueWidthOf(type));
}

MachineOperand Writer::use(VirtualRegister reg) const
{
    return RegisterOperand { .name = _function->name(reg), .role = OperandRole::Use };
}

MachineOperand Writer::def(VirtualRegister reg) const
{
    return RegisterOperand { .name = _function->name(reg), .role = OperandRole::Def };
}

MachineOperand Writer::useDef(VirtualRegister reg) const
{
    return RegisterOperand { .name = _function->name(reg), .role = OperandRole::UseDef };
}

MachineOperand Writer::early(VirtualRegister reg) const
{
    return RegisterOperand { .name = _function->name(reg), .role = OperandRole::Early };
}

MachineOperand Writer::at(VirtualRegister base, int64_t displacement) const
{
    return machine::MemoryOperand { .base = _function->name(base), .displacement = displacement };
}

MachineOperand Writer::indexed(VirtualRegister base,
                               VirtualRegister index,
                               uint8_t scale,
                               int64_t displacement) const
{
    return machine::MemoryOperand { .base = _function->name(base),
                                    .index = _function->name(index),
                                    .scale = scale,
                                    .displacement = displacement };
}

MachineOperand Writer::scaled(VirtualRegister index, uint8_t scale) const
{
    return machine::MemoryOperand { .index = _function->name(index), .scale = scale };
}

void RecentZeroExtensions::wrote(VirtualRegister reg, HighHalf high) noexcept
{
    for (auto& entry: _copies)
        if (entry && (entry->source == reg || entry->copy == reg))
            entry.reset();
    auto const known = std::ranges::find(_zero, std::optional { reg });
    if (high == HighHalf::Zero)
    {
        if (known != _zero.end())
            return;
        _zero[_next] = reg;
        _next = (_next + 1) % Capacity;
    }
    else if (known != _zero.end())
        known->reset();
}

void RecentZeroExtensions::copied(VirtualRegister source, VirtualRegister copy) noexcept
{
    _copies[_nextCopy] = Copy { .source = source, .copy = copy };
    _nextCopy = (_nextCopy + 1) % Capacity;
}

std::optional<VirtualRegister> RecentZeroExtensions::copyOf(VirtualRegister source) const noexcept
{
    for (auto const& entry: _copies)
        if (entry && entry->source == source)
            return entry->copy;
    return std::nullopt;
}

HighHalf RecentZeroExtensions::highHalfOf(VirtualRegister reg) const noexcept
{
    return std::ranges::contains(_zero, std::optional { reg }) ? HighHalf::Zero : HighHalf::Unknown;
}

void RecentZeroExtensions::clear() noexcept
{
    _zero.fill(std::nullopt);
    _next = 0;
    _copies.fill(std::nullopt);
    _nextCopy = 0;
}

void Writer::noteWrites(std::span<MachineOperand const> operands, std::span<OperandSlot const> slots) const
{
    for (auto const [position, operand]: core::views::enumerate(operands))
    {
        auto const* reg = std::get_if<machine::RegisterOperand>(&operand);
        if (reg == nullptr || reg->role == machine::OperandRole::Use
            || reg->name.kind != machine::RegisterKind::Virtual)
            continue;
        auto const index = static_cast<std::size_t>(position);
        auto const zeroExtends = index < slots.size() && slots[index].kind == OperandKind::General32;
        auto const written = reg->name.virtualRegister();
        _highHalves.wrote(written, zeroExtends ? HighHalf::Zero : HighHalf::Unknown);
        // A value's register is written by its defining row alone; should another write it whole, it no
        // longer holds what zeroThroughout() recorded.
        if (auto const at = std::to_underlying(written); !zeroExtends && at < _zeroThroughout.size())
            _zeroThroughout[at] = HighHalf::Unknown; // uncovered(value-written-once)
    }
}

std::optional<Mnemonic> wholeCopyOf(Mnemonic mnemonic) noexcept
{
    auto const widening = std::ranges::find(WideningCopies, mnemonic, &WideningCopy::narrow);
    return widening != WideningCopies.end() ? std::optional { widening->whole } : std::nullopt;
}

namespace
{
    /// The virtual register @p operand reads, if it is one.
    [[nodiscard]] std::optional<VirtualRegister> virtualUseOf(MachineOperand const& operand) noexcept
    {
        if (!std::holds_alternative<machine::RegisterOperand>(operand))
            return std::nullopt; // uncovered(widened-copy-of-a-non-register)
        auto const& reg = std::get<machine::RegisterOperand>(operand);
        if (reg.role != machine::OperandRole::Use || reg.name.kind != machine::RegisterKind::Virtual)
            return std::nullopt;
        return reg.name.virtualRegister();
    }
} // namespace

void Writer::emit(Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) const
{
    emit(mnemonic, std::span { operands.begin(), operands.size() });
}

void Writer::emit(Mnemonic mnemonic, std::span<MachineOperand const> operands) const
{
    Require(operands.size() == constraintsOf(mnemonic).size());
    auto const written = operands;
    // A zero-extending copy of a register whose high half is Zero copies it whole, and keeps it Zero.
    auto const whole = wholeCopyOf(mnemonic);
    auto const source = whole ? virtualUseOf(written[1]) : std::nullopt;
    if (source && highHalfOf(*source) == HighHalf::Zero)
    {
        std::ignore = _function->append(_block, opcodeOf(*whole), written);
        noteWrites(written, encodingRow(mnemonic).slots);
        return;
    }
    std::ignore = _function->append(_block, opcodeOf(mnemonic), written);
    noteWrites(written, encodingRow(mnemonic).slots);
}

void Writer::emit(Mnemonic mnemonic,
                  std::span<MachineOperand const> operands,
                  EvexOptions const& options) const
{
    Require(operands.size() == constraintsOf(mnemonic).size());
    std::ignore = _function->append(_block, opcodeOf(mnemonic), operands, packedOf(options));
    noteWrites(operands, encodingRow(mnemonic).slots);
}

uint32_t Writer::append(Pseudo pseudo, std::span<MachineOperand const> operands) const
{
    auto const index = _function->append(_block, opcodeOf(pseudo), operands);
    noteWrites(operands, {});
    return index;
}

void Writer::emit(Pseudo pseudo, std::span<MachineOperand const> operands) const
{
    std::ignore = append(pseudo, operands);
}

void Writer::emit(Pseudo pseudo, std::initializer_list<MachineOperand> operands) const
{
    emit(pseudo, std::span { operands.begin(), operands.size() });
}

VirtualRegister Writer::boundLess(VirtualRegister bound, uint64_t size) const
{
    auto const found = std::ranges::find_if(_boundsLess, [&](std::optional<BoundLess> const& entry) {
        return entry && entry->bound == bound && entry->size == size;
    });
    if (found != _boundsLess.end())
        return (*found)->reg;
    // An access is at most 8 bytes wide (16 with SIMD): its size is a displacement.
    Require(size <= Int32Maximum);
    auto const reg = general();
    emit(Mnemonic::Lea64RM, { def(reg), at(bound, -static_cast<int64_t>(size)) });
    _boundsLess[_nextBoundLess] = BoundLess { .bound = bound, .size = size, .reg = reg };
    _nextBoundLess = (_nextBoundLess + 1) % BoundsLessCapacity;
    return reg;
}

machine::ConstantOperand Writer::clampZero() const
{
    if (!_clampZero)
        _clampZero = _function->addConstant(0);
    return *_clampZero;
}

void Writer::emitTrap(Pseudo pseudo, std::initializer_list<MachineOperand> operands) const
{
    Require(pseudo == Pseudo::Trap || pseudo == Pseudo::TrapIf || pseudo == Pseudo::TrapIfSubject);
    if (!_trapCountdown)
    {
        emit(pseudo, operands);
        return;
    }
    auto withCountdown = std::array<MachineOperand, 4> {};
    Require(operands.size() < withCountdown.size());
    std::ranges::copy(operands, withCountdown.begin());
    withCountdown[operands.size()] = use(*_trapCountdown);
    emit(pseudo, std::span { withCountdown }.first(operands.size() + 1));
}

// --- Selection-time sequences -----------------------------------------------------------------------------

VirtualRegister materializeInteger(Writer const& writer, IntegerWidth width, uint64_t value)
{
    auto const reg = writer.general();
    auto const bits = width == IntegerWidth::Bits32 ? value & std::numeric_limits<uint32_t>::max() : value;
    // The register holds bits from here on, which the allocator may emit again rather than spill.
    writer.function().noteRegisterConstant(reg, bits);
    if (bits <= std::numeric_limits<uint32_t>::max())
        writer.emit(Mnemonic::Mov32RI, { writer.def(reg), immediate(static_cast<int64_t>(bits)) });
    else if (auto const signedValue = static_cast<int64_t>(value);
             signedValue >= std::numeric_limits<int32_t>::min() && signedValue < 0)
        writer.emit(Mnemonic::Mov64RI32, { writer.def(reg), immediate(signedValue) });
    else
        writer.emit(Mnemonic::Mov64RI, { writer.def(reg), immediate(static_cast<int64_t>(value)) });
    return reg;
}

VirtualRegister materializeFloat(Writer const& writer, FloatWidth width, uint64_t bits)
{
    return bitsInFloat(writer, width, materializeInteger(writer, bitsOf(width), bits));
}

namespace
{
    /// floatMin() and floatMax(): @p minMax both ways, combined by @p combine, a + b on unordered.
    VirtualRegister minOrMax(Writer const& writer,
                             FloatWidth width,
                             Mnemonic minMax,
                             Mnemonic combine,
                             VirtualRegister a,
                             VirtualRegister b)
    {
        auto const first = copyFloat(writer, a);
        writer.emit(minMax, { writer.useDef(first), writer.use(b) });
        auto const second = copyFloat(writer, b);
        writer.emit(minMax, { writer.useDef(second), writer.use(a) });
        writer.emit(combine, { writer.useDef(first), writer.use(second) });
        auto const sum = copyFloat(writer, a);
        writer.emit(pick(width, Mnemonic::AddssRR, Mnemonic::AddsdRR), { writer.useDef(sum), writer.use(b) });
        auto const result = bitsInGeneral(writer, width, first);
        auto const nan = bitsInGeneral(writer, width, sum);
        compareFloats(writer, width, a, b);
        conditionalMove(writer, bitsOf(width), ConditionCode::Parity, result, nan);
        return bitsInFloat(writer, width, result);
    }
} // namespace

VirtualRegister floatMin(Writer const& writer, FloatWidth width, VirtualRegister a, VirtualRegister b)
{
    return minOrMax(writer, width, pick(width, Mnemonic::MinssRR, Mnemonic::MinsdRR), Mnemonic::OrpsRR, a, b);
}

VirtualRegister floatMax(Writer const& writer, FloatWidth width, VirtualRegister a, VirtualRegister b)
{
    return minOrMax(
        writer, width, pick(width, Mnemonic::MaxssRR, Mnemonic::MaxsdRR), Mnemonic::AndpsRR, a, b);
}

VirtualRegister floatSign(Writer const& writer,
                          FloatWidth width,
                          SignOperation operation,
                          VirtualRegister a,
                          std::optional<VirtualRegister> b)
{
    auto const bits = bitsInGeneral(writer, width, a);
    // The magnitude: and 0x7fffffff, or for 64 bits a shift out and back of the sign.
    auto const clearSign = [&](VirtualRegister reg) {
        if (width == FloatWidth::Single)
            writer.emit(Mnemonic::And32RI, { writer.useDef(reg), immediate(0x7fff'ffff) });
        else
        {
            writer.emit(Mnemonic::Shl64RI8, { writer.useDef(reg), immediate(1) });
            writer.emit(Mnemonic::Shr64RI8, { writer.useDef(reg), immediate(1) });
        }
    };
    switch (operation)
    {
        case SignOperation::Abs: clearSign(bits); break;
        case SignOperation::Neg:
            if (width == FloatWidth::Single)
                writer.emit(Mnemonic::Xor32RI, { writer.useDef(bits), immediate(0x8000'0000) });
            else
            {
                auto const sign = materializeInteger(writer, IntegerWidth::Bits64, uint64_t { 1 } << 63U);
                writer.emit(Mnemonic::Xor64RR, { writer.useDef(bits), writer.use(sign) });
            }
            break;
        case SignOperation::Copysign: {
            Require(b.has_value());
            auto const sign = bitsInGeneral(writer, width, *b);
            clearSign(bits);
            if (width == FloatWidth::Single)
            {
                writer.emit(Mnemonic::And32RI, { writer.useDef(sign), immediate(0x8000'0000) });
                writer.emit(Mnemonic::Or32RR, { writer.useDef(bits), writer.use(sign) });
            }
            else
            {
                writer.emit(Mnemonic::Shr64RI8, { writer.useDef(sign), immediate(63) });
                writer.emit(Mnemonic::Shl64RI8, { writer.useDef(sign), immediate(63) });
                writer.emit(Mnemonic::Or64RR, { writer.useDef(bits), writer.use(sign) });
            }
        }
        break;
    }
    return bitsInFloat(writer, width, bits);
}

VirtualRegister nearestSse41(Writer const& writer, FloatWidth width, RoundingMode mode, VirtualRegister a)
{
    auto const result = writer.vector();
    writer.emit(pick(width, Mnemonic::RoundssRRI, Mnemonic::RoundsdRRI),
                { writer.def(result), writer.use(a), immediate(std::to_underlying(mode)) });
    return result;
}

VirtualRegister nearestBaseline(Writer const& writer,
                                CallConventions const& conventions,
                                FloatWidth width,
                                FloatRoundOperation operation,
                                VirtualRegister a)
{
    auto const bits = bitsInGeneral(writer, width, a);
    auto const selected = materializeInteger(writer, IntegerWidth::Bits32, std::to_underlying(operation));
    auto const operands = std::to_array({ selected, bits });
    auto const rounded = callStub(writer, conventions, RuntimeStub::FloatRound, operands);
    return bitsInFloat(writer, width, rounded);
}

namespace
{
    /// The open interval @p row's shape converts exactly (intermediate::TruncationBoundTable): the row of its
    /// trapping twin, of the same source, result and signedness, which a saturating truncation shares.
    [[nodiscard]] constexpr intermediate::TruncationBoundRow boundsOf(TruncationRow const& row) noexcept
    {
        auto bounds = intermediate::TruncationBoundRow {};
        for (auto const& twin: TruncationTable)
            if (twin.saturation == Saturation::Traps && twin.source == row.source && twin.result == row.result
                && twin.signedness == row.signedness)
                bounds = intermediate::truncationBoundsOf(twin.operation).value_or(bounds);
        return bounds;
    }

    static_assert(std::ranges::all_of(TruncationTable,
                                      [](TruncationRow const& row) {
                                          return boundsOf(row).operation != intermediate::Operation::Removed;
                                      }),
                  "every truncation's shape has a trapping twin with bounds");

    /// cvttss2si/cvttsd2si of @p a at @p width.
    VirtualRegister convertTruncating(Writer const& writer,
                                      FloatWidth source,
                                      IntegerWidth width,
                                      VirtualRegister a)
    {
        auto const result = writer.general();
        auto const mnemonic = source == FloatWidth::Single
                                  ? pick(width, Mnemonic::Cvttss2si32, Mnemonic::Cvttss2si64)
                                  : pick(width, Mnemonic::Cvttsd2si32, Mnemonic::Cvttsd2si64);
        writer.emit(mnemonic, { writer.def(result), writer.use(a) });
        return result;
    }

    /// The conversion of a value in range: signed directly; an unsigned 32-bit one as a signed 64-bit one;
    /// an unsigned 64-bit one directly below 2^63, else of a − 2^63 with the sign bit flipped back.
    VirtualRegister convertInRange(Writer const& writer, TruncationRow const& row, VirtualRegister a)
    {
        if (row.signedness == Signedness::Signed)
            return convertTruncating(writer, row.source, row.result, a);
        if (row.result == IntegerWidth::Bits32)
            return convertTruncating(writer, row.source, IntegerWidth::Bits64, a);
        auto const half = materializeFloat(writer, row.source, floatBits(row.source, std::ldexp(1.0, 63)));
        auto const low = convertTruncating(writer, row.source, IntegerWidth::Bits64, a);
        auto const reduced = copyFloat(writer, a);
        writer.emit(pick(row.source, Mnemonic::SubssRR, Mnemonic::SubsdRR),
                    { writer.useDef(reduced), writer.use(half) });
        auto const high = convertTruncating(writer, row.source, IntegerWidth::Bits64, reduced);
        auto const sign = materializeInteger(writer, IntegerWidth::Bits64, uint64_t { 1 } << 63U);
        writer.emit(Mnemonic::Xor64RR, { writer.useDef(high), writer.use(sign) });
        compareFloats(writer, row.source, a, half);
        conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::AboveOrEqual, low, high);
        return low;
    }
} // namespace

VirtualRegister truncateChecked(Writer const& writer, TruncationRow const& row, VirtualRegister a)
{
    Require(row.saturation == Saturation::Traps);
    compareFloats(writer, row.source, a, a);
    trapIf(writer, ConditionCode::Parity, TrapCode::InvalidConversionToInteger);
    auto const bounds = boundsOf(row);
    auto const upper = materializeFloat(writer, row.source, bounds.upper);
    compareFloats(writer, row.source, a, upper);
    trapIf(writer, ConditionCode::AboveOrEqual, TrapCode::IntegerOverflow);
    auto const lower = materializeFloat(writer, row.source, bounds.lower);
    compareFloats(writer, row.source, a, lower);
    trapIf(writer, ConditionCode::BelowOrEqual, TrapCode::IntegerOverflow);
    return convertInRange(writer, row, a);
}

VirtualRegister truncateSaturating(Writer const& writer, TruncationRow const& row, VirtualRegister a)
{
    Require(row.saturation == Saturation::Saturates);
    auto const result = convertInRange(writer, row, a);
    auto const upper = materializeFloat(writer, row.source, boundsOf(row).upper);
    if (row.signedness == Signedness::Signed)
    {
        // Past the top: the largest value; NaN: 0 (cvtt gave the smallest, right for the bottom).
        auto const largest = materializeInteger(
            writer, row.result, row.result == IntegerWidth::Bits32 ? 0x7fff'ffffU : 0x7fff'ffff'ffff'ffffU);
        auto const zero = materializeInteger(writer, row.result, 0);
        compareFloats(writer, row.source, a, upper);
        conditionalMove(writer, row.result, ConditionCode::AboveOrEqual, result, largest);
        compareFloats(writer, row.source, a, a);
        conditionalMove(writer, row.result, ConditionCode::Parity, result, zero);
        return result;
    }
    // Past the top: all ones of the width; below 0 or NaN (CF set by both): 0.
    auto const largest = row.result == IntegerWidth::Bits32
                             ? materializeInteger(writer, IntegerWidth::Bits32, 0xffff'ffffU)
                             : materializeInteger(writer, IntegerWidth::Bits64, ~uint64_t { 0 });
    auto const zero = materializeInteger(writer, IntegerWidth::Bits64, 0);
    auto const floatZero = materializeFloat(writer, row.source, 0);
    compareFloats(writer, row.source, a, upper);
    conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::AboveOrEqual, result, largest);
    compareFloats(writer, row.source, a, floatZero);
    conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::Below, result, zero);
    return result;
}

VirtualRegister truncToI32Checked(Writer const& writer,
                                  FloatWidth source,
                                  Signedness signedness,
                                  VirtualRegister a)
{
    return truncateChecked(writer,
                           TruncationRow { .operation = intermediate::Operation::Removed,
                                           .source = source,
                                           .result = IntegerWidth::Bits32,
                                           .signedness = signedness,
                                           .saturation = Saturation::Traps },
                           a);
}

VirtualRegister truncSatF64ToU64(Writer const& writer, VirtualRegister a)
{
    auto const row = truncationOf(intermediate::Operation::I64TruncSatF64U);
    Require(row.has_value());
    return truncateSaturating(writer, *row, a);
}

VirtualRegister convertU32(Writer const& writer, FloatWidth width, VirtualRegister a)
{
    auto const extended = zeroExtended(writer, a);
    auto const result = writer.vector();
    writer.emit(pick(width, Mnemonic::Cvtsi2ss64, Mnemonic::Cvtsi2sd64),
                { writer.def(result), writer.use(extended) });
    return result;
}

namespace
{
    /// convertU64ToF32() and convertU64ToF64().
    VirtualRegister convertU64(Writer const& writer, FloatWidth width, VirtualRegister a)
    {
        auto const convert = pick(width, Mnemonic::Cvtsi2ss64, Mnemonic::Cvtsi2sd64);
        auto const half = copyInteger(writer, IntegerWidth::Bits64, a);
        writer.emit(Mnemonic::Shr64RI8, { writer.useDef(half), immediate(1) });
        auto const lowest = copyInteger(writer, IntegerWidth::Bits64, a);
        writer.emit(Mnemonic::And64RI8, { writer.useDef(lowest), immediate(1) });
        writer.emit(Mnemonic::Or64RR, { writer.useDef(half), writer.use(lowest) });
        auto const doubled = writer.vector();
        writer.emit(convert, { writer.def(doubled), writer.use(half) });
        writer.emit(pick(width, Mnemonic::AddssRR, Mnemonic::AddsdRR),
                    { writer.useDef(doubled), writer.use(doubled) });
        auto const direct = writer.vector();
        writer.emit(convert, { writer.def(direct), writer.use(a) });
        auto const large = bitsInGeneral(writer, width, doubled);
        auto const result = bitsInGeneral(writer, width, direct);
        writer.emit(Mnemonic::Test64RR, { writer.use(a), writer.use(a) });
        conditionalMove(writer, bitsOf(width), ConditionCode::Sign, result, large);
        return bitsInFloat(writer, width, result);
    }
} // namespace

VirtualRegister convertU64ToF32(Writer const& writer, VirtualRegister a)
{
    return convertU64(writer, FloatWidth::Single, a);
}

VirtualRegister convertU64ToF64(Writer const& writer, VirtualRegister a)
{
    return convertU64(writer, FloatWidth::Double, a);
}

VirtualRegister popcntBaseline(Writer const& writer, IntegerWidth width, VirtualRegister a)
{
    // x - ((x >> 1) & 0x55..), then pairs into nibbles, nibbles into bytes, and the bytes summed by a
    // multiply.
    auto const masked = [&](VirtualRegister reg, uint64_t mask) {
        if (width == IntegerWidth::Bits32)
            writer.emit(Mnemonic::And32RI,
                        { writer.useDef(reg), immediate(static_cast<int64_t>(mask & 0xffff'ffffU)) });
        else
        {
            auto const constant = materializeInteger(writer, width, mask);
            writer.emit(Mnemonic::And64RR, { writer.useDef(reg), writer.use(constant) });
        }
    };
    auto const shiftRight = pick(width, Mnemonic::Shr32RI8, Mnemonic::Shr64RI8);
    auto const pairs = copyInteger(writer, width, a);
    writer.emit(shiftRight, { writer.useDef(pairs), immediate(1) });
    masked(pairs, 0x5555'5555'5555'5555U);
    auto const value = copyInteger(writer, width, a);
    writer.emit(pick(width, Mnemonic::Sub32RR, Mnemonic::Sub64RR),
                { writer.useDef(value), writer.use(pairs) });
    auto const nibbles = copyInteger(writer, width, value);
    writer.emit(shiftRight, { writer.useDef(nibbles), immediate(2) });
    masked(nibbles, 0x3333'3333'3333'3333U);
    masked(value, 0x3333'3333'3333'3333U);
    auto const add = pick(width, Mnemonic::Add32RR, Mnemonic::Add64RR);
    writer.emit(add, { writer.useDef(value), writer.use(nibbles) });
    auto const bytes = copyInteger(writer, width, value);
    writer.emit(shiftRight, { writer.useDef(bytes), immediate(4) });
    writer.emit(add, { writer.useDef(value), writer.use(bytes) });
    masked(value, 0x0f0f'0f0f'0f0f'0f0fU);
    auto const result = writer.general();
    if (width == IntegerWidth::Bits32)
        writer.emit(Mnemonic::Imul32RRI, { writer.def(result), writer.use(value), immediate(0x0101'0101) });
    else
    {
        auto const ones = materializeInteger(writer, width, 0x0101'0101'0101'0101U);
        writer.emit(Mnemonic::Mov64RR, { writer.def(result), writer.use(value) });
        writer.emit(Mnemonic::Imul64RR, { writer.useDef(result), writer.use(ones) });
    }
    writer.emit(shiftRight, { writer.useDef(result), immediate(width == IntegerWidth::Bits32 ? 24 : 56) });
    return result;
}

VirtualRegister clzBaseline(Writer const& writer, IntegerWidth width, VirtualRegister a)
{
    auto const bits = width == IntegerWidth::Bits32 ? 32U : 64U;
    auto const zeroCase = materializeInteger(writer, width, (2 * bits) - 1);
    auto const result = writer.general();
    writer.emit(pick(width, Mnemonic::Bsr32RR, Mnemonic::Bsr64RR), { writer.def(result), writer.use(a) });
    conditionalMove(writer, width, ConditionCode::Equal, result, zeroCase);
    writer.emit(pick(width, Mnemonic::Xor32RI8, Mnemonic::Xor64RI8),
                { writer.useDef(result), immediate(static_cast<int64_t>(bits - 1)) });
    return result;
}

VirtualRegister ctzBaseline(Writer const& writer, IntegerWidth width, VirtualRegister a)
{
    auto const zeroCase = materializeInteger(writer, width, width == IntegerWidth::Bits32 ? 32U : 64U);
    auto const result = writer.general();
    writer.emit(pick(width, Mnemonic::Bsf32RR, Mnemonic::Bsf64RR), { writer.def(result), writer.use(a) });
    conditionalMove(writer, width, ConditionCode::Equal, result, zeroCase);
    return result;
}

namespace
{
    /// test divisor, divisor; trap IntegerDivideByZero on zero.
    void trapOnZeroDivisor(Writer const& writer, IntegerWidth width, VirtualRegister divisor)
    {
        writer.emit(pick(width, Mnemonic::Test32RR, Mnemonic::Test64RR),
                    { writer.use(divisor), writer.use(divisor) });
        trapIf(writer, ConditionCode::Equal, TrapCode::IntegerDivideByZero);
    }

    /// The signed division of @p a by @p divisor: rax ← a, rdx ← its sign (cdq, cqo), idiv.
    /// @return {quotient, remainder}.
    std::pair<VirtualRegister, VirtualRegister> divide(Writer const& writer,
                                                       IntegerWidth width,
                                                       VirtualRegister a,
                                                       VirtualRegister divisor)
    {
        auto const quotient = copyInteger(writer, width, a);
        auto const remainder = writer.general();
        writer.emit(pick(width, Mnemonic::Cdq, Mnemonic::Cqo),
                    { writer.use(quotient), writer.def(remainder) });
        writer.emit(pick(width, Mnemonic::Idiv32R, Mnemonic::Idiv64R),
                    { writer.use(divisor), writer.useDef(quotient), writer.useDef(remainder) });
        return { quotient, remainder };
    }
} // namespace

VirtualRegister divSigned(Writer const& writer, IntegerWidth width, VirtualRegister a, VirtualRegister b)
{
    trapOnZeroDivisor(writer, width, b);
    // (a ^ MIN) | (b + 1) is zero exactly for MIN / −1, whose quotient overflows.
    auto const isMinimum = copyInteger(writer, width, a);
    if (width == IntegerWidth::Bits32)
        writer.emit(Mnemonic::Xor32RI, { writer.useDef(isMinimum), immediate(0x8000'0000) });
    else
    {
        auto const minimum = materializeInteger(writer, width, uint64_t { 1 } << 63U);
        writer.emit(Mnemonic::Xor64RR, { writer.useDef(isMinimum), writer.use(minimum) });
    }
    auto const isMinusOne = copyInteger(writer, width, b);
    writer.emit(pick(width, Mnemonic::Add32RI8, Mnemonic::Add64RI8),
                { writer.useDef(isMinusOne), immediate(1) });
    writer.emit(pick(width, Mnemonic::Or32RR, Mnemonic::Or64RR),
                { writer.useDef(isMinimum), writer.use(isMinusOne) });
    trapIf(writer, ConditionCode::Equal, TrapCode::IntegerOverflow);
    return divide(writer, width, a, b).first;
}

VirtualRegister remSigned(Writer const& writer, IntegerWidth width, VirtualRegister a, VirtualRegister b)
{
    trapOnZeroDivisor(writer, width, b);
    auto const divisor = copyInteger(writer, width, b);
    auto const one = materializeInteger(writer, width, 1);
    writer.emit(pick(width, Mnemonic::Cmp32RI8, Mnemonic::Cmp64RI8), { writer.use(b), immediate(-1) });
    conditionalMove(writer, width, ConditionCode::Equal, divisor, one);
    return divide(writer, width, a, divisor).second;
}

VirtualRegister divideUnsigned(
    Writer const& writer, IntegerWidth width, DivisionResult result, VirtualRegister a, VirtualRegister b)
{
    trapOnZeroDivisor(writer, width, b);
    auto const quotient = copyInteger(writer, width, a);
    auto const remainder = materializeInteger(writer, IntegerWidth::Bits32, 0);
    writer.emit(pick(width, Mnemonic::Div32R, Mnemonic::Div64R),
                { writer.use(b), writer.useDef(quotient), writer.useDef(remainder) });
    return result == DivisionResult::Quotient ? quotient : remainder;
}

RegisterPair carryChain(Writer const& writer,
                        Mnemonic low,
                        Mnemonic high,
                        RegisterPair const& lhs,
                        VirtualRegister rhsLow,
                        MachineOperand const& rhsHigh)
{
    // The copies first, so that low and high are adjacent: a mov writes no flags, but nothing need lie
    // between them at all.
    auto const result = RegisterPair { .low = copyInteger(writer, IntegerWidth::Bits64, lhs.low),
                                       .high = copyInteger(writer, IntegerWidth::Bits64, lhs.high) };
    writer.emit(low, { writer.useDef(result.low), writer.use(rhsLow) });
    writer.emit(high, { writer.useDef(result.high), rhsHigh });
    return result;
}

RegisterPair wideProduct(Writer const& writer, Mnemonic form, VirtualRegister a, VirtualRegister b)
{
    auto const result =
        RegisterPair { .low = copyInteger(writer, IntegerWidth::Bits64, a), .high = writer.general() };
    writer.emit(form, { writer.use(b), writer.useDef(result.low), writer.def(result.high) });
    return result;
}

RegisterPair wideProductInRegisters(Writer const& writer, Mnemonic form, VirtualRegister a, VirtualRegister b)
{
    // mulx high, low, b: two definitions of one instruction never share a register (liveness gives an unused
    // one [p, p + 1)), which mulx needs, as it writes only the high half where the two are one.
    auto const result = RegisterPair { .low = writer.general(), .high = writer.general() };
    writer.emit(form, { writer.def(result.high), writer.def(result.low), writer.use(b), writer.use(a) });
    return result;
}

namespace
{
    /// The 32-bit immediate field holding the 32-bit @p value, sign-extended as the encoder reads it.
    [[nodiscard]] constexpr int64_t immediate32(uint32_t value) noexcept
    {
        return static_cast<int64_t>(static_cast<int32_t>(value));
    }

    /// @p dividend (zero-extended) times @p multiplier in a new 64-bit register: imul by an immediate when it
    /// fits a sign-extended one, by the multiplier in a register otherwise.
    VirtualRegister multiplyWide(Writer const& writer, VirtualRegister dividend, uint32_t multiplier)
    {
        if (multiplier <= static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
        {
            auto const product = writer.general();
            writer.emit(Mnemonic::Imul64RRI,
                        { writer.def(product), writer.use(dividend), immediate(immediate32(multiplier)) });
            return product;
        }
        auto const factor = materializeInteger(writer, IntegerWidth::Bits32, multiplier);
        auto const product = copyInteger(writer, IntegerWidth::Bits64, dividend);
        writer.emit(Mnemonic::Imul64RR, { writer.useDef(product), writer.use(factor) });
        return product;
    }
} // namespace

VirtualRegister divideUnsignedByConstant(Writer const& writer,
                                         machine::UnsignedDivision32 const& plan,
                                         DivisionResult result,
                                         VirtualRegister a)
{
    using machine::UnsignedDivisionKind;
    if (plan.kind == UnsignedDivisionKind::Shift)
    {
        // A 32-bit and or shr zero-extends its result, whatever the high half it reads.
        auto const dividend = copyInteger(writer, IntegerWidth::Bits64, a);
        if (result == DivisionResult::Remainder)
            writer.emit(Mnemonic::And32RI,
                        { writer.useDef(dividend), immediate(immediate32(plan.divisor - 1)) });
        else if (plan.shift != 0)
            writer.emit(Mnemonic::Shr32RI8, { writer.useDef(dividend), immediate(plan.shift) });
        return dividend;
    }
    // The 64-bit multiply and add read the dividend whole: a itself when the block last wrote it with a
    // 32-bit form, a zero-extending copy otherwise.
    auto const dividend = zeroExtended(writer, a);
    auto const quotient = multiplyWide(writer, dividend, plan.multiplier);
    if (plan.kind == UnsignedDivisionKind::MultiplyAdd)
    {
        writer.emit(Mnemonic::Shr64RI8, { writer.useDef(quotient), immediate(32) });
        writer.emit(Mnemonic::Add64RR, { writer.useDef(quotient), writer.use(dividend) });
    }
    writer.emit(Mnemonic::Shr64RI8, { writer.useDef(quotient), immediate(plan.shift) });
    if (result == DivisionResult::Quotient)
        return quotient;
    auto const multiple = writer.general();
    writer.emit(Mnemonic::Imul32RRI,
                { writer.def(multiple), writer.use(quotient), immediate(immediate32(plan.divisor)) });
    // The remainder is written over the zero-extending copy, which the write makes the block forget
    // (RecentZeroExtensions), or over a whole-register copy of a, never a itself: that copy costs nothing
    // where a ends there and the two share a register.
    auto const remainder = dividend == a ? copyInteger(writer, IntegerWidth::Bits64, a) : dividend;
    writer.emit(Mnemonic::Sub32RR, { writer.useDef(remainder), writer.use(multiple) });
    return remainder;
}

VirtualRegister canonicalizeNan(Writer const& writer, FloatWidth width, VirtualRegister a)
{
    auto const bits = bitsInGeneral(writer, width, a);
    auto const canonical = materializeInteger(
        writer, bitsOf(width), width == FloatWidth::Single ? 0x7fc0'0000U : 0x7ff8'0000'0000'0000U);
    compareFloats(writer, width, a, a);
    conditionalMove(writer, bitsOf(width), ConditionCode::Parity, bits, canonical);
    return bitsInFloat(writer, width, bits);
}

MachineOperand addressOperand(Writer const& writer, GuardedAddress const& address)
{
    return address.index ? writer.indexed(address.base, *address.index, 1, address.displacement)
                         : writer.at(address.base, address.displacement);
}

VirtualRegister pointerOf(Writer const& writer, GuardedAddress const& address)
{
    if (!address.index && address.displacement == 0)
        return address.base;
    // uncovered-begin(indexed-address-read-otherwise)
    auto const pointer = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(pointer), addressOperand(writer, address) });
    return pointer;
    // uncovered-end(indexed-address-read-otherwise)
}

GuardedAddress movedOn(GuardedAddress address, uint64_t delta) noexcept
{
    ISOLINE_INVARIANT(address.index.has_value());
    ISOLINE_INVARIANT(delta <= Int32Maximum);
    address.displacement += static_cast<int64_t>(delta);
    return address;
}

namespace
{
    /// An index-clamped checkMemory's tail (intermediate::MemoryClamp::Index): `cmp reach, bound - size; ja
    /// trap`, then under SpectreGuard::Enabled `cmova reach, 0`. The minimum the caller vouched for keeps
    /// bound - size from wrapping, and a clamped reach leaves the access at the memory's base, size bytes
    /// the minimum holds.
    GuardedAddress clampReach(Writer const& writer, MemoryCheck const& check, VirtualRegister reach)
    {
        auto const limit = check.limit ? *check.limit : writer.boundLess(check.bound, check.size);
        writer.emit(Mnemonic::Cmp64RR, { writer.use(reach), writer.use(limit) });
        trapIf(writer, ConditionCode::Above, TrapCode::OutOfBoundsMemoryAccess);
        if (check.spectre == SpectreGuard::Enabled)
            clampToZero(writer, ConditionCode::Above, reach);
        return GuardedAddress { .base = check.base, .index = reach };
    }
} // namespace

GuardedAddress checkMemory32(Writer const& writer, MemoryCheck const& check)
{
    // An I32 index is its low 32 bits, zero-extended (Guards.hpp); index + offset + size < 2^34 never wraps.
    auto const index = zeroExtended(writer, check.index);
    if (check.clamp == intermediate::MemoryClamp::Index)
    {
        // Without an offset, reach is a copy of the index (clampReach's cmova writes it): a whole copy, which
        // the allocator may coalesce and the encoder then leaves out, not a lea of the register alone.
        auto const reach = check.offset == 0 ? copyInteger(writer, IntegerWidth::Bits64, index)
                                             : effectiveAddress(writer, index, std::nullopt, check.offset);
        return clampReach(writer, check, reach);
    }
    auto const end = effectiveAddress(writer, index, std::nullopt, check.offset + check.size);
    auto const pointer = effectiveAddress(writer, check.base, index, check.offset);
    writer.emit(Mnemonic::Cmp64RR, { writer.use(end), writer.use(check.bound) });
    trapIf(writer, ConditionCode::Above, TrapCode::OutOfBoundsMemoryAccess);
    if (check.spectre == SpectreGuard::Enabled)
        clampToZero(writer, ConditionCode::Above, pointer);
    return GuardedAddress { .base = pointer };
}

GuardedAddress checkMemory64(Writer const& writer, MemoryCheck const& check)
{
    if (check.clamp == intermediate::MemoryClamp::Index)
    {
        // reach = index + offset, the carry folded in as below: a wrapped reach is all ones, past every
        // bound - size. An offset within the minimum is below 2^64, so it is never the saturated one.
        auto const reach = copyInteger(writer, IntegerWidth::Bits64, check.index);
        if (check.offset != 0)
        {
            addConstant(writer, reach, check.offset);
            auto const allOnes = materializeInteger(writer, IntegerWidth::Bits64, ~uint64_t { 0 });
            conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::Below, reach, allOnes);
        }
        return clampReach(writer, check, reach);
    }
    auto const pointer = effectiveAddress(writer, check.base, check.index, check.offset);
    // end = index + (offset + size), the carry folded in: a wrapped end becomes all ones, past every bound,
    // so the one compare is the trap's condition and the select's alike (ledger carry to T13 from T6).
    auto const end = copyInteger(writer, IntegerWidth::Bits64, check.index);
    // An offset + size past 2^64 − 1 (which translation makes an unconditional trap) saturates: every index
    // then carries or ends at all ones, past every bound.
    auto const reach = intermediate::staticEndOverflows(check.offset, check.size) ? ~uint64_t { 0 }
                                                                                  : check.offset + check.size;
    addConstant(writer, end, reach);
    auto const allOnes = materializeInteger(writer, IntegerWidth::Bits64, ~uint64_t { 0 });
    conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::Below, end, allOnes);
    writer.emit(Mnemonic::Cmp64RR, { writer.use(end), writer.use(check.bound) });
    trapIf(writer, ConditionCode::Above, TrapCode::OutOfBoundsMemoryAccess);
    if (check.spectre == SpectreGuard::Enabled)
        clampToZero(writer, ConditionCode::Above, pointer);
    return GuardedAddress { .base = pointer };
}

GuardedAddress checkMemoryIndex32(Writer const& writer, MemoryCheck const& check)
{
    Require(check.offset <= Int32Maximum);
    auto const displacement = static_cast<int64_t>(check.offset);
    if (check.spectre == SpectreGuard::Disabled)
    {
        auto const index = zeroExtended(writer, check.index);
        writer.emit(Mnemonic::Cmp64RR, { writer.use(index), writer.use(check.bound) });
        trapIf(writer, ConditionCode::AboveOrEqual, TrapCode::OutOfBoundsMemoryAccess);
        return GuardedAddress { .base = check.base, .index = index, .displacement = displacement };
    }
    // The index is clamped, not the address: the select writes a copy of its own, one mov, which
    // zero-extends it too unless its high half is known to be zero already. A misspeculated access then
    // reads base + offset, whose offset + size the guard holds (StrategyRule::BeyondTheGuard).
    auto const index = copyInteger(writer,
                                   writer.highHalfOf(check.index) == HighHalf::Zero ? IntegerWidth::Bits64
                                                                                    : IntegerWidth::Bits32,
                                   check.index);
    writer.emit(Mnemonic::Cmp64RR, { writer.use(index), writer.use(check.bound) });
    trapIf(writer, ConditionCode::AboveOrEqual, TrapCode::OutOfBoundsMemoryAccess);
    clampToZero(writer, ConditionCode::AboveOrEqual, index);
    return GuardedAddress { .base = check.base, .index = index, .displacement = displacement };
}

GuardedAddress clampAddress32(GuardedAddress const& dominating, VirtualRegister base, uint64_t offset)
{
    Require(dominating.index.has_value());
    Require(offset <= Int32Maximum);
    return GuardedAddress { .base = base,
                            .index = dominating.index,
                            .displacement = static_cast<int64_t>(offset) };
}

GuardedAddress unguardedAddress32(Writer const& writer, MemoryCheck const& check)
{
    Require(check.offset <= Int32Maximum);
    return GuardedAddress { .base = check.base,
                            .index = zeroExtended(writer, check.index),
                            .displacement = static_cast<int64_t>(check.offset) };
}

VirtualRegister guardAddress(Writer const& writer,
                             VirtualRegister address,
                             uint64_t offset,
                             SpectreGuard spectre)
{
    auto const moved = effectiveAddress(writer, address, std::nullopt, offset);
    if (spectre == SpectreGuard::Enabled)
    {
        writer.emit(Mnemonic::Test64RR, { writer.use(address), writer.use(address) });
        conditionalMove(writer, IntegerWidth::Bits64, ConditionCode::Equal, moved, address);
    }
    return moved;
}

VirtualRegister inBoundsAddress(Writer const& writer, VirtualRegister base, uint64_t offset)
{
    if (offset == 0)
        return base;
    return effectiveAddress(writer, base, std::nullopt, offset);
}

namespace
{
    /// The guarded index of an index of @p type: an I32's low 32 bits zero-extended, an I64 as it is.
    VirtualRegister guardedIndex(Writer const& writer, Type type, VirtualRegister index)
    {
        return type == Type::I32 ? zeroExtended(writer, index) : index;
    }

    /// A branch to a trap site of @p code on @p condition, naming @p subject when the code has one.
    void trapNaming(Writer const& writer, ConditionCode condition, TrapCode code, VirtualRegister subject)
    {
        if (code != TrapCode::UndefinedElement && code != TrapCode::UninitializedElement)
        {
            trapIf(writer, condition, code);
            return;
        }
        writer.emit(Pseudo::TrapIfSubject,
                    { conditionOperand(condition),
                      immediate(static_cast<int64_t>(std::to_underlying(code))),
                      writer.use(subject) });
    }
} // namespace

VirtualRegister checkTable(Writer const& writer, TableCheck const& check)
{
    static_assert(std::has_single_bit(RefSlotBytes), "a table slot is addressed by a shift");
    static_assert(layoutOf(TableViewField::Size).size == 8, "the cmp reads the size as a word");
    auto const index = guardedIndex(writer, check.indexType, check.index);
    auto const data = writer.general();
    writer.emit(Mnemonic::Mov64RM,
                { writer.def(data), writer.at(check.view, offsetOf(TableViewField::Data)) });
    auto const scaled = copyInteger(writer, IntegerWidth::Bits64, index);
    writer.emit(Mnemonic::Shl64RI8, { writer.useDef(scaled), immediate(std::countr_zero(RefSlotBytes)) });
    auto const pointer = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(pointer), writer.indexed(data, scaled, 1) });
    writer.emit(Mnemonic::Cmp64RM,
                { writer.use(index), writer.at(check.view, offsetOf(TableViewField::Size)) });
    trapNaming(writer, ConditionCode::AboveOrEqual, check.code, index);
    if (check.spectre == SpectreGuard::Enabled)
        clampToZero(writer, ConditionCode::AboveOrEqual, pointer);
    return pointer;
}

VirtualRegister dispatchRowOf(Writer const& writer, VirtualRegister rows, VirtualRegister address)
{
    static_assert(sizeof(runtime::FunctionDispatch) == std::size_t { 4 } * 8,
                  "a row is four words: address * 4 * 8");
    // lea q, [address * 4] (an index without a base: SIB's base 101, disp32 0), then lea row, [rows + q * 8].
    auto const quadruple = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(quadruple), writer.scaled(address, 4) });
    auto const pointer = writer.general();
    writer.emit(Mnemonic::Lea64RM, { writer.def(pointer), writer.indexed(rows, quadruple, 8) });
    return pointer;
}

namespace
{
    /// The dispatch row of the address @p reference holds (word >> 32) in @p rows: under
    /// SpectreGuard::Enabled replaced by 0 where the address is at or past the rows' capacity, which only a
    /// misspeculated path forms (checkFunctionReference's select, and slotRowOf()'s). The compare comes
    /// right before its select: the leas between the address and it set no flags, but nothing need be trusted
    /// across them.
    /// @param writer Where the instructions go.
    /// @param reference The Ref's word.
    /// @param rows The store's dispatch rows.
    /// @param spectre Whether the row is clamped.
    /// @return The row's pointer, or 0.
    [[nodiscard]] VirtualRegister guardedDispatchRowOf(Writer const& writer,
                                                       VirtualRegister reference,
                                                       VirtualRegister rows,
                                                       SpectreGuard spectre)
    {
        auto const address = copyInteger(writer, IntegerWidth::Bits64, reference);
        writer.emit(Mnemonic::Shr64RI8,
                    { writer.useDef(address), immediate(intermediate::RefWordAddressShift) });
        auto const pointer = dispatchRowOf(writer, rows, address);
        if (spectre != SpectreGuard::Enabled)
            return pointer;
        writer.emit(Mnemonic::Cmp32RM,
                    { writer.use(address), at(Gpr::R15, offsetOf(ExecutionStateField::DispatchCapacity)) });
        clampToZero(writer, ConditionCode::AboveOrEqual, pointer);
        return pointer;
    }
} // namespace

VirtualRegister loadTableRow(Writer const& writer, TableRowLoad const& load)
{
    auto const row = writer.general();
    writer.emit(Mnemonic::Mov64RM, { writer.def(row), writer.at(load.slot, load.rowOffset) });
    writer.emit(Mnemonic::Test64RR, { writer.use(row), writer.use(row) });
    trapNaming(writer, ConditionCode::Equal, load.code, load.index);
    return row;
}

VirtualRegister checkFunctionReference(Writer const& writer, FunctionReferenceCheck const& check)
{
    static_assert(std::to_underlying(runtime::RefKind::Null) == 0, "a null Ref's kind byte is 0");
    if (check.nullness == intermediate::Nullness::MaybeNull)
    {
        writer.emit(Mnemonic::Test8RR, { writer.use(check.reference), writer.use(check.reference) });
        trapIf(writer, ConditionCode::Equal, check.code);
    }
    return guardedDispatchRowOf(writer, check.reference, check.rows, check.spectre);
}

VirtualRegister loadRef(Writer const& writer, VirtualRegister pointer, RefSlotOffsets const& offsets)
{
    auto const word = writer.general();
    writer.emit(Mnemonic::Mov64RM, { writer.def(word), writer.at(pointer, offsets.word) });
    return word;
}

VirtualRegister slotRowOf(Writer const& writer,
                          VirtualRegister word,
                          VirtualRegister rows,
                          SpectreGuard spectre)
{
    auto const row = guardedDispatchRowOf(writer, word, rows, spectre);
    auto const kind = writer.general();
    writer.emit(Mnemonic::Movzx32R8, { writer.def(kind), writer.use(word) });
    writer.emit(Mnemonic::Cmp32RI8,
                { writer.use(kind), immediate(std::to_underlying(runtime::RefKind::Func)) });
    clampToZero(writer, ConditionCode::NotEqual, row);
    return row;
}

void storeRef(Writer const& writer, RefStore const& store)
{
    writer.emit(Mnemonic::Mov64MR, { writer.at(store.pointer, store.offsets.word), writer.use(store.word) });
    auto const row = slotRowOf(writer, store.word, store.rows, store.spectre);
    writer.emit(Mnemonic::Mov64MR, { writer.at(store.pointer, store.offsets.row), writer.use(row) });
}

namespace
{
    /// What a borrow out of an execution-state count means.
    enum class Borrow : uint8_t
    {
        Impossible, ///< Nothing: the count only grows.
        Traps,      ///< The count ran out: CallStackExhausted.
    };

    /// A counter adjustment's read-modify-write forms in memory, by the amount's encoding.
    struct CounterForms
    {
        IntegerWidth width {};           ///< The counter's width.
        CounterAdjustment adjustment {}; ///< Which way it moves.
        Mnemonic immediate8 {};          ///< By a sign-extended 8-bit immediate.
        Mnemonic immediate32 {};         ///< By a 32-bit immediate, up to INT32_MAX.
        Mnemonic reg {};                 ///< By a register, past INT32_MAX.
    };

    /// Every counter adjustment counterStepOf() encodes.
    constexpr auto CounterFormTable = std::to_array<CounterForms>({
        { IntegerWidth::Bits32,
          CounterAdjustment::Add,
          Mnemonic::Add32MI8,
          Mnemonic::Add32MI,
          Mnemonic::Add32MR },
        { IntegerWidth::Bits64,
          CounterAdjustment::Add,
          Mnemonic::Add64MI8,
          Mnemonic::Add64MI,
          Mnemonic::Add64MR },
        { IntegerWidth::Bits32,
          CounterAdjustment::Subtract,
          Mnemonic::Sub32MI8,
          Mnemonic::Sub32MI,
          Mnemonic::Sub32MR },
        { IntegerWidth::Bits64,
          CounterAdjustment::Subtract,
          Mnemonic::Sub64MI8,
          Mnemonic::Sub64MI,
          Mnemonic::Sub64MR },
    });

    constexpr auto Int8Maximum = uint64_t { std::numeric_limits<int8_t>::max() };

    /// The execution state's @p field at @p width adjusted in place by @p amount, trapped on a borrow when
    /// @p borrow traps. A trap's exit restores the counts it charges (CompiledExecutor), so the wrapped count
    /// is never read.
    void adjustState(Writer const& writer,
                     ExecutionStateField field,
                     IntegerWidth width,
                     CounterAdjustment adjustment,
                     uint64_t amount,
                     Borrow borrow)
    {
        auto const step = counterStepOf(width, adjustment, amount);
        auto const counter = at(Gpr::R15, offsetOf(field));
        if (step.immediate)
            writer.emit(step.mnemonic, { counter, immediate(*step.immediate) });
        else
            writer.emit(step.mnemonic, { counter, writer.use(materializeInteger(writer, width, amount)) });
        if (borrow == Borrow::Traps)
            trapIf(writer, ConditionCode::Below, TrapCode::CallStackExhausted);
    }
} // namespace

CounterStep counterStepOf(IntegerWidth width, CounterAdjustment adjustment, uint64_t amount) noexcept
{
    auto const forms = std::ranges::find_if(CounterFormTable, [&](CounterForms const& row) {
        return row.width == width && row.adjustment == adjustment;
    });
    ISOLINE_INVARIANT(forms != CounterFormTable.end()); // every width and direction has its row
    if (amount <= Int8Maximum)
        return { .mnemonic = forms->immediate8, .immediate = static_cast<int64_t>(amount) };
    if (amount <= Int32Maximum)
        return { .mnemonic = forms->immediate32, .immediate = static_cast<int64_t>(amount) };
    return { .mnemonic = forms->reg, .immediate = std::nullopt };
}

void chargeFrame(Writer const& writer, uint64_t frameCost)
{
    adjustState(writer,
                ExecutionStateField::CallDepthLeft,
                IntegerWidth::Bits32,
                CounterAdjustment::Subtract,
                1,
                Borrow::Traps);
    adjustState(writer,
                ExecutionStateField::StackValuesLeft,
                IntegerWidth::Bits64,
                CounterAdjustment::Subtract,
                frameCost,
                Borrow::Traps);
}

void releaseFrame(Writer const& writer, uint64_t frameCost)
{
    adjustState(writer,
                ExecutionStateField::CallDepthLeft,
                IntegerWidth::Bits32,
                CounterAdjustment::Add,
                1,
                Borrow::Impossible);
    adjustState(writer,
                ExecutionStateField::StackValuesLeft,
                IntegerWidth::Bits64,
                CounterAdjustment::Add,
                frameCost,
                Borrow::Impossible);
}

// --- Calls ------------------------------------------------------------------------------------------------

namespace
{
    /// The position among @p row's argument registers (General, then Float when @p floats) of @p reg.
    [[nodiscard]] std::size_t argumentIndexOf(ConventionRow const& row, PhysicalRegister reg) noexcept
    {
        for (auto const [index, candidate]: core::views::enumerate(row.integerArguments))
            if (candidate == reg)
                return static_cast<std::size_t>(index);
        for (auto const [index, candidate]: core::views::enumerate(row.floatArguments))
            if (candidate == reg)
                return row.integerArguments.size() + static_cast<std::size_t>(index);
        ISOLINE_INVARIANT(false); // uncovered(argument-register-of-another-row)
        return 0;                 // uncovered(argument-register-of-another-row)
    }

    /// The store of @p reg to the outgoing area at @p offset: its 8-byte slot, or a V128's 16 bytes.
    void storeOutgoing(Writer const& writer, VirtualRegister reg, uint32_t offset)
    {
        auto const& function = writer.function();
        auto const form = slotMoveOf(slotClassOf(function.width(reg), function.registerClass(reg))).store;
        writer.emit(form, { at(Gpr::Rsp, offset), writer.use(reg) });
    }

    /// The load of a @p type value from [rsp + @p offset].
    VirtualRegister loadFromStack(Writer const& writer, Type type, uint32_t offset)
    {
        auto const reg = writer.create(type);
        auto const mnemonic = valueFormOf(type).load;
        writer.emit(mnemonic, { writer.def(reg), at(Gpr::Rsp, offset) });
        return reg;
    }

    /// The layout of a call of @p lead leading operands under @p row: its argument and result registers of
    /// @p files, and its clobber set.
    [[nodiscard]] CallLayout callLayoutOf(std::size_t lead,
                                          ConventionRow const& row,
                                          ArgumentFiles files) noexcept
    {
        auto const floats = files == ArgumentFiles::GeneralAndFloat;
        return CallLayout { .lead = lead,
                            .arguments =
                                row.integerArguments.size() + (floats ? row.floatArguments.size() : 0),
                            .results = row.integerResults.size() + (floats ? row.floatResults.size() : 0) };
    }
} // namespace

std::pmr::vector<VirtualRegister> emitCall(Writer const& writer, CallShape const& shape)
{
    auto& function = writer.function();
    auto& memory = function.memory();
    auto parameterTypes = std::pmr::vector<Type> { &memory };
    for (auto const& argument: shape.arguments)
        parameterTypes.push_back(argument.type);
    auto const assignment = machine::assignCall(shape.convention, parameterTypes, shape.results, memory);
    auto operands = std::pmr::vector<MachineOperand>(shape.layout.size(), immediate(0), &memory);
    std::ranges::copy(shape.lead, operands.begin());
    auto const place = [&](machine::ValueLocation const& location, VirtualRegister reg) {
        if (auto const* physicalRegister = std::get_if<PhysicalRegister>(&location))
            operands[shape.layout.argument(argumentIndexOf(shape.convention, *physicalRegister))] =
                writer.use(reg);
        else
            storeOutgoing(writer, reg, std::get<machine::StackOffset>(location).bytes);
    };
    // The hidden pointer to the result area, which lies above the stack arguments, comes first.
    auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
    auto const resultArea = assignment.arguments.memoryBytes;
    for (auto const [index, argument]: core::views::enumerate(shape.arguments))
        place(assignment.arguments.locations[hidden + static_cast<std::size_t>(index)], argument.reg);
    if (hidden != 0)
    {
        auto const pointer = writer.general();
        writer.emit(Mnemonic::Lea64RM, { writer.def(pointer), at(Gpr::Rsp, resultArea) });
        place(*assignment.resultPointer, pointer);
    }
    // Every register the convention does not preserve is clobbered (every register for a call with exception
    // edges, Writer::callsClobber()), and a result is a definition fixed to its register, written after the
    // clobber.
    auto results = std::pmr::vector<VirtualRegister> { &memory };
    auto inMemory = std::pmr::vector<std::pair<std::size_t, uint32_t>> { &memory };
    operands[shape.layout.clobber()] =
        machine::ClobberOperand { .convention = shape.convention.convention, .scope = writer.callClobbers() };
    for (auto const [index, location]: core::views::enumerate(assignment.results.locations))
    {
        if (auto const* physicalRegister = std::get_if<PhysicalRegister>(&location))
        {
            auto const reg = writer.create(shape.results[static_cast<std::size_t>(index)]);
            auto const position = resultIndexOf(shape.convention, *physicalRegister);
            Require(position.value_or(shape.layout.results)
                    < shape.layout.results); // one of the row's positions
            operands[shape.layout.result(*position)] = writer.def(reg);
            results.push_back(reg);
        }
        else
        {
            results.push_back(VirtualRegister {});
            inMemory.emplace_back(static_cast<std::size_t>(index),
                                  resultArea + std::get<machine::StackOffset>(location).bytes);
        }
    }
    if (shape.types == TrailingTypes::Yes)
    {
        operands.push_back(immediate(static_cast<int64_t>(shape.arguments.size())));
        for (auto const& argument: shape.arguments)
            operands.push_back(immediate(std::to_underlying(argument.type)));
        for (auto const type: shape.results)
            operands.push_back(immediate(std::to_underlying(type)));
    }
    auto const call = writer.append(shape.pseudo, operands);
    function.addCallSite(
        call,
        std::max(shape.minimumOutgoing, assignment.arguments.memoryBytes + assignment.results.memoryBytes));
    for (auto const& [index, offset]: inMemory)
        results[index] = loadFromStack(writer, shape.results[index], offset);
    return results;
}

uint32_t poppedBytesOf(ConventionRow const& row,
                       std::span<Type const> arguments,
                       std::span<Type const> results,
                       std::pmr::memory_resource& memory)
{
    if (row.stackArgumentCleanup == machine::StackArgumentCleanup::Caller)
        return 0;
    return machine::assignCall(row, arguments, results, memory).arguments.memoryBytes;
}

namespace
{
    /// The types of @p values.
    [[nodiscard]] std::pmr::vector<Type> typesOf(std::span<CallValue const> values,
                                                 std::pmr::memory_resource& memory)
    {
        auto types = std::pmr::vector<Type> { &memory };
        for (auto const& value: values)
            types.push_back(value.type);
        return types;
    }
} // namespace

std::pmr::vector<VirtualRegister> callDirect(Writer const& writer,
                                             CallConventions const& conventions,
                                             DirectCallee const& callee,
                                             std::span<CallValue const> arguments,
                                             std::span<Type const> results)
{
    auto& memory = writer.function().memory();
    auto const popped = poppedBytesOf(conventions.internal, typesOf(arguments, memory), results, memory);
    auto const lead = std::array { immediate(callee.codeIndex),
                                   immediate(popped),
                                   immediate(std::to_underlying(callee.onReturn)) };
    return emitCall(
        writer,
        CallShape { .pseudo = Pseudo::CallDirect,
                    .layout = callLayoutOf(lead.size(), conventions.internal, ArgumentFiles::GeneralAndFloat),
                    .convention = conventions.internal,
                    .lead = lead,
                    .arguments = arguments,
                    .results = results });
}

namespace
{
    /// A dispatched call of the row @p row, then r14 restored.
    std::pmr::vector<VirtualRegister> callThroughRow(Writer const& writer,
                                                     CallConventions const& conventions,
                                                     VirtualRegister row,
                                                     std::span<CallValue const> arguments,
                                                     std::span<Type const> results)
    {
        // A module that reloads its context after every call reloads it from its frame's slot
        // (afterWasmCall()); any other keeps the caller's in a register across the call.
        auto const reloads = writer.function().contextReload() == machine::ContextReload::AfterEveryCall;
        auto const saved = writer.general();
        if (!reloads)
            writer.emit(Mnemonic::Mov64RR, { writer.def(saved), physicalOperand(Gpr::R14) });
        auto const lead = std::array { writer.use(row) };
        static_assert(lead.size() == DispatchedLead);
        auto values = emitCall(
            writer,
            CallShape {
                .pseudo = Pseudo::CallDispatched,
                .layout = callLayoutOf(DispatchedLead, conventions.internal, ArgumentFiles::GeneralAndFloat),
                .convention = conventions.internal,
                .lead = lead,
                .arguments = arguments,
                .results = results,
                .types = TrailingTypes::Yes,
                .minimumOutgoing = stubOutgoingBytes(conventions.host, 1, writer.function().memory()) });
        if (!reloads)
            writer.emit(Pseudo::RestoreInstanceContext, { writer.use(saved) });
        return values;
    }
} // namespace

std::pmr::vector<VirtualRegister> callIndirect(Writer const& writer,
                                               CallConventions const& conventions,
                                               VirtualRegister row,
                                               std::span<CallValue const> arguments,
                                               std::span<Type const> results)
{
    return callThroughRow(writer, conventions, row, arguments, results);
}

namespace
{
    /// Imported function @p function's dispatch row: through its address in the instance's function table
    /// and the store's dispatch rows.
    [[nodiscard]] VirtualRegister importRowOf(Writer const& writer, uint32_t function)
    {
        auto const functions = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(functions), at(Gpr::R14, offsetOf(InstanceContextField::Functions)) });
        auto const address = writer.general();
        writer.emit(Mnemonic::Mov32RM,
                    { writer.def(address),
                      writer.at(functions,
                                static_cast<int64_t>(uint64_t { function } * sizeof(runtime::FuncAddr))) });
        auto const rows = writer.general();
        writer.emit(Mnemonic::Mov64RM,
                    { writer.def(rows), at(Gpr::R15, offsetOf(ExecutionStateField::DispatchRows)) });
        return dispatchRowOf(writer, rows, address);
    }
} // namespace

std::pmr::vector<VirtualRegister> callImport(Writer const& writer,
                                             CallConventions const& conventions,
                                             uint32_t function,
                                             std::span<CallValue const> arguments,
                                             std::span<Type const> results)
{
    return callThroughRow(writer, conventions, importRowOf(writer, function), arguments, results);
}

namespace
{
    /// The bytes a dispatched tail call keeps its forwarded result pointer at across a host call: past the
    /// outgoing area its stub call takes.
    [[nodiscard]] uint32_t tailPointerSlotOf(ConventionRow const& host, std::pmr::memory_resource& memory)
    {
        return stubOutgoingBytes(host, 1, memory);
    }

    /// A tail call's shape: the pseudo-instruction and the leading operands that name its callee
    /// (tailCalleeOperands(): the code index and the TailJump, or the row).
    struct TailShape
    {
        Pseudo pseudo = Pseudo::TailCallDirect;
        std::span<MachineOperand const> callee;
        TrailingTypes types = TrailingTypes::No;
        uint32_t minimumOutgoing = 0; ///< The outgoing bytes it needs beyond twice the callee's area.
    };

    /// A tail call under @p conventions' internal row: TailShape's pseudo with both areas' bytes, the
    /// stack arguments stored to the outgoing area, the register arguments and the forwarded result pointer
    /// at their positions, the clobbers; its block ends. The outgoing area it reserves is twice the callee's
    /// area, so that a grown area's moved frame link never lands on an argument not yet moved.
    void emitTailCall(Writer const& writer,
                      CallConventions const& conventions,
                      TailShape const& shape,
                      TailFrame const& frame,
                      std::span<CallValue const> arguments,
                      std::span<Type const> results)
    {
        auto& function = writer.function();
        auto& memory = function.memory();
        auto const& internal = conventions.internal;
        auto const assignment = machine::assignCall(internal, typesOf(arguments, memory), results, memory);
        auto const layout =
            CallLayout { .lead = shape.callee.size() + 2,
                         .arguments = internal.integerArguments.size() + internal.floatArguments.size(),
                         .results = 0 };
        Require(layout.lead
                == (shape.pseudo == Pseudo::TailCallDirect ? TailDirectLead : TailDispatchedLead));
        auto operands = std::pmr::vector<MachineOperand>(layout.size(), immediate(0), &memory);
        auto const bytes = std::ranges::copy(shape.callee, operands.begin()).out;
        bytes[0] = immediate(frame.incomingBytes);
        bytes[1] = immediate(assignment.arguments.memoryBytes);
        auto const place = [&](machine::ValueLocation const& location, VirtualRegister reg) {
            if (auto const* physicalRegister = std::get_if<PhysicalRegister>(&location))
                operands[layout.argument(argumentIndexOf(internal, *physicalRegister))] = writer.use(reg);
            else
                storeOutgoing(writer, reg, std::get<machine::StackOffset>(location).bytes);
        };
        auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
        for (auto const [index, argument]: core::views::enumerate(arguments))
            place(assignment.arguments.locations[hidden + static_cast<std::size_t>(index)], argument.reg);
        if (hidden != 0)
        {
            // The callee's results are the caller's: its result area is the one this function was given.
            Require(frame.resultPointer.has_value());
            place(*assignment.resultPointer, *frame.resultPointer);
        }
        operands[layout.clobber()] = machine::ClobberOperand { .convention = internal.convention };
        if (shape.types == TrailingTypes::Yes)
        {
            operands.push_back(immediate(static_cast<int64_t>(arguments.size())));
            for (auto const& argument: arguments)
                operands.push_back(immediate(std::to_underlying(argument.type)));
            for (auto const type: results)
                operands.push_back(immediate(std::to_underlying(type)));
        }
        function.setEdges(writer.block(), {});
        auto const call = writer.append(shape.pseudo, operands);
        function.addCallSite(call, std::max(shape.minimumOutgoing, 2 * assignment.arguments.memoryBytes));
    }

    /// A tail call through the dispatch row @p row.
    void tailCallThroughRow(Writer const& writer,
                            CallConventions const& conventions,
                            VirtualRegister row,
                            TailFrame const& frame,
                            std::span<CallValue const> arguments,
                            std::span<Type const> results)
    {
        auto& memory = writer.function().memory();
        auto const callee = std::array { writer.use(row) };
        emitTailCall(writer,
                     conventions,
                     TailShape { .pseudo = Pseudo::TailCallDispatched,
                                 .callee = callee,
                                 .types = TrailingTypes::Yes,
                                 .minimumOutgoing = tailPointerSlotOf(conventions.host, memory) + 8 },
                     frame,
                     arguments,
                     results);
    }
} // namespace

void tailCallDirect(Writer const& writer,
                    CallConventions const& conventions,
                    uint32_t codeIndex,
                    TailJump jump,
                    TailFrame const& frame,
                    std::span<CallValue const> arguments,
                    std::span<Type const> results)
{
    auto const callee = std::array { immediate(codeIndex), immediate(std::to_underlying(jump)) };
    emitTailCall(writer,
                 conventions,
                 TailShape { .pseudo = Pseudo::TailCallDirect, .callee = callee },
                 frame,
                 arguments,
                 results);
}

void tailCallIndirect(Writer const& writer,
                      CallConventions const& conventions,
                      VirtualRegister row,
                      TailFrame const& frame,
                      std::span<CallValue const> arguments,
                      std::span<Type const> results)
{
    tailCallThroughRow(writer, conventions, row, frame, arguments, results);
}

void tailCallImport(Writer const& writer,
                    CallConventions const& conventions,
                    uint32_t function,
                    TailFrame const& frame,
                    std::span<CallValue const> arguments,
                    std::span<Type const> results)
{
    tailCallThroughRow(writer, conventions, importRowOf(writer, function), frame, arguments, results);
}

namespace
{
    /// A call of runtime stub @p stub with the execution state, the instance context and @p operands (each a
    /// 64-bit word), under the host convention.
    /// @return Its status and its value.
    std::pmr::vector<VirtualRegister> callStubOnly(Writer const& writer,
                                                   CallConventions const& conventions,
                                                   RuntimeStub stub,
                                                   std::span<VirtualRegister const> operands)
    {
        auto& memory = writer.function().memory();
        auto arguments = std::pmr::vector<CallValue> { &memory };
        auto const state = writer.general();
        writer.emit(Mnemonic::Mov64RR, { writer.def(state), physicalOperand(Gpr::R15) });
        auto const context = writer.general();
        writer.emit(Mnemonic::Mov64RR, { writer.def(context), physicalOperand(Gpr::R14) });
        arguments.push_back(CallValue { .reg = state, .type = Type::Pointer });
        arguments.push_back(CallValue { .reg = context, .type = Type::Pointer });
        for (auto const operand: operands)
            arguments.push_back(CallValue { .reg = operand, .type = Type::I64 });
        auto const lead = std::array { immediate(std::to_underlying(stub)) };
        auto const resultTypes = std::array { Type::I64, Type::I64 };
        return emitCall(writer,
                        CallShape { .pseudo = Pseudo::CallStub,
                                    .layout = callLayoutOf(1, conventions.host, ArgumentFiles::General),
                                    .convention = conventions.host,
                                    .lead = lead,
                                    .arguments = arguments,
                                    .results = resultTypes });
    }
} // namespace

VirtualRegister callStub(Writer const& writer,
                         CallConventions const& conventions,
                         RuntimeStub stub,
                         std::span<VirtualRegister const> operands)
{
    auto const results = callStubOnly(writer, conventions, stub, operands);
    writer.emit(Mnemonic::Test64RR, { writer.use(results[0]), writer.use(results[0]) });
    writer.emit(Pseudo::TrapIfPending, { conditionOperand(ConditionCode::NotEqual) });
    return results[1];
}

void throwStub(Writer const& writer,
               CallConventions const& conventions,
               RuntimeStub stub,
               std::span<VirtualRegister const> operands)
{
    Require(isThrowingStub(std::to_underlying(stub)));
    auto const results = callStubOnly(writer, conventions, stub, operands);
    writer.emit(Pseudo::ThrowExit, { writer.use(results[0]) });
}

uint32_t stubOutgoingBytes(ConventionRow const& host, std::size_t operands, std::pmr::memory_resource& memory)
{
    auto const parameters = std::pmr::vector<Type>(2 + operands, Type::I64, &memory);
    auto const results = std::array { Type::I64, Type::I64 };
    auto const assignment = machine::assignCall(host, parameters, results, memory);
    return assignment.arguments.memoryBytes + assignment.results.memoryBytes;
}

// --- Assembler --------------------------------------------------------------------------------------------

void Assembler::record(Mnemonic mnemonic,
                       std::expected<void, EncodeError> const& encoded,
                       uint64_t offset,
                       std::optional<ConditionCode> condition)
{
    if (!encoded && !_failure)
        _failure = encoded.error();
    if (_trace != nullptr)
        _trace->push_back(TraceEntry { .mnemonic = mnemonic, .condition = condition, .offset = offset });
}

CodeLabel Assembler::blockLabel(machine::BlockId block) const noexcept
{
    auto const index = std::to_underlying(block);
    ISOLINE_INVARIANT(index < _blockLabels.size());
    return _blockLabels[index];
}

void Assembler::emit(Mnemonic mnemonic, std::span<MachineOperand const> operands)
{
    emit(mnemonic, operands, _constants);
}

void Assembler::emit(Mnemonic legacy,
                     std::span<MachineOperand const> operands,
                     std::span<CodeLabel const> constants)
{
    emit(legacy, operands, constants, EvexOptions {});
}

void Assembler::emit(Mnemonic legacy, std::span<MachineOperand const> operands, EvexOptions const& options)
{
    emit(legacy, operands, _constants, options);
}

void Assembler::emit(Mnemonic legacy,
                     std::span<MachineOperand const> operands,
                     std::span<CodeLabel const> constants,
                     EvexOptions const& options)
{
    // Under VEX, a legacy SSE form of the same operands as its VEX form is that form (D10).
    auto const mnemonic =
        _encoding != VectorEncoding::Legacy ? sameShapeVexFormOf(legacy).value_or(legacy) : legacy;
    auto const labels =
        EncodeLabels { .blocks = _blockLabels, .constants = constants, .vectorConstants = _vectorConstants };
    // A form whose first field is a condition names it in its first operand.
    auto condition = std::optional<ConditionCode> {};
    if (auto const& form = formRow(encodingRow(mnemonic).form);
        form.count != 0 && form.fields[0] == Field::Condition && !operands.empty())
        if (auto const* value = std::get_if<machine::Immediate>(operands.data()))
            condition = static_cast<ConditionCode>(value->value);
    auto const start = _buffer->offset();
    for (auto const& operand: operands)
        if (auto const* address = std::get_if<machine::MemoryOperand>(&operand);
            address && address->faultMode == FaultMode::MayFault)
        {
            // An allocated function names physical registers only.
            Require(address->countdown.kind != machine::RegisterKind::Virtual);
            auto const fault = machine::memoryAccessFault(
                address->countdown.kind == machine::RegisterKind::Physical
                    ? std::optional { static_cast<uint8_t>(address->countdown.number) }
                    : std::nullopt);
            _buffer->recordFaultSite(address->memory, fault.trap, fault.stepCountdown);
        }
    record(mnemonic, encode(mnemonic, operands, options, labels, *_buffer), start, condition);
}

void Assembler::emit(Mnemonic mnemonic, std::initializer_list<MachineOperand> operands)
{
    emit(mnemonic, std::span { operands.begin(), operands.size() });
}

void Assembler::jumpTo(CodeLabel label, std::optional<ConditionCode> condition)
{
    // The label as the one block of a span of its own.
    auto const labels = EncodeLabels { .blocks = std::span { &label, 1 } };
    auto const target = MachineOperand { machine::LabelOperand { .block = machine::BlockId { 0 } } };
    if (condition)
    {
        auto const operands = std::array { conditionOperand(*condition), target };
        auto const start = _buffer->offset();
        record(Mnemonic::Jcc, encode(Mnemonic::Jcc, operands, labels, *_buffer), start, condition);
        return;
    }
    auto const operands = std::array { target };
    auto const start = _buffer->offset();
    record(Mnemonic::Jmp, encode(Mnemonic::Jmp, operands, labels, *_buffer), start);
}

void Assembler::callTo(CodeLabel label)
{
    auto const labels = EncodeLabels { .blocks = std::span { &label, 1 } };
    auto const operands =
        std::array { MachineOperand { machine::LabelOperand { .block = machine::BlockId { 0 } } } };
    auto const start = _buffer->offset();
    record(Mnemonic::Call, encode(Mnemonic::Call, operands, labels, *_buffer), start);
}

// --- Encode-time sequences --------------------------------------------------------------------------------

namespace
{
    /// The resume sequence's shadow-stack pop (P7's CET row's pop sequence, P5b Decision D15), its count of
    /// entries in rax: nothing where shadow stacks are off (rdsspq leaves rcx 0 there, and incsspq would
    /// fault) or for no entry; otherwise the entries, popped by incsspq at most mostPopsPerInstruction at a
    /// time (it takes its count's low byte). rcx is the chunk.
    void emitShadowStackPop(Assembler& assembler)
    {
        constexpr auto const& ShadowStack = machine::shadowStackRow(machine::Architecture::X64);
        auto const rax = physicalOperand(Gpr::Rax);
        auto const rcx = physicalOperand(Gpr::Rcx);
        auto const done = assembler.label();
        auto const loop = assembler.label();
        auto const last = assembler.label();
        assembler.emit(Mnemonic::Xor32RR, { rcx, rcx });
        assembler.emit(Mnemonic::Rdsspq, { rcx });
        assembler.emit(Mnemonic::Test64RR, { rcx, rcx });
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Test64RR, { rax, rax });
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Mov32RI, { rcx, immediate(ShadowStack.mostPopsPerInstruction) });
        assembler.bind(loop);
        assembler.emit(Mnemonic::Cmp64RR, { rax, rcx });
        assembler.jumpTo(last, ConditionCode::BelowOrEqual);
        assembler.emit(Mnemonic::Incsspq, { rcx });
        assembler.emit(Mnemonic::Sub64RR, { rax, rcx });
        assembler.jumpTo(loop);
        assembler.bind(last);
        assembler.emit(Mnemonic::Incsspq, { rax });
        assembler.bind(done);
    }
} // namespace

FunctionEmitter::FunctionEmitter(Assembler& assembler,
                                 machine::MachineFunction const& function,
                                 machine::FrameLayout const& frame,
                                 CallConventions const& conventions,
                                 machine::ModuleLabels const& labels,
                                 std::pmr::memory_resource& memory):
    _assembler { &assembler },
    _function { &function },
    _frame { &frame },
    _conventions { conventions },
    _labels { &labels },
    _memory { &memory },
    _trapSites { &memory },
    _deferred { &memory },
    _pendingExits { assembler.label(), assembler.label() },
    _landingPads(function.blockCount(), BlockEntry::Direct, &memory)
{
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const& edge: function.edges(machine::BlockId { block }))
            if (edge.kind == machine::EdgeKind::Exceptional)
                _landingPads[std::to_underlying(edge.target)] = BlockEntry::LandingPad;
}

CodeLabel FunctionEmitter::unwoundExit()
{
    if (!_unwoundExit)
        _unwoundExit = _assembler->label();
    return *_unwoundExit;
}

void FunctionEmitter::enterBlock(machine::BlockId block)
{
    if (!isLandingPad(block))
        return;
    // The resume sequence's jmp lands here (P5b Decision D15): endbr64, which IBT requires of an indirect
    // jump's target (a NOP where it is off), then this frame's own InstanceContext from its context slot,
    // before the edge's moves and anything that reads it. rbp and rsp are this frame's; no other register is.
    Require(_frame->contextSlotBytes != 0); // a function with handlers keeps the slot
    _assembler->emit(Mnemonic::Endbr64, {});
    _assembler->emit(
        Mnemonic::Mov64RM,
        { physicalOperand(Gpr::R14), at(Gpr::Rbp, contextSlot(machine::Architecture::X64).frameOffset) });
}

void FunctionEmitter::resumeSequence()
{
    // A stub's status in rax other than StubSucceeded: Resume to the landing pad the unwinder chose (P5b
    // Decision D15), anything else to the pending exit. The shadow stack pops exactly the native frames left
    // (physicalFrames, P7's CET row's pop; nothing without a shadow stack), then rbp and rsp are the catching
    // frame's, and an indirect jmp enters its pad, which starts with endbr64. r15 is the store's in every
    // frame; the pad reloads r14 itself.
    auto& assembler = *_assembler;
    auto const resume = [](ResumeTargetField field) {
        return static_cast<int64_t>(offsetOf(ExecutionStateField::Resume) + layoutOf(field).offset);
    };
    assembler.bind(*_unwoundExit);
    assembler.emit(Mnemonic::Cmp64RI8,
                   { physicalOperand(Gpr::Rax), immediate(static_cast<int64_t>(StubResumed)) });
    assembler.jumpTo(pendingExit(FramePhase::Body), ConditionCode::NotEqual);
    assembler.emit(Mnemonic::Mov32RM,
                   { physicalOperand(Gpr::Rax), at(Gpr::R15, resume(ResumeTargetField::PhysicalFrames)) });
    emitShadowStackPop(assembler);
    assembler.emit(Mnemonic::Mov64RM,
                   { physicalOperand(Gpr::Rbp), at(Gpr::R15, resume(ResumeTargetField::FramePointer)) });
    assembler.emit(Mnemonic::Mov64RM,
                   { physicalOperand(Gpr::Rsp), at(Gpr::R15, resume(ResumeTargetField::StackPointer)) });
    assembler.emit(Mnemonic::Mov64RM,
                   { physicalOperand(Gpr::Rax), at(Gpr::R15, resume(ResumeTargetField::LandingPad)) });
    assembler.emit(Mnemonic::RexWJmp64R, { physicalOperand(Gpr::Rax) });
}

CodeLabel FunctionEmitter::trapSiteOf(TrapCode code,
                                      FramePhase phase,
                                      std::optional<PhysicalRegister> countdown)
{
    for (auto const& site: _trapSites)
        if (site.code == code && site.phase == phase && site.countdown == countdown)
            return site.label;
    _trapSites.push_back(
        TrapSite { .phase = phase, .code = code, .countdown = countdown, .label = _assembler->label() });
    return _trapSites.back().label;
}

void FunctionEmitter::prologue()
{
    enterFrame(*this);
}

namespace
{
    /// The bytes of the frame below the saved frame pointer: what the prologue allocates.
    [[nodiscard]] uint64_t bodyBytesOf(machine::FrameLayout const& frame) noexcept
    {
        auto const above = uint64_t { X64StackRule.returnAddressBytes } + X64StackRule.framePointerBytes;
        ISOLINE_INVARIANT(frame.totalBytes >= above);
        return frame.totalBytes - above;
    }

    /// The callee-saved General registers @p frame saves, in register order: each pushed below the saved
    /// frame pointer, so the first lies just below it, at the top of the frame body.
    [[nodiscard]] std::pmr::vector<PhysicalRegister> savedRegistersOf(machine::FrameLayout const& frame,
                                                                      std::pmr::memory_resource& memory)
    {
        Require(frame.calleeSaved.countIn(RegisterClass::Float) == 0); // the internal convention saves no XMM
        auto saved = std::pmr::vector<PhysicalRegister> { &memory };
        for (auto const& row: RegisterTable)
            if (row.reg.registerClass == RegisterClass::General && frame.calleeSaved.contains(row.reg))
                saved.push_back(row.reg);
        return saved;
    }

    /// The registers the prologue pushes below the saved frame pointer, in push order: r14 into the context
    /// slot of a module that reloads its context (ContextLayout.hpp's contextSlot(), [rbp − 8], P5b Decision
    /// D7), then the callee-saved ones (savedRegistersOf()). The epilogue pops them in reverse.
    [[nodiscard]] std::pmr::vector<PhysicalRegister> pushedRegistersOf(machine::FrameLayout const& frame,
                                                                       std::pmr::memory_resource& memory)
    {
        static_assert(contextSlot(machine::Architecture::X64).frameOffset
                          == -static_cast<int32_t>(X64StackRule.savedRegisterBytes[0]),
                      "x86-64's context slot is the first push below the saved rbp");
        auto pushed = std::pmr::vector<PhysicalRegister> { &memory };
        if (frame.contextSlotBytes != 0)
            pushed.push_back(physical(Gpr::R14));
        std::ranges::copy(savedRegistersOf(frame, memory), std::back_inserter(pushed));
        return pushed;
    }

    /// The bytes @p count pushes of General registers take.
    [[nodiscard]] uint64_t pushedBytesOf(std::size_t count) noexcept
    {
        return uint64_t { X64StackRule.savedRegisterBytes[0] } * count;
    }

    /// The operand of physical General @p reg.
    [[nodiscard]] constexpr MachineOperand gpr(Gpr reg) noexcept
    {
        return physicalOperand(reg);
    }

} // namespace

namespace
{
    /// Records the exit frame before a stub call that may walk the frames (P5b Decision D17): rbp, and the
    /// return address at @p returnAddress, a site of the code, rip-relative through rax, which the stub's
    /// call loads the stub table into next.
    void recordExitFrame(Assembler& assembler, CodeLabel returnAddress)
    {
        auto const constants = std::array { returnAddress };
        auto const address = std::array { physicalOperand(Gpr::Rax),
                                          MachineOperand { machine::ConstantOperand { .slot = 0 } } };
        assembler.emit(Mnemonic::Lea64RM, address, constants);
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::R15, offsetOf(ExecutionStateField::ExitReturnAddress)), physicalOperand(Gpr::Rax) });
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::R15, offsetOf(ExecutionStateField::ExitFramePointer)), physicalOperand(Gpr::Rbp) });
    }

    /// Calls stub @p stub through the stub table, its arguments in place already: `mov rax, [r15 + stubs];
    /// call [rax + 8 * stub]`, its status then in rax.
    void callStubEntry(Assembler& assembler, RuntimeStub stub)
    {
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::Stubs)) });
        assembler.emit(Mnemonic::Call64M,
                       { at(Gpr::Rax,
                            static_cast<int64_t>(std::to_underlying(stub))
                                * static_cast<int64_t>(sizeof(void const*))) });
    }

    /// A value a stub call made at encode time passes: a register's, or an immediate.
    struct StubArgument
    {
        std::optional<Gpr> reg {}; ///< The register holding it; none for an immediate.
        int64_t value = 0;         ///< The immediate.
    };

    /// How a stub call made at encode time may unwind (P5b Decisions D15, D17): one that does records the
    /// exit frame first, and takes Resume.
    struct StubUnwinding
    {
        /// The return address the exit frame records, a site of the code: the call's own where none.
        std::optional<CodeLabel> exit {};
        /// The instruction whose site the call's own return address is; none where it is no site.
        std::optional<uint32_t> site {};
    };

    /// A call of @p stub under the host convention with @p arguments (the state, the context, then the
    /// stub's operands), its status in rax, a failed one to the trap exit through @p phase's pending exit;
    /// one that may unwind (@p unwinding) records the exit frame first, and a failed status goes on to the
    /// resume sequence's test instead (FunctionEmitter::unwoundExit()). Every register the host convention
    /// clobbers is free: the instruction this belongs to declared them.
    void callStubNow(FunctionEmitter& emitter,
                     RuntimeStub stub,
                     std::span<StubArgument const> arguments,
                     FramePhase phase,
                     std::optional<StubUnwinding> unwinding)
    {
        auto& assembler = emitter.assembler();
        auto const& host = emitter.conventions().host;
        auto const parameters = std::pmr::vector<Type>(arguments.size(), Type::I64, &emitter.memory());
        auto const results = std::array { Type::I64, Type::I64 };
        auto const assignment = machine::assignCall(host, parameters, results, emitter.memory());
        auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
        auto const resultArea = assignment.arguments.memoryBytes;
        for (auto const [index, argument]: core::views::enumerate(arguments))
        {
            auto const& location = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
            // Every encode-time stub takes at most three arguments, which every host convention passes in
            // registers, a hidden result pointer included.
            auto const* reg = std::get_if<PhysicalRegister>(&location);
            Require(reg != nullptr);
            if (argument.reg)
                assembler.emit(Mnemonic::Mov64RR, { operandOf(*reg), gpr(*argument.reg) });
            else
                assembler.emit(Mnemonic::Mov64RI, { operandOf(*reg), immediate(argument.value) });
        }
        if (hidden != 0)
        {
            auto const* pointer = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
            Require(pointer != nullptr); // both host conventions pass it in a register
            assembler.emit(Mnemonic::Lea64RM, { operandOf(*pointer), at(Gpr::Rsp, resultArea) });
        }
        // Only the body's stubs may unwind: the resume sequence leaves through the body's pending exit, which
        // a stub before the frame is built must not take.
        Require(!unwinding || phase == FramePhase::Body);
        auto const returned = assembler.label();
        if (unwinding)
            recordExitFrame(assembler, unwinding->exit.value_or(returned));
        callStubEntry(assembler, stub);
        assembler.bind(returned);
        if (unwinding && unwinding->site)
            recordReturnAddress(emitter, *unwinding->site);
        if (hidden != 0)
            assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rsp, resultArea) });
        assembler.emit(Mnemonic::Test64RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
        assembler.jumpTo(unwinding ? emitter.unwoundExit() : emitter.pendingExit(phase),
                         ConditionCode::NotEqual);
    }
} // namespace

namespace
{
    /// Whether the prologue runs one of the entry's steps.
    enum class EntryStep : uint8_t
    {
        Skipped, ///< It does not: the function's IR has none where the prologue runs it.
        Runs,    ///< It does.
    };

    /// What the Entry pseudo-instruction asks of the prologue.
    struct EntrySteps
    {
        EntryStep poll = EntryStep::Skipped; ///< The FunctionEntry poll.
        EntryFrame frame = EntryFrame::None; ///< The depth and the stack values.
        uint64_t frameCost = 0;              ///< The stack values charged.
    };

    /// The Entry pseudo-instruction of @p function, first in its entry block; none without one.
    [[nodiscard]] std::optional<EntrySteps> entryOf(machine::MachineFunction const& function) noexcept
    {
        auto const instructions = function.instructions(machine::BlockId { 0 });
        if (instructions.empty() || function.instruction(instructions[0]).opcode != opcodeOf(Pseudo::Entry))
            return std::nullopt;
        auto const operands = function.operands(instructions[0]);
        auto const stepOf = [&](std::size_t position) {
            return immediateOf(operands[position]) != 0 ? EntryStep::Runs : EntryStep::Skipped;
        };
        return EntrySteps { .poll = stepOf(0),
                            .frame = static_cast<EntryFrame>(immediateOf(operands[1])),
                            .frameCost = static_cast<uint64_t>(immediateOf(operands[2])) };
    }

    /// The width of the execution state's counter @p field, from its row of the context layout: what an
    /// adjustment of it reads and writes, so that no width is written down twice.
    [[nodiscard]] constexpr IntegerWidth counterWidthOf(ExecutionStateField field) noexcept
    {
        auto const bytes = layoutOf(field).size;
        ISOLINE_INVARIANT(bytes == 4 || bytes == 8);
        return bytes == 4 ? IntegerWidth::Bits32 : IntegerWidth::Bits64;
    }

    static_assert(counterWidthOf(ExecutionStateField::StepsLeft) == IntegerWidth::Bits64
                      && counterWidthOf(ExecutionStateField::CallDepthLeft) == IntegerWidth::Bits32
                      && counterWidthOf(ExecutionStateField::StackValuesLeft) == IntegerWidth::Bits64,
                  "the counters the prologue adjusts, at their layout rows' widths");

    /// The execution state's @p field, at its layout row's width (counterWidthOf()), adjusted in place by
    /// @p amount at encode time, the amount in @p scratch past INT32_MAX.
    void adjustStateNow(Assembler& assembler,
                        ExecutionStateField field,
                        CounterAdjustment adjustment,
                        uint64_t amount,
                        Gpr scratch)
    {
        auto const step = counterStepOf(counterWidthOf(field), adjustment, amount);
        auto const counter = at(Gpr::R15, offsetOf(field));
        if (step.immediate)
        {
            assembler.emit(step.mnemonic, { counter, immediate(*step.immediate) });
            return;
        }
        assembler.emit(Mnemonic::Mov64RI, { gpr(scratch), immediate(static_cast<int64_t>(amount)) });
        assembler.emit(step.mnemonic, { counter, gpr(scratch) });
    }

    /// The stored countdown decremented and tested at once: a countdown of 0 borrows to @p exhausted, whose
    /// path undoes the borrow (undoStoredCountdown()) before the slow path reads it.
    void chargeStoredCountdown(Assembler& assembler, CodeLabel exhausted)
    {
        adjustStateNow(assembler, ExecutionStateField::StepsLeft, CounterAdjustment::Subtract, 1, Gpr::Rax);
        assembler.jumpTo(exhausted, ConditionCode::Below);
    }

    /// The borrow chargeStoredCountdown() took at @p exhausted undone, so that no reader sees it wrap.
    void undoStoredCountdown(Assembler& assembler, CodeLabel exhausted)
    {
        assembler.bind(exhausted);
        adjustStateNow(assembler, ExecutionStateField::StepsLeft, CounterAdjustment::Add, 1, Gpr::Rax);
    }

    /// The FunctionEntry poll's fast path on the stored countdown, through rax (no argument register of the
    /// internal convention), its slow path (entrySlowPath()) out of line.
    void entryPoll(FunctionEmitter& emitter)
    {
        auto& assembler = emitter.assembler();
        auto const slow = assembler.label();
        auto const resume = assembler.label();
        auto const exhausted = assembler.label();
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
        assembler.emit(Mnemonic::Cmp8MI, { at(Gpr::Rax), immediate(0) });
        assembler.jumpTo(slow, ConditionCode::NotEqual);
        chargeStoredCountdown(assembler, exhausted);
        assembler.bind(resume);
        emitter.defer(OutOfLinePath { .kind = OutOfLinePath::Kind::EntryPoll,
                                      .label = slow,
                                      .resume = resume,
                                      .exhausted = exhausted });
    }

    /// The call depth, then the stack values, each charged in place and trapping CallStackExhausted at
    /// @p exhausted on a borrow (whose exit restores both), the cost in rax past INT32_MAX.
    void entryCharge(FunctionEmitter& emitter, uint64_t frameCost, CodeLabel exhausted)
    {
        auto& assembler = emitter.assembler();
        adjustStateNow(
            assembler, ExecutionStateField::CallDepthLeft, CounterAdjustment::Subtract, 1, Gpr::Rax);
        assembler.jumpTo(exhausted, ConditionCode::Below);
        adjustStateNow(assembler,
                       ExecutionStateField::StackValuesLeft,
                       CounterAdjustment::Subtract,
                       frameCost,
                       Gpr::Rax);
        assembler.jumpTo(exhausted, ConditionCode::Below);
    }

    /// r14, the context of the dispatch row at r10, as the speculation policy and the compile choose
    /// (rowContextEntryOf()): AlwaysLoaded loads it; SameInstanceKept moves it only where it differs, so that
    /// nothing a same-instance callee derives from r14 waits on the row's load (#396).
    void enterRowContext(FunctionEmitter& emitter)
    {
        auto& assembler = emitter.assembler();
        auto const context = at(Gpr::R10, offsetOf(FunctionDispatchField::Context));
        auto const& function = emitter.function();
        auto const entry = rowContextEntryOf(function.speculationBarrier(), function.rowContextEntry());
        auto const same = assembler.label();
        if (entry == RowContextEntry::SameInstanceKept)
        {
            assembler.emit(Mnemonic::Cmp64RM, { gpr(Gpr::R14), context });
            assembler.jumpTo(same, ConditionCode::Equal);
        }
        assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::R14), context });
        assembler.bind(same);
    }

    /// entryCharge()'s test alone, for a frame only checked: the depth left against 0 and the stack values
    /// left against the cost, through rax, CallStackExhausted at @p exhausted exactly where the charge would
    /// borrow. No store: a leaf's charge and its release would be four updates of two words that every call
    /// waits on in turn (#396).
    void entryCheck(FunctionEmitter& emitter, uint64_t frameCost, CodeLabel exhausted)
    {
        auto& assembler = emitter.assembler();
        assembler.emit(Mnemonic::Mov32RM,
                       { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::CallDepthLeft)) });
        assembler.emit(Mnemonic::Test32RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
        assembler.jumpTo(exhausted, ConditionCode::Equal);
        assembler.emit(Mnemonic::Mov64RI, { gpr(Gpr::Rax), immediate(static_cast<int64_t>(frameCost)) });
        assembler.emit(Mnemonic::Cmp64RM,
                       { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::StackValuesLeft)) });
        assembler.jumpTo(exhausted, ConditionCode::Above);
    }

    /// The bytes a slot keeping @p reg around a stub call takes: a Float register whole, 16 bytes (movaps, so
    /// that no lane is lost), a General one 8.
    [[nodiscard]] constexpr uint64_t keptSlotBytes(PhysicalRegister reg) noexcept
    {
        return reg.registerClass == RegisterClass::Float ? 16 : 8;
    }

    /// @p bytes rounded up to the stack's alignment.
    [[nodiscard]] constexpr uint64_t alignedToStack(uint64_t bytes) noexcept
    {
        auto const alignment = uint64_t { X64StackRule.alignment };
        return (bytes + alignment - 1) / alignment * alignment;
    }

    /// The bytes a PollSlow call keeping @p kept takes below the stack pointer: the host's outgoing area for
    /// it, aligned, then a slot per register (the Float ones first, each at an aligned offset), aligned.
    [[nodiscard]] uint64_t keptAroundStubBytes(CallConventions const& conventions,
                                               std::span<PhysicalRegister const> kept,
                                               std::pmr::memory_resource& memory)
    {
        auto bytes = alignedToStack(stubOutgoingBytes(conventions.host, 1, memory));
        for (auto const reg: kept)
            bytes += keptSlotBytes(reg);
        return alignedToStack(bytes);
    }

    /// Calls PollSlow for @p site with every register of @p kept kept on the stack around it: what a slow
    /// path out of line runs, whose caller expects those registers unchanged. Float registers go first, so
    /// that each of their 16-byte slots is aligned; a failed status leaves for the pending exit of @p phase,
    /// the range the path lies in, which restores the stack from the frame.
    void callPollSlowKeeping(FunctionEmitter& emitter,
                             std::span<PhysicalRegister const> kept,
                             int64_t site,
                             FramePhase phase)
    {
        auto& assembler = emitter.assembler();
        auto const bytes = keptAroundStubBytes(emitter.conventions(), kept, emitter.memory());
        auto const outgoing =
            alignedToStack(stubOutgoingBytes(emitter.conventions().host, 1, emitter.memory()));
        auto const forEachSlot = [&](auto const& visit) {
            auto offset = static_cast<int64_t>(outgoing);
            for (auto const registerClass: { RegisterClass::Float, RegisterClass::General })
                for (auto const reg: kept)
                    if (reg.registerClass == registerClass)
                    {
                        visit(reg, at(Gpr::Rsp, offset));
                        offset += static_cast<int64_t>(keptSlotBytes(reg));
                    }
        };
        assembler.emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(static_cast<int64_t>(bytes)) });
        forEachSlot([&](PhysicalRegister reg, MachineOperand const& slot) {
            assembler.emit(reg.registerClass == RegisterClass::Float ? Mnemonic::MovapsMR : Mnemonic::Mov64MR,
                           { slot, operandOf(reg) });
        });
        auto const arguments =
            std::to_array<StubArgument>({ { .reg = Gpr::R15 }, { .reg = Gpr::R14 }, { .value = site } });
        callStubNow(emitter, RuntimeStub::PollSlow, arguments, phase, std::nullopt);
        forEachSlot([&](PhysicalRegister reg, MachineOperand const& slot) {
            assembler.emit(reg.registerClass == RegisterClass::Float ? Mnemonic::MovapsRM : Mnemonic::Mov64RM,
                           { operandOf(reg), slot });
        });
        assembler.emit(Mnemonic::Add64RI, { gpr(Gpr::Rsp), immediate(static_cast<int64_t>(bytes)) });
    }

    /// The registers the FunctionEntry poll's slow path keeps: every argument register of the internal
    /// convention, which still hold the arguments before the frame.
    [[nodiscard]] std::pmr::vector<PhysicalRegister> entryKeptRegisters(CallConventions const& conventions,
                                                                        std::pmr::memory_resource& memory)
    {
        auto kept = std::pmr::vector<PhysicalRegister> { &memory };
        std::ranges::copy(conventions.internal.integerArguments, std::back_inserter(kept));
        std::ranges::copy(conventions.internal.floatArguments, std::back_inserter(kept));
        return kept;
    }

    /// The bytes the entry poll's slow path takes below the saved frame pointer (callPollSlowKeeping()).
    [[nodiscard]] uint64_t entrySaveBytes(CallConventions const& conventions,
                                          std::pmr::memory_resource& memory)
    {
        return keptAroundStubBytes(conventions, entryKeptRegisters(conventions, memory), memory);
    }
} // namespace

std::pmr::vector<PhysicalRegister> pollKeptRegisters(CallConventions const& conventions,
                                                     std::pmr::memory_resource& memory)
{
    auto kept = std::pmr::vector<PhysicalRegister> { &memory };
    machine::forEachCallerSaved(
        conventions.host, AllocatableGeneral, conventions.floats, [&](PhysicalRegister reg) {
            if (SafepointConvention.calleeSaved.contains(reg))
                kept.push_back(reg);
        });
    return kept;
}

uint64_t pollPathBytes(CallConventions const& conventions, std::pmr::memory_resource& memory)
{
    return keptAroundStubBytes(conventions, pollKeptRegisters(conventions, memory), memory);
}

uint64_t entryPathBytes(CallConventions const& conventions, std::pmr::memory_resource& memory)
{
    return uint64_t { X64StackRule.returnAddressBytes } + X64StackRule.framePointerBytes
           + entrySaveBytes(conventions, memory);
}

void entrySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    // Before the frame: the arguments are still in their registers, which the host call would clobber, so
    // they are kept on the reserve around it (16-aligned: the prologue pushed rbp onto a call's 8 bytes).
    auto& assembler = emitter.assembler();
    undoStoredCountdown(assembler, path.exhausted);
    assembler.bind(path.label);
    callPollSlowKeeping(emitter,
                        entryKeptRegisters(emitter.conventions(), emitter.memory()),
                        static_cast<int64_t>(std::to_underlying(runtime::PollSite::FunctionEntry)),
                        FramePhase::PreFrame);
    assembler.jumpTo(path.resume);
}

void allocateStack(Assembler& assembler, StackAllocation allocation, Gpr counter, Gpr cursor)
{
    Require(counter != cursor && counter != Gpr::Rsp && cursor != Gpr::Rsp);
    // Past a page, every page is touched first, a page at a time from the top, through the cursor. The last
    // touch is then the frame's top (push rbp) or the loop's last page, and the rest plus what lies below it
    // must stay within a page of it, else the new rsp is touched as well.
    auto const bytes = allocation.bytes;
    auto const pages = bytes > ProbePageBytes ? bytes / ProbePageBytes : 0;
    auto const rest = bytes - (pages * ProbePageBytes);
    if (pages != 0)
    {
        assembler.emit(Mnemonic::Mov64RI, { gpr(counter), immediate(static_cast<int64_t>(pages)) });
        assembler.emit(Mnemonic::Mov64RR, { gpr(cursor), gpr(Gpr::Rsp) });
        auto const probe = assembler.label();
        assembler.bind(probe);
        assembler.emit(Mnemonic::Sub64RI, { gpr(cursor), immediate(static_cast<int64_t>(ProbePageBytes)) });
        assembler.emit(Mnemonic::Test64MR, { at(cursor), gpr(cursor) });
        assembler.emit(Mnemonic::Dec64R, { gpr(counter) });
        assembler.jumpTo(probe, ConditionCode::NotEqual);
    }
    if (bytes > Int32Maximum)
    {
        assembler.emit(Mnemonic::Mov64RI, { gpr(counter), immediate(static_cast<int64_t>(bytes)) });
        assembler.emit(Mnemonic::Sub64RR, { gpr(Gpr::Rsp), gpr(counter) });
    }
    else if (bytes != 0)
        assembler.emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(static_cast<int64_t>(bytes)) });
    if (rest != 0 && rest + allocation.below > ProbePageBytes)
        assembler.emit(Mnemonic::Test64MR, { at(Gpr::Rsp), gpr(Gpr::Rsp) });
}

void releaseStack(Assembler& assembler, uint64_t allocated, int64_t framePointerAbove)
{
    if (allocated > Int32Maximum)
        assembler.emit(Mnemonic::Lea64RM, { gpr(Gpr::Rsp), at(Gpr::Rbp, -framePointerAbove) });
    else if (allocated != 0)
        assembler.emit(Mnemonic::Add64RI, { gpr(Gpr::Rsp), immediate(static_cast<int64_t>(allocated)) });
}

void enterFrame(FunctionEmitter& emitter)
{
    auto& assembler = emitter.assembler();
    auto& buffer = assembler.buffer();
    auto const body = bodyBytesOf(emitter.frame());
    auto const pushed = pushedRegistersOf(emitter.frame(), emitter.memory());
    // Each instruction that builds the frame is recorded as it is emitted (FrameDescription.hpp): the frame
    // pointer is established at once, the callee-saved registers are pushed below it (so the unwinder pops
    // them; Windows can describe no save below a frame pointer established before it), then the rest of the
    // frame is allocated. First the landing pad of an indirect call: call_indirect and the adapters reach a
    // function through a register (IBT; a NOP where it is off).
    buffer.recordFrame(ReturnAddressSigning::None);
    assembler.emit(Mnemonic::Endbr64, {});
    assembler.emit(Mnemonic::Push64R, { gpr(Gpr::Rbp) });
    buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
    assembler.emit(Mnemonic::Mov64RR, { gpr(Gpr::Rbp), gpr(Gpr::Rsp) });
    buffer.recordUnwind(UnwindOperation::SetFramePointer, std::to_underlying(Gpr::Rbp), 0);
    // Every exit before the pushes is a pre-frame one (FramePhase::PreFrame).
    auto const exhausted =
        emitter.trapSiteOf(TrapCode::CallStackExhausted, FramePhase::PreFrame, std::nullopt);
    // The callee's entry in the reference's order: the FunctionEntry poll, the call depth, the stack values,
    // and only then the native stack (P5 Decision "Native stack limit"). Until the frame is allocated they
    // run on the StubReserveBytes every caller's native check kept free below its own frame
    // (entryPathBytes()).
    if (auto const entry = entryOf(emitter.function()))
    {
        if (entry->poll == EntryStep::Runs)
            entryPoll(emitter);
        if (entry->frame == EntryFrame::Charge)
            entryCharge(emitter, entry->frameCost, exhausted);
        else if (entry->frame == EntryFrame::Check)
            entryCheck(emitter, entry->frameCost, exhausted);
    }
    // The native stack check, before anything is allocated: rsp must stay at or above the limit plus (reserve
    // + body). The floor is the limit with the reserve folded in (ExecutionState::nativeStackFloor), an
    // address of the thread's stack (nativeStackFloorOf()), so adding a body that fits an imm32 never wraps,
    // and an rsp below the body is below the sum too: floor + body, then one compare; no body, rsp against
    // the floor in memory. A larger body takes rsp − body, a borrow included, against the floor. rax and r11
    // carry no argument of the internal convention.
    // A frame only checked, and small, needs no check of its own (machine::UncheckedLeafFrameBytes).
    auto const steps = entryOf(emitter.function());
    if (!steps || steps->frame != EntryFrame::Check || body > machine::UncheckedLeafFrameBytes
        || !emitter.function().callSites().empty())
    {
        auto const floor = at(Gpr::R15, offsetOf(ExecutionStateField::NativeStackFloor));
        if (body == 0)
            assembler.emit(Mnemonic::Cmp64RM, { gpr(Gpr::Rsp), floor });
        else if (body <= Int32Maximum)
        {
            assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), floor });
            assembler.emit(body <= Int8Maximum ? Mnemonic::Add64RI8 : Mnemonic::Add64RI,
                           { gpr(Gpr::Rax), immediate(static_cast<int64_t>(body)) });
            assembler.emit(Mnemonic::Cmp64RR, { gpr(Gpr::Rsp), gpr(Gpr::Rax) });
        }
        else
        {
            assembler.emit(Mnemonic::Mov64RR, { gpr(Gpr::Rax), gpr(Gpr::Rsp) });
            assembler.emit(Mnemonic::Mov64RI, { gpr(Gpr::R11), immediate(static_cast<int64_t>(body)) });
            assembler.emit(Mnemonic::Sub64RR, { gpr(Gpr::Rax), gpr(Gpr::R11) });
            assembler.jumpTo(exhausted, ConditionCode::Below);
            assembler.emit(Mnemonic::Cmp64RM, { gpr(Gpr::Rax), floor });
        }
        assembler.jumpTo(exhausted, ConditionCode::Below);
    }
    for (auto const reg: pushed)
    {
        assembler.emit(Mnemonic::Push64R, { operandOf(reg) });
        buffer.recordUnwind(UnwindOperation::PushNonvolatile, reg.number, 0);
    }
    // Below the frame: a poll's slow path (pollPathBytes()), and a call's return address under it.
    auto const below =
        pollPathBytes(emitter.conventions(), emitter.memory()) + X64StackRule.returnAddressBytes;
    auto const rest = body - pushedBytesOf(pushed.size());
    // rax and r11 carry no argument of the internal convention, and the native check is done with them.
    allocateStack(assembler, StackAllocation { .bytes = rest, .below = below }, Gpr::R11, Gpr::Rax);
    if (rest != 0)
        buffer.recordUnwind(x86AllocationOf(rest), 0, static_cast<uint32_t>(rest));
}

void leaveFrame(FunctionEmitter& emitter, uint32_t popped)
{
    // The canonical epilogue an unwinder recognizes: rsp back to the pushes (the body's rsp is fixed,
    // frameBodyBytes(), so from rsp itself); the pops; ret, which pops the function's own stack arguments too
    // under the internal convention (callee-pop, P5b Decision D7).
    auto& assembler = emitter.assembler();
    auto const pushed = pushedRegistersOf(emitter.frame(), emitter.memory());
    auto const pushedBytes = pushedBytesOf(pushed.size());
    releaseStack(assembler, bodyBytesOf(emitter.frame()) - pushedBytes, static_cast<int64_t>(pushedBytes));
    for (auto const reg: pushed | std::views::reverse)
        assembler.emit(Mnemonic::Pop64R, { operandOf(reg) });
    assembler.emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
    if (popped == 0)
        assembler.emit(Mnemonic::Ret, {});
    else
        assembler.emit(Mnemonic::RetI16, { immediate(popped) });
}

namespace
{
    /// What follows a call of a Wasm function: the stack arguments it popped (@p popped bytes, callee-pop,
    /// P5b Decision D7) subtracted again, so that the frame's bottom is where every call leaves from; then,
    /// in a module that reloads its context, r14 from the context slot (a cross-instance tail call may have
    /// returned with another instance's), unless the callee returns with the caller's (@p onReturn Kept).
    void afterWasmCall(FunctionEmitter& emitter, uint32_t popped, machine::ContextOnReturn onReturn)
    {
        auto& assembler = emitter.assembler();
        if (popped != 0)
            assembler.emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(popped) });
        if (emitter.function().contextReload() == machine::ContextReload::AfterEveryCall
            && onReturn == machine::ContextOnReturn::MayDiffer)
            assembler.emit(
                Mnemonic::Mov64RM,
                { gpr(Gpr::R14), at(Gpr::Rbp, contextSlot(machine::Architecture::X64).frameOffset) });
    }

    /// The callee-saved registers the prologue pushed, restored from their slots by mov (a tail call's step
    /// 2, P5b Decision D7: never pop, which would move rsp off the frame's bottom). The context slot's r14 is
    /// not: the callee's context is the row's, or this one, already in r14.
    void restoreSavedRegisters(FunctionEmitter& emitter)
    {
        auto& assembler = emitter.assembler();
        auto const& frame = emitter.frame();
        auto const above = static_cast<int64_t>(frame.contextSlotBytes);
        for (auto const [index, reg]: core::views::enumerate(savedRegistersOf(frame, emitter.memory())))
            assembler.emit(
                Mnemonic::Mov64RM,
                { operandOf(reg),
                  at(Gpr::Rbp,
                     -above - static_cast<int64_t>(pushedBytesOf(static_cast<std::size_t>(index) + 1))) });
    }

    /// A tail call's operands, read off its pseudo-instruction.
    struct TailOperands
    {
        Pseudo pseudo = Pseudo::TailCallDirect;  ///< TailCallDirect or TailCallDispatched.
        std::optional<std::size_t> codeIndex {}; ///< TailCallDirect's callee.
        TailJump jump = TailJump::Register;      ///< How it reaches the callee.
        uint32_t incoming = 0;                   ///< The function's own stack-argument bytes.
        uint32_t outgoing = 0;                   ///< The callee's.
    };

    [[nodiscard]] TailOperands tailOperandsOf(FunctionEmitter const& emitter, uint32_t instruction)
    {
        auto const operands = emitter.function().operands(instruction);
        auto const pseudo = pseudoOf(emitter.function().instruction(instruction).opcode);
        Require(pseudo == Pseudo::TailCallDirect || pseudo == Pseudo::TailCallDispatched);
        // The two areas' bytes follow the operands that name the callee.
        auto const bytes =
            tailCalleeOperands(*pseudo == Pseudo::TailCallDirect ? TailDirectLead : TailDispatchedLead);
        auto tail = TailOperands { .pseudo = *pseudo,
                                   .incoming = static_cast<uint32_t>(immediateOf(operands[bytes])),
                                   .outgoing = static_cast<uint32_t>(immediateOf(operands[bytes + 1])) };
        if (*pseudo == Pseudo::TailCallDirect)
        {
            tail.codeIndex = static_cast<std::size_t>(immediateOf(operands[0]));
            tail.jump = static_cast<TailJump>(immediateOf(operands[1]));
            Require(*tail.codeIndex < emitter.labels().functions.size());
        }
        return tail;
    }

    /// The callee's stack arguments, from the outgoing area at rsp to their place above the frame link at
    /// rbp, a word at a time through rax (no argument register of the internal convention). Both areas are
    /// disjoint wherever this runs (tailCall(), tailShufflePath()), so the order is free.
    void moveStackArguments(Assembler& assembler, uint32_t outgoing)
    {
        auto const link = int64_t { X64StackRule.returnAddressBytes } + X64StackRule.framePointerBytes;
        for (auto const word: std::views::iota(int64_t { 0 }, int64_t { outgoing } / 8))
        {
            assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rsp, 8 * word) });
            assembler.emit(Mnemonic::Mov64MR, { at(Gpr::Rbp, link + (8 * word)), gpr(Gpr::Rax) });
        }
    }

    /// The canonical epilogue's jumping form a tail call leaves by (P5b Decision D7 step 6): `lea rsp, [rbp];
    /// pop rbp`, then `jmp rel32` to another function, or `rex.w jmp r11`: a row's code, or the function's
    /// own entry, loaded into r11 first.
    void leaveByJump(FunctionEmitter& emitter, TailOperands const& tail)
    {
        auto& assembler = emitter.assembler();
        auto const& functions = emitter.labels().functions;
        if (tail.codeIndex && tail.jump == TailJump::Register)
        {
            auto const operands =
                std::array { gpr(Gpr::R11), MachineOperand { machine::ConstantOperand { .slot = 0 } } };
            assembler.emit(Mnemonic::Lea64RM, operands, std::span { &functions[*tail.codeIndex], 1 });
        }
        assembler.emit(Mnemonic::Lea64RM, { gpr(Gpr::Rsp), at(Gpr::Rbp, 0) });
        assembler.emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
        if (tail.codeIndex && tail.jump == TailJump::Relative)
            assembler.jumpTo(functions[*tail.codeIndex]);
        else
            assembler.emit(Mnemonic::RexWJmp64R, { gpr(Gpr::R11) });
    }
} // namespace

void tailCall(FunctionEmitter& emitter, uint32_t instruction)
{
    auto& assembler = emitter.assembler();
    auto const tail = tailOperandsOf(emitter, instruction);
    if (tail.pseudo == Pseudo::TailCallDispatched)
    {
        // r10 holds the row (callDispatched()'s); a host row's path calls it with the frame as it is, so it
        // comes before the restores.
        auto const host = assembler.label();
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(Gpr::R11), at(Gpr::R10, offsetOf(FunctionDispatchField::Code)) });
        assembler.emit(Mnemonic::Test64RR, { gpr(Gpr::R11), gpr(Gpr::R11) });
        assembler.jumpTo(host, ConditionCode::Equal);
        enterRowContext(emitter);
        emitter.defer(OutOfLinePath {
            .kind = OutOfLinePath::Kind::TailHostCall, .label = host, .instruction = instruction });
    }
    restoreSavedRegisters(emitter);
    if (tail.incoming != tail.outgoing)
    {
        // The link moves: its own code range (tailShufflePath()).
        auto const shuffle = assembler.label();
        assembler.jumpTo(shuffle);
        emitter.defer(OutOfLinePath {
            .kind = OutOfLinePath::Kind::TailShuffle, .label = shuffle, .instruction = instruction });
        return;
    }
    // The area keeps its size: the link stays, and the arguments land where the caller's caller left the
    // area.
    moveStackArguments(assembler, tail.outgoing);
    leaveByJump(emitter, tail);
}

void tailShufflePath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    auto& assembler = emitter.assembler();
    auto const tail = tailOperandsOf(emitter, path.instruction);
    // The areas are whole 16-byte units, so the link moves by a multiple of 16 and never overlaps its old
    // place. Its copy is written below the old link when the area grows (into the restored saves and the
    // spills), above it when it shrinks (into the stale incoming area); rbp then names it, which is what the
    // link-only range describes.
    auto const delta = int64_t { tail.incoming } - int64_t { tail.outgoing };
    Require(delta % 16 == 0 && delta != 0);
    assembler.bind(path.label);
    for (auto const word: { int64_t { 0 }, int64_t { 8 } })
    {
        assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rbp, word) });
        assembler.emit(Mnemonic::Mov64MR, { at(Gpr::Rbp, delta + word), gpr(Gpr::Rax) });
    }
    assembler.emit(Mnemonic::Lea64RM, { gpr(Gpr::Rbp), at(Gpr::Rbp, delta) });
    moveStackArguments(assembler, tail.outgoing);
    leaveByJump(emitter, tail);
}

namespace
{
    /// The site of Pseudo::Poll, PollCountdown or PollStored @p instruction: its immediate, past the
    /// registers it has (@p registers: the countdown, and the flag's address but for a PollCountdown).
    [[nodiscard]] runtime::PollSite pollSiteOf(FunctionEmitter& emitter,
                                               uint32_t instruction,
                                               std::optional<PollRegisters> const& registers)
    {
        auto const operands = emitter.function().operands(instruction);
        auto position = std::size_t { 0 };
        if (registers)
            position = registers->flag ? 2 : 1;
        return static_cast<runtime::PollSite>(immediateOf(operands[position]));
    }

    /// Whether a poll's fast path at @p site counts the countdown down: what its PollSiteTable row charges.
    /// An Atomic poll charges nothing, so it only tests the countdown (pollSlowAtZero()); the slow path's
    /// stub charges by the same row (StubCall::poll()).
    [[nodiscard]] constexpr bool chargesStep(runtime::PollSite site) noexcept
    {
        return runtime::PollSiteTable[static_cast<std::size_t>(site)].charge != runtime::StepCharge::None;
    }

    /// The fast path of a poll that charges nothing: to @p slow when the countdown (@p steps, or the stored
    /// one through rax) is 0, left as it is. An observed store lends 0 steps (PollGate::lend()), so its
    /// every poll still reaches the observer; an unobserved one at 0 asks the stub, which charges nothing
    /// and goes on.
    void pollSlowAtZero(Assembler& assembler, std::optional<PhysicalRegister> steps, CodeLabel slow)
    {
        auto const countdown = steps ? operandOf(*steps) : gpr(Gpr::Rax);
        if (!steps)
            assembler.emit(Mnemonic::Mov64RM,
                           { countdown, at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)) });
        assembler.emit(Mnemonic::Test64RR, { countdown, countdown });
        assembler.jumpTo(slow, ConditionCode::Equal);
    }
} // namespace

void poll(FunctionEmitter& emitter, uint32_t instruction, std::optional<PollRegisters> registers)
{
    // rax is what a poll clobbers (PollScratch, the Safepoint convention), so the fast path may use it; its
    // slow path keeps every other register the host call clobbers. A poll on the countdown has the flag's
    // address in a register (Operation::InterruptFlagAddress), which a loop keeps; a stored poll loads it.
    auto& assembler = emitter.assembler();
    auto const slow = assembler.label();
    auto const resume = assembler.label();
    auto const exhausted = assembler.label();
    auto const steps = registers.transform([](PollRegisters const& both) { return both.steps; });
    auto const site = pollSiteOf(emitter, instruction, registers);
    // A PollCountdown tests no flag: a callee's entry poll covers it (translation/BackEdgePolls.hpp).
    if (!registers || registers->flag)
    {
        if (registers)
            assembler.emit(Mnemonic::Cmp8MI, { at(static_cast<Gpr>(registers->flag->number)), immediate(0) });
        else
        {
            assembler.emit(Mnemonic::Mov64RM,
                           { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
            assembler.emit(Mnemonic::Cmp8MI, { at(Gpr::Rax), immediate(0) });
        }
        assembler.jumpTo(slow, ConditionCode::NotEqual);
    }
    // A site that charges nothing (an Atomic poll) goes slow at a countdown of 0 without borrowing.
    if (!chargesStep(site))
        pollSlowAtZero(assembler, steps, slow);
    else
    {
        if (steps)
        {
            // Decremented and tested at once: a countdown of 0 borrows, and its slow path undoes the borrow
            // before it stores the countdown, so no reader sees it wrap.
            assembler.emit(Mnemonic::Sub64RI8, { operandOf(*steps), immediate(1) });
            assembler.jumpTo(exhausted, ConditionCode::Below);
        }
        else
            chargeStoredCountdown(assembler, exhausted);
    }
    assembler.bind(resume);
    emitter.defer(OutOfLinePath { .kind = OutOfLinePath::Kind::PollSlow,
                                  .label = slow,
                                  .resume = resume,
                                  .exhausted = exhausted,
                                  .instruction = instruction,
                                  .pollSite = site,
                                  .reg = steps });
}

void pollSlowPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    auto& assembler = emitter.assembler();
    auto const site = path.pollSite;
    // The borrow poll() took undone, at the entry an exhausted countdown takes; a site charging nothing took
    // none.
    if (chargesStep(site))
    {
        if (path.reg)
        {
            assembler.bind(path.exhausted);
            assembler.emit(Mnemonic::Add64RI8, { operandOf(*path.reg), immediate(1) });
        }
        else
            undoStoredCountdown(assembler, path.exhausted);
    }
    assembler.bind(path.label);
    auto const stepsLeft = at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft));
    if (path.reg)
        assembler.emit(Mnemonic::Mov64MR, { stepsLeft, operandOf(*path.reg) });
    // The countdown is reloaded after the kept registers are restored, since it may be one of them.
    callPollSlowKeeping(emitter,
                        pollKeptRegisters(emitter.conventions(), emitter.memory()),
                        static_cast<int64_t>(std::to_underlying(site)),
                        FramePhase::Body);
    if (path.reg)
        assembler.emit(Mnemonic::Mov64RM, { operandOf(*path.reg), stepsLeft });
    assembler.jumpTo(path.resume);
}

namespace
{
    /// The registers Pseudo::CopyMemory's constraints fix its operands to.
    constexpr auto CopyDestination = Gpr::R10;
    constexpr auto CopySource = Gpr::R11;
    constexpr auto CopyCount = Gpr::Rax;

    /// [@p base + @p index], on physical registers.
    [[nodiscard]] constexpr MachineOperand sumOf(Gpr base, Gpr index) noexcept
    {
        return machine::MemoryOperand { .base = machine::RegisterName::of(physical(base)),
                                        .index = machine::RegisterName::of(physical(index)) };
    }

    /// The host convention's @p position-th integer argument register.
    [[nodiscard]] Gpr hostArgument(FunctionEmitter& emitter, std::size_t position)
    {
        return static_cast<Gpr>(emitter.conventions().host.integerArguments[position].number);
    }

    /// Loads the MemoryView of memory @p memory into @p view: memory 0's straight from the instance, any
    /// other's through its views.
    void loadMemoryView(Assembler& assembler, uint64_t memory, Gpr view)
    {
        if (memory == 0)
        {
            assembler.emit(Mnemonic::Mov64RM,
                           { gpr(view), at(Gpr::R14, offsetOf(InstanceContextField::Memory0)) });
            return;
        }
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(view), at(Gpr::R14, offsetOf(InstanceContextField::Memories)) });
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(view), at(view, static_cast<int64_t>(memory * sizeof(void const*))) });
    }
    /// Under the Spectre guard, where the copy's clamp operand @p zero is the function's constant 0 (an
    /// Immediate without the guard), the count to 0 where the flags say Above: a range check's, whose branch
    /// a mispredicted copy ran past.
    void clampCopyCount(Assembler& assembler, MachineOperand const& zero)
    {
        if (std::holds_alternative<machine::ConstantOperand>(zero))
            assembler.emit(Mnemonic::Cmovcc64RM,
                           { conditionOperand(ConditionCode::Above), gpr(CopyCount), zero });
    }

    /// How a memory.copy's fast path moves its bytes.
    enum class CopyTransfer : uint8_t
    {
        Call,     ///< A call of the row's copy helper, in either direction.
        RepMovsb, ///< rep movsb inline forward; the row's copy helper where the copy must run backward.
    };

    /// One memory.copy pseudo-instruction: how its fast path copies, the helper it calls to copy, and the
    /// helper its out-of-line path calls.
    struct CopyMemoryRow
    {
        Pseudo pseudo;            ///< The pseudo-instruction.
        CopyTransfer transfer;    ///< Its fast path's copy.
        ExecutionStateField copy; ///< The helper its fast path calls (only backward under RepMovsb).
        ExecutionStateField
            stored; ///< The helper its out-of-line path calls on ExecutionState::stubOperands.
    };

    /// The memory.copy pseudo-instructions. A shared memory's backward copy calls the vector kernel
    /// (sharedCopyBytes): a backward rep movsb has no fast-string microcode and moves about a byte a cycle.
    constexpr auto CopyMemoryTable = std::to_array<CopyMemoryRow>({
        { .pseudo = Pseudo::CopyMemory,
          .transfer = CopyTransfer::Call,
          .copy = ExecutionStateField::CopyBytes,
          .stored = ExecutionStateField::CopyStored },
        { .pseudo = Pseudo::SharedCopyMemory,
          .transfer = CopyTransfer::RepMovsb,
          .copy = ExecutionStateField::SharedCopyBytes,
          .stored = ExecutionStateField::SharedCopyStored },
    });

    /// The row of the memory.copy pseudo-instruction at @p instruction.
    [[nodiscard]] CopyMemoryRow const& copyMemoryRowOf(FunctionEmitter& emitter,
                                                       uint32_t instruction) noexcept
    {
        auto const opcode = emitter.function().instruction(instruction).opcode;
        auto const row = std::ranges::find_if(CopyMemoryTable, [opcode](CopyMemoryRow const& candidate) {
            return opcodeOf(candidate.pseudo) == opcode;
        });
        ISOLINE_INVARIANT(row != CopyMemoryTable.end()); // only a memory.copy pseudo-instruction reaches it
        return *row;
    }

    /// The registers a Pseudo::CopyMemory's checks use: the host convention's integer argument registers,
    /// which its call then takes.
    struct CopyRegisters
    {
        Gpr scratch;         ///< An end: the destination's, the further of the two, or the range's checked.
        Gpr sourceEnd;       ///< The source's end, beside the destination's.
        Gpr sourceView;      ///< The source memory's MemoryView, where it is not the destination's.
        Gpr destinationView; ///< The destination memory's MemoryView.
    };

    /// The registers @p emitter's copies check in.
    [[nodiscard]] CopyRegisters copyRegistersOf(FunctionEmitter& emitter)
    {
        return CopyRegisters { .scratch = hostArgument(emitter, 0),
                               .sourceEnd = hostArgument(emitter, 1),
                               .sourceView = hostArgument(emitter, 2),
                               .destinationView = hostArgument(emitter, 3) };
    }

    /// The ends of a copy's two ranges: the destination's into scratch, the source's into sourceEnd.
    void copyEnds(Assembler& assembler, CopyRegisters const& registers)
    {
        assembler.emit(Mnemonic::Lea64RM, { gpr(registers.scratch), sumOf(CopyDestination, CopyCount) });
        assembler.emit(Mnemonic::Lea64RM, { gpr(registers.sourceEnd), sumOf(CopySource, CopyCount) });
    }

    /// Pseudo::CopyMemory's ranges of @p operands against their memories' bytes, the views loaded, each past
    /// them to @p slow and clamped (clampCopyCount()): within one memory, the further of the two ends, picked
    /// from registers, so that one cmova stands between the bound's load and the count; otherwise each
    /// range's end.
    void checkCopyRanges(FunctionEmitter& emitter, std::span<MachineOperand const> operands, CodeLabel slow)
    {
        auto& assembler = emitter.assembler();
        auto const registers = copyRegistersOf(emitter);
        auto const checkEnd = [&](Gpr view) {
            assembler.emit(Mnemonic::Cmp64RM,
                           { gpr(registers.scratch), at(view, offsetOf(MemoryViewField::Bytes)) });
            assembler.jumpTo(slow, ConditionCode::Above);
            clampCopyCount(assembler, operands[2]);
        };
        if (immediateOf(operands[0]) == immediateOf(operands[1]))
        {
            copyEnds(assembler, registers);
            assembler.emit(Mnemonic::Cmp64RR, { gpr(registers.scratch), gpr(registers.sourceEnd) });
            assembler.emit(
                Mnemonic::Cmovcc64RR,
                { conditionOperand(ConditionCode::Below), gpr(registers.scratch), gpr(registers.sourceEnd) });
            checkEnd(registers.destinationView);
            return;
        }
        for (auto const& [offset, view]: { std::pair { CopyDestination, registers.destinationView },
                                           std::pair { CopySource, registers.sourceView } })
        {
            assembler.emit(Mnemonic::Lea64RM, { gpr(registers.scratch), sumOf(offset, CopyCount) });
            checkEnd(view);
        }
    }

    /// A call of @p copy, the row's copy helper, on (destination, source, count) in the host's argument
    /// registers.
    void callCopy(Assembler& assembler, ExecutionStateField copy)
    {
        assembler.emit(Mnemonic::Call64M, { at(Gpr::R15, offsetOf(copy)) });
    }

    /// rep movsb of rcx bytes from rsi to rdi, as memmove's: forwards, or where the destination starts
    /// within the source (destination - source below the count, unsigned), through @p copy, the vector
    /// kernel, which copies from the end down. r10 is free: the copy clobbers it.
    void repMovsb(FunctionEmitter& emitter, ExecutionStateField copy)
    {
        auto& assembler = emitter.assembler();
        auto const forwards = assembler.label();
        auto const done = assembler.label();
        assembler.emit(Mnemonic::Mov64RR, { gpr(Gpr::R10), gpr(Gpr::Rdi) });
        assembler.emit(Mnemonic::Sub64RR, { gpr(Gpr::R10), gpr(Gpr::Rsi) });
        // A copy onto itself moves nothing: skipped.
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Cmp64RR, { gpr(Gpr::R10), gpr(Gpr::Rcx) });
        assembler.jumpTo(forwards, ConditionCode::AboveOrEqual);
        // rep movsb's (rdi, rsi, rcx) into the host's argument registers: the count first, as its register
        // is Win64's first argument; neither convention's count register is rdi or rsi, nor its first rsi.
        auto const to = hostArgument(emitter, 0);
        auto const from = hostArgument(emitter, 1);
        auto const count = hostArgument(emitter, 2);
        Require(count != Gpr::Rdi && count != Gpr::Rsi && to != Gpr::Rsi);
        for (auto const& [target, value]:
             { std::pair { count, Gpr::Rcx }, std::pair { to, Gpr::Rdi }, std::pair { from, Gpr::Rsi } })
            if (target != value)
                assembler.emit(Mnemonic::Mov64RR, { gpr(target), gpr(value) });
        callCopy(assembler, copy);
        assembler.jumpTo(done);
        assembler.bind(forwards);
        assembler.emit(Mnemonic::RepMovsb, {});
        assembler.bind(done);
    }
} // namespace

void copyMemory(FunctionEmitter& emitter, uint32_t instruction)
{
    // Every register the host convention clobbers but the operands' is free here: the instruction is a call.
    // The checks use its integer argument registers, which the call then takes.
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(instruction);
    auto const destinationMemory = static_cast<uint64_t>(immediateOf(operands[0]));
    auto const sourceMemory = static_cast<uint64_t>(immediateOf(operands[1]));
    auto const slow = assembler.label();
    auto const resume = assembler.label();
    auto const exhausted = assembler.label();
    auto const registers = copyRegistersOf(emitter);
    auto const scratch = registers.scratch;
    auto const sourceView = registers.sourceView;
    auto const destinationView = registers.destinationView;
    // One granule: count - 1 below BulkPollBytes (a count of 0 wraps past it).
    assembler.emit(Mnemonic::Lea64RM, { gpr(scratch), at(CopyCount, -1) });
    assembler.emit(Mnemonic::Cmp64RI,
                   { gpr(scratch), immediate(static_cast<int64_t>(runtime::BulkPollBytes - 1)) });
    assembler.jumpTo(slow, ConditionCode::Above);
    assembler.emit(Mnemonic::Mov64RM,
                   { gpr(scratch), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
    assembler.emit(Mnemonic::Cmp8MI, { at(scratch), immediate(0) });
    assembler.jumpTo(slow, ConditionCode::NotEqual);
    // Both ranges, each end below 2^33: offsets and count are zero-extended I32s.
    auto const isWithinOne = sourceMemory == destinationMemory;
    loadMemoryView(assembler, destinationMemory, destinationView);
    if (!isWithinOne)
        loadMemoryView(assembler, sourceMemory, sourceView);
    auto const fromView = isWithinOne ? destinationView : sourceView;
    // Ends below the offset span (a power of two within the memories' declared minimum) reach no bound: both
    // are when their bitwise or is, which registers alone decide. Under the guard the offsets and the count
    // are then masked, not clamped: no mask changes them here, and a mispredicted test copies within the
    // minimum (copyOffsetSpanOf()), while the count the copy reads waits on neither end. Any other copy is
    // checked against the memories' bytes, out of line.
    auto const span = immediateOf(operands[3]);
    auto const pastSpan =
        span > 0 ? std::optional { std::pair { assembler.label(), assembler.label() } } : std::nullopt;
    if (pastSpan)
    {
        copyEnds(assembler, registers);
        assembler.emit(Mnemonic::Or64RR, { gpr(scratch), gpr(registers.sourceEnd) });
        assembler.emit(Mnemonic::Test64RI, { gpr(scratch), immediate(-span) });
        assembler.jumpTo(pastSpan->first, ConditionCode::NotEqual);
        if (std::holds_alternative<machine::ConstantOperand>(operands[2]))
        {
            for (auto const offset: { CopyDestination, CopySource })
                assembler.emit(Mnemonic::And32RI, { gpr(offset), immediate(span - 1) });
            assembler.emit(Mnemonic::And32RI,
                           { gpr(CopyCount), immediate(static_cast<int64_t>(CopyCountSpan - 1)) });
        }
        assembler.bind(pastSpan->second);
    }
    else
        checkCopyRanges(emitter, operands, slow);
    // The granule's step, last: a countdown of 0 borrows, and the out-of-line path undoes the borrow.
    chargeStoredCountdown(assembler, exhausted);
    // (destination base + destination, source base + source, count): copyBytes' arguments in the host's
    // order, or rep movsb's rdi, rsi and rcx. The source's address is made first, as a view may sit in the
    // register the destination's goes to (rcx is System V's fourth argument, the destination's view).
    auto const& row = copyMemoryRowOf(emitter, instruction);
    auto const isRepMovsb = row.transfer == CopyTransfer::RepMovsb;
    auto const to = isRepMovsb ? Gpr::Rdi : hostArgument(emitter, 0);
    auto const from = isRepMovsb ? Gpr::Rsi : hostArgument(emitter, 1);
    auto const count = isRepMovsb ? Gpr::Rcx : hostArgument(emitter, 2);
    assembler.emit(Mnemonic::Mov64RM, { gpr(from), at(fromView, offsetOf(MemoryViewField::Base)) });
    if (isWithinOne)
        assembler.emit(Mnemonic::Lea64RM, { gpr(to), sumOf(from, CopyDestination) });
    else
    {
        assembler.emit(Mnemonic::Mov64RM, { gpr(to), at(destinationView, offsetOf(MemoryViewField::Base)) });
        assembler.emit(Mnemonic::Add64RR, { gpr(to), gpr(CopyDestination) });
    }
    assembler.emit(Mnemonic::Add64RR, { gpr(from), gpr(CopySource) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(count), gpr(CopyCount) });
    switch (row.transfer)
    {
        case CopyTransfer::Call: callCopy(assembler, row.copy); break;
        case CopyTransfer::RepMovsb: repMovsb(emitter, row.copy); break;
    }
    assembler.bind(resume);
    emitter.defer(OutOfLinePath { .kind = OutOfLinePath::Kind::CopyMemory,
                                  .label = slow,
                                  .resume = resume,
                                  .exhausted = exhausted,
                                  .pastSpan = pastSpan,
                                  .instruction = instruction });
}

void copyMemorySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(path.instruction);
    if (path.pastSpan)
    {
        assembler.bind(path.pastSpan->first);
        checkCopyRanges(emitter, operands, path.label);
        assembler.jumpTo(path.pastSpan->second);
    }
    undoStoredCountdown(assembler, path.exhausted);
    assembler.bind(path.label);
    // The stub's operands, in RuntimeStub::MemoryCopy's order: the memories, then the destination, the
    // source and the count, which the out-of-line call reads from the execution state.
    auto const operand = [](std::size_t index) {
        return at(Gpr::R15,
                  offsetOf(ExecutionStateField::StubOperands)
                      + static_cast<int64_t>(index * sizeof(uint64_t)));
    };
    assembler.emit(Mnemonic::Mov64MI32, { operand(0), operands[0] });
    assembler.emit(Mnemonic::Mov64MI32, { operand(1), operands[1] });
    assembler.emit(Mnemonic::Mov64MR, { operand(2), gpr(CopyDestination) });
    assembler.emit(Mnemonic::Mov64MR, { operand(3), gpr(CopySource) });
    assembler.emit(Mnemonic::Mov64MR, { operand(4), gpr(CopyCount) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(hostArgument(emitter, 0)), gpr(Gpr::R15) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(hostArgument(emitter, 1)), gpr(Gpr::R14) });
    assembler.emit(Mnemonic::Call64M,
                   { at(Gpr::R15, offsetOf(copyMemoryRowOf(emitter, path.instruction).stored)) });
    assembler.emit(Mnemonic::Test64RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
    assembler.jumpTo(emitter.pendingExit(FramePhase::Body), ConditionCode::NotEqual);
    assembler.jumpTo(path.resume);
}

namespace
{
    /// The registers Pseudo::FillMemory's constraints fix its value to (its destination and count are
    /// CopyDestination's and CopyCount's).
    constexpr auto FillValue = Gpr::R11;

    /// A memory.fill pseudo-instruction's helpers: the fill its fast path calls, and the stub its out-of-line
    /// path calls on ExecutionState::stubOperands.
    struct FillMemoryRow
    {
        Pseudo pseudo;            ///< The pseudo-instruction.
        ExecutionStateField fill; ///< The fill its fast path calls.
        ExecutionStateField
            stored; ///< The helper its out-of-line path calls on ExecutionState::stubOperands.
    };

    /// The memory.fill pseudo-instructions.
    constexpr auto FillMemoryTable = std::to_array<FillMemoryRow>({
        { .pseudo = Pseudo::FillMemory,
          .fill = ExecutionStateField::FillBytes,
          .stored = ExecutionStateField::FillStored },
        { .pseudo = Pseudo::SharedFillMemory,
          .fill = ExecutionStateField::SharedFillBytes,
          .stored = ExecutionStateField::SharedFillStored },
    });

    /// The row of the memory.fill pseudo-instruction at @p instruction.
    [[nodiscard]] FillMemoryRow const& fillMemoryRowOf(FunctionEmitter& emitter,
                                                       uint32_t instruction) noexcept
    {
        auto const opcode = emitter.function().instruction(instruction).opcode;
        auto const row = std::ranges::find_if(FillMemoryTable, [opcode](FillMemoryRow const& candidate) {
            return opcodeOf(candidate.pseudo) == opcode;
        });
        ISOLINE_INVARIANT(row != FillMemoryTable.end()); // only a memory.fill pseudo-instruction reaches it
        return *row;
    }

    /// Pseudo::FillMemory's range of @p operands against its memory's bytes, the view in @p view: past them
    /// to @p slow, the count clamped under the guard.
    void checkFillRange(FunctionEmitter& emitter,
                        std::span<MachineOperand const> operands,
                        Gpr view,
                        CodeLabel slow)
    {
        auto& assembler = emitter.assembler();
        auto const scratch = copyRegistersOf(emitter).scratch;
        assembler.emit(Mnemonic::Lea64RM, { gpr(scratch), sumOf(CopyDestination, CopyCount) });
        assembler.emit(Mnemonic::Cmp64RM, { gpr(scratch), at(view, offsetOf(MemoryViewField::Bytes)) });
        assembler.jumpTo(slow, ConditionCode::Above);
        clampCopyCount(assembler, operands[1]);
    }
} // namespace

void fillMemory(FunctionEmitter& emitter, uint32_t instruction)
{
    // As copyMemory(): every register the host convention clobbers but the operands' is free here, and the
    // checks use its integer argument registers, which the call then takes.
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(instruction);
    auto const memory = static_cast<uint64_t>(immediateOf(operands[0]));
    auto const slow = assembler.label();
    auto const resume = assembler.label();
    auto const exhausted = assembler.label();
    auto const registers = copyRegistersOf(emitter);
    auto const scratch = registers.scratch;
    auto const view = registers.destinationView;
    // One granule: count - 1 below BulkPollBytes (a count of 0 wraps past it).
    assembler.emit(Mnemonic::Lea64RM, { gpr(scratch), at(CopyCount, -1) });
    assembler.emit(Mnemonic::Cmp64RI,
                   { gpr(scratch), immediate(static_cast<int64_t>(runtime::BulkPollBytes - 1)) });
    assembler.jumpTo(slow, ConditionCode::Above);
    assembler.emit(Mnemonic::Mov64RM,
                   { gpr(scratch), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
    assembler.emit(Mnemonic::Cmp8MI, { at(scratch), immediate(0) });
    assembler.jumpTo(slow, ConditionCode::NotEqual);
    loadMemoryView(assembler, memory, view);
    // An end below the offset span reaches no bound, as a copy's (copyMemory()): under the guard the offset
    // and the count are then masked, which changes neither; any other fill is checked out of line.
    auto const span = immediateOf(operands[2]);
    auto const pastSpan =
        span > 0 ? std::optional { std::pair { assembler.label(), assembler.label() } } : std::nullopt;
    if (pastSpan)
    {
        assembler.emit(Mnemonic::Lea64RM, { gpr(scratch), sumOf(CopyDestination, CopyCount) });
        assembler.emit(Mnemonic::Test64RI, { gpr(scratch), immediate(-span) });
        assembler.jumpTo(pastSpan->first, ConditionCode::NotEqual);
        if (std::holds_alternative<machine::ConstantOperand>(operands[1]))
        {
            assembler.emit(Mnemonic::And32RI, { gpr(CopyDestination), immediate(span - 1) });
            assembler.emit(Mnemonic::And32RI,
                           { gpr(CopyCount), immediate(static_cast<int64_t>(CopyCountSpan - 1)) });
        }
        assembler.bind(pastSpan->second);
    }
    else
        checkFillRange(emitter, operands, view, slow);
    // The granule's step, last: a countdown of 0 borrows, and the out-of-line path undoes the borrow.
    chargeStoredCountdown(assembler, exhausted);
    // (base + destination, the byte zero-extended, count): the fill's arguments in the host's order. The
    // destination's register is the first argument's, which the view may not be (it is the fourth's).
    auto const to = hostArgument(emitter, 0);
    auto const value = hostArgument(emitter, 1);
    auto const count = hostArgument(emitter, 2);
    assembler.emit(Mnemonic::Mov64RM, { gpr(to), at(view, offsetOf(MemoryViewField::Base)) });
    assembler.emit(Mnemonic::Add64RR, { gpr(to), gpr(CopyDestination) });
    assembler.emit(Mnemonic::Movzx32R8, { gpr(value), gpr(FillValue) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(count), gpr(CopyCount) });
    assembler.emit(Mnemonic::Call64M, { at(Gpr::R15, offsetOf(fillMemoryRowOf(emitter, instruction).fill)) });
    assembler.bind(resume);
    emitter.defer(OutOfLinePath { .kind = OutOfLinePath::Kind::FillMemory,
                                  .label = slow,
                                  .resume = resume,
                                  .exhausted = exhausted,
                                  .pastSpan = pastSpan,
                                  .instruction = instruction });
}

void fillMemorySlowPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(path.instruction);
    if (path.pastSpan)
    {
        assembler.bind(path.pastSpan->first);
        auto const view = copyRegistersOf(emitter).destinationView;
        checkFillRange(emitter, operands, view, path.label);
        assembler.jumpTo(path.pastSpan->second);
    }
    undoStoredCountdown(assembler, path.exhausted);
    assembler.bind(path.label);
    // The stub's operands, in RuntimeStub::MemoryFill's order: the memory, the destination, the value and the
    // count, which the out-of-line call reads from the execution state.
    auto const operand = [](std::size_t index) {
        return at(Gpr::R15,
                  offsetOf(ExecutionStateField::StubOperands)
                      + static_cast<int64_t>(index * sizeof(uint64_t)));
    };
    assembler.emit(Mnemonic::Mov64MI32, { operand(0), operands[0] });
    assembler.emit(Mnemonic::Mov64MR, { operand(1), gpr(CopyDestination) });
    assembler.emit(Mnemonic::Mov64MR, { operand(2), gpr(FillValue) });
    assembler.emit(Mnemonic::Mov64MR, { operand(3), gpr(CopyCount) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(hostArgument(emitter, 0)), gpr(Gpr::R15) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(hostArgument(emitter, 1)), gpr(Gpr::R14) });
    assembler.emit(Mnemonic::Call64M,
                   { at(Gpr::R15, offsetOf(fillMemoryRowOf(emitter, path.instruction).stored)) });
    assembler.emit(Mnemonic::Test64RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
    assembler.jumpTo(emitter.pendingExit(FramePhase::Body), ConditionCode::NotEqual);
    assembler.jumpTo(path.resume);
}

void trapSite(FunctionEmitter& emitter,
              TrapCode code,
              std::optional<PhysicalRegister> subject,
              std::optional<PhysicalRegister> countdown)
{
    auto& assembler = emitter.assembler();
    if (countdown)
        assembler.emit(Mnemonic::Mov64MR,
                       { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), operandOf(*countdown) });
    // kind, code and subject presence are one byte each within PendingAbrupt's first word: one store.
    constexpr auto Pending = offsetOf(ExecutionStateField::Pending);
    constexpr auto KindAt = layoutOf(PendingAbruptField::Kind).offset;
    constexpr auto CodeAt = layoutOf(PendingAbruptField::Code).offset;
    constexpr auto SubjectAt = layoutOf(PendingAbruptField::Subject).offset;
    static_assert(KindAt < 4 && CodeAt < 4 && SubjectAt < 4 && layoutOf(PendingAbruptField::Kind).size == 1
                      && layoutOf(PendingAbruptField::Code).size == 1
                      && layoutOf(PendingAbruptField::Subject).size == 1,
                  "a trap site writes kind, code and subject in one 32-bit store");
    auto const presence = subject ? SubjectPresence::Present : SubjectPresence::Absent;
    auto const word = (uint64_t { std::to_underlying(PendingKind::Trap) } << (8 * KindAt))
                      | (uint64_t { std::to_underlying(code) } << (8 * CodeAt))
                      | (uint64_t { std::to_underlying(presence) } << (8 * SubjectAt));
    assembler.emit(Mnemonic::Mov32MI, { at(Gpr::R15, Pending), immediate(static_cast<int64_t>(word)) });
    if (subject)
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::R15, Pending + offsetOf(PendingAbruptField::SubjectBits)), operandOf(*subject) });
    assembler.jumpTo(emitter.labels().trapExit);
}

void switchTable(FunctionEmitter& emitter, uint32_t instruction)
{
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(instruction);
    auto const index = operands[0];
    auto const clamped = operands[1];
    auto const table = operands[2];
    auto const count = immediateOf(operands[3]);
    auto const guard = static_cast<SwitchGuard>(immediateOf(operands[4]));
    auto const fallback = std::get<machine::LabelOperand>(operands[5]);
    // The index, zero-extended (an I32's high half is not its own).
    assembler.emit(Mnemonic::Mov32RR, { clamped, index });
    switch (guard)
    {
        case SwitchGuard::Branch:
            assembler.emit(Mnemonic::Cmp32RI, { clamped, immediate(count) });
            assembler.emit(Mnemonic::Jcc, { conditionOperand(ConditionCode::AboveOrEqual), fallback });
            break;
        case SwitchGuard::Clamp:
            // Past the targets the index becomes the fallback's entry, the last of count + 1, before the
            // load: a mispredicted bound never loads past the table.
            assembler.emit(Mnemonic::Mov32RI, { table, immediate(count) });
            assembler.emit(Mnemonic::Cmp64RR, { clamped, table });
            assembler.emit(Mnemonic::Cmovcc64RR,
                           { conditionOperand(ConditionCode::AboveOrEqual), clamped, table });
            break;
        case SwitchGuard::Bounded: break;
    }
    auto const label = assembler.label();
    auto const constants = std::array { label };
    auto const tableAddress = std::array { table, MachineOperand { machine::ConstantOperand { .slot = 0 } } };
    assembler.emit(Mnemonic::Lea64RM, tableAddress, constants);
    auto const entry =
        MachineOperand { machine::MemoryOperand { .base = std::get<RegisterOperand>(table).name,
                                                  .index = std::get<RegisterOperand>(clamped).name,
                                                  .scale = 4 } };
    assembler.emit(Mnemonic::Movsxd64M32, { clamped, entry });
    assembler.emit(Mnemonic::Add64RR, { table, clamped });
    // notrack: IBT does not check a jump-table jump (as GCC's -fcf-protection switch tables), so the targets,
    // which only the table names, carry no landing pad.
    assembler.emit(Mnemonic::NotrackJmp, { table });
    emitter.defer(
        OutOfLinePath { .kind = OutOfLinePath::Kind::JumpTable, .label = label, .instruction = instruction });
}

namespace
{
    /// A dispatched call's signature, from its trailing Immediates.
    struct Signature
    {
        std::pmr::vector<Type> parameters;
        std::pmr::vector<Type> results;
    };

    [[nodiscard]] Signature signatureOf(FunctionEmitter const& emitter, uint32_t instruction);

    /// The stack-argument bytes the callee of dispatched call @p instruction pops (poppedBytesOf()).
    [[nodiscard]] uint32_t dispatchedPoppedBytesOf(FunctionEmitter const& emitter, uint32_t instruction)
    {
        auto const signature = signatureOf(emitter, instruction);
        return poppedBytesOf(
            emitter.conventions().internal, signature.parameters, signature.results, emitter.memory());
    }
} // namespace

void recordReturnAddress(FunctionEmitter& emitter, uint32_t instruction)
{
    // Only a function with safepoints keys stack maps by them (P5b Decision D16): every other one's code and
    // records stay P5's.
    if (emitter.recordsExits())
        emitter.assembler().buffer().recordReturnAddress(instruction);
}

void callDispatched(FunctionEmitter& emitter, uint32_t instruction)
{
    // r10 holds the row (the instruction's fixed operand); r11 carries no argument of the internal
    // convention.
    auto& assembler = emitter.assembler();
    auto const host = assembler.label();
    auto const resume = assembler.label();
    assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::R11), at(Gpr::R10, offsetOf(FunctionDispatchField::Code)) });
    assembler.emit(Mnemonic::Test64RR, { gpr(Gpr::R11), gpr(Gpr::R11) });
    assembler.jumpTo(host, ConditionCode::Equal);
    enterRowContext(emitter);
    assembler.emit(Mnemonic::Call64R, { gpr(Gpr::R11) });
    // The compiled callee's return address is the safepoint's; the host path's inner CallHost has none, and
    // records this one as its exit instead (P5b Decision D15).
    recordReturnAddress(emitter, instruction);
    auto site = std::optional<CodeLabel> {};
    if (emitter.recordsExits())
    {
        site = assembler.label();
        assembler.bind(*site);
    }
    // A dispatched callee may be any instance's.
    afterWasmCall(
        emitter, dispatchedPoppedBytesOf(emitter, instruction), machine::ContextOnReturn::MayDiffer);
    assembler.bind(resume);
    emitter.defer(OutOfLinePath { .kind = OutOfLinePath::Kind::HostCall,
                                  .label = host,
                                  .resume = resume,
                                  .site = site,
                                  .instruction = instruction });
}

namespace
{
    [[nodiscard]] Signature signatureOf(FunctionEmitter const& emitter, uint32_t instruction)
    {
        auto const operands = emitter.function().operands(instruction);
        auto const& internal = emitter.conventions().internal;
        auto const pseudo = pseudoOf(emitter.function().instruction(instruction).opcode);
        // A call's trailing Immediates follow its results' positions; a tail call has none.
        auto const layout =
            pseudo == Pseudo::TailCallDispatched
                ? CallLayout { .lead = TailDispatchedLead,
                               .arguments = internal.integerArguments.size() + internal.floatArguments.size(),
                               .results = 0 }
                : callLayoutOf(DispatchedLead, internal, ArgumentFiles::GeneralAndFloat);
        auto const trailing = operands.subspan(layout.size());
        Require(!trailing.empty());
        auto const parameterCount = static_cast<std::size_t>(immediateOf(trailing[0]));
        auto signature = Signature { .parameters = std::pmr::vector<Type> { &emitter.memory() },
                                     .results = std::pmr::vector<Type> { &emitter.memory() } };
        for (auto const [index, operand]: core::views::enumerate(trailing.subspan(1)))
            (static_cast<std::size_t>(index) < parameterCount ? signature.parameters : signature.results)
                .push_back(static_cast<Type>(immediateOf(operand)));
        return signature;
    }
} // namespace

namespace
{
    /// How a host-call path ends.
    enum class HostCallEnding : uint8_t
    {
        Resumes, ///< Back after its call (CallDispatched), its results in memory in the outgoing result area.
        Returns, ///< The function's epilogue (TailCallDispatched), its results in memory through the
                 ///< forwarded result pointer, kept in the outgoing area across the host call.
    };

    void hostCall(FunctionEmitter& emitter, OutOfLinePath const& path, HostCallEnding ending);
} // namespace

void hostCallPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    hostCall(emitter, path, HostCallEnding::Resumes);
}

void tailHostCallPath(FunctionEmitter& emitter, OutOfLinePath const& path)
{
    hostCall(emitter, path, HostCallEnding::Returns);
}

namespace
{
    /// Whether a typed leaf host function may have the signature @p parameters to @p results: numbers and
    /// V128s alone (runtime::IsTypedHostSignature).
    [[nodiscard]] bool typedLeafSignature(std::span<Type const> parameters, std::span<Type const> results)
    {
        auto const typed = [](Type type) {
            return type != Type::Ref;
        };
        return std::ranges::all_of(parameters, typed) && std::ranges::all_of(results, typed);
    }

    /// A host-call path's typed leaf branch (docs/design/typed-host-functions.md): when r10's row holds a
    /// runtime::TypedHostRecord, call the module's adapter of the signature (emitHostAdapter()), then on to
    /// @p cellResults (results in cells), the path's end, the generic path @p generic or the pending exit, as
    /// its status (r11) says; otherwise on to @p generic.
    void typedLeafSite(FunctionEmitter& emitter,
                       OutOfLinePath const& path,
                       HostCallEnding ending,
                       machine::CallAssignment const& assignment,
                       std::span<Type const> parameters,
                       std::span<Type const> results,
                       machine::CodeLabel cellResults,
                       machine::CodeLabel generic)
    {
        auto& assembler = emitter.assembler();
        auto const slow = assembler.label();
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(HostAdapterRecord), at(Gpr::R10, offsetOf(FunctionDispatchField::Context)) });
        assembler.emit(Mnemonic::Test64RR, { gpr(HostAdapterRecord), gpr(HostAdapterRecord) });
        assembler.jumpTo(generic, ConditionCode::Equal);
        // A tail call's result pointer goes where the generic path keeps it, read again by its cells' tail.
        auto const* const pointer = ending == HostCallEnding::Returns && assignment.resultPointer.has_value()
                                        ? std::get_if<PhysicalRegister>(&*assignment.resultPointer)
                                        : nullptr;
        if (pointer != nullptr)
            assembler.emit(
                Mnemonic::Mov64MR,
                { at(Gpr::Rsp,
                     static_cast<int64_t>(tailPointerSlotOf(emitter.conventions().host, emitter.memory()))),
                  operandOf(*pointer) });
        // A context callable may throw: where the function records exception sites, its exit, as the generic
        // path's CallHost records it, which the executor's frame around the call spends. A leaf records none,
        // so that no pair outlives its call.
        if (emitter.recordsExits())
        {
            auto const leaf = assembler.label();
            assembler.emit(Mnemonic::Test64RI, { gpr(HostAdapterRecord), immediate(1) });
            assembler.jumpTo(leaf, ConditionCode::Equal);
            // A tail call's exit would be its own return address, which the generic path's CallHost records
            // as the instruction's one Discarded site: a context callable's tail call takes the generic path.
            if (ending == HostCallEnding::Returns || !path.site)
                assembler.jumpTo(generic);
            else
                recordExitFrame(assembler, *path.site);
            assembler.bind(leaf);
        }
        assembler.callTo(emitter.labels().hostAdapters->labelOf(parameters, results));
        assembler.emit(Mnemonic::Test64RR, { gpr(HostAdapterRecord), gpr(HostAdapterRecord) });
        assembler.jumpTo(slow, ConditionCode::NotEqual);
        if (results.size() > 1)
            assembler.jumpTo(cellResults);
        else if (ending == HostCallEnding::Resumes)
            assembler.jumpTo(path.resume);
        else
            leaveFrame(emitter, tailOperandsOf(emitter, path.instruction).incoming);
        // Not taken: the generic path, nothing done yet, or the pending exit.
        assembler.bind(slow);
        assembler.emit(Mnemonic::Cmp64RI8,
                       { gpr(HostAdapterRecord), immediate(std::to_underlying(HostAdapterStatus::Generic)) });
        assembler.jumpTo(generic, ConditionCode::Equal);
        if (emitter.recordsExits())
        {
            // An exception a Wasm frame catches: the resume sequence, as after CallHost (StubResumed in rax).
            assembler.emit(
                Mnemonic::Cmp64RI8,
                { gpr(HostAdapterRecord), immediate(std::to_underlying(HostAdapterStatus::Resumed)) });
            assembler.jumpTo(emitter.pendingExit(FramePhase::Body), ConditionCode::NotEqual);
            assembler.emit(Mnemonic::Mov64RI,
                           { gpr(Gpr::Rax), immediate(static_cast<int64_t>(StubResumed)) });
            assembler.jumpTo(emitter.unwoundExit());
            return;
        }
        assembler.jumpTo(emitter.pendingExit(FramePhase::Body));
    }
} // namespace

namespace
{
    /// How a host adapter's thunk takes a V128: as two 64-bit words, or as a native vector in an xmm register
    /// (ISOLINE_TYPED_HOST_NATIVE_VECTORS; Microsoft x64 passes vectors by reference, so it takes words).
    enum class VectorPassing : uint8_t
    {
        Words,  ///< Two words, the low half first.
        Native, ///< One xmm register.
    };

    /// One argument word of a host adapter's thunk: its parameter's type, which half of a V128 passed as
    /// words, and where the internal convention put the parameter.
    struct ThunkWord
    {
        Type type;                     ///< Its parameter's type.
        uint32_t part = 0;             ///< A V128's half: 0 the low, 1 the high.
        machine::ValueLocation source; ///< Its parameter's place.
    };

    /// Moves a host adapter's argument words to where its thunk takes them under the host convention, after
    /// a hidden result pointer, the callable and the frame.
    /// @param assembler The adapter's assembler, rsp lowered by its frame.
    /// @param words The words, in order.
    /// @param host The thunk's call under the host convention.
    /// @param lead Its hidden result pointer's arguments: 1 or 0.
    /// @param sourceShift What rsp was lowered by since the internal stack arguments' offsets held.
    /// @param vectors How the thunk takes a V128.
    /// @param memory Where the parallel move's scratch lives.
    void moveThunkArguments(Assembler& assembler,
                            std::span<ThunkWord const> words,
                            machine::CallAssignment const& host,
                            std::size_t lead,
                            int64_t sourceShift,
                            VectorPassing vectors,
                            std::pmr::memory_resource& memory)
    {
        auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            assembler.emit(mnemonic, operands);
        };
        auto const destinationOf = [&](std::size_t word) {
            return host.arguments.locations[lead + 2 + word];
        };
        // A native V128 argument into xmm register @p target from its source.
        auto const loadVector = [&](PhysicalRegister target, ThunkWord const& word) {
            if (auto const* const inRegister = std::get_if<PhysicalRegister>(&word.source))
            {
                if (*inRegister != target)
                    emit(Mnemonic::MovapsRR, { operandOf(target), operandOf(*inRegister) });
                return;
            }
            auto const offset =
                sourceShift + static_cast<int64_t>(std::get<machine::StackOffset>(word.source).bytes);
            emit(Mnemonic::MovupsRM, { operandOf(target), at(Gpr::Rsp, offset) });
        };
        auto const isNativeVector = [&](ThunkWord const& word) {
            return vectors == VectorPassing::Native && word.type == Type::V128;
        };
        // A word into general register @p target from its source.
        auto const load = [&](Gpr target, ThunkWord const& word) {
            if (auto const* const inRegister = std::get_if<PhysicalRegister>(&word.source))
            {
                if (inRegister->registerClass == RegisterClass::General)
                    emit(Mnemonic::Mov64RR, { gpr(target), operandOf(*inRegister) });
                else if (word.part == 0)
                    emit(Mnemonic::MovqRX, { gpr(target), operandOf(*inRegister) });
                else
                {
                    emit(Mnemonic::PshufdRRI,
                         { physicalOperand(Xmm::Xmm15), operandOf(*inRegister), immediate(0xEE) });
                    emit(Mnemonic::MovqRX, { gpr(target), physicalOperand(Xmm::Xmm15) });
                }
                return;
            }
            auto const offset = sourceShift
                                + static_cast<int64_t>(std::get<machine::StackOffset>(word.source).bytes)
                                + (static_cast<int64_t>(word.part) * 8);
            emit(Mnemonic::Mov64RM, { gpr(target), at(Gpr::Rsp, offset) });
        };
        auto const isGeneral = [](machine::ValueLocation const& location) {
            auto const* const inRegister = std::get_if<PhysicalRegister>(&location);
            return inRegister != nullptr && inRegister->registerClass == RegisterClass::General;
        };
        // The words the thunk takes on the stack, every source still in place, through rax.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            if (auto const* const slot = std::get_if<machine::StackOffset>(&destination))
            {
                if (isNativeVector(word))
                {
                    loadVector(physical(Xmm::Xmm15), word);
                    emit(Mnemonic::MovupsMR,
                         { at(Gpr::Rsp, static_cast<int64_t>(slot->bytes)), physicalOperand(Xmm::Xmm15) });
                    continue;
                }
                load(Gpr::Rax, word);
                emit(Mnemonic::Mov64MR, { at(Gpr::Rsp, static_cast<int64_t>(slot->bytes)), gpr(Gpr::Rax) });
            }
        }
        // General registers to general registers, as one parallel move, rax its scratch.
        auto moves = std::pmr::vector<machine::Move> { &memory };
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            if (isGeneral(word.source) && isGeneral(destination))
                moves.push_back(
                    machine::Move { .from = machine::Location::of(std::get<PhysicalRegister>(word.source)),
                                    .to = machine::Location::of(std::get<PhysicalRegister>(destination)) });
        }
        for (auto const& move: registerallocation::sequentializeParallelMoves(
                 moves, machine::Location::of(physical(Gpr::Rax)), memory))
            emit(Mnemonic::Mov64RR,
                 { gpr(static_cast<Gpr>(move.to.index)), gpr(static_cast<Gpr>(move.from.index)) });
        // Floats and stack arguments into the general registers left: their sources are no general register.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            if (isGeneral(destination) && !isGeneral(word.source))
                load(static_cast<Gpr>(std::get<PhysicalRegister>(destination).number), word);
        }
        // Native V128s into their xmm registers, the lowest first: a V128's register is at or below its
        // parameter's, which every float before it pushes up in the internal convention and not in the
        // thunk's, so none is overwritten before it is read; the floats left for words above.
        for (auto const [index, word]: core::views::enumerate(words))
        {
            auto const destination = destinationOf(static_cast<std::size_t>(index));
            auto const* const target = std::get_if<PhysicalRegister>(&destination);
            if (!isNativeVector(word) || target == nullptr)
                continue;
            if (auto const* const source = std::get_if<PhysicalRegister>(&word.source))
                Require(target->number <= source->number);
            loadVector(*target, word);
        }
    }
    /// Moves a host adapter's thunk's single result where the internal convention returns it: a number from
    /// rdx (the thunk's value word), a V128 from xmm0 when passed natively, else from rax and rdx.
    /// @param assembler The adapter's assembler.
    /// @param results The adapter's result types: one is moved, none or several are cells already.
    /// @param assignment The adapter's call under the internal convention.
    /// @param host The thunk's call under the host convention.
    /// @param vectors How the thunk returns a V128.
    void deliverThunkResult(Assembler& assembler,
                            std::span<Type const> results,
                            machine::CallAssignment const& assignment,
                            machine::CallAssignment const& host,
                            VectorPassing vectors)
    {
        if (results.size() != 1)
            return;
        auto const target = std::get<PhysicalRegister>(assignment.results.locations[0]);
        if (results[0] != Type::V128)
        {
            assembler.emit(target.registerClass == RegisterClass::General ? Mnemonic::Mov64RR
                                                                          : Mnemonic::MovqXR,
                           { operandOf(target), gpr(Gpr::Rdx) });
            return;
        }
        if (vectors == VectorPassing::Native)
        {
            // In xmm0, as System V returns a vector.
            auto const returned = std::get<PhysicalRegister>(host.results.locations[0]);
            if (target != returned)
                // uncovered-begin(vector-result-in-xmm0)
                assembler.emit(Mnemonic::MovapsRR, { operandOf(target), operandOf(returned) });
            // uncovered-end(vector-result-in-xmm0)
            return;
        }
        assembler.emit(Mnemonic::MovqXR, { operandOf(target), gpr(Gpr::Rax) });
        assembler.emit(Mnemonic::MovqXR, { physicalOperand(Xmm::Xmm15), gpr(Gpr::Rdx) });
        assembler.emit(Mnemonic::PunpcklqdqRR, { operandOf(target), physicalOperand(Xmm::Xmm15) });
    }
} // namespace

void emitHostAdapter(Assembler& assembler,
                     machine::CodeBuffer& buffer,
                     CallConventions const& conventions,
                     std::span<Type const> parameters,
                     std::span<Type const> results,
                     machine::CodeLabel entry,
                     std::pmr::memory_resource& memory)
{
    // Entered by call from a host-call path, the row's record in r11 and the row in r10, the arguments where
    // the internal convention put them. Nothing it does before the thunk's call touches r10, which the
    // generic path reads its function address from; it returns its status in r11. rax, rdx and r11 its
    // scratch.
    constexpr auto ReturnAddressBytes = int64_t { 8 };
    constexpr auto SavedFramePointerBytes = int64_t { 8 };
    auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
        assembler.emit(mnemonic, operands);
    };
    auto const assignment = machine::assignCall(conventions.internal, parameters, results, memory);
    auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
    auto const generic = assembler.label();
    auto const pending = assembler.label();
    auto const slowReturn = assembler.label();
    auto const polled = assembler.label();
    auto const failed = assembler.label();
    // Its frame: one allocation, the thunk's outgoing area (and Microsoft x64's result area) with the return
    // address realigned, made first and released last, so that every way out is the canonical epilogue.
    // Each number a 64-bit word; each V128 a native vector in the convention's xmm registers under System V,
    // whose thunk takes it so (ISOLINE_TYPED_HOST_NATIVE_VECTORS), and two words under Microsoft x64, which
    // passes a vector by reference. A V128 result comes back in xmm0 under System V, in both words else.
    auto const native = conventions.host.convention == machine::Convention::SystemV;
    auto const vectorResult = results.size() == 1 && results[0] == Type::V128;
    auto thunkTypes = std::pmr::vector<Type>(2, Type::I64, &memory);
    for (auto const type: parameters)
    {
        thunkTypes.push_back(type == Type::V128 && native ? Type::V128 : Type::I64);
        if (type == Type::V128 && !native)
            thunkTypes.push_back(Type::I64);
    }
    auto const thunkResults = vectorResult && native
                                  ? std::pmr::vector<Type>({ Type::V128 }, &memory)
                                  : std::pmr::vector<Type>({ Type::I64, Type::I64 }, &memory);
    auto const host = machine::assignCall(conventions.host, thunkTypes, thunkResults, memory);
    auto const lead = host.resultPointer.has_value() ? std::size_t { 1 } : 0;
    auto const resultArea = static_cast<int64_t>(host.arguments.memoryBytes);
    auto const bytes =
        static_cast<int64_t>(alignedToStack(host.arguments.memoryBytes + (lead != 0 ? 16U : 0U)));
    auto const leave = [&](HostAdapterStatus status) {
        emit(Mnemonic::Mov32RI, { gpr(HostAdapterRecord), immediate(std::to_underlying(status)) });
        if (bytes != 0)
            emit(Mnemonic::Add64RI, { gpr(Gpr::Rsp), immediate(bytes) });
        emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
        emit(Mnemonic::Ret, {});
    };
    // A runtime stub called with the state, the context and @p operand, from an rsp a multiple of 16:
    // its status in eax, a failed one to @p failedLabel.
    auto const callStub = [&](RuntimeStub stub,
                              std::optional<int64_t> operand,
                              machine::CodeLabel failedLabel) {
        auto const count = operand ? std::size_t { 3 } : std::size_t { 2 };
        auto const types = std::pmr::vector<Type>(count, Type::I64, &memory);
        auto const host =
            machine::assignCall(conventions.host, types, std::array { Type::I64, Type::I64 }, memory);
        auto const lead = host.resultPointer.has_value() ? std::size_t { 1 } : 0;
        auto const area = static_cast<int64_t>(host.arguments.memoryBytes);
        auto const bytes =
            static_cast<int64_t>(alignedToStack(host.arguments.memoryBytes + (lead != 0 ? 16U : 0U)));
        auto const registerOf = [&](std::size_t position) {
            return static_cast<Gpr>(std::get<PhysicalRegister>(host.arguments.locations[position]).number);
        };
        emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(bytes) });
        if (lead != 0)
            emit(Mnemonic::Lea64RM, { gpr(registerOf(0)), at(Gpr::Rsp, area) });
        emit(Mnemonic::Mov64RR, { gpr(registerOf(lead)), gpr(Gpr::R15) });
        emit(Mnemonic::Mov64RR, { gpr(registerOf(lead + 1)), gpr(Gpr::R14) });
        if (operand)
            emit(Mnemonic::Mov64RI, { gpr(registerOf(lead + 2)), immediate(*operand) });
        emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::Stubs)) });
        emit(Mnemonic::Call64M,
             { at(Gpr::Rax,
                  static_cast<int64_t>(std::to_underlying(stub))
                      * static_cast<int64_t>(sizeof(void const*))) });
        if (lead != 0)
            emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rsp, area) });
        emit(Mnemonic::Add64RI, { gpr(Gpr::Rsp), immediate(bytes) });
        emit(Mnemonic::Test32RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
        assembler.jumpTo(failedLabel, ConditionCode::NotEqual);
    };
    assembler.bind(entry);
    // The canonical frame: rbp pushed and established, then the allocation.
    emit(Mnemonic::Push64R, { gpr(Gpr::Rbp) });
    buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
    emit(Mnemonic::Mov64RR, { gpr(Gpr::Rbp), gpr(Gpr::Rsp) });
    buffer.recordUnwind(UnwindOperation::SetFramePointer, std::to_underlying(Gpr::Rbp), 0);
    if (bytes != 0)
    {
        emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(bytes) });
        buffer.recordUnwind(x86AllocationOf(static_cast<uint64_t>(bytes)), 0, static_cast<uint32_t>(bytes));
    }
    // 1. Whether the call may be made here, changing nothing: else the generic path makes it, its
    // FunctionEntry poll and its charge in the reference's order. The host frame's stack values are only
    // checked: nothing can observe a leaf's charge, which runtime::callHostFunction() would release as soon
    // as it returned.
    auto const cost = static_cast<int64_t>(parameters.size()) + static_cast<int64_t>(results.size()) + 1;
    // The cost against the count left: past it, the generic path.
    emit(Mnemonic::Mov64RI, { gpr(Gpr::Rax), immediate(cost) });
    emit(Mnemonic::Cmp64RM, { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::StackValuesLeft)) });
    assembler.jumpTo(generic, ConditionCode::Above);
    // 2. The FunctionEntry poll's fast path: no interrupt, and two steps left, which a leaf takes, the
    // HostReturn poll's too; with fewer, the generic path polls step by step. A leaf's HostReturn poll is
    // then the flag's alone, its slow path giving the step back before PollSlow takes it.
    emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
    emit(Mnemonic::Cmp8MI, { at(Gpr::Rax), immediate(0) });
    assembler.jumpTo(generic, ConditionCode::NotEqual);
    emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)) });
    emit(Mnemonic::Sub64RI8, { gpr(Gpr::Rax), immediate(2) });
    assembler.jumpTo(generic, ConditionCode::Below);
    // A context callable's record is tagged (runtime::TypedHostContextTag): out of line (contextEntry below),
    // which takes the FunctionEntry poll's step alone, the thunk's frame taking the HostReturn poll's.
    auto const contextEntry = assembler.label();
    auto const entered = assembler.label();
    emit(Mnemonic::Test64RI, { gpr(HostAdapterRecord), immediate(1) });
    assembler.jumpTo(contextEntry, ConditionCode::NotEqual);
    emit(Mnemonic::Mov64MR, { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), gpr(Gpr::Rax) });
    assembler.bind(entered);
    // 3. The thunk's words under the host convention: thunk(callable, frame, words...), after Microsoft x64's
    // hidden result pointer.
    auto words = std::pmr::vector<ThunkWord> { &memory };
    for (auto const [index, type]: core::views::enumerate(parameters))
    {
        auto const& source = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
        words.push_back(ThunkWord { .type = type, .part = 0, .source = source });
        if (type == Type::V128 && !native)
            words.push_back(ThunkWord { .type = type, .part = 1, .source = source });
    }
    moveThunkArguments(assembler,
                       words,
                       host,
                       lead,
                       bytes + SavedFramePointerBytes + ReturnAddressBytes,
                       native ? VectorPassing::Native : VectorPassing::Words,
                       memory);
    auto const registerOf = [&](std::size_t position) {
        return static_cast<Gpr>(std::get<PhysicalRegister>(host.arguments.locations[position]).number);
    };
    if (lead != 0)
        emit(Mnemonic::Lea64RM, { gpr(registerOf(0)), at(Gpr::Rsp, resultArea) });
    constexpr auto CallableAt = static_cast<int64_t>(offsetof(runtime::TypedHostRecord, callable));
    constexpr auto ThunkAt = static_cast<int64_t>(offsetof(runtime::TypedHostRecord, thunk));
    emit(Mnemonic::Mov64RM, { gpr(registerOf(lead)), at(HostAdapterRecord, CallableAt) });
    emit(Mnemonic::Lea64RM,
         { gpr(registerOf(lead + 1)), at(Gpr::R15, offsetOf(ExecutionStateField::TypedHostFrame)) });
    // The thunk through a register, never `call [r11 + thunk]`: a call through memory is microcoded on Zen 5
    // (six ops, about two cycles more than a load and a call through a register), on every typed host call.
    // rax is no argument register of either host convention, and the thunk is not variadic.
    emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(HostAdapterRecord, ThunkAt) });
    emit(Mnemonic::Call64R, { gpr(Gpr::Rax) });
    // The outcome in rax (the status) and rdx (the value).
    if (lead != 0)
    {
        emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(Gpr::Rsp, resultArea) });
        emit(Mnemonic::Mov64RM, { gpr(Gpr::Rdx), at(Gpr::Rsp, resultArea + 8) });
    }
    // 4. A leaf's HostReturn poll first, trap or not, as runtime::callHostFunction() polls: its own trap
    // replaces the host's. A context callable's call took its polls in the executor's frame, and says how it
    // ended.
    // A V128 result comes back in xmm0 (System V) or whole in rax and rdx, its status apart in the frame
    // (vectorStatus), read into
    // r10.
    auto const vector = results.size() == 1 && results[0] == Type::V128;
    auto const status = vector ? Gpr::R10 : Gpr::Rax;
    auto const vectorStatus = at(Gpr::R15,
                                 offsetOf(ExecutionStateField::TypedHostFrame)
                                     + static_cast<int64_t>(offsetof(runtime::TypedHostFrame, vectorStatus)));
    auto const readStatus = [&] {
        if (vector)
            emit(Mnemonic::Mov64RM, { gpr(status), vectorStatus });
    };
    auto const clearStatus = [&] {
        if (vector)
            emit(Mnemonic::Mov64MI32, { vectorStatus, immediate(0) });
    };
    auto const nonzero = assembler.label();
    auto const leafReturn = assembler.label();
    auto const deliver = assembler.label();
    auto const resumed = assembler.label();
    readStatus();
    emit(Mnemonic::Test64RR, { gpr(status), gpr(status) });
    assembler.jumpTo(nonzero, ConditionCode::NotEqual);
    assembler.bind(leafReturn);
    emit(Mnemonic::Mov64RM,
         { gpr(HostAdapterRecord), at(Gpr::R15, offsetOf(ExecutionStateField::InterruptFlag)) });
    emit(Mnemonic::Cmp8MI, { at(HostAdapterRecord), immediate(0) });
    assembler.jumpTo(slowReturn, ConditionCode::NotEqual);
    assembler.bind(polled);
    readStatus();
    emit(Mnemonic::Test64RR, { gpr(status), gpr(status) });
    assembler.jumpTo(failed, ConditionCode::NotEqual);
    assembler.bind(deliver);
    deliverThunkResult(
        assembler, results, assignment, host, native ? VectorPassing::Native : VectorPassing::Words);
    leave(HostAdapterStatus::Done);
    // Any other status: a context callable's that returned, a leaf's abrupt end (its poll still to take), a
    // context callable's exception that a Wasm frame catches, or an end already pending.
    assembler.bind(nonzero);
    auto const statusIs = [&](uint64_t value, machine::CodeLabel target) {
        emit(Mnemonic::Cmp64RI8, { gpr(status), immediate(static_cast<int64_t>(value)) });
        assembler.jumpTo(target, ConditionCode::Equal);
    };
    // A leaf's abrupt end keeps its status, read again once polled; every other is spent here.
    statusIs(runtime::TypedHostAbrupt, leafReturn);
    clearStatus();
    statusIs(runtime::TypedHostContextReturned, deliver);
    statusIs(runtime::TypedHostResumed, resumed);
    assembler.jumpTo(pending);
    // The HostReturn poll's slow path: PollSlow, the outcome kept around it; nothing else lives here.
    assembler.bind(slowReturn);
    auto const pollFailed = assembler.label();
    // The step the entry took for this poll, given back: PollSlow takes it, as the generic path's poll would.
    emit(Mnemonic::Add64MI8, { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), immediate(1) });
    // A native V128 result waits in xmm0, which PollSlow may clobber: kept below the pair, 16 bytes more.
    auto const keepsVector = vector && native;
    auto const keptBytes = keepsVector ? int64_t { 32 } : int64_t { 16 };
    emit(Mnemonic::Push64R, { gpr(Gpr::Rax) });
    emit(Mnemonic::Push64R, { gpr(Gpr::Rdx) });
    if (keepsVector)
    {
        emit(Mnemonic::Sub64RI8, { gpr(Gpr::Rsp), immediate(16) });
        emit(Mnemonic::MovupsMR, { at(Gpr::Rsp, 0), physicalOperand(Xmm::Xmm0) });
    }
    callStub(RuntimeStub::PollSlow,
             static_cast<int64_t>(std::to_underlying(runtime::PollSite::HostReturn)),
             pollFailed);
    if (keepsVector)
    {
        emit(Mnemonic::MovupsRM, { physicalOperand(Xmm::Xmm0), at(Gpr::Rsp, 0) });
        emit(Mnemonic::Add64RI8, { gpr(Gpr::Rsp), immediate(16) });
    }
    emit(Mnemonic::Pop64R, { gpr(Gpr::Rdx) });
    emit(Mnemonic::Pop64R, { gpr(Gpr::Rax) });
    assembler.jumpTo(polled);
    assembler.bind(pollFailed);
    emit(Mnemonic::Add64RI8, { gpr(Gpr::Rsp), immediate(keptBytes) });
    clearStatus();
    assembler.jumpTo(pending);
    // The Abrupt the thunk left in the frame, pending: the stub never succeeds.
    assembler.bind(failed);
    clearStatus();
    callStub(RuntimeStub::TypedHostFailed, std::nullopt, pending);
    assembler.bind(pending);
    leave(HostAdapterStatus::Pending);
    assembler.bind(resumed);
    leave(HostAdapterStatus::Resumed);
    assembler.bind(generic);
    leave(HostAdapterStatus::Generic);
    // A context callable's entry, out of line: its record untagged; one step taken, the FunctionEntry poll's,
    // its HostReturn poll being the thunk's frame's (the executor's, or a re-entry callable's bracket),
    // through the store; and its caller, this instance's context, written where that frame reads it. Neither
    // rax nor r11 is an argument register, nor is r14, which the internal convention preserves.
    assembler.bind(contextEntry);
    emit(Mnemonic::Sub64RI8, { gpr(HostAdapterRecord), immediate(1) });
    emit(Mnemonic::Add64RI8, { gpr(Gpr::Rax), immediate(1) });
    emit(Mnemonic::Mov64MR, { at(Gpr::R15, offsetOf(ExecutionStateField::StepsLeft)), gpr(Gpr::Rax) });
    emit(Mnemonic::Mov64MR,
         { at(Gpr::R15,
              offsetOf(ExecutionStateField::TypedHostFrame)
                  + static_cast<int64_t>(offsetof(runtime::TypedHostFrame, caller))),
           gpr(Gpr::R14) });
    assembler.jumpTo(entered);
}

namespace
{
    void hostCall(FunctionEmitter& emitter, OutOfLinePath const& path, HostCallEnding ending)
    {
        // Every register but r14, r15 and those the internal convention preserves is free here: the call
        // declared them clobbered. r11 holds the scratch; r10 holds the row until the function address is
        // read from it into xmm14, where it waits for the stub call, and then, with xmm15, a value read from
        // the stack; rax a stack Ref's word; r9 a temporary once the call returned.
        auto& assembler = emitter.assembler();
        auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
            assembler.emit(mnemonic, operands);
        };
        auto const signature = signatureOf(emitter, path.instruction);
        auto const assignment = machine::assignCall(
            emitter.conventions().internal, signature.parameters, signature.results, emitter.memory());
        auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
        auto const resultArea = static_cast<int64_t>(assignment.arguments.memoryBytes);
        constexpr auto Cell = static_cast<int64_t>(sizeof(runtime::RawValue));
        constexpr auto Word = int64_t { 8 };
        auto const scratchOf = [](Type type) {
            if (type == Type::Ref)
                return physical(Gpr::Rax);
            return machine::registerClassOf(type) == RegisterClass::Float ? physical(Xmm::Xmm15)
                                                                          : physical(Gpr::R10);
        };
        assembler.bind(path.label);
        // A typed leaf host function's row holds its record: called natively, its cell results (if any) read
        // by the generic path's tail below (docs/design/typed-host-functions.md).
        auto const cellResults = assembler.label();
        if (emitter.labels().hostAdapters != nullptr
            && typedLeafSignature(signature.parameters, signature.results))
        {
            auto const generic = assembler.label();
            typedLeafSite(emitter,
                          path,
                          ending,
                          assignment,
                          signature.parameters,
                          signature.results,
                          cellResults,
                          generic);
            assembler.bind(generic);
        }
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(Gpr::R11), at(Gpr::R15, offsetOf(ExecutionStateField::HostScratch)) });
        assembler.emit(
            Mnemonic::MovdXM,
            { physicalOperand(Xmm::Xmm14), at(Gpr::R10, offsetOf(FunctionDispatchField::Address)) });
        for (auto const [index, type]: core::views::enumerate(signature.parameters))
        {
            auto const cell = static_cast<int64_t>(index) * Cell;
            auto const& location = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
            auto const* reg = std::get_if<PhysicalRegister>(&location);
            auto const source = reg != nullptr ? *reg : scratchOf(type);
            if (reg == nullptr)
                assembler.emit(
                    valueFormOf(type).load,
                    { operandOf(source),
                      at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
            // The cell as machine::HostCellTable's row of the type says.
            switch (machine::hostCellFormOf(type))
            {
                case machine::HostCellForm::ReferenceWords:
                    refWordToCell(
                        emit,
                        [&](RefRegister which, OperandRole /*role*/) {
                            return which == RefRegister::Word ? operandOf(source) : gpr(Gpr::R10);
                        },
                        at(Gpr::R11, cell),
                        at(Gpr::R11, cell + Word));
                    break;
                case machine::HostCellForm::LowWord:
                    // Its bits in word 0, zero-extended, and 0 in word 1.
                    assembler.emit(Mnemonic::Mov64MI32, { at(Gpr::R11, cell), immediate(0) });
                    assembler.emit(Mnemonic::Mov64MI32, { at(Gpr::R11, cell + Word), immediate(0) });
                    assembler.emit(valueFormOf(type).store, { at(Gpr::R11, cell), operandOf(source) });
                    break;
                case machine::HostCellForm::TwoWords:
                    // Both words at once, the low 64 bits first (P5b Decision D4).
                    assembler.emit(valueFormOf(type).store, { at(Gpr::R11, cell), operandOf(source) });
                    break;
            }
        }
        assembler.emit(Mnemonic::MovqRX, { gpr(Gpr::Rax), physicalOperand(Xmm::Xmm14) });
        // A tail call's results in memory go through the pointer it was given and forwards (rdi), which the
        // host call would clobber: kept past the stub's outgoing area, which the tail call reserved.
        auto const pointerSlot =
            static_cast<int64_t>(tailPointerSlotOf(emitter.conventions().host, emitter.memory()));
        auto const pointer = ending == HostCallEnding::Returns && hidden != 0
                                 ? std::get_if<PhysicalRegister>(&*assignment.resultPointer)
                                 : nullptr;
        if (pointer != nullptr)
            assembler.emit(Mnemonic::Mov64MR, { at(Gpr::Rsp, pointerSlot), operandOf(*pointer) });
        auto const arguments =
            std::to_array<StubArgument>({ { .reg = Gpr::R15 }, { .reg = Gpr::R14 }, { .reg = Gpr::Rax } });
        // A host that throws unwinds from the dispatched call's site, or, on a tail call's path, from this
        // call's own Discarded one (P5b Decisions D7, D15): its exit recorded, and Resume taken.
        auto unwinding = std::optional<StubUnwinding> {};
        if (emitter.recordsExits())
            unwinding = ending == HostCallEnding::Returns ? StubUnwinding { .site = path.instruction }
                                                          : StubUnwinding { .exit = path.site };
        callStubNow(emitter, RuntimeStub::CallHost, arguments, FramePhase::Body, unwinding);
        assembler.bind(cellResults);
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(Gpr::R11), at(Gpr::R15, offsetOf(ExecutionStateField::HostScratch)) });
        if (pointer != nullptr)
            assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::R8), at(Gpr::Rsp, pointerSlot) });
        for (auto const [index, location]: core::views::enumerate(assignment.results.locations))
        {
            auto const type = signature.results[static_cast<std::size_t>(index)];
            auto const cell = static_cast<int64_t>(index) * Cell;
            auto const* reg = std::get_if<PhysicalRegister>(&location);
            auto target = type == Type::Ref ? physical(Gpr::R10) : scratchOf(type);
            if (reg != nullptr)
                target = *reg;
            if (type == Type::Ref)
                refWordFromCell(
                    emit,
                    [&](RefRegister which, OperandRole /*role*/) {
                        return which == RefRegister::Word ? operandOf(target) : gpr(Gpr::R9);
                    },
                    at(Gpr::R11, cell),
                    at(Gpr::R11, cell + Word));
            else
                assembler.emit(valueFormOf(type).load, { operandOf(target), at(Gpr::R11, cell) });
            if (reg == nullptr)
            {
                // r8 returns nothing under the internal convention, nor does it hold a value read here.
                auto const offset = static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes);
                // A stack result takes its slot whole: a word, or a vector's 16 bytes.
                auto const wordStore =
                    target.registerClass == RegisterClass::Float ? Mnemonic::MovsdMR : Mnemonic::Mov64MR;
                assembler.emit(machine::hostCellFormOf(type) == machine::HostCellForm::TwoWords
                                   ? valueFormOf(type).store
                                   : wordStore,
                               { pointer != nullptr ? at(Gpr::R8, offset) : at(Gpr::Rsp, resultArea + offset),
                                 operandOf(target) });
            }
        }
        if (ending == HostCallEnding::Resumes)
        {
            assembler.jumpTo(path.resume);
            return;
        }
        // The tail call released the frame before its callee, as the reference's tailCall does: the host's
        // results are the function's, returned to its caller.
        leaveFrame(emitter, tailOperandsOf(emitter, path.instruction).incoming);
    }
} // namespace

namespace
{
    /// Branches to @p ifTrue on @p condition, else to @p ifFalse, falling through to the next block.
    void branchTo(Assembler& assembler,
                  ConditionCode condition,
                  MachineOperand const& ifTrue,
                  MachineOperand const& ifFalse,
                  std::optional<machine::BlockId> next)
    {
        auto const isNext = [&](MachineOperand const& label) {
            return next && std::get<machine::LabelOperand>(label).block == *next;
        };
        if (isNext(ifTrue))
        {
            assembler.emit(Mnemonic::Jcc, { conditionOperand(inverse(condition)), ifFalse });
            return;
        }
        assembler.emit(Mnemonic::Jcc, { conditionOperand(condition), ifTrue });
        if (!isNext(ifFalse))
            assembler.emit(Mnemonic::Jmp, { ifFalse });
    }

    /// The trap code of @p operand, an Immediate.
    [[nodiscard]] TrapCode trapCodeOf(MachineOperand const& operand) noexcept
    {
        return static_cast<TrapCode>(immediateOf(operand));
    }

    /// The step countdown a trap site's trap path stores: its operand at @p position when it has one
    /// (Writer::trapsStore()); none, the execution state holding it, when not.
    [[nodiscard]] std::optional<PhysicalRegister> trapCountdownOf(std::span<MachineOperand const> operands,
                                                                  std::size_t position)
    {
        if (operands.size() <= position)
            return std::nullopt;
        return registerOf(operands[position]);
    }
} // namespace

void FunctionEmitter::expand(uint32_t instruction, std::optional<machine::BlockId> next, ConditionFlags flags)
{
    auto const operands = _function->operands(instruction);
    auto const pseudo = pseudoOf(_function->instruction(instruction).opcode);
    Require(pseudo.has_value());
    auto& assembler = *_assembler;
    switch (*pseudo)
    {
        case Pseudo::Branch:
            if (flags != ConditionFlags::ZeroOfCondition)
                assembler.emit(Mnemonic::Test32RR, { operands[0], operands[0] });
            branchTo(assembler, ConditionCode::NotEqual, operands[1], operands[2], next);
            return;
        case Pseudo::CompareBranch:
        case Pseudo::FloatCompareBranch:
            assembler.emit(static_cast<Mnemonic>(immediateOf(operands[0])), { operands[2], operands[3] });
            branchTo(assembler,
                     static_cast<ConditionCode>(immediateOf(operands[1])),
                     operands[4],
                     operands[5],
                     next);
            return;
        case Pseudo::Switch: switchTable(*this, instruction); return;
        case Pseudo::Return: leaveFrame(*this, static_cast<uint32_t>(immediateOf(operands[4]))); return;
        case Pseudo::TailCallDirect:
        case Pseudo::TailCallDispatched: tailCall(*this, instruction); return;
        case Pseudo::Trap:
            assembler.jumpTo(
                trapSiteOf(trapCodeOf(operands[0]), FramePhase::Body, trapCountdownOf(operands, 1)));
            return;
        case Pseudo::TrapIf:
            assembler.jumpTo(
                trapSiteOf(trapCodeOf(operands[1]), FramePhase::Body, trapCountdownOf(operands, 2)),
                static_cast<ConditionCode>(immediateOf(operands[0])));
            return;
        case Pseudo::TrapIfSubject: {
            auto const site = assembler.label();
            defer(OutOfLinePath { .kind = OutOfLinePath::Kind::TrapSubject,
                                  .label = site,
                                  .instruction = instruction,
                                  .code = trapCodeOf(operands[1]),
                                  .reg = registerOf(operands[2]),
                                  .countdown = trapCountdownOf(operands, 3) });
            assembler.jumpTo(site, static_cast<ConditionCode>(immediateOf(operands[0])));
        }
            return;
        case Pseudo::TrapIfPending:
            assembler.jumpTo(pendingExit(FramePhase::Body),
                             static_cast<ConditionCode>(immediateOf(operands[0])));
            return;
        case Pseudo::LoadIncomingGeneral:
        case Pseudo::LoadIncomingFloat:
        case Pseudo::LoadIncomingVector: {
            auto const offset = static_cast<int64_t>(_frame->totalBytes) + immediateOf(operands[1]);
            auto const form = slotLoadOf(slotClassOf(*pseudo), registerOf(operands[0]));
            assembler.emit(form, { operands[0], at(Gpr::Rsp, offset) });
        }
            return;
        case Pseudo::Poll:
            poll(*this,
                 instruction,
                 PollRegisters { .steps = registerOf(operands[0]), .flag = registerOf(operands[1]) });
            return;
        case Pseudo::PollCountdown:
            poll(
                *this, instruction, PollRegisters { .steps = registerOf(operands[0]), .flag = std::nullopt });
            return;
        case Pseudo::PollStored: poll(*this, instruction, std::nullopt); return;
        case Pseudo::CallDirect: {
            auto const codeIndex = static_cast<std::size_t>(immediateOf(operands[0]));
            Require(codeIndex < _labels->functions.size());
            assembler.callTo(_labels->functions[codeIndex]);
            recordReturnAddress(*this, instruction);
            afterWasmCall(*this,
                          static_cast<uint32_t>(immediateOf(operands[1])),
                          static_cast<machine::ContextOnReturn>(immediateOf(operands[2])));
        }
            return;
        case Pseudo::CallDispatched: callDispatched(*this, instruction); return;
        case Pseudo::CallStub: {
            auto const stub = immediateOf(operands[0]);
            // A throw's stub call is its site (P5b Decision D16), its exit frame recorded first (D17): its
            // own return address, where the walk starts. So is a wait's, which may suspend its fiber while
            // another of the store sweeps (ExitRecordingStubs).
            auto const records = recordsExitFrame(static_cast<uint64_t>(stub));
            auto const returned = assembler.label();
            if (records)
                recordExitFrame(assembler, returned);
            callStubEntry(assembler, static_cast<RuntimeStub>(stub));
            assembler.bind(returned);
            if (records)
                recordReturnAddress(*this, instruction);
        }
            return;
        case Pseudo::ThrowExit:
            // A throw's stub returns Resume or a pending Abrupt, never StubSucceeded.
            assembler.jumpTo(unwoundExit());
            return;
        case Pseudo::Entry: return; // enterFrame() ran it before the frame
        case Pseudo::RestoreInstanceContext:
            assembler.emit(Mnemonic::Mov64RR, { gpr(Gpr::R14), operands[0] });
            return;
        case Pseudo::CopyMemory:
        case Pseudo::SharedCopyMemory: copyMemory(*this, instruction); return;
        case Pseudo::FillMemory:
        case Pseudo::SharedFillMemory: fillMemory(*this, instruction); return;
        case Pseudo::AtomicLoop: atomicLoop(*this, instruction); return;
        case Pseudo::LoadVectorConstant: {
            // Zero is pxor and all ones pcmpeqd of the register with itself, which no instruction before
            // need have written; any other constant is RIP-relative to its entry in the module's pool (P5b
            // Decision D11), ±2 GiB from anywhere in the module: no island. movdqu reads any address; the
            // pool keeps each entry 16-aligned.
            auto const low = static_cast<uint64_t>(immediateOf(operands[1]));
            auto const high = static_cast<uint64_t>(immediateOf(operands[2]));
            if (auto const idiom = vectorIdiomOf(low, high))
            {
                auto const vex = assembler.encoding() != VectorEncoding::Legacy;
                auto const form = vex ? *vexFormOf(*idiom) : *idiom;
                if (vex)
                    assembler.emit(form, { operands[0], operands[0], operands[0] });
                else
                    assembler.emit(form, { operands[0], operands[0] });
                return;
            }
            Require(_labels->vectorConstants != nullptr);
            auto const entry = _labels->vectorConstants->labelOf(low, high);
            auto const constant = MachineOperand { machine::ConstantOperand { .slot = 0 } };
            assembler.emit(
                Mnemonic::MovdquRM, std::to_array({ operands[0], constant }), std::span { &entry, 1 });
            return;
        }
    }
}

std::expected<void, CompileError> FunctionEmitter::finish(CancellationPoll& poll)
{
    auto& assembler = *_assembler;
    for (auto const& path: _deferred)
    {
        if (auto polled = poll.step(1); !polled)
            return polled;
        switch (path.kind)
        {
            case OutOfLinePath::Kind::TrapSubject:
                assembler.bind(path.label);
                trapSite(*this, path.code, path.reg, path.countdown);
                break;
            case OutOfLinePath::Kind::PollSlow: pollSlowPath(*this, path); break;
            case OutOfLinePath::Kind::CopyMemory: copyMemorySlowPath(*this, path); break;
            case OutOfLinePath::Kind::FillMemory: fillMemorySlowPath(*this, path); break;
            case OutOfLinePath::Kind::EntryPoll: break; // last, a frame of its own (below)
            case OutOfLinePath::Kind::HostCall: hostCallPath(*this, path); break;
            case OutOfLinePath::Kind::TailHostCall: tailHostCallPath(*this, path); break;
            case OutOfLinePath::Kind::TailShuffle: break; // after the body's exits, a range of their own
            case OutOfLinePath::Kind::JumpTable: {
                // count + 1 entries: the targets, then the fallback (the clamp's entry); each the target's
                // displacement from the table.
                auto const operands = _function->operands(path.instruction);
                auto const targets = operands.subspan(6);
                if (auto polled = poll.step(targets.size()); !polled)
                    return polled;
                assembler.bind(path.label);
                auto const entry = [&](MachineOperand const& target) {
                    auto const block = std::get<machine::LabelOperand>(target).block;
                    assembler.buffer().emitFixup(
                        machine::FixupRequest { .kind = machine::FixupKind::TableEntry32,
                                                .target = assembler.blockLabel(block),
                                                .anchor = path.label });
                    assembler.buffer().emitLittleEndian(0, 4);
                };
                for (auto const& target: targets)
                    entry(target);
                entry(operands[5]);
                break;
            }
        }
    }
    if (_unwoundExit)
        resumeSequence(); // which names the body's pending exit, emitted after it
    emitExits(FramePhase::Body, PendingExit::Emitted);
    // A resizing tail call's shuffle moves the frame link and switches rbp to it, so that what the function's
    // frame description says no longer holds (P7's frames-are-code-ranges rule, P5b Decision D7): its code
    // lies in a link-only range, entered with rbp pushed and established at the moved link, as it describes.
    auto& frames = assembler.buffer();
    auto linkOnly = false;
    for (auto const& path: _deferred)
    {
        if (path.kind != OutOfLinePath::Kind::TailShuffle)
            continue;
        if (!linkOnly)
        {
            frames.recordFrame(ReturnAddressSigning::None);
            frames.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
            frames.recordUnwind(UnwindOperation::SetFramePointer, std::to_underlying(Gpr::Rbp), 0);
            linkOnly = true;
        }
        tailShufflePath(*this, path);
    }
    // What runs before the frame is built (FramePhase::PreFrame): the FunctionEntry poll's slow path, below
    // the frame pointer the prologue established, its rsp its own, and every exit the prologue's checks and
    // it take. It unwinds as the frame it is entered with, which only its own description can say (the
    // function's would pop registers not yet pushed). Last, so that the function's range ends where it
    // starts; left open, so that whatever follows before the next frame (the pad before the trampoline) lies
    // in a range too.
    auto& buffer = assembler.buffer();
    buffer.recordFrame(ReturnAddressSigning::None);
    buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
    buffer.recordUnwind(UnwindOperation::SetFramePointer, std::to_underlying(Gpr::Rbp), 0);
    auto pollsAtEntry = false;
    for (auto const& path: _deferred)
        if (path.kind == OutOfLinePath::Kind::EntryPoll)
        {
            entrySlowPath(*this, path);
            pollsAtEntry = true;
        }
    emitExits(FramePhase::PreFrame, pollsAtEntry ? PendingExit::Emitted : PendingExit::Omitted);
    return {};
}

void FunctionEmitter::emitExits(FramePhase phase, PendingExit pending)
{
    auto& assembler = *_assembler;
    for (auto const& site: _trapSites)
        if (site.phase == phase)
        {
            assembler.bind(site.label);
            trapSite(*this, site.code, std::nullopt, site.countdown);
        }
    if (pending == PendingExit::Omitted)
        return;
    assembler.bind(pendingExit(phase));
    assembler.jumpTo(_labels->trapExit);
}

} // namespace isoline::compiler::x86_64
