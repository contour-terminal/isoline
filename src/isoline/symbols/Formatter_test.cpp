// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Formatter.hpp>
#include <isoline/symbols/detail/Links.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
#include <isoline/symbols/testing/Stopped.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace detail = isoline::symbols::detail;
namespace dwarf = isoline::dwarf;
using dwarf::At;
using dwarf::Encoding;
using dwarf::Tag;

namespace
{

/// A member of a made-up structure.
struct Field
{
    std::string_view name;
    uint32_t type;
    uint64_t offset;
};

/// Types made by hand, a guest with values of them, and rules.
class Layouts
{
  public:
    /// @param addressBytes The bytes of a pointer.
    explicit Layouts(uint8_t addressBytes = 4): made { { .addressSize = addressBytes } } {}

    /// Adds a structure.
    uint32_t structure(std::string_view name, uint64_t bytes, std::vector<Field> const& fields)
    {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, bytes) });
        for (auto const& field: fields)
            made.member(field.name, field.type, field.offset);
        made.end();
        return type;
    }

    /// Adds a pointer.
    uint32_t pointerTo(uint32_t type) { return made.leading(Tag::PointerType, type); }

    /// Adds a member whose type retarget() sets later: a pointer to the structure it is in.
    uint32_t link(std::string_view name, uint64_t offset)
    {
        return made.add(Tag::Member, { named(name), number(At::DataMemberLocation, offset), ofType(0) });
    }

    /// Opens the types and reads the rules.
    void open(std::string_view rules)
    {
        stopped = std::make_unique<Stopped>(made);
        formats = std::make_shared<detail::FormatContext>(Formatters { .user = { rulesOf(rules) } });
    }

    /// Rules without the frame of their file.
    [[nodiscard]] static FormatterRules rulesOf(std::string_view rules)
    {
        auto read = FormatterRules::read(std::format(R"({{ "version": 1, "rules": [ {} ] }})", rules));
        if (!read.has_value())
            FAIL(read.error().message);
        return *std::move(read);
    }

    /// A value as the rules show it.
    [[nodiscard]] Value at(uint32_t type, uint64_t address) const
    {
        return detail::formatted(formats, stopped->at(type, address));
    }

    [[nodiscard]] FakeGuest& guest() const { return stopped->guest; }

    /// Writes numbers of 4 bytes.
    void put(uint64_t address, std::vector<uint64_t> const& words) const
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
            guest().put(address + (4 * index), words[index], 4);
    }

    Description made;
    std::unique_ptr<Stopped> stopped;
    std::shared_ptr<detail::FormatContext> formats;
};

/// A page as `[0] = 1, [1] = 2`, and why it ends.
[[nodiscard]] std::string pageText(Children const& page)
{
    auto result = std::string {};
    for (auto const& child: page.values)
        result += std::format("{}{} = {}", result.empty() ? "" : ", ", child.name(), child.text());
    if (page.end == WalkEnd::Complete)
        return result;
    constexpr auto Names = std::to_array<std::string_view>(
        { "Complete", "PageFull", "SizeReached", "StepLimit", "Cycle", "OutsideMemory", "Damaged" });
    return std::format("{} ({})", result, Names.at(static_cast<std::size_t>(page.end)));
}

[[nodiscard]] std::string pageText(Value const& value, uint64_t first = 0, uint32_t count = 100)
{
    return pageText(value.children(first, count));
}

/// The children of a value with theirs, `[0] = { [0] = 1 }`.
[[nodiscard]] std::string rowsText(Value const& value)
{
    auto result = std::string {};
    for (auto const& child: value.children(0, 100).values)
        result += std::format("{}{} = {}", result.empty() ? "" : ", ", child.name(), shown(child));
    return result;
}

/// Where the lists of these tests are.
constexpr auto Header = uint64_t { 0x100 };

/// A list of `int`, singly or doubly linked. The header has `first`, `last` and `size`, a node `next`,
/// `previous` and `value`.
class Lists: public Layouts
{
  public:
    explicit Lists(std::string_view keys)
    {
        auto const integer = made.integer();
        auto const node = made.begin(Tag::StructureType, { named("Node<int>"), number(At::ByteSize, 12) });
        auto const next = Layouts::link("next", 0);
        auto const previous = Layouts::link("previous", 4);
        made.member("value", integer, 8);
        made.end();
        auto const pointer = pointerTo(node);
        made.retarget(next, pointer);
        made.retarget(previous, pointer);
        list = structure(
            "List<int>", 12, { { "ends", pointer, 0 }, { "last", pointer, 4 }, { "size", integer, 8 } });
        open(std::format(R"({{ "type": "List<*>", "variants": [ {{ "list": {{ "first": "ends", "next": "next",
                               "node": "Node<$1>", "value": "value"{} }} }} ] }})",
                         keys));
    }

    /// Links nodes in the order of their addresses, node N having the value N.
    void fill(uint64_t count)
    {
        guest().memory.resize(static_cast<std::size_t>(nodeAt(count) + 0x100));
        put(Header, { count > 0 ? nodeAt(0) : 0, 0, count });
        for (auto const index: std::views::iota(uint64_t { 0 }, count))
            put(nodeAt(index),
                { index + 1 < count ? nodeAt(index + 1) : 0, index > 0 ? nodeAt(index - 1) : Header, index });
    }

    [[nodiscard]] static uint64_t nodeAt(uint64_t index) { return 0x1000 + (12 * index); }

    uint32_t list = 0;
};

} // namespace

