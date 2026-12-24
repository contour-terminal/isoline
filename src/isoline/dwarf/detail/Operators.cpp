// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/Operators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <ranges>
#include <span>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf::detail
{

namespace
{

    /// How an operand is written.
    enum class Operand : uint8_t
    {
        None,
        U8,
        S8,
        U16,
        S16,
        U32,
        S32,
        U64,
        Uleb,
        Sleb,
        Address,    ///< The unit's address size.
        Block,      ///< A LEB128 length, then so many bytes.
        SmallBlock, ///< A length of one byte, then so many bytes.
        WasmIndex,  ///< A LEB128 number, or 4 bytes for RelocatedGlobal.
    };

    /// The kinds of place DW_OP_WASM_location knows: 0 a local, 1 a global, 2 an operand, and 3 a global
    /// whose index a linker fills in, so that it always takes 4 bytes.
    constexpr auto RelocatedGlobal = uint64_t { 3 };

    /// Operators that have the same operands and do the same: one, or several that follow one another.
    struct OperatorRow
    {
        Op first;                        ///< The first of them.
        Op last;                         ///< The last of them.
        OperatorKind kind;               ///< What they do.
        std::array<Operand, 2> operands; ///< Their operands.
    };

    /// Every operator whose operands are known, by number.
    // clang-format off
    constexpr auto OperatorTable = std::to_array<OperatorRow>({
        { .first = Op::Addr, .last = Op::Addr, .kind = OperatorKind::PushAddress, .operands = { Operand::Address } },
        { .first = Op::Deref, .last = Op::Deref, .kind = OperatorKind::Dereference, .operands = {} },
        { .first = Op::Const1u, .last = Op::Const1u, .kind = OperatorKind::PushConstant, .operands = { Operand::U8 } },
        { .first = Op::Const1s, .last = Op::Const1s, .kind = OperatorKind::PushConstant, .operands = { Operand::S8 } },
        { .first = Op::Const2u, .last = Op::Const2u, .kind = OperatorKind::PushConstant, .operands = { Operand::U16 } },
        { .first = Op::Const2s, .last = Op::Const2s, .kind = OperatorKind::PushConstant, .operands = { Operand::S16 } },
        { .first = Op::Const4u, .last = Op::Const4u, .kind = OperatorKind::PushConstant, .operands = { Operand::U32 } },
        { .first = Op::Const4s, .last = Op::Const4s, .kind = OperatorKind::PushConstant, .operands = { Operand::S32 } },
        { .first = Op::Const8u, .last = Op::Const8s, .kind = OperatorKind::PushConstant, .operands = { Operand::U64 } },
        { .first = Op::Constu, .last = Op::Constu, .kind = OperatorKind::PushConstant, .operands = { Operand::Uleb } },
        { .first = Op::Consts, .last = Op::Consts, .kind = OperatorKind::PushConstant, .operands = { Operand::Sleb } },
        { .first = Op::Dup, .last = Op::Dup, .kind = OperatorKind::Duplicate, .operands = {} },
        { .first = Op::Drop, .last = Op::Drop, .kind = OperatorKind::Drop, .operands = {} },
        { .first = Op::Over, .last = Op::Over, .kind = OperatorKind::Over, .operands = {} },
        { .first = Op::Pick, .last = Op::Pick, .kind = OperatorKind::Pick, .operands = { Operand::U8 } },
        { .first = Op::Swap, .last = Op::Swap, .kind = OperatorKind::Swap, .operands = {} },
        { .first = Op::Rot, .last = Op::Rot, .kind = OperatorKind::Rotate, .operands = {} },
        { .first = Op::Xderef, .last = Op::Xderef, .kind = OperatorKind::Unsupported, .operands = {} },
        { .first = Op::Abs, .last = Op::Abs, .kind = OperatorKind::Unary, .operands = {} },
        { .first = Op::And, .last = Op::Mul, .kind = OperatorKind::Binary, .operands = {} },
        { .first = Op::Neg, .last = Op::Not, .kind = OperatorKind::Unary, .operands = {} },
        { .first = Op::Or, .last = Op::Plus, .kind = OperatorKind::Binary, .operands = {} },
        { .first = Op::PlusUconst, .last = Op::PlusUconst, .kind = OperatorKind::AddConstant, .operands = { Operand::Uleb } },
        { .first = Op::Shl, .last = Op::Xor, .kind = OperatorKind::Binary, .operands = {} },
        { .first = Op::Bra, .last = Op::Bra, .kind = OperatorKind::Branch, .operands = { Operand::S16 } },
        { .first = Op::Eq, .last = Op::Ne, .kind = OperatorKind::Binary, .operands = {} },
        { .first = Op::Skip, .last = Op::Skip, .kind = OperatorKind::Skip, .operands = { Operand::S16 } },
        { .first = Op::Lit0, .last = Op::Lit31, .kind = OperatorKind::PushLiteral, .operands = {} },
        { .first = Op::Reg0, .last = Op::Reg31, .kind = OperatorKind::NameRegister, .operands = {} },
        { .first = Op::Breg0, .last = Op::Breg31, .kind = OperatorKind::PushRegister, .operands = { Operand::Sleb } },
        { .first = Op::Regx, .last = Op::Regx, .kind = OperatorKind::NameRegister, .operands = { Operand::Uleb } },
        { .first = Op::Fbreg, .last = Op::Fbreg, .kind = OperatorKind::PushFrameOffset, .operands = { Operand::Sleb } },
        { .first = Op::Bregx, .last = Op::Bregx, .kind = OperatorKind::PushRegister, .operands = { Operand::Uleb, Operand::Sleb } },
        { .first = Op::Piece, .last = Op::Piece, .kind = OperatorKind::Piece, .operands = { Operand::Uleb } },
        { .first = Op::DerefSize, .last = Op::DerefSize, .kind = OperatorKind::DereferenceSized, .operands = { Operand::U8 } },
        { .first = Op::XderefSize, .last = Op::XderefSize, .kind = OperatorKind::Unsupported, .operands = { Operand::U8 } },
        { .first = Op::Nop, .last = Op::Nop, .kind = OperatorKind::Nop, .operands = {} },
        { .first = Op::PushObjectAddress, .last = Op::PushObjectAddress, .kind = OperatorKind::Unsupported, .operands = {} },
        { .first = Op::Call2, .last = Op::Call2, .kind = OperatorKind::Unsupported, .operands = { Operand::U16 } },
        { .first = Op::Call4, .last = Op::CallRef, .kind = OperatorKind::Unsupported, .operands = { Operand::U32 } },
        { .first = Op::FormTlsAddress, .last = Op::FormTlsAddress, .kind = OperatorKind::Unsupported, .operands = {} },
        { .first = Op::CallFrameCfa, .last = Op::CallFrameCfa, .kind = OperatorKind::PushCallFrameAddress, .operands = {} },
        { .first = Op::BitPiece, .last = Op::BitPiece, .kind = OperatorKind::BitPiece, .operands = { Operand::Uleb, Operand::Uleb } },
        { .first = Op::ImplicitValue, .last = Op::ImplicitValue, .kind = OperatorKind::ImplicitValue, .operands = { Operand::Block } },
        { .first = Op::StackValue, .last = Op::StackValue, .kind = OperatorKind::StackValue, .operands = {} },
        { .first = Op::ImplicitPointer, .last = Op::ImplicitPointer, .kind = OperatorKind::Unsupported, .operands = { Operand::U32, Operand::Sleb } },
        { .first = Op::Addrx, .last = Op::Constx, .kind = OperatorKind::PushAddressIndex, .operands = { Operand::Uleb } },
        { .first = Op::EntryValue, .last = Op::EntryValue, .kind = OperatorKind::Unsupported, .operands = { Operand::Block } },
        { .first = Op::ConstType, .last = Op::ConstType, .kind = OperatorKind::Unsupported, .operands = { Operand::Uleb, Operand::SmallBlock } },
        { .first = Op::RegvalType, .last = Op::RegvalType, .kind = OperatorKind::Unsupported, .operands = { Operand::Uleb, Operand::Uleb } },
        { .first = Op::DerefType, .last = Op::XderefType, .kind = OperatorKind::Unsupported, .operands = { Operand::U8, Operand::Uleb } },
        { .first = Op::Convert, .last = Op::Convert, .kind = OperatorKind::Convert, .operands = { Operand::Uleb } },
        { .first = Op::Reinterpret, .last = Op::Reinterpret, .kind = OperatorKind::Unsupported, .operands = { Operand::Uleb } },
        { .first = Op::GNUPushTlsAddress, .last = Op::GNUPushTlsAddress, .kind = OperatorKind::Unsupported, .operands = {} },
        { .first = Op::WASMLocation, .last = Op::WASMLocation, .kind = OperatorKind::PushWasm, .operands = { Operand::Uleb, Operand::WasmIndex } },
        { .first = Op::GNUImplicitPointer, .last = Op::GNUImplicitPointer, .kind = OperatorKind::Unsupported, .operands = { Operand::U32, Operand::Sleb } },
        { .first = Op::GNUEntryValue, .last = Op::GNUEntryValue, .kind = OperatorKind::Unsupported, .operands = { Operand::Block } },
        { .first = Op::GNUAddrIndex, .last = Op::GNUConstIndex, .kind = OperatorKind::Unsupported, .operands = { Operand::Uleb } },
    });
    // clang-format on

    static_assert(std::ranges::all_of(OperatorTable,
                                      [](OperatorRow const& row) { return row.first <= row.last; })
                      && std::ranges::adjacent_find(OperatorTable,
                                                    [](OperatorRow const& left, OperatorRow const& right) {
                                                        return left.last >= right.first;
                                                    })
                             == OperatorTable.end(),
                  "OperatorTable must be sorted by operator, each once");

    /// @p value of @p Signed, extended by its sign.
    template <typename Signed>
    [[nodiscard]] uint64_t extended(uint64_t value) noexcept
    {
        return static_cast<uint64_t>(int64_t { static_cast<Signed>(value) });
    }

    /// Reads one operand into @p into.
    /// @param expression Where it begins.
    /// @param operand How it is written.
    /// @param index Which operand it is.
    /// @param addressSize The unit's.
    /// @param into The operator, whose operands before this one are read.
    [[nodiscard]] Expected<void> readOperand(
        ByteReader& expression, Operand operand, std::size_t index, uint8_t addressSize, Operator& into)
    {
        auto const start = expression.offset();
        auto const store = [&](uint64_t value) {
            into.operands[index] = value;
        };
        auto const storeBlock = [&](uint64_t size) {
            return expression.readBytes(size).transform(
                [&into](std::span<std::byte const> bytes) { into.block = bytes; });
        };
        switch (operand)
        {
            case Operand::None: return {};
            case Operand::U8: return expression.readU8().transform(store);
            case Operand::S8: return expression.readU8().transform(extended<int8_t>).transform(store);
            case Operand::U16: return expression.readU16().transform(store);
            case Operand::S16: return expression.readU16().transform(extended<int16_t>).transform(store);
            case Operand::U32: return expression.readU32().transform(store);
            case Operand::S32: return expression.readU32().transform(extended<int32_t>).transform(store);
            case Operand::U64: return expression.readU64().transform(store);
            case Operand::Uleb: return expression.readUleb().transform(store);
            case Operand::Sleb:
                return expression.readSleb().transform(
                    [&](int64_t value) { store(static_cast<uint64_t>(value)); });
            case Operand::Address: return expression.readWord(addressSize).transform(store);
            case Operand::Block: return expression.readUleb().and_then(storeBlock);
            case Operand::SmallBlock: return expression.readU8().and_then(storeBlock);
            case Operand::WasmIndex:
                if (into.operands[0] < RelocatedGlobal)
                    return expression.readUleb().transform(store);
                if (into.operands[0] == RelocatedGlobal)
                    return expression.readU32().transform(store);
                break;
        }
        return std::unexpected { Error {
            .code = ErrorCode::UnsupportedForm, .section = expression.section(), .offset = start } };
    }

} // namespace

Expected<Operator> readOperator(ByteReader& expression, uint8_t addressSize)
{
    auto const start = expression.offset();
    auto const code = expression.readU8();
    if (!code.has_value())
        return std::unexpected { code.error() };
    auto const op = Op { *code };
    auto const row = std::ranges::lower_bound(OperatorTable, op, {}, &OperatorRow::last);
    if (row == OperatorTable.end() || op < row->first)
        return std::unexpected { Error {
            .code = ErrorCode::UnsupportedForm, .section = expression.section(), .offset = start } };
    auto result = Operator { .op = op, .kind = row->kind };
    for (auto const index: std::views::iota(std::size_t { 0 }, row->operands.size()))
        if (auto const read = readOperand(expression, row->operands[index], index, addressSize, result);
            !read.has_value())
            return std::unexpected { read.error() };
    return result;
}

} // namespace isoline::dwarf::detail
