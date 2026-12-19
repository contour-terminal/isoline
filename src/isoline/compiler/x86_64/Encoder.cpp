// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Encoder.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

namespace isoline::compiler::x86_64
{

namespace
{
    using machine::CodeBuffer;
    using machine::CodeLabel;
    using machine::ConstantOperand;
    using machine::FixupKind;
    using machine::FixupRequest;
    using machine::IndexExtension;
    using machine::LabelOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterKind;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// Whether an instruction needs a REX for its 8-bit operands alone.
    enum class ByteRex : uint8_t
    {
        Optional, ///< None names spl, bpl, sil or dil.
        Required, ///< One does: without a REX, 4–7 are ah, ch, dh and bh.
    };

    /// The rm field and REX.B of a register in ModRM.rm or the opcode's low bits, and REX.X with a SIB.
    struct Rex
    {
        uint8_t w = 0;
        uint8_t r = 0;
        uint8_t x = 0;
        uint8_t b = 0;
        ByteRex byteRex = ByteRex::Optional; ///< Whether an 8-bit operand needs a REX of its own.

        [[nodiscard]] bool needed() const noexcept
        {
            return byteRex == ByteRex::Required || (w | r | x | b) != 0;
        }
        [[nodiscard]] uint8_t byte() const noexcept
        {
            return static_cast<uint8_t>(0x40U | (w << 3U) | (r << 2U) | (x << 1U) | b);
        }
    };

    /// Whether a memory operand takes a SIB byte. (A presence enum rather than std::optional: GCC 14's
    /// -Wmaybe-uninitialized misreads an optional member of a designated-initialized aggregate.)
    enum class SibByte : uint8_t
    {
        None,    ///< ModRM alone.
        Present, ///< A SIB byte follows ModRM.
    };

    /// What a memory operand's displacement field holds.
    enum class Displacement : uint8_t
    {
        Value,       ///< The displacement itself, displacementBytes wide.
        RipRelative, ///< A rel32 to ripTarget, counted from the instruction's end.
    };

    /// What a memory operand becomes: ModRM's mod and rm, a SIB byte when it takes one, and the
    /// displacement's width (0, 1 or 4), or a rip-relative label.
    struct MemoryEncoding
    {
        uint8_t mod = 0;
        uint8_t rm = 0;
        SibByte sibByte = SibByte::None;
        uint8_t sib = 0;
        uint8_t displacementBytes = 0;
        int32_t displacement = 0;
        Displacement displacementKind = Displacement::Value;
        CodeLabel ripTarget {}; ///< The label a RipRelative displacement reaches.
    };

    /// The instruction being assembled from its row and operands, before a byte is emitted.
    struct Assembly
    {
        Rex rex {};
        uint8_t regField = 0;
        std::optional<uint8_t> registerRm {}; ///< ModRM.rm holding a register (mod 3).
        std::optional<MemoryEncoding> memory {};
        uint8_t opcodeAddend = 0; ///< The opcode register's low bits, or the condition code.
        std::optional<int64_t> immediate {};
        std::optional<CodeLabel> relativeTarget {};
        uint8_t vexRegister = 0; ///< VEX.vvvv's register, uninverted: 0 also encodes an unused vvvv (1111);
                                 ///< an EVEX one's fifth bit is V'.
        uint8_t regHigh = 0;     ///< The fifth bit of ModRM.reg's register: EVEX.R'.
        uint8_t rmHigh = 0; ///< The fifth bit of a register in ModRM.rm: EVEX.X, which no index then uses.
    };

