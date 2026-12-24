// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/NameSearch.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/detail/VariableSource.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

// What a name means, in programs made by hand: each variable is a constant, whose number tells which it is.

namespace dwarf = isoline::dwarf;
using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using dwarf::At;
using dwarf::Tag;

namespace
{

/// Adds a variable that is a constant.
uint32_t constant(Description& made, std::string_view name, uint32_t type, int64_t value)
{
    return made.add(Tag::Variable, { named(name), ofType(type), negative(At::ConstValue, value) });
}

/// Finds names in a function.
class Searched
{
  public:
    /// @param description The program, which must outlive this object.
    /// @param limits What an index of names may take.
    /// @param allUnits What an index over all units has; null for none.
    /// @param allTypes What it has of types; null for none.
    explicit Searched(Description& description,
                      detail::NameLimits const& limits = {},
                      detail::AskAllUnits allUnits = nullptr,
                      detail::AskForTypes allTypes = nullptr):
        _info { description.open() }, _source { _info,
                                                limits,
                                                SymbolOptions {}.locationBudget,
                                                nullptr,
                                                {},
                                                std::move(allUnits),
                                                std::move(allTypes) }
    {
    }

    /// Looks a name up.
    /// @param scope The function, or the copy of an inlined one.
    /// @param function The function whose code it is.
    /// @param standing The line and the files of the frame.
    [[nodiscard]] Lookup find(std::string_view name,
                              uint32_t scope,
                              std::optional<uint32_t> function = {},
                              uint32_t line = 0)
    {
        auto const frame = LogicalFrame {
            .position = SourcePosition { .path = "a.cpp", .line = line },
            .token = detail::tokenOf({ .scope = scope, .function = function.value_or(scope), .pc = 0x10 })
        };
        return _source.lookup(frame, { .files = { 1 } }, name, _guest);
    }

    /// The same as a text: the value's, behind a `?` if it is uncertain; `-` for none.
    [[nodiscard]] std::string shown(std::string_view name,
                                    uint32_t scope,
                                    std::optional<uint32_t> function = {},
                                    uint32_t line = 0)
    {
        auto const found = find(name, scope, function, line);
        CHECK((found.certainty == Certainty::Uncertain) == !found.detail.empty());
        return std::format("{}{}",
                           found.certainty == Certainty::Uncertain ? "?" : "",
                           found.value.has_value() ? found.value->text() : "-");
    }

  private:
    dwarf::DebugInfo _info;
    FakeGuest _guest;
    detail::VariableSource _source;
};

} // namespace

TEST_CASE("NameSearch.goesFromTheFunctionOutwards", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    constant(made, "outer", integer, 2);
    made.begin(Tag::Namespace, { named("a") });
    constant(made, "x", integer, 3);
    made.begin(Tag::Namespace, { named("b") });
    constant(made, "x", integer, 4);
    constant(made, "beside", integer, 5);
    made.end();
    auto const inA = made.add(Tag::Subprogram, { named("f") });
    made.end();
    // A namespace is one, wherever it is opened.
    made.begin(Tag::Namespace, { named("a") });
    made.begin(Tag::Namespace, { named("b") });
    auto const inB = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    made.end();
    auto const definition = made.add(Tag::Subprogram, { refers(At::Specification, inB) });
    auto const atRoot = made.add(Tag::Subprogram, { named("main") });
    auto searched = Searched { made };

    CHECK(searched.shown("x", definition) == "4");
    CHECK(searched.shown("x", inA) == "3");
    CHECK(searched.shown("x", atRoot) == "1");
    CHECK(searched.shown("outer", definition) == "2");
    CHECK(searched.shown("::x", definition) == "1");
    CHECK(searched.shown("::a::x", definition) == "3");
    CHECK(searched.shown("a::x", definition) == "3");
    CHECK(searched.shown("b::x", inA) == "4");
    CHECK(searched.shown("a::b::x", atRoot) == "4");
    // By `using namespace` alone, of which the debug information says nothing here.
    CHECK(searched.shown("beside", atRoot) == "?5");
    CHECK(searched.find("beside", atRoot).detail.contains("a::b::beside"));
    CHECK(searched.shown("b::x", atRoot) == "?4");
    CHECK(searched.shown("::b::x", atRoot) == "-");
    CHECK(searched.shown("c::x", atRoot) == "-");
}

