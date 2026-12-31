// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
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
    /// @param budget How many bytes one search may decode.
    explicit Searched(Description& description,
                      detail::NameLimits const& limits = {},
                      detail::AskAllUnits allUnits = nullptr,
                      detail::AskForTypes allTypes = nullptr,
                      uint64_t budget = SymbolOptions {}.lookupBudget):
        _info { description.open() },
        _source { _info,
                  limits,
                  { .locations = SymbolOptions {}.locationBudget, .lookup = budget },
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

    /// How many variables outside of functions the unit of a function shows.
    [[nodiscard]] std::size_t countOfStatics(uint32_t function)
    {
        auto const frame =
            LogicalFrame { .token = detail::tokenOf({ .scope = function, .function = function }) };
        return _source.variables(frame, {}, { .kind = ScopeKind::Statics }, _guest, 0, 10).values.size();
    }

    /// How many bytes were decoded so far.
    [[nodiscard]] uint64_t bytesRead() const
    {
        auto const& bytes = _info.counters().bytes;
        return std::accumulate(bytes.begin(), bytes.end(), uint64_t { 0 });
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
    CHECK(searched.countOfStatics(first) == 1);
    CHECK(small.countOfStatics(first) == 0);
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
    // Each is given with what it is an enumerator of, or 0.
    auto const info = made.open();
    auto const found = detail::Names {}.valuesNamed(info.units().front(), "many");
    CHECK(found.places.size() == 2 * detail::Names::MostOfAName);
    CHECK(found.extent == detail::SearchExtent::Partly);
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

TEST_CASE("NameSearch.aStaticMemberOfAClassThatAnotherUnitDescribes", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "count", integer, 100);
    made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const count = made.add(
        Tag::Variable, { named("count"), ofType(integer), flag(At::Declaration), flag(At::External) });
    auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    // The unit of the frame defines it.
    made.add(Tag::Variable, { refers(At::Specification, count), negative(At::ConstValue, 5) });
    made.unit();
    auto const other = made.integer();
    auto const described = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    made.add(Tag::Variable, { named("count"), ofType(other), flag(At::Declaration), flag(At::External) });
    made.end();
    auto searched = Searched { made,
                               {},
                               [](detail::QualifiedName const& /*name*/) { return detail::NamesInUnits {}; },
                               [described](std::span<std::string_view const>) {
                                   return detail::NamedPlaces { .places = { described },
                                                                .extent = detail::SearchExtent::Whole };
                               } };

    CHECK(searched.shown("count", method) == "5");
    CHECK(searched.shown("S::count", method) == "5");
    CHECK(searched.shown("::count", method) == "100");
}

TEST_CASE("NameSearch.aStaticMemberIsThatOfItsClass", "[symbols]")
{
    // The frame's unit only declares S, and has a class of the name in a namespace that nobody writes: one
    // without a name, or an inline one. A third unit defines the member.
    for (auto const isInline: { false, true })
    {
        CAPTURE(isInline);
        auto made = Description {};
        auto const integer = made.integer();
        auto const beginNamespace = [&] {
            if (isInline)
                made.begin(Tag::Namespace, { named("v1"), flag(At::ExportSymbols) });
            else
                made.begin(Tag::Namespace, {});
        };
        auto const declareCount = [&made](uint32_t type) {
            return made.add(Tag::Variable,
                            { named("count"), ofType(type), flag(At::Declaration), flag(At::External) });
        };
        beginNamespace();
        made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
        auto const others = declareCount(integer);
        auto const othersMethod = made.add(Tag::Subprogram, { named("g"), flag(At::Declaration) });
        made.end();
        made.end();
        made.add(Tag::Variable, { refers(At::Specification, others), negative(At::ConstValue, 98) });
        // One that nobody defines, in a class that no other unit can mean.
        beginNamespace();
        made.begin(Tag::StructureType, { named("T"), number(At::ByteSize, 1) });
        declareCount(integer);
        auto const lonelyMethod = made.add(Tag::Subprogram, { named("h"), flag(At::Declaration) });
        made.end();
        made.end();
        made.begin(Tag::Subprogram, { named("around") });
        made.begin(Tag::StructureType, { named("T"), number(At::ByteSize, 1) });
        declareCount(integer);
        auto const localMethod = made.add(Tag::Subprogram, { named("i"), flag(At::Declaration) });
        made.end();
        made.end();
        made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
        auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
        made.end();
        made.unit();
        auto const second = made.integer();
        auto const described = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
        declareCount(second);
        made.end();
        made.unit();
        auto const third = made.integer();
        auto definitions = std::vector<uint32_t> {};
        for (auto const* const name: { "S", "T" })
        {
            made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 1) });
            auto const count = declareCount(third);
            made.end();
            definitions.push_back(
                made.add(Tag::Variable, { refers(At::Specification, count), negative(At::ConstValue, 5) }));
        }
        auto searched = Searched { made,
                                   {},
                                   [definitions](detail::QualifiedName const& /*name*/) {
                                       return detail::NamesInUnits { .values = definitions };
                                   },
                                   [described](std::span<std::string_view const> path) {
                                       return detail::NamedPlaces { .places = path.back() == "S"
                                                                                  ? std::vector { described }
                                                                                  : std::vector<uint32_t> {},
                                                                    .extent = detail::SearchExtent::Whole };
                                   } };

        CHECK(searched.shown("count", method) == "5");
        CHECK(searched.shown("count", othersMethod) == "98");
        CHECK(searched.shown("count", lonelyMethod) == "not available");
        CHECK(searched.shown("count", localMethod) == "not available");
    }
}

TEST_CASE("NameSearch.aStaticMemberOfAnInstanceNeedsTheSameArguments", "[symbols]")
{
    // The frame's unit makes a Cell of a type in a function, of one in a namespace without a name, and of
    // two that all units may mean. Another unit, which may describe its own Cells or only declare them, has
    // types of the same names, and defines `count` for each. Its Own is in a function.
    for (auto const isDescribed: { true, false })
    {
        CAPTURE(isDescribed);
        auto made = Description {};
        auto const integer = made.integer();
        auto const addType = [&made](std::string_view name) {
            return made.add(Tag::StructureType, { named(name), number(At::ByteSize, 8) });
        };
        auto const declareCount = [&made](uint32_t type) {
            return made.add(Tag::Variable,
                            { named("count"), ofType(type), flag(At::Declaration), flag(At::External) });
        };
        made.begin(Tag::Subprogram, { named("around") });
        auto const local = addType("Local");
        made.end();
        made.begin(Tag::Namespace, {});
        auto const hidden = addType("Hidden");
        made.end();
        auto const shared = addType("Shared");
        auto const own = addType("Own");
        static constexpr auto Names = std::to_array<std::string_view>(
            { "Cell<Local>", "Cell<(anonymous namespace)::Hidden>", "Cell<Shared>", "Cell<Own>" });
        auto methods = std::vector<uint32_t> {};
        for (auto const& [name, argument]: std::views::zip(Names, std::array { local, hidden, shared, own }))
        {
            made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
            made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
            declareCount(integer);
            methods.push_back(made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) }));
            made.end();
        }
        made.unit();
        auto const second = made.integer();
        auto arguments = std::vector { addType("Local") };
        made.begin(Tag::Namespace, {});
        arguments.push_back(addType("Hidden"));
        made.end();
        arguments.push_back(addType("Shared"));
        made.begin(Tag::Subprogram, { named("inside") });
        arguments.push_back(addType("Own"));
        made.end();
        auto definitions = std::vector<uint32_t> {};
        for (auto const& [name, argument]: std::views::zip(Names, arguments))
        {
            if (isDescribed)
                made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
            else
                made.begin(Tag::StructureType, { named(name), flag(At::Declaration) });
            // A unit that only declares an instance does not say what it is made of.
            if (isDescribed)
                made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
            auto const count = declareCount(second);
            made.end();
            definitions.push_back(
                made.add(Tag::Variable, { refers(At::Specification, count), negative(At::ConstValue, 98) }));
        }
        auto searched = Searched { made, {}, [definitions](detail::QualifiedName const& /*name*/) {
                                      return detail::NamesInUnits { .values = definitions };
                                  } };
        CHECK(searched.shown("count", methods.at(0)) == "?not available");
        CHECK(searched.shown("count", methods.at(1)) == "?not available");
        CHECK(searched.shown("count", methods.at(2)) == "98");
        CHECK(searched.shown("count", methods.at(3)) == "?not available");
        CHECK(searched.shown("Cell<Local>::count", methods.at(2)) == "?not available");
        CHECK(searched.shown("Cell<Shared>::count", methods.at(2)) == "98");
    }
}