TEST_CASE("Formatter.items", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const letter = layouts.made.base("char", Encoding::SignedChar, 1);
    auto const wide = layouts.made.base("char16_t", Encoding::UTF, 2);
    auto const integers = layouts.pointerTo(integer);
    auto const sized = layouts.structure("Sized", 8, { { "data", integers, 0 }, { "size", integer, 4 } });
    auto const ended = layouts.structure("Ended", 8, { { "data", integers, 0 }, { "end", integers, 4 } });
    auto const fixed = layouts.structure(
        "Fixed<3>", 16, { { "data", layouts.made.array(integer, { 3 }), 0 }, { "size", integer, 12 } });
    auto const text =
        layouts.structure("Text", 8, { { "data", layouts.pointerTo(letter), 0 }, { "size", integer, 4 } });
    auto const wideText =
        layouts.structure("WideText", 8, { { "data", layouts.pointerTo(wide), 0 }, { "size", integer, 4 } });
    auto const letters = layouts.made.array(letter, { 6 });
    layouts.open(R"(
        { "type": "Sized", "variants": [ { "items": { "data": "data", "size": "size" } } ] },
        { "type": "Ended", "variants": [ { "items": { "data": "data", "end": "end" } } ] },
        { "type": "Fixed<*>", "variants": [ { "when": "size < 100",
                                              "items": { "data": "data", "size": "size" } },
                                            { "summary": "all {size} of {$1}", "items": { "array": "data" } } ] },
        { "type": "Text", "variants": [ { "items": { "data": "data", "size": "size", "text": "utf8" } } ] },
        { "type": "WideText", "variants": [ { "items": { "data": "data", "size": "size", "text": "utf16" } } ] })");
    layouts.put(0x1000, { 10, 20, 30, 40 });

    SECTION("a pointer and a size")
    {
        layouts.put(0x100, { 0x1000, 3 });
        auto const value = layouts.at(sized, 0x100);
        CHECK(value.text() == "size 3");
        CHECK(value.childCount() == 3);
        CHECK(pageText(value) == "[0] = 10, [1] = 20, [2] = 30");
        CHECK(pageText(value, 1, 1) == "[1] = 20 (PageFull)");
        CHECK(pageText(value, 2, 5) == "[2] = 30");
        CHECK(pageText(value, 3, 5).empty());
        CHECK(value.children(0, 1).values.front().write("11").has_value());
        CHECK(layouts.guest().get(0x1000, 4) == 11);
        CHECK_FALSE(value.write("1").has_value());
    }
    SECTION("empty, with and without a pointer")
    {
        layouts.put(0x100, { 0, 0 });
        CHECK(shown(layouts.at(sized, 0x100)) == "size 0");
        layouts.put(0x100, { 0xffff'fff0, 0 });
        CHECK(pageText(layouts.at(sized, 0x100)).empty());
    }
    SECTION("what cannot be right is not shown as elements")
    {
        // Negative, beyond the memory, and behind a null pointer.
        for (auto const& words: std::vector<std::vector<uint64_t>> {
                 { 0x1000, 0xffff'ffff }, { 0x1000, 0x7fff'ffff }, { 0, 3 }, { 0xcdcd'cdcd, 1 } })
        {
            layouts.put(0x100, words);
            auto const value = layouts.at(sized, 0x100);
            CHECK(value.text() == "damaged, or not constructed");
            CHECK(value.childCount() == 2);
            CHECK(value.children(0, 5).values.at(1).name() == "size");
            CHECK(value.raw().text() == "{\u2026}");
        }
    }
    SECTION("a pointer behind the last")
    {
        layouts.put(0x100, { 0x1000, 0x100c });
        CHECK(pageText(layouts.at(ended, 0x100)) == "[0] = 10, [1] = 20, [2] = 30");
        layouts.put(0x100, { 0, 0 });
        CHECK(layouts.at(ended, 0x100).text() == "size 0");
        layouts.put(0x100, { 0x1000, 0x100d });
        CHECK(layouts.at(ended, 0x100).text() == "damaged, or not constructed");
        layouts.put(0x100, { 0x100c, 0x1000 });
        CHECK(layouts.at(ended, 0x100).text() == "damaged, or not constructed");
    }
    SECTION("an array")
    {
        layouts.put(0x100, { 7, 8, 9, 2 });
        CHECK(pageText(layouts.at(fixed, 0x100)) == "[0] = 7, [1] = 8");
        layouts.put(0x100, { 7, 8, 9, 4 });
        CHECK(layouts.at(fixed, 0x100).text() == "damaged, or not constructed");
        layouts.put(0x100, { 7, 8, 9, 100 });
        CHECK(layouts.at(fixed, 0x100).text() == "all 3 of 3");
        CHECK(pageText(layouts.at(fixed, 0x100)) == "[0] = 7, [1] = 8, [2] = 9");
    }
    SECTION("texts")
    {
        layouts.put(0x1000, { 0x00'62'0a'61, 0xff });
        layouts.put(0x100, { 0x1000, 5 });
        CHECK(layouts.at(text, 0x100).text() == R"("a\nb\0\xff")");
        CHECK(layouts.at(text, 0x100).childCount() == 0);
        layouts.put(0x100, { 0, 0 });
        CHECK(layouts.at(text, 0x100).text() == R"("")");
        layouts.put(0x1000, { 0x20ac'0041 });
        layouts.put(0x100, { 0x1000, 2 });
        CHECK(layouts.at(wideText, 0x100).text() == "\"A\u20ac\"");
        // Of a long one only the beginning is read.
        std::ranges::fill(layouts.guest().memory | std::views::drop(0x1000), std::byte { 'x' });
        layouts.put(0x100, { 0x1000, 200 });
        CHECK(layouts.at(text, 0x100).text() == std::format("\"{}\"", std::string(200, 'x')));
        layouts.put(0x100, { 0x1000, 0xe000 });
        layouts.guest().bytesRead = 0;
        CHECK(layouts.at(text, 0x100).text() == std::format("\"{}\"...", std::string(200, 'x')));
        CHECK(layouts.guest().bytesRead < 5000);
    }
    SECTION("an array of characters, by a built-in rule")
    {
        layouts.put(0x100, { 0x00'62'61, 0x7a7a });
        CHECK(layouts.at(letters, 0x100).text() == R"("ab")");
        CHECK(layouts.at(letters, 0x100).raw().children(0, 9).values.size() == 6);
        // Without a zero it is no text.
        layouts.put(0x100, { 0x64'63'62'61, 0x6665 });
        CHECK(layouts.at(letters, 0x100).text() == "{\u2026}");
    }
}

TEST_CASE("Formatter.list", "[symbols]")
{
    SECTION("null ends it")
    {
        auto lists = Lists { "" };
        lists.fill(3);
        auto const value = lists.at(lists.list, Header);
        CHECK(value.text() == "size 3");
        CHECK(value.childCount() == std::nullopt);
        CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2");
        CHECK(pageText(value, 0, 3) == "[0] = 0, [1] = 1, [2] = 2");
        CHECK(pageText(value, 1, 1) == "[1] = 1 (PageFull)");
        lists.fill(0);
        CHECK(value.text() == "size 0");
        CHECK(pageText(value).empty());
        lists.fill(1001);
        CHECK(value.text() == "size 1000 or more");
    }
    SECTION("its size bounds it, and must agree")
    {
        auto lists = Lists { R"(, "size": "size")" };
        lists.fill(3);
        auto const value = lists.at(lists.list, Header);
        CHECK(value.childCount() == 3);
        CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2");
        lists.put(Header + 8, { 2 });
        CHECK(pageText(value) == "[0] = 0, [1] = 1 (SizeReached)");
        lists.put(Header + 8, { 4 });
        CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2 (Damaged)");
        // More than the memory has room for.
        lists.put(Header + 8, { 0x7fff'ffff });
        CHECK(value.text() == "damaged, or not constructed");
        lists.put(Header + 8, { 0 });
        CHECK(value.text() == "damaged, or not constructed");
        lists.put(Header, { 0, 0, 3 });
        CHECK(value.text() == "damaged, or not constructed");
    }
    SECTION("the way back is checked")
    {
        auto lists = Lists { R"(, "size": "size", "previous": "previous", "end": "ends")" };
        lists.fill(3);
        lists.put(Lists::nodeAt(2), { Header });
        auto const value = lists.at(lists.list, Header);
        CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2");
        lists.put(Lists::nodeAt(2) + 4, { Lists::nodeAt(0) });
        CHECK(pageText(value) == "[0] = 0, [1] = 1 (Damaged)");
        lists.put(Lists::nodeAt(0) + 4, { 0 });
        CHECK(value.text() == "damaged, or not constructed");
        // An empty one leads to itself.
        lists.put(Header, { Header, Header, 0 });
        CHECK(value.text() == "size 0");
    }
    SECTION("null in a list that has an end of its own")
    {
        auto lists = Lists { R"(, "size": "size", "end": "ends")" };
        lists.fill(3);
        lists.put(Lists::nodeAt(2), { Header });
        auto const value = lists.at(lists.list, Header);
        CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2");
        // There is memory at 0, which must not pass for a node.
        lists.put(Lists::nodeAt(1), { 0 });
        CHECK(pageText(value) == "[0] = 0, [1] = 1 (Damaged)");
    }
    SECTION("nodes outside of the memory")
    {
        auto lists = Lists { "" };
        lists.fill(3);
        lists.put(Lists::nodeAt(1), { 0xcdcd'cdcd });
        auto const value = lists.at(lists.list, Header);
        CHECK(pageText(value) == "[0] = 0, [1] = 1 (OutsideMemory)");
        CHECK(value.text() == "size 2 or more");
        lists.put(Header, { 0xcdcd'cdcd });
        CHECK(value.text() == "damaged, or not constructed");
    }
    SECTION("a circle")
    {
        // Into its middle, its beginning, and a node that leads to itself.
        for (auto const back: { 2, 0, 4 })
        {
            auto lists = Lists { "" };
            lists.fill(5);
            lists.put(Lists::nodeAt(4), { Lists::nodeAt(static_cast<uint64_t>(back)) });
            auto const value = lists.at(lists.list, Header);
            CHECK(pageText(value) == "[0] = 0, [1] = 1, [2] = 2, [3] = 3, [4] = 4 (Cycle)");
            CHECK(value.text() == "size 5 or more");
        }
    }
}

TEST_CASE("Formatter.pagesGoOnWhereTheLastOneEnded", "[symbols]")
{
    auto lists = Lists { R"(, "size": "size")" };
    constexpr auto Count = uint64_t { 3000 };
    lists.fill(Count);
    auto const value = lists.at(lists.list, Header);
    auto& guest = lists.guest();
    auto const cost = [&](uint64_t first) {
        guest.bytesRead = 0;
        auto const page = value.children(first, 100);
        CHECK(page.values.front().text() == std::to_string(first));
        return guest.bytesRead;
    };
    auto const beginning = cost(0);
    auto next = uint64_t { 100 };
    while (next < Count)
    {
        CHECK(cost(next) < 2 * beginning);
        next += 100;
    }
    // The same page again, and one behind another that was seen.
    CHECK(cost(2900) < 2 * beginning);
    CHECK(cost(2850) < 3 * beginning);

    // The guest has changed: node 2899, which the next page is reached by, leads elsewhere.
    lists.put(Lists::nodeAt(2899), { Lists::nodeAt(2950) });
    CHECK(pageText(value, 2900, 1) == "[2900] = 2950 (PageFull)");
    // Now all of it is another list.
    lists.put(Header, { Lists::nodeAt(10), 0, Count - 10 });
    CHECK(pageText(value, 5, 1) == "[5] = 15 (PageFull)");
}

TEST_CASE("Formatter.aWalkThatTakesTooManyStepsGoesOnWithTheNextCall", "[symbols]")
{
    auto lists = Lists { "" };
    lists.fill(100);
    auto const node = lists.stopped->at(lists.list, Header)->objectAt("Node<int>", 0);
    REQUIRE(node != nullptr);
    auto const nodes = detail::ListNodes { { .first = Lists::nodeAt(0) },
                                           detail::Link { node->member("next"), 0 },
                                           std::nullopt };
    auto cursors = detail::Cursors {};
    auto const page = [&] {
        return detail::pageOf(nodes, std::nullopt, 50, 10, cursors, 20);
    };
    CHECK(page().end == WalkEnd::StepLimit);
    CHECK(page().nodes.empty());
    auto const third = page();
    CHECK(third.nodes.size() == 10);
    CHECK(third.nodes.front() == Lists::nodeAt(50));
    CHECK(third.end == WalkEnd::PageFull);
    CHECK(detail::pageOf(nodes, std::nullopt, 0, 0, cursors).end == WalkEnd::PageFull);
}

TEST_CASE("Formatter.tree", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const entry = layouts.structure("Entry", 8, { { "key", integer, 0 }, { "mapped", integer, 4 } });
    auto const node = layouts.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 20) });
    auto const links =
        std::array { layouts.link("left", 0), layouts.link("right", 4), layouts.link("parent", 8) };
    layouts.made.member("entry", entry, 12);
    layouts.made.end();
    auto const pointer = layouts.pointerTo(node);
    for (auto const link: links)
        layouts.made.retarget(link, pointer);
    auto const checked = layouts.structure("Checked", 8, { { "root", pointer, 0 }, { "size", integer, 4 } });
    auto const plain = layouts.structure("Plain", 8, { { "root", pointer, 0 }, { "size", integer, 4 } });
    layouts.open(R"(
        { "type": "Checked", "variants": [ { "tree": {
            "root": "root", "left": "left", "right": "right", "node": "Node", "value": "entry",
            "key": "key", "mapped": "mapped", "size": "size", "parent": "parent", "header": "root" } } ] },
        { "type": "Plain", "variants": [ { "tree": {
            "root": "root", "left": "left", "right": "right", "node": "Node", "value": "entry.key" } } ] })");
    constexpr auto Tree = uint64_t { 0x100 };
    auto const nodeAt = [](uint64_t index) {
        return 0x1000 + (32 * index);
    };
    // A balanced tree of 127 nodes in the order of their addresses, node N having the key N and the value 2N.
    auto const build = [&](auto const& self, uint64_t first, uint64_t last, uint64_t parent) -> uint64_t {
        if (first == last)
            return 0;
        auto const middle = first + ((last - first) / 2);
        layouts.put(nodeAt(middle),
                    { self(self, first, middle, nodeAt(middle)),
                      self(self, middle + 1, last, nodeAt(middle)),
                      parent,
                      middle,
                      2 * middle });
        return nodeAt(middle);
    };
    layouts.put(Tree, { build(build, 0, 127, Tree), 127 });
    auto const value = layouts.at(checked, Tree);
    auto const bare = layouts.at(plain, Tree);

    SECTION("in order, in pages")
    {
        CHECK(value.text() == "size 127");
        CHECK(value.childCount() == 127);
        CHECK(pageText(value, 0, 3) == "[0] = 0, [1] = 2, [2] = 4 (PageFull)");
        for (auto const first: std::views::iota(uint64_t { 0 }, uint64_t { 126 }))
            CHECK(pageText(value, first, 1) == std::format("[{}] = {} (PageFull)", first, 2 * first));
        CHECK(pageText(value, 124, 9) == "[124] = 248, [125] = 250, [126] = 252");
        CHECK(pageText(bare, 125, 9) == "[125] = 125, [126] = 126");
        CHECK(bare.childCount() == std::nullopt);
    }
    SECTION("it has changed since the last page")
    {
        CHECK(pageText(value, 40, 1) == "[40] = 80 (PageFull)");
        layouts.put(nodeAt(63), { build(build, 0, 31, nodeAt(63)) });
        layouts.put(Tree + 4, { 95 });
        CHECK(pageText(value, 40, 1) == "[72] = 144 (PageFull)");
    }
    SECTION("damaged links")
    {
        layouts.put(nodeAt(1) + 8, { 0 });
        CHECK(value.text() == "damaged, or not constructed");
        CHECK(pageText(bare, 0, 1) == "[0] = 0 (PageFull)");
        layouts.put(nodeAt(1) + 8, { nodeAt(3) });
        layouts.put(nodeAt(4) + 8, { nodeAt(3) });
        CHECK(pageText(value) == "[0] = 0, [1] = 2, [2] = 4, [3] = 6 (Damaged)");
        layouts.put(nodeAt(3) + 4, { 0xcdcd'cdcd });
        CHECK(pageText(bare) == "[0] = 0, [1] = 1, [2] = 2, [3] = 3 (OutsideMemory)");
        layouts.put(nodeAt(3) + 4, { nodeAt(3) });
        CHECK(value.children(0, 100).end == WalkEnd::Cycle);
        CHECK(pageText(bare) == "[0] = 0, [1] = 1, [2] = 2, [3] = 3 (Cycle)");
    }
    SECTION("a size of nothing")
    {
        layouts.put(Tree, { 0, 0 });
        CHECK(value.text() == "size 0");
        CHECK(pageText(value).empty());
        layouts.put(Tree, { 0, 1 });
        CHECK(value.text() == "damaged, or not constructed");
    }
}

TEST_CASE("Formatter.segments", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const table = layouts.pointerTo(layouts.pointerTo(integer));
    auto const queue = layouts.structure(
        "Queue",
        16,
        { { "map", table, 0 }, { "end", table, 4 }, { "start", integer, 8 }, { "size", integer, 12 } });
    layouts.open(R"({ "type": "Queue", "variants": [ { "segments": {
        "blocks": "map", "end": "end", "start": "start", "size": "size", "blockBytes": 16 } } ] })");
    auto const value = layouts.at(queue, 0x100);
    layouts.put(0x200, { 0x1000, 0x1010 });
    layouts.put(0x1000, { 0, 0, 0, 1, 2, 3 });
    layouts.put(0x100, { 0x200, 0x208, 3, 3 });
    CHECK(value.text() == "size 3");
    CHECK(value.childCount() == 3);
    CHECK(pageText(value) == "[0] = 1, [1] = 2, [2] = 3");
    CHECK(pageText(value, 1, 1) == "[1] = 2 (PageFull)");

    auto const damaged = std::vector<std::vector<uint64_t>> {
        { 0x200, 0x208, 3, 6 },           // more than two blocks hold
        { 0x200, 0x208, 0xffff'ffff, 1 }, // a negative start
        { 0x200, 0x1f8, 3, 3 },           // an end before the beginning
        { 0, 0, 0, 1 },                   // no blocks
        { 0xcdcd'cdcd, 0xcdcd'cdd5, 0, 1 },
    };
    for (auto const& words: damaged)
    {
        layouts.put(0x100, words);
        CHECK(value.text() == "damaged, or not constructed");
    }
    layouts.put(0x100, { 0, 0, 0, 0 });
    CHECK(value.text() == "size 0");
    // Blocks closer to each other than the rule says they are long.
    layouts.put(0x100, { 0x200, 0x208, 3, 3 });
    layouts.put(0x200, { 0x1000, 0x1008 });
    CHECK(value.text() == "damaged, or not constructed");
    layouts.put(0x200, { 0x1000, 0 });
    CHECK(value.text() == "damaged, or not constructed");
}

TEST_CASE("Formatter.eachGuardOfSegments", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const wide = layouts.made.add(Tag::StructureType, { named("Wide"), number(At::ByteSize, 128) });
    auto const queueOf = [&](std::string_view name, uint32_t element) {
        auto const table = layouts.pointerTo(layouts.pointerTo(element));
        return layouts.structure(
            name,
            16,
            { { "map", table, 0 }, { "end", table, 4 }, { "start", integer, 8 }, { "size", integer, 12 } });
    };
    auto const queue = queueOf("Queue", integer);
    auto const wideQueue = queueOf("WideQueue", wide);
    layouts.open(R"({ "type": ["Queue", "WideQueue"], "variants": [ { "segments": {
        "blocks": "map", "end": "end", "start": "start", "size": "size", "blockBytes": 16, "blockLeast": 4 } } ] })");
    constexpr auto Damaged = std::string_view { "damaged, or not constructed" };
    // Every pointer behind the table leads to a block, too: only the table's end tells that they are none.
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 100 }))
        layouts.put(0x200 + (4 * index), { 0x1000 + (0x10 * index) });
    layouts.put(0x100, { 0x200, 0x208, 0, 8 });
    CHECK(layouts.at(queue, 0x100).text() == "size 8");
    layouts.put(0x100, { 0x200, 0x208, 1, 8 });
    CHECK(layouts.at(queue, 0x100).text() == Damaged);
    // The 40th block is too close to the one before.
    layouts.put(0x100, { 0x200, 0x200 + 400, 0, 200 });
    CHECK(layouts.at(queue, 0x100).text() == "size 200");
    layouts.put(0x200 + (4 * 39), { 0x1000 + (0x10 * 38) + 8 });
    CHECK(layouts.at(queue, 0x100).text() == Damaged);
    // Elements larger than the bytes of a block: it has the least number of them.
    layouts.put(0x200, { 0x1000, 0x2000 });
    layouts.put(0x100, { 0x200, 0x208, 3, 2 });
    auto const page = layouts.at(wideQueue, 0x100).children(0, 9);
    REQUIRE(page.values.size() == 2);
    CHECK(layouts.at(wideQueue, 0x100).text() == "size 2");
    layouts.put(0x200, { 0x1000, 0x1000 + (3 * 128) });
    CHECK(layouts.at(wideQueue, 0x100).text() == Damaged);
}

TEST_CASE("Formatter.aStartAndASizeWhoseSumHasMoreThan64Bits", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const large = layouts.made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const table = layouts.pointerTo(layouts.pointerTo(integer));
    auto const queue = layouts.structure(
        "Queue",
        24,
        { { "map", table, 0 }, { "end", table, 4 }, { "start", large, 8 }, { "size", large, 16 } });
    layouts.open(R"({ "type": "Queue", "variants": [ { "segments": {
        "blocks": "map", "end": "end", "start": "start", "size": "size", "blockBytes": 16 } } ] })");
    layouts.put(0x200, { 0x1000, 0x2000 });
    layouts.put(0x100, { 0x200, 0x208, 3, 0, 2, 0 });
    auto const value = layouts.at(queue, 0x100);
    CHECK(value.text() == "size 2");
    // The last place would be the first one again.
    layouts.guest().put(0x110, ~uint64_t { 0 } - 1, 8);
    CHECK(value.text() == "damaged, or not constructed");
}

TEST_CASE("Formatter.whatAConditionAsksOfTheProgram", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const box = layouts.structure("Box<int>", 4, { { "x", integer, 0 } });
    auto const other = layouts.structure("Box<char>", 4, { { "x", integer, 0 } });
    layouts.made.add(Tag::StructureType, { named("Iterator<int, 0>"), flag(At::Declaration) });
    for (auto const index: std::views::iota(1, 300))
        layouts.made.add(Tag::StructureType,
                         { named(std::format("Iterator<char, {}>", index)), flag(At::Declaration) });
    layouts.open(R"({ "type": "Box<*>", "variants": [
        { "when": ["exists Iterator<$1, 0>", "true == 1", "false != true"], "choice": { "text": "new" } } ] })");
    // The names of all instances are looked at once.
    auto const costOf = [&] {
        auto const before = layouts.stopped->info.counters()[dwarf::SectionId::Info];
        CHECK(layouts.at(box, 0x100).text() == "new");
        return layouts.stopped->info.counters()[dwarf::SectionId::Info] - before;
    };
    auto const first = costOf();
    CHECK(costOf() < first / 10);
    CHECK(layouts.at(other, 0x100).text() == "{\u2026}");
}

