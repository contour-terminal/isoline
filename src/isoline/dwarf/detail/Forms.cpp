// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/detail/Forms.hpp>

#include <algorithm>
#include <array>
#include <functional>

#include <isoline/dwarf/Constants.hpp>

namespace isoline::dwarf::detail
{

namespace
{

    /// Every form whose size is known, by number.
    // clang-format off
    constexpr auto FormTable = std::to_array<FormRow>({
        { .form = Form::Addr, .shape = ValueShape::Address, .size = 0, .kind = ValueKind::Address },
        { .form = Form::Block2, .shape = ValueShape::SizedBlock, .size = 2, .kind = ValueKind::Bytes },
        { .form = Form::Block4, .shape = ValueShape::SizedBlock, .size = 4, .kind = ValueKind::Bytes },
        { .form = Form::Data2, .shape = ValueShape::Fixed, .size = 2, .kind = ValueKind::Data },
        { .form = Form::Data4, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Data },
        { .form = Form::Data8, .shape = ValueShape::Fixed, .size = 8, .kind = ValueKind::Data },
        { .form = Form::String, .shape = ValueShape::Text, .size = 0, .kind = ValueKind::Text },
        { .form = Form::Block, .shape = ValueShape::LebBlock, .size = 0, .kind = ValueKind::Bytes },
        { .form = Form::Block1, .shape = ValueShape::SizedBlock, .size = 1, .kind = ValueKind::Bytes },
        { .form = Form::Data1, .shape = ValueShape::Fixed, .size = 1, .kind = ValueKind::Data },
        { .form = Form::Flag, .shape = ValueShape::Fixed, .size = 1, .kind = ValueKind::Flag },
        { .form = Form::Sdata, .shape = ValueShape::SignedLeb, .size = 0, .kind = ValueKind::SignedNumber },
        { .form = Form::Strp, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::TextOffset },
        { .form = Form::Udata, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::UnsignedNumber },
        { .form = Form::RefAddr, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::InfoReference },
        { .form = Form::Ref1, .shape = ValueShape::Fixed, .size = 1, .kind = ValueKind::UnitReference },
        { .form = Form::Ref2, .shape = ValueShape::Fixed, .size = 2, .kind = ValueKind::UnitReference },
        { .form = Form::Ref4, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::UnitReference },
        { .form = Form::Ref8, .shape = ValueShape::Fixed, .size = 8, .kind = ValueKind::UnitReference },
        { .form = Form::RefUdata, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::UnitReference },
        { .form = Form::Indirect, .shape = ValueShape::Indirect, .size = 0, .kind = ValueKind::Unsupported },
        { .form = Form::SecOffset, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Offset },
        { .form = Form::Exprloc, .shape = ValueShape::LebBlock, .size = 0, .kind = ValueKind::Expression },
        { .form = Form::FlagPresent, .shape = ValueShape::Fixed, .size = 0, .kind = ValueKind::FlagPresent },
        { .form = Form::Strx, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::TextIndex },
        { .form = Form::Addrx, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::AddressIndex },
        { .form = Form::RefSup4, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Unsupported },
        { .form = Form::StrpSup, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Unsupported },
        { .form = Form::Data16, .shape = ValueShape::Fixed, .size = 16, .kind = ValueKind::Bytes },
        { .form = Form::LineStrp, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::LineText },
        { .form = Form::RefSig8, .shape = ValueShape::Fixed, .size = 8, .kind = ValueKind::Unsupported },
        { .form = Form::ImplicitConst, .shape = ValueShape::Fixed, .size = 0, .kind = ValueKind::ImplicitNumber },
        { .form = Form::Loclistx, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::LocationListIndex },
        { .form = Form::Rnglistx, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::RangeListIndex },
        { .form = Form::RefSup8, .shape = ValueShape::Fixed, .size = 8, .kind = ValueKind::Unsupported },
        { .form = Form::Strx1, .shape = ValueShape::Fixed, .size = 1, .kind = ValueKind::TextIndex },
        { .form = Form::Strx2, .shape = ValueShape::Fixed, .size = 2, .kind = ValueKind::TextIndex },
        { .form = Form::Strx3, .shape = ValueShape::Fixed, .size = 3, .kind = ValueKind::TextIndex },
        { .form = Form::Strx4, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::TextIndex },
        { .form = Form::Addrx1, .shape = ValueShape::Fixed, .size = 1, .kind = ValueKind::AddressIndex },
        { .form = Form::Addrx2, .shape = ValueShape::Fixed, .size = 2, .kind = ValueKind::AddressIndex },
        { .form = Form::Addrx3, .shape = ValueShape::Fixed, .size = 3, .kind = ValueKind::AddressIndex },
        { .form = Form::Addrx4, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::AddressIndex },
        { .form = Form::GNUAddrIndex, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::Unsupported },
        { .form = Form::GNUStrIndex, .shape = ValueShape::Leb, .size = 0, .kind = ValueKind::Unsupported },
        { .form = Form::GNURefAlt, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Unsupported },
        { .form = Form::GNUStrpAlt, .shape = ValueShape::Fixed, .size = 4, .kind = ValueKind::Unsupported },
        { .form = Form::LLVMAddrxOffset, .shape = ValueShape::LebThenFixed, .size = 4, .kind = ValueKind::Unsupported },
    });
    // clang-format on

    static_assert(std::ranges::adjacent_find(FormTable, std::ranges::greater_equal {}, &FormRow::form)
                      == FormTable.end(),
                  "FormTable must be sorted by form, each once");

} // namespace

FormRow const* rowOf(Form form) noexcept
{
    auto const row = std::ranges::lower_bound(FormTable, form, {}, &FormRow::form);
    return row != FormTable.end() && row->form == form ? &*row : nullptr;
}

} // namespace isoline::dwarf::detail