TEST_CASE("NameSearch.theLinkageNameTellsWhatAStaticMemberIsOf", "[symbols]")
{
    /// What the class of the frame is made of.
    enum class Argument : uint8_t
    {
        None,
        Type,
        Address,
    };
    /// What the unit that defines the member has.
    enum class Other : uint8_t
    {
        Declares,           ///< The class, which is only declared, so without its argument.
        DeclaresAndHasType, ///< The same, and beside it a type that is called as the argument is.
        Describes,          ///< The class with its argument.
    };
    struct Row
    {
        std::string_view name; ///< Of the class.
        Argument argument = Argument::Type;
        std::string linkage; ///< Of the member; empty for none.
        Other other = Other::DeclaresAndHasType;
        std::string_view shown;
    };
    static constexpr auto Refused = std::string_view { "?not available" };
    auto const tooLong = std::format("_ZN{}E", std::string((std::size_t { 16 } << 10U) + 1, '1'));
    auto const rows = std::vector<Row> {
        // The other unit only calls a method, and says nothing of the argument.
        { "Cell<Shared>", Argument::Type, "_ZN4CellI6SharedE5countE", Other::Declares, "98" },
        { "Cell<Shared>", Argument::Type, "_ZN4CellI6SharedE5countE", Other::DeclaresAndHasType, "98" },
        // Its Shared is one of a function, or of a namespace without a name, beside a global one.
        { "Cell<Shared>",
          Argument::Type,
          "_ZN4CellIZ5localvE6SharedE5countE",
          Other::DeclaresAndHasType,
          Refused },
        { "Cell<Shared>",
          Argument::Type,
          "_ZN4CellIN12_GLOBAL__N_16SharedEE5countE",
          Other::DeclaresAndHasType,
          Refused },
        // A Z in an identifier may be such a one, unless the unit says what the class is made of.
        { "Cell<Zone>", Argument::Type, "_ZN4CellI4ZoneE5countE", Other::DeclaresAndHasType, Refused },
        { "Cell<Zone>", Argument::Type, "_ZN4CellI4ZoneE5countE", Other::Describes, "98" },
        { "Zone", Argument::None, "_ZN4Zone5countE", Other::Declares, "98" },
        // Names that tell nothing, or are damaged.
        { "Cell<Shared>", Argument::Type, "", Other::DeclaresAndHasType, "98" },
        { "Cell<Shared>", Argument::Type, "", Other::Declares, Refused },
        { "Cell<Shared>", Argument::Type, "?count@@3HA", Other::DeclaresAndHasType, "98" },
        { "Cell<Shared>", Argument::Type, "?count@@3HA", Other::Declares, Refused },
        { "Cell<Shared>", Argument::Type, "_Z", Other::DeclaresAndHasType, Refused },
        { "Cell<Shared>", Argument::Type, "_Z5count", Other::DeclaresAndHasType, Refused },
        { "Cell<Shared>", Argument::Type, "_ZN4CellI6Shared", Other::DeclaresAndHasType, Refused },
        { "Cell<Shared>", Argument::Type, tooLong, Other::DeclaresAndHasType, Refused },
        // The address of something, which may be of one file.
        { "Cell<&Shared>", Argument::Address, "_ZN4CellIXadL_Z6SharedEEE5countE", Other::Declares, Refused },
        // With -gsimple-template-names a class is called as all other instances are.
        { "Cell", Argument::Type, "_ZN4CellI6SharedE5countE", Other::Declares, Refused },
        // A class that is no template is not the instance of one that has its name.
        { "Cell", Argument::None, "", Other::Describes, Refused },
        { "Cell", Argument::None, "_ZN4CellI6SharedE5countE", Other::Describes, Refused },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.name, row.linkage.substr(0, 60), row.other);
        auto made = Description {};
        auto const declareCount = [&made](uint32_t type) {
            return made.add(Tag::Variable,
                            { named("count"), ofType(type), flag(At::Declaration), flag(At::External) });
        };
        auto const addShared = [&] {
            return made.add(
                Tag::StructureType,
                { named(row.name.contains("Zone") ? "Zone" : "Shared"), number(At::ByteSize, 8) });
        };
        auto const integer = made.integer();
        auto const shared = addShared();
        auto const pointer = made.leading(Tag::PointerType, integer);
        made.begin(Tag::StructureType, { named(row.name), number(At::ByteSize, 4) });
        if (row.argument == Argument::Type)
            made.add(Tag::TemplateTypeParameter, { named("T"), ofType(shared) });
        if (row.argument == Argument::Address)
            made.add(Tag::TemplateValueParameter, { named("At"), ofType(pointer) });
        declareCount(integer);
        auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
        made.end();
        made.unit();
        auto const second = made.integer();
        auto const argument = row.other == Other::Declares ? uint32_t { 0 } : addShared();
        if (row.other == Other::Describes)
        {
            made.begin(Tag::StructureType, { named(row.name), number(At::ByteSize, 4) });
            made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
        }
        else
            made.begin(Tag::StructureType, { named(row.name), flag(At::Declaration) });
        auto const count = declareCount(second);
        made.end();
        auto const completes = refers(At::Specification, count);
        auto const value = negative(At::ConstValue, 98);
        auto const definition =
            row.linkage.empty()
                ? made.add(Tag::Variable, { completes, value })
                : made.add(Tag::Variable, { completes, value, named(row.linkage, At::LinkageName) });
        auto searched = Searched { made, {}, [definition](detail::QualifiedName const& /*name*/) {
                                      return detail::NamesInUnits { .values = { definition } };
                                  } };
        CHECK(searched.shown("count", method) == row.shown);
        // Whoever is refused is told why.
        CHECK(searched.find("count", method).detail
              == (row.shown == Refused ? detail::reasonOf(detail::WhyIncomplete::OfOneFile) : ""));
    }
}

TEST_CASE("NameSearch.aUsingOfAVariableInNothingLeadsToOtherUnits", "[symbols]")
{
    // `namespace a { using ::x; }`, where another unit defines x.
    auto made = Description {};
    auto const integer = made.integer();
    auto const declared =
        made.add(Tag::Variable, { named("x"), ofType(integer), flag(At::Declaration), flag(At::External) });
    made.begin(Tag::Namespace, { named("a") });
    made.add(Tag::ImportedDeclaration, { refers(At::Import, declared) });
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.end();
    made.unit();
    auto const second = made.integer();
    auto const definition = made.add(
        Tag::Variable, { named("x"), ofType(second), flag(At::External), negative(At::ConstValue, 7) });
    auto searched = Searched { made, {}, [definition](detail::QualifiedName const& /*name*/) {
                                  return detail::NamesInUnits { .values = { definition } };
                              } };
    CHECK(searched.shown("a::x", function) == "7");
}

TEST_CASE("NameSearch.aStaticMemberAmongTheMembersIsLookedForInItsUnit", "[symbols]")
{
    // S is described in one unit, which defines `own`. The frame's unit defines `count`.
    auto made = Description {};
    auto const integer = made.integer();
    auto const declare = [&made](std::string_view name, uint32_t type) {
        return made.add(Tag::Variable,
                        { named(name), ofType(type), flag(At::Declaration), flag(At::External) });
    };
    auto const hidden = made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const count = declare("count", integer);
    made.end();
    auto const definedHere =
        made.add(Tag::Variable, { refers(At::Specification, count), negative(At::ConstValue, 5) });
    auto const address = dwarf::testing::Bytes {}.u8(0x03).u32(0x40);
    made.add(Tag::Variable, { named("object"), ofType(hidden), expression(At::Location, address) });
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.unit();
    auto const second = made.integer();
    auto const described = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    declare("count", second);
    auto const own = declare("own", second);
    made.end();
    made.add(Tag::Variable, { refers(At::Specification, own), negative(At::ConstValue, 6) });
    auto searched = Searched { made,
                               {},
                               [definedHere](detail::QualifiedName const& /*name*/) {
                                   return detail::NamesInUnits { .values = { definedHere } };
                               },
                               [described](std::span<std::string_view const> /*path*/) {
                                   return detail::NamedPlaces { .places = { described },
                                                                .extent = detail::SearchExtent::Whole };
                               } };
    auto const object = searched.find("object", function).value;
    REQUIRE(object.has_value());
    auto const members = object->children(0, 10).values;
    REQUIRE(members.size() == 2);
    // Its name tells more than the member does.
    CHECK(members.at(0).text() == "not available");
    CHECK(searched.shown("S::count", function) == "5");
    CHECK(members.at(1).text() == "6");
    CHECK(searched.shown("S::own", function) == "6");
}

