// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/AddressIndex.hpp>
#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Operators.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/json/Reader.hpp>
#include <isoline/json/Value.hpp>

using namespace isoline::dwarf;
using namespace isoline::dwarf::testing;
namespace json = isoline::json;

namespace
{

/// The array in @p value (REQUIRE: it is one).
[[nodiscard]] json::Array const& arrayIn(json::Value const& value)
{
    REQUIRE(value.asArray() != nullptr);
    return *value.asArray();
}

/// The number in @p value (REQUIRE: it is one).
[[nodiscard]] uint64_t numberIn(json::Value const& value)
{
    REQUIRE(value.asUnsigned().has_value());
    return *value.asUnsigned();
}

/// The ranges in the row @p row of a record; none for a function that was dropped.
[[nodiscard]] std::vector<AddressRange> rangesIn(json::Value const& row)
{
    auto ranges = std::vector<AddressRange> {};
    if (row["dropped"].isTrue())
        return ranges;
    for (auto const& range: arrayIn(row["ranges"]))
        ranges.push_back({ .begin = numberIn(arrayIn(range)[0]), .end = numberIn(arrayIn(range)[1]) });
    return ranges;
}

[[nodiscard]] std::string hexOf(std::span<std::byte const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text += std::format("{:02x}", std::to_integer<int>(byte));
    return text;
}

/// How an operator is written by llvm-dwarfdump.
struct NameRow
{
    Op op;                   ///< The operator.
    std::string_view format; ///< Its text, with a place for each operand.
};

/// Every operator the records have, but for literals and DW_OP_convert.
constexpr auto Names = std::to_array<NameRow>({
    { .op = Op::Addr, .format = "DW_OP_addr {:#x}" },
    { .op = Op::Deref, .format = "DW_OP_deref" },
    { .op = Op::Constu, .format = "DW_OP_constu {:#x}" },
    { .op = Op::Consts, .format = "DW_OP_consts {:+}" },
    { .op = Op::Dup, .format = "DW_OP_dup" },
    { .op = Op::And, .format = "DW_OP_and" },
    { .op = Op::Div, .format = "DW_OP_div" },
    { .op = Op::Mod, .format = "DW_OP_mod" },
    { .op = Op::Mul, .format = "DW_OP_mul" },
    { .op = Op::Not, .format = "DW_OP_not" },
    { .op = Op::Or, .format = "DW_OP_or" },
    { .op = Op::Plus, .format = "DW_OP_plus" },
    { .op = Op::PlusUconst, .format = "DW_OP_plus_uconst {:#x}" },
    { .op = Op::Shl, .format = "DW_OP_shl" },
    { .op = Op::Shr, .format = "DW_OP_shr" },
    { .op = Op::Shra, .format = "DW_OP_shra" },
    { .op = Op::Gt, .format = "DW_OP_gt" },
    { .op = Op::Lt, .format = "DW_OP_lt" },
    { .op = Op::Fbreg, .format = "DW_OP_fbreg {:+}" },
    { .op = Op::Piece, .format = "DW_OP_piece {:#x}" },
    { .op = Op::StackValue, .format = "DW_OP_stack_value" },
    { .op = Op::Addrx, .format = "DW_OP_addrx {:#x}" },
    { .op = Op::WASMLocation, .format = "DW_OP_WASM_location {:#x} {:#x}" },
});

/// The text llvm-dwarfdump has for @p next.
[[nodiscard]] std::string textOf(detail::Operator const& next, Unit const& unit)
{
    if (next.op == Op::Convert)
    {
        auto const type = unit.entryAt(unit.offset() + next.operands[0]).value();
        auto const name = type.attribute(At::Name).value().value().asString().value();
        return std::format("DW_OP_convert ({:#010x}) \"{}\"", type.offset(), name);
    }
    if (next.op >= Op::Lit0 && next.op <= Op::Lit31)
        return std::format("DW_OP_lit{}", std::to_underlying(next.op) - std::to_underlying(Op::Lit0));
    auto const row = std::ranges::find(Names, next.op, &NameRow::op);
    INFO("operator " << static_cast<int>(next.op));
    REQUIRE(row != Names.end());
    if (row->format.contains('+'))
    {
        auto const number = static_cast<int64_t>(next.operands[0]);
        return std::vformat(row->format, std::make_format_args(number));
    }
    return std::vformat(row->format, std::make_format_args(next.operands[0], next.operands[1]));
}

/// The text of an expression (REQUIRE: every operator is known, up to the end).
[[nodiscard]] std::string textOf(std::span<std::byte const> expression, Unit const& unit)
{
    auto counters = ReadCounters {};
    auto reader = ByteReader { expression, SectionId::Info, counters };
    auto text = std::string {};
    while (!reader.atEnd())
    {
        auto const next = detail::readOperator(reader, unit.addressSize());
        REQUIRE(next.has_value());
        text += (text.empty() ? "" : ", ") + textOf(*next, unit);
    }
    return text;
}

/// A paused function where everything is there: each place holds 0x100.
class FullTarget final: public ITarget
{
  public:
    explicit FullTarget(uint8_t addressSize): _addressSize { addressSize } {}

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                            std::span<std::byte> into) override
    {
        std::ranges::fill(into, std::byte { 0 });
        return {};
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
    {
        auto bits = WasmBits { .size = _addressSize };
        bits.bytes[1] = std::byte { 1 };
        return bits;
    }

  private:
    uint8_t _addressSize;
};

/// Whether @p location says where all of a variable is, but for pieces the compiler left out.
[[nodiscard]] bool isUnderstood(Location const& location)
{
    return std::ranges::all_of(location.pieces, [&](Piece const& piece) {
        auto const* const unavailable = std::get_if<Unavailable>(&piece.where);
        return unavailable == nullptr || (piece.bitSize != 0 && unavailable->why == Reason::OptimizedAway);
    });
}

/// Checks one piece of a location, of which LLVM writes the operators as @p text, against FullTarget.
void checkPlace(Piece const& piece, std::string_view text)
{
    INFO(text);
    constexpr auto Value = std::string_view { ", DW_OP_stack_value" };
    constexpr auto Wasm = std::string_view { "DW_OP_WASM_location 0x" };
    if (text.empty())
        CHECK(std::holds_alternative<Unavailable>(piece.where));
    else if (!text.ends_with(Value))
        CHECK(std::holds_alternative<InMemory>(piece.where));
    else if (text.starts_with(Wasm) && text.find(',') == text.size() - Value.size())
    {
        auto const* const found = std::get_if<InWasm>(&piece.where);
        REQUIRE(found != nullptr);
        // The kinds 0 to 2, and 3 for a global whose index was relocated.
        auto const space = std::array { 0, 1, 2, 1 }.at(static_cast<std::size_t>(text[Wasm.size()] - '0'));
        CHECK(text.substr(0, text.find(',')).substr(Wasm.size() + 1) == std::format(" {:#x}", found->index));
        CHECK(static_cast<int>(found->space) == space);
    }
    else
        CHECK(std::holds_alternative<Constant>(piece.where));
}

/// Checks each piece of @p location, of which LLVM writes the expression as @p text.
void checkPlaces(Location const& location, std::string_view text)
{
    constexpr auto End = std::string_view { "DW_OP_piece " };
    if (!text.contains(End))
    {
        REQUIRE(location.pieces.size() == 1);
        CHECK(location.pieces.front().bitSize == 0);
        checkPlace(location.pieces.front(), text);
        return;
    }
    for (auto const& piece: location.pieces)
    {
        auto const end = text.find(End);
        REQUIRE(end != std::string_view::npos);
        checkPlace(piece, text.substr(0, end == 0 ? 0 : end - std::string_view { ", " }.size()));
        auto const next = text.find(", ", end);
        auto const size = text.substr(end + End.size(), next - end - End.size());
        CHECK(size == std::format("{:#x}", piece.bitSize / 8));
        text = next == std::string_view::npos ? std::string_view {} : text.substr(next + 2);
    }
    CHECK(text.empty());
}

/// Whether nothing is computed in the expression @p text whose result depends on the width or the sign.
[[nodiscard]] bool isReadAlone(std::string_view text)
{
    constexpr auto Dependent =
        std::array<std::string_view, 6> { "_shr,", "_shra,", "_div,", "_mod,", "_gt,", "_lt," };
    return std::ranges::none_of(Dependent, [&](std::string_view each) { return text.contains(each); });
}

/// Compares the expression that holds at @p pc with the one of a record, as bytes and as text, and evaluates
/// it.
void checkExpression(Attribute const& location,
                     uint64_t pc,
                     std::string_view bytes,
                     std::optional<std::string_view> text)
{
    INFO("at " << pc);
    auto const expression = expressionAt(location, pc);
    REQUIRE(expression.has_value());
    REQUIRE(expression->has_value());
    CHECK(hexOf(**expression) == bytes);
    auto const& unit = location.unit();
    auto const read = textOf(**expression, unit);
    if (text.has_value())
        CHECK(read == *text);
    auto target = FullTarget { unit.addressSize() };
    auto const frameBase = std::optional { Location {
        { Piece { .where = InWasm { .space = WasmSpace::Local, .index = 0 } } } } };
    auto const found = evaluate(**expression, unit, frameBase, target);
    // A static variable that the linker dropped has a dead address.
    if (bytes == "03ffffffff")
        CHECK(found == Location { { Piece { .where = Unavailable { Reason::OptimizedAway } } } });
    else
    {
        // What is computed may depend on what is not told; DwarfOracle.computedVariables says when it may.
        if (found == Location { { Piece { .where = Unavailable { Reason::Uncertain } } } })
        {
            CHECK(read.contains(", DW_OP_stack_value"));
            CHECK(!isReadAlone(read));
            return;
        }
        CHECK(isUnderstood(found));
        if (text.has_value())
            checkPlaces(found, *text);
    }
}

/// How many expressions were compared.
using Count = std::size_t;

/// Compares the location of a variable with that of its row.
[[nodiscard]] Count checkLocation(Entry const& variable, json::Value const& expected)
{
    auto const location = variable.attribute(At::Location);
    REQUIRE(location.has_value());
    if (expected.isNull() || !expected["constant"].isNull())
    {
        CHECK(!location->has_value());
        return 0;
    }
    REQUIRE(location->has_value());
    if (expected.asArray() == nullptr)
    {
        auto const bytes = expected["bytes"].asString();
        REQUIRE(bytes.has_value());
        checkExpression(**location, 0, *bytes, expected["text"].asString());
        return 1;
    }
    for (auto const& row: *expected.asArray())
    {
        // Any but the first row around an address is not what expressionAt() gives; LLVM writes none that
        // overlap.
        auto const& fields = arrayIn(row);
        auto const bytes = fields.at(2).asString();
        REQUIRE(bytes.has_value());
        auto const text = fields.size() > 3 ? fields[3].asString() : std::nullopt;
        checkExpression(**location, numberIn(fields[0]), *bytes, text);
        checkExpression(**location, numberIn(fields[1]) - 1, *bytes, text);
    }
    return expected.asArray()->size();
}

/// Gives each debug guest with its record to @p check.
template <typename Check>
void forEachGuest(Check const& check)
{
    for (auto const& name: guestNames())
    {
        INFO(name);
        auto const module = readGuestFile(name + ".wasm");
        auto const record = json::read(readGuestFile(name + ".dwarfdump.json"));
        REQUIRE(record.has_value());
        auto const info = DebugInfo::of(sectionsOf(module));
        REQUIRE(info.has_value());
        check(*info, *record);
    }
}

} // namespace