TEST_CASE("Formatter.containersOfOneName", "[symbols]")
{
    // Two functions have a type `Local` each, and a list of theirs.
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const integer = made.integer();
    auto const letter = made.base("char", Encoding::SignedChar, 1);
    auto const listOf = [&](uint32_t member) {
        auto const local = layouts.structure("Local", 4, { { "x", member, 0 } });
        auto const node = made.begin(Tag::StructureType, { named("Node<Local>"), number(At::ByteSize, 8) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(local) });
        auto const next = layouts.link("next", 0);
        made.member("value", local, 4);
        made.end();
        made.retarget(next, layouts.pointerTo(node));
        auto const list = made.begin(Tag::StructureType, { named("List<Local>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(local) });
        // As with libc++, the pointer does not tell the type of the nodes' values.
        made.member("first", layouts.pointerTo(integer), 0);
        made.end();
        return list;
    };
    auto const first = listOf(integer);
    auto const second = listOf(letter);
    layouts.open(R"({ "type": "List<*>", "variants": [ { "list": { "first": "first", "next": "next",
        "node": "Node<$1>", "value": "value" } } ] })");
    layouts.put(0x100, { 0x200 });
    layouts.put(0x200, { 0, 65 });
    auto const elementOf = [&](uint32_t list) {
        auto const page = layouts.at(list, 0x100).children(0, 1);
        REQUIRE(page.values.size() == 1);
        return shown(page.values.front());
    };
    CHECK(elementOf(first) == "{ x = 65 }");
    CHECK(elementOf(second) == "{ x = 65 'A' }");
}

TEST_CASE("Formatter.changingValues", "[symbols]")
{
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const integer = made.integer();
    auto const pointer = layouts.pointerTo(integer);
    auto const maybe = layouts.structure("Maybe", 4, { { "value", integer, 0 } });
    auto const worded = layouts.structure("Worded", 4, { { "value", integer, 0 } });
    auto const handle = layouts.structure("Handle", 4, { { "to", pointer, 0 } });
    auto const shownPointer = layouts.structure("Shown", 4, { { "to", pointer, 0 } });
    auto const entry = layouts.structure("Entry", 8, { { "key", integer, 0 }, { "mapped", integer, 4 } });
    auto const array = made.array(entry, { 2 });
    auto const ordered = layouts.structure("Ordered", 16, { { "all", array, 0 } });
    auto const pointers = layouts.structure("Pointers", 4, { { "all", made.array(pointer, { 1 }), 0 } });
    layouts.open(R"(
        { "type": "Maybe", "variants": [ { "choice": { "value": "value" } } ] },
        { "type": "Worded", "variants": [ { "summary": "is {value}", "choice": { "value": "value" } } ] },
        { "type": "Handle", "variants": [ { "choice": { "pointer": "to" } } ] },
        { "type": "Shown", "variants": [ { "adapter": { "member": "to" } } ] },
        { "type": ["Ordered", "Pointers"], "variants": [ { "readOnly": true, "items": { "array": "all" } } ] })");
    layouts.put(0x100, { 1, 2, 3, 4 });
    layouts.put(0x200, { 0x100 });

    CHECK(layouts.at(maybe, 0x100).write("7").has_value());
    CHECK(layouts.at(maybe, 0x100).text() == "7");
    CHECK(layouts.at(handle, 0x200).write("8").has_value());
    CHECK(layouts.at(handle, 0x200).text() == "8");
    CHECK(layouts.guest().get(0x200, 4) == 0x100);
    // The text is not the value's own, or the value is a pointer that is only shown.
    CHECK_FALSE(layouts.at(worded, 0x100).write("9").has_value());
    CHECK_FALSE(layouts.at(shownPointer, 0x200).write("9").has_value());

    // Neither the elements nor what is in them; but what a pointer leads to is another matter.
    auto const element = layouts.at(ordered, 0x100).children(0, 1).values.at(0);
    auto const refused = element.children(0, 1).values.at(0).write("9");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == SymbolErrorCode::NotWritable);
    CHECK_FALSE(refused.error().detail.empty());
    auto const one = layouts.at(pointers, 0x200).children(0, 1).values.at(0);
    CHECK_FALSE(one.write("0").has_value());
    CHECK(one.children(0, 1).values.at(0).write("9").has_value());
    CHECK(layouts.guest().get(0x100, 4) == 9);
}

TEST_CASE("Formatter.explanations", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const pointer = layouts.pointerTo(integer);
    auto const inner = layouts.structure("Inner", 4, { { "x", integer, 0 } });
    auto const box =
        layouts.structure("Box", 12, { { "tag", integer, 0 }, { "in", inner, 4 }, { "to", pointer, 8 } });
    auto const other = layouts.structure("Other", 4, { { "x", integer, 0 } });
    auto const bare = layouts.structure("Bare", 4, { { "x", integer, 0 } });
    layouts.open(R"(
        { "type": "Box", "variants": [
            { "when": "tag == Text", "choice": { "text": "a" } },
            { "when": "tag == 2", "choice": { "text": "b" } },
            { "items": { "data": "to", "size": "in.y" } },
            { "items": { "data": "to", "size": "in" } },
            { "list": { "first": "to", "next": "n", "node": "Node", "value": "v" } },
            { "summary": "{absent}", "choice": { "text": "c" } },
            { "when": "tag < 3", "valid": "tag != 0", "choice": { "text": "d" } },
            { "items": { "data": "to", "size": "tag" } },
            { "choice": { "text": "e" } } ] },
        { "type": "Bare", "variants": [] })");
    auto const lines = [&](uint32_t type) {
        auto result = std::vector<std::string> {};
        for (auto const line: std::views::split(layouts.at(type, 0x100).explanation(), '\n'))
            result.emplace_back(std::string_view { line });
        return result;
    };
    layouts.put(0x100, { 1, 5, 0x200 });
    auto const found = lines(box);
    REQUIRE(found.size() == 8);
    CHECK(found[0] == "the type `Box` has a rule: line 2 of file 1 of the user");
    CHECK(found[1] == "variant in line 3: `tag == Text` cannot be told: there is no member `Text`");
    CHECK(found[2] == "variant in line 4: `tag == 2` does not hold");
    CHECK(found[3] == "variant in line 5: `in` has no member `y`");
    CHECK(found[4] == "variant in line 6: a member is not of the type that the rule needs");
    CHECK(found[5].contains("there is no type `Node`"));
    CHECK(found[6] == "variant in line 8: the summary: there is no member `absent`");
    CHECK(found[7] == "variant in line 9: it fits and is shown");
    layouts.put(0x100, { 0 });
    CHECK(lines(box).back() == "variant in line 9: `tag != 0` does not hold");
    layouts.put(0x100, { 9, 0, 0 });
    CHECK(lines(box).back().contains("cannot be right"));

    CHECK(lines(other) == std::vector<std::string> { "there is no rule for the type `Other`" });
    CHECK(lines(bare).back().contains("no variants"));
    CHECK(lines(pointer).front().contains("a pointer is shown as such"));
    CHECK(layouts.at(box, 0x100).raw().explanation().contains("as the language has it"));
    CHECK(layouts.at(box, 0xffff'fff0).explanation().contains("cannot be read"));
    CHECK(Value { layouts.stopped->at(box, 0x100) }.explanation().empty());
}

TEST_CASE("Formatter.explanationsOfNodes", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const entry = layouts.structure("Entry", 8, { { "key", integer, 0 }, { "mapped", integer, 4 } });
    auto const node = layouts.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 16) });
    auto const next = layouts.link("next", 0);
    auto const back = layouts.link("back", 4);
    layouts.made.member("entry", entry, 8);
    layouts.made.end();
    auto const pointer = layouts.pointerTo(node);
    layouts.made.retarget(next, pointer);
    layouts.made.retarget(back, pointer);
    auto const box = layouts.structure("Box", 4, { { "head", pointer, 0 } });
    layouts.open("");
    layouts.put(0x100, { 0x200 });
    auto const reasonFor = [&](std::string_view kind) {
        auto const rule = std::format(R"({{ "type": "Box", "variants": [ {{ {} }} ] }})", kind);
        layouts.formats =
            std::make_shared<detail::FormatContext>(Formatters { .user = { Layouts::rulesOf(rule) } });
        return layouts.at(box, 0x100).explanation();
    };
    struct Row
    {
        std::string_view kind;
        std::string_view reason;
    };
    auto const rows = std::to_array<Row>({
        { R"("list": { "first": "head", "next": "nxt", "node": "Node", "value": "entry" })",
          "in the nodes, `Node`: there is no member `nxt`" },
        { R"("list": { "first": "head", "next": "entry", "node": "Node", "value": "entry" })",
          "in the nodes, `Node`: `entry` is no pointer" },
        { R"("list": { "first": "head", "next": "next", "previous": "bak", "node": "Node", "value": "entry" })",
          "there is no member `bak`" },
        { R"("list": { "first": "head", "next": "next", "node": "Node", "value": "entry.val" })",
          "in the nodes, `Node`: `entry` has no member `val`" },
        { R"("list": { "first": "head", "next": "next", "node": "Node", "value": "entry", "key": "kye",
             "mapped": "mapped" })",
          "in the elements, `Entry`: there is no member `kye`" },
        { R"("tree": { "root": "head", "left": "next", "right": "rigth", "node": "Node", "value": "entry" })",
          "there is no member `rigth`" },
        { R"("tree": { "root": "head", "left": "next", "right": "back", "parent": "up", "node": "Node",
             "value": "entry" })",
          "there is no member `up`" },
        { R"("tree": { "root": "head", "left": "next", "right": "back", "node": "Nod", "value": "entry" })",
          "there is no type `Nod`" },
        { R"("list": { "first": "head", "next": "next", "node": "Node", "value": "entry", "key": "key",
             "mapped": "mapped" })",
          "it fits and is shown" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.kind);
        CHECK(reasonFor(row.kind).contains(row.reason));
    }
}

