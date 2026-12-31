// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/detail/CompleteTypes.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/FunctionIndex.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/FakeGuest.hpp>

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

/// Who tells what a type is in.
enum class Scopes : uint8_t
{
    OfTheirUnits, ///< The index of each unit.
    OfAllUnits,   ///< The index over all units, where it knows.
};

/// Finds types over all units of a description.
class Program
{
  public:
    /// @param description The program, which must outlive this object.
    /// @param allowance What the index over all units may take, in bytes.
    /// @param scopes Who tells what a type is in.
    /// @param limits What the indexes of units may take.
    explicit Program(Description& description,
                     uint64_t allowance = uint64_t { 1 } << 20U,
                     Scopes scopes = Scopes::OfAllUnits,
                     detail::NameLimits const& limits = {}):
        _info { description.open() },
        _names { limits },
        _index { detail::FunctionIndex::of(
            _info, detail::ReadMeter { _info.counters(), std::numeric_limits<uint32_t>::max() }, allowance) },
        _complete { _info,
                    _names,
                    [this](std::span<std::string_view const> path) {
                        ++asked;
                        return detail::NamedPlaces { .places = _index.types(path),
                                                     .extent = _index.mayLackType(path.back())
                                                                   ? detail::SearchExtent::Partly
                                                                   : detail::SearchExtent::Whole };
                    },
                    scopes == Scopes::OfTheirUnits
                        ? detail::AskForScope {}
                        : [this](std::string_view name,
                                 uint64_t place) { return _index.scopeOfType(name, place); } }
    {
    }

    /// How many bytes were read so far.
    [[nodiscard]] uint64_t bytesRead() const
    {
        return std::ranges::fold_left(_info.counters().bytes, uint64_t { 0 }, std::plus {});
    }