TEST_CASE("DwarfOracle.ranges", "[dwarf]")
{
    auto compared = std::size_t { 0 };
    forEachGuest([&](DebugInfo const& info, json::Value const& record) {
        auto expected = std::map<uint64_t, std::vector<AddressRange>> {};
        for (auto const* const kind: { "functions", "inlined" })
            for (auto const& row: arrayIn(record[kind]))
                expected[numberIn(row["offset"])] = rangesIn(row);
        auto described = std::set<std::tuple<uint64_t, uint64_t, uint64_t>> {};
        auto const index = AddressIndex::of(info);
        REQUIRE(index.has_value());
        // Every entry of code, so that one that the record does not have is found as well.
        for (auto const& unit: info.units())
        {
            auto entry = unit.root().transform([](Entry const& root) { return std::optional { root }; });
            while (entry.has_value() && entry->has_value())
            {
                auto const tag = (*entry)->tag();
                if (tag == Tag::Subprogram || tag == Tag::InlinedSubroutine)
                {
                    INFO("entry " << (*entry)->offset());
                    auto const row = expected.find((*entry)->offset());
                    auto const ranges = rangesOf(**entry);
                    REQUIRE(ranges.has_value());
                    CHECK(*ranges == (row != expected.end() ? row->second : std::vector<AddressRange> {}));
                    for (auto const& range: *ranges)
                        described.emplace(range.begin, range.end, unit.offset());
                    if (row != expected.end())
                    {
                        ++compared;
                        expected.erase(row);
                    }
                }
                entry = (*entry)->next();
            }
            CHECK(entry.has_value());
        }
        CHECK(expected.empty());
        // Two units may describe one function: either is right.
        for (auto const& [begin, end, unit]: described)
        {
            INFO("code at " << begin << " of unit " << unit);
            auto const* const found = index->unitOf(begin);
            REQUIRE(found != nullptr);
            CHECK(found == index->unitOf(end - 1));
            CHECK(described.contains({ begin, end, found->offset() }));
        }
        CHECK(index->leftOutCount() == 0);
    });
    CHECK(compared > 1000);
}

