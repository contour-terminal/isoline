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
#include <isoline/symbols/detail/Variables.hpp>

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

    /// The number of what a type is in, from that of what is around the innermost and the innermost's name.
    [[nodiscard]] constexpr uint32_t numberWithin(uint32_t around, std::string_view name) noexcept
    {
        return (around * 16777619U) ^ numberOf(name);
    }

    /// Who can mean a type.
    enum class Reach : uint8_t
    {
        Unit, ///< Its unit alone: it is in a function, or in something without a name.
        All,
        Unknown, ///< It completes a declaration, and stands elsewhere than what it is in.
    };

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
            letTypesGiveWay();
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
    [[nodiscard]] bool isAtLimit() const noexcept { return _meter->left() == 0 || isTooMuch(0); }

    /// Moves the rows into an index, by name and place.
    void moveTo(FunctionIndex& index) &&
    {
        for (auto* const rows: { &_rows, &_values, &_types, &_mentioned })
        {
            std::ranges::sort(*rows, {}, [](Row const& row) { return std::tuple { row.name, row.entry }; });
            rows->shrink_to_fit();
        }
        index._rows = std::move(_rows);
        index._values = std::move(_values);
        index._types = std::move(_types);
        index._mentioned = std::move(_mentioned);
        index._firstLost = _firstLost;
        index._lostValues = std::move(_lostValues);
        index._lostTypes = std::move(_lostTypes);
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
        uint32_t path = 0;             ///< The number of all it is in with itself, for types.
        Reach reach = Reach::All;      ///< Who can mean a type in it.
        bool hasArguments = true;  ///< Whether its name tells the arguments of a template, if it has some.
        std::size_t types = 0;     ///< How many rows _types had before it.
        std::size_t mentioned = 0; ///< The same of _mentioned.
    };

    /// Whether the rows of functions and values take too much together with so many others.
    [[nodiscard]] bool isTooMuch(std::size_t others) const noexcept
    {
        // The rows may double as they grow, and are copied once more to be cut to size.
        return (((_rows.size() + _values.size() + others) * sizeof(Row)) + (_named.size() * sizeof(Named)))
                   * 2
               > _allowance;
    }

    /// Lets go of the types where the functions and values need the room: they have as much of it as if there
    /// were no types.
    void letTypesGiveWay()
    {
        if (!_mentioned.empty() && isTooMuch(_types.size() + _mentioned.size()))
        {
            _mentioned = {};
            _mayMention = false;
        }
        if (!_types.empty() && isTooMuch(_types.size()))
        {
            _types = {};
            // One mark for all names.
            _lostTypes.assign(1, true);
        }
    }

    /// Whether there is room for one more of the rows that are not of functions.
    [[nodiscard]] bool hasRoom(std::vector<Row> const& rows) const noexcept
    {
        constexpr auto ShareOfEach = 4U;
        return (rows.size() + 1) * sizeof(Row) * 2 * ShareOfEach <= _allowance;
    }

    /// Adds a variable outside of functions, or an enumerator.
    void addValue(dwarf::Entry const& entry, uint32_t scope)
    {
        auto const declared = declarationOf(entry);
        auto const name = nameOf(declared);
        if (name.empty() || hasFlag(entry, At::Declaration))
            return;
        // One that completes a declaration stands elsewhere than what it is in.
        auto const row = Row { .name = numberOfEntry(name),
                               .scope = declared.offset() == entry.offset() ? scope : UnknownScope,
                               .entry = static_cast<uint32_t>(entry.offset()) };
        if (hasRoom(_values))
        {
            _values.push_back(row);
            return;
        }
        if (!_firstLost.has_value())
            _firstLost = dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                        .section = dwarf::SectionId::Info,
                                        .offset = row.entry };
        markLost(_lostValues, row.name);
    }

    /// Adds a type, if other units can mean it.
    /// @param reach Who can mean what it is in.
    /// @param path The number of what it is in.
    void addType(dwarf::Entry const& entry, std::string_view name, Reach reach, uint32_t path)
    {
        if (reach == Reach::Unit)
            return;
        auto const isDescribed = entry.tag() != Tag::Typedef && !hasFlag(entry, At::Declaration);
        auto const row = Row { .name = numberOfEntry(name),
                               .scope = path,
                               .entry = static_cast<uint32_t>(entry.offset()) };
        if (!isDescribed)
        {
            // Without it the index of its unit tells the same, at a price.
            if (reach == Reach::All && _mayMention && hasRoom(_mentioned))
                _mentioned.push_back(row);
        }
        else if (reach == Reach::All && _lostTypes.size() != 1 && hasRoom(_types))
            _types.push_back(row);
        else
            markLost(_lostTypes, row.name);
    }

    /// Notes that a name is missing.
    /// @param marks Those of its kind.
    /// @param name Its number.
    void markLost(std::vector<bool>& marks, uint32_t name) const
    {
        // An eighth of the room at most, a bit for each of its bytes; a single mark is for all names.
        if (marks.empty())
            marks.resize(static_cast<std::size_t>(std::clamp<uint64_t>(_allowance, 1, MostLostNames)));
        marks[name % marks.size()] = true;
    }

    /// Opens a namespace or a type.
    void open(dwarf::Entry const& entry, Open const& around)
    {
        auto const tag = entry.tag();
        auto const declared = declarationOf(entry);
        auto const name = nameOf(declared);
        auto reach = around.reach;
        if (name.empty() || isOfNameless(name))
            reach = Reach::Unit;
        else if (declared.offset() != entry.offset() && reach == Reach::All)
            reach = Reach::Unknown;
        auto const types = _types.size();
        auto const mentioned = _mentioned.size();
        if (tag != Tag::Namespace && !name.empty())
            addType(entry, name, reach, around.path);
        // What is in an inline namespace may be named as if it were in the one around it, or by both.
        auto const isInline = tag == Tag::Namespace && hasFlag(entry, At::ExportSymbols);
        // An enumerator may be named with its enumeration or without it.
        auto const isLeftOut = nameOf(entry).empty() || isInline || tag == Tag::EnumerationType;
        _open.push_back({ .depth = entry.depth(),
                          .scope = isLeftOut ? UnknownScope : numberOfEntry(name),
                          .isInFunction = around.isInFunction,
                          .path = numberWithin(around.path, name),
                          .reach = reach,
                          .hasArguments = tag == Tag::Namespace || name.contains('<'),
                          .types = types,
                          .mentioned = mentioned });
    }

    /// Takes back an instance of a template whose name lacks its arguments, with all that is in it: another
    /// unit may have another instance of the same name.
    void takeBack(Open& instance)
    {
        // They may have given way since.
        auto const cut = [](std::vector<Row>& rows, std::size_t size) {
            if (rows.size() > size)
                rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(size), rows.end());
        };
        cut(_types, instance.types);
        cut(_mentioned, instance.mentioned);
        instance.reach = Reach::Unit;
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
        if (!_open.empty() && isTemplateParameter(tag) && !_open.back().hasArguments)
            takeBack(_open.back());
        auto const around = _open.empty() ? Open {} : _open.back();
        if ((tag == Tag::Variable || tag == Tag::Enumerator) && !around.isInFunction)
            addValue(entry, around.scope);
        if (tag == Tag::Typedef && around.reach == Reach::All)
            if (auto const name = nameOf(entry); !name.empty())
                addType(entry, name, around.reach, around.path);
        if (!isScope(tag))
            return;
        if (tag != Tag::Subprogram)
        {
            open(entry, around);
            return;
        }
        // What is in a function is named without it.
        _open.push_back(
            { .depth = entry.depth(), .scope = UnknownScope, .isInFunction = true, .reach = Reach::Unit });
        auto const function = read(entry);
        auto const name = function.name.empty() ? function.linkage : function.name;
        if (!function.isCompletion && !name.empty())
            _named.push_back({ .entry = offset, .name = numberOfEntry(name), .scope = around.scope });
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
    std::vector<Row> _types;
    std::vector<Row> _mentioned;
    bool _mayMention = true; ///< Whether _mentioned did not have to give way yet.
    std::optional<dwarf::Error> _firstLost;
    std::vector<bool> _lostValues;
    std::vector<bool> _lostTypes;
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

