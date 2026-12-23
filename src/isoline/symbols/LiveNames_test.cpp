// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>

// Names, and the ways from one value to another, in running guests: what the evaluation of an expression is
// made of.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;

namespace
{

/// Finds a name where the guest has stopped.
using Find = std::function<Lookup(std::string_view)>;

/// Runs a guest up to the first stop at a line.
/// @param text What the line has in it.
/// @param look Is called at the stop.
void stopAt(std::string_view guest,
            std::string_view source,
            std::string_view text,
            std::function<void(Find const&)> const& look)
{
    auto live = LiveGuest { guest };
    live.breakAtLineWith(source, text);
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        if (stops++ > 0)
            return debug::Resume {};
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = live.symbols().stack(physical).front();
        // Of a frame without source nothing is known.
        auto const none =
            live.symbols().lookup({ .physicalFrame = frame.physicalFrame }, "x", physical.guest(0));
        CHECK_FALSE(none.value.has_value());
        CHECK(none.certainty == Certainty::Uncertain);
        look([&](std::string_view name) {
            return live.symbols().lookup(frame, name, physical.guest(frame.physicalFrame));
        });
        return debug::Resume {};
    };
    static_cast<void>(live.run());
    CHECK(stops > 0);
}

/// What was found, for a comparison: its text, behind a `?` if it is uncertain; `-` for none.
[[nodiscard]] std::string shown(Lookup const& found)
{
    return std::format("{}{}",
                       found.certainty == Certainty::Uncertain ? "?" : "",
                       found.value.has_value() ? found.value->text() : "-");
}

[[nodiscard]] AnyNumber numberOf(Lookup const& found)
{
    REQUIRE(found.value.has_value());
    auto const number = found.value->number();
    REQUIRE(number.has_value());
    return *number;
}

[[nodiscard]] Value valueOf(Lookup const& found)
{
    REQUIRE(found.value.has_value());
    return *found.value;
}

} // namespace

TEST_CASE("LiveNames.theInnermostVariableIsMeant")
{
    stopAt("scalars-o0-v4", "scalars.c", "// stop: shadowed-inner", [](Find const& find) {
        CHECK(shown(find("value")) == "300");
        CHECK(shown(find("result")) == "2");
        CHECK(shown(find("late")) == "not yet declared");
        CHECK(shown(find("globalCounter")) == "41");
        CHECK(shown(find("::globalCounter")) == "41");
        CHECK(shown(find("::value")) == "-");
        CHECK(shown(find("LevelHigh")) == "LevelHigh");
        CHECK(numberOf(find("LevelHigh")) == AnyNumber { 5 });
        CHECK(numberOf(find("LevelLow")) == AnyNumber { -1 });
        CHECK(shown(find("Level::LevelHigh")) == "LevelHigh");
        CHECK(valueOf(find("LevelHigh")).typeName() == "Level");
        CHECK(valueOf(find("LevelHigh")).write("0").error().code == SymbolErrorCode::NotWritable);
        for (auto const* const none:
             { "nothing", "", "::", "Level", "value::", "value()", "Other::LevelHigh" })
        {
            CAPTURE(none);
            CHECK(shown(find(none)) == "-");
        }
    });
    stopAt("scalars-o0-v4", "scalars.c", "// stop: shadowed-middle", [](Find const& find) {
        CHECK(shown(find("value")) == "20");
    });
    stopAt("scalars-o0-v4", "scalars.c", "// stop: shadowed-outer", [](Find const& find) {
        CHECK(shown(find("value")) == "1");
    });
    stopAt("scalars-o0-v4", "scalars.c", "// stop: counted", [](Find const& find) {
        CHECK(shown(find("calls")) == "11");
    });
}

TEST_CASE("LiveNames.membersOfTheObjectAreNearerThanWhatIsAroundItsType")
{
    stopAt("shapes-o0-v4", "shapes.cpp", "// stop: member\n", [](Find const& find) {
        CHECK(shown(find("scale")) == "3");
        CHECK(shown(find("x")) == "10");
        // Of a base.
        CHECK(shown(find("id")) == "5");
        CHECK(shown(find("count")) == "2");
        CHECK(shown(find("Point::count")) == "2");
        CHECK(shown(find("geometry::Point::count")) == "2");
        CHECK(shown(find("Color::Green")) == "Green");
        // `enum class` names its enumerators, and another enumeration need not.
        CHECK(shown(find("Green")) == "-");
        CHECK(shown(find("Write")) == "Write");
        CHECK(shown(find("Access::Write")) == "Write");
        CHECK(numberOf(find("Access::Execute")) == AnyNumber { 4U });
        CHECK(shown(valueOf(find("this")).child("*").value->child("x")) == "10");
    });
}