    [[nodiscard]] detail::CompleteTypes::Answer find(uint32_t declaration,
                                                     uint64_t budget = detail::Types::BytesToComplete)
    {
        auto const entry = _info.entryAt(declaration);
        REQUIRE(entry.has_value());
        auto meter = detail::ReadMeter { _info.counters(), budget };
        auto indexed = detail::IndexedUnits {};
        return _complete.of(*entry, meter, indexed);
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

/// Describes an S whose member has no type that can be read.
void leadsNowhere(Description& made)
{
    beginS(made);
    made.member("a", 0x7FFF'FFFF, 0);
    made.end();
}

/// Describes an S with a member whose type is said by two entries.
void completesAnother(Description& made)
{
    auto const inner = made.add(Tag::StructureType, { named("Inner"), number(At::ByteSize, 4) });
    auto const completed = made.add(Tag::StructureType, { refers(At::Specification, inner) });
    beginS(made);
    made.member("a", completed, 0);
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

/// Describes an S that is an enum of Rust with one variant, which has a value or a list, and two members that
/// may be the discriminant.
/// @tparam Value What picks the variant.
/// @tparam Discriminant Which member it is; 2 for none, and 3 for one that is no entry.
/// @tparam Last The last value of a list; 0 for a variant that has a value.
template <uint64_t Value, uint32_t Discriminant, uint64_t Last = 0>
void variants(Description& made)
{
    auto const byte = made.base("u8", dwarf::Encoding::Unsigned, 1);
    auto const fields = made.begin(Tag::StructureType, { named("Fields"), number(At::ByteSize, 8) });
    made.member("__0", byte, 4);
    made.end();
    beginS(made);
    auto const discriminant = Discriminant == 3 ? number(At::Discr, 1) : refers(At::Discr, 0);
    auto const part =
        Discriminant == 2 ? made.begin(Tag::VariantPart, {}) : made.begin(Tag::VariantPart, { discriminant });
    auto const members = std::array { made.member("", byte, 0), made.member("", byte, 1) };
    if (Discriminant < members.size())
        made.retarget(part, members.at(Discriminant));
    auto const list = dwarf::testing::Bytes {}.u8(1).uleb(Value).uleb(Last);
    made.begin(Tag::Variant,
               { Last == 0 ? number(At::DiscrValue, Value)
                           : Given { At::DiscrList,
                                     dwarf::Form::Block,
                                     dwarf::testing::Bytes {}.uleb(list.size()).append(list) } });
    made.member("Some", fields, 0);
    made.end();
    made.end();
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

/// Adds a pointer to a Part that is only declared.
uint32_t pointerToDeclaredPart(Description& made)
{
    auto const target = made.add(Tag::StructureType, { named("Part"), flag(At::Declaration) });
    return made.leading(Tag::PointerType, target);
}

/// What the entries of a type say of it.
enum class Told : uint8_t
{
    Declared,
    Described,
    Aliased, ///< It is a typedef of a number.
};

/// Adds a type of one name in a namespace, or in none.
/// @tparam Space The name of the namespace, 0 for none.
template <char Space, Told What>
uint32_t partIn(Description& made)
{
    auto const integer = made.integer();
    if constexpr (Space != 0)
        made.begin(Tag::Namespace, { named(std::string(1, Space)) });
    auto const result =
        What == Told::Aliased
            ? made.add(Tag::Typedef, { named("Part"), ofType(integer) })
            : made.add(Tag::StructureType,
                       { named("Part"),
                         What == Told::Declared ? flag(At::Declaration) : number(At::ByteSize, 4) });
    if constexpr (Space != 0)
        made.end();
    return result;
}

/// Adds a pointer to such a type.
template <char Space, Told What>
uint32_t pointerIn(Description& made)
{
    auto const target = partIn<Space, What>(made);
    return made.leading(Tag::PointerType, target);
}

/// Adds a type that only its unit means, which another one may have, too.
/// @tparam Function The name of the function that it is in, 0 for a namespace without a name.
template <char Function>
uint32_t partOfOneUnit(Description& made)
{
    if constexpr (Function != 0)
        made.begin(Tag::Subprogram, { named(std::string(1, Function)) });
    else
        made.begin(Tag::Namespace, {});
    auto const result = made.add(Tag::StructureType, { named("Part"), number(At::ByteSize, 4) });
    made.end();
    return result;
}

/// Adds a pointer to a type in a namespace without a name.
uint32_t pointerToPartOfOneUnit(Description& made)
{
    auto const target = partOfOneUnit<0>(made);
    return made.leading(Tag::PointerType, target);
}

/// Describes a list whose nodes lead to the list and to each other.
/// @tparam Last The name of the last member of a node.
template <char Last>
void list(Description& made)
{
    auto const integer = made.integer();
    // The first is S, the second its node: each pointer is written before what it leads to.
    auto const place = made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) });
    auto const node = made.begin(Tag::StructureType, { named("Node"), number(At::ByteSize, 12) });
    made.member("list", made.leading(Tag::PointerType, place), 0);
    made.member("next", made.leading(Tag::PointerType, node), 4);
    made.member(std::string(1, Last), integer, 8);
    made.end();
    made.member("head", made.leading(Tag::PointerType, node), 0);
    made.end();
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

/// Adds a pointer to a structure without a name, whose member is a pointer to itself.
/// @tparam Member The name of the member.
template <char Member>
uint32_t pointerToNameless(Description& made)
{
    auto const target = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    auto const pointer = made.leading(Tag::PointerType, target);
    made.member(std::string(1, Member), pointer, 0);
    made.end();
    return pointer;
}

/// Adds a number of a size.
uint32_t numberOf(Description& made, uint64_t bytes)
{
    return made.base(std::format("int{}", 8 * bytes), dwarf::Encoding::Signed, bytes);
}

/// Adds a pointer to a function with one parameter.
/// @tparam More What it has behind the parameter: nothing if that is a FormalParameter, too.
template <uint64_t Result, uint64_t Parameter, Tag More = Tag::FormalParameter>
uint32_t pointerToFunction(Description& made)
{
    auto const result = numberOf(made, Result);
    auto const parameter = numberOf(made, Parameter);
    auto const function = made.begin(Tag::SubroutineType, { ofType(result) });
    made.add(Tag::FormalParameter, { ofType(parameter) });
    if constexpr (More != Tag::FormalParameter)
        made.add(More, {});
    made.end();
    return made.leading(Tag::PointerType, function);
}

/// Adds a pointer to a number that is a member of a class.
/// @tparam Class The name of the class, 0 to say none.
template <char Class>
uint32_t pointerToMemberOf(Description& made)
{
    auto const integer = made.integer();
    if constexpr (Class == 0)
        return made.add(Tag::PtrToMemberType, { ofType(integer) });
    else
    {
        auto const holder =
            made.add(Tag::StructureType, { named(std::string(1, Class)), flag(At::Declaration) });
        return made.add(Tag::PtrToMemberType, { ofType(integer), refers(At::ContainingType, holder) });
    }
}

/// Describes an S with a static constant of 16 bytes.
template <uint64_t High>
void withWideConstant(Description& made)
{
    auto const integer = made.integer();
    beginS(made);
    made.add(Tag::Variable,
             { named("limit"),
               ofType(integer),
               flag(At::Declaration),
               { .name = At::ConstValue,
                 .form = dwarf::Form::Data16,
                 .value = dwarf::testing::Bytes {}.u64(7).u64(High) } });
    made.end();
}

/// Describes an S with a member, a static constant and an enumeration.
template <int64_t Constant, int64_t Enumerator>
void withConstants(Description& made)
{
    auto const integer = made.integer();
    beginS(made);
    made.add(Tag::Variable,
             { named("limit"), ofType(integer), flag(At::Declaration), negative(At::ConstValue, Constant) });
    made.begin(Tag::EnumerationType, { ofType(integer), number(At::ByteSize, 4) });
    made.add(Tag::Enumerator, { named("One"), negative(At::ConstValue, Enumerator) });
    made.end();
    made.member("a", integer, 0);
    made.end();
}

/// Describes the same without the constants.
void withoutConstants(Description& made)
{
    auto const integer = made.integer();
    beginS(made);
    made.member("a", integer, 0);
    made.end();
}

/// Begins an instance of a template whose name lacks the argument, as with -gsimple-template-names.
uint32_t beginInstance(Description& made, uint64_t argument)
{
    auto const its = numberOf(made, argument);
    auto const result = made.begin(Tag::StructureType, { named("Crate"), number(At::ByteSize, 8) });
    made.add(Tag::TemplateTypeParameter, { ofType(its) });
    return result;
}

/// Adds a pointer to such an instance.
template <uint64_t Argument, Told What>
uint32_t pointerToInstance(Description& made)
{
    auto target = uint32_t { 0 };
    if constexpr (What == Told::Declared)
    {
        auto const its = numberOf(made, Argument);
        target = made.begin(Tag::StructureType, { named("Crate"), flag(At::Declaration) });
        made.add(Tag::TemplateTypeParameter, { ofType(its) });
    }
    else
        target = beginInstance(made, Argument);
    made.end();
    return made.leading(Tag::PointerType, target);
}

/// Adds a pointer to a type in such an instance.
template <uint64_t Argument>
uint32_t pointerIntoInstance(Description& made)
{
    auto const integer = numberOf(made, Argument);
    beginInstance(made, Argument);
    auto const target = made.begin(Tag::StructureType, { named("Inner"), number(At::ByteSize, Argument) });
    made.member("value", integer, 0);
    made.end();
    made.end();
    return made.leading(Tag::PointerType, target);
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
        { "alike behind a pointer", with<pointerToPart<'x'>>, with<pointerToPart<'x'>>, std::nullopt },
        // Whoever follows the pointer is told.
        { "not alike behind a pointer", with<pointerToPart<'x'>>, with<pointerToPart<'y'>>, std::nullopt },
        { "a nameless type behind a pointer",
          with<pointerToNameless<'x'>>,
          with<pointerToNameless<'x'>>,
          std::nullopt },
        { "another nameless type behind a pointer",
          with<pointerToNameless<'x'>>,
          with<pointerToNameless<'y'>>,
          WhyIncomplete::NotAlike },
        { "a pointer to a function",
          with<pointerToFunction<4, 8>>,
          with<pointerToFunction<4, 8>>,
          std::nullopt },
        { "to one of other parameters",
          with<pointerToFunction<4, 8>>,
          with<pointerToFunction<4, 4>>,
          WhyIncomplete::NotAlike },
        { "to one with another result",
          with<pointerToFunction<4, 8>>,
          with<pointerToFunction<8, 8>>,
          WhyIncomplete::NotAlike },
        { "to one with more parameters",
          with<pointerToFunction<4, 8>>,
          with<pointerToFunction<4, 8, Tag::UnspecifiedParameters>>,
          WhyIncomplete::NotAlike },
        { "a pointer to a member", with<pointerToMemberOf<'A'>>, with<pointerToMemberOf<'A'>>, std::nullopt },
        { "a pointer to a member of another class",
          with<pointerToMemberOf<'A'>>,
          with<pointerToMemberOf<'B'>>,
          WhyIncomplete::NotAlike },
        { "a pointer to a member of nothing that is told",
          with<pointerToMemberOf<'A'>>,
          with<pointerToMemberOf<0>>,
          WhyIncomplete::NotAlike },
        { "a member of another kind", with<part<'x'>>, with<arrayOf<1>>, WhyIncomplete::NotAlike },
        { "one constant", withConstants<1, 2>, withConstants<1, 2>, std::nullopt },
        { "another static constant", withConstants<1, 2>, withConstants<3, 2>, WhyIncomplete::NotAlike },
        { "another enumerator in it", withConstants<1, 2>, withConstants<1, 3>, WhyIncomplete::NotAlike },
        { "one wide constant", withWideConstant<1>, withWideConstant<1>, std::nullopt },
        { "another wide constant", withWideConstant<1>, withWideConstant<2>, WhyIncomplete::NotAlike },
        { "constants that one unit does not use", withConstants<1, 2>, withoutConstants, std::nullopt },
        { "an instance without its arguments behind a pointer",
          with<pointerToInstance<4, Told::Described>>,
          with<pointerToInstance<4, Told::Described>>,
          std::nullopt },
        { "another instance behind a pointer",
          with<pointerToInstance<4, Told::Described>>,
          with<pointerToInstance<8, Told::Described>>,
          WhyIncomplete::NotAlike },
        { "an instance without its arguments that one unit declares",
          with<pointerToInstance<4, Told::Described>>,
          with<pointerToInstance<4, Told::Declared>>,
          WhyIncomplete::NotAllRead },
        { "a type in another instance behind a pointer",
          with<pointerIntoInstance<4>>,
          with<pointerIntoInstance<8>>,
          WhyIncomplete::NotAlike },
        { "a pointer to what only one unit describes",
          with<pointerToPart<'x'>>,
          with<pointerToDeclaredPart>,
          std::nullopt },
        { "a list", list<'x'>, list<'x'>, std::nullopt },
        { "a list of other nodes", list<'x'>, list<'y'>, std::nullopt },
        { "in one namespace",
          with<partIn<'a', Told::Described>>,
          with<partIn<'a', Told::Described>>,
          std::nullopt },
        { "in two namespaces",
          with<partIn<'a', Told::Described>>,
          with<partIn<'b', Told::Described>>,
          WhyIncomplete::NotAlike },
        { "in a namespace and in none",
          with<partIn<'a', Told::Described>>,
          with<partIn<0, Told::Described>>,
          WhyIncomplete::NotAlike },
        { "declared in two namespaces",
          with<partIn<'a', Told::Described>>,
          with<partIn<'b', Told::Declared>>,
          WhyIncomplete::NotAlike },
        { "pointers into two namespaces",
          with<pointerIn<'a', Told::Described>>,
          with<pointerIn<'b', Told::Described>>,
          WhyIncomplete::NotAlike },
        { "pointers to declarations in two namespaces",
          with<pointerIn<'a', Told::Declared>>,
          with<pointerIn<'b', Told::Declared>>,
          WhyIncomplete::NotAlike },
        { "typedefs in one namespace",
          with<partIn<'a', Told::Aliased>>,
          with<partIn<'a', Told::Aliased>>,
          std::nullopt },
        { "typedefs in two namespaces",
          with<partIn<'a', Told::Aliased>>,
          with<partIn<'b', Told::Aliased>>,
          WhyIncomplete::NotAlike },
        { "of one unit, but alike", with<partOfOneUnit<0>>, with<partOfOneUnit<0>>, std::nullopt },
        { "in two functions", with<partOfOneUnit<'f'>>, with<partOfOneUnit<'g'>>, WhyIncomplete::NotAlike },
        { "of one unit and of all",
          with<partOfOneUnit<0>>,
          with<partIn<0, Told::Described>>,
          WhyIncomplete::NotAlike },
        { "only a union is described",
          nothing,
          [](Description& made) { beginS(made, 8, Tag::UnionType); },
          WhyIncomplete::NotAlike },
        { "only an enumeration is described",
          nothing,
          [](Description& made) { beginS(made, 4, Tag::EnumerationType); },
          WhyIncomplete::NotAlike },
        { "an enumeration beside it",
          plain,
          [](Description& made) { beginS(made, 4, Tag::EnumerationType); },
          WhyIncomplete::NotAlike },
        { "enumerators", with<enumeration<1>>, with<enumeration<1>>, std::nullopt },
        { "another enumerator", with<enumeration<-1>>, with<enumeration<1>>, WhyIncomplete::NotAlike },
        { "arrays", with<arrayOf<2>>, with<arrayOf<2>>, std::nullopt },
        { "another array", with<arrayOf<1>>, with<arrayOf<2>>, WhyIncomplete::NotAlike },
        { "a virtual base", virtualBase<16>, virtualBase<16>, std::nullopt },
        { "a virtual base elsewhere", virtualBase<16>, virtualBase<17>, WhyIncomplete::NotAlike },
        { "variants", variants<1, 0>, variants<1, 0>, std::nullopt },
        { "a variant of another value", variants<1, 0>, variants<2, 0>, WhyIncomplete::NotAlike },
        { "a discriminant elsewhere", variants<1, 0>, variants<1, 1>, WhyIncomplete::NotAlike },
        { "a variant with a list", variants<1, 0, 1>, variants<1, 0, 1>, std::nullopt },
        { "a variant with another list", variants<1, 0, 1>, variants<1, 0, 2>, WhyIncomplete::NotAlike },
        { "variants without a discriminant", variants<1, 2>, variants<1, 2>, std::nullopt },
        { "one without a discriminant", variants<1, 0>, variants<1, 2>, WhyIncomplete::NotAlike },
        { "the first without a discriminant", variants<1, 2>, variants<1, 0>, WhyIncomplete::NotAlike },
        { "a discriminant that is no entry", variants<1, 3>, variants<1, 3>, WhyIncomplete::NotAllRead },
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
        for (auto const scopes: { Scopes::OfTheirUnits, Scopes::OfAllUnits })
        {
            auto const found = Program { made, uint64_t { 1 } << 20U, scopes }.find(declared);
            CHECK(found.entry.has_value() == !row.why.has_value());
            CHECK(found.why == row.why.value_or(WhyIncomplete::NotDescribed));
        }
        auto const type = program.type(declared);
        CHECK(type.kind
              == (row.why.has_value() ? detail::TypeKind::Incomplete : detail::TypeKind::Structure));
        CHECK(type.declaration.has_value() == !row.why.has_value());
        CHECK(program.names().typeName(type.written) == "S");
    }
}

TEST_CASE("CompleteTypes.fitsWhatTheDeclarationSays", "[symbols]")
{
    // `enum class E : short;` is declared with its size.
    auto made = Description {};
    auto const declare = [&made](uint64_t bytes) {
        return made.add(Tag::EnumerationType,
                        { named("E"), number(At::ByteSize, bytes), flag(At::Declaration) });
    };
    auto const same = declare(4);
    auto const smaller = declare(2);
    made.unit();
    enumeration<1>(made);
    auto program = Program { made };
    CHECK(program.find(same).entry.has_value());
    CHECK(program.find(smaller).why == WhyIncomplete::NotAlike);
}

TEST_CASE("CompleteTypes.eachPairOfTypesIsComparedOnce", "[symbols]")
{
    // Each level has the one below it twice.
    constexpr auto Levels = 16;
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 2))
    {
        made.unit();
        auto inner = made.integer();
        for (auto const level: std::views::iota(0, Levels))
        {
            auto const name = level + 1 == Levels ? std::string { "S" } : std::format("L{}", level);
            auto const next = made.begin(Tag::StructureType,
                                         { named(name), number(At::ByteSize, uint64_t { 8 } << level) });
            made.member("a", inner, 0);
            made.member("b", inner, uint64_t { 4 } << level);
            made.end();
            inner = next;
        }
    }
    auto program = Program { made };
    auto const before = program.bytesRead();
    CHECK(program.find(declared).entry.has_value());
    // Two units with some 400 bytes each, of which one entry is read a few times.
    CHECK(program.bytesRead() - before < 20'000);
}

TEST_CASE("CompleteTypes.aClassOfContainersInManyUnitsIsFound", "[symbols]")
{
    constexpr auto Containers = uint64_t { 30 };
    constexpr auto Methods = 120;
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 40))
    {
        made.unit();
        auto const integer = made.integer();
        auto const container =
            made.begin(Tag::StructureType, { named("vector<int>"), number(At::ByteSize, 12) });
        for (auto const index: std::views::iota(0, Methods))
        {
            made.begin(Tag::Subprogram, { named(std::format("method{}", index)), flag(At::Declaration) });
            made.add(Tag::FormalParameter, { ofType(integer) });
            made.end();
        }
        for (auto const at: { 0, 4, 8 })
            made.member(std::format("m{}", at), integer, static_cast<uint64_t>(at));
        made.end();
        beginS(made, 12 * Containers);
        for (auto const index: std::views::iota(uint64_t { 0 }, Containers))
            made.member(std::format("list{}", index), container, 12 * index);
        made.end();
    }
    auto program = Program { made, uint64_t { 4 } << 20U };
    // Far below what a look-up may read.
    auto const before = program.bytesRead();
    CHECK(program.find(declared, uint64_t { 2 } << 20U).entry.has_value());
    auto const read = program.bytesRead() - before;
    // Without the index over all units, that of each unit must tell what the types are in.
    auto alone = Program { made, uint64_t { 4 } << 20U, Scopes::OfTheirUnits };
    auto const beforeAlone = alone.bytesRead();
    CHECK(alone.find(declared, uint64_t { 2 } << 20U).entry.has_value());
    CHECK(read < alone.bytesRead() - beforeAlone);
}

