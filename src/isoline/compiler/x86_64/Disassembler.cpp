// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/Disassembler.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/compiler/x86_64/InstructionText.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    using machine::ConstantOperand;
    using machine::LabelOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterClass;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// The longest instruction x86-64 has.
    constexpr auto MaximumInstructionBytes = std::size_t { 15 };

    /// The REX bits.
    constexpr auto RexBitW = uint8_t { 0b1000 };
    constexpr auto RexBitR = uint8_t { 0b0100 };
    constexpr auto RexBitX = uint8_t { 0b0010 };
    constexpr auto RexBitB = uint8_t { 0b0001 };

    /// The ModRM.mod of a register operand, and the encodings ModRM.rm and SIB give a special meaning.
    constexpr auto ModRegister = uint8_t { 0b11 };
    constexpr auto RmSib = uint8_t { 0b100 };
    constexpr auto RmRipOrNoBase = uint8_t { 0b101 };
    constexpr auto SibNoIndex = uint8_t { 0b100 };

    /// The bytes an instruction is read from, and how far it was read.
    class Reader
    {
      public:
        explicit Reader(std::span<uint8_t const> bytes):
            _bytes { bytes.first(std::min(bytes.size(), MaximumInstructionBytes)) }
        {
        }

        /// The next @p count bytes as a little-endian value; none past the end.
        [[nodiscard]] std::optional<uint64_t> take(std::size_t count) noexcept
        {
            if (_position + count > _bytes.size())
                return std::nullopt;
            auto value = uint64_t { 0 };
            for (auto const index: std::views::iota(std::size_t { 0 }, count))
                value |= uint64_t { _bytes[_position + index] } << (8 * index);
            _position += count;
            return value;
        }

        /// Steps over @p count bytes already matched (Require: within the bytes).
        void skip(std::size_t count) noexcept
        {
            ISOLINE_PRECONDITION(_position + count <= _bytes.size());
            _position += count;
        }

        [[nodiscard]] std::size_t position() const noexcept { return _position; }

      private:
        std::span<uint8_t const> _bytes;
        std::size_t _position = 0;
    };

    /// @p value's low @p bytes bytes, sign-extended.
    [[nodiscard]] constexpr int64_t signExtended(uint64_t value, std::size_t bytes) noexcept
    {
        auto const shift = 64 - (8 * bytes);
        return static_cast<int64_t>(value << shift) >> shift;
    }

    /// The bytes the Immediate column's field takes.
    [[nodiscard]] constexpr std::size_t immediateBytes(Immediate immediate) noexcept
    {
        switch (immediate)
        {
            case Immediate::None: return 0;
            case Immediate::Bits8: return 1;
            case Immediate::Bits16: return 2;
            case Immediate::Bits32:
            case Immediate::Relative32: return 4;
            case Immediate::Bits64: return 8;
        }
        return 0; // uncovered(immediate-without-case)
    }

    /// The opcode extension a ModRm column value names; none for None and Register.
    [[nodiscard]] constexpr std::optional<uint8_t> digitOf(ModRm modRm) noexcept
    {
        if (modRm == ModRm::None || modRm == ModRm::Register)
            return std::nullopt;
        return static_cast<uint8_t>(static_cast<uint8_t>(modRm) - static_cast<uint8_t>(ModRm::Digit0));
    }

    /// What a form's last opcode byte carries beside the opcode.
    enum class OpcodeCarries : uint8_t
    {
        Nothing,   ///< The byte is the opcode's.
        Register,  ///< A register in its low three bits.
        Condition, ///< A condition code added to it.
    };

    [[nodiscard]] constexpr OpcodeCarries carriesOf(Form form) noexcept
    {
        for (auto const field: std::span { formRow(form).fields }.first(formRow(form).count))
        {
            if (field == Field::OpcodeRegister)
                return OpcodeCarries::Register;
            if (field == Field::Condition)
                return OpcodeCarries::Condition;
        }
        return OpcodeCarries::Nothing;
    }

    /// Whether @p form reads VEX.vvvv.
    [[nodiscard]] constexpr bool hasVexRegister(Form form) noexcept
    {
        return std::ranges::contains(std::span { formRow(form).fields }.first(formRow(form).count),
                                     Field::VexRegister);
    }

    /// Whether no row puts an 8-bit register in its opcode's low bits, which registerOf() could refuse.
    constexpr auto NoEightBitOpcodeRegister = [] {
        for (auto const& row: EncodingTable)
            for (auto const index:
                 std::views::iota(std::size_t { 0 }, std::size_t { formRow(row.form).count }))
                if (formRow(row.form).fields[index] == Field::OpcodeRegister
                    && row.slots[index].kind == OperandKind::General8)
                    return false;
        return true;
    }();
    static_assert(NoEightBitOpcodeRegister, "an 8-bit opcode register would need a REX check of its own");

    /// The explicit slot of @p row in ModRM.rm (Require: @p row has a ModRM byte, which every form with one
    /// fills ModRM.rm of).
    [[nodiscard]] OperandSlot rmSlotOf(EncodingRow const& row)
    {
        auto const& form = formRow(row.form);
        auto const fields = std::span { form.fields }.first(form.count);
        auto const found = std::ranges::find(fields, Field::ModRmRm);
        Require(found != fields.end());
        return row.slots[static_cast<std::size_t>(found - fields.begin())];
    }

    /// What precedes an opcode: its prefix and its REX (a VEX's R, X, B and W read as the REX it stands for).
    struct Prefixes
    {
        Prefix prefix = Prefix::None;
        std::optional<uint8_t> rex {};
        std::size_t opcodeStart = 0;
        uint8_t vexRegister = 0; ///< A VEX's vvvv, uninverted: 0 where unused (1111) or none; an EVEX's with
                                 ///< V' as its fifth bit.
        uint8_t regHigh = 0;     ///< An EVEX's R', uninverted: ModRM.reg's fifth bit.
        uint8_t rmHigh = 0;      ///< An EVEX's X, uninverted: a register's fifth bit in ModRM.rm.
        EvexOptions evex {};     ///< An EVEX's write mask, {z} and broadcast.
    };

    /// Whether @p prefixes are an EVEX's.
    [[nodiscard]] bool isEvex(Prefixes const& prefixes) noexcept
    {
        return prefixRow(prefixes.prefix).kind == PrefixKind::Evex;
    }

    /// An EVEX at the start of @p bytes (P5b D24) as the PrefixTable row of its pp and map, with the REX of
    /// its R, X, B and W, its vvvv and V', R', and its options: 62 and three payload bytes. One that ends
    /// inside them is nothing but them (Truncated); none where a reserved bit is wrong, L'L is not 00 (D23:
    /// no row is wider than 128 bits) or no row has its pp and map.
    [[nodiscard]] std::optional<Prefixes> evexPrefixOf(std::span<uint8_t const> bytes) noexcept
    {
        if (bytes.empty() || bytes[0] != EvexEscape)
            return std::nullopt;
        constexpr auto EvexBytes = std::size_t { 4 };
        if (bytes.size() < EvexBytes)
            return Prefixes { .prefix = Prefix::None, .rex = std::nullopt, .opcodeStart = bytes.size() };
        auto const p0 = bytes[1];
        auto const p1 = bytes[2];
        auto const p2 = bytes[3];
        // P0's bits 3 and 2 are zero, P1's bit 2 is one, and P2's L'L (bits 6 and 5) is 00.
        if ((p0 & 0x0cU) != 0 || (p1 & 0x04U) == 0 || (p2 & 0x60U) != 0)
            return std::nullopt;
        auto const map = static_cast<uint8_t>(p0 & 0x03U);
        auto const pp = static_cast<uint8_t>(p1 & 0x03U);
        auto const row = std::ranges::find_if(PrefixTable, [&](PrefixRow const& candidate) {
            return candidate.kind == PrefixKind::Evex && candidate.vexMap == map && candidate.vexPp == pp;
        });
        if (row == PrefixTable.end())
            return std::nullopt;
        auto const rex = static_cast<uint8_t>(
            0x40U | ((p1 & 0x80U) != 0 ? RexBitW : 0U) | ((p0 & 0x80U) == 0 ? RexBitR : 0U)
            | ((p0 & 0x40U) == 0 ? RexBitX : 0U) | ((p0 & 0x20U) == 0 ? RexBitB : 0U));
        auto const vvvv = static_cast<uint8_t>(~(uint32_t { p1 } >> 3U) & 0x0fU);
        auto const vHigh = static_cast<uint8_t>((p2 & 0x08U) == 0 ? 0x10U : 0U);
        return Prefixes {
            .prefix = row->prefix,
            .rex = rex,
            .opcodeStart = EvexBytes,
            .vexRegister = static_cast<uint8_t>(vvvv | vHigh),
            .regHigh = static_cast<uint8_t>((p0 & 0x10U) == 0 ? 1U : 0U),
            .rmHigh = static_cast<uint8_t>((p0 & 0x40U) == 0 ? 1U : 0U),
            .evex = EvexOptions { .mask = static_cast<Opmask>(p2 & 0x07U),
                                  .zeroing = (p2 & 0x80U) != 0 ? Zeroing::Zero : Zeroing::Merge,
                                  .broadcast = (p2 & 0x10U) != 0 ? EmbeddedBroadcast::Element
                                                                 : EmbeddedBroadcast::None },
        };
    }

    /// A VEX at the start of @p bytes as the PrefixTable row of its pp, map and L, with the REX of its R, X,
    /// B and W and its vvvv: three bytes after C4, two after C5 (whose map is 0F, W 0, and X and B clear).
    /// One that ends inside its bytes is nothing but them (Truncated); none when no row has its fields.
    [[nodiscard]] std::optional<Prefixes> vexPrefixOf(std::span<uint8_t const> bytes) noexcept
    {
        if (bytes.empty() || (bytes[0] != VexThreeBytes && bytes[0] != VexTwoBytes))
            return std::nullopt;
        auto const twoBytes = bytes[0] == VexTwoBytes;
        auto const vexBytes = twoBytes ? std::size_t { 2 } : std::size_t { 3 };
        if (bytes.size() < vexBytes)
            return Prefixes { .prefix = Prefix::None, .rex = std::nullopt, .opcodeStart = bytes.size() };
        // R, X and B are inverted (set where clear), and so is vvvv. The two-byte form's R stands where the
        // three-byte form's does, X and B are implied clear, and its last byte is the three-byte form's last.
        auto const fields =
            twoBytes ? static_cast<uint8_t>((bytes[1] & 0x80U) | 0x60U | VexTwoByteMap) : bytes[1];
        auto const last = twoBytes ? static_cast<uint8_t>(bytes[1] & 0x7fU) : bytes[2];
        auto const map = static_cast<uint8_t>(fields & 0x1fU);
        auto const pp = static_cast<uint8_t>(last & 0x03U);
        auto const length = static_cast<uint8_t>((last >> 2U) & 1U);
        auto const row = std::ranges::find_if(PrefixTable, [&](PrefixRow const& candidate) {
            return candidate.kind == PrefixKind::Vex && candidate.vexMap == map && candidate.vexPp == pp
                   && candidate.vexLength == length;
        });
        if (row == PrefixTable.end())
            return std::nullopt;
        auto const rex = static_cast<uint8_t>(
            0x40U | ((last & 0x80U) != 0 ? RexBitW : 0U) | ((fields & 0x80U) == 0 ? RexBitR : 0U)
            | ((fields & 0x40U) == 0 ? RexBitX : 0U) | ((fields & 0x20U) == 0 ? RexBitB : 0U));
        return Prefixes { .prefix = row->prefix,
                          .rex = rex,
                          .opcodeStart = vexBytes,
                          .vexRegister = static_cast<uint8_t>(~(last >> 3U) & 0x0fU) };
    }

    [[nodiscard]] Prefixes prefixesOf(std::span<uint8_t const> bytes) noexcept
    {
        if (auto const evex = evexPrefixOf(bytes))
            return *evex;
        if (auto const vex = vexPrefixOf(bytes))
            return *vex;
        auto prefixes = Prefixes {};
        // The longest legacy prefix the bytes start with: 66 F0 over 66.
        for (auto const& row: PrefixTable)
        {
            auto const legacy = std::span { row.legacy }.first(row.legacyBytes);
            // Not std::ranges::starts_with, which libstdc++ 14 lacks.
            if (row.kind == PrefixKind::Legacy && legacy.size() > prefixes.opcodeStart
                && bytes.size() >= legacy.size() && std::ranges::equal(bytes.first(legacy.size()), legacy))
            {
                prefixes.prefix = row.prefix;
                prefixes.opcodeStart = legacy.size();
            }
        }
        if (prefixes.opcodeStart < bytes.size() && (bytes[prefixes.opcodeStart] & 0xf0U) == 0x40U)
        {
            prefixes.rex = bytes[prefixes.opcodeStart];
            ++prefixes.opcodeStart;
        }
        return prefixes;
    }

    /// What a row's opcode match found in the last opcode byte, and where ModRM starts.
    struct OpcodeMatch
    {
        uint8_t carried = 0; ///< The register bits or the condition code the byte carries.
        std::size_t next = 0;
    };

    /// Whether @p row's opcode starts @p bytes at @p start.
    [[nodiscard]] std::optional<OpcodeMatch> matchOpcode(EncodingRow const& row,
                                                         std::span<uint8_t const> bytes,
                                                         std::size_t start) noexcept
    {
        auto const count = std::size_t { row.opcode.count };
        if (start + count > bytes.size())
            return std::nullopt;
        for (auto const index: std::views::iota(std::size_t { 0 }, count - 1))
            if (bytes[start + index] != row.opcode.bytes[index])
                return std::nullopt;
        auto const last = bytes[start + count - 1];
        auto const base = row.opcode.bytes[count - 1];
        auto match = OpcodeMatch { .carried = 0, .next = start + count };
        switch (carriesOf(row.form))
        {
            case OpcodeCarries::Nothing:
                if (last != base)
                    return std::nullopt;
                break;
            case OpcodeCarries::Register:
                if ((last & 0xf8U) != base)
                    return std::nullopt;
                match.carried = last & 0x07U;
                break;
            case OpcodeCarries::Condition:
                if (last < base || std::cmp_greater_equal(last - base, ConditionCodeCount))
                    return std::nullopt;
                match.carried = static_cast<uint8_t>(last - base);
                break;
        }
        return match;
    }

    /// Whether @p row is encoded under @p prefixes' prefix and W: its own prefix and REX.W, or, under an
    /// EVEX, a VEX row's EVEX form of its VEX prefix's pp and map and its EVEX column's W.
    [[nodiscard]] bool prefixAdmits(EncodingRow const& row, Prefixes const& prefixes) noexcept
    {
        auto const wide = prefixes.rex.has_value() && (*prefixes.rex & RexBitW) != 0;
        if (!isEvex(prefixes))
            return row.prefix == prefixes.prefix && (row.rexW == RexW::W1) == wide;
        auto const& own = prefixRow(row.prefix);
        auto const& evex = prefixRow(prefixes.prefix);
        return hasEvexForm(row) && (row.evex.w == RexW::W1) == wide
               && (row.prefix == prefixes.prefix
                   || (own.kind == PrefixKind::Vex && own.vexPp == evex.vexPp && own.vexMap == evex.vexMap));
    }

    /// The row whose encoding @p bytes start with: the one whose prefix, REX.W, opcode, ModRM extension and
    /// ModRM.rm kind (register or memory) agree.
    [[nodiscard]] std::optional<std::pair<EncodingRow const*, OpcodeMatch>> rowOf(
        std::span<uint8_t const> bytes, Prefixes const& prefixes) noexcept
    {
        for (auto const& row: EncodingTable)
        {
            if (!prefixAdmits(row, prefixes))
                continue;
            // A vvvv other than 1111 names a register only a VexRegister field reads.
            if (prefixes.vexRegister != 0 && !hasVexRegister(row.form))
                continue;
            auto const match = matchOpcode(row, bytes, prefixes.opcodeStart);
            if (!match)
                continue;
            if (row.modRm != ModRm::None)
            {
                // Without its ModRM byte, the first row whose opcode matches stands: the bytes end inside it.
                if (match->next >= bytes.size())
                    return std::pair { &row, *match };
                auto const modRm = bytes[match->next];
                if (auto const digit = digitOf(row.modRm); digit && ((modRm >> 3U) & 0x07U) != *digit)
                    continue;
                auto const isRegister = (modRm >> 6U) == ModRegister;
                if (namesRegister(rmSlotOf(row).kind) != isRegister)
                    continue;
            }
            return std::pair { &row, *match };
        }
        return std::nullopt;
    }

    /// Whether @p bytes end inside the opcode of a row their prefixes admit: what they hold of it agrees, and
    /// the rest is missing. Bytes that no row can complete are NoRow; these are Truncated.
    [[nodiscard]] bool endsInsideAnOpcode(std::span<uint8_t const> bytes, Prefixes const& prefixes) noexcept
    {
        auto const held = bytes.subspan(std::min(prefixes.opcodeStart, bytes.size()));
        return std::ranges::any_of(EncodingTable, [&](EncodingRow const& row) {
            return prefixAdmits(row, prefixes) && held.size() < row.opcode.count
                   && std::ranges::equal(held, std::span { row.opcode.bytes }.first(held.size()));
        });
    }

    /// The register of @p kind numbered @p number; none for one the encoder never names (ah … bh: an 8-bit
    /// register 4 … 7 without a REX).
    [[nodiscard]] std::optional<MachineOperand> registerOf(OperandKind kind,
                                                           uint8_t number,
                                                           Prefixes const& prefixes) noexcept
    {
        if (kind == OperandKind::General8 && !prefixes.rex && number >= 4 && number <= 7)
            return std::nullopt;
        // An opmask register is an Immediate; a register field's extension bits name none.
        if (kind == OperandKind::Opmask)
        {
            if (number >= OpmaskCount)
                return std::nullopt;
            return MachineOperand { machine::Immediate { .value = number } };
        }
        // Only an XMM register has a fifth bit, and only under EVEX: a General one's is reserved.
        if (number >= RegistersPerFile && kind != OperandKind::Vector)
            return std::nullopt;
        auto const registerClass =
            kind == OperandKind::Vector ? RegisterClass::Float : RegisterClass::General;
        return MachineOperand { RegisterOperand { .name = RegisterName::of(machine::PhysicalRegister {
                                                      .registerClass = registerClass, .number = number }) } };
    }

    [[nodiscard]] RegisterName generalName(uint8_t number) noexcept
    {
        return RegisterName::of(
            machine::PhysicalRegister { .registerClass = RegisterClass::General, .number = number });
    }

    /// ModRM.rm's operand, of @p kind, with its SIB and displacement; @p relative set for a rip-relative one.
    [[nodiscard]] std::expected<MachineOperand, DecodeFailure> rmOperandOf(OperandKind kind,
                                                                           uint8_t modRm,
                                                                           Reader& reader,
                                                                           Prefixes const& prefixes,
                                                                           uint8_t displacementScale,
                                                                           int64_t& relative)
    {
        auto const rex = prefixes.rex.value_or(0);
        auto const mod = static_cast<uint8_t>(modRm >> 6U);
        auto const rm = static_cast<uint8_t>(modRm & 0x07U);
        if (mod == ModRegister)
        {
            // Under EVEX, X is a register's fifth bit (an XMM one's; any other's is reserved).
            auto const high =
                isEvex(prefixes) && kind == OperandKind::Vector ? prefixes.rmHigh : uint8_t { 0 };
            if (isEvex(prefixes) && kind != OperandKind::Vector && prefixes.rmHigh != 0)
                return std::unexpected { DecodeFailure::UnencodableOperand };
            auto const number = static_cast<uint8_t>(rm | ((rex & RexBitB) != 0 ? 8U : 0U)
                                                     | static_cast<uint8_t>(high << 4U));
            if (auto operand = registerOf(kind, number, prefixes))
                return *operand;
            return std::unexpected { DecodeFailure::UnencodableOperand };
        }
        auto address = MemoryOperand {};
        if (rm == RmSib)
        {
            auto const sib = reader.take(1);
            if (!sib)
                return std::unexpected { DecodeFailure::Truncated };
            auto const index =
                static_cast<uint8_t>(((*sib >> 3U) & 0x07U) | ((rex & RexBitX) != 0 ? 8U : 0U));
            auto const base = static_cast<uint8_t>(*sib & 0x07U);
            if (index != SibNoIndex)
            {
                address.index = generalName(index);
                address.scale = static_cast<uint8_t>(1U << (*sib >> 6U));
            }
            if (base == RmRipOrNoBase && mod == 0)
            {
                // No base: [index × scale + disp32] (a lea's product); without an index too, an absolute
                // address, which nothing emits.
                if (index == SibNoIndex)
                    return std::unexpected { DecodeFailure::UnencodableOperand };
                auto const displacement = reader.take(4);
                if (!displacement)
                    return std::unexpected { DecodeFailure::Truncated };
                address.displacement = signExtended(*displacement, 4);
                return MachineOperand { address };
            }
            address.base = generalName(static_cast<uint8_t>(base | ((rex & RexBitB) != 0 ? 8U : 0U)));
        }
        else if (rm == RmRipOrNoBase && mod == 0)
        {
            auto const displacement = reader.take(4);
            if (!displacement)
                return std::unexpected { DecodeFailure::Truncated };
            relative = signExtended(*displacement, 4);
            return MachineOperand { ConstantOperand { .slot = 0 } };
        }
        else
            address.base = generalName(static_cast<uint8_t>(rm | ((rex & RexBitB) != 0 ? 8U : 0U)));
        // mod 01 holds a disp8, mod 10 a disp32, mod 00 none (but rip's, read above).
        constexpr auto DisplacementBytesByMod = std::to_array<std::size_t>({ 0, 1, 4 });
        auto const displacementBytes = DisplacementBytesByMod[mod];
        auto const displacement = reader.take(displacementBytes);
        if (!displacement)
            return std::unexpected { DecodeFailure::Truncated };
        address.displacement = signExtended(*displacement, displacementBytes == 0 ? 8 : displacementBytes);
        // An EVEX's disp8 is scaled by its N (P5b D24).
        if (displacementBytes == 1)
            address.displacement *= displacementScale;
        return MachineOperand { address };
    }

    /// The immediate field's operand, of @p kind; none for a comparison predicate past its instruction's.
    [[nodiscard]] std::optional<MachineOperand> immediateOf(OperandKind kind,
                                                            uint64_t field,
                                                            std::size_t bytes) noexcept
    {
        switch (kind)
        {
            case OperandKind::Unsigned8:
            case OperandKind::Rounding:
            case OperandKind::Unsigned16:
            case OperandKind::Unsigned32: return machine::Immediate { .value = static_cast<int64_t>(field) };
            case OperandKind::Predicate:
            case OperandKind::VexPredicate:
                if (field >= (kind == OperandKind::Predicate ? PredicateCount : VexPredicateCount))
                    return std::nullopt;
                return machine::Immediate { .value = static_cast<int64_t>(field) };
            default: return machine::Immediate { .value = signExtended(field, bytes) };
        }
    }
} // namespace

