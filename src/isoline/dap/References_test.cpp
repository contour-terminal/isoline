// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/References.hpp>
#include <isoline/symbols/SymbolSource.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
using isoline::symbols::ChildCount;
using isoline::symbols::Children;
using isoline::symbols::SymbolError;
using isoline::symbols::Value;

namespace
{

/// A value with a text, and nothing else.
class Text final: public isoline::symbols::IValue
{
  public:
    explicit Text(std::string text): _text { std::move(text) } {}

    [[nodiscard]] std::string name() const override { return "text"; }
    [[nodiscard]] std::string typeName() const override { return "Text"; }
    [[nodiscard]] std::string text() override { return _text; }
    [[nodiscard]] ChildCount childCount() override { return 0; }
    [[nodiscard]] Children children(uint64_t /*first*/, uint32_t /*count*/) override { return {}; }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override { return {}; }
    [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }

  private:
    std::string _text;
};

[[nodiscard]] Value valueOf(std::string text)
{
    return Value { std::make_shared<Text>(std::move(text)) };
}

[[nodiscard]] Origin scope(uint64_t index)
{
    return { .kind = Origin::Kind::Scope, .index = index };
}

[[nodiscard]] Origin child(int64_t parent, uint64_t index)
{
    return { .kind = Origin::Kind::Child, .parent = parent, .index = index };
}

/// The text that is kept for a reference; `-` where no value is.
[[nodiscard]] std::string keptText(References const& references, int64_t reference)
{
    auto const& value = references.valueOf(reference);
    return value.has_value() ? value->text() : "-";
}

} // namespace

TEST_CASE("dap.References: a way has one reference, which leads to it and to the value read last", "[dap]")
{
    auto references = References { Limits {} };
    auto const locals = references.add(scope(1), std::nullopt).value();
    CHECK(locals == 1);
    auto const first = references.add(child(locals, 0), valueOf("a")).value();
    auto const second = references.add(child(locals, 1), valueOf("b")).value();
    CHECK(first != second);
    CHECK(references.find(first) == child(locals, 0));
    CHECK(references.find(locals) == scope(1));
    CHECK(keptText(references, second) == "b");
    CHECK(keptText(references, locals) == "-");

    // Asked for again, as an editor does that opens a value a second time.
    CHECK(references.add(child(locals, 1), valueOf("c")) == second);
    CHECK(keptText(references, second) == "c");
    CHECK(references.add(child(locals, 2), valueOf("d")) == second + 1);
}

TEST_CASE(
    "dap.References: a reference of an earlier stop is stale for good, and its number is not used again",
    "[dap]")
{
    auto references = References { Limits {} };
    auto const before = references.add(scope(0), std::nullopt).value();
    auto const last = references.add(child(before, 0), valueOf("a")).value();
    references.clear();
    CHECK(references.find(before) == std::unexpected { ReferenceError::Stale });
    // The same way at the next stop is another reference.
    auto const after = references.add(scope(0), std::nullopt).value();
    CHECK(after == last + 1);
    CHECK(references.find(last) == std::unexpected { ReferenceError::Stale });
    CHECK(references.find(after) == scope(0));
    references.clear();
    references.clear();
    CHECK(references.find(after) == std::unexpected { ReferenceError::Stale });
}

TEST_CASE("dap.References: a number that was never given leads nowhere", "[dap]")
{
    auto references = References { Limits {} };
    CHECK(references.add(scope(0), std::nullopt) == 1);
    for (auto const number: std::to_array<int64_t>({ 0, -1, 2, INT64_MIN, INT64_MAX }))
    {
        CAPTURE(number);
        CHECK(references.find(number) == std::unexpected { ReferenceError::Unknown });
    }
    references.clear();
    CHECK(references.find(2) == std::unexpected { ReferenceError::Unknown });
    CHECK(references.find(INT64_MIN) == std::unexpected { ReferenceError::Unknown });
}

TEST_CASE("dap.References: a stop has as many as it may have, names included, and the next one again",
          "[dap]")
{
    auto references = References { Limits { .referencesOfStop = 3 } };
    auto const locals = references.add(scope(0), std::nullopt).value();
    CHECK(references.nameOf(locals, 0, "a") == "a");
    CHECK(references.add(child(locals, 0), valueOf("1")).has_value());
    CHECK(references.add(child(locals, 1), valueOf("2")) == std::unexpected { ReferenceError::StopIsFull });
    CHECK(references.nameOf(locals, 1, "b") == std::unexpected { ReferenceError::StopIsFull });
    // What is there already stays.
    CHECK(references.add(scope(0), std::nullopt) == locals);
    CHECK(references.nameOf(locals, 0, "a") == "a");
    references.clear();
    CHECK(references.add(child(1, 1), valueOf("2")).has_value());
}