TEST_CASE("CompleteTypes.whatAComparisonRemembersIsBounded", "[symbols]")
{
    // S leads to a type without a name, that one to the next, and so on: two pairs for each, with the
    // pointer.
    auto const answerFor = [](std::size_t types) {
        auto made = Description {};
        auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
        for ([[maybe_unused]] auto const unit: std::views::iota(0, 2))
        {
            made.unit();
            auto next = made.integer();
            for (auto const index: std::views::iota(std::size_t { 0 }, types))
            {
                auto const pointer = made.leading(Tag::PointerType, next);
                next = index + 1 == types
                           ? made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 4) })
                           : made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
                made.member("next", pointer, 0);
                made.end();
            }
        }
        return Program { made, uint64_t { 64 } << 20U }.find(declared, uint64_t { 1 } << 40U).why;
    };
    constexpr auto Most = detail::CompleteTypes::MostCompared;
    CHECK(answerFor((Most / 2) - 100) == WhyIncomplete::NotDescribed); // No reason: it is found.
    CHECK(answerFor((Most / 2) + 100) == WhyIncomplete::NotAllRead);
}

TEST_CASE("CompleteTypes.typesGiveWayToFunctions", "[symbols]")
{
    constexpr auto Functions = uint64_t { 60 };
    auto made = Description {};
    auto const promised = made.add(Tag::StructureType, { named("Type"), flag(At::Declaration) });
    for (auto const index: std::views::iota(0, 20))
    {
        made.add(Tag::StructureType, { named(std::format("Type{}", index)), number(At::ByteSize, 1) });
        made.add(Tag::StructureType, { named(std::format("Other{}", index)), flag(At::Declaration) });
    }
    auto const addressed = [](uint64_t at) {
        return Given { At::LowPc,
                       dwarf::Form::Addr,
                       dwarf::testing::Bytes {}.u32(static_cast<uint32_t>(at)) };
    };
    for (auto const index: std::views::iota(uint64_t { 0 }, Functions))
        made.add(Tag::Subprogram, { named(std::format("f{}", index)), addressed(index + 1) });
    auto const info = made.open();
    auto const indexWith = [&info](uint64_t allowance) {
        return detail::FunctionIndex::of(
            info, detail::ReadMeter { info.counters(), uint64_t { 1 } << 20U }, allowance);
    };
    // A row of 12 bytes for each function and another while the unit is read, twice as they grow.
    constexpr auto Enough = (Functions + 1) * 2 * 12 * 2;
    auto const tight = indexWith(Enough);
    CHECK_FALSE(tight.firstFailure().has_value());
    CHECK(tight.candidates(detail::QualifiedName { std::format("f{}", Functions - 1) }).size() == 1);
    CHECK(tight.keptBytes() <= Enough);
    // The types say that they are missing, and those that are just declared are not known.
    auto const path = std::array<std::string_view, 1> { "Type0" };
    CHECK(tight.types(path).empty());
    CHECK(tight.mayLackType("Type0"));
    CHECK_FALSE(tight.scopeOfType("Type", promised).has_value());

    auto const roomy = indexWith(uint64_t { 1 } << 20U);
    CHECK(roomy.types(path).size() == 1);
    CHECK(roomy.types({}).empty()); // No name, no type.
    CHECK_FALSE(roomy.mayLackType("Type0"));
    CHECK(roomy.scopeOfType("Type", promised).has_value());
    CHECK_FALSE(roomy.scopeOfType("Type", promised + 1).has_value());
}

