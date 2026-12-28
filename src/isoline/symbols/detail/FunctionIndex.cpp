// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FunctionIndex.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// The most marks for names that were lost: 128 KiB. Two names may share one, and then one of them is
    /// said to be lost and is not.
    constexpr auto MostLostNames = uint64_t { 1 } << 20U;

    /// The number of what a function is in where that is nothing with a name that counts.
    constexpr auto UnknownScope = uint32_t { 0 };

    /// The number of a name (FNV-1a), never UnknownScope. Names that share one are told apart by the caller.
    [[nodiscard]] constexpr uint32_t numberOf(std::string_view name) noexcept
    {
        auto number = uint32_t { 2166136261U };
        for (auto const letter: name)
            number = (number ^ static_cast<unsigned char>(letter)) * 16777619U;
        return number == UnknownScope ? 1 : number;
    }

    /// The number of the last part of a name as an entry has it, blanks aside, without template arguments.
    [[nodiscard]] uint32_t numberOfEntry(std::string_view name)
    {
        auto const parts = QualifiedName { name };
        return numberOf(withoutArguments(parts.parts().empty() ? name : parts.parts().back()));
    }

    /// What the attributes of a function say of its name and code.
    struct Subprogram
    {
        std::string_view name; ///< Its own; empty for none.
        std::string_view linkage;
        bool isCompletion = false; ///< Whether another entry has its name.
        bool hasCode = false;      ///< Whether it has code, in the module or dropped.
    };

    /// Reads them in one pass; as far as they can be read.
    [[nodiscard]] Subprogram read(dwarf::Entry const& entry)
    {
        auto result = Subprogram {};
        auto cursor = entry.attributes();
        auto attribute = cursor.next();
        while (attribute.has_value() && attribute->has_value())
        {
            auto const& each = **attribute;
            switch (each.name())
            {
                case At::Name: result.name = each.asString(LongestName).value_or(std::string_view {}); break;
                case At::LinkageName:
                    result.linkage = each.asString(LongestName).value_or(std::string_view {});
                    break;
                case At::Specification:
                case At::AbstractOrigin: result.isCompletion = true; break;
                case At::LowPc:
                case At::Ranges: result.hasCode = true; break;
                default: break;
            }
            attribute = cursor.next();
        }
        return result;
    }

} // namespace

/// Reads the units one behind the other.
class FunctionIndex::Builder
{
  public:
    Builder(ReadMeter const& meter, uint64_t allowance) noexcept: _meter { &meter }, _allowance { allowance }
    {
    }