TEST_CASE("NameSearch.whatACompletedTypeLeadsToMustBeAlike", "[symbols]")
{
    // The class of the method is described elsewhere, with a base, an enumeration and the type of a template
    // parameter that a third unit describes otherwise.
    for (auto const isAlike: { true, false })
    {
        CAPTURE(isAlike);
        auto made = Description {};
        auto const integer = made.integer();
        constant(made, "inherited", integer, 100);
        made.begin(Tag::StructureType, { named("S<(Color)1>"), flag(At::Declaration) });
        auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
        made.end();
        made.add(Tag::EnumerationType,
                 { named("Color"), number(At::ByteSize, 4), flag(At::EnumClass), flag(At::Declaration) });
        auto const outside = made.add(Tag::Subprogram, { named("g") });
        auto places = std::map<std::string, std::vector<uint32_t>, std::less<>> {};
        for (auto const unit: { 0, 1 })
        {
            made.unit();
            auto const number32 = made.integer();
            auto const value = unit == 0 || isAlike ? 1 : 2;
            auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
            made.add(Tag::Variable,
                     { named("inherited"),
                       ofType(number32),
                       flag(At::Declaration),
                       negative(At::ConstValue, value) });
            made.end();
            places["Base"].push_back(base);
            places["Color"].push_back(made.begin(
                Tag::EnumerationType, { named("Color"), number(At::ByteSize, 4), flag(At::EnumClass) }));
            made.add(Tag::Enumerator, { named("Red"), negative(At::ConstValue, value) });
            made.end();
            if (unit != 0)
                continue;
            places["S<(Color)1>"].push_back(
                made.begin(Tag::StructureType, { named("S<(Color)1>"), number(At::ByteSize, 4) }));
            made.add(Tag::TemplateValueParameter,
                     { named("C"), ofType(places["Color"].back()), number(At::ConstValue, 1) });
            made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
            made.end();
        }
        auto searched = Searched { made, {}, nullptr, [places](std::span<std::string_view const> path) {
                                      auto const found = places.find(path.back());
                                      return detail::NamedPlaces { .places = found != places.end()
                                                                                 ? found->second
                                                                                 : std::vector<uint32_t> {},
                                                                   .extent = detail::SearchExtent::Whole };
                                  } };
        CHECK(searched.shown("inherited", method).starts_with('?') == !isAlike);
        CHECK(searched.shown("C", method)
              == (isAlike ? "Red" : "?incomplete type: source files describe different types of this name"));
        CHECK(searched.shown("Color::Red", outside) == (isAlike ? "Red" : "?-"));
        if (!isAlike)
            CHECK(searched.find("Color::Red", outside)
                      .detail.contains("source files describe different types"));
    }
}

TEST_CASE("NameSearch.theParametersOfATemplateCountForTheBudget", "[symbols]")
{
    // An enumeration has no bases to look for, so that nothing else goes through what is in it.
    auto made = Description {};
    auto const integer = made.integer();
    made.begin(Tag::EnumerationType, { named("E"), ofType(integer), number(At::ByteSize, 4) });
    for (auto const index: std::views::iota(0, 2'000))
        made.add(Tag::Enumerator, { named(std::format("e{}", index)), negative(At::ConstValue, index) });
    made.end();
    auto const function = made.add(Tag::Subprogram, { named("f") });
    constexpr auto Budget = uint64_t { 4'000 };
    auto searched = Searched { made, {}, nullptr, nullptr, Budget };
    // The first search makes the index, which does not count.
    CHECK(searched.shown("E::T::x", function).starts_with('?'));
    auto const before = searched.bytesRead();
    CHECK(searched.shown("E::T::x", function).starts_with('?'));
    CHECK(searched.bytesRead() - before < 2 * Budget);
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

TEST_CASE("NameSearch.aLostTypeIsNoLostValue", "[symbols]")
{
    // A nested type that is defined outside of its class, as GCC writes it.
    auto made = Description {};
    auto const integer = made.integer();
    made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 4) });
    auto const promised = made.add(Tag::StructureType, { named("inner"), flag(At::Declaration) });
    made.end();
    made.add(Tag::StructureType, { refers(At::Specification, promised), number(At::ByteSize, 4) });
    constant(made, "inner", integer, 1);
    auto const info = made.open();
    auto const index = detail::FunctionIndex::of(
        info, detail::ReadMeter { info.counters(), uint64_t { 1 } << 20U }, uint64_t { 1 } << 20U);
    auto const name = detail::QualifiedName { "inner" };
    CHECK(index.values(name).size() == 1);
    CHECK_FALSE(index.lostValue(name).has_value());
    CHECK(index.mayLackType("inner"));
    CHECK_FALSE(index.mayLackType("Outer"));
}

// What completes the types of a source leads to the names in it.
static_assert(!std::is_move_constructible_v<detail::VariableSource>);
static_assert(!std::is_move_assignable_v<detail::VariableSource>);

namespace
{

/// A tag that no version of DWARF has.
constexpr auto UnknownTag = static_cast<Tag>(0x5001);

/// Lets nobody read the entry at @p place, nor what stands behind it in its unit.
void damage(Description& made, uint32_t place)
{
    // No abbreviation has this code.
    made.builder().section(dwarf::SectionId::Info).patch(place, 0x7F, 1);
}

/// Adds a type with a name.
uint32_t beginType(Description& made, std::string_view name)
{
    return made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
}

/// Adds the declaration of a method, to look for names in.
uint32_t method(Description& made)
{
    return made.add(Tag::Subprogram, { named("method"), flag(At::Declaration) });
}

} // namespace

TEST_CASE("NameSearch.aTypeInAFunctionSeesWhatTheFunctionHas", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name:
         { "argument", "stat", "artificial", "later", "laterType", "blockwise", "brought" })
        constant(made, name, integer, 1);
    auto const space = made.begin(Tag::Namespace, { named("n") });
    constant(made, "brought", integer, 2);
    constant(made, "broughtAlone", integer, 3);
    made.end();
    auto const function = [&](bool isKnown) {
        made.begin(Tag::Subprogram, { named("around") });
        made.add(Tag::FormalParameter, { named("argument"), ofType(integer) });
        constant(made, "stat", integer, 4);
        made.add(Tag::Variable,
                 { named("artificial"), ofType(integer), flag(At::Artificial), negative(At::ConstValue, 5) });
        made.begin(Tag::LexicalBlock, {});
        constant(made, "blockwise", integer, 6);
        made.end();
        made.add(Tag::Variable, { named("later"), ofType(integer), onLine(20), negative(At::ConstValue, 7) });
        made.add(Tag::StructureType, { named("laterType"), onLine(20), number(At::ByteSize, 1) });
        made.add(Tag::ImportedModule, { refers(At::Import, space) });
        if (!isKnown)
            made.add(UnknownTag, {});
        beginType(made, "Beside");
        constant(made, "shared", integer, 8);
        made.end();
        made.begin(Tag::StructureType, { named("Local"), onLine(10), number(At::ByteSize, 1) });
        auto const inside = method(made);
        made.end();
        made.end();
        return inside;
    };
    auto const known = function(true);
    auto const unknown = function(false);
    auto searched = Searched { made };

    // A variable of a frame that nobody can find.
    CHECK(searched.shown("argument", known) == "?not available");
    CHECK(searched.find("argument", known).detail.contains("whose frame is not known"));
    // One that needs no frame. Its block may be another one.
    CHECK(searched.shown("stat", known) == "?4");
    CHECK(searched.shown("artificial", known) == "?5");
    CHECK(searched.shown("blockwise", known) == "?6");
    // What stands behind the type is not meant in it.
    CHECK(searched.shown("later", known) == "1");
    CHECK(searched.shown("laterType", known) == "1");
    // There is no other one that could be meant.
    CHECK(searched.shown("broughtAlone", known) == "3");
    CHECK(searched.shown("Beside::shared", known) == "8");
    CHECK(searched.shown("later", unknown) == "?1");
    CHECK(searched.shown("Beside::shared", unknown) == "?8");
}