TEST_CASE("DwarfOracle.locations", "[dwarf]")
{
    auto compared = Count { 0 };
    forEachGuest([&](DebugInfo const& info, json::Value const& record) {
        for (auto const& row: arrayIn(record["variables"]))
        {
            auto const offset = numberIn(row["offset"]);
            INFO("entry " << offset);
            auto const variable = info.entryAt(offset);
            REQUIRE(variable.has_value());
            compared += checkLocation(*variable, row["location"]);
        }
    });
    CHECK(compared > 1000);
}

namespace
{

/// A paused function with one argument, in local 0.
class ArgumentTarget final: public ITarget
{
  public:
    ArgumentTarget(uint64_t argument, uint8_t size): _bits { .size = size }
    {
        for (auto const index: std::views::iota(uint8_t { 0 }, size))
            _bits.bytes[index] = static_cast<std::byte>(argument >> (8U * index));
    }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                            std::span<std::byte> /*into*/) override
    {
        return std::unexpected { ReadError::OutsideMemory };
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        return space == WasmSpace::Local && index == 0 ? std::optional { _bits } : std::nullopt;
    }

  private:
    WasmBits _bits;
};

/// What computed.c states about one of its functions.
struct Statement
{
    std::string argument; ///< The value of its argument.
    std::string value;    ///< That of its variable.
    bool isKnown = false; ///< Whether a debugger must know the latter.
};