TEST_CASE("Formatter.theTextOfASummaryIsBounded", "[symbols]")
{
    auto lists = Lists { "" };
    lists.fill(1000);
    auto summary = std::string {};
    for ([[maybe_unused]] auto const step: std::views::iota(0, 60))
        summary += "{size}{$1}";
    // The walk for the size is made once.
    auto const rule = [](std::string_view text) {
        return Layouts::rulesOf(std::format(
            R"({{ "type": "List<*>", "variants": [ {{ "summary": "{}", "list": {{ "first": "ends",
                 "next": "next", "node": "Node<$1>", "value": "value" }} }} ] }})",
            text));
    };
    auto const costOf = [&](std::string_view text) {
        lists.formats = std::make_shared<detail::FormatContext>(Formatters { .user = { rule(text) } });
        lists.guest().bytesRead = 0;
        CHECK_FALSE(lists.at(lists.list, Header).text().empty());
        return lists.guest().bytesRead;
    };
    CHECK(costOf("{size}{size}{size}{size}") < costOf("{size}") + 100);
    lists.formats = std::make_shared<detail::FormatContext>(
        Formatters { .user = { rule(std::string(5000, 'x') + "\u00e9") } });
    auto const text = lists.at(lists.list, Header).text();
    CHECK(text.size() < 1100);
    CHECK(text.ends_with("\u2026"));
}

TEST_CASE("Formatter.aLongSummaryAndDeepValuesAreCut", "[symbols]")
{
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const integer = made.integer();
    // Level N holds level N - 1.
    auto type = layouts.structure("Level<0>", 4, { { "in", integer, 0 } });
    for (auto const level: std::views::iota(1, 12))
        type = layouts.structure(std::format("Level<{}>", level), 4, { { "in", type, 0 } });
    auto const wide = layouts.structure("Wide", 4, { { "x", integer, 0 } });
    auto summary = std::string {};
    for ([[maybe_unused]] auto const step: std::views::iota(0, 30))
        summary += std::string(100, 'x') + "{x}";
    auto const levels = std::string { R"rules({ "type": "Level<*>", "summary": "{$1}({in})",
        "variants": [ { "choice": { "value": "in" } } ] })rules" };
    layouts.open(std::format(
        R"({}, {{ "type": "Wide", "summary": "{}", "variants": [ {{ "choice": {{ "value": "x" }} }} ] }})",
        levels,
        summary));
    CHECK(layouts.at(type, 0x100).text() == "11(10(9(8(7(6(5(4(\u2026))))))))");
    auto const text = layouts.at(wide, 0x100).text();
    CHECK(text.size() < 1200);
    CHECK(text.ends_with("\u2026"));
}

TEST_CASE("Formatter.positionsOfPagesAreGivenUpWhenTheContainerChanges", "[symbols]")
{
    // An insertion at the front moves all: every kept position is still linked, but has another number.
    auto lists = Lists { R"(, "size": "size")" };
    lists.fill(300);
    auto const value = lists.at(lists.list, Header);
    CHECK(pageText(value, 200, 1) == "[200] = 200 (PageFull)");
    constexpr auto Added = uint64_t { 0x200 };
    lists.put(Added, { Lists::nodeAt(0), 0, 999 });
    lists.put(Header, { Added, 0, 301 });
    CHECK(pageText(value, 200, 1) == "[200] = 199 (PageFull)");
    CHECK(pageText(value, 0, 1) == "[0] = 999 (PageFull)");
}

TEST_CASE("Formatter.aTreeThatIsTooDeep", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const node = layouts.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 12) });
    auto const left = layouts.link("left", 0);
    auto const right = layouts.link("right", 4);
    layouts.made.member("value", integer, 8);
    layouts.made.end();
    auto const pointer = layouts.pointerTo(node);
    layouts.made.retarget(left, pointer);
    layouts.made.retarget(right, pointer);
    auto const tree = layouts.structure("Tree", 4, { { "root", pointer, 0 } });
    layouts.open(R"({ "type": "Tree", "variants": [ { "tree": { "root": "root", "left": "left",
        "right": "right", "node": "Node", "value": "value" } } ] })");
    layouts.put(0x100, { 0x1000 });
    // Each node to the right of the one before: all are given up to the depth that no balanced tree has.
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 200 }))
        layouts.put(0x1000 + (16 * index), { 0, 0x1000 + (16 * (index + 1)), index });
    auto const value = layouts.at(tree, 0x100);
    CHECK(value.children(0, 100).values.size() == 100);
    auto const page = value.children(100, 100);
    CHECK(page.values.size() == 28);
    CHECK(page.end == WalkEnd::Cycle);
}