TEST_CASE("NameSearch.needsNoNamesThatCxxDoesNotAskFor", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    made.begin(Tag::Namespace, {});
    constant(made, "hidden", integer, 1);
    made.end();
    made.begin(Tag::Namespace, { named("std") });
    made.begin(Tag::Namespace, { named("__2"), flag(At::ExportSymbols) });
    constant(made, "limit", integer, 2);
    made.end();
    made.end();
    auto const enumerator = [&](std::string_view name, int64_t value) {
        made.add(Tag::Enumerator, { named(name), negative(At::ConstValue, value) });
    };
    made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    enumerator("Nameless", 3);
    made.end();
    made.begin(Tag::EnumerationType,
               { named("State"), ofType(integer), number(At::ByteSize, 4), flag(At::EnumClass) });
    enumerator("Running", 4);
    // Of a language whose enumerations have more in them.
    made.add(Tag::Subprogram, { named("Running") });
    made.end();
    made.begin(Tag::EnumerationType, { named("Damaged"), ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Unknown") });
    made.end();
    made.add(Tag::EnumerationType, { named("Forward"), flag(At::Declaration) });
    auto const first = made.begin(Tag::Subprogram, { named("first") });
    made.begin(Tag::EnumerationType, { named("Local"), ofType(integer), number(At::ByteSize, 4) });
    enumerator("InFirst", 5);
    enumerator("Nameless", 6);
    made.end();
    made.end();
    auto const second = made.add(Tag::Subprogram, { named("first") });
    auto searched = Searched { made };

    CHECK(searched.shown("hidden", first) == "1");
    CHECK(searched.shown("std::limit", first) == "2");
    CHECK(searched.shown("std::__2::limit", first) == "2");
    CHECK(searched.shown("Nameless", second) == "Nameless");
    CHECK(searched.find("Nameless", second).value.value().number() == AnyNumber { 3 });
    CHECK(searched.shown("State::Running", first) == "Running");
    CHECK(searched.shown("Running", first) == "-");
    CHECK(searched.shown("Unknown", first) == "not available");
    // Those of a function are nearer in it, and unknown in another, though that has its name.
    CHECK(searched.find("Nameless", first).value.value().number() == AnyNumber { 6 });
    CHECK(searched.shown("Local::InFirst", first) == "InFirst");
    CHECK(searched.shown("InFirst", second) == "-");
}

TEST_CASE("NameSearch.saysWhereSeveralAreMeant", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "both", integer, 1);
    made.begin(Tag::Namespace, {});
    constant(made, "both", integer, 2);
    made.end();
    auto const inType = [&](std::string_view type, int64_t value) {
        made.begin(Tag::StructureType, { named(type), number(At::ByteSize, 1) });
        auto const member = made.add(
            Tag::Variable, { named("shared"), ofType(integer), flag(At::Declaration), flag(At::External) });
        auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
        made.end();
        made.add(Tag::Variable, { refers(At::Specification, member), negative(At::ConstValue, value) });
        return method;
    };
    auto const ofInt = inType("Box<int>", 3);
    static_cast<void>(inType("Box<char>", 4));
    auto const plain = made.add(Tag::Subprogram, { named("main") });
    auto searched = Searched { made };

    CHECK(searched.shown("both", plain) == "?1");
    CHECK(searched.find("both", plain).detail.contains("2 of this name"));
    // In a function of one instance the other one is not meant.
    CHECK(searched.shown("shared", ofInt) == "3");
    CHECK(searched.shown("Box::shared", plain) == "?3");
    CHECK(searched.shown("shared", plain) == "-");
}

TEST_CASE("NameSearch.aVariableTheCompilerLeftOutMayBeTheOneMeant", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const origin = made.begin(Tag::Subprogram, { named("inlined"), number(At::Inline, 1) });
    auto const variable = [&](Tag tag, std::string_view name) {
        return made.add(tag, { named(name), ofType(integer) });
    };
    auto const argument = variable(Tag::FormalParameter, "argument");
    auto const kept = variable(Tag::Variable, "kept");
    auto const both = variable(Tag::Variable, "both");
    made.begin(Tag::LexicalBlock, {});
    variable(Tag::Variable, "both");
    variable(Tag::Variable, "argument");
    variable(Tag::Variable, "statical");
    variable(Tag::Variable, "gone");
    made.end();
    made.end();
    constant(made, "statical", integer, 4);
    auto const outer = made.begin(Tag::Subprogram, { named("outer") });
    auto const copy = made.begin(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, origin) });
    auto const copied = [&](Tag tag, uint32_t from, int64_t value) {
        made.add(tag, { refers(At::AbstractOrigin, from), negative(At::ConstValue, value) });
    };
    copied(Tag::FormalParameter, argument, 1);
    copied(Tag::Variable, kept, 2);
    copied(Tag::Variable, both, 3);
    made.end();
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("kept", copy, outer) == "2");
    CHECK(searched.shown("both", copy, outer) == "?3");
    CHECK(searched.shown("argument", copy, outer) == "?1");
    CHECK(searched.shown("statical", copy, outer) == "?4");
    CHECK(searched.shown("gone", copy, outer) == "?not available");
    CHECK(searched.find("both", copy, outer).detail.contains("left out"));
    CHECK(searched.shown("statical", outer) == "4");
}