/// Reads the comments of computed.c, by function.
[[nodiscard]] std::map<std::string, Statement> readStatements()
{
    auto const source = readGuestFile("computed.c");
    auto statements = std::map<std::string, Statement> {};
    auto* statement = static_cast<Statement*>(nullptr);
    for (auto const part: source | std::views::split('\n'))
    {
        auto const line = std::string_view { part };
        auto const behind = [&](std::string_view mark) -> std::optional<std::string> {
            auto const found = line.find(mark);
            return found != std::string_view::npos
                       ? std::optional { std::string { line.substr(found + mark.size()) } }
                       : std::nullopt;
        };
        if (behind("__attribute__((noinline))").has_value())
        {
            auto const upToName = line.substr(0, line.rfind('('));
            statement = &statements[std::string { upToName.substr(upToName.rfind(' ') + 1) }];
        }
        else if (auto const argument = behind("// shows: argument = "); argument.has_value())
            statement->argument = *argument;
        else if (auto const stated = behind("show: value = "); stated.has_value())
            statement->value = *stated;
        else if (auto const known = behind("// shows: value = "); known.has_value())
        {
            statement->value = *known;
            statement->isKnown = true;
        }
    }
    return statements;
}

/// The number that @p text states, as 64 bits.
[[nodiscard]] uint64_t statedNumber(std::string const& text)
{
    if (text == "true" || text == "false")
        return text == "true" ? 1 : 0;
    return text.starts_with('-') ? static_cast<uint64_t>(std::stoll(text)) : std::stoull(text);
}

