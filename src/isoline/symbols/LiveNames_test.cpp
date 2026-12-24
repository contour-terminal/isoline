// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/FormatterRules.hpp>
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

TEST_CASE("LiveNames.aUsingBringsATypeWithItsEnumerators")
{
    // The function is in a namespace without a name, and `using geometry::Color` is around it.
    stopAt("shapes-o0-v4", "shapes.cpp", "// stop: fields", [](Find const& find) {
        CHECK(shown(find("Color::Blue")) == "Blue");
        CHECK(shown(find("geometry::Color::Blue")) == "Blue");
        CHECK(shown(find("color")) == "Green");
        CHECK(numberOf(find("color")) == AnyNumber { uint8_t { 1 } });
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

namespace
{

/// What a name means at a stop of the guest `names`.
struct MeantRow
{
    std::string_view stop;
    std::string_view name;
    std::string_view atO0;  ///< shown(), where nothing is optimised.
    std::string_view value; ///< What C++ means, as Value::text() has it.
};

// Nearly every name is that of a global of the program, too, whose value is 100 and more.
constexpr auto Meant = std::to_array<MeantRow>({
    // Lambdas see the members of the object that they captured, and their captures.
    { "lambda", "count", "3", "3" },
    { "lambda", "part", "1", "1" },
    { "lambda", "own", "2", "2" },
    { "lambda", "more", "1", "1" },
    { "lambda", "plain", "3", "3" },
    { "lambda", "Large", "Large", "Large" },
    { "lambda", "shared", "300", "300" },
    // A constant that is used is not captured, and its place is in a frame that is not known.
    { "lambda", "limit", "?not available", "8" },
    { "lambda", "lost", "?not available", "" },
    { "lambda", "hidden", "102", "102" },
    { "nested-lambda", "count", "3", "3" },
    { "nested-lambda", "own", "2", "2" },
    { "nested-lambda", "most", "1", "1" },
    { "nested-lambda", "v", "9", "9" },
    // Statics and enumerators of a base, without an object.
    { "static-method", "shared", "300", "300" },
    { "static-method", "Base::shared", "300", "300" },
    { "static-method", "Derived::shared", "300", "300" },
    { "static-method", "Large", "Large", "Large" },
    { "static-method", "::shared", "106", "106" },
    { "static-method", "::Large", "Large", "Large" },
    { "static-method", "Small", "Small", "Small" },
    { "static-method", "step", "103", "103" },
    // The members of a union without a name are nearer than those of a base.
    { "method", "v", "9", "9" },
    { "method", "plain", "3", "3" },
    { "method", "shared", "300", "300" },
    { "method", "Large", "Large", "Large" },
    { "using-declaration", "step", "200", "200" },
    { "using-declaration", "::step", "103", "103" },
    { "using-directive", "far", "203", "203" },
    { "alias", "short_::far", "203", "203" },
    { "alias", "far", "?203", "" },
    // Clang does not tell the block of an enumeration.
    { "block", "only", "?only", "only" },
    { "block", "Small", "?Small", "Small" },
    { "closed-using", "step", "103", "103" },
    { "open-using", "step", "200", "200" },
    { "local-union", "hidden", "33", "33" },
    { "local-type", "count", "22", "22" },
    { "local-type", "picked", "?21", "21" },
    { "inlined", "count", "41", "41" },
    { "inlined", "Small", "?Small", "Small" },
    { "inlined", "step", "200", "200" },
    { "inlined", "part", "101", "101" },
    // The function is nearer, and it is no value.
    { "function-hides", "part", "-", "" },
    { "function-hides", "::part", "101", "101" },
    { "declared-behind", "only", "?5", "108" },
    { "declared-behind", "::only", "108", "108" },
    { "other-source", "elsewhere", "6", "6" },
    { "other-source", "::elsewhere", "109", "109" },
    { "other-source", "split::elsewhere", "6", "6" },
    { "other-source", "Counted::total", "61", "61" },
    { "other-source", "total", "110", "110" },
    { "other-source", "onlyElsewhere", "62", "62" },
    { "other-source", "ownOfOther", "?-", "" },
    { "other-source", "nothing", "-", "" },
    { "other-source", "inHeader", "71", "71" },
    { "nested-type", "deep", "32", "32" },
    { "nested-type", "Medium", "Medium", "Medium" },
    { "nested-type", "::deep", "111", "111" },
    { "function-template", "value", "8", "8" },
    { "function-template", "::value", "115", "115" },
    { "class-template", "room", "9", "9" },
    { "class-template", "kept", "5", "5" },
    { "class-template", "T", "-", "" },
    { "member-template", "value", "10", "10" },
    { "member-template", "room", "9", "9" },
    { "directive-around", "brought", "201", "201" },
    { "directive-around", "Mode::On", "On", "On" },
    { "directive-around", "inner::far", "203", "203" },
    { "directive-around", "On", "-", "" },
});

} // namespace

TEST_CASE("LiveNames.whatIsNearerHidesTheGlobalsOfTheProgram")
{
    auto last = std::string_view {};
    for (auto const& row: Meant)
    {
        if (row.stop == last)
            continue;
        last = row.stop;
        stopAt("names-o0-v4", "names.cpp", std::format("// stop: {}\n", last), [last](Find const& find) {
            for (auto const& each: Meant)
            {
                if (each.stop != last)
                    continue;
                auto const found = find(each.name);
                CAPTURE(last, each.name, found.detail);
                CHECK(shown(found) == each.atO0);
                CHECK((found.certainty == Certainty::Uncertain) == !found.detail.empty());
            }
        });
    }
}

TEST_CASE("LiveNames.anOptimisedProgramGivesNoWrongVariableForCertain")
{
    auto last = std::string_view {};
    for (auto const& row: Meant)
    {
        if (row.stop == last)
            continue;
        last = row.stop;
        stopAt("names-o2-v5", "names.cpp", std::format("// stop: {}\n", last), [last](Find const& find) {
            for (auto const& each: Meant)
            {
                if (each.stop != last)
                    continue;
                auto const found = find(each.name);
                auto const text = shown(found);
                CAPTURE(last, each.name, found.detail, text);
                CHECK((found.certainty == Certainty::Uncertain || text == each.value
                       || text == "not available" || (each.value.empty() && text == "-")));
            }
        });
    }
}

TEST_CASE("LiveNames.membersOfClassesThatAnotherFileDescribes")
{
    struct Row
    {
        std::string_view stop;
        std::string_view name;
        std::string_view shown;
    };
    // Each name of a member is that of a global, too.
    static constexpr auto Rows = std::to_array<Row>({
        { "method", "sides", "3" },
        { "method", "weight", "40" },
        // Of a member that is named with its class nobody looks for the object.
        { "method", "Shape::weight", "?-" },
        { "method", "::sides", "100" },
        { "method", "outside", "105" },
        { "method", "kind", "Solid" },
        { "method", "Flat", "Flat" },
        { "method", "Kind::Flat", "Flat" },
        { "method", "result", "6" },
        { "method", "area", "-" },
        { "derived", "radius", "5" },
        { "derived", "sides", "3" },
        { "derived", "Flat", "Flat" },
        { "derived", "outside", "105" },
        { "of-homed", "extra", "9" },
        { "of-homed", "number", "11" },
        { "of-homed", "twice", "22" },
        { "of-homed", "::number", "102" },
        { "of-homed", "outside", "105" },
        { "objects", "drawn::Shape::Flat", "Flat" },
    });
    auto last = std::string_view {};
    for (auto const& row: Rows)
    {
        if (row.stop == last)
            continue;
        last = row.stop;
        stopAt("homed-o0-v5", "homed.cpp", std::format("// stop: {}\n", last), [last](Find const& find) {
            for (auto const& each: Rows)
            {
                if (each.stop != last)
                    continue;
                auto const found = find(each.name);
                CAPTURE(last, each.name, found.detail);
                CHECK(shown(found) == each.shown);
            }
        });
    }
}

TEST_CASE("LiveNames.whatAPointerToATypeOfAnotherFileLeadsTo")
{
    stopAt("homed-o0-v5", "homed.cpp", "// stop: objects\n", [](Find const& find) {
        auto const target = valueOf(find("hidden")).child("*").value;
        REQUIRE(target.has_value());
        CHECK(shown(target->child("secret")) == "77");
        auto const list = valueOf(find("list"));
        CHECK(list.typeName() == "std::vector<drawn::Homed>");
        CHECK(shown(list.child("[1]").value->child("twice")) == "4");
        CHECK(shown(valueOf(find("round")).child("radius")) == "5");
    });
}

TEST_CASE("LiveNames.whichEnumeratorIsMeant")
{
    stopAt("names-o0-v4", "names.cpp", "// stop: static-method", [](Find const& find) {
        CHECK(numberOf(find("Large")) == AnyNumber { 50U });
        CHECK(numberOf(find("::Large")) == AnyNumber { 2U });
        CHECK(numberOf(find("Derived::Large")) == AnyNumber { 50U });
    });
    stopAt("names-o0-v4", "names.cpp", "// stop: block", [](Find const& find) {
        CHECK(numberOf(find("only")) == AnyNumber { 3U });
        CHECK(find("only").detail.contains("which block"));
        CHECK(numberOf(find("::Small")) == AnyNumber { 1U });
    });
}

TEST_CASE("LiveNames.theThisOfALambdaIsTheObject")
{
    auto object = std::optional<AnyNumber> {};
    stopAt("names-o0-v4", "names.cpp", "// stop: method", [&](Find const& find) {
        object = numberOf(find("this"));
    });
    for (auto const* const lambda: { "// stop: lambda", "// stop: nested-lambda" })
        stopAt("names-o0-v4", "names.cpp", lambda, [&](Find const& find) {
            CAPTURE(lambda);
            CHECK(shown(valueOf(find("this")).child("*").value->child("count")) == "3");
            CHECK(find("this").certainty == Certainty::Certain);
            CHECK(numberOf(find("this")) == object);
        });
}

TEST_CASE("LiveNames.aVariableHasNoValueOnTheLineThatDeclaresIt")
{
    stopAt("names-o0-v4", "names.cpp", "// stop: declaration", [](Find const& find) {
        CHECK(find("level").certainty == Certainty::Uncertain);
        CHECK(find("level").detail.contains("has not run yet"));
        CHECK(shown(find("argument")) == "1");
    });
}

TEST_CASE("LiveNames.whatOtherOptionsDoToNames")
{
    // Shows the object by a member of another name.
    auto const rules = FormatterRules::read(R"({ "version": 1, "rules": [ { "type": "Derived", "variants": [
        { "fields": { "members": [ { "name": "renamed", "path": "count" } ] } } ] } ] })");
    REQUIRE(rules.has_value());
    auto live = LiveGuest { "names-o0-v4" };
    live.breakAtLineWith("names.cpp", "// stop: method\n");
    auto stops = 0;
    live.onStopped = [&](debug::PausedGuest& paused) {
        ++stops;
        auto physical = PausedGuestStack { paused, live.module() };
        auto const found = [&](SymbolOptions options, std::string_view name) {
            auto const source =
                DwarfSymbols::create(debug::CodeMap::of(live.module()).value(), std::move(options)).value();
            auto const frame = source->stack(physical).front();
            return shown(source->lookup(frame, name, physical.guest(frame.physicalFrame)));
        };
        // What a rule calls a child is no member.
        auto const formatters = Formatters { .user = { *rules } };
        CHECK(found({ .formatters = formatters }, "renamed") == "-");
        CHECK(found({ .formatters = formatters }, "count") == "3");
        // Names that were not all read.
        CHECK(found({ .nameBudget = 64 }, "nothing") == "?-");
        CHECK(found({ .nameBudget = 64 }, "count") == "3");
        CHECK(found({}, "nothing") == "-");
        return debug::Resume {};
    };
    static_cast<void>(live.run());
    CHECK(stops == 1);
}