TEST_CASE("LiveNames.whatOnlyAUsingBringsIsUncertain")
{
    // The function is in a namespace without a name, and `using geometry::Color` does not say so there.
    stopAt("shapes-o0-v4", "shapes.cpp", "// stop: fields", [](Find const& find) {
        auto const found = find("Color::Blue");
        CHECK(shown(found) == "?Blue");
        CHECK(found.detail.contains("geometry::Color::Blue"));
        CHECK(shown(find("geometry::Color::Blue")) == "Blue");
        CHECK(shown(find("color")) == "Green");
        CHECK(numberOf(find("color")) == AnyNumber { 1 });
        // A member of a type is not found without it.
        CHECK(shown(find("count")) == "-");
    });
}

TEST_CASE("LiveNames.numbersElementsAndAddresses")
{
    stopAt("scalars-o0-v4", "scalars.c", "// stop: pointers", [](Find const& find) {
        CHECK(numberOf(find("target")) == AnyNumber { 7 });
        CHECK(numberOf(find("globalWide")) == AnyNumber { std::numeric_limits<uint64_t>::max() });
        CHECK(numberOf(find("none")) == AnyNumber { Address {} });
        auto const target = valueOf(find("target"));
        REQUIRE(target.address().has_value());
        CHECK(numberOf(find("pointer")) == AnyNumber { Address { *target.address() } });
        CHECK(numberOf(find("untyped")) == AnyNumber { Address { *target.address() } });

        auto const pointer = valueOf(find("pointer"));
        CHECK(shown(pointer.child("*")) == "7");
        CHECK(pointer.element(0).value().text() == "7");
        CHECK(pointer.element(-1).value().address() == *target.address() - 4);
        CHECK(pointer.element(-1).value().name() == "[-1]");
        CHECK_FALSE(pointer.element(std::numeric_limits<int64_t>::min()).has_value());
        CHECK_FALSE(valueOf(find("none")).element(0).has_value());
        CHECK_FALSE(valueOf(find("untyped")).element(0).has_value());
        CHECK_FALSE(target.element(0).has_value());
        CHECK_FALSE(shown(pointer.child("other")) != "-");

        CHECK(valueOf(find("text")).quoted(3) == QuotedString { R"(a \")", TextExtent::Cut });
        CHECK(valueOf(find("text")).quoted(100).value().extent == TextExtent::Whole);
        CHECK(valueOf(find("buffer")).quoted(100) == QuotedString { "abc", TextExtent::Whole });
        for (auto const* const none: { "pointer", "none", "untyped", "target", "numbers" })
        {
            CAPTURE(none);
            CHECK_FALSE(valueOf(find(none)).quoted(100).has_value());
        }

        // What a pointer leads to may be an array, whose size it does not say.
        CHECK(valueOf(find("text")).element(2).value().text() == "34 '\"'");
        auto const numbers = valueOf(find("numbers"));
        CHECK(shown(numbers.child("[2]")) == "30");
        CHECK(shown(numbers.child("[3]")) == "-");
        CHECK(shown(numbers.child("[02]")) == "-");
        CHECK(numbers.element(1).value().text() == "20");
        CHECK_FALSE(numbers.element(3).has_value());
        CHECK_FALSE(numbers.element(-1).has_value());
        CHECK_FALSE(numbers.number().has_value());
        CHECK(shown(valueOf(find("globalGrid")).child("[1]").value->child("[2]")) == "6");
        CHECK(shown(valueOf(find("globalHead")).child("next").value->child("*").value->child("value"))
              == "2");
    });
}

