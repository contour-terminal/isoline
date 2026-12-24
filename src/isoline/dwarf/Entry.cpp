// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Entry.hpp>

#include <cstdint>
#include <expected>
#include <optional>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Abbreviations.hpp>

namespace isoline::dwarf
{

Entry::Entry(Unit const& unit,
             uint32_t offset,
             uint32_t values,
             uint16_t depth,
             detail::Abbreviation const& abbreviation) noexcept:
    _unit { &unit },
    _offset { offset },
    _values { values },
    _specifications { abbreviation.specifications },
    _fixedBytes { abbreviation.fixedBytes },
    _addresses { abbreviation.addresses },
    _tag { abbreviation.tag },
    _depth { depth },
    _hasChildren { abbreviation.hasChildren },
    _sizes { abbreviation.sizes }
{
}
static_assert(sizeof(Entry) <= 32, "Entry's documentation says how small it is: callers keep many");

AttributeCursor Entry::attributes() const noexcept
{
    return AttributeCursor {
        *_unit,
        _offset,
        _unit->readerWithin(SectionId::Abbrev, _specifications, _unit->abbreviationsEnd()),
        _unit->readerWithin(SectionId::Info, _values, _unit->endOffset()),
    };
}

Expected<std::optional<Attribute>> AttributeCursor::next()
{
    // The table these come from was read before, so they are known to be well formed; a copy keeps the cursor
    // where it is if the value is not.
    auto specifications = _specifications;
    auto const name = specifications.readUleb().value_or(0);
    auto const form = specifications.readUleb().value_or(0);
    if (name == 0)
        return std::nullopt;
    auto const implicit = Form { static_cast<uint16_t>(form) } == Form::ImplicitConst
                              ? specifications.readSleb().value_or(0)
                              : 0;
    auto const attribute = Attribute::read(
        *_unit, _values, At { static_cast<uint16_t>(name) }, Form { static_cast<uint16_t>(form) }, implicit);
    if (!attribute.has_value())
        return std::unexpected { attribute.error() };
    _specifications = specifications;
    return *attribute;
}

Expected<std::optional<Attribute>> Entry::attribute(At name) const
{
    auto cursor = attributes();
    while (true)
    {
        auto attribute = cursor.next();
        if (!attribute.has_value() || !attribute->has_value() || (*attribute)->name() == name)
            return attribute;
    }
}

Expected<uint32_t> AttributeCursor::finish()
{
    while (true)
    {
        auto const attribute = next();
        if (!attribute.has_value())
            return std::unexpected { attribute.error() };
        if (!attribute->has_value())
            return static_cast<uint32_t>(offset());
    }
}

Expected<uint32_t> Entry::end() const
{
    if (_sizes == detail::ValueSizes::Fixed)
    {
        auto values = _unit->readerWithin(SectionId::Info, _values, _unit->endOffset());
        auto const size = uint64_t { _fixedBytes } + (uint64_t { _addresses } * _unit->addressSize());
        return values.skip(size).transform([&values] { return static_cast<uint32_t>(values.offset()); });
    }
    return attributes().finish();
}

Expected<std::optional<Entry>> Entry::firstChild() const
{
    if (_hasChildren == HasChildren::No)
        return std::nullopt;
    auto const begin = end();
    if (!begin.has_value())
        return std::unexpected { begin.error() };
    return _unit->stepAt(*begin, _depth + 1U).transform([](Unit::Step const& step) { return step.entry; });
}

Expected<std::optional<Entry>> Entry::nextSibling() const
{
    if (_offset == _unit->entriesOffset())
        return std::nullopt;
    // The entry whose end comes next, and how many lists of children are open before a sibling can come.
    auto last = *this;
    auto open = 0U;
    while (true)
    {
        auto const behind = last.end();
        if (!behind.has_value())
            return std::unexpected { behind.error() };
        if (last._hasChildren == HasChildren::Yes)
            ++open;
        auto position = *behind;
        while (true)
        {
            auto const step = _unit->stepAt(position, _depth + open);
            if (!step.has_value())
                return std::unexpected { step.error() };
            if (step->entry.has_value())
            {
                if (open == 0)
                    return step->entry;
                last = *step->entry;
                break;
            }
            if (open == 0)
                return std::nullopt;
            --open;
            position = step->next;
        }
    }
}

Expected<std::optional<Entry>> Entry::next() const
{
    return end().and_then([this](uint32_t behind) { return nextFrom(behind); });
}

Expected<std::optional<Entry>> Entry::next(AttributeCursor const& attributes) const
{
    if (attributes._entry != _offset)
        return next();
    auto rest = attributes;
    return rest.finish().and_then([this](uint32_t behind) { return nextFrom(behind); });
}

Expected<std::optional<Entry>> Entry::nextFrom(uint32_t position) const
{
    auto depth = _depth + (_hasChildren == HasChildren::Yes ? 1U : 0U);
    while (depth > 1)
    {
        auto const step = _unit->stepAt(position, depth);
        if (!step.has_value())
            return std::unexpected { step.error() };
        if (step->entry.has_value())
            return step->entry;
        --depth;
        position = step->next;
    }
    return std::nullopt;
}

} // namespace isoline::dwarf