    /// Adds what @p unit has.
    /// @return Nothing, or why it was not read to its end.
    [[nodiscard]] dwarf::Expected<void> add(dwarf::Unit const& unit)
    {
        _named.clear();
        _open.clear();
        auto const firstRow = _rows.size();
        auto result = dwarf::Expected<void> {};
        auto entry = unit.root().transform([](dwarf::Entry const& root) { return std::optional { root }; });
        while (entry.has_value() && entry->has_value())
        {
            auto const& current = **entry;
            if (isAtLimit())
            {
                result = std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                          .section = dwarf::SectionId::Info,
                                                          .offset = current.offset() } };
                break;
            }
            add(current);
            entry = current.next();
        }
        if (!entry.has_value())
            result = std::unexpected { entry.error() };
        nameRows(unit, firstRow);
        return result;
    }

    /// Whether nothing more may be read or kept.
    [[nodiscard]] bool isAtLimit() const noexcept
    {
        // The rows may double as they grow, and are copied once more to be cut to size.
        return _meter->left() == 0
               || (((_rows.size() + _values.size()) * sizeof(Row)) + (_named.size() * sizeof(Named))) * 2
                      > _allowance;
    }

    /// Moves the rows into an index, by name and place.
    void moveTo(FunctionIndex& index) &&
    {
        for (auto* const rows: { &_rows, &_values })
        {
            std::ranges::sort(*rows, {}, [](Row const& row) { return std::tuple { row.name, row.entry }; });
            rows->shrink_to_fit();
        }
        index._rows = std::move(_rows);
        index._values = std::move(_values);
        index._firstLostValue = _lostValue;
        index._lostNames = std::move(_lostNames);
    }

  private:
    /// A function with a name of its own.
    struct Named
    {
        uint32_t entry = 0;
        uint32_t name = 0;
        uint32_t scope = UnknownScope;
    };

    /// A namespace, type or function around the entry the walk is at.
    struct Open
    {
        uint16_t depth = 0;
        uint32_t scope = UnknownScope; ///< The number of its name, for what is in it.
        bool isInFunction = false;     ///< Whether it is a function, or in one.
    };

    /// Adds a variable outside of functions, or an enumerator.
    void addValue(dwarf::Entry const& entry, uint32_t scope)
    {
        // What is in the way of the functions, whose names are asked for more often, is left out.
        constexpr auto ShareOfValues = 4U;
        auto const declared = declarationOf(entry);
        auto const name = nameOf(declared);
        if (name.empty() || hasFlag(entry, At::Declaration))
            return;
        if ((_values.size() + 1) * sizeof(Row) * 2 * ShareOfValues > _allowance)
        {
            if (!_lostValue.has_value())
                _lostValue = dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                            .section = dwarf::SectionId::Info,
                                            .offset = entry.offset() };
            // An eighth of the room at most, a bit for each of its bytes; a single mark is for all names.
            _lostNames.resize(static_cast<std::size_t>(std::clamp<uint64_t>(_allowance, 1, MostLostNames)));
            _lostNames[numberOfEntry(name) % _lostNames.size()] = true;
            return;
        }
        // One that completes a declaration stands elsewhere than what it is in.
        _values.push_back({ .name = numberOfEntry(name),
                            .scope = declared.offset() == entry.offset() ? scope : UnknownScope,
                            .entry = static_cast<uint32_t>(entry.offset()) });
    }

    void add(dwarf::Entry const& entry)
    {
        auto const tag = entry.tag();
        auto const offset = static_cast<uint32_t>(entry.offset());
        // Whatever the entry is, what does not lie above it has ended.
        while (!_open.empty() && _open.back().depth >= entry.depth())
            _open.pop_back();
        if (tag == Tag::InlinedSubroutine)
        {
            _rows.push_back({ .entry = offset });
            return;
        }
        auto const around = _open.empty() ? UnknownScope : _open.back().scope;
        auto const isInFunction = !_open.empty() && _open.back().isInFunction;
        if ((tag == Tag::Variable || tag == Tag::Enumerator) && !isInFunction)
            addValue(entry, around);
        if (!isScope(tag))
            return;
        if (tag != Tag::Subprogram)
        {
            auto const name = nameOf(entry);
            // What is in an inline namespace may be named as if it were in the one around it, or by both.
            auto const isInline = tag == Tag::Namespace && hasFlag(entry, At::ExportSymbols);
            // An enumerator may be named with its enumeration or without it.
            auto const isLeftOut = name.empty() || isInline || tag == Tag::EnumerationType;
            _open.push_back({ .depth = entry.depth(),
                              .scope = isLeftOut ? UnknownScope : numberOfEntry(name),
                              .isInFunction = isInFunction });
            return;
        }
        // What is in a function is named without it.
        _open.push_back({ .depth = entry.depth(), .scope = UnknownScope, .isInFunction = true });
        auto const function = read(entry);
        auto const name = function.name.empty() ? function.linkage : function.name;
        if (!function.isCompletion && !name.empty())
            _named.push_back({ .entry = offset, .name = numberOfEntry(name), .scope = around });
        if (function.hasCode)
            _rows.push_back({ .entry = offset });
    }

    /// Gives the rows of a unit their names, which may stand behind them.
    void nameRows(dwarf::Unit const& unit, std::size_t firstRow)
    {
        auto last = firstRow;
        for (auto const index: std::views::iota(firstRow, _rows.size()))
        {
            auto row = _rows[index];
            auto const entry = unit.entryAt(row.entry);
            if (!entry.has_value())
                continue; // uncovered(read-before)
            auto const declaration = declarationOf(*entry);
            auto const known = std::ranges::lower_bound(_named, declaration.offset(), {}, &Named::entry);
            if (known != _named.end() && known->entry == declaration.offset())
            {
                row.name = known->name;
                row.scope = known->scope;
            }
            else
            {
                // It is in another unit.
                auto const own = nameOf(declaration);
                auto const name = own.empty() ? nameOf(*entry, At::LinkageName) : own;
                if (name.empty())
                    continue;
                row.name = numberOfEntry(name);
            }
            _rows[last++] = row;
        }
        _rows.resize(last);
    }

    ReadMeter const* _meter;
    uint64_t _allowance;
    std::vector<Row> _rows;
    std::vector<Row> _values;
    std::optional<dwarf::Error> _lostValue;
    std::vector<bool> _lostNames;
    std::vector<Named> _named; ///< Those of the unit being read, by rising place.
    std::vector<Open> _open;   ///< The outermost first.
};

FunctionIndex FunctionIndex::of(dwarf::DebugInfo const& info, ReadMeter const& meter, uint64_t allowance)
{
    auto index = FunctionIndex {};
    auto builder = Builder { meter, allowance };
    for (auto const& unit: info.units())
    {
        auto const added = builder.add(unit);
        if (added.has_value())
            continue;
        if (!index._firstFailure.has_value())
            index._firstFailure = added.error();
        if (builder.isAtLimit())
            break;
    }
    std::move(builder).moveTo(index);
    return index;
}

std::vector<uint32_t> FunctionIndex::candidates(QualifiedName const& name) const
{
    return placesIn(_rows, name);
}

std::vector<uint32_t> FunctionIndex::values(QualifiedName const& name) const
{
    return placesIn(_values, name);
}

std::optional<dwarf::Error> FunctionIndex::lostValue(QualifiedName const& name) const
{
    if (_firstFailure.has_value() || _lostNames.empty() || name.parts().empty())
        return _firstFailure;
    return _lostNames[numberOf(withoutArguments(name.parts().back())) % _lostNames.size()] ? _firstLostValue
                                                                                           : std::nullopt;
}

std::vector<uint32_t> FunctionIndex::placesIn(std::span<Row const> rows, QualifiedName const& name)
{
    auto const& parts = name.parts();
    if (parts.empty())
        return {};
    auto const scope = parts.size() > 1 && parts[parts.size() - 2] != AnonymousNamespace
                           ? numberOf(withoutArguments(parts[parts.size() - 2]))
                           : UnknownScope;
    auto const isInNothing = name.isFromTheRoot() && parts.size() == 1;
    auto places = std::vector<uint32_t> {};
    for (auto const& row:
         std::ranges::equal_range(rows, numberOf(withoutArguments(parts.back())), {}, &Row::name))
        if (row.scope == UnknownScope || (isInNothing ? false : scope == UnknownScope || row.scope == scope))
            places.push_back(row.entry);
    return places;
}

} // namespace isoline::symbols::detail