TEST_CASE("CompleteTypes.showsTheVariantOfAValue", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.unit();
    variants<1, 0>(made);
    auto program = Program { made };
    auto guest = FakeGuest {};
    guest.put(0x40, 0x7'0000'0001, 8);
    auto const context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
        .types = detail::Types { program.names(), &program.complete() }, .guest = guest });
    auto value = detail::DwarfValue { context, "value", program.type(declared), detail::Place::at(0x40) };
    CHECK(value.text() == "Some(7)");
    REQUIRE(value.member("__0") != nullptr);
    CHECK(value.member("__0")->text() == "7");
}

TEST_CASE("CompleteTypes.whatVariantsAreMadeOfIsAskedForInItsTurn", "[symbols]")
{
    // An enum that one unit describes, made of a T that is another one in a third unit.
    enum class Use : uint8_t
    {
        Field,        ///< A field of the variant that is shown.
        Discriminant, ///< The type of the discriminant, an enumeration.
        Elsewhere     ///< Alone in a variant whose number the default one may have.
    };
    struct Row
    {
        std::string_view what;
        Use use;
        std::string_view alike; ///< What is shown where all units mean the same T.
        std::string_view other; ///< And where they do not.
    };
    auto const describe = [](Description& made, Use use, bool isOther) {
        auto const integer = made.integer();
        if (use == Use::Discriminant)
        {
            auto const type = made.begin(Tag::EnumerationType, { named("T"), number(At::ByteSize, 4) });
            made.add(Tag::Enumerator, { named(isOther ? "B" : "A"), number(At::ConstValue, 1) });
            made.end();
            return type;
        }
        auto const held = use == Use::Field ? integer : made.base("!", dwarf::Encoding::Unsigned, 0);
        auto const type = made.begin(Tag::StructureType, { named("T"), number(At::ByteSize, 4) });
        made.member(isOther ? "other" : "it", held, 0);
        made.end();
        return type;
    };
    auto const rows = std::to_array<Row>({
        { "a field",
          Use::Field,
          "Id({\u2026})",
          "Id(incomplete type: source files describe different types of this name)" },
        { "a discriminant",
          Use::Discriminant,
          "Id(1)",
          "not available: what describes its variants cannot be read" },
        { "a variant without values",
          Use::Elsewhere,
          "Id(1)",
          "not available: its discriminant may be that of two variants" },
    });
    for (auto const& row: rows)
        for (auto const isOther: { false, true })
            for (auto const isOwnFirst: { false, true })
            {
                CAPTURE(row.what, isOther, isOwnFirst);
                auto made = Description {};
                auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
                made.unit();
                auto const integer = made.integer();
                auto const type = describe(made, row.use, false);
                auto const holding = [&](std::string_view name, uint32_t field) {
                    auto const fields =
                        made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
                    made.member("__0", field, 0);
                    made.end();
                    return fields;
                };
                auto const first = holding("Id", row.use == Use::Field ? type : integer);
                auto const second = holding("Broken", row.use == Use::Elsewhere ? type : integer);
                auto const described =
                    made.begin(Tag::StructureType, { named("S"), number(At::ByteSize, 8) });
                auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
                made.retarget(part, made.member("", row.use == Use::Discriminant ? type : integer, 0));
                made.begin(Tag::Variant, {});
                made.member("Id", first, 0);
                made.end();
                // The number that the value has only where no value can have this variant.
                made.begin(Tag::Variant,
                           { number(At::DiscrValue, row.use == Use::Elsewhere ? uint64_t { 1 } : 2) });
                made.member("Broken", second, 0);
                made.end();
                made.end();
                made.end();
                made.unit();
                describe(made, row.use, isOther);

                auto program = Program { made };
                auto guest = FakeGuest {};
                guest.put(0x40, 1, 8);
                auto const context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
                    .types = detail::Types { program.names(), &program.complete() }, .guest = guest });
                auto const textOf = [&](uint32_t place) {
                    auto const at = context->types.of(program.info().entryAt(place).value());
                    return detail::DwarfValue { context, "value", at, detail::Place::at(0x40) }.text();
                };
                // Of what a unit describes itself its own word counts, also after the other question.
                if (isOwnFirst)
                    CHECK(textOf(described) == row.alike);
                CHECK(textOf(declared) == (isOther ? row.other : row.alike));
                CHECK(textOf(described) == row.alike);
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
    auto const ofNested = declare("Box<Outer<int>>");
    auto const ofNumber = declare("Box<int>");
    auto const ofUnknown = declare("Box<Unknown>");
    auto const ofOther = declare("Box<Other>");
    auto const withoutArguments = declare("Bare");
    auto const withoutName = declare("Crate");
    made.begin(Tag::Subprogram, { named("f") });
    made.add(Tag::StructureType, { named("Own"), number(At::ByteSize, 1) });
    made.end();
    // This unit has the arguments of those that it may mean, also if it just declares them.
    declare("Shared");
    declare("Outer<int>");
    made.begin(Tag::Namespace, { named("a") });
    declare("Other");
    made.end();
    auto const ofDeclared = declare("Box<Outer<Own>>");
    declare("Outer<Own>");
    auto const ofBase = declare("Box<Pair<unsigned int, Outer<char> *, 3U>>");
    declare("Pair<unsigned int, Outer<char> *, 3U>");
    auto const ofInner = declare("Box<Outer<Own>::Iterator>");
    made.begin(Tag::StructureType, { named("Outer<Own>"), flag(At::Declaration) });
    declare("Iterator");
    made.end();
    auto const ofAddress = declare("At<&object>");
    auto const ofCharacter = declare("Box<Is<'x'>>");
    declare("Is<'x'>");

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
    auto const integer = made.integer();
    auto const describedOfNumber = describe("Box<int>", integer);
    auto const nested = describe("Outer<int>", integer);
    auto const describedOfNested = describe("Box<Outer<int>>", nested);
    describe("Box<Unknown>", made.add(Tag::StructureType, { named("Unknown"), number(At::ByteSize, 1) }));
    describe("Box<Other>", made.add(Tag::StructureType, { named("Other"), number(At::ByteSize, 1) }));
    // Instances that this unit only declares have no arguments here either.
    auto const declaredHere = declare("Outer<Own>");
    describe("Box<Outer<Own>>", declaredHere);
    auto const describedOfBase = describe("Box<Pair<unsigned int, Outer<char> *, 3U>>",
                                          declare("Pair<unsigned int, Outer<char> *, 3U>"));
    made.begin(Tag::StructureType, { named("Outer<Own>"), flag(At::Declaration) });
    auto const inInstance = made.add(Tag::StructureType, { named("Iterator"), number(At::ByteSize, 1) });
    made.end();
    describe("Box<Outer<Own>::Iterator>", inInstance);
    describe("Box<Is<'x'>>", declare("Is<'x'>"));
    // The address of something that may be of one file.
    auto const pointer = made.leading(Tag::PointerType, integer);
    made.begin(Tag::StructureType, { named("At<&object>"), number(At::ByteSize, 1) });
    made.begin(Tag::GNUTemplateParameterPack, { named("Ps") });
    made.add(Tag::TemplateValueParameter, { ofType(made.leading(Tag::ConstType, pointer)) });
    made.end();
    made.end();
    // `template <typename> struct Crate`, with -gsimple-template-names.
    made.begin(Tag::StructureType, { named("Crate"), number(At::ByteSize, 1) });
    made.add(Tag::TemplateTypeParameter, { ofType(integer) });
    made.end();
    auto program = Program { made };

    using Row = std::pair<uint32_t, uint32_t>;
    for (auto const& [declaration, expected]: { Row { ofShared, described },
                                                Row { ofNumber, describedOfNumber },
                                                Row { ofNested, describedOfNested },
                                                Row { ofBase, describedOfBase } })
    {
        auto const found = program.find(declaration);
        REQUIRE(found.entry.has_value());
        CHECK(found.entry->offset() == expected);
    }
    for (auto const each: { ofNameless, withoutArguments, withoutName })
    {
        CHECK_FALSE(program.find(each).entry.has_value());
        CHECK(program.find(each).why == WhyIncomplete::NotDescribed);
    }
    // The type may be one of a function: one of the other unit, one of this one, one that this one does not
    // describe, and one where it has another type of the name. Two are arguments of what is an argument, or
    // of what that is in. One instance is for the address of an object, and one is told by a character.
    for (auto const each: { ofLocal, ofOwn, ofUnknown, ofOther, ofDeclared, ofInner, ofAddress, ofCharacter })

    {
        CAPTURE(program.names().typeName(*program.info().entryAt(each)));
        CHECK_FALSE(program.find(each).entry.has_value());
        CHECK(program.find(each).why == WhyIncomplete::OfOneFile);
    }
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
    auto meter = detail::ReadMeter { info.counters(), detail::Types::BytesToComplete };
    auto indexed = detail::IndexedUnits {};
    CHECK_FALSE(alone.of(*entry, meter, indexed).entry.has_value());
    // An index that names a place where nothing is.
    auto astray =
        detail::CompleteTypes { info, program.names(), [](std::span<std::string_view const>) {
                                   return detail::NamedPlaces { .places = { 0x7FFF'FFFF },
                                                                .extent = detail::SearchExtent::Whole };
                               } };
    CHECK(astray.of(*entry, meter, indexed).why == WhyIncomplete::NotAllRead);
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

TEST_CASE("CompleteTypes.aSearchEndsWhereItsBudgetDoes", "[symbols]")
{
    constexpr auto Units = 200;
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const unit: std::views::iota(0, Units))
    {
        made.unit();
        plain(made);
    }
    auto program = Program { made };

    constexpr auto Budget = uint64_t { 1'000 };
    auto const before = program.bytesRead();
    auto const cut = program.find(declared, Budget);
    auto const read = program.bytesRead() - before;
    CHECK_FALSE(cut.entry.has_value());
    CHECK(cut.why == WhyIncomplete::TooMuch);
    // The indexes of two small units do not count.
    CHECK(read < 2 * Budget);
    // Nothing of it is kept as the answer.
    CHECK(program.complete().keptBytes() == 0);
    auto const beforeWhole = program.bytesRead();
    CHECK(program.find(declared).entry.has_value());
    CHECK(program.bytesRead() - beforeWhole > 4 * Budget);
    CHECK(program.asked == 2);
    // What is known costs nothing.
    CHECK(program.find(declared, 0).entry.has_value());
    CHECK(program.asked == 2);
}

TEST_CASE("CompleteTypes.aSpentBudgetIsNeverTakenForAnAnswer", "[symbols]")
{
    // The last description of S differs, that of the template is the same everywhere.
    auto made = Description {};
    auto const differing = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.add(Tag::StructureType, { named("Of"), flag(At::Declaration) });
    auto const instance = made.add(Tag::StructureType, { named("T<Of>"), flag(At::Declaration) });
    for (auto const bytes: { 8, 8, 12 })
    {
        made.unit();
        auto const integer = made.integer();
        beginS(made, static_cast<uint64_t>(bytes));
        made.member("a", integer, 0);
        made.end();
        auto const argument = made.add(Tag::StructureType, { named("Of"), number(At::ByteSize, 1) });
        made.begin(Tag::StructureType, { named("T<Of>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
        made.member("a", integer, 0);
        made.end();
    }
    for (auto const declared: { differing, instance })
    {
        auto whole = Program { made };
        auto const expected = whole.find(declared);
        CHECK(expected.entry.has_value() == (declared == instance));
        auto isEnough = false;
        auto cut = 0;
        for (auto const budget: std::views::iota(uint64_t { 0 }, uint64_t { 5'000 }))
        {
            auto program = Program { made };
            auto const found = program.find(declared, budget);
            isEnough = found.why != WhyIncomplete::TooMuch;
            if (isEnough)
            {
                CAPTURE(budget);
                CHECK(found.why == expected.why);
                CHECK(found.entry.has_value() == expected.entry.has_value());
                break;
            }
            ++cut;
            if (found.entry.has_value() || program.complete().keptBytes() != 0)
                FAIL_CHECK("with " << budget << " bytes there is an answer");
        }
        CHECK(isEnough);
        CHECK(cut > 100);
    }
}

TEST_CASE("CompleteTypes.aVariantWhoseTypeAnotherUnitDescribesMayHaveNoValue", "[symbols]")
{
    // An enum whose second variant has the number 1, and whose T, described elsewhere, has no values.
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("T"), flag(At::Declaration) });
    auto const integer = made.integer();
    auto const id = made.begin(Tag::StructureType, { named("Id"), number(At::ByteSize, 4) });
    made.member("__0", integer, 0);
    made.end();
    auto const broken = made.begin(Tag::StructureType, { named("Broken"), number(At::ByteSize, 4) });
    made.member("__0", declared, 0);
    made.end();
    made.begin(Tag::StructureType, { named("Slot"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(part, made.member("", integer, 0));
    made.begin(Tag::Variant, {});
    auto const first = made.member("Id", id, 0);
    made.end();
    made.begin(Tag::Variant, { number(At::DiscrValue, 1) });
    made.member("Broken", broken, 0);
    made.end();
    made.end();
    made.end();
    made.unit();
    auto const never = made.base("!", dwarf::Encoding::Unsigned, 0);
    made.begin(Tag::StructureType, { named("T"), number(At::ByteSize, 0) });
    made.member("__0", never, 0);
    made.end();
    auto program = Program { made };
    auto const entry = program.info().entryAt(part);
    REQUIRE(entry.has_value());
    auto const types = detail::Types { program.names(), &program.complete() };
    auto const variants = types.variantsOf(*entry, detail::Origin::OfTheUnit);
    REQUIRE(variants.has_value());
    CHECK((*variants)->memberFor({ .low = 1 }) == first);
}

TEST_CASE("CompleteTypes.aVariantIsNotRefusedForWhatAPageHasRead", "[symbols]")
{
    // An enum whose second variant has the number 1, and a value only if T has one.
    auto made = Description {};
    auto const first = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const second = made.add(Tag::StructureType, { named("T"), flag(At::Declaration) });
    auto const integer = made.integer();
    auto const fields = made.begin(Tag::StructureType, { named("Broken"), number(At::ByteSize, 4) });
    made.member("__0", second, 0);
    made.end();
    made.begin(Tag::StructureType, { named("Slot"), number(At::ByteSize, 4) });
    auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    made.retarget(part, made.member("", integer, 0));
    made.begin(Tag::Variant, {});
    made.member("Id", fields, 0);
    made.end();
    made.begin(Tag::Variant, { number(At::DiscrValue, 1) });
    made.member("Broken", fields, 0);
    made.end();
    made.end();
    made.end();
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 50))
    {
        made.unit();
        plain(made);
        made.add(Tag::StructureType, { named("T"), number(At::ByteSize, 1) });
    }
    auto program = Program { made };
    auto const entryAt = [&program](uint32_t place) {
        auto const entry = program.info().entryAt(place);
        REQUIRE(entry.has_value());
        return *entry;
    };
    // Enough for the second type, and not for the first.
    auto const types = detail::Types { program.names(), &program.complete(), 2'000 };
    CHECK(types.of(entryAt(first)).whyIncomplete == WhyIncomplete::TooMuch);
    auto const cut = types.variantsOf(entryAt(part), detail::Origin::OfTheUnit);
    REQUIRE(cut.has_value());
    auto const refused = (*cut)->memberFor({ .low = 1 });
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == detail::WhyNoVariant::MaybeAnother);
    CHECK((*cut)->memberFor({ .low = 2 }).has_value());
    types.beginPage();
    auto const whole = types.variantsOf(entryAt(part), detail::Origin::OfTheUnit);
    REQUIRE(whole.has_value());
    CHECK((*whole)->memberFor({ .low = 1 }).has_value());
}

TEST_CASE("CompleteTypes.eachPageMayReadAnew", "[symbols]")
{
    auto made = Description {};
    auto const first = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const second = made.add(Tag::StructureType, { named("T"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 50))
    {
        made.unit();
        plain(made);
        made.add(Tag::StructureType, { named("T"), number(At::ByteSize, 1) });
    }
    auto program = Program { made };
    auto const entryAt = [&program](uint32_t place) {
        auto const entry = program.info().entryAt(place);
        REQUIRE(entry.has_value());
        return *entry;
    };
    // Enough for the second type, and not for the first.
    auto const types = detail::Types { program.names(), &program.complete(), 2'000 };

    CHECK(types.of(entryAt(first)).whyIncomplete == WhyIncomplete::TooMuch);
    // The types of a page share what it may read.
    auto const late = types.of(entryAt(second));
    CHECK(late.kind == detail::TypeKind::Incomplete);
    CHECK(late.whyIncomplete == WhyIncomplete::TooMuch);
    types.beginPage();
    CHECK(types.of(entryAt(second)).kind == detail::TypeKind::Structure);
}

TEST_CASE("CompleteTypes.isNotTakenWhereADescriptionCannotBeRead", "[symbols]")
{
    // A member of a type that cannot be compared: it leads nowhere, or another entry has a part of it.
    for (auto const describe: { leadsNowhere, completesAnother })
    {
        auto made = Description {};
        auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
        for ([[maybe_unused]] auto const unit: std::views::iota(0, 2))
        {
            made.unit();
            describe(made);
        }
        CHECK(Program { made }.find(declared).why == WhyIncomplete::NotAllRead);
    }
}

TEST_CASE("CompleteTypes.twoDescriptionsInOneUnitShareTheirTypes", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.unit();
    auto const integer = made.integer();
    for ([[maybe_unused]] auto const each: std::views::iota(0, 2))
    {
        beginS(made);
        made.member("a", integer, 0);
        made.end();
    }
    CHECK(Program { made }.find(declared).entry.has_value());
}

TEST_CASE("CompleteTypes.needsTheIndexOfTheUnit", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto deep = uint32_t { 0 };
    for (auto const depth: { 63, 64 })
    {
        for ([[maybe_unused]] auto const level: std::views::iota(0, depth))
            made.begin(Tag::Namespace, { named("n") });
        deep = made.add(Tag::StructureType, { named("Deep"), flag(At::Declaration) });
        for ([[maybe_unused]] auto const level: std::views::iota(0, depth))
            made.end();
    }
    made.unit();
    plain(made);
    auto program = Program { made };
    auto const answerOf = [&](detail::Names& names, uint32_t place) {
        auto asked = 0;
        auto complete = detail::CompleteTypes { program.info(), names, [&asked](auto const& /*path*/) {
                                                   ++asked;
                                                   return detail::NamedPlaces {};
                                               } };
        auto const entry = program.info().entryAt(place);
        REQUIRE(entry.has_value());
        auto meter = detail::ReadMeter { program.info().counters(), detail::Types::BytesToComplete };
        auto indexed = detail::IndexedUnits {};
        auto const found = complete.of(*entry, meter, indexed);
        CHECK_FALSE(found.entry.has_value());
        return std::pair { asked, found.why };
    };
    auto small = detail::Names { { .unitBytes = 1 } };
    CHECK(answerOf(small, declared) == std::pair { 0, WhyIncomplete::NotAllRead });
    // Nobody has one.
    CHECK(answerOf(program.names(), declared) == std::pair { 1, WhyIncomplete::NotAllRead });
    // More scopes than any program has.
    CHECK(answerOf(program.names(), deep) == std::pair { 0, WhyIncomplete::NotAllRead });
}

TEST_CASE("CompleteTypes.comparesNoScopesThatItCannotRead", "[symbols]")
{
    // The last unit is larger than one that gets an index.
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    for (auto const others: { 0, 200 })
    {
        made.unit();
        with<part<'x'>>(made);
        for (auto const index: std::views::iota(0, others))
            made.add(Tag::BaseType, { named(std::format("number{}", index)) });
    }
    for (auto const scopes: { Scopes::OfTheirUnits, Scopes::OfAllUnits })
    {
        auto program = Program { made, uint64_t { 1 } << 20U, scopes, { .unitBytes = 1'000 } };
        auto const found = program.find(declared);
        CHECK(found.entry.has_value() == (scopes == Scopes::OfAllUnits));
        CHECK(found.why
              == (scopes == Scopes::OfAllUnits ? WhyIncomplete::NotDescribed : WhyIncomplete::NotAllRead));
    }
}

TEST_CASE("CompleteTypes.comparesThePathsOfWhatTheIndexGives", "[symbols]")
{
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    made.unit();
    made.begin(Tag::Namespace, { named("a") });
    auto const other = made.add(Tag::StructureType, { named("S"), number(At::ByteSize, 1) });
    made.end();
    auto const meant = made.add(Tag::StructureType, { named("S"), number(At::ByteSize, 2) });
    auto program = Program { made };
    // As if both paths had one number.
    auto complete =
        detail::CompleteTypes { program.info(), program.names(), [&](auto const& /*path*/) {
                                   return detail::NamedPlaces { .places = { other, meant },
                                                                .extent = detail::SearchExtent::Whole };
                               } };
    auto const entry = program.info().entryAt(declared);
    REQUIRE(entry.has_value());
    auto meter = detail::ReadMeter { program.info().counters(), detail::Types::BytesToComplete };
    auto indexed = detail::IndexedUnits {};
    auto const found = complete.of(*entry, meter, indexed);
    REQUIRE(found.entry.has_value());
    CHECK(found.entry->offset() == meant);
}

TEST_CASE("CompleteTypes.keepsABoundedNumberOfAnswers", "[symbols]")
{
    constexpr auto Many = 1'100;
    auto made = Description {};
    auto places = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(0, Many))
        places.push_back(
            made.add(Tag::StructureType, { named(std::format("S{}", index)), flag(At::Declaration) }));
    auto program = Program { made };
    auto most = uint64_t { 0 };
    for (auto const place: places)
    {
        CHECK_FALSE(program.find(place).entry.has_value());
        most = std::max(most, program.complete().keptBytes());
    }
    CHECK(most == uint64_t { 64 } << 10U);
    CHECK(program.complete().keptBytes() < most);
}

TEST_CASE("CompleteTypes.whatATypeOfAnotherUnitLeadsToIsAskedForInItsTurn", "[symbols]")
{
    // `struct S { Part value; Part* pointer; Part array[2]; Part& reference; }`, whose Part one unit
    // describes, the other one only declares, and a third unit, which has no S, describes as it likes.
    enum class Third : uint8_t
    {
        Same,
        Other,
    };
    for (auto const third: { Third::Same, Third::Other })
        for (auto const declaring: { 0, 1, 2 })
        {
            CAPTURE(third, declaring);
            auto made = Description {};
            auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
            auto const own = pointerToPart<'z'>(made);
            // The unit that is asked from has its own Part only where nothing else is to be alike.
            for (auto const unit: { 0, 1 })
            {
                made.unit();
                auto const its = unit == declaring ? declaredPart(made) : part<'x'>(made);
                auto const pointer = made.leading(Tag::PointerType, its);
                auto const array = made.array(its, { 2 });
                auto const reference = made.leading(Tag::ReferenceType, its);
                beginS(made, 20);
                made.member("value", its, 0);
                made.member("pointer", pointer, 4);
                made.member("array", array, 8);
                made.member("reference", reference, 16);
                made.end();
            }
            made.unit();
            third == Third::Same ? part<'x'>(made) : part<'y'>(made);
            auto program = Program { made };
            auto const types = detail::Types { program.names(), &program.complete() };
            auto const entry = program.info().entryAt(declared);
            REQUIRE(entry.has_value());
            auto const type = types.of(*entry);
            REQUIRE(type.kind == detail::TypeKind::Structure);
            CHECK(type.origin == detail::Origin::Completed);
            auto const members = types.membersOf(type);
            REQUIRE(members->places.size() == 4);
            for (auto const place: members->places)
            {
                CAPTURE(place);
                auto const member = program.info().entryAt(place);
                REQUIRE(member.has_value());
                auto found = types.typeOf(*member, type.origin);
                CHECK(found.origin == detail::Origin::Completed);
                if (found.kind == detail::TypeKind::Pointer || found.kind == detail::TypeKind::Reference
                    || found.kind == detail::TypeKind::Array || found.actual->tag() == Tag::ArrayType)
                    found = types.targetOf(found);
                // The Part of the first unit is another one in any case.
                CHECK(found.kind == detail::TypeKind::Incomplete);
                CHECK(found.whyIncomplete == WhyIncomplete::NotAlike);
            }
            // What the unit says itself is as it says.
            auto const pointer = program.info().entryAt(own);
            REQUIRE(pointer.has_value());
            CHECK(types.targetOf(types.of(*pointer)).kind == detail::TypeKind::Structure);
        }
}

TEST_CASE("CompleteTypes.aPointeeIsFoundWhereAllDescriptionsAreAlike", "[symbols]")
{
    // The description of the third unit decides, wherever the units stand.
    auto const pointeeIn = [](std::array<int, 3> const& order, bool isThirdAlike) {
        auto made = Description {};
        auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
        for (auto const unit: order)
        {
            made.unit();
            if (unit == 0)
                with<pointerToPart<'x'>>(made);
            else if (unit == 1)
                with<pointerToDeclaredPart>(made);
            else if (isThirdAlike)
                part<'x'>(made);
            else
                part<'y'>(made);
        }
        auto program = Program { made };
        auto const types = detail::Types { program.names(), &program.complete() };
        auto const type = types.of(program.info().entryAt(declared).value());
        REQUIRE(type.kind == detail::TypeKind::Structure);
        auto const member = program.info().entryAt(types.membersOf(type)->places.at(0));
        return types.targetOf(types.typeOf(member.value(), type.origin));
    };
    auto order = std::array { 0, 1, 2 };
    auto orders = 0;
    do
    {
        CAPTURE(order);
        ++orders;
        CHECK(pointeeIn(order, true).kind == detail::TypeKind::Structure);
        auto const other = pointeeIn(order, false);
        CHECK(other.kind == detail::TypeKind::Incomplete);
        CHECK(other.whyIncomplete == WhyIncomplete::NotAlike);
    } while (std::ranges::next_permutation(order).found);
    CHECK(orders == 6);
}

TEST_CASE("CompleteTypes.whatOnlyOneUnitMeansIsTakenAsItIs", "[symbols]")
{
    // Behind a pointer of S: a type without a name, and one in a namespace without a name.
    for (auto const describe: { with<pointerToNameless<'x'>>, with<pointerToPartOfOneUnit> })
    {
        auto made = Description {};
        auto const declared = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
        made.unit();
        describe(made);
        // Another one of the name, which the other unit cannot mean.
        made.unit();
        part<'y'>(made);
        auto program = Program { made };
        auto const types = detail::Types { program.names(), &program.complete() };
        auto const type = types.of(program.info().entryAt(declared).value());
        REQUIRE(type.kind == detail::TypeKind::Structure);
        auto const member = program.info().entryAt(types.membersOf(type)->places.at(0));
        auto const target = types.targetOf(types.typeOf(member.value(), type.origin));
        CHECK(target.kind == detail::TypeKind::Structure);
        CHECK(target.origin == detail::Origin::Completed);
    }
}

TEST_CASE("CompleteTypes.manyConnectedTypesCostLittle", "[symbols]")
{
    constexpr auto Types = 100;
    auto made = Description {};
    auto const first = made.add(Tag::StructureType, { named("C0"), flag(At::Declaration) });
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 20))
    {
        made.unit();
        auto pointer = made.leading(Tag::PointerType, made.integer());
        for (auto const index: std::views::iota(0, Types) | std::views::reverse)
        {
            auto const type =
                made.begin(Tag::StructureType, { named(std::format("C{}", index)), number(At::ByteSize, 4) });
            made.member("next", pointer, 0);
            made.end();
            pointer = made.leading(Tag::PointerType, type);
        }
    }
    auto program = Program { made };
    auto const before = program.bytesRead();
    CHECK(program.find(first).entry.has_value());
    // What lies behind the pointers is not read, but for the index of the first unit.
    CHECK(program.bytesRead() - before < 20'000);
}

TEST_CASE("CompleteTypes.oneLargeTypeLeavesTheOthersTheirShare", "[symbols]")
{
    auto made = Description {};
    auto const large = made.add(Tag::StructureType, { named("S"), flag(At::Declaration) });
    auto const small = made.add(Tag::StructureType, { named("Small"), flag(At::Declaration) });
    for (auto const unit: std::views::iota(0, 150))
    {
        made.unit();
        auto const integer = made.integer();
        beginS(made, 4'000);
        for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 1'000 }))
            made.member("m", integer, 4 * index);
        made.end();
        if (unit == 0)
            made.add(Tag::StructureType, { named("Small"), number(At::ByteSize, 1) });
    }
    auto program = Program { made };
    constexpr auto Share = detail::CompleteTypes::BytesOfOne;
    static_assert(Share <= detail::Types::BytesToComplete / 4);
    // Less than its share is no reason to give up for good.
    CHECK(program.find(large, Share - 1).why == WhyIncomplete::TooMuch);
    CHECK(program.complete().keptBytes() == 0);

    auto const types = detail::Types { program.names(), &program.complete() };
    auto const before = program.bytesRead();
    CHECK(types.of(program.info().entryAt(large).value()).whyIncomplete == WhyIncomplete::TooLarge);
    CHECK(program.bytesRead() - before < Share + (Share / 4));
    CHECK(types.of(program.info().entryAt(small).value()).kind == detail::TypeKind::Structure);
    // The next page does not pay for it again.
    auto const asked = program.asked;
    types.beginPage();
    // The answer is kept, so it must not say that another question may find more.
    CHECK(types.of(program.info().entryAt(large).value()).whyIncomplete == WhyIncomplete::TooLarge);
    CHECK_FALSE(detail::reasonOf(WhyIncomplete::TooLarge).contains("now"));
    CHECK(program.asked == asked);
}

TEST_CASE("CompleteTypes.theArgumentsOfADescribedTypeAreThoseOfItsUnit", "[symbols]")
{
    // Two units describe Box<Shared>, and have many types beside it. Whichever is asked about, nobody needs
    // to look through these for one that is called Shared.
    auto made = Description {};
    auto boxes = std::vector<uint32_t> {};
    for ([[maybe_unused]] auto const unit: std::views::iota(0, 2))
    {
        auto const shared = made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, 1) });
        boxes.push_back(made.begin(Tag::StructureType, { named("Box<Shared>"), number(At::ByteSize, 1) }));
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(shared) });
        made.end();
        for (auto const index: std::views::iota(0, 5'000))
            made.add(Tag::StructureType, { named(std::format("Other{}", index)), number(At::ByteSize, 1) });
        made.unit();
    }
    auto program = Program { made };
    constexpr auto Enough = uint64_t { 4096 };
    for (auto const box: boxes)
    {
        auto const found = program.find(box, Enough);
        REQUIRE(found.entry.has_value());
        CHECK(found.entry->offset() == box);
    }
}

TEST_CASE("CompleteTypes.anArgumentMayBeOfAnotherUnit", "[symbols]")
{
    // As in programs that were optimised as a whole: Box<Shared> is described in the third unit, and its
    // argument in the second.
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("Box<Shared>"), flag(At::Declaration) });
    auto const ofLocal = made.add(Tag::StructureType, { named("Box<Local>"), flag(At::Declaration) });
    for (auto const* const name: { "Shared", "Local" })
        made.add(Tag::StructureType, { named(name), flag(At::Declaration) });
    made.unit();
    auto const shared = made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, 1) });
    made.begin(Tag::Subprogram, { named("f") });
    auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 1) });
    made.end();
    made.unit();
    auto places = std::vector<uint32_t> {};
    for (auto const& [name, argument]: { std::pair { "Box<Shared>", shared }, { "Box<Local>", local } })
    {
        places.push_back(made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 1) }));
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
        made.end();
    }
    auto program = Program { made };
    auto const found = program.find(declared);
    REQUIRE(found.entry.has_value());
    CHECK(found.entry->offset() == places.front());
    CHECK(program.find(ofLocal).why == WhyIncomplete::OfOneFile);
    // The unit that describes the class says itself what it is made of, wherever that is.
    CHECK(program.find(places.front()).entry.has_value());
}