TEST_CASE("NameSearch.aVariableIsMeantFromItsDeclarationOn", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const declared = [&](std::string_view name, int64_t value, uint64_t line) {
        made.add(Tag::Variable,
                 { named(name),
                   ofType(integer),
                   negative(At::ConstValue, value),
                   number(At::DeclFile, 1),
                   number(At::DeclLine, line) });
    };
    constant(made, "x", integer, 1);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    declared("x", 2, 10);
    declared("alone", 3, 10);
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("x", function, {}, 9) == "1");
    // The line that declares it has not run, and there is another one.
    CHECK(searched.shown("x", function, {}, 10) == "?2");
    CHECK(searched.shown("alone", function, {}, 10) == "3");
    CHECK(searched.shown("x", function, {}, 11) == "2");
    CHECK(searched.shown("alone", function, {}, 9) == "3");
}

TEST_CASE("NameSearch.saysWhatItDidNotSearch", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const first = made.add(Tag::Subprogram, { named("first") });
    constant(made, "here", integer, 1);
    made.unit();
    constant(made, "there", made.integer(), 2);
    auto searched = Searched { made };
    CHECK(searched.shown("here", first) == "1");
    CHECK(searched.shown("there", first) == "?-");
    CHECK(searched.shown("here", 0) == "?-");
    CHECK(searched.shown("here", integer + 0x1000) == "?-");

    auto small = Searched { made, { .unitBytes = 8 } };
    CHECK(small.shown("here", first) == "?-");
}

TEST_CASE("NameSearch.membersAreNearerThanWhatIsAroundButNotThanWhatIsInside", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "outer", integer, 1);
    constant(made, "both", integer, 1);
    auto const type = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 8) });
    made.member("both", integer, 0);
    made.member("Local", integer, 4);
    made.end();
    auto const pointer = made.leading(Tag::PointerType, type);
    auto const method = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::FormalParameter,
             { named("this"), ofType(pointer), flag(At::Artificial), number(At::ConstValue, 0x40) });
    made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Local"), negative(At::ConstValue, 9) });
    made.end();
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("outer", method) == "1");
    CHECK(searched.shown("both", method) == "0");
    CHECK(searched.shown("::both", method) == "1");
    // Clang does not tell the block of the enumeration, which may be another one than the frame's.
    CHECK(searched.shown("Local", method) == "?Local");
}