TEST_CASE("Formatter.fieldsAndAdapters", "[symbols]")
{
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const integer = made.integer();
    auto const couple = layouts.structure("Couple", 8, { { "a", integer, 0 }, { "b", integer, 4 } });
    auto const first = layouts.structure("Leaf<0>", 4, { { "value", integer, 0 } });
    auto const second = layouts.structure("Leaf<1>", 1, {});
    auto const base = made.begin(Tag::StructureType, { named("Leaves"), number(At::ByteSize, 8) });
    made.add(Tag::Inheritance, { ofType(first), number(At::DataMemberLocation, 0) });
    made.add(Tag::Inheritance, { ofType(second), number(At::DataMemberLocation, 4) });
    made.end();
    auto const tuple = layouts.structure("Row", 8, { { "leaves", base, 0 } });
    auto const empty = layouts.structure("Empty", 1, {});
    auto const emptyLeaf = made.begin(Tag::StructureType, { named("Leaf<2>"), number(At::ByteSize, 1) });
    made.add(Tag::Inheritance, { ofType(empty), number(At::DataMemberLocation, 0) });
    made.end();
    auto const emptyLeaves = made.begin(Tag::StructureType, { named("Leaves2"), number(At::ByteSize, 1) });
    made.add(Tag::Inheritance, { ofType(emptyLeaf), number(At::DataMemberLocation, 0) });
    made.end();
    auto const emptyRow = layouts.structure("Row", 1, { { "leaves", emptyLeaves, 0 } });
    auto const wrapper = layouts.structure("Wrapper", 8, { { "inner", couple, 0 } });
    auto const holder = layouts.structure("Holder", 4, { { "to", layouts.pointerTo(couple), 0 } });
    layouts.open(R"(
        { "type": "Couple", "variants": [ { "fields": { "members": [
            { "name": "one", "path": "a" }, { "name": "two", "path": "b" } ] } } ] },
        { "type": "Row", "variants": [ { "fields": { "basesOf": "leaves", "value": "value" } } ] },
        { "type": "Holder", "summary": "{to.a} to {to.b} of {size}, {*to}",
          "variants": [ { "fields": { "members": [ { "name": "end", "path": "to.b" } ] } } ] },
        { "type": "Wrapper", "variants": [ { "adapter": { "member": "inner" } } ] })");
    layouts.put(0x100, { 4, 5 });
    layouts.put(0x200, { 0x100 });
    CHECK(layouts.at(couple, 0x100).text() == "(4, 5)");
    CHECK(pageText(layouts.at(couple, 0x100)) == "one = 4, two = 5");
    CHECK(pageText(layouts.at(couple, 0x100), 1, 1) == "two = 5");
    CHECK(layouts.at(tuple, 0x100).text() == "(4, {})");
    CHECK(pageText(layouts.at(tuple, 0x100)) == "[0] = 4, [1] = {}");
    // One of a class with nothing in it: the class is the base's own base.
    layouts.put(0x100, { 4, 5 });
    CHECK(layouts.at(emptyRow, 0x100).children(0, 9).values.at(0).typeName() == "Empty");
    CHECK(layouts.at(wrapper, 0x100).text() == "(4, 5)");
    CHECK(layouts.at(wrapper, 0x100).childCount() == 2);
    CHECK(pageText(layouts.at(wrapper, 0x100)) == "one = 4, two = 5");
    CHECK(layouts.at(wrapper, 0x100).typeName() == "Wrapper");
    CHECK(layouts.at(holder, 0x200).text() == "4 to 5 of 1, (4, 5)");
    // A path through a pointer that leads nowhere.
    layouts.put(0x200, { 0 });
    CHECK(layouts.at(holder, 0x200).text() == "damaged, or not constructed");
    // What cannot be read at all says so itself.
    CHECK(layouts.at(couple, 0xffff'fff0).text() == "outside of the memory");
    CHECK(detail::formatted(layouts.formats, layouts.stopped->value(couple, {})).text() == "not available");
}

TEST_CASE("Formatter.choice", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const letter = layouts.made.base("char", Encoding::SignedChar, 1);
    auto const maybe = layouts.structure("Maybe", 8, { { "has", integer, 0 }, { "value", integer, 4 } });
    // Alternatives in unions, one in the other.
    auto const none = layouts.structure("Union<2>", 4, {});
    auto const inner = layouts.structure("Union<1>", 4, { { "head", letter, 0 }, { "tail", none, 0 } });
    auto const outer = layouts.structure("Union<0>", 4, { { "head", integer, 0 }, { "tail", inner, 0 } });
    auto const either = layouts.structure("Either", 8, { { "index", integer, 0 }, { "data", outer, 4 } });
    auto const handle = layouts.structure("Handle", 4, { { "to", layouts.pointerTo(maybe), 0 } });
    layouts.open(R"(
        { "type": "Maybe", "variants": [
            { "when": "has == 0", "choice": { "text": "empty" } },
            { "valid": "has == 1", "choice": { "value": "value" } } ] },
        { "type": "Either", "variants": [
            { "choice": { "index": "index", "first": "data", "next": "tail", "value": "head" } } ] },
        { "type": "Handle", "variants": [ { "choice": { "pointer": "to" } } ] })");
    layouts.put(0x200, { 0x100 });
    auto const optional = layouts.at(maybe, 0x100);
    layouts.put(0x100, { 1, 42 });
    CHECK(optional.text() == "42");
    CHECK(layouts.at(handle, 0x200).text() == "42");
    layouts.put(0x100, { 0, 42 });
    CHECK(optional.text() == "empty");
    CHECK(optional.childCount() == 0);
    CHECK(pageText(optional).empty());
    CHECK(layouts.at(handle, 0x200).text() == "empty");
    layouts.put(0x100, { 0xcd, 42 });
    CHECK(optional.text() == "damaged, or not constructed");
    layouts.put(0x200, { 0 });
    CHECK(layouts.at(handle, 0x200).text() == "null");
    layouts.put(0x200, { 0xcdcd'cdcd });
    CHECK(layouts.at(handle, 0x200).text() == "outside of the memory");

    auto const variant = layouts.at(either, 0x100);
    layouts.put(0x100, { 0, 65 });
    CHECK(variant.text() == "65");
    layouts.put(0x100, { 1, 65 });
    CHECK(variant.text() == "65 'A'");
    for (auto const index: { 2, 3, 300, -1 })
    {
        layouts.put(0x100, { static_cast<uint64_t>(index) });
        CHECK(variant.text() == "damaged, or not constructed");
    }
}

TEST_CASE("Formatter.whichRuleAndWhichVariant", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const vector = layouts.structure("std::vector<int, A>", 8, { { "begin", integer, 0 } });
    auto const mine = layouts.structure("Mine", 8, { { "a", integer, 0 } });
    auto const pair =
        layouts.structure("std::pair<int, int>", 8, { { "first", integer, 0 }, { "second", integer, 4 } });
    auto const word = [](std::string_view type, std::string_view text) {
        return std::format(
            R"({{ "type": "{}", "variants": [ {{ "choice": {{ "text": "{}" }} }} ] }})", type, text);
    };
    layouts.open(R"(
        { "type": "Mine", "variants": [
            { "choice": { "value": "b" } },
            { "when": "b == 1", "choice": { "text": "b" } },
            { "valid": "b == 1", "choice": { "text": "b" } },
            { "summary": "{b}", "choice": { "text": "b" } },
            { "when": "a is long", "choice": { "text": "long" } },
            { "when": "a is int", "choice": { "text": "int" } } ] })");
    // The first variant whose members exist.
    CHECK(layouts.at(mine, 0x100).text() == "int");
    // A built-in rule for a type of that name with other members.
    CHECK(layouts.at(vector, 0x100).text() == "{\u2026}");
    CHECK(pageText(layouts.at(vector, 0x100)) == "begin = 0");
    CHECK(layouts.at(pair, 0x100).text() == "(0, 0)");

    // The source counts before the exactness.
    auto const with = [&](Formatters formatters) {
        return detail::formatted(std::make_shared<detail::FormatContext>(std::move(formatters)),
                                 layouts.stopped->at(pair, 0x100))
            .text();
    };
    auto const vague = Layouts::rulesOf(word("std::pair<**>", "user"));
    auto const later = Layouts::rulesOf(word("std::pair<**>", "later"));
    auto const exact = Layouts::rulesOf(word("std::pair<int, int>", "embedder"));
    CHECK(with({}) == "(0, 0)");
    CHECK(with({ .builtIn = BuiltInRules::Ignored }) == "{\u2026}");
    CHECK(with({ .embedder = { exact }, .builtIn = BuiltInRules::Ignored }) == "embedder");
    CHECK(with({ .embedder = { exact } }) == "embedder");
    CHECK(with({ .user = { vague }, .embedder = { exact } }) == "user");
    CHECK(with({ .user = { vague, later }, .embedder = { exact } }) == "later");
    // A rule without variants hides those of the sources behind it.
    CHECK(with({ .user = { Layouts::rulesOf(R"({ "type": "std::pair<*, *>", "variants": [] })") } })
          == "{\u2026}");
    // One file is wrong; the others are used without it.
    CHECK_FALSE(FormatterRules::read("{").has_value());
    CHECK(with({ .embedder = { exact } }) == "embedder");
}

TEST_CASE("Formatter.builtInRulesForWhatTheGuestDoesNotHave", "[symbols]")
{
    // Layouts as the headers of libc++ have them. The containers of the guest are tested with it.
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const index = layouts.made.base("unsigned char", Encoding::UnsignedChar, 1);
    auto const flagged = layouts.made.base("bool", Encoding::Boolean, 1);
    auto const pointer = layouts.pointerTo(integer);
    auto const inside = [&](std::string_view name, std::string_view member, uint32_t type) {
        return layouts.structure(name, 16, { { member, type, 0 } });
    };

    auto const ends = layouts.structure(
        "Ends", 12, { { "__begin_", pointer, 0 }, { "__end_", pointer, 4 }, { "__capacity_", pointer, 8 } });
    auto const vector = inside("std::vector<int, A>", "__layout_", ends);

    // The deque of a version with other blocks.
    auto const table = layouts.pointerTo(pointer);
    auto const buffer = layouts.structure(
        "std::__split_buffer<int*, A>", 8, { { "__begin_", table, 0 }, { "__end_", table, 4 } });
    auto const deque = layouts.structure(
        "std::deque<int, A>",
        16,
        { { "__map_", buffer, 0 }, { "__start_", integer, 8 }, { "__size_", integer, 12 } });

    auto const data = inside("Data", "__head", inside("Alternative", "__value", integer));
    auto const variant =
        inside("std::variant<int>",
               "__impl_",
               layouts.structure("Impl", 8, { { "__data", data, 0 }, { "__index", index, 4 } }));

    auto const wideIndex = layouts.made.base("unsigned short", Encoding::Unsigned, 2);
    auto const manifold =
        inside("std::variant<int, char>",
               "__impl_",
               layouts.structure("WideImpl", 8, { { "__data", data, 0 }, { "__index", wideIndex, 4 } }));

    auto const either = inside("Union", "__v", inside("Members", "__unex_", integer));
    auto const expected = inside(
        "std::expected<void, int>",
        "__repr_",
        inside("Padded",
               "__v",
               layouts.structure("Repr", 8, { { "__union_", either, 0 }, { "__has_val_", flagged, 4 } })));

    auto const several = inside("std::unique_ptr<int[], D>", "__ptr_", pointer);
    auto const three = inside("std::shared_ptr<int[3]>", "__ptr_", pointer);
    auto const one = inside("std::shared_ptr<int>", "__ptr_", pointer);
    auto const row = layouts.made.array(integer, { 3 });
    auto const rows = layouts.pointerTo(row);
    auto const twoRows = inside("std::shared_ptr<int[2][3]>", "__ptr_", rows);
    auto const someRows = std::to_array({ inside("std::unique_ptr<int[][3], D>", "__ptr_", rows),
                                          inside("std::shared_ptr<int[][3]>", "__ptr_", rows) });
    auto const toRow = inside("std::shared_ptr<int (*)[3]>", "__ptr_", layouts.pointerTo(rows));
    auto const grid = layouts.pointerTo(layouts.made.array(integer, { 2, 3 }));
    auto const weak = inside("std::weak_ptr<int>", "__ptr_", pointer);
    auto const untyped = inside("std::shared_ptr<void>", "__ptr_", layouts.made.add(Tag::PointerType, {}));
    layouts.open("");

    layouts.put(0x1000, { 1, 2, 3 });
    layouts.put(0x100, { 0x1000, 0x1008, 0x100c });
    CHECK(pageText(layouts.at(vector, 0x100)) == "[0] = 1, [1] = 2");
    layouts.put(0x100, { 0x1000, 0x1008, 0x1004 });
    CHECK(layouts.at(vector, 0x100).text() == "damaged, or not constructed");

    layouts.put(0x200, { 0x1000 });
    layouts.put(0x100, { 0x200, 0x204, 0, 3 });
    CHECK(layouts.at(deque, 0x100).text() == "{\u2026}");

    layouts.put(0x100, { 7, 0 });
    CHECK(layouts.at(variant, 0x100).text() == "7");
    layouts.put(0x100, { 7, 0xff });
    CHECK(layouts.at(variant, 0x100).text() == "valueless");
    // More than 254 alternatives take an index of 16 bits.
    layouts.put(0x100, { 7, 0xffff });
    CHECK(layouts.at(manifold, 0x100).text() == "valueless");
    layouts.put(0x100, { 7, 0 });
    CHECK(layouts.at(manifold, 0x100).text() == "7");

    layouts.put(0x100, { 7, 1 });
    CHECK(layouts.at(expected, 0x100).text() == "void");
    layouts.put(0x100, { 7, 0 });
    CHECK(layouts.at(expected, 0x100).text() == "error 7");
    layouts.put(0x100, { 7, 9 });
    CHECK(layouts.at(expected, 0x100).text() == "damaged, or not constructed");

    // The number of elements is not known, so it does not look like one.
    layouts.put(0x100, { 0x1000 });
    CHECK(layouts.at(several, 0x100).text() == "0x1000");
    CHECK(pageText(layouts.at(several, 0x100)) == "* = 1");
    CHECK(layouts.at(one, 0x100).text() == "1");
    // It is in the name of the type.
    CHECK(layouts.at(three, 0x100).text() == "size 3");
    CHECK(pageText(layouts.at(three, 0x100)) == "[0] = 1, [1] = 2, [2] = 3");
    layouts.put(0x100, { 0 });
    CHECK(layouts.at(three, 0x100).text() == layouts.at(one, 0x100).text());
    CHECK(layouts.at(three, 0x100).childCount() == 0);
    layouts.put(0x100, { 0x1000 });

    // Arrays of arrays: all rows where their count is known, and else what looks like a pointer to one.
    layouts.put(0x2000, { 1, 2, 3, 4, 5, 6 });
    layouts.put(0x100, { 0x2000 });
    auto const both = "[0] = { [0] = 1, [1] = 2, [2] = 3 }, [1] = { [0] = 4, [1] = 5, [2] = 6 }";
    CHECK(layouts.at(twoRows, 0x100).text() == "size 2");
    CHECK(rowsText(layouts.at(twoRows, 0x100)) == both);
    for (auto const type: someRows)
    {
        CHECK(layouts.at(type, 0x100).text() == "0x2000");
        CHECK(rowsText(layouts.at(type, 0x100)) == "* = { [0] = 1, [1] = 2, [2] = 3 }");
    }
    CHECK(layouts.at(grid, 0x100).text() == "0x2000");
    CHECK(rowsText(layouts.at(grid, 0x100).children(0, 1).values.at(0)) == both);
    // One object, which is a pointer to an array.
    layouts.put(0x1800, { 0x2000 });
    layouts.put(0x100, { 0x1800 });
    CHECK(layouts.at(toRow, 0x100).text() == "0x2000");
    layouts.put(0x100, { 0x1000 });

    CHECK(layouts.at(one, 0x100).numberRole() == NumberRole::Held);
    CHECK(layouts.at(one, 0x100).number() == AnyNumber { Address { 0x1000 } });
    layouts.put(0x104, { 0 });
    CHECK(layouts.at(one, 0x104).child("*").detail == "null");
    // Nothing tells what is there, but where it is.
    CHECK(layouts.at(untyped, 0x100).text() == "0x1000");
    CHECK(layouts.at(untyped, 0x100).number() == AnyNumber { Address { 0x1000 } });
    CHECK(layouts.at(untyped, 0x100).write("0").error().code == SymbolErrorCode::NotWritable);
    // What it leads to may be gone, and its memory another object's.
    auto const target = layouts.at(weak, 0x100).children(0, 1).values.at(0);
    CHECK(target.text() == "1");
    CHECK_FALSE(target.write("2").has_value());
}

TEST_CASE("Formatter.sizesBeyondTheLastAddressOf64Bits", "[symbols]")
{
    auto layouts = Layouts {};
    layouts.made = Description { { .addressSize = 8 } };
    auto const letter = layouts.made.base("char", Encoding::SignedChar, 1);
    auto const count = layouts.made.base("unsigned long long", Encoding::Unsigned, 8);
    auto const letters = layouts.pointerTo(letter);
    auto const view = layouts.structure("std::basic_string_view<char, std::char_traits<char>>",
                                        16,
                                        { { "__data_", letters, 0 }, { "__size_", count, 8 } });
    auto const vector = layouts.structure("Letters", 16, { { "data", letters, 0 }, { "size", count, 8 } });
    layouts.open(R"({ "type": "Letters", "variants": [ { "items": { "data": "data", "size": "size" } } ] })");
    layouts.guest().put(0x1000, 0x6968, 8);
    layouts.guest().put(0x100, 0x1000, 8);

    layouts.guest().put(0x108, 2, 8);
    CHECK(layouts.at(view, 0x100).text() == "\"hi\"");
    CHECK(layouts.at(vector, 0x100).text() == "size 2");
    // The last element's address has more than 64 bits, with npos as the size and with a little less.
    for (auto const size: { ~uint64_t { 0 }, ~uint64_t { 0 } - 0xf00 })
    {
        layouts.guest().put(0x108, size, 8);
        CHECK(layouts.at(view, 0x100).text() == "damaged, or not constructed");
        CHECK(layouts.at(vector, 0x100).text() == "damaged, or not constructed");
    }
}

TEST_CASE("Formatter.aRuleForAnotherLayoutShowsTheValueAsItIs", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const real = layouts.made.base("float", Encoding::Float, 4);
    auto const pointer = layouts.pointerTo(integer);
    auto const node = layouts.structure(
        "Node",
        12,
        { { "next", layouts.pointerTo(integer), 0 }, { "value", integer, 4 }, { "back", pointer, 8 } });
    auto const inner = layouts.structure("Inner", 4, { { "x", integer, 0 } });
    auto const nodes = layouts.pointerTo(node);
    auto const other = layouts.structure("Other<A>",
                                         40,
                                         { { "number", integer, 0 },
                                           { "pointer", pointer, 4 },
                                           { "inner", inner, 8 },
                                           { "array", layouts.made.array(integer, { 2 }), 12 },
                                           { "real", real, 20 },
                                           { "nodes", nodes, 24 },
                                           { "table", layouts.pointerTo(pointer), 28 },
                                           { "none", layouts.made.array(integer, { 0 }), 32 } });
    layouts.open("");
    layouts.put(0x100, { 1, 0x200, 3, 4, 5, 0, 0x200, 0x280 });
    layouts.put(0x200, { 0, 7, 0 });
    layouts.put(0x280, { 0x200 });
    auto const valueBy = [&](std::string_view variant) {
        auto const rule = std::format(R"({{ "type": "Other<*>", "variants": [ {} ] }})", variant);
        return detail::formatted(
            std::make_shared<detail::FormatContext>(Formatters { .user = { Layouts::rulesOf(rule) } }),
            layouts.stopped->at(other, 0x100));
    };
    auto const shownBy = [&](std::string_view variant) {
        auto const value = valueBy(variant);
        auto text = value.text();
        // What is told of a variant agrees with what is shown.
        CHECK(value.explanation().contains("it fits and is shown") == text.starts_with("size"));
        return text;
    };
    // One that fits, of most kinds, so that the others fail for the reason meant.
    CHECK(shownBy(R"({ "items": { "data": "pointer", "size": "number" } })") == "size 1");
    CHECK(shownBy(R"({ "items": { "array": "none" } })") == "size 0");
    CHECK(shownBy(R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "value" } })")
          == "size 1");
    CHECK(shownBy(R"({ "tree": { "root": "nodes", "left": "next", "right": "back", "node": "Node",
                                 "value": "value" } })")
          == "size 1");
    CHECK(shownBy(R"({ "segments": { "blocks": "table", "start": 0, "size": 1, "blockBytes": 16 } })")
          == "size 1");

    auto const variants = std::to_array<std::string_view>({
        // Members that are not there, or are something else.
        R"({ "items": { "data": "absent", "size": 1 } })",
        R"({ "items": { "data": "number", "size": 0 } })",
        R"({ "items": { "data": "inner", "size": 1 } })",
        R"({ "items": { "data": "pointer", "size": "absent" } })",
        R"({ "items": { "data": "pointer", "size": "inner" } })",
        R"({ "items": { "data": "pointer", "size": "real" } })",
        R"({ "items": { "data": "pointer", "size": "$1" } })",
        R"({ "items": { "data": "pointer", "end": "number" } })",
        R"({ "items": { "data": "array", "end": "pointer" } })",
        R"({ "items": { "array": "pointer" } })",
        R"({ "items": { "array": "array", "text": "utf8" } })",
        R"({ "items": { "array": "array", "text": "utf32", "textEnd": "zero" } })",
        R"({ "list": { "first": "number", "next": "next", "node": "Node", "value": "value" } })",
        R"({ "list": { "first": "nodes", "next": "value", "node": "Node", "value": "value" } })",
        R"({ "list": { "first": "nodes", "next": "absent", "node": "Node", "value": "value" } })",
        R"({ "list": { "first": "nodes", "next": "next", "node": "Absent", "value": "value" } })",
        R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "absent" } })",
        R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "value", "end": "absent" } })",
        R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "value", "size": "real" } })",
        R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "value",
                       "key": "k", "mapped": "m" } })",
        R"({ "tree": { "root": "inner", "left": "next", "right": "back", "node": "Node", "value": "value" } })",
        R"({ "tree": { "root": "nodes", "left": "next", "right": "back", "node": "Absent", "value": "value" } })",
        R"({ "tree": { "root": "nodes", "left": "value", "right": "back", "node": "Node", "value": "value" } })",
        R"({ "tree": { "root": "nodes", "left": "next", "right": "back", "node": "Node", "value": "value",
                       "parent": "back", "header": "absent" } })",
        R"({ "segments": { "blocks": "pointer", "start": 0, "size": 1, "blockBytes": 16 } })",
        R"({ "segments": { "blocks": "table", "end": "absent", "start": 0, "size": 1, "blockBytes": 16 } })",
        R"({ "segments": { "blocks": "table", "start": "absent", "size": 1, "blockBytes": 16 } })",
        R"({ "fields": { "basesOf": "absent", "value": "x" } })",
        R"({ "choice": { "index": 0, "first": "absent", "next": "x", "value": "x" } })",
        R"({ "choice": { "index": 1, "first": "inner", "next": "absent", "value": "x" } })",
        R"({ "choice": { "pointer": "number" } })",
        R"({ "adapter": { "member": "*number" } })",
        // Conditions that do not hold, or cannot be asked.
        R"({ "when": "number > 1", "choice": { "text": "shown" } })",
        R"({ "when": "number >= 2", "choice": { "text": "shown" } })",
        R"({ "when": "number & 6", "choice": { "text": "shown" } })",
        R"({ "when": "number == absent", "choice": { "text": "shown" } })",
        R"({ "when": "real is int", "choice": { "text": "shown" } })",
    });
    for (auto const variant: variants)
    {
        CAPTURE(variant);
        CHECK(shownBy(variant) == "{\u2026}");
        auto const explanation = valueBy(variant).explanation();
        CHECK(explanation.contains("no variant fits"));
        // Each says something of the variant.
        CHECK_FALSE(explanation.contains(": \n"));
    }

    SECTION("a variant for a member that the program does not keep")
    {
        // The first four bytes are nowhere, the rest is in the memory.
        auto place =
            detail::Place::of({ .pieces = { { .where = dwarf::Unavailable {}, .bitSize = 32 },
                                            { .where = dwarf::InMemory { 0x104 }, .bitSize = 288 } } });
        auto const value = [&](std::string_view variant) {
            auto const rule = std::format(R"({{ "type": "Other<*>", "variants": [ {} ] }})", variant);
            return detail::formatted(std::make_shared<detail::FormatContext>(
                                         Formatters { .user = { Layouts::rulesOf(rule) } }),
                                     layouts.stopped->value(other, place))
                .text();
        };
        CHECK(value(R"({ "items": { "data": "pointer", "size": 1 } })") == "size 1");
        CHECK(value(R"({ "items": { "data": "pointer", "size": "number" } })") == "not available");
        // Neither what a lost pointer leads to nor the elements of a lost array are damaged.
        auto lost = detail::Place::of({ .pieces = { { .where = dwarf::InMemory { 0x100 }, .bitSize = 32 },
                                                    { .where = dwarf::Unavailable {}, .bitSize = 32 },
                                                    { .where = dwarf::InMemory { 0x108 }, .bitSize = 32 },
                                                    { .where = dwarf::Unavailable {}, .bitSize = 224 } } });
        std::swap(place, lost);
        for (auto const* const items: { R"({ "items": { "data": "pointer", "size": 1 } })",
                                        R"({ "items": { "data": "pointer", "size": 1, "text": "utf32" } })",
                                        R"({ "items": { "data": "pointer", "end": "pointer" } })",
                                        R"({ "items": { "array": "array", "text": "utf32" } })",
                                        R"({ "items": { "array": "array" } })",
                                        R"({ "segments": { "blocks": "table", "start": 0, "size": 1,
                                                           "blockBytes": 16 } })" })
            CHECK(value(items) == "not available");
        std::swap(place, lost);
        CHECK(value(R"({ "when": "number == 1", "choice": { "text": "shown" } })") == "not available");
        CHECK(value(R"({ "list": { "first": "nodes", "next": "next", "node": "Node", "value": "value",
                                   "end": "inner" } })")
              == "not available");
        // The value of a member is its own matter.
        CHECK(value(R"({ "fields": { "members": [ { "name": "n", "path": "number" } ] } })")
              == "(not available)");
    }
}