std::string_view describe(DecodeFailure failure) noexcept
{
    switch (failure)
    {
        case DecodeFailure::Truncated: return "truncated";
        case DecodeFailure::NoRow: return "no row";
        case DecodeFailure::UnencodableOperand: return "unencodable operand";
    }
    return "?"; // uncovered(failure-without-case)
}

std::expected<DecodedInstruction, DecodeFailure> decodeInstruction(std::span<uint8_t const> bytes)
{
    auto const prefixes = prefixesOf(bytes);
    auto const found = rowOf(bytes, prefixes);
    if (!found)
        return std::unexpected { prefixes.opcodeStart >= bytes.size() || endsInsideAnOpcode(bytes, prefixes)
                                     ? DecodeFailure::Truncated
                                     : DecodeFailure::NoRow };
    auto const& [row, opcode] = *found;
    auto reader = Reader { bytes };
    // The prefixes and the opcode, already matched.
    reader.skip(opcode.next);
    auto const rex = prefixes.rex.value_or(0);
    auto decoded = DecodedInstruction { .mnemonic = row->mnemonic,
                                        .operands = {},
                                        .operandCount = formRow(row->form).count,
                                        .length = 0,
                                        .relative = 0 };
    auto modRm = uint8_t { 0 };
    auto rmOperand = std::optional<MachineOperand> {};
    if (isEvex(prefixes))
        decoded.evex = prefixes.evex;
    if (row->modRm != ModRm::None)
    {
        auto const byte = reader.take(1);
        if (!byte)
            return std::unexpected { DecodeFailure::Truncated };
        modRm = static_cast<uint8_t>(*byte);
        auto const scale =
            isEvex(prefixes) ? evexDisplacementScale(*row, decoded.evex.broadcast) : uint8_t { 1 };
        auto operand = rmOperandOf(rmSlotOf(*row).kind, modRm, reader, prefixes, scale, decoded.relative);
        if (!operand)
            return std::unexpected { operand.error() };
        rmOperand = *operand;
    }
    // A mask, {z} or a broadcast the row does not take (a broadcast of a register is EVEX's rounding control,
    // which no row encodes).
    auto const rm = rmOperand
                            && (std::holds_alternative<MemoryOperand>(*rmOperand)
                                || std::holds_alternative<ConstantOperand>(*rmOperand))
                        ? RmOperand::Memory
                        : RmOperand::Register;
    if (isEvex(prefixes) && !admitsEvexOptions(*row, decoded.evex, rm))
        return std::unexpected { DecodeFailure::UnencodableOperand };
    auto const fieldBytes = immediateBytes(row->immediate);
    auto const field = reader.take(fieldBytes);
    if (!field)
        return std::unexpected { DecodeFailure::Truncated };
    auto const& form = formRow(row->form);
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { form.count }))
    {
        auto const kind = row->slots[index].kind;
        auto& operand = decoded.operands[index];
        switch (form.fields[index])
        {
            case Field::ModRmReg: {
                auto const number = static_cast<uint8_t>(((uint32_t { modRm } >> 3U) & 0x07U)
                                                         | ((rex & RexBitR) != 0 ? 8U : 0U)
                                                         | static_cast<uint8_t>(prefixes.regHigh << 4U));
                auto const reg = registerOf(kind, number, prefixes);
                if (!reg)
                    return std::unexpected { DecodeFailure::UnencodableOperand };
                operand = *reg;
                break;
            }
            case Field::ModRmRm: operand = *rmOperand; break;
            case Field::OpcodeRegister: {
                // No row puts an 8-bit register in the opcode (NoEightBitOpcodeRegister): none is refused
                // here.
                auto const reg = registerOf(
                    kind, static_cast<uint8_t>(opcode.carried | ((rex & RexBitB) != 0 ? 8U : 0U)), prefixes);
                Require(reg.has_value());
                operand = *reg;
                break;
            }
            case Field::Immediate: {
                auto const immediate = immediateOf(kind, *field, fieldBytes);
                if (!immediate)
                    return std::unexpected { DecodeFailure::UnencodableOperand };
                operand = *immediate;
                break;
            }
            case Field::Relative:
                operand = LabelOperand {};
                decoded.relative = signExtended(*field, fieldBytes);
                break;
            case Field::Condition: operand = machine::Immediate { .value = opcode.carried }; break;
            case Field::VexRegister: {
                auto const reg = registerOf(kind, prefixes.vexRegister, prefixes);
                if (!reg)
                    return std::unexpected { DecodeFailure::UnencodableOperand }; // uncovered(vex-unnamed)
                operand = *reg;
                break;
            }
            case Field::ImmediateRegister: {
                // The register in the high nibble; the encoder leaves the low one clear.
                if ((*field & 0x0fU) != 0)
                    return std::unexpected { DecodeFailure::UnencodableOperand };
                auto const reg = registerOf(kind, static_cast<uint8_t>(*field >> 4U), prefixes);
                if (!reg)
                    return std::unexpected { DecodeFailure::UnencodableOperand }; // uncovered(is4-unnamed)
                operand = *reg;
                break;
            }
        }
    }
    decoded.length = static_cast<uint8_t>(reader.position());
    return decoded;
}

