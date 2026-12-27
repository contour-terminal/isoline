// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/testing/EmptySource.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>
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
    // A value without a formatter is its own raw form.
    CHECK(formatted.raw().isSameAs(plain));
    CHECK_FALSE(formatted.raw().isSameAs(formatted));
    CHECK(plain.raw().isSameAs(plain));

    // A copy is the same value.
    auto copies = std::vector { plain, formatted };
    CHECK(copies.front().write("changed").has_value());
    CHECK(plain.name() == "changed");
    CHECK(plain.write("").error().code == SymbolErrorCode::OutOfRange);
}

namespace
{

/// A value with children that end in some way, which knows none of what a source need not know.
class Counted final: public Named
{
  public:
    /// @param total How many children there are; each is its number.
    /// @param end Why there are no more.
    /// @param atOnce How many are given together at most.
    Counted(uint64_t total, WalkEnd end, uint32_t atOnce = 7):
        Named { "counted" }, _total { total }, _end { end }, _atOnce { atOnce }
    {
    }

    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        auto const last = std::min<uint64_t>(_total, first + std::min(count, _atOnce));
        auto result = Children { .end = last == _total ? _end : WalkEnd::PageFull };
        for (auto const index: std::views::iota(std::min(first, last), last))
            result.values.emplace_back(std::make_shared<Named>(std::to_string(index)));
        return result;
    }

  private:
    uint64_t _total;
    WalkEnd _end;
    uint32_t _atOnce;
};

/// One whose children have the names given.
class Keyed final: public Named
{
  public:
    explicit Keyed(std::vector<std::string> names): Named { "keyed" }, _names { std::move(names) } {}

    [[nodiscard]] Children children(uint64_t first, uint32_t count) override
    {
        auto result =
            Children { .end = first + count < _names.size() ? WalkEnd::PageFull : WalkEnd::Complete };
        for (auto const& name: _names | std::views::drop(first) | std::views::take(count))
            result.values.emplace_back(std::make_shared<Named>(name));
        return result;
    }

  private:
    std::vector<std::string> _names;
};

/// A source that has scopes and their variables, and else nothing.
class Plain final: public ISymbolSource
{
  public:
    std::vector<Value> scopesOfFrames; ///< Each with the variables of a scope as its children.

    [[nodiscard]] std::vector<std::string> files() override { return {}; }
    [[nodiscard]] std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view /*path*/, std::span<uint32_t const> /*lines*/) override
    {
        return {};
    }
    [[nodiscard]] std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view /*name*/) override
    {
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction } };
    }
    [[nodiscard]] std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view /*path*/, uint32_t /*firstLine*/, uint32_t /*lastLine*/) override
    {
        return {};
    }
    [[nodiscard]] std::optional<SourcePosition> positionOf(
        isoline::debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<LogicalFrame> stack(IStack& /*physical*/) override { return {}; }
    [[nodiscard]] std::optional<isoline::debug::OffsetRange> prologueAt(
        isoline::debug::CodeLocation const& /*where*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] StepPlan stepPlan(LogicalFrame const& /*frame*/,
                                    isoline::debug::CodeLocation const& /*where*/,
                                    isoline::debug::ResumeKind /*kind*/) override
    {
        return {};
    }
    [[nodiscard]] std::optional<StepPlan> finishStep(isoline::debug::CodeLocation const& /*where*/,
                                                     isoline::debug::ResumeKind /*kind*/,
                                                     SteppedFrame /*frame*/) override
    {
        return std::nullopt;
    }
    [[nodiscard]] std::vector<Scope> scopes(LogicalFrame const& /*frame*/) override
    {
        auto result = std::vector<Scope>(scopesOfFrames.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, result.size()))
            result[index].token.first = index;
        return result;
    }
    [[nodiscard]] Children variables(LogicalFrame const& /*frame*/,
                                     Scope const& scope,
                                     IGuest& /*guest*/,
                                     uint64_t first,
                                     uint32_t count) override
    {
        return scopesOfFrames.at(static_cast<std::size_t>(scope.token.first)).children(first, count);
    }
};

} // namespace