TEST_CASE("NameSearch.aFunctionInAFunctionSeesWhatIsDeclaredBeforeIt", "[symbols]")
{
    // GNU C and Fortran have such functions; no type is between the two.
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "before", integer, 1);
    constant(made, "later", integer, 1);
    made.begin(Tag::Subprogram, { named("around") });
    made.add(Tag::FormalParameter, { named("argument"), ofType(integer) });
    made.add(Tag::Variable, { named("before"), ofType(integer), onLine(5), negative(At::ConstValue, 2) });
    made.add(Tag::Variable, { named("later"), ofType(integer), onLine(11), negative(At::ConstValue, 3) });
    auto const nested = made.begin(Tag::Subprogram, { named("nested"), onLine(10) });
    // A second one in it: what counts in the outer one is the line of the function that is directly in it.
    auto const innermost = made.add(Tag::Subprogram, { named("innermost"), onLine(12) });
    made.end();
    made.end();
    auto searched = Searched { made };

    for (auto const function: { nested, innermost })
    {
        CAPTURE(function);
        CHECK(searched.find("argument", function).detail.contains("whose frame is not known"));
        CHECK(searched.shown("before", function) == "?2");
        CHECK(searched.shown("later", function) == "1");
    }
}

TEST_CASE("NameSearch.aTypeWithoutANameIsNoLambdaUnlessItIsCalled", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    constant(made, "x", integer, 2);
    auto const small = method(made);
    made.end();
    made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    for ([[maybe_unused]] auto const index: std::views::iota(0U, detail::Types::MostMembers + 1))
        made.member("m", integer, 0);
    constant(made, "x", integer, 3);
    auto const large = method(made);
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("x", small) == "2");
    CHECK(searched.shown("x", large) == "3");
}

TEST_CASE("NameSearch.whatAUsingLeadsTo", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "called", integer, 1);
    constant(made, "x", integer, 1);
    made.begin(Tag::Namespace, { named("n") });
    auto const called = made.add(Tag::Subprogram, { named("called") });
    auto const variable = constant(made, "x", integer, 2);
    made.end();
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    // A function, which is no value and hides one.
    made.add(Tag::ImportedDeclaration, { refers(At::Import, called) });
    // In a block of which nobody knows whether the frame stands in it.
    made.begin(Tag::LexicalBlock, {});
    made.add(Tag::ImportedDeclaration, { refers(At::Import, variable) });
    made.end();
    made.end();
    auto const plain = made.add(Tag::Subprogram, { named("g") });
    auto searched = Searched { made };
    CHECK(searched.shown("called", function) == "-");
    CHECK(searched.shown("called", plain) == "1");
    CHECK(searched.shown("x", function) == "?2");
    CHECK(searched.find("x", function).detail
          == "the debug information does not tell in which block of the function it is, and there is another "
             "one");

    // One that names no entry.
    auto other = Description {};
    constant(other, "x", other.integer(), 1);
    other.add(Tag::ImportedDeclaration, { named("broken"), number(At::Import, 5) });
    auto const beside = other.add(Tag::Subprogram, { named("g") });
    auto also = Searched { other };
    CHECK(also.shown("broken::x", beside) == "-");
    CHECK(also.shown("x", beside) == "?1");
}

TEST_CASE("NameSearch.whatATypeHasIsNearerThanWhatIsAround", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "function", "type", "both", "nothing", "gone", "brought" })
        constant(made, name, integer, 1);
    auto const root = beginType(made, "Root");
    constant(made, "both", integer, 2);
    auto const hidden = constant(made, "brought", integer, 3);
    made.end();
    auto const deriving = [&](std::string_view name, std::initializer_list<uint32_t> bases) {
        auto const type = beginType(made, name);
        for (auto const base: bases)
            made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
        return type;
    };
    auto const left = deriving("Left", { root });
    made.end();
    auto const right = deriving("Right", { root });
    made.end();
    deriving("Bottom", { left, right });
    made.add(Tag::Subprogram, { named("function"), flag(At::Declaration) });
    made.add(Tag::StructureType, { named("type"), number(At::ByteSize, 1) });
    made.add(Tag::Variable, { named("gone"), ofType(integer), flag(At::Declaration) });
    made.add(Tag::ImportedDeclaration, { refers(At::Import, hidden) });
    beginType(made, "Nested");
    constant(made, "shared", integer, 4);
    made.end();
    made.begin(Tag::EnumerationType, { named("E"), ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("InE"), negative(At::ConstValue, 5) });
    made.end();
    auto const bottom = method(made);
    made.end();
    auto searched = Searched { made };

    // A base that two others have is searched once.
    CHECK(searched.shown("both", bottom) == "2");
    CHECK(searched.shown("nothing", bottom) == "1");
    CHECK(searched.shown("function", bottom) == "-");
    CHECK(searched.shown("type", bottom) == "?1");
    CHECK(searched.shown("brought", bottom) == "3");
    // A static that no unit defines.
    CHECK(searched.shown("gone", bottom) == "not available");
    CHECK(searched.shown("Nested::shared", bottom) == "4");
    CHECK(searched.shown("Root::both", bottom) == "2");
    CHECK(searched.shown("E::InE", bottom) == "InE");
    CHECK(searched.shown("E::Other::x", bottom) == "-");
    CHECK(searched.shown("Bottom::Other::x", bottom) == "-");
}

TEST_CASE("NameSearch.whatCannotBeReadInATypeLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    beginType(made, "WithoutType");
    made.add(Tag::Member, {});
    auto const withoutType = method(made);
    made.end();
    beginType(made, "WithoutBase");
    made.add(Tag::Inheritance, { number(At::Type, 5) });
    auto const withoutBase = method(made);
    made.end();
    // The object is of a type of another unit, which is damaged behind its first member.
    auto const toDamaged = made.leading(Tag::PointerType, 0);
    auto const withThis = [&](std::initializer_list<Given> attributes) {
        auto const function = made.begin(Tag::Subprogram, { named("f") });
        made.add(Tag::FormalParameter, attributes);
        made.end();
        return function;
    };
    auto const ofDamaged = withThis({ named("this"), ofType(toDamaged), flag(At::Artificial) });
    // Nor does anything tell what this one leads to.
    auto const ofNothing = withThis({ named("this"), flag(At::Artificial) });
    auto const enumerated = made.add(Tag::ImportedDeclaration, { named("Alias"), refers(At::Import, 0) });
    auto const plain = made.add(Tag::Subprogram, { named("g") });
    made.unit();
    auto const other = made.integer();
    auto const enumeration =
        made.begin(Tag::EnumerationType, { named("E"), ofType(other), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("First"), negative(At::ConstValue, 1) });
    auto const second = made.add(Tag::Enumerator, { named("Second"), negative(At::ConstValue, 2) });
    made.end();
    made.unit();
    auto const type = beginType(made, "Damaged");
    made.member("first", made.integer(), 0);
    auto const last = made.member("last", integer, 0);
    made.end();
    made.retarget(toDamaged, type);
    made.retarget(enumerated, enumeration);
    damage(made, second);
    damage(made, last);
    auto searched = Searched { made };

    for (auto const scope: { withoutType, withoutBase, ofDamaged, ofNothing })
    {
        CAPTURE(scope);
        CHECK(searched.shown("x", scope) == "?1");
    }
    CHECK(searched.find("x", withoutType).detail == "a member without a name cannot be read");
    CHECK(searched.find("x", withoutBase).detail == "a base cannot be read");
    CHECK(searched.find("x", ofNothing).detail == "what `this` leads to is not known");
    // Its text is its number, as not all enumerators of the type are known.
    CHECK(searched.shown("Alias::First", plain) == "?1");
    CHECK(searched.shown("Alias::Second", plain) == "?-");
    CHECK(searched.find("Alias::Second", plain).detail == "an enumeration cannot be read to its end");
}

