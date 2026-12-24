// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>

// Types that one unit declares and others describe.

namespace dwarf = isoline::dwarf;
using namespace isoline::symbols;
using namespace isoline::symbols::testing;
using detail::WhyIncomplete;
using dwarf::At;
using dwarf::Tag;

namespace
{

/// Adds a description of a type to a unit.
using Describe = void (*)(Description&);

/// Finds types over all units of a description.
class Program
{
  public:
    /// @param description The program, which must outlive this object.
    /// @param allowance What the index over all units may take, in bytes.
    explicit Program(Description& description, uint64_t allowance = uint64_t { 1 } << 20U):
        _info { description.open() },
        _index { detail::FunctionIndex::of(
            _info, detail::ReadMeter { _info.counters(), std::numeric_limits<uint32_t>::max() }, allowance) },
        _complete { _info, _names, [this](std::span<std::string_view const> path) {
                       ++asked;
                       return detail::NamedPlaces { .places = _index.types(path),
                                                    .extent = _index.lostName(path.back()).has_value()
                                                                  ? detail::SearchExtent::Partly
                                                                  : detail::SearchExtent::Whole };
                   } }
    {
    }

    [[nodiscard]] detail::CompleteTypes::Answer find(uint32_t declaration)
    {
        auto const entry = _info.entryAt(declaration);
        REQUIRE(entry.has_value());
        return _complete.of(*entry);
    }

    [[nodiscard]] detail::Type type(uint32_t place)
    {
        auto const entry = _info.entryAt(place);
        REQUIRE(entry.has_value());
        return detail::Types { _names, &_complete }.of(*entry);
    }

    [[nodiscard]] detail::CompleteTypes& complete() noexcept { return _complete; }
    [[nodiscard]] dwarf::DebugInfo const& info() const noexcept { return _info; }
    [[nodiscard]] detail::Names& names() noexcept { return _names; }

    uint32_t asked = 0; ///< How often all units were asked.

  private:
    dwarf::DebugInfo _info;
    detail::Names _names;
    detail::FunctionIndex _index;
    detail::CompleteTypes _complete;
};

/// Begins `struct S`.
void beginS(Description& made, uint64_t bytes = 8, Tag tag = Tag::StructureType)
{
    made.begin(tag, { named("S"), number(At::ByteSize, bytes) });
}

/// Describes `struct S { int a; int b; }`.
void plain(Description& made)
{
    auto const integer = made.integer();
    beginS(made);
    made.member("a", integer, 0);
    made.member("b", integer, 4);
    made.end();
}

/// Describes an S with one member.
/// @tparam Type Adds the type of the member.
template <uint32_t (*Type)(Description&)>
void with(Description& made)
{
    auto const its = Type(made);
    beginS(made);
    made.member("a", its, 0);
    made.end();
}

/// Adds `struct Part` with a member of a name.
template <char Member>
uint32_t part(Description& made)
{
    auto const integer = made.integer();
    auto const result = made.begin(Tag::StructureType, { named("Part"), number(At::ByteSize, 4) });
    made.member(std::string(1, Member), integer, 0);
    made.end();
    return result;
}

/// Adds a pointer to such a Part.
template <char Member>
uint32_t pointerToPart(Description& made)
{
    auto const target = part<Member>(made);
    return made.leading(Tag::PointerType, target);
}

/// Adds a Part that is only declared.
uint32_t declaredPart(Description& made)
{
    return made.add(Tag::StructureType, { named("Part"), flag(At::Declaration) });
}

/// Adds an enumeration with a value.
template <int64_t Value>
uint32_t enumeration(Description& made)
{
    auto const result = made.begin(Tag::EnumerationType, { named("E"), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("One"), negative(At::ConstValue, Value) });
    made.end();
    return result;
}

/// Adds an array of numbers.
template <uint64_t Count>
uint32_t arrayOf(Description& made)
{
    return made.array(made.integer(), { Count });
}

/// Describes an S whose virtual base is where an expression says.
template <uint8_t Offset>
void virtualBase(Description& made)
{
    auto const base = part<'x'>(made);
    beginS(made);
    made.add(Tag::Inheritance,
             { ofType(base),
               number(At::Virtuality, 1),
               expression(At::DataMemberLocation, dwarf::testing::Bytes {}.u8(Offset)) });
    made.end();
}

/// Describes nothing.
void nothing(Description& /*made*/)
{
}

} // namespace

