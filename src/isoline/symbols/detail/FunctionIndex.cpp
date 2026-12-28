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
               || ((_rows.size() * sizeof(Row)) + (_named.size() * sizeof(Named))) * 2 > _allowance;
    }

    /// The rows, by name and place.
    [[nodiscard]] std::vector<Row> take() &&
    {
        std::ranges::sort(_rows, {}, [](Row const& row) { return std::tuple { row.name, row.entry }; });
        _rows.shrink_to_fit();
        return std::move(_rows);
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
    };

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
        if (!isScope(tag))
            return;
        auto const around = _open.empty() ? UnknownScope : _open.back().scope;
        if (tag != Tag::Subprogram)
        {
            auto const name = nameOf(entry);
            // What is in an inline namespace may be named as if it were in the one around it, or by both.
            auto const isInline = tag == Tag::Namespace && hasFlag(entry, At::ExportSymbols);
            _open.push_back({ .depth = entry.depth(),
                              .scope = name.empty() || isInline ? UnknownScope : numberOfEntry(name) });
            return;
        }
        // What is in a function is named without it.
        _open.push_back({ .depth = entry.depth(), .scope = UnknownScope });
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
    index._rows = std::move(builder).take();
    return index;
}

std::vector<uint32_t> FunctionIndex::candidates(QualifiedName const& name) const
{
    auto const& parts = name.parts();
    if (parts.empty())
        return {};
    auto const scope = parts.size() > 1 && parts[parts.size() - 2] != AnonymousNamespace
                           ? numberOf(withoutArguments(parts[parts.size() - 2]))
                           : UnknownScope;
    auto places = std::vector<uint32_t> {};
    for (auto const& row:
         std::ranges::equal_range(_rows, numberOf(withoutArguments(parts.back())), {}, &Row::name))
        if (scope == UnknownScope || row.scope == UnknownScope || row.scope == scope)
            places.push_back(row.entry);
    return places;
}

} // namespace isoline::symbols::detail