std::vector<uint32_t> FunctionIndex::types(std::span<std::string_view const> path) const
{
    if (path.empty())
        return {};
    auto const around = std::ranges::fold_left(path.first(path.size() - 1), uint32_t { 0 }, numberWithin);
    auto places = std::vector<uint32_t> {};
    for (auto const& row: std::ranges::equal_range(_types, numberOfEntry(path.back()), {}, &Row::name))
        if (row.scope == around)
            places.push_back(row.entry);
    return places;
}

std::optional<dwarf::Error> FunctionIndex::lostValue(QualifiedName const& name) const
{
    if (_firstFailure.has_value() || name.parts().empty())
        return _firstFailure;
    return isMarked(_lostValues, name.parts().back()) ? _firstLost : std::nullopt;
}

bool FunctionIndex::mayLackType(std::string_view name) const
{
    return _firstFailure.has_value() || isMarked(_lostTypes, name);
}

std::optional<uint32_t> FunctionIndex::scopeOfType(std::string_view name, uint64_t place) const
{
    auto const wanted = std::tuple { numberOfEntry(name), place };
    for (auto const* const rows: { &_types, &_mentioned })
    {
        auto const row = std::ranges::lower_bound(*rows, wanted, {}, [](Row const& each) {
            return std::tuple { each.name, uint64_t { each.entry } };
        });
        if (row != rows->end() && row->entry == place)
            return row->scope;
    }
    return std::nullopt;
}

bool FunctionIndex::isMarked(std::vector<bool> const& marks, std::string_view name)
{
    return !marks.empty() && marks[numberOfEntry(name) % marks.size()];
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