TEST_CASE("Formatter.eachPageMayReadOfTheTypesAnew", "[symbols]")
{
    // The elements have more members than are read of a type when its page has used up what it may read.
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const large = layouts.structure(
        "Large", 4, std::vector<Field>(1100, Field { .name = "x", .type = integer, .offset = 0 }));
    auto const sized =
        layouts.structure("Sized", 8, { { "data", layouts.pointerTo(large), 0 }, { "size", integer, 4 } });
    layouts.open(R"({ "type": "Sized", "variants": [ { "items": { "data": "data", "size": "size" } } ] })");
    layouts.put(0x100, { 0x200, 2 });
    auto const value = layouts.at(sized, 0x100);
    layouts.stopped->context->types.beginPage(0);
    auto const page = value.children(0, 2);
    REQUIRE(page.values.size() == 2);
    CHECK(page.values.front().childCount() == 1100);
}

TEST_CASE("Formatter.aLongListOfValuesIsCut", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const point = layouts.structure("Point", 4, { { "x", integer, 0 } });
    auto rule = std::string {};
    for (auto const index: std::views::iota(0, 150))
        rule += std::format(R"({}{{ "name": "{}", "path": "x" }})", rule.empty() ? "" : ", ", index);
    layouts.open(std::format(
        R"({{ "type": "Point", "variants": [ {{ "fields": {{ "members": [ {} ] }} }} ] }})", rule));
    auto const value = layouts.at(point, 0x100);
    CHECK(value.text().ends_with(", 0, \u2026)"));
    CHECK(value.text().size() < 220);
    CHECK(value.childCount() == 150);
    auto const page = value.children(100, 100);
    CHECK(page.values.size() == 50);
    CHECK(page.values.front().name() == "100");
}

TEST_CASE("Formatter.theExampleOfFormatterRules", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const stack = layouts.structure(
        "app::Stack<int>",
        12,
        { { "data_", layouts.pointerTo(integer), 0 }, { "used_", integer, 4 }, { "room_", integer, 8 } });
    layouts.open(R"({ "type": "app::Stack<*>",
          "variants": [
            { "when": "data_ != 0", "valid": "used_ <= room_",
              "summary": "{size} on the stack",
              "items": { "data": "data_", "size": "used_" } },
            { "choice": { "text": "empty" } } ] })");
    auto const value = layouts.at(stack, 0x100);
    layouts.put(0x100, { 0x200, 2, 4, 0 });
    layouts.put(0x200, { 5, 6 });
    CHECK(value.text() == "2 on the stack");
    CHECK(pageText(value) == "[0] = 5, [1] = 6");
    layouts.put(0x100, { 0x200, 5, 4 });
    CHECK(value.text() == "damaged, or not constructed");
    layouts.put(0x100, { 0 });
    CHECK(value.text() == "empty");
}

TEST_CASE("Formatter.raw", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const couple = layouts.structure("Couple", 8, { { "a", integer, 0 }, { "b", integer, 4 } });
    auto const outer = layouts.structure("Outer", 8, { { "inner", couple, 0 } });
    layouts.open(R"({ "type": ["Couple", "Outer"], "variants": [ { "choice": { "text": "hidden" } } ] })");
    auto const value = layouts.at(outer, 0x100);
    CHECK(value.text() == "hidden");
    CHECK(value.raw().text() == "{\u2026}");
    CHECK(value.raw().raw().text() == "{\u2026}");
    // The rules count again for what is in it.
    auto const inner = value.raw().children(0, 1).values.at(0);
    CHECK(inner.text() == "hidden");
    CHECK(pageText(inner.raw()) == "a = 0, b = 0");
    CHECK(inner.raw().children(0, 1).values.at(0).raw().text() == "0");
}

TEST_CASE("Formatter.valuesThatShowEachOtherEnd", "[symbols]")
{
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const node = made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 8) });
    auto const next = layouts.link("next", 0);
    auto const other = layouts.link("other", 4);
    made.end();
    auto const pointer = layouts.pointerTo(node);
    made.retarget(next, pointer);
    made.retarget(other, pointer);
    // Each node is what its pointer leads to, and leads to itself.
    layouts.open(R"({ "type": "Node", "variants": [ { "choice": { "pointer": "next" } } ] })");
    layouts.put(0x100, { 0x100, 0x100 });
    auto const value = layouts.at(node, 0x100);
    CHECK(value.text() == "\u2026");
    CHECK(value.childCount() == 2);
    CHECK(value.children(0, 10).values.size() == 2);

    // Each shows two others: twice as many with every level.
    layouts.formats = std::make_shared<detail::FormatContext>(Formatters {
        .user = { Layouts::rulesOf(
            R"({ "type": "Node", "summary": "{*next} {*other}", "variants": [ { "choice": { "text": "" } } ] })") } });
    CHECK(layouts.at(node, 0x100).text().size() < 1000);
}

TEST_CASE("Formatter.keysWithoutATextOfTheirOwn", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const point = layouts.structure("Point", 4, { { "x", integer, 0 } });
    auto const entry = layouts.structure("Entry", 8, { { "key", point, 0 }, { "mapped", integer, 4 } });
    auto const node = layouts.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 12) });
    auto const next = layouts.link("next", 0);
    layouts.made.member("entry", entry, 4);
    layouts.made.end();
    layouts.made.retarget(next, layouts.pointerTo(node));
    auto const list = layouts.structure("List", 4, { { "first", layouts.pointerTo(node), 0 } });
    layouts.open(R"({ "type": "List", "variants": [ { "list": { "first": "first", "next": "next",
        "node": "Node", "value": "entry", "key": "key", "mapped": "mapped" } } ] })");
    layouts.put(0x100, { 0x200 });
    layouts.put(0x200, { 0, 7, 8 });
    // Both are children then.
    auto const child = layouts.at(list, 0x100).children(0, 1).values.at(0);
    CHECK(child.name() == "[0]");
    CHECK(shown(child) == "{ key = { x = 7 }, mapped = 8 }");
    // The key must stay as it is, wherever it is shown.
    CHECK_FALSE(child.children(0, 1).values.at(0).children(0, 1).values.at(0).write("9").has_value());
    CHECK(child.children(1, 1).values.at(0).write("9").has_value());

    // A key whose text is not all of it: two of the same size could not be told apart.
    layouts.formats = std::make_shared<detail::FormatContext>(Formatters {
        .user = { Layouts::rulesOf(R"({ "type": "List", "variants": [ { "list": { "first": "first",
            "next": "next", "node": "Node", "value": "entry", "key": "key", "mapped": "mapped" } } ] },
            { "type": "Point", "summary": "point", "variants": [ { "fields": {
              "members": [ { "name": "x", "path": "x" } ] } } ] })") } });
    CHECK(pageText(layouts.at(list, 0x100)) == "[0] = {\u2026}");
}

namespace
{

/// Goes through a value and its children as a client that shows all of them.
/// @return How many values it met.
uint32_t visit(Value const& value, uint32_t depth)
{
    auto count = uint32_t { 1 };
    CHECK(value.text().size() < 5000);
    static_cast<void>(value.childCount());
    static_cast<void>(value.raw().text());
    if (depth == 0)
        return count;
    auto const page = value.children(0, 5);
    CHECK(page.values.size() <= 5);
    for (auto const& child: page.values)
        count += visit(child, depth - 1);
    static_cast<void>(value.children(1'000'000, 5));
    return count;
}

} // namespace

TEST_CASE("Formatter.containersOfTheRealLibraryInMemoryThatHoldsNone", "[symbols]")
{
    auto const file = dwarf::testing::readGuestFile("containers-o0-v4.wasm");
    auto const info = dwarf::DebugInfo::of(dwarf::testing::sectionsOf(file));
    REQUIRE(info.has_value());
    auto const& unit = info->units().front();
    auto names = detail::Names {};
    auto const index = names.indexOf(unit);
    REQUIRE(index != nullptr);
    auto guest = FakeGuest {};
    auto const context = std::make_shared<detail::ValueContext const>(
        detail::ValueContext { .types = detail::Types { names }, .guest = guest });
    auto const formats = std::make_shared<detail::FormatContext>(Formatters {});

    // All statics of the guest, somewhere else: `check` is called with each and its name.
    auto const forEach = [&](auto const& check) {
        auto met = 0;
        for (auto const place: index->statics())
        {
            auto const variable = unit.entryAt(place);
            REQUIRE(variable.has_value());
            auto name = names.variableName(*variable);
            if (!name.contains("lobal"))
                continue;
            ++met;
            CAPTURE(name);
            check(name,
                  detail::formatted(
                      formats,
                      std::make_shared<detail::DwarfValue>(
                          context, name, context->types.typeOf(*variable), detail::Place::at(0x800))));
        }
        CHECK(met > 50);
    };

    SECTION("the same byte everywhere")
    {
        for (auto const byte: { 0xff, 0x01, 0x00 })
        {
            CAPTURE(byte);
            std::ranges::fill(guest.memory, static_cast<std::byte>(byte));
            forEach([](std::string const& /*name*/, Value const& value) { visit(value, 1); });
        }
    }
    SECTION("0xcd, as debuggers fill memory with")
    {
        std::ranges::fill(guest.memory, std::byte { 0xcd });
        constexpr auto Containers = std::to_array<std::string_view>(
            { "Vector", "Deque", "List", "Map", "Set", "Queue", "Stack", "Optional", "String", "Span" });
        forEach([&](std::string const& name, Value const& value) {
            auto const isContainer =
                std::ranges::any_of(Containers, [&](std::string_view part) { return name.ends_with(part); });
            if (isContainer && !name.ends_with("FixedSpan"))
                CHECK(value.text() == "damaged, or not constructed");
        });
    }
    SECTION("random numbers, most of them addresses in the memory")
    {
        // Marsaglia's xorshift: the same numbers in every run.
        auto state = uint32_t { 17 };
        auto const random = [&state] {
            state ^= state << 13U;
            state ^= state >> 17U;
            state ^= state << 5U;
            return state;
        };
        for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
        {
            for (auto const word: std::views::iota(std::size_t { 0 }, guest.memory.size() / 4))
                guest.put(4 * word, (random() % (word % 7 == 0 ? 8 : guest.memory.size())) & ~3ULL, 4);
            guest.bytesRead = 0;
            forEach([](std::string const& /*name*/, Value const& value) { visit(value, 1); });
            CHECK(guest.bytesRead < 100'000'000);
        }
    }
}