    /// The register an operand names, checked against its slot's kind: an XMM register below
    /// EvexVectorRegisters (encode() refuses one past RegistersPerFile without EVEX), a General one below
    /// RegistersPerFile, or an opmask register's number, which its Immediate holds.
    std::expected<uint8_t, EncodeError> registerOf(MachineOperand const& operand, OperandKind kind)
    {
        if (kind == OperandKind::Opmask)
        {
            auto const* opmask = std::get_if<machine::Immediate>(&operand);
            if (opmask == nullptr || opmask->value < 0 || std::cmp_greater_equal(opmask->value, OpmaskCount))
                return std::unexpected { EncodeError::OperandMismatch };
            return static_cast<uint8_t>(opmask->value);
        }
        auto const* reg = std::get_if<RegisterOperand>(&operand);
        if (reg == nullptr)
            return std::unexpected { EncodeError::OperandMismatch };
        if (reg->name.kind == RegisterKind::Virtual)
            return std::unexpected { EncodeError::UnallocatedRegister };
        auto const wanted = kind == OperandKind::Vector ? RegisterClass::Float : RegisterClass::General;
        auto const count = kind == OperandKind::Vector ? EvexVectorRegisters : RegistersPerFile;
        if (reg->name.kind != RegisterKind::Physical || reg->name.registerClass != wanted
            || reg->name.number >= count)
            return std::unexpected { EncodeError::OperandMismatch };
        return static_cast<uint8_t>(reg->name.number);
    }

    /// Whether an 8-bit operand in register @p number needs a REX to name it: spl, bpl, sil and dil (without
    /// one, 4–7 are ah, ch, dh and bh, which the compiler never uses).
    bool needsRexForByte(OperandKind kind, uint8_t number) noexcept
    {
        return kind == OperandKind::General8 && number >= 4 && number <= 7;
    }

    /// A base or index register of a memory operand: none, or a physical General register.
    std::expected<std::optional<uint8_t>, EncodeError> addressRegisterOf(RegisterName const& name)
    {
        if (name.kind == RegisterKind::None)
            return std::optional<uint8_t> {};
        if (name.kind == RegisterKind::Virtual)
            return std::unexpected { EncodeError::UnallocatedRegister };
        if (name.registerClass != RegisterClass::General || name.number >= RegistersPerFile)
            return std::unexpected { EncodeError::OperandMismatch };
        return std::optional { static_cast<uint8_t>(name.number) };
    }

    /// SIB's scale bits of @p scale.
    std::optional<uint8_t> scaleBitsOf(uint8_t scale) noexcept
    {
        switch (scale)
        {
            case 1: return 0;
            case 2: return 1;
            case 4: return 2;
            case 8: return 3;
            default: return std::nullopt;
        }
    }

    /// Whether @p displacement is a disp8 under the disp8 scale @p scale (EVEX's N; 1 otherwise): a multiple
    /// of it whose quotient fits a signed byte.
    bool isDisplacement8(int32_t displacement, uint8_t scale) noexcept
    {
        return displacement % scale == 0 && displacement / scale >= std::numeric_limits<int8_t>::min()
               && displacement / scale <= std::numeric_limits<int8_t>::max();
    }