TEST_CASE("SymbolSource.aValueThatKnowsNoMoreFindsItsChildrenByAWalk")
{
    auto const whole = Value { std::make_shared<Counted>(20, WalkEnd::Complete) };
    CHECK(whole.child("19").value.value().name() == "19");
    CHECK(whole.child("19").certainty == Certainty::Certain);
    CHECK_FALSE(whole.child("20").value.has_value());
    CHECK(whole.child("20").certainty == Certainty::Certain);
    CHECK_FALSE(whole.number().has_value());
    CHECK_FALSE(whole.element(0).has_value());
    CHECK_FALSE(whole.quoted(9).has_value());
    CHECK(whole.numberRole() == NumberRole::Plain);
    CHECK_FALSE(whole.address().has_value());

    // Where the walk broke off there may be one.
    auto const broken = Value { std::make_shared<Counted>(20, WalkEnd::Cycle) };
    CHECK(broken.child("19").certainty == Certainty::Certain);
    CHECK(broken.child("20").certainty == Certainty::Uncertain);
    CHECK(broken.child("20").detail == "the elements lead in a circle");
    auto const stuck = Value { std::make_shared<Counted>(20, WalkEnd::PageFull) };
    CHECK(stuck.child("20").certainty == Certainty::Uncertain);
    CHECK_FALSE(stuck.child("20").detail.empty());

    auto const endless = Value { std::make_shared<Named>("endless") };
    CHECK(endless.child("9999").value.has_value());
    CHECK_FALSE(endless.child("10000").value.has_value());
    CHECK(endless.child("10000").certainty == Certainty::Uncertain);
    CHECK(endless.child("10000").detail.contains("10000"));
}

TEST_CASE("SymbolSource.aSourceThatKnowsNoMoreFindsNamesInItsScopes")
{
    auto const scope = [](uint64_t total, WalkEnd end) {
        return Value { std::make_shared<Counted>(total, end) };
    };
    auto guest = isoline::symbols::testing::FakeGuest {};
    auto source = Plain {};
    CHECK_FALSE(source.lookup({}, "3", guest).value.has_value());
    CHECK(source.addressBits() == 32);
    CHECK(source.languageOf({}) == SourceLanguage::Unknown);
    source.scopesOfFrames = { scope(5, WalkEnd::Complete), scope(9, WalkEnd::Complete) };
    CHECK(source.lookup({}, "3", guest).value.value().name() == "3");
    CHECK(source.lookup({}, "8", guest).value.value().name() == "8");
    CHECK(source.lookup({}, "8", guest).certainty == Certainty::Certain);
    CHECK_FALSE(source.lookup({}, "9", guest).value.has_value());
    CHECK(source.lookup({}, "9", guest).certainty == Certainty::Certain);

    // The first scope may have it, too, which would be the one that is meant.
    source.scopesOfFrames.front() = scope(5, WalkEnd::StepLimit);
    CHECK(source.lookup({}, "3", guest).certainty == Certainty::Certain);
    CHECK(source.lookup({}, "8", guest).value.value().name() == "8");
    CHECK(source.lookup({}, "8", guest).certainty == Certainty::Uncertain);
    CHECK(source.lookup({}, "8", guest).detail == "stopped after too many steps");
    CHECK(source.lookup({}, "9", guest).certainty == Certainty::Uncertain);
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

TEST_CASE("SymbolSource.aKeyWhoseNameIsCutMayBeTheOneMeant")
{
    auto const map = Value { std::make_shared<Keyed>(
        std::vector<std::string> { R"(["short"])", R"(["a long"...])", "size" }) };
    CHECK(map.child(R"(["short"])").certainty == Certainty::Certain);
    CHECK_FALSE(map.child(R"(["a long key"])").value.has_value());
    CHECK(map.child(R"(["a long key"])").certainty == Certainty::Uncertain);
    // The one that is cut may be on an earlier page.
    auto names = std::vector<std::string>(250, "other");
    names.front() = R"(["a long"...])";
    CHECK(Value { std::make_shared<Keyed>(names) }.child(R"(["a long key"])").certainty
          == Certainty::Uncertain);
    CHECK(map.child(R"(["a long key"])").detail == "it may be one whose name is cut");
    // What is no key is not cut.
    CHECK(map.child("other").certainty == Certainty::Certain);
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