TEST_CASE("Formatter.whatIsKeptInPart", "[symbols]")
{
    // Of an optimised program some parts of a container are gone: it is not available, and not damaged.
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const letter = layouts.made.base("char", Encoding::SignedChar, 1);
    auto const inner = layouts.structure("Inner", 4, { { "x", integer, 0 } });
    auto const outer =
        layouts.structure("Outer", 8, { { "to", layouts.pointerTo(inner), 0 }, { "n", integer, 4 } });
    auto const text = layouts.structure("Text", 4, { { "letters", layouts.made.array(letter, { 4 }), 0 } });
    layouts.open(R"(
        { "type": "Outer", "variants": [ { "choice": { "value": "to.x" } } ] },
        { "type": "Text", "variants": [ { "items": { "array": "letters", "text": "utf8" } } ] })");
    layouts.guest().setLocal(0, 0x62'61, 4);
    layouts.put(0x200, { 7 });
    auto const missing = [](uint32_t bits) {
        return dwarf::Piece { .where = dwarf::Unavailable {}, .bitSize = bits };
    };
    auto const inLocal = [](uint32_t bits) {
        return dwarf::Piece { .where = dwarf::InWasm { .space = dwarf::WasmSpace::Local, .index = 0 },
                              .bitSize = bits };
    };
    auto const textOf = [&](uint32_t type, std::vector<dwarf::Piece> pieces) {
        auto const place = detail::Place::of({ .pieces = std::move(pieces) });
        return detail::formatted(layouts.formats, layouts.stopped->value(type, place)).text();
    };
    CHECK(textOf(outer, { missing(32), inLocal(32) }) == "not available");
    CHECK(textOf(text, { inLocal(32) }) == R"("ab\0\0")");
    CHECK(textOf(text, { inLocal(16), missing(16) }) == "not available");
    layouts.guest().setLocal(0, 0x200, 4);
    CHECK(textOf(outer, { inLocal(32), missing(32) }) == "7");
}

TEST_CASE("Formatter.aPointerWithoutATarget", "[symbols]")
{
    // Nobody can say what stands behind `void*`, but where that is.
    auto layouts = Layouts {};
    auto const anything = layouts.made.add(Tag::PointerType, {});
    auto const handle = layouts.structure("Handle", 4, { { "to", anything, 0 } });
    layouts.open(R"({ "type": "Handle", "variants": [ { "choice": { "pointer": "to" } } ] })");
    layouts.put(0x100, { 0x1234 });
    auto const value = layouts.at(handle, 0x100);
    CHECK(value.text() == "0x1234");
    CHECK(value.childCount() == 0);
    CHECK_FALSE(value.write("0x10").has_value());
}

TEST_CASE("Formatter.aCutTextEndsBetweenTwoCharacters", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const box = layouts.structure("Box", 4, { { "x", integer, 0 } });
    // A text of more than 1000 bytes is cut, and byte 1001 is the second one of a character.
    auto const letters = std::string(999, 'a');
    layouts.open(std::format(
        R"({{ "type": "Box", "summary": "{}\u00e9\u00e9", "variants": [ {{ "choice": {{ "value": "x" }} }} ] }})",
        letters));
    CHECK(layouts.at(box, 0x100).text() == letters + "\u2026");
}

TEST_CASE("Formatter.explanationsOfWhatCannotBeRead", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const inner = layouts.structure("Inner", 4, { { "x", integer, 0 } });
    auto const box = layouts.structure(
        "Box<int>",
        12,
        { { "to", layouts.pointerTo(inner), 0 }, { "in", inner, 4 }, { "size", integer, 8 } });
    layouts.open("");
    auto const reasonFor = [&](std::string_view variant) {
        auto const rule = std::format(R"({{ "type": "Box<*>", "variants": [ {{ {} }} ] }})", variant);
        layouts.formats =
            std::make_shared<detail::FormatContext>(Formatters { .user = { Layouts::rulesOf(rule) } });
        return layouts.at(box, 0x100).explanation();
    };
    layouts.put(0x100, { 0, 5, 3 });
    CHECK(reasonFor(R"("choice": { "value": "to.x" })").contains("`to` leads to nothing that can be read"));
    CHECK(reasonFor(R"("when": "in == 5", "choice": { "text": "a" })")
              .contains("`in == 5` cannot be told: `in` is no number that can be read"));
    CHECK(reasonFor(R"("when": "$1 == 5", "choice": { "text": "a" })")
              .contains("cannot be told: the argument of the type is no number"));
    layouts.put(0x100, { 0xffff'0000 });
    CHECK(reasonFor(R"("choice": { "value": "to.x" })").contains("`to` leads to nothing that can be read"));
}

TEST_CASE("Formatter.typesAreLookedUpAnewWhenTooManyAreKept", "[symbols]")
{
    // More kinds of nodes, and of containers a condition asks for, than are kept: each is still shown right.
    constexpr auto Kinds = std::size_t { 256 + 2 };
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto lists = std::vector<uint32_t> {};
    for (auto const kind: std::views::iota(std::size_t { 0 }, Kinds))
    {
        auto const node = layouts.made.begin(
            Tag::StructureType, { named(std::format("Node<{}>", kind)), number(At::ByteSize, 8) });
        auto const next = layouts.link("next", 0);
        layouts.made.member("value", integer, 4);
        layouts.made.end();
        auto const pointer = layouts.pointerTo(node);
        layouts.made.retarget(next, pointer);
        lists.push_back(layouts.structure(std::format("List<{}>", kind), 4, { { "head", pointer, 0 } }));
    }
    layouts.open(R"({ "type": "List<*>", "variants": [ { "when": "exists Node<$1>",
        "list": { "first": "head", "next": "next", "node": "Node<$1>", "value": "value" } } ] })");
    layouts.put(0x100, { 0x200 });
    layouts.put(0x200, { 0x210, 1 });
    layouts.put(0x210, { 0, 2 });
    for (auto const list: { lists.front(), lists.back() })
        CHECK(pageText(layouts.at(list, 0x100)) == "[0] = 1, [1] = 2");
    CHECK(std::ranges::all_of(
        lists, [&](uint32_t list) { return pageText(layouts.at(list, 0x100)) == "[0] = 1, [1] = 2"; }));
    CHECK(pageText(layouts.at(lists.front(), 0x100)) == "[0] = 1, [1] = 2");
}

TEST_CASE("Formatter.nodesAtTheEndOfTheMemory", "[symbols]")
{
    // The memory ends within a node: what is there leads on, what is not ends the walk with a reason.
    auto layouts = Layouts { 8 };
    auto const wide = layouts.made.base("long", Encoding::Signed, 8);
    auto const node = layouts.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 32) });
    auto const left = layouts.link("left", 0);
    layouts.made.member("value", wide, 8);
    auto const right = layouts.link("right", 16);
    layouts.made.end();
    auto const pointer = layouts.pointerTo(node);
    layouts.made.retarget(left, pointer);
    layouts.made.retarget(right, pointer);
    auto const box = layouts.structure("Box", 8, { { "head", pointer, 0 } });
    layouts.open("");
    auto const use = [&](std::string_view kind) {
        layouts.formats = std::make_shared<detail::FormatContext>(
            Formatters { .user = { Layouts::rulesOf(
                             std::format(R"({{ "type": "Box", "variants": [ {{ {} }} ] }})", kind)) } });
    };
    auto& guest = layouts.guest();
    guest.memory.resize(0x1000);
    constexpr auto First = uint64_t { 0x200 };
    constexpr auto Last = uint64_t { 0x1000 - 16 };
    guest.put(0x100, First, 8);
    // A list along `right`, whose nodes know the one before by `left`: of the last one that is there.
    use(R"("list": { "first": "head", "next": "right", "previous": "left", "node": "Node", "value": "value" })");
    guest.put(First + 8, 1, 8);
    guest.put(First + 16, Last, 8);
    guest.put(Last, First, 8);
    guest.put(Last + 8, 2, 8);
    CHECK(pageText(layouts.at(box, 0x100)) == "[0] = 1, [1] = 2 (OutsideMemory)");
    // A tree whose second node has a left link and no right one.
    use(R"("tree": { "root": "head", "left": "left", "right": "right", "node": "Node", "value": "value" })");
    guest.put(Last, 0, 8);
    CHECK(pageText(layouts.at(box, 0x100)) == "[0] = 1, [1] = 2 (OutsideMemory)");
    // And one that leads to the last address of all.
    use(R"("list": { "first": "head", "next": "right", "node": "Node", "value": "value" })");
    guest.put(First + 16, ~uint64_t { 0 }, 8);
    CHECK(pageText(layouts.at(box, 0x100)) == "[0] = 1 (OutsideMemory)");
}