    /// The ModRM, SIB and displacement of a base + index × scale + displacement address, a disp8 scaled by
    /// @p displacementScale (EVEX's N, P5b D24; 1 under any other prefix).
    std::expected<MemoryEncoding, EncodeError> encodeAddress(MemoryOperand const& address,
                                                             Rex& rex,
                                                             uint8_t displacementScale)
    {
        if (address.extension != IndexExtension::None)
            return std::unexpected { EncodeError::IndexExtensionUnsupported };
        auto const base = addressRegisterOf(address.base);
        if (!base)
            return std::unexpected { base.error() };
        auto const index = addressRegisterOf(address.index);
        if (!index)
            return std::unexpected { index.error() };
        if (address.displacement < std::numeric_limits<int32_t>::min()
            || address.displacement > std::numeric_limits<int32_t>::max())
            return std::unexpected { EncodeError::DisplacementOutOfRange };
        if (!base->has_value() && !index->has_value())
            return std::unexpected { EncodeError::AbsoluteAddress };
        // rbp and r13 as a base take a displacement byte (below); with an index of scale 1 and no
        // displacement, base and index trade places, base + index being the same address: a byte shorter, and
        // a load that needs no displacement adder on its path (#42: switch's x[i] in guard-page code, [r13 +
        // r8 + 0]).
        auto baseRegister = *base;
        auto indexRegister = *index;
        if (baseRegister.has_value() && indexRegister.has_value() && address.scale == 1
            && address.displacement == 0 && (*baseRegister & 7U) == 0b101U && (*indexRegister & 7U) != 0b101U)
            std::swap(baseRegister, indexRegister);
        auto scaleBits = uint8_t { 0 };
        if (indexRegister.has_value())
        {
            if (*indexRegister == static_cast<uint8_t>(Gpr::Rsp))
                return std::unexpected { EncodeError::IndexIsStackPointer };
            auto const bits = scaleBitsOf(address.scale);
            if (!bits)
                return std::unexpected { EncodeError::InvalidScale };
            scaleBits = *bits;
            rex.x = static_cast<uint8_t>((uint32_t { *indexRegister } >> 3U) & 1U);
        }

        auto encoding = MemoryEncoding { .displacement = static_cast<int32_t>(address.displacement) };
        constexpr auto SibFollows = uint8_t { 0b100 };  // rm 100: a SIB byte follows
        constexpr auto NoBaseOrRbp = uint8_t { 0b101 }; // a base of 101 under mod 00: no base, disp32
        if (!baseRegister.has_value())
        {
            // An index without a base: SIB's base 101 under mod 00, always a disp32.
            encoding.mod = 0b00;
            encoding.rm = SibFollows;
            encoding.sibByte = SibByte::Present;
            encoding.sib =
                static_cast<uint8_t>((scaleBits << 6U) | ((*indexRegister & 7U) << 3U) | NoBaseOrRbp);
            encoding.displacementBytes = 4;
            return encoding;
        }
        auto const baseLow = static_cast<uint8_t>(*baseRegister & 7U);
        rex.b = static_cast<uint8_t>((uint32_t { *baseRegister } >> 3U) & 1U);
        // rbp and r13 as a base take a displacement: mod 00 with rm or SIB base 101 means none, or rip.
        if (encoding.displacement == 0 && baseLow != NoBaseOrRbp)
            encoding.mod = 0b00;
        else if (isDisplacement8(encoding.displacement, displacementScale))
        {
            encoding.mod = 0b01;
            encoding.displacementBytes = 1;
            encoding.displacement /= displacementScale;
        }
        else
        {
            encoding.mod = 0b10;
            encoding.displacementBytes = 4;
        }
        // rsp and r12 as a base take a SIB (rm 100 means one follows); so does any index.
        if (indexRegister.has_value() || baseLow == SibFollows)
        {
            auto const indexBits =
                indexRegister.has_value() ? static_cast<uint8_t>(*indexRegister & 7U) : SibFollows;
            encoding.rm = SibFollows;
            encoding.sibByte = SibByte::Present;
            encoding.sib = static_cast<uint8_t>((scaleBits << 6U) | (indexBits << 3U) | baseLow);
        }
        else
            encoding.rm = baseLow;
        return encoding;
    }

    /// The label of slot @p index of @p labels.
    std::expected<CodeLabel, EncodeError> labelOf(std::span<CodeLabel const> labels, std::size_t index)
    {
        if (index >= labels.size())
            return std::unexpected { EncodeError::UnknownLabel };
        return labels[index];
    }

    /// A memory operand in ModRM.rm: an address, or rip + a constant's label.
    std::expected<MemoryEncoding, EncodeError> encodeMemory(MachineOperand const& operand,
                                                            EncodeLabels const& labels,
                                                            Rex& rex,
                                                            uint8_t displacementScale)
    {
        if (auto const* address = std::get_if<MemoryOperand>(&operand))
            return encodeAddress(*address, rex, displacementScale);
        if (auto const* constant = std::get_if<ConstantOperand>(&operand))
        {
            auto const label = labelOf(
                constant->pool == machine::ConstantPool::Module ? labels.vectorConstants : labels.constants,
                constant->slot);
            if (!label)
                return std::unexpected { label.error() };
            return MemoryEncoding { .mod = 0b00,
                                    .rm = 0b101,
                                    .displacementBytes = 4,
                                    .displacementKind = Displacement::RipRelative,
                                    .ripTarget = *label };
        }
        return std::unexpected { EncodeError::OperandMismatch };
    }