TEST_CASE("CompleteTypes.ofOneNameMustBeAlikeInAllUnits", "[symbols]")
{
    struct Row
    {
        std::string_view what;
        Describe first;
        Describe second;
        std::optional<WhyIncomplete> why; ///< Nothing where the type is found.
    };
    auto const rows = std::to_array<Row>({
        { "nobody describes it", nothing, nothing, WhyIncomplete::NotDescribed },
        { "one unit does", nothing, plain, std::nullopt },
        { "two do", plain, plain, std::nullopt },
        { "a class is a struct",
          plain,
          [](Description& made) {
              auto const integer = made.integer();
              beginS(made, 8, Tag::ClassType);
              // What is static, or a function, is no part of its values.
              made.add(Tag::Member, { named("all"), ofType(integer), flag(At::Declaration) });
              made.member("a", integer, 0);
              made.add(Tag::Subprogram, { named("f"), flag(At::Declaration) });
              made.member("b", integer, 4);
              made.end();
          },
          std::nullopt },
        { "a member less",
          plain,
          [](Description& made) {
              auto const integer = made.integer();
              beginS(made);
              made.member("a", integer, 0);
              made.end();
          },
          WhyIncomplete::NotAlike },
        { "a member elsewhere",
          plain,
          [](Description& made) {
              auto const integer = made.integer();
              beginS(made);
              made.member("a", integer, 4);
              made.member("b", integer, 0);
              made.end();
          },
          WhyIncomplete::NotAlike },
        { "a member of another name",
          plain,
          [](Description& made) {
              auto const integer = made.integer();
              beginS(made);
              made.member("a", integer, 0);
              made.member("c", integer, 4);
              made.end();
          },
          WhyIncomplete::NotAlike },
        { "another size", plain, [](Description& made) { beginS(made, 12); }, WhyIncomplete::NotAlike },
        { "a union",
          plain,
          [](Description& made) { beginS(made, 8, Tag::UnionType); },
          WhyIncomplete::NotAlike },
        { "alike in what is in it", with<part<'x'>>, with<part<'x'>>, std::nullopt },
        { "not alike in what is in it", with<part<'x'>>, with<part<'y'>>, WhyIncomplete::NotAlike },
        { "behind a pointer the name counts",
          with<pointerToPart<'x'>>,
          with<pointerToPart<'y'>>,
          std::nullopt },
        { "enumerators", with<enumeration<1>>, with<enumeration<1>>, std::nullopt },
        { "another enumerator", with<enumeration<-1>>, with<enumeration<1>>, WhyIncomplete::NotAlike },
        { "arrays", with<arrayOf<2>>, with<arrayOf<2>>, std::nullopt },
        { "another array", with<arrayOf<1>>, with<arrayOf<2>>, WhyIncomplete::NotAlike },
        { "a virtual base", virtualBase<16>, virtualBase<16>, std::nullopt },
        { "a virtual base elsewhere", virtualBase<16>, virtualBase<17>, WhyIncomplete::NotAlike },
        { "a part that only one unit describes", with<part<'x'>>, with<declaredPart>, std::nullopt },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto made = Description {};
        auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
        made.unit();
        row.first(made);
        made.unit();
        row.second(made);
        auto program = Program { made };
        auto const found = program.find(declared);
        CHECK(found.entry.has_value() == !row.why.has_value());
        CHECK(found.why == row.why.value_or(WhyIncomplete::NotDescribed));
        auto const type = program.type(declared);
        CHECK(type.kind
              == (row.why.has_value() ? detail::TypeKind::Incomplete : detail::TypeKind::Structure));
        CHECK(type.declaration.has_value() == !row.why.has_value());
        CHECK(program.names().typeName(type.written) == "S");
    }
}

TEST_CASE("CompleteTypes.isNeverOneOfAnotherScope", "[symbols]")
{
    auto made = Description {};
    auto const declare = [&made](std::string_view name) {
        return made.add(Tag::StructureType, { named(name), flag(At::Declaration) });
    };
    auto const describe = [&made](std::string_view name) {
        return made.add(Tag::StructureType, { named(name), number(At::ByteSize, 1) });
    };
    auto const atRoot = declare("S");
    made.begin(Tag::Namespace, { named("a") });
    auto const inA = declare("S");
    made.begin(Tag::StructureType, { named("Outer"), flag(At::Declaration) });
    auto const inOuter = declare("S");
    made.end();
    made.end();
    made.begin(Tag::Namespace, { named("lib") });
    made.begin(Tag::Namespace, { named("v1"), flag(At::ExportSymbols) });
    auto const inV1 = declare("S");
    made.end();
    made.end();
    made.begin(Tag::Namespace, {});
    auto const hidden = declare("OfUnit");
    made.end();
    made.begin(Tag::Subprogram, { named("f") });
    auto const local = declare("OfFunction");
    made.end();
    auto const moved = declare("Moved");
    auto const shared = declare("Shared");

    made.unit();
    made.begin(Tag::Namespace, { named("a") });
    auto const describedInA = describe("S");
    made.begin(Tag::StructureType, { named("Outer"), number(At::ByteSize, 1) });
    auto const describedInOuter = describe("S");
    made.end();
    made.end();
    made.begin(Tag::Namespace, { named("lib") });
    made.begin(Tag::Namespace, { named("v2"), flag(At::ExportSymbols) });
    describe("S");
    made.end();
    made.end();
    describe("OfUnit");
    describe("OfFunction");
    // One in a function or in a namespace without a name is not the one that others mean.
    auto const describedShared = describe("Shared");
    made.begin(Tag::Namespace, {});
    made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, 2) });
    made.end();
    made.begin(Tag::Subprogram, { named("g") });
    made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, 3) });
    made.end();
    made.begin(Tag::Namespace, { named("b") });
    auto const promised = declare("Moved");
    made.end();
    made.add(Tag::StructureType, { refers(At::Specification, promised), number(At::ByteSize, 1) });
    auto program = Program { made };

    auto const placeOf = [&program](uint32_t declaration) -> uint64_t {
        auto const found = program.find(declaration);
        return found.entry.has_value() ? found.entry->offset() : 0;
    };
    CHECK(placeOf(inA) == describedInA);
    CHECK(placeOf(inOuter) == describedInOuter);
    CHECK(placeOf(shared) == describedShared);
    CHECK(placeOf(atRoot) == 0);
    CHECK(placeOf(inV1) == 0);
    CHECK(placeOf(hidden) == 0);
    CHECK(placeOf(local) == 0);
    // What stands elsewhere than what it is in may be any of its name.
    CHECK(placeOf(moved) == 0);
    CHECK(program.find(moved).why == WhyIncomplete::NotAllRead);
}