TEST_CASE("Links.stopWhenTheStepsAreUsedUp", "[symbols]")
{
    // A circle: 0x200, 0x210, 0x220 and 0x210 again.
    auto lists = Layouts {};
    auto const node = lists.made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 8) });
    auto const next = lists.link("next", 0);
    lists.made.end();
    auto const pointer = lists.pointerTo(node);
    lists.made.retarget(next, pointer);
    lists.open("");
    lists.put(0x200, { 0x210 });
    lists.put(0x210, { 0x220 });
    lists.put(0x220, { 0x210 });
    auto const link = detail::Link { lists.stopped->at(pointer, 0), 0 };
    auto const nodes = detail::ListNodes { { .first = 0x200 }, link, std::nullopt };
    auto position = nodes.first().value();
    auto steps = uint64_t { 100 };
    auto end = std::expected<void, WalkEnd> {};
    while (end.has_value())
        end = nodes.advance(position, steps);
    REQUIRE(end.error() == WalkEnd::Cycle);
    CHECK(nodes.distinct(position, 100) == 3U);
    CHECK_FALSE(nodes.distinct(position, 1).has_value());
    CHECK_FALSE(nodes.distinct(position, 2).has_value());
    // Another thread of the guest may have changed it since.
    lists.put(0x210, { 0xffff'0000 });
    CHECK_FALSE(nodes.distinct(position, 100).has_value());

    auto const tree = detail::TreeNodes { 0x200, std::nullopt, { .left = link, .right = link } };
    auto none = uint64_t { 0 };
    auto root = detail::NodePosition { .way = { 0x200 } };
    CHECK(tree.advance(root, none).error() == WalkEnd::StepLimit);
    CHECK(root.way == std::vector<uint64_t> { 0x200 });
}

TEST_CASE("Formatter.whereATextEnds", "[symbols]")
{
    auto layouts = Layouts {};
    auto const letter = layouts.made.base("char", Encoding::SignedChar, 1);
    auto const letters = layouts.made.array(letter, { 4 });
    auto const byZero = layouts.structure("ByZero", 4, { { "letters", letters, 0 } });
    auto const bySize = layouts.structure("BySize", 4, { { "letters", letters, 0 } });
    layouts.open(R"(
        { "type": "ByZero", "variants": [ { "items": { "array": "letters", "text": "utf8", "textEnd": "zero" } } ] },
        { "type": "BySize", "variants": [ { "items": { "array": "letters", "text": "utf8", "textEnd": "size" } } ] })");
    layouts.put(0x100, { 0x7a'00'62'61 });
    CHECK(layouts.at(byZero, 0x100).text() == R"("ab")");
    CHECK(layouts.at(bySize, 0x100).text() == R"("ab\0z")");
}

TEST_CASE("Formatter.anotherThreadMayChangeThePointerAtAnyTime", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const box =
        layouts.structure("Box", 8, { { "data", layouts.pointerTo(integer), 0 }, { "size", integer, 4 } });
    layouts.open(R"({ "type": "Box", "variants": [ { "items": { "data": "data", "size": "size" } } ] })");
    layouts.put(0x200, { 7, 8 });
    auto& guest = layouts.guest();
    // The pointer becomes null right before each of the reads in turn.
    auto shown = std::set<std::string> {};
    for (auto const last: std::views::iota(0, 100))
    {
        guest.beforeRead = {};
        layouts.put(0x100, { 0x200, 2 });
        auto const value = layouts.at(box, 0x100);
        guest.beforeRead = [&guest, left = last]() mutable {
            if (left-- == 0)
                guest.put(0x100, 0, 4);
        };
        shown.insert(pageText(value));
    }
    guest.beforeRead = {};
    // All elements, or those up to the change and why there are no more.
    // Or the rule does not fit any more, and the value is shown as the language has it.
    CHECK(shown
          == std::set<std::string> {
              "[0] = 7, [1] = 8", "[0] = 7 (OutsideMemory)", " (OutsideMemory)", "data = null, size = 2" });
}

TEST_CASE("Formatter.explanationsWhileAnotherThreadChangesTheValue", "[symbols]")
{
    auto layouts = Layouts {};
    auto const integer = layouts.made.integer();
    auto const inner = layouts.structure("Inner", 4, { { "x", integer, 0 } });
    auto const box =
        layouts.structure("Box", 8, { { "tag", integer, 0 }, { "to", layouts.pointerTo(inner), 4 } });
    layouts.open(R"({ "type": "Box", "variants": [
        { "when": "tag == 2", "valid": "to.x == 7", "choice": { "value": "to.x" } } ] })");
    layouts.put(0x200, { 7 });
    auto& guest = layouts.guest();
    // The value is repaired right before each of the reads in turn.
    auto reasons = std::set<std::string> {};
    for (auto const broken: { std::array<uint64_t, 2> { 1, 0x200 }, std::array<uint64_t, 2> { 2, 0 } })
        for (auto const last: std::views::iota(0, 60))
        {
            guest.beforeRead = {};
            layouts.put(0x100, { broken[0], broken[1] });
            guest.beforeRead = [&guest, left = last]() mutable {
                if (left-- != 0)
                    return;
                guest.put(0x100, 2, 4);
                guest.put(0x104, 0x200, 4);
            };
            auto const text = layouts.at(box, 0x100).explanation();
            reasons.insert(text.substr(text.find("variant in line") + 19));
        }
    guest.beforeRead = {};
    for (auto const* const expected: { "the value changed while it was looked at",
                                       "it fits and is shown",
                                       "`to` leads to nothing that can be read" })
        CHECK(std::ranges::any_of(reasons, [&](std::string const& each) { return each.contains(expected); }));
    // Never nothing.
    CHECK(std::ranges::none_of(reasons, [](std::string const& each) { return each.ends_with(": "); }));
}

namespace
{

/// A value of three elements, 7, 8 and 9, for a rule of each kind that has children. All of it lies behind a
/// pointer, so that every path of a rule reads the guest.
class EveryKind
{
  public:
    struct Row
    {
        std::string_view name;
        std::string_view variant; ///< The kind, as in a file of rules.
    };

    static constexpr auto Rows = std::to_array<Row>({
        { "items by size", R"("items": { "data": "to.data", "size": "to.size" })" },
        { "items by end", R"("items": { "data": "to.data", "end": "to.end" })" },
        { "items of an array", R"("items": { "array": "to.array" })" },
        { "list", R"("list": { "first": "to.nodes", "next": "next", "node": "Node", "value": "value" })" },
        { "tree",
          R"("tree": { "root": "to.root", "left": "left", "right": "right", "node": "Leaf", "value": "value" })" },
        { "segments",
          R"("segments": { "blocks": "to.map", "end": "to.mapEnd", "start": 0, "size": "to.size", "blockBytes": 8 })" },
        { "fields",
          R"("fields": { "members": [ { "name": "[0]", "path": "to.three.a" },
             { "name": "[1]", "path": "to.three.b" }, { "name": "[2]", "path": "to.three.c" } ] })" },
        { "choice of a value", R"("choice": { "value": "to.array" })" },
        { "choice of a pointer", R"("choice": { "pointer": "to.other" })" },
        { "adapter", R"("adapter": { "member": "to.array" })" },
        { "adapter of a value with a rule", R"("adapter": { "member": "to.wrapped" })" },
    });

    EveryKind()
    {
        auto& made = layouts.made;
        auto const integer = made.integer();
        auto const pointer = layouts.pointerTo(integer);
        auto const table = layouts.pointerTo(pointer);
        auto const nodeOf = [&](std::string_view name, std::vector<std::string_view> const& links) {
            auto const type =
                made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4 * (links.size() + 1)) });
            auto places = std::vector<uint32_t> {};
            for (auto const& link: links)
                places.push_back(layouts.link(link, 4 * places.size()));
            made.member("value", integer, 4 * links.size());
            made.end();
            auto const toNode = layouts.pointerTo(type);
            for (auto const place: places)
                made.retarget(place, toNode);
            return toNode;
        };
        auto const toNode = nodeOf("Node", { "next" });
        auto const toLeaf = nodeOf("Leaf", { "left", "right" });
        auto const three =
            layouts.structure("Three", 12, { { "a", integer, 0 }, { "b", integer, 4 }, { "c", integer, 8 } });
        auto const wrapped =
            layouts.structure("Wrapped", 8, { { "data", pointer, 0 }, { "size", integer, 4 } });
        auto const held = layouts.structure("Held",
                                            64,
                                            { { "data", pointer, 0 },
                                              { "end", pointer, 4 },
                                              { "size", integer, 8 },
                                              { "nodes", toNode, 12 },
                                              { "root", toLeaf, 16 },
                                              { "map", table, 20 },
                                              { "mapEnd", table, 24 },
                                              { "other", layouts.pointerTo(made.array(integer, { 3 })), 28 },
                                              { "array", made.array(integer, { 3 }), 32 },
                                              { "three", three, 44 },
                                              { "wrapped", wrapped, 56 } });
        box = layouts.structure("Box", 4, { { "to", layouts.pointerTo(held), 0 } });
        layouts.open("");
    }

    /// Takes the rule of one row, with a text that tells the number of children.
    void use(Row const& row)
    {
        layouts.formats = std::make_shared<detail::FormatContext>(
            Formatters { .user = { Layouts::rulesOf(std::format(
                             R"({{ "type": "Box", "summary": "{{size}} inside", "variants": [ {{ {} }} ] }},
                   {{ "type": "Wrapped", "variants": [ {{ "items": {{ "data": "data", "size": "size" }} }} ] }})",
                             row.variant)) } });
    }

    /// Writes the value and forgets what another thread does.
    void fill() const
    {
        layouts.guest().beforeRead = {};
        layouts.put(Box, { Held });
        layouts.put(Held, { 0x300, 0x30c, 3, 0x400, 0x500, 0x600, 0x608, 0x300, 7, 8, 9, 7, 8, 9, 0x300, 3 });
        layouts.put(0x300, { 7, 8, 9 });
        layouts.put(0x400, { 0x410, 7 });
        layouts.put(0x410, { 0x420, 8 });
        layouts.put(0x420, { 0, 9 });
        layouts.put(0x500, { 0x510, 0x520, 8 });
        layouts.put(0x510, { 0, 0, 7 });
        layouts.put(0x520, { 0, 0, 9 });
        layouts.put(0x600, { 0x700, 0x708 });
        layouts.put(0x700, { 7, 8, 9 });
    }

    [[nodiscard]] Value value() const { return layouts.at(box, Box); }

    static constexpr auto Box = uint64_t { 0x100 };
    static constexpr auto Held = uint64_t { 0x200 };

    Layouts layouts;
    uint32_t box = 0;
};

} // namespace

TEST_CASE("Formatter.sizeInASummaryIsTheNumberOfChildren", "[symbols]")
{
    auto kinds = EveryKind {};
    for (auto const& row: EveryKind::Rows)
    {
        CAPTURE(row.name);
        kinds.use(row);
        kinds.fill();
        CHECK(kinds.value().text() == "3 inside");
        CHECK(pageText(kinds.value()) == "[0] = 7, [1] = 8, [2] = 9");
    }
}

TEST_CASE("Formatter.aNameThatNoChildHasTakesNoWalk", "[symbols]")
{
    auto kinds = EveryKind {};
    auto& guest = kinds.layouts.guest();
    auto const bytesFor = [&](auto const& question) {
        auto const value = kinds.value();
        auto const before = guest.bytesRead;
        question(value);
        return guest.bytesRead - before;
    };
    for (auto const& row: EveryKind::Rows)
    {
        CAPTURE(row.name);
        kinds.use(row);
        kinds.fill();
        // How the value is shown is found out once for a question, and the few members of `fields` are gone
        // through.
        auto const forCount =
            bytesFor([](Value const& value) { CHECK(value.childCount().value_or(3) == 3U); });
        auto const forNone = bytesFor([](Value const& value) {
            auto const found = value.child("none");
            CHECK_FALSE(found.value.has_value());
            CHECK(found.certainty == Certainty::Certain);
        });
        CHECK(forNone < 3 * forCount);
        // What the rule hides is still there.
        CHECK(kinds.value().child("to").value.has_value());
        CHECK(kinds.value().child("[2]").value.value().text() == "9");
    }

    // A list of as many nodes as the memory has room for, which would all be gone through.
    kinds.use(*std::ranges::find(EveryKind::Rows, std::string_view { "list" }, &EveryKind::Row::name));
    kinds.fill();
    auto const last = (guest.memory.size() / 8) - 1;
    for (auto const node: std::views::iota(uint64_t { 0x400 / 8 }, uint64_t { last }))
        kinds.layouts.put(node * 8, { (node + 1) * 8, node });
    kinds.layouts.put(last * 8, { 0, 1 });
    REQUIRE(last > 200);
    // Nor is there a key where the nodes have none, or a number that no element can have.
    for (auto const* const none: { "none", "[\"none\"]", "[-1]", "[k]" })
        CHECK(bytesFor([&](Value const& value) { CHECK_FALSE(value.child(none).value.has_value()); }) < 100);
}

TEST_CASE("Formatter.aNameInAStringReadsItsCharactersOnce", "[symbols]")
{
    auto layouts = Layouts {};
    auto& made = layouts.made;
    auto const character = made.base("char", Encoding::SignedChar, 1);
    auto const text = layouts.structure(
        "Text", 8, { { "data", layouts.pointerTo(character), 0 }, { "size", made.integer(), 4 } });
    layouts.open(R"({ "type": "Text", "variants": [
        { "items": { "data": "data", "size": "size", "text": "utf8" } } ] })");
    layouts.put(0x100, { 0x200, 200 });
    auto& guest = layouts.guest();
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 200 }))
        guest.put(0x200 + index, 'a', 1);
    auto const bytesFor = [&](auto const& question) {
        auto const before = guest.bytesRead;
        question(layouts.at(text, 0x100));
        return guest.bytesRead - before;
    };
    auto const forText = bytesFor([](Value const& value) { CHECK(value.text().starts_with("\"aaa")); });
    CHECK(forText > 100);
    CHECK(bytesFor([](Value const& value) { CHECK_FALSE(value.child("none").value.has_value()); })
          < forText * 3 / 2);
}

TEST_CASE("Formatter.anotherThreadMayChangeEveryKindAtAnyTime", "[symbols]")
{
    auto kinds = EveryKind {};
    auto& guest = kinds.layouts.guest();
    auto shown = std::set<std::string> {};
    for (auto const& row: EveryKind::Rows)
    {
        CAPTURE(row.name);
        kinds.use(row);
        // The pointer that every path goes through becomes null right before each of the reads in turn.
        for (auto const last: std::views::iota(0, 80))
        {
            CAPTURE(last);
            auto const ask = [&](auto const& question) {
                kinds.fill();
                auto const value = kinds.value();
                guest.beforeRead = [&guest, left = last]() mutable {
                    if (left-- == 0)
                        guest.put(EveryKind::Box, 0, 4);
                };
                return question(value);
            };
            shown.insert(ask([](Value const& value) { return value.text(); }));
            shown.insert(ask([](Value const& value) { return pageText(value); }));
            CHECK_FALSE(ask([](Value const& value) { return value.explanation(); }).ends_with(": "));
        }
    }
    guest.beforeRead = {};
    // The whole value; or the rule does not fit any more, as what it needs is gone; never a part or a guess.
    CHECK(shown
          == std::set<std::string> {
              "3 inside", "[0] = 7, [1] = 8, [2] = 9", "damaged, or not constructed", "to = null" });
}

TEST_CASE("Formatter.aRuleForVoid", "[symbols]")
{
    // A typedef of nothing has no type to ask what there is beside it.
    auto layouts = Layouts {};
    auto const nothing = layouts.made.add(Tag::Typedef, { named("Nothing") });
    layouts.open(R"({ "type": "void", "variants": [
        { "when": "exists Node<*>", "choice": { "text": "a" } },
        { "list": { "first": ".", "next": "next", "node": "Node", "value": "value" } } ] })");
    auto const value = layouts.at(nothing, 0x100);
    CHECK(value.text() == "not available");
    auto const why = value.explanation();
    CAPTURE(why);
    CHECK(why.contains("`exists Node<*>` does not hold"));
    CHECK(why.contains("there is no type `Node`"));
}