    /// Whether @p value fits the immediate kind @p kind; the rounding kind refuses an MXCSR mode apart.
    std::expected<int64_t, EncodeError> immediateOf(MachineOperand const& operand, OperandKind kind)
    {
        auto const* immediate = std::get_if<machine::Immediate>(&operand);
        if (immediate == nullptr)
            return std::unexpected { EncodeError::OperandMismatch };
        auto const value = immediate->value;
        auto const within = [value](int64_t lowest, int64_t highest) {
            return value >= lowest && value <= highest;
        };
        constexpr auto Int32Minimum = int64_t { std::numeric_limits<int32_t>::min() };
        constexpr auto Int32Maximum = int64_t { std::numeric_limits<int32_t>::max() };
        constexpr auto Uint32Maximum = int64_t { std::numeric_limits<uint32_t>::max() };
        auto fitsKind = true;
        switch (kind)
        {
            case OperandKind::Signed8: fitsKind = within(-128, 127); break;
            case OperandKind::Unsigned8: fitsKind = within(0, 255); break;
            case OperandKind::Signed32: fitsKind = within(Int32Minimum, Int32Maximum); break;
            // A 32-bit operation's immediate is its 32 bits, whichever way the selector extended them.
            case OperandKind::Unsigned32: fitsKind = within(Int32Minimum, Uint32Maximum); break;
            case OperandKind::Signed64: break;
            case OperandKind::Unsigned16: fitsKind = within(0, 0xffff); break;
            case OperandKind::Rounding:
                if (!within(0, 15))
                    return std::unexpected { EncodeError::ImmediateOutOfRange };
                // Bit 2 selects MXCSR's rounding mode: compiled code never reads it (P5 Global Constraints).
                if ((value & 0b100) != 0)
                    return std::unexpected { EncodeError::RoundingUsesMxcsr };
                break;
            case OperandKind::Predicate:
                fitsKind = within(0, static_cast<int64_t>(PredicateCount) - 1);
                break;
            case OperandKind::VexPredicate:
                fitsKind = within(0, static_cast<int64_t>(VexPredicateCount) - 1);
                break;
            case OperandKind::Condition:
                fitsKind = within(0, static_cast<int64_t>(ConditionCodeCount) - 1);
                break;
            // Every row's immediate and condition slots are of the kinds above (isWellFormed()).
            default: return std::unexpected { EncodeError::OperandMismatch }; // uncovered(non-immediate-kind)
        }
        if (!fitsKind)
            return std::unexpected { EncodeError::ImmediateOutOfRange };
        return value;
    }

    /// The bytes of each Immediate column value's field, by enumerator (a rel32 is a fixup, emitted apart).
    constexpr auto ImmediateFieldBytes = std::to_array<uint32_t>({ 0, 1, 4, 8, 0, 2 });
    static_assert(ImmediateFieldBytes.size() == static_cast<std::size_t>(Immediate::Bits16) + 1);

    /// The bytes of a row's immediate field.
    uint32_t immediateBytesOf(Immediate immediate) noexcept
    {
        return ImmediateFieldBytes[static_cast<std::size_t>(immediate)];
    }