TEST_CASE("NameSearch.aMemberIsMeantThoughTheObjectCannotBeRead", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "member", integer, 1);
    constant(made, "outer", integer, 2);
    auto const type = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    made.member("member", integer, 0);
    made.end();
    auto const forward = made.add(Tag::StructureType, { named("F"), flag(At::Declaration) });
    auto const methodOf = [&](uint32_t object) {
        auto const pointer = made.leading(Tag::PointerType, object);
        auto const method = made.begin(Tag::Subprogram, { named("f") });
        // The compiler kept no place for it.
        made.add(Tag::FormalParameter, { named("this"), ofType(pointer), flag(At::Artificial) });
        made.end();
        return method;
    };
    auto const known = methodOf(type);
    auto const unknown = methodOf(forward);
    // More members than are looked at.
    auto const huge = made.begin(Tag::StructureType, { named("Huge"), number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, detail::Types::MostMembers + 1))
        made.member("m", integer, 0);
    made.end();
    auto const toHuge = made.leading(Tag::PointerType, huge);
    auto const ofHuge = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::FormalParameter,
             { named("this"), ofType(toHuge), flag(At::Artificial), number(At::ConstValue, 0x40) });
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("member", known) == "?not available");
    CHECK(searched.find("member", known).detail == "it is a member, and `this` cannot be read");
    // The type has no such member, so this is what is around it.
    CHECK(searched.shown("outer", known) == "2");
    CHECK(searched.shown("nothing", known) == "-");
    // Of this type nobody knows the members.
    CHECK(searched.shown("outer", unknown) == "?2");
    CHECK(searched.find("outer", unknown).detail == "it may be a member of `F`, whose members are not known");
    CHECK(searched.shown("nothing", unknown) == "?-");
    // One with more members than a page shows is looked through all the same.
    CHECK(searched.shown("outer", ofHuge) == "2");
}

namespace
{

/// The line and the file of a declaration.
[[nodiscard]] Given onLine(uint64_t line)
{
    return number(At::DeclLine, line);
}

[[nodiscard]] Given inFile(uint64_t file)
{
    return number(At::DeclFile, file);
}

} // namespace

TEST_CASE("NameSearch.whatIsNotReadToItsEndLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "outer", integer, 1);
    // More of one name than are looked at.
    auto const many = 2 * detail::Names::MostOfAName;
    for (auto const index: std::views::iota(std::size_t { 0 }, many))
    {
        made.begin(Tag::Namespace, { named(std::format("n{}", index)) });
        constant(made, "many", integer, static_cast<int64_t>(index));
        made.end();
    }
    constant(made, "many", integer, -1);
    auto const base = made.add(Tag::StructureType, { named("Base"), flag(At::Declaration) });
    made.begin(Tag::StructureType, { named("Derived"), number(At::ByteSize, 1) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    auto const plain = made.add(Tag::Subprogram, { named("main") });
    auto searched = Searched { made };

    CHECK(searched.shown("outer", plain) == "1");
    CHECK(searched.find("many", plain).certainty == Certainty::Uncertain);
    CHECK(searched.find("many", plain).detail == "there are too many of this name");
    // The base may have it.
    CHECK(searched.shown("outer", method) == "?1");
    CHECK(searched.find("outer", method).detail.contains("`Base`"));
    CHECK(searched.shown("Derived::outer", method) == "?-");
    CHECK(searched.shown("::outer", method) == "1");
}

TEST_CASE("NameSearch.aDeclarationBehindTheFunctionIsNotMeantWhereThereIsAnother", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const placed = [&](std::string_view name, int64_t value, uint64_t file, uint64_t line) {
        made.add(
            Tag::Variable,
            { named(name), ofType(integer), negative(At::ConstValue, value), inFile(file), onLine(line) });
    };
    placed("both", 1, 1, 1);
    placed("header", 2, 1, 1);
    placed("before", 3, 1, 1);
    made.begin(Tag::Namespace, { named("n") });
    placed("before", 13, 1, 5);
    auto const function = made.add(Tag::Subprogram, { named("f"), inFile(1), onLine(10) });
    placed("both", 11, 1, 20);
    placed("header", 12, 2, 1);
    placed("alone", 14, 1, 20);
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("before", function) == "13");
    CHECK(searched.shown("both", function) == "?11");
    CHECK(searched.find("both", function).detail.contains("behind the function"));
    CHECK(searched.shown("header", function) == "?12");
    // There is no other one that could be meant.
    CHECK(searched.shown("alone", function) == "14");
}

TEST_CASE("NameSearch.namespacesThatAreBroughtBringOthers", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const third = made.begin(Tag::Namespace, { named("third") });
    constant(made, "deep", integer, 3);
    constant(made, "both", integer, 4);
    made.end();
    auto const second = made.begin(Tag::Namespace, { named("second") });
    made.add(Tag::ImportedModule, { refers(At::Import, third) });
    constant(made, "both", integer, 5);
    made.end();
    // Two that name each other, and one that names itself.
    made.add(Tag::ImportedModule, { refers(At::Import, second) });
    made.begin(Tag::Namespace, { named("third") });
    made.add(Tag::ImportedModule, { refers(At::Import, second) });
    made.add(Tag::ImportedModule, { refers(At::Import, third) });
    made.end();
    auto const enumeration =
        made.begin(Tag::EnumerationType,
                   { named("State"), ofType(integer), number(At::ByteSize, 4), flag(At::EnumClass) });
    made.add(Tag::Enumerator, { named("Running"), negative(At::ConstValue, 4) });
    made.end();
    made.begin(Tag::Namespace, { named("inner") });
    made.add(Tag::ImportedDeclaration, { refers(At::Import, enumeration), named("Alias") });
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.end();
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("deep", function) == "3");
    // C++ calls it ambiguous.
    CHECK(searched.find("both", function).certainty == Certainty::Uncertain);
    CHECK(searched.shown("Alias::Running", function) == "Running");
    CHECK(searched.shown("inner::Alias::Running", function) == "Running");
    CHECK(searched.shown("Alias::Stopped", function) == "-");
}