std::string textOf(DecodedInstruction const& instruction)
{
    return instructionText(
        instruction.mnemonic, instruction.explicitOperands(), instruction.relative, instruction.evex);
}

std::optional<machine::DisassembledInstruction> disassembleAt(std::span<std::byte const> code,
                                                              uint64_t offset)
{
    Require(offset < code.size());
    // The instruction's bytes, as the decoder reads them: at most an instruction's longest.
    auto bytes = std::array<uint8_t, MaximumInstructionBytes> {};
    auto const available =
        code.subspan(offset, std::min<std::size_t>(MaximumInstructionBytes, code.size() - offset));
    std::ranges::transform(
        available, bytes.begin(), [](std::byte byte) { return std::to_integer<uint8_t>(byte); });
    auto const decoded = decodeInstruction(std::span { bytes }.first(available.size()));
    if (!decoded)
        return std::nullopt;
    auto disassembled = machine::DisassembledInstruction { .length = decoded->length,
                                                           .text = textOf(*decoded),
                                                           .target = std::nullopt };
    for (auto const& operand: decoded->explicitOperands())
        if (std::holds_alternative<LabelOperand>(operand) || std::holds_alternative<ConstantOperand>(operand))
            disassembled.target =
                static_cast<uint64_t>(static_cast<int64_t>(offset + decoded->length) + decoded->relative);
    return disassembled;
}

} // namespace isoline::compiler::x86_64