    /// Places @p operand, of @p kind, in @p field of @p into; a memory operand's disp8 scaled by
    /// @p displacementScale.
    std::expected<void, EncodeError> place(Field field,
                                           OperandKind kind,
                                           MachineOperand const& operand,
                                           EncodeLabels const& labels,
                                           uint8_t displacementScale,
                                           Assembly& into)
    {
        switch (field)
        {
            case Field::ModRmReg: {
                auto const reg = registerOf(operand, kind);
                if (!reg)
                    return std::unexpected { reg.error() };
                into.rex.r = static_cast<uint8_t>((uint32_t { *reg } >> 3U) & 1U);
                into.regHigh = static_cast<uint8_t>(*reg >> 4U);
                if (needsRexForByte(kind, *reg))
                    into.rex.byteRex = ByteRex::Required;
                into.regField = static_cast<uint8_t>(*reg & 7U);
                return {};
            }
            case Field::ModRmRm: {
                if (namesRegister(kind))
                {
                    auto const reg = registerOf(operand, kind);
                    if (!reg)
                        return std::unexpected { reg.error() };
                    into.rex.b = static_cast<uint8_t>((uint32_t { *reg } >> 3U) & 1U);
                    into.rmHigh = static_cast<uint8_t>(*reg >> 4U);
                    if (needsRexForByte(kind, *reg))
                        into.rex.byteRex = ByteRex::Required;
                    into.registerRm = static_cast<uint8_t>(*reg & 7U);
                    return {};
                }
                auto memory = encodeMemory(operand, labels, into.rex, displacementScale);
                if (!memory)
                    return std::unexpected { memory.error() };
                into.memory = *memory;
                return {};
            }
            case Field::OpcodeRegister: {
                auto const reg = registerOf(operand, kind);
                if (!reg)
                    return std::unexpected { reg.error() };
                into.rex.b = static_cast<uint8_t>(*reg >> 3U);
                if (needsRexForByte(kind, *reg))
                    into.rex.byteRex = ByteRex::Required; // uncovered(byte-opcode-register)
                into.opcodeAddend = static_cast<uint8_t>(*reg & 7U);
                return {};
            }
            case Field::Immediate: {
                auto const value = immediateOf(operand, kind);
                if (!value)
                    return std::unexpected { value.error() };
                into.immediate = *value;
                return {};
            }
            case Field::Relative: {
                auto const* target = std::get_if<LabelOperand>(&operand);
                if (target == nullptr)
                    return std::unexpected { EncodeError::OperandMismatch };
                auto const label = labelOf(labels.blocks, static_cast<std::size_t>(target->block));
                if (!label)
                    return std::unexpected { label.error() };
                into.relativeTarget = *label;
                return {};
            }
            case Field::Condition: {
                auto const code = immediateOf(operand, kind);
                if (!code)
                    return std::unexpected { code.error() };
                into.opcodeAddend = static_cast<uint8_t>(*code);
                return {};
            }
            case Field::VexRegister: {
                auto const reg = registerOf(operand, kind);
                if (!reg)
                    return std::unexpected { reg.error() };
                into.vexRegister = *reg;
                return {};
            }
            case Field::ImmediateRegister: {
                auto const reg = registerOf(operand, kind);
                if (!reg)
                    return std::unexpected { reg.error() };
                into.immediate = int64_t { *reg } << 4U;
                return {};
            }
        }
        return {}; // uncovered(field-without-case)
    }

    /// Reads @p operands into an Assembly, field by field of @p row's form.
    std::expected<Assembly, EncodeError> assemble(EncodingRow const& row,
                                                  std::span<MachineOperand const> operands,
                                                  EncodeLabels const& labels,
                                                  uint8_t displacementScale)
    {
        auto const& form = formRow(row.form);
        auto const slots = explicitSlots(row);
        if (operands.size() != slots.size())
            return std::unexpected { EncodeError::OperandMismatch };
        auto assembly = Assembly {};
        assembly.rex.w = row.rexW == RexW::W1 ? 1 : 0;
        if (row.modRm != ModRm::None && row.modRm != ModRm::Register)
            assembly.regField =
                static_cast<uint8_t>(static_cast<uint8_t>(row.modRm) - static_cast<uint8_t>(ModRm::Digit0));
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
            if (auto placed = place(form.fields[index],
                                    slots[index].kind,
                                    operands[index],
                                    labels,
                                    displacementScale,
                                    assembly);
                !placed)
                return std::unexpected { placed.error() };
        return assembly;
    }

    /// Emits the VEX of @p prefix for @p assembly: C5, then ~R, ~vvvv, L and pp, where the map is 0F, W is 0
    /// and neither X nor B is set; otherwise C4, then ~R ~X ~B and the map, then W, ~vvvv, L and pp. A VEX
    /// row names no 8-bit register (Encoder.hpp checks), so no byte operand asks for a REX of its own.
    void emitVex(CodeBuffer& buffer, PrefixRow const& prefix, Assembly const& assembly)
    {
        auto const& rex = assembly.rex;
        auto const notR = static_cast<uint8_t>(~rex.r & 1U);
        auto const notVvvv = static_cast<uint8_t>(~assembly.vexRegister & 0b1111U);
        auto const tail = static_cast<uint8_t>((notVvvv << 3U) | (prefix.vexLength << 2U) | prefix.vexPp);
        if (prefix.vexMap == VexTwoByteMap && (rex.w | rex.x | rex.b) == 0)
        {
            buffer.emitLittleEndian(VexTwoBytes, 1);
            buffer.emitLittleEndian(static_cast<uint8_t>((notR << 7U) | tail), 1);
            return;
        }
        buffer.emitLittleEndian(VexThreeBytes, 1);
        buffer.emitLittleEndian(static_cast<uint8_t>((notR << 7U) | ((~rex.x & 1U) << 6U)
                                                     | ((~rex.b & 1U) << 5U) | prefix.vexMap),
                                1);
        buffer.emitLittleEndian(static_cast<uint8_t>((rex.w << 7U) | tail), 1);
    }