/// The size of the type of @p variable, through names and qualifiers.
[[nodiscard]] uint8_t sizeOf(Entry const& variable)
{
    auto type = variable;
    while (true)
    {
        auto const size = type.attribute(At::ByteSize);
        REQUIRE(size.has_value());
        if (size->has_value())
            return static_cast<uint8_t>((*size)->asUnsigned().value());
        auto const next = type.attribute(At::Type);
        REQUIRE(next.has_value());
        REQUIRE(next->has_value());
        type = (*next)->asReference().value();
    }
}

} // namespace

TEST_CASE("DwarfOracle.computedVariables", "[dwarf]")
{
    // Variables that exist as expressions only: each has the value its source states, or none.
    auto const statements = readStatements();
    REQUIRE(statements.size() == 20);
    for (auto const* const name: { "computed-o2-v4", "computed-o2-v5" })
    {
        auto const module = readGuestFile(std::string { name } + ".wasm");
        auto const info = DebugInfo::of(sectionsOf(module));
        REQUIRE(info.has_value());
        auto seen = std::size_t { 0 };
        auto entry = info->units().front().root().value().firstChild();
        while (entry.has_value() && entry->has_value())
        {
            auto const function = **entry;
            entry = function.nextSibling();
            auto const functionName = function.attribute(At::Name).value();
            if (function.tag() != Tag::Subprogram || !functionName.has_value())
                continue;
            auto const statement = statements.find(std::string { functionName->asString().value() });
            if (statement == statements.end())
                continue;
            auto const& [argument, stated, isKnown] = statement->second;
            INFO(name << ", " << statement->first);
            auto const parameter = function.firstChild().value();
            REQUIRE(parameter.has_value());
            REQUIRE(parameter->tag() == Tag::FormalParameter);
            auto const variable = parameter->nextSibling().value();
            REQUIRE(variable.has_value());
            REQUIRE(variable->tag() == Tag::Variable);

            auto const location = variable->attribute(At::Location).value();
            REQUIRE(location.has_value());
            auto const expression = expressionAt(*location, rangesOf(function).value().front().begin).value();
            REQUIRE(expression.has_value());
            auto target = ArgumentTarget { statedNumber(argument), sizeOf(*parameter) };
            auto const& unit = function.unit();
            auto const size = sizeOf(*variable);
            auto const found = evaluate(*expression, unit, std::nullopt, target, {}, VariableSize { size });
            ++seen;
            REQUIRE(found.pieces.size() == 1);
            auto const* const constant = std::get_if<Constant>(&found.pieces.front().where);
            if (constant == nullptr)
            {
                CHECK(std::holds_alternative<Unavailable>(found.pieces.front().where));
                CHECK(!isKnown);
                continue;
            }
            CHECK(constant->size >= size);
            for (auto const index: std::views::iota(uint8_t { 0 }, size))
                CHECK(constant->bytes[index] == static_cast<std::byte>(statedNumber(stated) >> (8U * index)));
        }
        CHECK(entry.has_value());
        CHECK(seen == statements.size());
    }
}

TEST_CASE("DwarfOracle.frameBases", "[dwarf]")
{
    // Each function's leads to a local or a global, or to nothing where the linker dropped it.
    forEachGuest([](DebugInfo const& info, json::Value const& record) {
        for (auto const& row: arrayIn(record["functions"]))
        {
            auto const offset = numberIn(row["offset"]);
            INFO("entry " << offset);
            auto const function = info.entryAt(offset);
            REQUIRE(function.has_value());
            auto const base = function->attribute(At::FrameBase);
            REQUIRE(base.has_value());
            if (!base->has_value())
                continue;
            auto const expression = (*base)->asExpression();
            REQUIRE(expression.has_value());
            auto target = FullTarget { function->unit().addressSize() };
            auto const location = evaluate(*expression, function->unit(), std::nullopt, target);
            REQUIRE(location.pieces.size() == 1);
            auto const& where = location.pieces.front().where;
            auto const* const unavailable = std::get_if<Unavailable>(&where);
            CHECK((std::holds_alternative<InWasm>(where)
                   || (unavailable != nullptr && unavailable->why == Reason::OptimizedAway)));
        }
    });
}