TEST_CASE("NameSearch.aUsingThatCannotBeReadLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::ImportedDeclaration, {});
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("x", function) == "?1");
    CHECK(searched.find("x", function).detail.contains("`using`"));

    // Nor does a `using namespace`, wherever it stands.
    auto other = Description {};
    constant(other, "x", other.integer(), 1);
    other.add(Tag::ImportedModule, {});
    auto const plain = other.add(Tag::Subprogram, { named("f") });
    auto also = Searched { other };
    CHECK(also.shown("x", plain) == "?1");
    CHECK(also.find("x", plain).detail.contains("`using namespace`"));
}

TEST_CASE("NameSearch.whatABlockWithoutCodeHasMayBeMeant", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    constant(made, "z", integer, 1);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.begin(Tag::LexicalBlock, {});
    constant(made, "x", integer, 2);
    made.end();
    made.begin(
        Tag::LexicalBlock,
        { { .name = At::LowPc, .form = dwarf::Form::Addr, .value = dwarf::testing::Bytes {}.u32(0x100) },
          number(At::HighPc, 0x10) });
    constant(made, "z", integer, 2);
    made.end();
    made.end();
    auto searched = Searched { made };
    CHECK(searched.find("x", function).certainty == Certainty::Uncertain);
    // The frame is not in the other block.
    CHECK(searched.shown("z", function) == "1");
}

TEST_CASE("NameSearch.aTypeInTheFunctionMayHideAVariable", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "stat", integer, 1);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::StructureType, { named("stat"), number(At::ByteSize, 1) });
    made.add(Tag::StructureType, { named("alone"), number(At::ByteSize, 1) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("stat", function) == "?1");
    CHECK(searched.shown("alone", function) == "-");
}

TEST_CASE("NameSearch.variablesOfOtherUnits", "[symbols]")
{
    auto made = Description {};
    auto const at = [&](std::string_view name, uint32_t address, bool isShared) {
        auto const integer = made.integer();
        auto const place = expression(At::Location, dwarf::testing::Bytes {}.u8(0x03).u32(address));
        return isShared ? made.add(Tag::Variable, { named(name), ofType(integer), flag(At::External), place })
                        : made.add(Tag::Variable, { named(name), ofType(integer), place });
    };
    made.begin(Tag::Namespace, { named("n") });
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.end();
    auto everywhere = detail::NamesInUnits {};
    for (auto const second: { 0x20U, 0x30U })
    {
        made.unit();
        everywhere.values.push_back(at("same", 0x10, true));
        everywhere.values.push_back(at("different", second, true));
        everywhere.values.push_back(at("own", second, false));
        made.begin(Tag::EnumerationType, { ofType(made.integer()), number(At::ByteSize, 4) });
        everywhere.values.push_back(
            made.add(Tag::Enumerator, { named("Enumerated"), negative(At::ConstValue, 1) }));
        made.end();
        made.begin(Tag::Namespace, {});
        everywhere.values.push_back(at("hidden", second, true));
        made.end();
        everywhere.functions.push_back(made.add(Tag::Subprogram, { named("called"), flag(At::External) }));
    }
    auto searched = Searched { made, {}, [&](detail::QualifiedName const&) { return everywhere; } };

    // One that several units define, as an inline variable, is one.
    CHECK(searched.shown("same", function) == "0");
    CHECK(searched.shown("different", function) == "?0");
    CHECK(searched.find("different", function).detail.contains("2 of this name"));
    for (auto const* const name: { "own", "hidden" })
    {
        CAPTURE(name);
        CHECK(searched.shown(name, function) == "?-");
        CHECK(searched.find(name, function).detail.contains("another source file"));
    }
    CHECK(searched.shown("Enumerated", function) == "?Enumerated");
    CHECK(searched.shown("called", function) == "-");
    CHECK(searched.shown("nothing", function) == "-");

    everywhere.missed = "the names are too many";
    CHECK(searched.shown("same", function) == "?0");
    CHECK(searched.shown("nothing", function) == "?-");
    CHECK(searched.find("nothing", function).detail == everywhere.missed);
}