    /// Emits the EVEX of @p prefix's pp and map and of EVEX.W @p w for @p assembly (P5b D24): 62, then P0
    /// (~R ~X ~B ~R' 0 mmm), P1 (W ~vvvv 1 pp) and P2 (z L'L b ~V' aaa). R' and V' are the fifth bits of
    /// ModRM.reg's and vvvv's registers, X a register's in ModRM.rm or an index's fourth; L'L is 00 (D23).
    void emitEvex(CodeBuffer& buffer,
                  PrefixRow const& prefix,
                  RexW w,
                  Assembly const& assembly,
                  EvexOptions const& options)
    {
        auto const& rex = assembly.rex;
        auto const inverted = [](uint32_t bit) {
            return ~bit & 1U;
        };
        auto const x = uint32_t { rex.x } | uint32_t { assembly.rmHigh };
        auto const p0 =
            static_cast<uint8_t>((inverted(rex.r) << 7U) | (inverted(x) << 6U) | (inverted(rex.b) << 5U)
                                 | (inverted(assembly.regHigh) << 4U) | uint32_t { prefix.vexMap });
        auto const notVvvv = ~uint32_t { assembly.vexRegister } & 0b1111U;
        constexpr auto P1Fixed = 0b100U;
        auto const p1 = static_cast<uint8_t>(((w == RexW::W1 ? 1U : 0U) << 7U) | (notVvvv << 3U) | P1Fixed
                                             | uint32_t { prefix.vexPp });
        auto const z = options.zeroing == Zeroing::Zero ? 1U : 0U;
        auto const b = options.broadcast == EmbeddedBroadcast::Element ? 1U : 0U;
        auto const p2 = static_cast<uint8_t>((z << 7U) | (b << 4U)
                                             | (inverted(uint32_t { assembly.vexRegister } >> 4U) << 3U)
                                             | uint32_t { std::to_underlying(options.mask) });
        buffer.emitLittleEndian(EvexEscape, 1);
        buffer.emitLittleEndian(p0, 1);
        buffer.emitLittleEndian(p1, 1);
        buffer.emitLittleEndian(p2, 1);
    }

    /// Whether one of @p operands names an XMM register past RegistersPerFile in a vector slot of @p row:
    /// one only EVEX encodes.
    bool namesUpperVector(EncodingRow const& row, std::span<MachineOperand const> operands) noexcept
    {
        auto const slots = explicitSlots(row);
        for (auto const index: std::views::iota(std::size_t { 0 }, std::min(slots.size(), operands.size())))
            if (auto const* reg = std::get_if<RegisterOperand>(&operands[index]);
                reg != nullptr && slots[index].kind == OperandKind::Vector
                && reg->name.kind == RegisterKind::Physical && reg->name.number >= RegistersPerFile)
                return true;
        return false;
    }

    /// Emits the 32-bit field of a fixup to @p target, whose displacement counts from the instruction's
    /// end: @p trailing bytes after the field.
    void emitRelative(CodeBuffer& buffer, CodeLabel target, uint32_t trailing)
    {
        buffer.emitFixup(FixupRequest { .kind = FixupKind::Rel32,
                                        .target = target,
                                        .anchor = std::nullopt,
                                        .addend = -(4 + int64_t { trailing }) });
        buffer.emitLittleEndian(0, 4);
    }
} // namespace

std::string_view describe(EncodeError error) noexcept
{
    constexpr auto Names = std::to_array<std::string_view>({ "operand mismatch",
                                                             "unallocated register",
                                                             "displacement out of range",
                                                             "immediate out of range",
                                                             "invalid scale",
                                                             "index is the stack pointer",
                                                             "absolute address",
                                                             "index extension unsupported",
                                                             "rounding uses MXCSR",
                                                             "unknown label",
                                                             "no EVEX form",
                                                             "EVEX option refused" });
    static_assert(Names.size() == static_cast<std::size_t>(EncodeError::EvexOptionRefused) + 1);
    return Names[static_cast<std::size_t>(error)];
}

std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                        std::span<MachineOperand const> operands,
                                        EncodeLabels const& labels,
                                        CodeBuffer& buffer)
{
    return encode(mnemonic, operands, EvexOptions {}, labels, buffer);
}

