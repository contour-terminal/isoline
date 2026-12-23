// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/symbols/SymbolSource.hpp>

using namespace isoline::symbols;

namespace
{

/// A value that is its own name, with a raw form or without.
class Named: public IValue
{
  public:
    explicit Named(std::string name, std::optional<Value> raw = {}):
        _name { std::move(name) }, _raw { std::move(raw) }
    {
    }

    [[nodiscard]] std::string name() const override { return _name; }
    [[nodiscard]] std::string typeName() const override { return "named"; }
    [[nodiscard]] std::string text() override { return '"' + _name + '"'; }
    [[nodiscard]] ChildCount childCount() override { return std::nullopt; }
    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        auto children = Children { .values = {}, .end = WalkEnd::PageFull };
        for ([[maybe_unused]] auto const index: std::views::iota(0U, count))
            children.values.emplace_back(std::make_shared<Named>(std::to_string(first++)));
        return children;
    }
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override
    {
        if (text.empty())
            return std::unexpected { SymbolError { .code = SymbolErrorCode::OutOfRange } };
        _name = text;
        return {};
    }
    [[nodiscard]] std::optional<Value> raw() override { return _raw; }

  private:
    std::string _name;
    std::optional<Value> _raw;
};

} // namespace

TEST_CASE("SymbolSource.describesFailures")
{
    CHECK(describe(SymbolError { .code = SymbolErrorCode::NoCode })
          == "there is no code at this line or below it");
    CHECK(describe(SymbolError { .code = SymbolErrorCode::AmbiguousFile, .files = { "a/x.c", "b/x.c" } })
          == "several files have such a path: a/x.c, b/x.c");
    auto const cause = isoline::dwarf::Error { .code = isoline::dwarf::ErrorCode::Truncated,
                                               .section = isoline::dwarf::SectionId::Info,
                                               .offset = 0x1f };
    CHECK(describe(SymbolError { .code = SymbolErrorCode::Damaged, .cause = cause })
          == "the debug information is damaged: the data ends too early (.debug_info+0x1f)");
}

TEST_CASE("SymbolSource.valuesStandForWhatASourceGives")
{
    auto const plain = Value { std::make_shared<Named>("plain") };
    CHECK(plain.name() == "plain");
    CHECK(plain.typeName() == "named");
    CHECK(plain.text() == R"("plain")");
    CHECK_FALSE(plain.childCount().has_value());
    CHECK(plain.raw().name() == "plain");
    auto const page = plain.children(7, 2);
    REQUIRE(page.values.size() == 2);
    CHECK(page.values.back().name() == "8");
    CHECK(page.end == WalkEnd::PageFull);

    auto const formatted = Value { std::make_shared<Named>("formatted", plain) };
    CHECK(formatted.raw().name() == "plain");

    // A copy is the same value.
    auto copies = std::vector { plain, formatted };
    CHECK(copies.front().write("changed").has_value());
    CHECK(plain.name() == "changed");
    CHECK(plain.write("").error().code == SymbolErrorCode::OutOfRange);
}