TEST_CASE("dap.References: past the last number of a session there are no more", "[dap]")
{
    auto references = References { Limits { .references = 3 } };
    CHECK(references.add(scope(0), std::nullopt) == 1);
    references.clear();
    CHECK(references.add(scope(0), std::nullopt) == 2);
    CHECK(references.add(scope(1), std::nullopt) == 3);
    CHECK(references.add(scope(2), std::nullopt) == std::unexpected { ReferenceError::SessionIsFull });
    references.clear();
    CHECK(references.add(scope(0), std::nullopt) == std::unexpected { ReferenceError::SessionIsFull });
    CHECK(references.find(4) == std::unexpected { ReferenceError::Unknown });
}

TEST_CASE("dap.References: a write drops the values and nothing else", "[dap]")
{
    auto references = References { Limits {} };
    auto const locals = references.add(scope(0), std::nullopt).value();
    auto const value = references.add(child(locals, 0), valueOf("a")).value();
    CHECK(references.nameOf(locals, 0, "x") == "x");
    references.dropValues();
    CHECK(keptText(references, value) == "-");
    CHECK(references.find(value) == child(locals, 0));
    CHECK(references.childNamed(locals, "x")->index == 0);
    references.keep(value, valueOf("b"));
    CHECK(keptText(references, value) == "b");
}

TEST_CASE("dap.References: children of one name are told apart, whatever the order they are asked in",
          "[dap]")
{
    auto references = References { Limits {} };
    auto const container = references.add(scope(0), std::nullopt).value();
    auto const other = references.add(scope(1), std::nullopt).value();
    CHECK(references.nameOf(container, 4, "i") == "i");
    CHECK(references.nameOf(container, 0, "i") == "i (2)");
    CHECK(references.nameOf(container, 7, "i (3)") == "i (3)");
    CHECK(references.nameOf(container, 5, "i") == "i (4)");
    CHECK(references.nameOf(other, 0, "i") == "i");
    // A child keeps its name.
    CHECK(references.nameOf(container, 4, "i") == "i");
    CHECK(references.nameOf(container, 0, "i") == "i (2)");

    auto const found = references.childNamed(container, "i (2)");
    REQUIRE(found.has_value());
    CHECK(found->index == 0);
    CHECK(found->own == "i");
    CHECK_FALSE(references.childNamed(container, "i (5)").has_value());
    CHECK_FALSE(references.childNamed(other, "i (2)").has_value());
    CHECK_FALSE(references.childNamed(99, "i").has_value());

    // After a write another child may have the place, and the name of the one before is free.
    CHECK(references.nameOf(container, 4, "j") == "j");
    CHECK_FALSE(references.childNamed(container, "i").has_value());
    CHECK(references.nameOf(container, 9, "i") == "i");
    references.clear();
    CHECK_FALSE(references.childNamed(container, "j").has_value());
}

TEST_CASE("dap.References: long names are cut, and told apart where they are one then", "[dap]")
{
    auto references = References { Limits { .nameBytes = 3 } };
    CHECK(references.nameOf(1, 0, "abcd") == "abc...");
    CHECK(references.nameOf(1, 1, "abce") == "abc... (2)");
    CHECK(references.nameOf(1, 0, "abcd") == "abc...");
    auto const second = references.childNamed(1, "abc... (2)");
    REQUIRE(second.has_value());
    CHECK(second->own == "abc...");
    CHECK(second->isNamed("abce"));
    CHECK_FALSE(second->isNamed("abcd"));
    // One that only looks like the one before is another child.
    CHECK(references.nameOf(1, 1, "abcf") == "abc... (3)");
    CHECK_FALSE(references.childNamed(1, "abc... (2)").has_value());
}

TEST_CASE("dap.References: a hundred thousand children of one name take no time to name", "[dap]")
{
    auto references = References { Limits {} };
    constexpr auto Count = uint64_t { 100'000 };
    CHECK(std::ranges::all_of(std::views::iota(uint64_t { 0 }, Count), [&](uint64_t index) {
        return references.nameOf(1, index, "[1]").has_value();
    }));
    CHECK(references.nameOf(1, Count, "[1]") == "[1] (100001)");
}