std::expected<void, EncodeError> encode(Mnemonic mnemonic,
                                        std::span<MachineOperand const> operands,
                                        EvexOptions const& options,
                                        EncodeLabels const& labels,
                                        CodeBuffer& buffer)
{
    auto const& row = encodingRow(mnemonic);
    // The prefix is chosen per instance (P5b D24): EVEX for an EVEX row, and for a VEX row with an EVEX form
    // whose instance needs it; any other row that needs it has no EVEX form.
    auto const needsEvex = options != EvexOptions {} || namesUpperVector(row, operands);
    auto const evex = prefixRow(row.prefix).kind == PrefixKind::Evex || (needsEvex && hasEvexForm(row));
    if (needsEvex && !evex)
        return std::unexpected { EncodeError::NoEvexForm };
    auto const displacementScale = evex ? evexDisplacementScale(row, options.broadcast) : uint8_t { 1 };
    auto const assembly = assemble(row, operands, labels, displacementScale);
    if (!assembly)
        return std::unexpected { assembly.error() };
    if (evex
        && !admitsEvexOptions(
            row, options, assembly->memory.has_value() ? RmOperand::Memory : RmOperand::Register))
        return std::unexpected { EncodeError::EvexOptionRefused };

    auto const& prefix = prefixRow(row.prefix);
    if (evex)
        emitEvex(buffer, prefix, row.evex.w, *assembly, options);
    else
        switch (prefix.kind)
        {
            case PrefixKind::None: break;
            case PrefixKind::Legacy:
                for (auto const byte: std::span { prefix.legacy }.first(prefix.legacyBytes))
                    buffer.emitLittleEndian(byte, 1);
                break;
            case PrefixKind::Vex: emitVex(buffer, prefix, *assembly); break;
            case PrefixKind::Evex: break; // uncovered(evex-is-chosen-above)
        }
    if (prefix.kind != PrefixKind::Vex && !evex && assembly->rex.needed())
        buffer.emitLittleEndian(assembly->rex.byte(), 1);
    auto const opcode = std::span { row.opcode.bytes }.first(row.opcode.count);
    buffer.emit(opcode.first(opcode.size() - 1));
    buffer.emitLittleEndian(static_cast<uint8_t>(opcode.back() + assembly->opcodeAddend), 1);

    auto const immediateBytes = immediateBytesOf(row.immediate);
    if (row.modRm != ModRm::None)
    {
        auto const mod = assembly->registerRm ? uint8_t { 0b11 } : assembly->memory->mod;
        auto const rm = assembly->registerRm ? *assembly->registerRm : assembly->memory->rm;
        buffer.emitLittleEndian(static_cast<uint8_t>((mod << 6U) | (assembly->regField << 3U) | rm), 1);
        if (assembly->memory)
        {
            auto const& memory = *assembly->memory;
            if (memory.sibByte == SibByte::Present)
                buffer.emitLittleEndian(memory.sib, 1);
            if (memory.displacementKind == Displacement::RipRelative)
                emitRelative(buffer, memory.ripTarget, immediateBytes);
            else if (memory.displacementBytes != 0)
                buffer.emitLittleEndian(static_cast<uint32_t>(memory.displacement), memory.displacementBytes);
        }
    }
    if (assembly->immediate)
        buffer.emitLittleEndian(static_cast<uint64_t>(*assembly->immediate), immediateBytes);
    if (assembly->relativeTarget)
        emitRelative(buffer, *assembly->relativeTarget, 0);
    return {};
}

} // namespace isoline::compiler::x86_64