TEST_CASE("NameSearch.parametersOfTemplates", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "value", "type", "pack", "untold", "both", "last" })
        constant(made, name, integer, 100);
    auto const parameter = [&](std::string_view name, int64_t value) {
        made.add(Tag::TemplateValueParameter,
                 { named(name), ofType(integer), negative(At::ConstValue, value) });
    };
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    parameter("value", 7);
    made.add(Tag::TemplateTypeParameter, { named("type"), ofType(integer) });
    made.begin(Tag::GNUTemplateParameterPack, { named("pack") });
    made.add(Tag::TemplateValueParameter, { ofType(integer), negative(At::ConstValue, 1) });
    made.end();
    made.add(Tag::TemplateValueParameter, { named("untold"), ofType(integer) });
    made.end();
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.member("both", integer, 0);
    made.end();
    made.begin(Tag::StructureType, { named("S<3>"), number(At::ByteSize, 4) });
    made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
    parameter("last", 3);
    parameter("both", 4);
    auto const method = made.add(Tag::Subprogram, { named("g"), flag(At::Declaration) });
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("value", function) == "7");
    // No value, and no global of the name either.
    CHECK(searched.shown("type", function) == "-");
    CHECK(searched.shown("pack", function) == "?100");
    CHECK(searched.shown("untold", function) == "?100");
    CHECK(searched.find("untold", function).detail.contains("template"));
    CHECK(searched.shown("last", method) == "3");
    CHECK(searched.find("both", method).certainty == Certainty::Uncertain);
}

TEST_CASE("NameSearch.parametersThatOnlyTheDeclarationOfAMethodHas", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "amount", integer, 100);
    made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
    auto const declared = made.begin(Tag::Subprogram, { named("g<8>"), flag(At::Declaration) });
    made.add(Tag::TemplateValueParameter, { named("amount"), ofType(integer), negative(At::ConstValue, 8) });
    made.end();
    made.end();
    auto const definition = made.begin(Tag::Subprogram, { refers(At::Specification, declared) });
    made.begin(Tag::StructureType, { named("Local"), number(At::ByteSize, 1) });
    auto const inLocal = made.add(Tag::Subprogram, { named("h"), flag(At::Declaration) });
    made.end();
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("amount", definition) == "8");
    // From the function around another one.
    CHECK(searched.shown("amount", inLocal) == "8");
}

TEST_CASE("NameSearch.saysWhyTheMembersOfATypeAreNotKnown", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    made.unit();
    auto const size = [&made](uint64_t bytes) {
        return made.add(Tag::StructureType, { named("S"), number(At::ByteSize, bytes) });
    };
    auto const first = size(1);
    auto const second = size(2);
    auto const detailOf = [&](detail::NamedPlaces const& places) {
        auto searched =
            Searched { made, {}, nullptr, [&places](std::span<std::string_view const>) { return places; } };
        CHECK(searched.shown("x", method) == "?1");
        return searched.find("x", method).detail;
    };
    using enum detail::SearchExtent;
    CHECK(detailOf({ .extent = Whole }).ends_with("are not known"));
    CHECK(detailOf({ .places = { first }, .extent = Partly }).contains("not all types"));
    CHECK(detailOf({ .places = { first, second }, .extent = Whole }).contains("different types"));
}