TEST_CASE("NameSearch.aFunctionThatCannotBeReadToItsEndLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    auto const outer = made.begin(Tag::Subprogram, { named("outer") });
    auto const copy = made.add(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, 0) });
    made.end();
    // The template is declared in another unit.
    auto const instance = made.add(Tag::Subprogram, { refers(At::Specification, 0) });
    auto const whole = made.add(Tag::Subprogram, { refers(At::Specification, 0) });
    beginType(made, "S");
    auto const declared = made.begin(Tag::Subprogram, { named("whole"), flag(At::Declaration) });
    made.add(Tag::TemplateValueParameter, { named("K"), ofType(integer), negative(At::ConstValue, 9) });
    made.end();
    made.end();
    made.retarget(whole, declared);
    made.unit();
    auto const origin = made.begin(Tag::Subprogram, { named("inlined") });
    auto const inOrigin = constant(made, "other", integer, 2);
    made.end();
    made.unit();
    auto const declaration = made.begin(Tag::Subprogram, { named("instance"), flag(At::Declaration) });
    auto const parameter = made.add(Tag::TemplateValueParameter, { named("K"), ofType(integer) });
    made.end();
    made.retarget(copy, origin);
    made.retarget(instance, declaration);
    damage(made, inOrigin);
    damage(made, parameter);
    auto searched = Searched { made };
    // Names are looked for in the unit where the function was written, which cannot be read here.
    CHECK(searched.shown("x", copy, outer) == "?-");
    CHECK(searched.find("x", copy, outer).detail == "the function cannot be read to its end");
    CHECK(searched.shown("x", instance) == "?-");
    CHECK(searched.shown("K", whole) == "9");
}

TEST_CASE("NameSearch.whatIsNamedInWhatIsOfNoUse", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    made.add(Tag::Typedef, { named("Number"), ofType(integer) });
    auto const held = beginType(made, "Held");
    constant(made, "shared", integer, 2);
    made.end();
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::TemplateTypeParameter, { named("T"), ofType(integer) });
    made.add(Tag::TemplateTypeParameter, { named("Q"), ofType(held) });
    made.end();
    beginType(made, "Holder<Held>");
    made.add(Tag::TemplateTypeParameter, { named("U"), ofType(held) });
    auto const inHolder = method(made);
    made.end();
    made.begin(Tag::Namespace, {});
    constant(made, "nameless", integer, 3);
    made.end();
    auto const hides = made.begin(Tag::Subprogram, { named("g") });
    made.add(Tag::Subprogram, { named("x"), flag(At::Declaration) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("T::x", function) == "?-");
    CHECK(searched.find("T::x", function).detail.contains("parameter of a template, or no type"));
    CHECK(searched.shown("Q::shared", function) == "2");
    CHECK(searched.shown("U::shared", inHolder) == "2");
    CHECK(searched.shown("Number::x", function) == "-");
    CHECK(searched.shown("(anonymous namespace)::nameless", function) == "3");
    CHECK(searched.shown("x", hides) == "-");
}

TEST_CASE("NameSearch.whatIsInABlockThatNobodyKnows", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    auto const space = made.begin(Tag::Namespace, { named("n") });
    constant(made, "x", integer, 2);
    constant(made, "only", integer, 3);
    beginType(made, "InN");
    constant(made, "shared", integer, 4);
    made.end();
    made.end();
    beginType(made, "Both");
    constant(made, "shared", integer, 5);
    made.end();
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.begin(Tag::LexicalBlock, {});
    made.add(Tag::ImportedModule, { refers(At::Import, space) });
    made.end();
    beginType(made, "Both");
    constant(made, "shared", integer, 6);
    made.end();
    made.add(Tag::Variable,
             { named("standsFor"), flag(At::Artificial), ofType(integer), negative(At::ConstValue, 7) });
    made.end();
    // One that the copy leaves out, and an enumerator of a block that nobody knows.
    auto const origin = made.begin(Tag::Subprogram, { named("inlined") });
    made.add(Tag::Variable, { named("e"), ofType(integer) });
    made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("e"), negative(At::ConstValue, 8) });
    made.end();
    made.end();
    auto const outer = made.begin(Tag::Subprogram, { named("outer") });
    auto const copy = made.add(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, origin) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("only", function) == "3");
    CHECK(searched.find("x", function).certainty == Certainty::Uncertain);
    CHECK(searched.find("x", function).detail.contains("`using namespace`"));
    CHECK(searched.shown("InN::shared", function) == "4");
    CHECK(searched.shown("Both::shared", function) == "?6");
    CHECK(searched.shown("standsFor", function) == "7");
    CHECK(searched.shown("e", copy, outer) == "?e");
}

TEST_CASE("NameSearch.whatIsFartherOffIsNamedWithItsEnumeration", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    made.begin(Tag::Namespace, { named("a") });
    made.begin(Tag::EnumerationType,
               { named("E"), ofType(integer), number(At::ByteSize, 4), flag(At::EnumClass) });
    made.add(Tag::Enumerator, { named("On"), negative(At::ConstValue, 1) });
    made.end();
    made.end();
    auto const other = made.begin(Tag::Namespace, { named("b") });
    constant(made, "inB", integer, 2);
    made.end();
    // It has nothing itself.
    made.begin(Tag::Namespace, { named("empty") });
    made.add(Tag::ImportedModule, { refers(At::Import, other) });
    made.end();
    constexpr auto TooMany = 70;
    for (auto const index: std::views::iota(0, TooMany))
        beginType(made, std::format("S{}", index));
    constant(made, "deep", integer, 3);
    for ([[maybe_unused]] auto const index: std::views::iota(0, TooMany))
        made.end();
    auto const plain = made.add(Tag::Subprogram, { named("main") });
    auto searched = Searched { made };
    CHECK(searched.shown("E::On", plain) == "?On");
    CHECK(searched.find("E::On", plain).detail.contains("`a::E::On`"));
    CHECK(searched.shown("On", plain) == "-");
    // C++ finds it. This search does not, and says so.
    CHECK(searched.shown("empty::inB", plain) == "?-");
    CHECK(searched.shown("empty::nothing", plain) == "?-");
    CHECK(searched.shown("deep", plain) == "?-");
    CHECK(searched.find("deep", plain).detail.contains("nested"));

    auto small = Searched { made, { .unitBytes = 8 } };
    CHECK(small.shown("a::x", plain) == "?-");
}

TEST_CASE("NameSearch.tooManyOfOneTypeLeaveADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "Many", integer, 1);
    for (auto const index: std::views::iota(std::size_t { 0 }, detail::Names::MostOfAName + 1))
    {
        made.begin(Tag::Namespace, { named(std::format("n{}", index)) });
        made.add(Tag::StructureType, { named("Many"), number(At::ByteSize, 1) });
        made.end();
    }
    made.begin(Tag::Namespace, { named("near") });
    made.add(Tag::StructureType, { named("stat"), number(At::ByteSize, 1) });
    auto const inNear = made.add(Tag::Subprogram, { named("f") });
    made.end();
    constant(made, "stat", integer, 2);
    beginType(made, "S");
    auto const inType = method(made);
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("Many", inNear) == "?1");
    CHECK(searched.find("Many", inNear).detail == "there are too many types of this name");
    auto const info = made.open();
    auto const found = detail::Names {}.typesNamed(info.units().front(), "Many");
    CHECK(found.places.size() == detail::Names::MostOfAName);
    CHECK(found.extent == detail::SearchExtent::Partly);
    CHECK(searched.shown("Many::x", inNear) == "?-");
    CHECK(searched.shown("Many::x", inType) == "?-");
    // A type that is nearer than the variable.
    CHECK(searched.shown("stat", inNear) == "?2");
}