TEST_CASE("CompleteTypes.templatesAreMadeOfTheSameTypes", "[symbols]")
{
    auto made = Description {};
    auto const declare = [&made](std::string_view name) {
        return made.add(Tag::StructureType, { named(name), flag(At::Declaration) });
    };
    auto const ofShared = declare("Box<Shared>");
    auto const ofLocal = declare("Box<Local>");
    auto const ofOwn = declare("Box<Own>");
    auto const ofNameless = declare("Box<(anonymous namespace)::Shared>");
    auto const withoutArguments = declare("Bare");
    made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::StructureType, { named("Own"), number(At::ByteSize, 1) });
    made.end();

    made.unit();
    auto const describe = [&made](std::string_view name, uint32_t argument) {
        auto const result = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 1) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
        made.end();
        return result;
    };
    auto const shared = made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, 1) });
    auto const own = made.add(Tag::StructureType, { named("Own"), number(At::ByteSize, 1) });
    made.begin(Tag::Subprogram, { named("g") });
    auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 1) });
    made.end();
    auto const described = describe("Box<Shared>", shared);
    describe("Box<Local>", local);
    describe("Box<Own>", own);
    describe("Box<(anonymous namespace)::Shared>", shared);
    describe("Bare", shared);
    auto program = Program { made };

    auto const found = program.find(ofShared);
    REQUIRE(found.entry.has_value());
    CHECK(found.entry->offset() == described);
    for (auto const each: { ofLocal, ofOwn, ofNameless, withoutArguments })
        CHECK_FALSE(program.find(each).entry.has_value());
}

TEST_CASE("CompleteTypes.saysSoWhereNotAllWasRead", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const array = made.array(declared, { 2 });
    made.unit();
    plain(made);

    auto small = Program { made, 8 };
    CHECK(small.find(declared).why == WhyIncomplete::NotAllRead);
    CHECK(small.type(array).kind == detail::TypeKind::Incomplete);
    CHECK(small.type(array).whyIncomplete == WhyIncomplete::NotAllRead);

    auto program = Program { made };
    CHECK(program.type(array).bytes == 16);
    auto const& info = program.info();
    auto const entry = info.entryAt(declared);
    REQUIRE(entry.has_value());
    auto alone = detail::CompleteTypes { info, program.names(), nullptr };
    CHECK_FALSE(alone.of(*entry).entry.has_value());
    // An index that names a place where nothing is.
    auto astray =
        detail::CompleteTypes { info, program.names(), [](std::span<std::string_view const>) {
                                   return detail::NamedPlaces { .places = { 0x7FFF'FFFF },
                                                                .extent = detail::SearchExtent::Whole };
                               } };
    CHECK(astray.of(*entry).why == WhyIncomplete::NotAllRead);
}

TEST_CASE("CompleteTypes.keepsNoMoreThanItMay", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.unit();
    plain(made);
    auto program = Program { made };
    auto& complete = program.complete();

    CHECK(complete.keptBytes() == 0);
    CHECK(program.find(declared).entry.has_value());
    CHECK(program.find(declared).entry.has_value());
    CHECK(program.asked == 1);
    CHECK(complete.keptBytes() > 0);
    complete.trim(1);
    CHECK(complete.keptBytes() == 0);
    CHECK(program.find(declared).entry.has_value());
    CHECK(program.asked == 2);
    CHECK(complete.keptBytes() == 0);
}
