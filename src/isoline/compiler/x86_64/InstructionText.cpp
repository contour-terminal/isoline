// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/x86_64/InstructionText.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    using machine::ConstantOperand;
    using machine::MachineOperand;
    using machine::MemoryOperand;
    using machine::RegisterName;
    using machine::RegisterOperand;

    /// The register names Intel syntax gives a General register's narrower widths.
    constexpr auto General32Names = std::to_array<std::string_view>({ "eax",
                                                                      "ecx",
                                                                      "edx",
                                                                      "ebx",
                                                                      "esp",
                                                                      "ebp",
                                                                      "esi",
                                                                      "edi",
                                                                      "r8d",
                                                                      "r9d",
                                                                      "r10d",
                                                                      "r11d",
                                                                      "r12d",
                                                                      "r13d",
                                                                      "r14d",
                                                                      "r15d" });
    constexpr auto General16Names = std::to_array<std::string_view>({ "ax",
                                                                      "cx",
                                                                      "dx",
                                                                      "bx",
                                                                      "sp",
                                                                      "bp",
                                                                      "si",
                                                                      "di",
                                                                      "r8w",
                                                                      "r9w",
                                                                      "r10w",
                                                                      "r11w",
                                                                      "r12w",
                                                                      "r13w",
                                                                      "r14w",
                                                                      "r15w" });
    constexpr auto General8Names = std::to_array<std::string_view>({ "al",
                                                                     "cl",
                                                                     "dl",
                                                                     "bl",
                                                                     "spl",
                                                                     "bpl",
                                                                     "sil",
                                                                     "dil",
                                                                     "r8b",
                                                                     "r9b",
                                                                     "r10b",
                                                                     "r11b",
                                                                     "r12b",
                                                                     "r13b",
                                                                     "r14b",
                                                                     "r15b" });

    /// The condition-code suffixes llvm-mc prints, by ConditionCode.
    constexpr auto ConditionSuffixes = std::to_array<std::string_view>(
        { "o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g" });
    static_assert(ConditionSuffixes.size() == ConditionCodeCount);

    /// The comparison predicates llvm-mc spells inside cmpps's and vcmpps's mnemonic, by value: cmpps takes
    /// the first PredicateCount, vcmpps all of them.
    constexpr auto PredicateNames = std::to_array<std::string_view>(
        { "eq",    "lt",     "le",     "unord",    "neq",    "nlt",    "nle",    "ord",
          "eq_uq", "nge",    "ngt",    "false",    "neq_oq", "ge",     "gt",     "true",
          "eq_os", "lt_oq",  "le_oq",  "unord_s",  "neq_us", "nlt_uq", "nle_uq", "ord_s",
          "eq_us", "nge_uq", "ngt_uq", "false_os", "neq_os", "ge_oq",  "gt_oq",  "true_us" });
    static_assert(PredicateNames.size() == VexPredicateCount && PredicateCount <= VexPredicateCount);

    std::string_view registerNameOf(OperandKind kind, RegisterName const& name)
    {
        auto const number = static_cast<std::size_t>(name.number) % RegistersPerFile;
        switch (kind)
        {
            case OperandKind::General8: return General8Names[number];
            case OperandKind::General16: return General16Names[number];
            case OperandKind::General32: return General32Names[number];
            case OperandKind::Vector:
                if (name.number >= RegistersPerFile)
                    return UpperVectorRegisterNames[name.number - RegistersPerFile];
                return registerRow(name.physicalRegister()).name;
            default: return registerRow(name.physicalRegister()).name;
        }
    }

    /// The size keyword llvm-mc spells an element broadcast of @p element with, and its bytes.
    std::pair<std::string_view, uint8_t> broadcastElementOf(EvexBroadcast element)
    {
        switch (element)
        {
            case EvexBroadcast::Bits32: return { "dword ptr ", 4 };
            case EvexBroadcast::Bits64: return { "qword ptr ", 8 };
            case EvexBroadcast::None: break;
        }
        return { "", 1 }; // uncovered(no-broadcast-is-never-spelled)
    }

    std::string_view sizePrefixOf(OperandKind kind)
    {
        switch (kind)
        {
            case OperandKind::Memory8: return "byte ptr ";
            case OperandKind::Memory16: return "word ptr ";
            case OperandKind::Memory32: return "dword ptr ";
            case OperandKind::Memory64: return "qword ptr ";
            case OperandKind::Memory128:
            case OperandKind::Memory128Aligned: return "xmmword ptr ";
            default: return "";
        }
    }

    /// `[base + scale*index ± displacement]`, as llvm-mc prints it: a scale of 1 unwritten, no zero
    /// displacement, `[rip + d]` for a rip-relative operand.
    std::string addressText(MachineOperand const& operand, int64_t relative)
    {
        if (std::holds_alternative<ConstantOperand>(operand))
        {
            if (relative == 0)
                return std::string { "[rip]" };
            return relative < 0 ? std::format("[rip - {}]", -relative) : std::format("[rip + {}]", relative);
        }
        auto const& address = std::get<MemoryOperand>(operand);
        auto text = std::string { "[" };
        auto separator = std::string_view {};
        if (address.base.kind == machine::RegisterKind::Physical)
        {
            text += registerNameOf(OperandKind::General64, address.base);
            separator = " + ";
        }
        if (address.index.kind == machine::RegisterKind::Physical)
        {
            text += separator;
            if (address.scale != 1)
                text += std::format("{}*", address.scale);
            text += registerNameOf(OperandKind::General64, address.index);
            separator = " + ";
        }
        if (address.displacement != 0 || separator.empty())
        {
            if (separator.empty())
                text += std::format("{}", address.displacement);
            else if (address.displacement < 0)
                text += std::format(" - {}", -address.displacement);
            else
                text += std::format(" + {}", address.displacement);
        }
        return text + "]";
    }

    /// The text of one explicit operand of @p kind; a memory one broadcasting @p broadcast's element where it
    /// is not None.
    std::string operandText(OperandKind kind,
                            MachineOperand const& operand,
                            int64_t relative,
                            EvexBroadcast broadcast)
    {
        if (isRegisterKind(kind))
            return std::string { registerNameOf(kind, std::get<RegisterOperand>(operand).name) };
        if (isMemoryKind(kind) && broadcast != EvexBroadcast::None)
        {
            // The element, then the lanes it fills of the operand it stands for: {1to4}, {1to2}.
            auto const [size, bytes] = broadcastElementOf(broadcast);
            return std::format(
                "{}{}{{1to{}}}", size, addressText(operand, relative), memoryBytesOf(kind) / bytes);
        }
        if (isMemoryKind(kind))
            return std::string { sizePrefixOf(kind) } + addressText(operand, relative);
        if (kind == OperandKind::Label)
            return std::format("{}", relative);
        auto const value = std::get<machine::Immediate>(operand).value;
        switch (kind)
        {
            case OperandKind::Opmask: return std::string { OpmaskNames[static_cast<std::size_t>(value)] };
            case OperandKind::Condition:
                return std::string { ConditionSuffixes[static_cast<std::size_t>(value)] };
            case OperandKind::Predicate:
            case OperandKind::VexPredicate:
                return std::string { PredicateNames[static_cast<std::size_t>(value)] };
            case OperandKind::Unsigned8:
            case OperandKind::Rounding: return std::format("{}", static_cast<uint64_t>(value) & 0xffU);
            case OperandKind::Unsigned16: return std::format("{}", static_cast<uint64_t>(value) & 0xffffU);
            case OperandKind::Unsigned32:
                return std::format("{}", static_cast<uint64_t>(value) & 0xffff'ffffU);
            default: return std::format("{}", value);
        }
    }
} // namespace