TEST_CASE("NameSearch.whatAnIndexOfAllUnitsSaysIsChecked", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const definition =
        made.add(Tag::Variable, { negative(At::ConstValue, 1), refers(At::Specification, 0) });
    auto const function = made.add(Tag::Subprogram, { named("f"), inFile(1), onLine(1) });
    made.unit();
    auto const declared = made.add(Tag::Variable, { named("declared"), ofType(integer), flag(At::External) });
    auto const large =
        made.add(Tag::Variable,
                 { named("far"), ofType(made.integer()), flag(At::External), negative(At::ConstValue, 2) });
    for (auto const index: std::views::iota(0, 100))
        constant(made, std::format("filler{}", index), integer, index);
    made.retarget(definition, declared);
    auto answer = detail::NamesInUnits { .values = { large }, .functions = { large, 0x7FFF'FFFF } };
    auto const ask = [&answer](detail::QualifiedName const&) {
        return answer;
    };
    auto searched = Searched { made, {}, ask };
    CHECK(searched.shown("far", function) == "?2");
    answer.functions = { large };
    CHECK(searched.shown("far", function) == "2");
    answer.values = std::vector<uint32_t>(detail::Names::MostOfAName + 1, large);
    CHECK(searched.shown("far", function) == "?2");
    CHECK(searched.shown("nowhere::far", function) == "?-");
    CHECK(searched.find("nowhere::far", function).detail == "there are too many of this name");
    answer.missed = "the names are too many";
    CHECK(searched.find("nowhere::far", function).detail == answer.missed);

    // The other unit is too large for an index of its own.
    answer = { .values = { large } };
    auto small = Searched { made, { .unitBytes = 200 }, ask };
    CHECK(small.shown("far", function) == "?-");
    CHECK(small.find("far", function).detail.contains("too much debug information"));
    auto alone = Searched { made };
    CHECK(alone.shown("nowhere::x", function) == "?-");
}

TEST_CASE("NameSearch.typesOfCHideNoVariable", "[symbols]")
{
    constexpr auto C11 = uint64_t { 0x1D };
    auto made = Description { {}, { number(At::Language, C11) } };
    auto const integer = made.integer();
    for (auto const* const name: { "stat", "local", "inner" })
        constant(made, name, integer, 1);
    made.add(Tag::StructureType, { named("stat"), number(At::ByteSize, 1) });
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::StructureType, { named("local"), number(At::ByteSize, 1) });
    made.add(Tag::Typedef, { named("Number"), ofType(integer) });
    made.end();
    auto searched = Searched { made };
    // `struct stat` is another name than `stat`.
    CHECK(searched.shown("stat", function) == "1");
    CHECK(searched.shown("local", function) == "1");
}

TEST_CASE("NameSearch.whatStandsBehindTheFramesLineIsNotMeant", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "called", "twice", "x", "E" })
        constant(made, name, integer, 1);
    auto const space = made.begin(Tag::Namespace, { named("n") });
    constant(made, "x", integer, 2);
    made.end();
    auto const function = made.begin(Tag::Subprogram, { named("f"), inFile(1), onLine(1) });
    auto const behind = [&](Tag tag, std::string_view name) {
        made.add(tag, { named(name), inFile(1), onLine(20), flag(At::Declaration) });
    };
    behind(Tag::Subprogram, "called");
    made.add(Tag::ImportedModule, { refers(At::Import, space), inFile(1), onLine(20) });
    for (auto const value: { 3, 4 })
        made.add(Tag::Variable,
                 { named("twice"), ofType(integer), inFile(1), onLine(20), negative(At::ConstValue, value) });
    made.begin(Tag::StructureType, { named("S"), inFile(1), onLine(20), number(At::ByteSize, 1) });
    constant(made, "shared", integer, 5);
    made.end();
    made.begin(Tag::EnumerationType,
               { named("E"), ofType(integer), number(At::ByteSize, 4), flag(At::EnumClass) });
    made.add(Tag::Enumerator, { named("x"), negative(At::ConstValue, 6) });
    made.end();
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("called", function, {}, 10) == "1");
    CHECK(searched.shown("called", function, {}, 30) == "-");
    // Neither the `using namespace` nor the enumeration, whose enumerators need its name, brings one.
    CHECK(searched.shown("x", function, {}, 10) == "1");
    CHECK(searched.shown("twice", function, {}, 10) == "1");
    CHECK(searched.shown("S::shared", function, {}, 10) == "-");
    CHECK(searched.shown("S::shared", function, {}, 30) == "5");
}

TEST_CASE("NameSearch.theObjectThatALambdaCapturedNeedsTheLambda", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "member", integer, 1);
    auto const type = beginType(made, "S");
    made.member("member", integer, 0);
    auto const around = made.add(Tag::Subprogram, { named("around"), flag(At::Declaration) });
    made.end();
    auto const pointer = made.leading(Tag::PointerType, type);
    made.begin(Tag::Subprogram, { refers(At::Specification, around) });
    made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    made.member("other", integer, 0);
    made.member("this", pointer, 0);
    // The compiler left out the argument that is the lambda.
    auto const call = made.add(Tag::Subprogram, { named("operator()"), flag(At::Declaration) });
    made.end();
    made.end();
    auto searched = Searched { made };
    CHECK(searched.find("member", call).certainty == Certainty::Uncertain);
    CHECK_FALSE(searched.find("member", call).value.has_value());
    CHECK(searched.find("member", call).detail == "it is a member, and there is no object here");
}