TEST_CASE("LiveNames.ofFormattedValues")
{
    stopAt("containers-o0-v4", "containers.cpp", "// stop: locals", [](Find const& find) {
        // An element by its index, and what a key leads to by the key's text.
        CHECK(shown(valueOf(find("localVector")).child("[1]")) == "50");
        CHECK(shown(valueOf(find("localVector")).child("[2]")) == "-");
        CHECK(shown(valueOf(find("localDeque")).child("[2]")) == "6");
        CHECK(shown(valueOf(find("localList")).child("[1]")) == "4");
        CHECK(shown(valueOf(find("localMap")).child("[9]")) == R"("i")");
        CHECK(shown(valueOf(find("localMap")).child("[0]")) == "-");
        CHECK(shown(valueOf(find("localUnorderedMap")).child(R"(["two"])")) == "2");
        // Of equal keys the first.
        CHECK(shown(valueOf(find("localMultiMap")).child("[4]")) == "40");
        CHECK(shown(valueOf(find("localPair")).child("first")) == "2");
        // Only of a pointer or an array.
        CHECK_FALSE(valueOf(find("localVector")).element(0).has_value());
        // What the rule hides is there by its own name.
        CHECK(
            numberOf(valueOf(find("localVector")).child("__layout_").value->child("__begin_"))
            == AnyNumber { Address { valueOf(find("localVector")).child("[0]").value->address().value() } });
        CHECK_FALSE(valueOf(find("localVector")).child("size").value.has_value());

        // What may be empty is not what is in it: an optional 0 is not false.
        CHECK_FALSE(valueOf(find("localOptional")).number().has_value());
        CHECK(numberOf(valueOf(find("localOptional")).child("*")) == AnyNumber { 6 });
        CHECK(shown(valueOf(find("emptyLocalOptional")).child("*")) == "-");
        CHECK(shown(valueOf(find("localUnexpected")).child("*")) == "-");
        CHECK_FALSE(valueOf(find("emptyLocalOptional")).number().has_value());
        CHECK_FALSE(valueOf(find("localVector")).number().has_value());
        CHECK_FALSE(valueOf(find("localShortString")).number().has_value());
        auto const owner = valueOf(find("localUniquePointer"));
        CHECK(shown(owner.child("*")) == "22");
        CHECK(owner.element(0).value().text() == "22");
        // A pointer that owns is a pointer, though its text is that of what it owns.
        CHECK(owner.number() == AnyNumber { Address { owner.child("*").value->address().value() } });
        auto const none = valueOf(find("emptyLocalUniquePointer"));
        CHECK(none.number() == AnyNumber { Address {} });
        CHECK(shown(none.child("*")) == "-");
        CHECK_FALSE(none.element(0).has_value());
        CHECK(valueOf(find("localVector")).address().has_value());
        // A string that text() cuts is given whole.
        CHECK(valueOf(find("localLongString")).quoted(100)
              == QuotedString { "another text too long to lie in the string itself", TextExtent::Whole });
        CHECK(valueOf(find("localLongString")).quoted(12)
              == QuotedString { "another text", TextExtent::Cut });
        CHECK(valueOf(find("emptyLocalString")).quoted(1) == QuotedString { "", TextExtent::Whole });
        CHECK(valueOf(find("localShortString")).quoted(100).value().text == R"(local \"text\")");
        CHECK_FALSE(valueOf(find("localVector")).quoted(100).has_value());
        CHECK_FALSE(valueOf(find("localUnexpected")).quoted(100).has_value());
        CHECK_FALSE(valueOf(find("emptyLocalOptional")).quoted(100).has_value());
        CHECK(valueOf(find("localVariant")).quoted(100) == QuotedString { "other", TextExtent::Whole });
        // The elements are formatted, too.
        CHECK(shown(valueOf(find("localStrings")).child("[0]")) == R"("d")");
        CHECK(shown(find("globalShortString")) == R"("hello")");
    });
}

TEST_CASE("LiveNames.anAddressIsAsWideAsTheModulesMemoryHasIt")
{
    CHECK(LiveGuest { "scalars-o0-v4" }.symbols().addressBits() == 32);
    CHECK(LiveGuest { "scalars-o0-v4-m64" }.symbols().addressBits() == 64);
    stopAt("scalars-o0-v4-m64", "scalars.c", "// stop: pointers", [](Find const& find) {
        auto const target = valueOf(find("target"));
        CHECK(numberOf(find("pointer")) == AnyNumber { Address { target.address().value() } });
        CHECK(numberOf(find("target")) == AnyNumber { 7 });
        CHECK(valueOf(find("pointer")).element(0).value().text() == "7");
    });
}