TEST_CASE("CompleteTypes.anArgumentOfTheAskingUnitMayNotBeTheOneItMeans", "[symbols]")
{
    // The unit has a global Shared and one in a function, and declares a Box<Shared>, of which it does not
    // say which one it means. Another unit describes that of the global one, whose entry may be merged with
    // that of the asking unit.
    enum class Entries : uint8_t
    {
        OfEachUnit,
        Merged,
    };
    for (auto const entries: { Entries::OfEachUnit, Entries::Merged })
    {
        CAPTURE(entries);
        auto made = Description {};
        auto const addShared = [&made](uint64_t bytes) {
            return made.add(Tag::StructureType, { named("Shared"), number(At::ByteSize, bytes) });
        };
        auto const declared = made.add(Tag::StructureType, { named("Box<Shared>"), flag(At::Declaration) });
        auto const shared = addShared(4);
        made.begin(Tag::Subprogram, { named("f") });
        addShared(8);
        made.end();
        made.unit();
        auto const argument = entries == Entries::Merged ? shared : addShared(4);
        made.begin(Tag::StructureType, { named("Box<Shared>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
        made.end();
        auto program = Program { made };
        auto const found = program.find(declared);
        CHECK_FALSE(found.entry.has_value());
        CHECK(found.why == WhyIncomplete::OfOneFile);
    }
}

TEST_CASE("CompleteTypes.anIndexThatWasMadeMakesNoTypeTooLarge", "[symbols]")
{
    // The page asks for a type of each unit. The index of the last unit counts, and takes more than one type
    // may read, but the type itself is small.
    constexpr auto Units = detail::Names::MostIndexes;
    auto const longName = std::string(1'000, 'm');
    auto made = Description {};
    auto declared = std::vector<uint32_t> {};
    for (auto const unit: std::views::iota(std::size_t { 0 }, Units))
        declared.push_back(
            made.add(Tag::StructureType, { named(std::format("Widget{}", unit)), flag(At::Declaration) }));
    for (auto const unit: std::views::iota(std::size_t { 0 }, Units))
    {
        made.unit();
        made.add(Tag::StructureType, { named(std::format("Widget{}", unit)), number(At::ByteSize, 1) });
        if (unit + 1 < Units)
            continue;
        auto const integer = made.integer();
        made.begin(Tag::StructureType, { named("Large"), number(At::ByteSize, 4) });
        for ([[maybe_unused]] auto const index: std::views::iota(0, 6'000))
            made.member(longName, integer, 0);
        made.end();
    }
    auto program = Program { made };
    auto const types = detail::Types { program.names(), &program.complete() };
    auto const of = [&](uint32_t place) {
        return types.of(program.info().entryAt(place).value());
    };
    for (auto const place: declared | std::views::take(Units - 1))
        CHECK(of(place).kind == detail::TypeKind::Structure);
    CHECK(of(declared.back()).whyIncomplete == WhyIncomplete::TooMuch);
    // On the next page the index is there.
    types.beginPage();
    CHECK(of(declared.back()).kind == detail::TypeKind::Structure);
    CHECK(program.find(declared.back()).entry.has_value());
}

TEST_CASE("CompleteTypes.aPointerThatNobodyFollowsAsksNoOtherUnit", "[symbols]")
{
    auto made = Description {};
    auto const pointer =
        made.leading(Tag::PointerType, made.add(Tag::StructureType, { named("S"), flag(At::Declaration) }));
    made.unit();
    auto const integer = made.integer();
    beginS(made, 4);
    made.member("m", integer, 0);
    made.end();
    auto program = Program { made };
    auto guest = FakeGuest {};
    auto const context = std::make_shared<detail::ValueContext const>(detail::ValueContext {
        .types = detail::Types { program.names(), &program.complete() }, .guest = guest });
    auto address = dwarf::Constant { .size = 4 };
    address.bytes[0] = std::byte { 0x40 };
    auto value = detail::DwarfValue { context,
                                      "value",
                                      context->types.of(program.info().entryAt(pointer).value()),
                                      detail::Place::of({ .pieces = { { .where = address } } }) };
    CHECK(value.text() == "0x40");
    CHECK_FALSE(value.quoted(8).has_value());
    CHECK(value.childCount() == uint64_t { 1 });
    CHECK(program.asked == 0);
    // Whoever follows it sees the members.
    auto const target = value.target();
    REQUIRE(target != nullptr);
    CHECK(target->childCount() == uint64_t { 1 });
    CHECK(program.asked == 1);
}

TEST_CASE("CompleteTypes.everyReasonHasWordsOfItsOwn", "[symbols]")
{
    CHECK(detail::reasonOf(WhyIncomplete::NotDescribed).empty());
    auto words = std::set<std::string_view> {};
    for (auto const why: { WhyIncomplete::NotAlike,
                           WhyIncomplete::NotAllRead,
                           WhyIncomplete::OfOneFile,
                           WhyIncomplete::TooMuch,
                           WhyIncomplete::TooLarge })
        words.insert(detail::reasonOf(why));
    CHECK(words.size() == 5);
    CHECK_FALSE(words.contains(""));
}