TEST_CASE("NameSearch.whatALambdaThatCannotBeReadCapturedIsKnownByItsMember", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const type = beginType(made, "S");
    made.member("member", integer, 0);
    auto const around = made.add(Tag::Subprogram, { named("around"), flag(At::Declaration) });
    made.end();
    auto const pointer = made.leading(Tag::PointerType, type);
    made.begin(Tag::Subprogram, { refers(At::Specification, around) });
    auto const closure = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    made.member("this", pointer, 0);
    auto const call = made.add(Tag::Subprogram, { named("operator()"), flag(At::Declaration) });
    made.end();
    made.end();
    // The compiler kept no place for the argument that is the lambda.
    auto const toClosure = made.leading(Tag::PointerType, closure);
    auto const body = made.begin(Tag::Subprogram, { refers(At::Specification, call) });
    made.add(Tag::FormalParameter, { named("this"), ofType(toClosure), flag(At::Artificial) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("member", body) == "?not available");
    CHECK(searched.find("member", body).detail == "it is a member, and `this` cannot be read");
}

TEST_CASE("NameSearch.aFrameWhoseFunctionIsNotThereHasNoNames", "[symbols]")
{
    auto made = Description {};
    constant(made, "x", made.integer(), 1);
    auto const function = made.add(Tag::Subprogram, { named("f") });
    auto searched = Searched { made };
    CHECK(searched.shown("x", function) == "1");
    CHECK(searched.shown("x", function, 0xffff'fff0) == "?-");
    CHECK(searched.find("x", function, 0xffff'fff0).detail == "nothing is known of the variables here");
}

TEST_CASE("NameSearch.aVariableWhosePlaceCannotBeReadHasNoValue", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    // Its expression is longer than what is left of the unit.
    made.add(Tag::Variable,
             { named("x"),
               ofType(integer),
               { At::Location, dwarf::Form::Exprloc, dwarf::testing::Bytes {}.uleb(1000) } });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("x", function) == "?not available");
}

TEST_CASE("NameSearch.whatOtherUnitsHaveOfAName", "[symbols]")
{
    auto made = Description {};
    auto const definition =
        made.add(Tag::Variable, { negative(At::ConstValue, 1), refers(At::Specification, 0) });
    beginType(made, "S");
    made.add(Tag::Variable, { named("gone"), flag(At::Declaration), flag(At::External) });
    auto const inType = method(made);
    made.end();
    auto const function = made.add(Tag::Subprogram, { named("f"), inFile(1), onLine(1) });
    made.unit();
    auto const declared =
        made.add(Tag::Variable, { named("declared"), ofType(made.integer()), flag(At::Declaration) });
    made.retarget(definition, declared);
    auto answer = detail::NamesInUnits {};
    beginType(made, "S");
    answer.values.push_back(
        made.add(Tag::Variable,
                 { named("gone"), ofType(made.integer()), flag(At::External), negative(At::ConstValue, 2) }));
    made.end();
    answer.functions.push_back(made.add(Tag::Subprogram, { named("own") }));
    made.begin(Tag::Namespace, {});
    answer.functions.push_back(made.add(Tag::Subprogram, { named("own"), flag(At::External) }));
    made.end();
    auto searched = Searched { made, {}, [&answer](detail::QualifiedName const&) { return answer; } };
    // Declared in one unit and defined in another.
    CHECK(searched.shown("declared", function) == "1");
    CHECK(searched.shown("gone", inType) == "2");
    // Functions that other units have for themselves.
    CHECK(searched.shown("own", function) == "-");
}

TEST_CASE("NameSearch.whatHasTooManyEntriesLeavesADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    auto const small = made.add(Tag::Subprogram, { named("small") });
    made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    made.addMany(Tag::Enumerator, detail::Types::MostMembers + 1);
    made.end();
    made.unit();
    constant(made, "x", made.integer(), 2);
    auto const large = made.begin(Tag::Subprogram, { named("large") });
    made.addMany(Tag::UnspecifiedType, detail::Types::MostEntries + 1);
    made.end();
    auto searched = Searched { made };
    // One of the enumerators behind those that were looked at may have the name.
    CHECK(searched.shown("x", small) == "?1");
    CHECK(searched.shown("a::nothing", small) == "?-");
    CHECK(searched.shown("x", large) == "?2");
    CHECK(searched.find("x", large).detail == "the function cannot be read to its end");
}

TEST_CASE("NameSearch.aMemberOfAnInterfaceNeedsAnObject", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "member", integer, 1);
    // No language that this library knows has such types.
    auto const type = made.begin(Tag::InterfaceType, { named("I"), number(At::ByteSize, 4) });
    made.member("member", integer, 0);
    made.end();
    auto const pointer = made.leading(Tag::PointerType, type);
    auto const function = made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::FormalParameter, { named("this"), ofType(pointer), flag(At::Artificial) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.shown("member", function) == "?-");
    CHECK(searched.find("member", function).detail == "it is a member, and `this` cannot be read");
}

namespace
{

/// A function deep in namespaces, where every search has to work out many paths.
struct Crowded
{
    /// @param imports How many `using namespace` stand beside the function.
    /// @param targets How many namespaces they name.
    Crowded(uint32_t imports, uint32_t targets)
    {
        constexpr auto Depth = 60;
        auto const integer = made.integer();
        for (auto const depth: std::views::iota(0, Depth))
            made.begin(Tag::Namespace, { named(std::format("n{}", depth)) });
        auto places = std::vector<uint32_t> {};
        for (auto const target: std::views::iota(0U, targets))
        {
            places.push_back(made.begin(Tag::Namespace, { named(std::format("m{}", target)) }));
            made.end();
        }
        function = made.begin(Tag::Subprogram, { named("run") });
        constant(made, "local", integer, 1);
        made.end();
        for (auto const import: std::views::iota(0U, imports))
            made.add(Tag::ImportedModule, { refers(At::Import, places[import % targets]) });
        for ([[maybe_unused]] auto const depth: std::views::iota(0, Depth))
            made.end();
        constant(made, "x", integer, 2);
    }

    Description made {};
    uint32_t function = 0;
};

constexpr auto TooMuch = "there is too much debug information here to look for names";

} // namespace

TEST_CASE("NameSearch.theImportsOfAUnitAreReadOnceInASearch", "[symbols]")
{
    constexpr auto Imports = 5'000U;
    // Reads a name the second time, when the index of the unit is there.
    auto const bytesFor = [](uint32_t targets, std::string_view name, std::string_view expected) {
        auto crowded = Crowded { Imports, targets };
        auto searched = Searched { crowded.made };
        CHECK(searched.shown(name, crowded.function) == expected);
        auto const before = searched.bytesRead();
        CHECK(searched.shown(name, crowded.function) == expected);
        return searched.bytesRead() - before;
    };
    // The path of the scope they are in is not read for each import, nor all of them for each directive.
    constexpr auto MostOfAnImport = 150U;
    CHECK(bytesFor(1, "x", "2") < uint64_t { Imports } * MostOfAnImport);
    CHECK(bytesFor(60, "x", "2") < uint64_t { Imports } * MostOfAnImport);
    // What is nearer than any namespace needs none of them.
    CHECK(bytesFor(60, "local", "1") < Imports);
}

TEST_CASE("NameSearch.aSearchEndsWhereItsBudgetDoes", "[symbols]")
{
    constexpr auto Budget = uint64_t { 4'000 };
    auto crowded = Crowded { 5'000, 60 };
    auto searched = Searched { crowded.made, {}, nullptr, nullptr, Budget };
    // The index of the unit is made once, and is not of the search.
    CHECK(searched.shown("local", crowded.function) == "1");
    for (auto const name: { "x", "::x", "n0::x", "n0::n1::x", "m3::x", "nothing" })
    {
        CAPTURE(name);
        auto const before = searched.bytesRead();
        auto const found = searched.find(name, crowded.function);
        // What was begun is read to its end: a path, or a step of a walk.
        CHECK(searched.bytesRead() - before < 2 * Budget);
        CHECK(found.certainty == Certainty::Uncertain);
        CHECK(found.detail == TooMuch);
    }
    CHECK(searched.shown("local", crowded.function) == "1");
}

TEST_CASE("NameSearch.anIndexThatIsMadeOnceIsNotOfTheSearch", "[symbols]")
{
    constexpr auto Fillers = 200;
    constexpr auto Budget = uint64_t { 1'000 };
    auto made = Description {};
    static_cast<void>(made.integer());
    made.begin(Tag::Namespace, { named("n") });
    auto const function = made.add(Tag::Subprogram, { named("f") });
    made.end();
    // Another unit whose index takes more than a search may read.
    auto const other = [&](std::string_view name, int64_t value) {
        made.unit();
        auto const integer = made.integer();
        // No variables: those of the unit the search reads itself.
        for ([[maybe_unused]] auto const index: std::views::iota(0, Fillers))
            static_cast<void>(made.integer());
        return made.add(
            Tag::Variable,
            { named(name), ofType(integer), flag(At::External), negative(At::ConstValue, value) });
    };
    auto const once = other("once", 1);
    // More units than indexes are kept of.
    constexpr auto Many = (2 * detail::Names::MostIndexes) + 1;
    auto often = std::vector<uint32_t> {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, Many))
        often.push_back(other("often", 2));

    auto wasRead = false;
    auto searched = std::optional<Searched> {};
    auto const ask = [&](detail::QualifiedName const& name) {
        wasRead = true;
        return detail::NamesInUnits { .values =
                                          name.parts().back() == "once" ? std::vector { once } : often };
    };
    searched.emplace(made, detail::NameLimits {}, ask, nullptr, Budget);

    auto const before = searched->bytesRead();
    CHECK(searched->shown("once", function) == "1");
    auto const ofOne = searched->bytesRead() - before;
    CHECK(wasRead);
    CHECK(ofOne > 2 * Budget);
    CHECK(searched->shown("once", function) == "1");
    CHECK(searched->bytesRead() - before < ofOne + (2 * Budget));

    // The indexes of the rest would be made anew by each search, which must end.
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
    {
        auto const start = searched->bytesRead();
        CHECK(searched->find("often", function).detail == TooMuch);
        CHECK(searched->bytesRead() - start < (detail::Names::MostIndexes + 1) * ofOne);
    }
}

TEST_CASE("NameSearch.aSpentBudgetNeverMakesAWrongAnswerCertain", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    constant(made, "x", integer, 1);
    auto const named0 = made.begin(Tag::Namespace, { named("a") });
    constant(made, "x", integer, 2);
    auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
    made.add(Tag::Member,
             { named("s"),
               ofType(integer),
               flag(At::External),
               flag(At::Declaration),
               negative(At::ConstValue, 3) });
    made.end();
    made.end();
    made.begin(Tag::Namespace, { named("b") });
    made.add(Tag::ImportedModule, { refers(At::Import, named0) });
    auto const type = made.begin(Tag::StructureType, { named("T"), number(At::ByteSize, 4) });
    made.add(Tag::Inheritance, { ofType(base) });
    auto const method = made.begin(Tag::Subprogram, { named("f") });
    made.begin(Tag::EnumerationType, { named("E"), ofType(integer) });
    made.add(Tag::Enumerator, { named("e"), negative(At::ConstValue, 4) });
    made.end();
    auto const closure = made.begin(Tag::StructureType, { number(At::ByteSize, 1) });
    auto const lambda = made.begin(Tag::Subprogram, { named("operator()") });
    made.end();
    made.end();
    made.end();
    made.end();
    made.end();
    static_cast<void>(type);
    static_cast<void>(closure);

    auto whole = Searched { made };
    for (auto const name:
         { "x", "::x", "a::x", "b::x", "s", "a::Base::s", "e", "E::e", "Base::s", "nothing" })
        for (auto const scope: { method, lambda })
        {
            CAPTURE(name, scope);
            auto const expected = whole.shown(name, scope);
            // One budget after another, until one suffices.
            constexpr auto Step = uint64_t { 31 };
            constexpr auto Most = 200U;
            auto isEnough = false;
            for (auto const at: std::views::iota(0U, Most))
            {
                auto const shown = Searched { made, {}, nullptr, nullptr, at * Step }.shown(name, scope);
                if (!shown.starts_with('?'))
                    CHECK(shown == expected);
                isEnough = shown == expected;
            }
            CHECK(isEnough);
        }
}

TEST_CASE("NameSearch.eachStepMayBeTheLastOfItsBudget", "[symbols]")
{
    // A search asks between any two entries whether it may read on. Each of these has a list of its own to
    // go through: what the function has beside its variables, directives that bring others, what stands for a
    // member of a union without a name, entries of an unknown kind, and functions of other units.
    constexpr auto Unknown = static_cast<Tag>(0x5001);
    auto made = Description {};
    auto const integer = made.integer();
    auto const inner = made.begin(Tag::Namespace, { named("a") });
    constant(made, "x", integer, 2);
    made.end();
    auto const outer = made.begin(Tag::Namespace, { named("b") });
    made.add(Tag::ImportedModule, { refers(At::Import, inner) });
    made.add(Tag::ImportedModule, { refers(At::Import, inner) });
    made.end();
    made.add(Unknown, { named("strange") });
    made.add(Unknown, { named("stranger") });
    auto const function = made.begin(Tag::Subprogram, { named("f"), inFile(1), onLine(1) });
    made.add(Tag::ImportedModule, { refers(At::Import, outer) });
    made.add(Tag::Variable,
             { named("m"), ofType(integer), flag(At::Artificial), negative(At::ConstValue, 3) });
    for ([[maybe_unused]] auto const index: std::views::iota(0, 2))
    {
        made.begin(Tag::UnionType, { number(At::ByteSize, 4) });
        made.add(Tag::Member, { named("m"), ofType(integer), inFile(1), onLine(2) });
        made.end();
    }
    made.end();
    made.unit();
    auto answer = detail::NamesInUnits {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 2))
    {
        made.begin(Tag::Namespace, { named("other") });
        answer.functions.push_back(made.add(Tag::Subprogram, { named("own") }));
        made.end();
    }
    answer.values.push_back(constant(made, "far", integer, 4));
    auto const ask = [&answer](detail::QualifiedName const&) {
        return answer;
    };
    auto whole = Searched { made, {}, ask };
    for (auto const name: { "x", "m", "far", "own", "strange", "nothing", "b::x" })
    {
        CAPTURE(name);
        auto const expected = whole.shown(name, function);
        auto isEnough = false;
        for (auto const budget: std::views::iota(uint64_t { 0 }, uint64_t { 3'000 }))
        {
            auto const shown = Searched { made, {}, ask, nullptr, budget }.shown(name, function);
            if (!shown.starts_with('?') && shown != expected)
                FAIL_CHECK("with " << budget << " bytes: " << shown << " and not " << expected);
            isEnough = shown == expected;
            if (isEnough && !shown.starts_with('?'))
                break;
        }
        CHECK(isEnough);
    }
}

TEST_CASE("NameSearch.aSearchCountsWhatItReadsOfTypesInOtherUnits", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    for (auto const* const name: { "x", "inBase", "none" })
        constant(made, name, integer, 100);
    made.begin(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const method = made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
    made.end();
    auto places = std::map<std::string, std::vector<uint32_t>, std::less<>> {};
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 12))
    {
        made.unit();
        auto const other = made.integer();
        auto const base = made.begin(Tag::StructureType, { named("Base"), number(At::ByteSize, 4) });
        made.add(Tag::Variable, { named("inBase"), ofType(other), negative(At::ConstValue, 9) });
        made.end();
        places["Base"].push_back(base);
        places["S"].push_back(made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) }));
        made.add(Tag::Inheritance, { ofType(base), number(At::DataMemberLocation, 0) });
        made.add(Tag::Variable, { named("x"), ofType(other), negative(At::ConstValue, 8) });
        places["Mode"].push_back(
            made.begin(Tag::EnumerationType, { named("Mode"), ofType(other), number(At::ByteSize, 4) }));
        made.add(Tag::Enumerator, { named("On"), negative(At::ConstValue, 7) });
        made.end();
        made.end();
    }
    auto asked = 0;
    auto const ask = [&places, &asked](std::span<std::string_view const> path) {
        ++asked;
        auto const found = places.find(path.back());
        return detail::NamedPlaces { .places =
                                         found != places.end() ? found->second : std::vector<uint32_t> {},
                                     .extent = detail::SearchExtent::Whole };
    };
    // The other units are not read behind the budget. The first search makes the indexes, which do not count,
    // and keeps nothing of what it had no budget for.
    constexpr auto Budget = uint64_t { 200 };
    auto cutShort = Searched { made, {}, nullptr, ask, Budget };
    CHECK(cutShort.shown("x", method).starts_with('?'));
    auto const before = cutShort.bytesRead();
    CHECK(cutShort.shown("x", method).starts_with('?'));
    CHECK(cutShort.bytesRead() - before < 3 * Budget);
    CHECK(asked == 2);
    using Row = std::pair<std::string_view, std::string_view>;
    for (auto const& [name, expected]: { Row { "x", "8" },
                                         Row { "inBase", "9" },
                                         Row { "none", "100" },
                                         Row { "S::x", "8" },
                                         Row { "S::inBase", "9" },
                                         Row { "Mode::On", "On" } })
    {
        CAPTURE(name);
        auto isEnough = false;
        auto cut = 0;
        for (auto const budget: std::views::iota(uint64_t { 0 }, uint64_t { 1'500 }))
        {
            // What a budget is not enough for is never the global, for certain.
            auto searched = Searched { made, {}, nullptr, ask, budget * 24 };
            auto const shown = searched.shown(name, method);
            isEnough = shown == expected;
            if (isEnough)
                break;
            ++cut;
            if (!shown.starts_with('?'))
                FAIL_CHECK("with " << budget * 24 << " bytes: " << shown << " and not " << expected);
        }
        CHECK(isEnough);
        CHECK(cut > 100);
    }
}

TEST_CASE("NameSearch.tooManyMeaningsLeaveADoubt", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const crowded = made.begin(Tag::Subprogram, { named("f") });
    // Nobody knows which code is in this block, so each may be meant.
    made.begin(Tag::LexicalBlock, {});
    for (auto const index: std::views::iota(0, 1100))
        constant(made, "x", integer, index);
    made.end();
    made.end();
    auto const typed = made.begin(Tag::Subprogram, { named("g") });
    for ([[maybe_unused]] auto const index:
         std::views::iota(std::size_t { 0 }, detail::Names::MostOfAName + 1))
        made.add(Tag::StructureType, { named("T"), number(At::ByteSize, 1) });
    made.end();
    auto searched = Searched { made };
    CHECK(searched.find("x", crowded).certainty == Certainty::Uncertain);
    CHECK(searched.shown("T::x", typed) == "?-");
    CHECK(searched.find("T::x", typed).detail.contains("too many"));
}