TEST_CASE("NameSearch.aDeclarationMayDescribeTypesThatTheOtherUnitDoesNot", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "Off", "count", "all" })
        constant(made, name, integer, 100);
    // Uses its enumeration, which the unit that describes it does not.
    made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.begin(Tag::EnumerationType, { named("Mode"), ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("Off"), negative(At::ConstValue, 7) });
    made.end();
    auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    made.unit();
    auto const other = made.integer();
    auto const described = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    made.member("count", other, 0);
    made.add(Tag::Variable, { named("all"), ofType(other), negative(At::ConstValue, 8) });
    made.end();
    auto searched = Searched { made, {}, nullptr, [described](std::span<std::string_view const>) {
                                  return detail::NamedPlaces { .places = { described },
                                                               .extent = detail::SearchExtent::Whole };
                              } };

    CHECK(searched.shown("Off", method) == "Off");
    CHECK(searched.shown("Mode::Off", method) == "Off");
    CHECK(searched.shown("S::Off", method) == "Off");
    CHECK(searched.shown("all", method) == "8");
    // A member, for which this frame has no object: not the global.
    CHECK(searched.shown("count", method) == "?-");
}

TEST_CASE("NameSearch.whatIsOfAnUnknownKindLeavesADoubt", "[symbols]")
{
    // A tag that no version of DWARF has.
    constexpr auto Unknown = static_cast<Tag>(0x5001);
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "inFunction", "inType", "inNamespace", "other" })
        constant(made, name, integer, 1);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Unknown, { named("inFunction") });
    made.end();
    auto const nameless = made.begin(Tag::Subprogram, { named("g") });
    made.add(Unknown, {});
    made.end();
    made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
    made.add(Unknown, { named("inType") });
    auto const method = made.add(Tag::Subprogram, { named("h"), flag(At::Declaration) });
    made.end();
    made.begin(Tag::Namespace, { named("n") });
    made.add(Unknown, { named("inNamespace") });
    auto const inNamespace = made.add(Tag::Subprogram, { named("i") });
    made.end();
    // What brings no name with it: the arguments of a pack without a name, and a part of an expression.
    auto const harmless = made.begin(Tag::Subprogram, { named("j") });
    made.begin(Tag::GNUFormalParameterPack, {});
    made.add(Tag::FormalParameter, { ofType(integer) });
    made.end();
    made.add(Tag::DwarfProcedure, {});
    made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("other", harmless) == "1");
    CHECK(searched.shown("inFunction", function) == "?1");
    CHECK(searched.find("inFunction", function).detail.contains("kind"));
    CHECK(searched.shown("other", function) == "1");
    CHECK(searched.shown("inType", method) == "?1");
    CHECK(searched.shown("other", method) == "1");
    CHECK(searched.shown("inNamespace", inNamespace) == "?1");
    CHECK(searched.shown("other", inNamespace) == "1");
    // It may have the name in it.
    CHECK(searched.shown("other", nameless) == "?1");
}