std::string instructionText(Mnemonic mnemonic, std::span<MachineOperand const> operands, int64_t relative)
{
    return instructionText(mnemonic, operands, relative, EvexOptions {});
}

std::string instructionText(Mnemonic mnemonic,
                            std::span<MachineOperand const> operands,
                            int64_t relative,
                            EvexOptions const& options)
{
    auto const& row = encodingRow(mnemonic);
    auto const broadcast =
        options.broadcast == EmbeddedBroadcast::Element ? row.evex.broadcast : EvexBroadcast::None;
    auto const slots = explicitSlots(row);
    Require(operands.size() == slots.size());
    auto const& text = row.intelTemplate;
    auto rendered = std::string {};
    auto position = std::size_t { 0 };
    while (position < text.size())
    {
        if (opensPlaceholder(text, position))
        {
            auto const operand = static_cast<std::size_t>(text[position + 1] - '0');
            rendered += operandText(slots[operand].kind, operands[operand], relative, broadcast);
            // The write mask and {z} follow the destination, as llvm-mc prints them (D24).
            if (operand == 0 && options.mask != Opmask::K0)
                rendered += std::format(" {{{}}}", OpmaskNames[static_cast<std::size_t>(options.mask)]);
            if (operand == 0 && options.zeroing == Zeroing::Zero)
                rendered += " {z}";
            position += 3;
            continue;
        }
        rendered += text[position];
        ++position;
    }
    return rendered;
}

} // namespace isoline::compiler::x86_64
