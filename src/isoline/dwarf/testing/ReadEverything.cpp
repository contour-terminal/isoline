// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/testing/ReadEverything.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include <isoline/dwarf/AddressIndex.hpp>
#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/LineTable.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/dwarf/Unit.hpp>

namespace isoline::dwarf::testing
{

namespace
{
    /// How many of each thing are read. Reading one of the entries of a unit again and again, as many
    /// attributes may ask for, is the cost of who asks.
    constexpr auto MostOfEach = uint64_t { 200'000 };

    /// A memory and locals whose content follows from their address and number.
    class Numbers final: public ITarget
    {
      public:
        [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                                std::span<std::byte> into) override
        {
            constexpr auto Size = uint64_t { 0x2'0000 };
            if (address > Size || into.size() > Size - address)
                return std::unexpected { ReadError::OutsideMemory };
            for (auto& byte: into)
                byte = static_cast<std::byte>((address++ * 2'654'435'761U) >> 13U);
            return {};
        }

        [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
        {
            if (space == WasmSpace::Operand || index > 40)
                return std::nullopt;
            auto bits = WasmBits { .size = static_cast<uint8_t>(index % 3 == 0 ? 8 : 4) };
            bits.bytes[0] = static_cast<std::byte>(index * 16);
            bits.bytes[1] = std::byte { 0x10 };
            return bits;
        }
    };

    /// Reads one debug information.
    class Reading
    {
      public:
        explicit Reading(DebugInfo info): _info { std::move(info) } {}

        /// Reads all.
        /// @return As dwarf::testing::readEverything().
        [[nodiscard]] std::expected<WhatWasRead, std::string> all()
        {
            for (auto const& unit: _info.units())
            {
                ++_read.units;
                lines(unit);
                entries(unit);
            }
            if (auto const index = AddressIndex::of(_info))
                lookUp(*index);
            if (!_finding.empty())
                return std::unexpected { _finding };
            return _read;
        }

      private:
        void lookUp(AddressIndex const& index)
        {
            for (auto const pc: { uint64_t { 0 }, uint64_t { 2 }, uint64_t { 0x100 }, ~uint64_t { 0 } })
                if (auto const* const unit = index.unitOf(pc);
                    unit != nullptr && _info.unitAt(unit->offset()) != unit)
                    fail("the index gives a unit that the debug information does not have");
        }

        void fail(std::string what)
        {
            if (_finding.empty())
                _finding = std::move(what);
        }

        /// Notes whether there was an answer.
        void count(auto const& answer) { _read.refusals += answer.has_value() ? 0U : 1U; }

        void lines(Unit const& unit)
        {
            auto const table = LineTable::of(unit);
            if (!table.has_value())
                return;
            for (auto const& file: table->files())
            {
                auto const path = table->pathOf(file);
                if (path.has_value() && path->size() > 4 * std::size_t { unit.limits().pathLength })
                    fail(std::format("the path of a file has {} bytes", path->size()));
            }
            auto cursor = table->rows();
            while (_read.rows < MostOfEach)
            {
                auto const row = cursor.next();
                if (!row.has_value())
                {
                    if (cursor.next() != row)
                        fail("a line program that failed goes on");
                    return;
                }
                if (!row->has_value())
                    return;
                ++_read.rows;
            }
        }

        void entries(Unit const& unit)
        {
            auto next = unit.root();
            auto last = std::optional<uint64_t> {};
            while (next.has_value() && _read.entries < MostOfEach)
            {
                auto const entry = *next;
                ++_read.entries;
                if (last.has_value() && entry.offset() <= *last)
                {
                    fail(std::format("the entry behind {:#x} is at {:#x}", *last, entry.offset()));
                    return;
                }
                last = entry.offset();
                if (entry.offset() < unit.offset() || entry.offset() >= unit.endOffset())
                    fail(std::format("the entry at {:#x} is not in its unit", entry.offset()));
                attributesOf(entry);
                count(entry.nextSibling());
                auto const behind = entry.next();
                if (!behind.has_value() || !behind->has_value())
                    return;
                next = **behind;
            }
        }

        void attributesOf(Entry const& entry)
        {
            auto cursor = entry.attributes();
            while (_read.attributes < MostOfEach)
            {
                auto const attribute = cursor.next();
                if (!attribute.has_value() || !attribute->has_value())
                    break;
                ++_read.attributes;
                every(**attribute);
            }
            if (_read.ranges < MostOfEach)
                if (auto const ranges = rangesOf(entry))
                {
                    _read.ranges += ranges->size() + 1;
                    if (std::ranges::any_of(*ranges,
                                            [](AddressRange const& each) { return each.begin >= each.end; }))
                        fail(std::format("the entry at {:#x} has an empty range", entry.offset()));
                }
        }

        /// Reads an attribute in every way there is.
        void every(Attribute const& attribute)
        {
            count(attribute.asUnsigned());
            count(attribute.asSigned());
            count(attribute.asString());
            count(attribute.asAddress());
            count(attribute.asBytes());
            _read.refusals += attribute.asFlag() == FlagState::NoFlag ? 1U : 0U;
            count(attribute.asOffset());
            if (auto const target = attribute.asReference(); target.has_value())
                count(target->attribute(At::Name));
            if (auto const expression = attribute.asExpression())
                evaluated(*expression, attribute.unit());
            for (auto const pc: { uint64_t { 0x10 }, uint64_t { 0x400 } })
                if (auto const expression = expressionAt(attribute, pc);
                    expression.has_value() && expression->has_value())
                    evaluated(**expression, attribute.unit());
        }

        void evaluated(std::span<std::byte const> expression, Unit const& unit)
        {
            if (++_read.expressions > MostOfEach)
                return;
            auto const frameBase =
                Location { .pieces = { Piece { .where = InMemory { .address = 0x1000 } } } };
            for (auto const size: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 8 } })
            {
                auto const location =
                    evaluate(expression, unit, frameBase, _target, uint64_t { 0x800 }, { .bytes = size });
                if (location.pieces.empty())
                    fail("an expression leads to no piece at all");
                for (auto const& piece: location.pieces)
                    if (auto const* const constant = std::get_if<Constant>(&piece.where);
                        constant != nullptr && constant->size > WasmValueSize)
                        fail(std::format("a constant has {} bytes", constant->size));
            }
        }

        DebugInfo _info;
        Numbers _target;
        WhatWasRead _read {};
        std::string _finding {}; ///< The first thing that cannot be.
    };
} // namespace

std::expected<WhatWasRead, std::string> readEverything(Sections const& sections)
{
    auto info = DebugInfo::of(sections);
    return info.has_value() ? Reading { *std::move(info) }.all() : WhatWasRead {};
}

} // namespace isoline::dwarf::testing
