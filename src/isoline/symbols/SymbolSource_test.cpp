// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/EmptySource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>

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

/// A source that lists files, and knows no more.
class Listed final: public testing::EmptySource
{
  public:
    explicit Listed(std::vector<std::string> files): _files { std::move(files) } {}
    [[nodiscard]] std::vector<std::string> files() override { return _files; }

  private:
    std::vector<std::string> _files;
};

} // namespace

TEST_CASE("SymbolSource.describesFailures")
{
    CHECK(describe(SymbolError { .code = SymbolErrorCode::NoCode })
          == "there is no code at this line or below it");
    CHECK(describe(SymbolError { .code = SymbolErrorCode::AmbiguousFile, .files = { "a/x.c", "b/x.c" } })
          == "several files have such a path: a/x.c, b/x.c");
    CHECK(describe(SymbolError { .code = SymbolErrorCode::Damaged, .detail = "the data ends too early" })
          == "the debug information is damaged: the data ends too early");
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

TEST_CASE("SymbolSource.framesAreOneAtOneDepthInOneCopy")
{
    auto const caller = LogicalFrame { .function = "run", .ranges = { { 0, 90 } } };
    auto const frame = LogicalFrame {
        .function = "f", .inlineDepth = 1, .ranges = { { 10, 20 } }, .token = { .first = 1, .second = 10 }
    };
    // Where it stands does not matter.
    auto moved = frame;
    moved.position = SourcePosition { .path = "a.cpp", .line = 7 };
    moved.token.second = 12;
    auto otherCopy = frame;
    otherCopy.ranges = { { 30, 40 } };
    auto otherFunction = frame;
    otherFunction.function = "g";
    auto const stack = std::vector { frame, caller };
    CHECK(isSameFrame(stack, std::vector { moved, caller }));
    CHECK_FALSE(isSameFrame(stack, std::vector { otherCopy, caller }));
    CHECK_FALSE(isSameFrame(stack, std::vector { otherFunction, caller }));
    CHECK_FALSE(isSameFrame(stack, std::vector { frame, caller, caller }));
    CHECK_FALSE(isSameFrame({}, {}));
}

TEST_CASE("SymbolSource.aSourceNeedNotAnswerForManyByItself")
{
    auto guest = testing::LiveGuest { "linked-o0-v5" };
    auto& symbols = guest.symbols();
    for (auto const path: { "/guest/linked.cpp",
                            "/home/me/linked.hpp",
                            "/x/guest/linked.cpp",
                            "linked-other.cpp",
                            "/other.cpp",
                            "" })
    {
        CAPTURE(path);
        auto const fit = symbols.fitOf(path);
        REQUIRE(fit.has_value());
        // A list of files alone cannot say that a file is not there.
        auto listed = *fit;
        if (listed.sharedParts == 0)
            listed.sharedParts.reset();
        CHECK(symbols.ISymbolSource::fitOf(path) == listed);
    }
    // Nor of many places where each is, which a source that can walks its lines for once.
    auto places = std::vector<isoline::debug::CodeLocation> {};
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto const imported =
        static_cast<uint32_t>(map.module().importedCount(isoline::binary::ExternKind::Func));
    for (auto const index: std::views::iota(std::size_t { 0 }, map.module().code.size()))
        for (auto const offset: map.module().code[index].instructionOffsets)
            places.push_back({ .function = imported + static_cast<uint32_t>(index), .offset = offset });
    auto const positions = symbols.positionsOf(places);
    CHECK(positions == symbols.ISymbolSource::positionsOf(places));
    CHECK(std::ranges::any_of(positions, [](auto const& each) { return each.has_value(); }));

    CHECK(symbols.fitOf("/x/guest/linked.cpp")
          == FileFit { .sharedParts = 2, .files = { "/guest/linked.cpp" } });
}

TEST_CASE("SymbolSource.theFitAmongFilesKeepsTheirNamesAndSaysWhatItCannotTell")
{
    auto source = Listed { { R"(C:\work\x.c)", "/a/./b/x.c", "/a/c/x.c", "/a/c/y.c" } };
    struct Row
    {
        std::string_view path;
        FileFit fit;
    };
    for (auto const& row:
         std::vector<Row> { { "c:/work/x.c", { FileFit::SamePath, { R"(C:\work\x.c)" } } },
                            { "/a/b/x.c", { FileFit::SamePath, { "/a/./b/x.c" } } },
                            { "/z/c/x.c", { 2, { "/a/c/x.c" } } },
                            { "/z/x.c", { 1, { "/a/./b/x.c", "/a/c/x.c", R"(C:\work\x.c)" } } },
                            // Among files that were left out there may be one.
                            { "/a/z.c", {} },
                            { "", {} } })
    {
        CAPTURE(row.path);
        CHECK(source.ISymbolSource::fitOf(row.path) == row.fit);
    }
    CHECK(normalizedPath(R"(c:\work\.\a\..\x.c)") == "C:/work/x.c");
}