TEST_CASE("NameSearch.whatIsTooMuchLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    constexpr auto Many = 70;
    auto const many = std::views::iota(0, Many);
    auto spaces = std::vector<uint32_t> {};
    for (auto const index: many)
    {
        spaces.push_back(made.begin(Tag::Namespace, { named(std::format("n{}", index)) }));
        made.end();
    }
    auto const directed = made.begin(Tag::Subprogram, { named("f") });
    for (auto const space: spaces)
        made.add(Tag::ImportedModule, { refers(At::Import, space) });
    made.end();
    for (auto const index: many)
        made.begin(Tag::StructureType, { named(std::format("S{}", index)), number(At::ByteSize, 1) });
    auto const nested = made.add(Tag::Subprogram, { named("g"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const index: many)
        made.end();
    auto searched = Searched { made };

    CHECK(searched.shown("x", directed) == "?1");
    CHECK(searched.find("x", directed).detail.contains("too many"));
    CHECK(searched.find("x", nested).certainty == Certainty::Uncertain);
    CHECK(searched.find("nothing", nested).detail.contains("nested"));

    // An index that names a place where nothing is.
    auto astray = Searched { made, {}, [](detail::QualifiedName const&) {
                                return detail::NamesInUnits { .values = { 0x7FFF'FFFF } };
                            } };
    auto const plain = astray.find("nothing", spaces.front());
    CHECK(plain.certainty == Certainty::Uncertain);
    CHECK(plain.detail.contains("cannot be read"));
}

TEST_CASE("NameSearch.namespacesThatOnlyOtherUnitsOrAliasesName", "[symbols]")
{
    auto made = Description {};
    auto const deepest = made.begin(Tag::Namespace, { named("deepest") });
    constant(made, "x", made.integer(), 3);
    made.end();
    auto const first = made.add(Tag::ImportedDeclaration, { refers(At::Import, deepest), named("one") });
    made.add(Tag::ImportedDeclaration, { refers(At::Import, first), named("two") });
    // One that leads to itself.
    auto const circle = made.add(Tag::ImportedDeclaration, { named("circle"), refers(At::Import, first) });
    made.retarget(circle, circle);
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.unit();
    made.begin(Tag::Namespace, { named("lib") });
    made.begin(Tag::Namespace, { named("v2"), flag(At::ExportSymbols) });
    auto const newest = made.add(
        Tag::Variable,
        { named("newest"), ofType(made.integer()), flag(At::External), negative(At::ConstValue, 4) });
    made.end();
    made.end();
    auto searched = Searched { made, {}, [newest](detail::QualifiedName const& name) {
                                  return name.parts().back() == "newest"
                                             ? detail::NamesInUnits { .values = { newest } }
                                             : detail::NamesInUnits {};
                              } };

    CHECK(searched.shown("one::x", function) == "3");
    CHECK(searched.shown("two::x", function) == "3");
    CHECK(searched.shown("lib::newest", function) == "4");
    CHECK(searched.shown("lib::v2::newest", function) == "4");
    CHECK(searched.shown("lib::v3::newest", function) == "-");
    CHECK(searched.shown("circle::x", function) == "-");
}

TEST_CASE("NameSearch.aNamespaceHasWhatItsUsingBrings", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    made.begin(Tag::Namespace, { named("a") });
    auto const brought = constant(made, "x", integer, 2);
    made.end();
    made.begin(Tag::Namespace, { named("n") });
    made.add(Tag::ImportedDeclaration, { refers(At::Import, brought) });
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("x", function) == "2");
    CHECK(searched.shown("n::x", function) == "2");
}

TEST_CASE("NameSearch.anIndexKnowsWhichNamesItLost", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constexpr auto Many = 100;
    for (auto const index: std::views::iota(0, Many))
        constant(made, std::format("v{}", index), integer, index);
    auto const info = made.open();
    auto const index = [&info](uint64_t allowance) {
        return detail::FunctionIndex::of(
            info, detail::ReadMeter { info.counters(), uint64_t { 1 } << 20U }, allowance);
    };
    auto const nameOf = [](int at) {
        return detail::QualifiedName { std::format("v{}", at) };
    };

    // Room for some of them.
    auto const small = index(uint64_t { 2 } << 10U);
    CHECK(small.values(nameOf(0)).size() == 1);
    CHECK_FALSE(small.lostValue(nameOf(0)).has_value());
    CHECK(small.values(nameOf(Many - 1)).empty());
    CHECK(small.lostValue(nameOf(Many - 1)).has_value());
    // A name that the program does not have was not lost.
    CHECK_FALSE(small.lostValue(detail::QualifiedName { "nothing" }).has_value());
    CHECK_FALSE(small.firstFailure().has_value());
    // What it keeps to know that is a part of its room, however little that is.
    CHECK(small.keptBytes() < uint64_t { 2 } << 10U);
    CHECK(index(1).keptBytes() <= sizeof(uint64_t));
    CHECK(index(1).lostValue(nameOf(0)).has_value());
    CHECK(index(0).lostValue(nameOf(0)).has_value());

    auto const large = index(uint64_t { 1 } << 20U);
    CHECK(large.values(nameOf(Many - 1)).size() == 1);
    CHECK_FALSE(large.lostValue(nameOf(Many - 1)).has_value());
}
