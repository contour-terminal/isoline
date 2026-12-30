// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/ReadMeter.hpp>
#include <isoline/symbols/detail/UnitIndex.hpp>
#include <isoline/symbols/testing/Description.hpp>

using namespace isoline::symbols::detail;
using namespace isoline::symbols::testing;
namespace dwarf = isoline::dwarf;
using dwarf::At;
using dwarf::Encoding;
using dwarf::Tag;

namespace
{

/// The name of the type at @p place.
[[nodiscard]] std::string typeName(dwarf::DebugInfo const& info,
                                   uint32_t place,
                                   DefaultArguments defaults = DefaultArguments::Hidden)
{
    auto const entry = info.entryAt(place);
    REQUIRE(entry.has_value());
    auto names = Names {};
    return names.typeName(*entry, defaults);
}

/// The name of the function at @p place.
[[nodiscard]] std::string functionName(dwarf::DebugInfo const& info, uint32_t place)
{
    auto const entry = info.entryAt(place);
    REQUIRE(entry.has_value());
    auto names = Names {};
    return names.functionName(*entry);
}

/// The template arguments of a name; one that says so for a name without any.
[[nodiscard]] std::vector<std::string> argumentsOf(std::string_view name)
{
    auto const split = splitTemplate(name);
    if (!split.has_value())
        return { "no template" };
    return { split->arguments.begin(), split->arguments.end() };
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("Names.pointersWithANameOfTheirOwn", "[symbols]")
{
    constexpr auto Rust = uint64_t { 0x1c };
    constexpr auto Cxx14 = uint64_t { 0x21 };
    auto made = Description { {}, { number(At::Language, Rust) } };
    auto const integer = made.integer();
    auto const called = [&](std::string_view name) {
        return made.add(Tag::PointerType, { named(name), ofType(integer) });
    };
    auto const reference = called("&mut i32");
    auto const raw = called("*const i32");
    auto const box = called("alloc::boxed::Box<dyn core::fmt::Debug, alloc::alloc::Global>");
    auto const function =
        made.add(Tag::PointerType, { named("fn(i32) -> i32"), ofType(made.add(Tag::SubroutineType, {})) });
    auto const references = made.array(reference, { 3 });
    auto const plain = made.leading(Tag::PointerType, reference);
    auto const nameless = called("");
    // Blanks are a part of the name.
    auto const nested = called("*const *const u8");
    auto const reader = called("fn(&i32) -> *const u8");

    // clang names the type of the pointer to the virtual functions, which the source does not have.
    made.unit({ number(At::Language, Cxx14) });
    auto const table = made.add(Tag::PointerType, { named("__vtbl_ptr_type"), ofType(made.integer()) });
    auto const toTable = made.leading(Tag::PointerType, table);
    made.unit();
    auto const untold = made.add(Tag::PointerType, { named("&i32"), ofType(made.integer()) });

    auto const info = made.open();
    auto const rows = std::to_array<std::pair<uint32_t, std::string_view>>({
        { reference, "&mut i32" },
        { raw, "*const i32" },
        { box, "alloc::boxed::Box<dyn core::fmt::Debug, alloc::alloc::Global>" },
        { function, "fn(i32) -> i32" },
        { references, "&mut i32[3]" },
        { plain, "&mut i32*" },
        { nameless, "int*" },
        { nested, "*const *const u8" },
        { reader, "fn(&i32) -> *const u8" },
        { table, "int*" },
        { toTable, "int**" },
        { untold, "int*" },
    });
    for (auto const& [type, name]: rows)
    {
        CAPTURE(name);
        CHECK(typeName(info, type) == name);
    }
}

TEST_CASE("Names.declarators", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const character = made.base("char", Encoding::SignedChar, 1);
    auto const point = made.add(Tag::StructureType, { named("Point"), number(At::ByteSize, 8) });
    auto const constInteger = made.leading(Tag::ConstType, integer);
    auto const toConst = made.leading(Tag::PointerType, constInteger);
    auto const pointer = made.leading(Tag::PointerType, integer);
    auto const constPointer = made.leading(Tag::ConstType, pointer);
    auto const toConstPointer = made.leading(Tag::PointerType, constPointer);
    auto const constVolatile = made.leading(Tag::ConstType, made.leading(Tag::VolatileType, integer));
    auto const restricted = made.leading(Tag::RestrictType, pointer);
    auto const anything = made.add(Tag::PointerType, {});
    auto const constAnything = made.leading(Tag::PointerType, made.add(Tag::ConstType, {}));
    auto const points = made.array(point, { 3 });
    auto const toPoints = made.leading(Tag::ReferenceType, points);
    auto const grid = made.array(integer, { 2, 3 });
    auto const toGrid = made.leading(Tag::PointerType, grid);
    auto const pointers = made.array(pointer, { 4 });
    auto const constants = made.array(constInteger, { 5 });
    auto const constArray = made.leading(Tag::ConstType, made.array(integer, { 6 }));
    auto const unbounded = made.begin(Tag::ArrayType, { ofType(integer) });
    made.add(Tag::SubrangeType, {});
    made.end();
    auto const function = made.begin(Tag::SubroutineType, { ofType(integer) });
    made.add(Tag::FormalParameter, { ofType(integer) });
    made.add(Tag::FormalParameter, { ofType(character) });
    made.end();
    auto const toFunction = made.leading(Tag::PointerType, function);
    auto const toToFunction = made.leading(Tag::PointerType, toFunction);
    auto const functions = made.array(toFunction, { 2 });
    auto const variadic = made.begin(Tag::SubroutineType, {});
    made.add(Tag::FormalParameter, { ofType(toConst) });
    made.add(Tag::UnspecifiedParameters, {});
    made.end();
    auto const giving = made.leading(Tag::PointerType, made.add(Tag::SubroutineType, { ofType(toFunction) }));
    auto const toMember =
        made.add(Tag::PtrToMemberType, { ofType(integer), refers(At::ContainingType, point) });
    auto const self = made.leading(Tag::PointerType, made.leading(Tag::ConstType, point));
    auto const method = made.begin(Tag::SubroutineType, { ofType(integer) });
    made.add(Tag::FormalParameter, { ofType(self), flag(At::Artificial) });
    made.add(Tag::FormalParameter, { ofType(character) });
    made.end();
    auto const toMethod =
        made.add(Tag::PtrToMemberType, { ofType(method), refers(At::ContainingType, point) });
    auto const selfOfBoth =
        made.leading(Tag::PointerType, made.leading(Tag::VolatileType, made.leading(Tag::ConstType, point)));
    auto const bothMethod = made.begin(Tag::SubroutineType, {});
    made.add(Tag::FormalParameter, { ofType(selfOfBoth), flag(At::Artificial) });
    made.end();
    auto const toBothMethod =
        made.add(Tag::PtrToMemberType, { ofType(bothMethod), refers(At::ContainingType, point) });
    auto const selfVolatile = made.leading(Tag::PointerType, made.leading(Tag::VolatileType, point));
    auto const volatileMethod = made.begin(Tag::SubroutineType, { flag(At::RvalueReference) });
    made.add(Tag::FormalParameter, { ofType(selfVolatile), flag(At::Artificial) });
    made.end();
    auto const toVolatileMethod =
        made.add(Tag::PtrToMemberType, { ofType(volatileMethod), refers(At::ContainingType, point) });
    auto const toMembers = made.array(toMember, { 3 });
    auto const moved = made.leading(Tag::RvalueReferenceType, point);
    auto const nothing = made.add(Tag::UnspecifiedType, { named("decltype(nullptr)") });

    auto const info = made.open();
    auto const rows = std::to_array<std::pair<uint32_t, std::string_view>>({
        { integer, "int" },
        { toConst, "int const*" },
        { constPointer, "int* const" },
        { toConstPointer, "int* const*" },
        { constVolatile, "int volatile const" },
        { restricted, "int* __restrict" },
        { anything, "void*" },
        { constAnything, "void const*" },
        { points, "Point[3]" },
        { toPoints, "Point (&)[3]" },
        { grid, "int[2][3]" },
        { toGrid, "int (*)[2][3]" },
        { pointers, "int*[4]" },
        { constants, "int const[5]" },
        { constArray, "int const[6]" },
        { unbounded, "int[]" },
        { function, "int (int, char)" },
        { toFunction, "int (*)(int, char)" },
        { toToFunction, "int (**)(int, char)" },
        { functions, "int (*[2])(int, char)" },
        { variadic, "void (int const*, ...)" },
        { giving, "int (*(*)())(int, char)" },
        { toMember, "int Point::*" },
        { toMethod, "int (Point::*)(char) const" },
        { toBothMethod, "void (Point::*)() const volatile" },
        { toVolatileMethod, "void (Point::*)() volatile &&" },
        { toMembers, "int Point::*[3]" },
        { moved, "Point&&" },
        { nothing, "std::nullptr_t" },
    });
    for (auto const& [place, expected]: rows)
        CHECK(typeName(info, place) == expected);
    auto names = Names {};
    CHECK(names.typeName(std::nullopt) == "void");
    CHECK(names.arrayName(info.entryAt(grid).value(), 1) == "int[3]");
}

TEST_CASE("Names.inlineNamespacesAreBounded", "[symbols]")
{
    // Damaged or hostile debug information may have any number of them, of any length.
    auto const namesOf = [](std::vector<std::string> const& namespaces) {
        auto made = Description {};
        for (auto const& name: namespaces)
        {
            made.begin(Tag::Namespace, { named(name), flag(At::ExportSymbols) });
            made.end();
        }
        auto const info = made.open();
        auto const index = UnitIndex::of(info.units().front(), 1U << 20U).value();
        return Texts { index.inlineNamespaces().begin(), index.inlineNamespaces().end() };
    };
    CHECK(namesOf({ "a", "bcd", "a", "ef" }) == Texts { "bcd", "ef", "a" });
    CHECK(namesOf({ std::string(255, 'x'), std::string(256, 'y') }) == Texts { std::string(255, 'x') });
    auto many = Texts {};
    for (auto const number: std::views::iota(100, 170))
        many.push_back(std::format("n{}", number));
    CHECK(namesOf(many) == Texts { many.begin(), many.begin() + 64 });
}

TEST_CASE("Names.scopesAndTemplates", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    made.begin(Tag::Namespace, { named("std") });
    made.begin(Tag::Namespace, { named("__2"), flag(At::ExportSymbols) });
    auto const vector = made.begin(
        Tag::ClassType, { named("vector<int, std::__2::allocator<int> >"), number(At::ByteSize, 12) });
    made.add(Tag::TemplateTypeParameter, { named("T"), ofType(integer) });
    made.add(Tag::TemplateTypeParameter, { named("Allocator"), ofType(integer), flag(At::DefaultValue) });
    auto const nested = made.add(Tag::StructureType, { named("iterator"), number(At::ByteSize, 4) });
    auto const method = made.add(Tag::Subprogram, { named("push_back"), flag(At::Declaration) });
    made.end();
    auto const map = made.begin(Tag::ClassType,
                                { named("map<int, std::__2::vector<int, std::__2::allocator<int> >, 3UL>"),
                                  number(At::ByteSize, 12) });
    made.add(Tag::TemplateTypeParameter, { named("K"), flag(At::DefaultValue) });
    made.add(Tag::TemplateTypeParameter, { named("V") });
    made.add(Tag::TemplateValueParameter, { named("N") });
    made.end();
    auto const string = made.add(Tag::Typedef, { named("string"), ofType(vector) });
    made.end();
    made.end();
    made.begin(Tag::Namespace, { flag(At::ExportSymbols) });
    auto const hidden = made.add(Tag::StructureType, { named("Hidden"), number(At::ByteSize, 1) });
    auto const hiddenVariable = made.add(Tag::Variable, { named("state"), ofType(integer) });
    made.end();
    auto const unnamed = made.begin(Tag::StructureType, { number(At::ByteSize, 4) });
    auto const inUnnamed = made.add(Tag::EnumerationType, { number(At::ByteSize, 4) });
    made.end();
    auto const definition = made.begin(Tag::Subprogram, { refers(At::Specification, method) });
    auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
    made.end();
    auto const copy = made.add(Tag::InlinedSubroutine, { refers(At::AbstractOrigin, definition) });
    auto const linked = made.add(Tag::Subprogram, { named("_Z1fv", At::LinkageName) });
    auto const nameless = made.add(Tag::Subprogram, {});

    auto const info = made.open();
    CHECK(typeName(info, vector) == "std::vector<int>");
    CHECK(typeName(info, vector, DefaultArguments::Shown) == "std::vector<int, std::allocator<int>>");
    CHECK(typeName(info, nested) == "std::vector<int>::iterator");
    // A default argument before one that is none stays, and so do those within arguments.
    CHECK(typeName(info, map) == "std::map<int, std::vector<int, std::allocator<int>>, 3>");
    CHECK(typeName(info, string) == "std::string");
    CHECK(typeName(info, hidden) == "(anonymous namespace)::Hidden");
    CHECK(typeName(info, unnamed) == "(anonymous struct)");
    CHECK(typeName(info, inUnnamed) == "(anonymous enum)");
    CHECK(typeName(info, local) == "Local");
    CHECK(functionName(info, method) == "std::vector<int>::push_back");
    CHECK(functionName(info, definition) == "std::vector<int>::push_back");
    CHECK(functionName(info, copy) == "std::vector<int>::push_back");
    CHECK(functionName(info, linked) == "_Z1fv");
    CHECK(functionName(info, nameless).empty());

    auto names = Names {};
    auto const& unit = info.units().front();
    CHECK(names.variableName(info.entryAt(hiddenVariable).value()) == "state");
    for (auto const* const name: { "std::vector<int>",
                                   "std::vector<int, std::allocator<int>>",
                                   " std::__2::vector< int, std::__2::allocator<int> > " })
        CHECK(names.typeNamed(unit, name).transform(&dwarf::Entry::offset) == vector);
    CHECK(names.typeNamed(unit, "int").transform(&dwarf::Entry::offset) == integer);
    CHECK_FALSE(names.typeNamed(unit, "vector<int>").has_value());
    CHECK_FALSE(names.typeNamed(unit, "std::vector<char>").has_value());
    CHECK_FALSE(names.typeNamed(unit, "").has_value());
}

TEST_CASE("Names.templateArguments", "[symbols]")
{
    CHECK(argumentsOf("map<int, std::pair<int, char> >") == Texts { "int", "std::pair<int, char>" });
    CHECK(argumentsOf("tuple<>").empty());
    CHECK(argumentsOf("function<void (int, char)>") == Texts { "void (int, char)" });
    CHECK(argumentsOf("chars<'<', ',', '\\'', '>'>") == Texts { "'<'", "','", "'\\''", "'>'" });
    CHECK(argumentsOf("visit<(lambda at /a,b/it's<x.cpp:7:9), int>")
          == Texts { "(lambda at /a,b/it's<x.cpp:7:9)", "int" });
    CHECK(argumentsOf("base<(std::__2::__variant_detail::_Trait)1, int>")
          == Texts { "(std::__2::__variant_detail::_Trait)1", "int" });
    CHECK(argumentsOf("holds<&Point::operator<, &Point::operator->, 3>")
          == Texts { "&Point::operator<", "&Point::operator->", "3" });
    CHECK(argumentsOf("compare<(3 > 2), int[2]>") == Texts { "(3 > 2)", "int[2]" });
    CHECK(argumentsOf("operator<<int>") == Texts { "int" });
    CHECK(argumentsOf("operator<< <int>") == Texts { "int" });
    CHECK(splitTemplate("vector<int>::rebind<char>").value().base == "vector<int>::rebind");
    CHECK(argumentsOf("compare<decltype(a->b), 1>") == Texts { "decltype(a->b)", "1" });
    CHECK(argumentsOf("holds<&Point::operator+, 1>") == Texts { "&Point::operator+", "1" });
    CHECK(argumentsOf("a)<int>") == Texts { "no template" });
    for (auto const* const name: { "",
                                   "int",
                                   "operator<",
                                   "operator<<",
                                   "vector<int>::iterator",
                                   "a<b",
                                   "a>b",
                                   "a<b)>",
                                   "a<'",
                                   "a<(lambda at /x" })
        CHECK(argumentsOf(name) == Texts { "no template" });

    CHECK(argumentsOf("Str<Lit{\"a,>\\\"b\"}, 2>") == Texts { "Lit{\"a,>\\\"b\"}", "2" });

    auto const inlined = std::array<std::string, 2> { "std::__2::__cpo", "std::__2" };
    CHECK(plainName("std::__2::pair<const char *, std::__2::__cpo::x &&>", inlined)
          == "std::pair<const char*, std::x&&>");
    CHECK(plainName("my::std::__2::pair<unsigned long, 10UL, -1L, '>', x3U>", inlined)
          == "my::std::__2::pair<unsigned long, 10, -1, '>', x3U>");
    CHECK(plainName("Str<Lit{\"ab,  std::__2::x \"},3UL>", inlined) == "Str<Lit{\"ab,  std::__2::x \"}, 3>");
    CHECK(plainName("a<b,c<d > >", inlined) == "a<b, c<d>>");
}

TEST_CASE("Names.hostile", "[symbols]")
{
    auto made = Description {};
    // Types that lead to themselves.
    auto const pointer = made.leading(Tag::PointerType, 0);
    made.retarget(pointer, pointer);
    auto const alias = made.leading(Tag::ConstType, 0);
    made.retarget(alias, alias);
    // A function type whose 40 parameters are the function type before it, 40 times over.
    auto function = made.integer();
    for ([[maybe_unused]] auto const level: std::views::iota(0, 40))
    {
        auto const next = made.begin(Tag::SubroutineType, { ofType(function) });
        for ([[maybe_unused]] auto const parameter: std::views::iota(0, 40))
            made.add(Tag::FormalParameter, { ofType(function) });
        made.end();
        function = next;
    }
    auto const damaged = made.leading(Tag::PointerType, 0xffff'fff0);
    auto const loop = made.add(Tag::Subprogram, { refers(At::Specification, 0) });
    made.retarget(loop, loop);
    auto const longest =
        made.add(Tag::StructureType, { named(std::string(20'000, 'x')), number(At::ByteSize, 1) });
    auto const large = made.begin(
        Tag::ClassType, { named(std::string { "deep" } + std::string(8'000, '<')), number(At::ByteSize, 1) });
    made.add(Tag::TemplateTypeParameter, { flag(At::DefaultValue) });
    made.end();

    // Bytes that are no text.
    auto const broken = made.add(Tag::StructureType, { named("B\xff<\xc3>\n"), number(At::ByteSize, 1) });
    auto const brokenFunction = made.add(Tag::Subprogram, { named("f\xff") });
    auto const brokenLinkage = made.add(Tag::Subprogram, { named("_Z\xff", At::LinkageName) });

    auto const info = made.open();
    CHECK(typeName(info, broken) == "B\\xff<\\xc3>\\x0a");
    CHECK(functionName(info, brokenFunction) == "f\\xff");
    CHECK(functionName(info, brokenLinkage) == "_Z\\xff");
    CHECK(typeName(info, pointer).size() < 1000);
    CHECK(typeName(info, alias).size() < 3000);
    CHECK(typeName(info, function).size() < 100'000);
    CHECK(typeName(info, damaged) == "(unknown type)*");
    CHECK(functionName(info, loop).empty());
    CHECK(typeName(info, longest) == "...");
    CHECK(typeName(info, large).starts_with("deep<"));
}

TEST_CASE("Names.withoutAnIndex", "[symbols]")
{
    // A unit too large for its index has the names its entries say themselves.
    auto made = Description {};
    made.begin(Tag::Namespace, { named("geometry") });
    auto const point = made.add(Tag::StructureType, { named("Point"), number(At::ByteSize, 1) });
    made.end();
    auto const info = made.open();
    auto names = Names { { .unitBytes = 4 } };
    CHECK(names.indexOf(info.units().front()) == nullptr);
    CHECK(names.typeName(info.entryAt(point).value()) == "Point");
    CHECK(names.typesNamed(info.units().front(), "Point").places.empty());
    CHECK(names.typesNamed(info.units().front(), "Point").extent == SearchExtent::Partly);
    // Finding out that there is no index is not done twice.
    auto const before = info.counters();
    CHECK(names.indexOf(info.units().front()) == nullptr);
    CHECK(info.counters().bytes == before.bytes);
}

TEST_CASE("Names.guests", "[symbols]")
{
    // Every type of the debug guests has a name, and one that is found by it.
    for (auto const& guest: dwarf::testing::guestNames())
    {
        CAPTURE(guest);
        auto const module = dwarf::testing::readGuestFile(guest + ".wasm");
        auto const info = dwarf::DebugInfo::of(dwarf::testing::sectionsOf(module));
        REQUIRE(info.has_value());
        auto names = Names {};
        auto seen = std::set<std::string> {};
        for (auto const& unit: info->units())
        {
            auto const index = names.indexOf(unit);
            REQUIRE(index != nullptr);
            for (auto const place: index->types())
            {
                auto const name = names.typeName(unit.entryAt(place).value());
                CHECK_FALSE(name.contains("__2"));
                CHECK_FALSE(name.contains("unknown type"));
                CHECK_FALSE(name.contains("..."));
                CHECK_FALSE(name.contains("> >"));
                seen.insert(name);
            }
        }
        if (guest == "shapes-o0-v4")
            for (auto const* const name:
                 { "geometry::Point", "geometry::Color", "(anonymous namespace)::Duck" })
                CHECK(seen.contains(name));
        if (guest != "containers-o0-v4")
            continue;
        for (auto const* const name: { "std::vector<int>", "std::string", "std::basic_string<char>" })
            CHECK(seen.contains(name));
        auto const& unit = info->units().front();
        for (auto const* const name: { "std::__list_node<int, void *>", "std::__tree_node_base<void*>" })
            CHECK(names.typeNamed(unit, name).has_value());
    }
}

TEST_CASE("Names.typesOfOneName", "[symbols]")
{
    // Types within functions are named without them, so instances of a template made with them share a name.
    auto made = Description {};
    auto const integer = made.integer();
    auto const local = [&] {
        return made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
    };
    auto const instance =
        [&](std::string_view name, std::vector<uint32_t> const& arguments, Tag pack = Tag::Null) {
            auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
            if (pack != Tag::Null)
                made.begin(pack, { named("T") });
            for (auto const argument: arguments)
                made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
            if (pack != Tag::Null)
                made.end();
            made.end();
            return type;
        };
    auto const first = local();
    auto const second = local();
    auto const third = local();
    auto const lists = std::array { instance("List<Local>", { first }),
                                    instance("List<Local>", { second }),
                                    instance("List<Local>", { third }) };
    auto const nodes =
        std::array { instance("Node<Pair<int, Local>>", { instance("Pair<int, Local>", { integer, first }) }),
                     instance("Node<Pair<int, Local>>",
                              { instance("Pair<int, Local>", { integer, second }) }) };
    // Through pointers, `const`, functions and packs.
    auto const pointer = made.leading(Tag::PointerType, made.leading(Tag::ConstType, second));
    auto const function = made.begin(Tag::SubroutineType, { ofType(integer) });
    made.add(Tag::FormalParameter, { ofType(second) });
    made.end();
    auto const packed = instance("Packed<Local>", { second }, Tag::GNUTemplateParameterPack);
    auto const ofPointer =
        instance("Ways<Local const*, void (Local), Packed<Local>>", { pointer, function, packed });
    auto const both = instance("Map<Local, Local>", { first, second });
    instance("Entry<Local, Local>", { second, first });
    // C gives a structure and its typedef one name.
    auto const plain = made.add(Tag::StructureType, { named("Plain"), number(At::ByteSize, 4) });
    made.add(Tag::Typedef, { named("Plain"), ofType(plain) });
    auto const user = made.add(Tag::StructureType, { named("User"), number(At::ByteSize, 4) });
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    auto const nodeFor = [&](uint32_t place, std::string_view name = "Node<Pair<int, Local>>") {
        return names.typeNamed(unit, name, info.entryAt(place).value()).transform(&dwarf::Entry::offset);
    };
    CHECK(nodeFor(lists[0]) == nodes[0]);
    CHECK(nodeFor(lists[1]) == nodes[1]);
    CHECK(nodeFor(ofPointer) == nodes[1]);
    // There is none for the third: that of another type is not shown instead.
    CHECK_FALSE(nodeFor(lists[2]).has_value());
    // Which of the two is meant cannot be told.
    CHECK_FALSE(nodeFor(both).has_value());
    // The only one there is may have them the other way round.
    CHECK_FALSE(nodeFor(both, "Entry<Local, Local>").has_value());
    CHECK_FALSE(nodeFor(user).has_value());
    CHECK_FALSE(names.typeNamed(unit, "Local").has_value());
    CHECK(nodeFor(user, "Plain").has_value());
    CHECK(nodeFor(user, "Packed<Local>") == packed);
}

TEST_CASE("Names.aTemplateArgumentIsFoundByItsTextInTheName", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const local = [&] {
        return made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
    };
    auto const first = local();
    auto const second = local();
    // A search finds no type without a name.
    auto const array = made.array(integer, { 3 });
    auto const userOf = [&](std::string_view name, std::initializer_list<uint32_t> arguments) {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
        for (auto const argument: arguments)
            made.add(Tag::TemplateTypeParameter, { ofType(argument) });
        return type;
    };
    auto const same = userOf("Two<Local, Local>", { second, second });
    made.end();
    auto const different = userOf("Two<Local, Local>", { first, second });
    made.end();
    auto const mixed = userOf("Mixed<int[3], void, 3>", { array });
    made.add(Tag::TemplateTypeParameter, {});
    made.add(Tag::TemplateValueParameter, { ofType(integer), number(At::ConstValue, 3) });
    made.end();
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    auto const found = [&](uint32_t user, std::string_view name) {
        return names.typeNamed(unit, name, info.entryAt(user).value()).transform(&dwarf::Entry::offset);
    };
    CHECK(found(same, "Local") == second);
    CHECK_FALSE(found(different, "Local").has_value());
    CHECK(found(mixed, "int[3]") == array);
    CHECK_FALSE(found(mixed, "void").has_value());
    // A number is no type.
    CHECK_FALSE(found(mixed, "3").has_value());
}

TEST_CASE("Names.noOtherTypeIsTakenForATemplateArgument", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const declared = made.add(Tag::StructureType, { named("Local"), flag(At::Declaration) });
    auto const instance = [&](std::string_view name, std::initializer_list<uint32_t> arguments) {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
        for (auto const argument: arguments)
            made.add(Tag::TemplateTypeParameter, { ofType(argument) });
        made.end();
        return type;
    };
    auto const plain = instance("Buf<Local>", { declared });
    auto const packed =
        made.begin(Tag::StructureType, { named("Pack<int, Local>"), number(At::ByteSize, 4) });
    made.add(Tag::TemplateTypeParameter, { ofType(integer) });
    made.begin(Tag::GNUTemplateParameterPack, { named("T") });
    made.add(Tag::TemplateTypeParameter, { ofType(declared) });
    made.end();
    made.end();
    // Its entry does not say what it is made of.
    auto const bare = instance("Bare<Local>", {});
    // The type is not written in the name as an argument of it alone.
    auto const deeper = instance("Buf<Box<Local>>", { instance("Box<Local>", { declared }) });
    // One whose type cannot be read.
    auto const broken = instance("Buf<Local>", { 0x7FFF'FFFF });
    // An unrelated type of the name.
    made.begin(Tag::Subprogram, { named("other") });
    auto const other = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 8) });
    made.end();
    // One that is made of this one, though not by an argument of its own.
    auto const deeperOther = instance("Buf<Box<Local>>", { instance("Box<Local>", { other }) });
    auto const user = made.add(Tag::StructureType, { named("User"), number(At::ByteSize, 4) });
    auto const info = made.open();
    auto names = Names {};
    auto const found = [&](uint32_t type) {
        return names.typeNamed(info.units().front(), "Local", info.entryAt(type).value())
            .transform(&dwarf::Entry::offset);
    };
    CHECK(found(plain) == declared);
    CHECK(found(packed) == declared);
    CHECK_FALSE(found(bare).has_value());
    CHECK_FALSE(found(broken).has_value());
    CHECK_FALSE(found(deeper).has_value());
    CHECK(found(deeperOther) == other);
    // What is in a function is not meant outside of it.
    CHECK_FALSE(found(user).has_value());
}

TEST_CASE("Names.aTypeOfAFunctionIsFoundOnlyFromThere", "[symbols]")
{
    auto made = Description {};
    auto const type = [&](std::string_view name, std::initializer_list<uint32_t> arguments = {}) {
        auto const place = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
        for (auto const argument: arguments)
            made.add(Tag::TemplateTypeParameter, { ofType(argument) });
        made.end();
        return place;
    };
    auto const outside = type("User");
    auto const global = type("Global");
    // The function is written twice, with a type in each.
    auto const function = made.begin(Tag::Subprogram, { named("function") });
    auto const local = type("Local");
    auto const inside = type("User");
    made.begin(Tag::Subprogram, { named("inner") });
    auto const deeper = type("Deeper");
    auto const deepest = type("User");
    made.end();
    made.end();
    made.begin(Tag::Subprogram, { refers(At::AbstractOrigin, function) });
    auto const inCopy = type("User");
    made.end();
    made.begin(Tag::Subprogram, { named("other") });
    auto const elsewhere = type("User");
    auto const elsewhereWithOne = type("Box<Global, User>", { global, inside });
    made.end();
    auto const withOne = type("Box<User>", { inside });
    auto const withOther = type("Box<User>", { elsewhere });
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    auto const found = [&](std::string_view name, uint32_t user) {
        return names.typeNamed(unit, name, info.entryAt(user).value()).transform(&dwarf::Entry::offset);
    };
    for (auto const user: { inside, deepest, inCopy, withOne, elsewhereWithOne })
        CHECK(found("Local", user) == local);
    for (auto const user: { outside, elsewhere, withOther })
        CHECK_FALSE(found("Local", user).has_value());
    CHECK(found("Deeper", deepest) == deeper);
    CHECK_FALSE(found("Deeper", inside).has_value());
    for (auto const user: { outside, inside, deepest, elsewhere, withOne })
        CHECK(found("Global", user) == global);
    CHECK(names.typeNamed(unit, "Local").transform(&dwarf::Entry::offset) == local);
}

TEST_CASE("Names.oneOfTwoArgumentsOfANameIsNotTaken", "[symbols]")
{
    // `Both<A<Local>, A<Local>>` with two types of the name, of which one is just declared.
    auto made = Description {};
    auto const instance = [&](std::string_view name, std::initializer_list<uint32_t> arguments) {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
        for (auto const argument: arguments)
            made.add(Tag::TemplateTypeParameter, { ofType(argument) });
        made.end();
        return type;
    };
    auto const declared = made.add(Tag::StructureType, { named("Local"), flag(At::Declaration) });
    auto const described = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
    auto const first = instance("A<Local>", { declared });
    auto const second = instance("A<Local>", { described });
    auto const both = instance("Both<A<Local>, A<Local>>", { first, second });
    auto const same = instance("Both<A<Local>, A<Local>>", { second, second });
    auto const info = made.open();
    auto names = Names {};
    auto const found = [&](uint32_t user) {
        return names.typeNamed(info.units().front(), "Local", info.entryAt(user).value())
            .transform(&dwarf::Entry::offset);
    };
    CHECK_FALSE(found(both).has_value());
    CHECK(found(same) == described);
}

TEST_CASE("Names.whatIsFoundForAUserIsKept", "[symbols]")
{
    // A type of many entries, whose arguments and what they are made of take a walk over all of them.
    auto made = Description {};
    auto const integer = made.integer();
    auto const declared = made.add(Tag::StructureType, { named("Local"), flag(At::Declaration) });
    auto const user = made.begin(Tag::StructureType, { named("Buf<Local>"), number(At::ByteSize, 4) });
    made.add(Tag::TemplateTypeParameter, { ofType(declared) });
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1000))
        made.member("member", integer, 0);
    made.end();
    auto const node = made.add(Tag::StructureType, { named("Node"), number(At::ByteSize, 4) });
    auto const info = made.open();
    auto const& unit = info.units().front();
    auto const entry = info.entryAt(user).value();
    // The bytes that one look-up reads.
    auto const readBy = [&](Names& names, std::string_view name, std::optional<uint64_t> wanted) {
        auto const meter = ReadMeter { info.counters(), std::numeric_limits<uint32_t>::max() };
        auto const before = meter.left();
        CHECK(names.typeNamed(unit, name, entry).transform(&dwarf::Entry::offset) == wanted);
        return before - meter.left();
    };
    struct Row
    {
        std::string_view name;
        std::optional<uint64_t> place;
        uint64_t least; ///< Bytes to look for it: all entries, or the name of the user.
    };
    // One that is an argument, one that is not, and one that there is not.
    auto const rows =
        std::vector<Row> { { "Local", declared, 1000 }, { "Node", node, 1000 }, { "Lost", {}, 0 } };
    auto names = Names {};
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(readBy(names, row.name, row.place) > row.least);
    }
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(readBy(names, row.name, row.place) == 0);
    }
    // It counts, and is let go of like the others.
    auto const kept = names.keptBytes();
    names.trim(0);
    CHECK(names.keptBytes() == 0);
    names.trim(kept);
    CHECK(readBy(names, "Local", declared) > 1000);
    // Where there is room for the index alone, each look-up reads again.
    auto small = Names {};
    CHECK(small.indexOf(unit) != nullptr);
    small.trim(small.keptBytes());
    for ([[maybe_unused]] auto const time: { 1, 2 })
        CHECK(readBy(small, "Local", declared) > 1000);
    // What was looked for without an index may be found with one.
    auto without = Names { { .unitBytes = 0 } };
    CHECK_FALSE(without.typeNamed(unit, "Node", entry).has_value());
    CHECK(readBy(without, "Node", {}) > 0);
}

TEST_CASE("Names.argumentsThatEndInDamageAreNotTold", "[symbols]")
{
    // The first unit has the type, and the entries of the second one end within a pack.
    auto made = Description {};
    made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 8) });
    made.unit();
    auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 8) });
    auto const cut = made.begin(Tag::StructureType, { named("Pack<Local>"), number(At::ByteSize, 4) });
    made.begin(Tag::GNUTemplateParameterPack, { named("T") });
    made.add(Tag::TemplateTypeParameter, { ofType(local) });
    made.builder().section(dwarf::SectionId::Info).uleb(0xffff);
    made.close();
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    CHECK(names.typeNamed(unit, "Local").has_value());
    CHECK_FALSE(names.typeNamed(unit, "Local", info.entryAt(cut).value()).has_value());
}

TEST_CASE("Names.eachWayToATypeWithinTheArguments", "[symbols]")
{
    // For each way there are two users of types that differ only behind it. Without going there, the wanted
    // type could not be told.
    auto made = Description {};
    auto const integer = made.integer();
    struct Way
    {
        std::string_view name;
        std::function<uint32_t(uint32_t)> lead; ///< Makes a type that leads to another.
    };
    auto const function = [&](uint32_t result, uint32_t parameter) {
        auto const type = made.begin(Tag::SubroutineType, { ofType(result) });
        made.add(Tag::FormalParameter, { ofType(parameter) });
        made.end();
        return type;
    };
    auto const ways = std::to_array<Way>({
        { "Pointer", [&](uint32_t type) { return made.leading(Tag::PointerType, type); } },
        { "Reference", [&](uint32_t type) { return made.leading(Tag::ReferenceType, type); } },
        { "Const", [&](uint32_t type) { return made.leading(Tag::ConstType, type); } },
        { "Array", [&](uint32_t type) { return made.array(type, { 2 }); } },
        { "Parameter", [&](uint32_t type) { return function(integer, type); } },
        { "Result", [&](uint32_t type) { return function(type, integer); } },
        { "Member",
          [&](uint32_t type) {
              return made.add(Tag::PtrToMemberType, { ofType(integer), refers(At::ContainingType, type) });
          } },
        { "Pack",
          [&](uint32_t type) {
              auto const pack =
                  made.begin(Tag::StructureType, { named("Tuple<Local>"), number(At::ByteSize, 4) });
              made.begin(Tag::GNUTemplateParameterPack, { named("T") });
              made.add(Tag::TemplateTypeParameter, { ofType(type) });
              made.end();
              made.end();
              return pack;
          } },
    });
    struct Made
    {
        uint32_t user;
        uint32_t node;
    };
    auto rows = std::vector<std::array<Made, 2>> {};
    for (auto const& way: ways)
    {
        auto const instance = [&](std::string_view name, uint32_t argument) {
            auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
            made.add(Tag::TemplateTypeParameter, { named("T"), ofType(argument) });
            made.end();
            return type;
        };
        auto const pair = [&] {
            auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
            // The user has the type itself, and the node what leads to it.
            auto const user = instance("User<Local>", local);
            return Made { .user = user,
                          .node = instance(std::format("{}<Local>", way.name), way.lead(local)) };
        };
        rows.push_back({ pair(), pair() });
    }
    auto const info = made.open();
    auto names = Names {};
    for (auto const index: std::views::iota(std::size_t { 0 }, ways.size()))
        for (auto const& each: rows[index])
        {
            CAPTURE(ways[index].name);
            CHECK(names
                      .typeNamed(info.units().front(),
                                 std::format("{}<Local>", ways[index].name),
                                 info.entryAt(each.user).value())
                      .transform(&dwarf::Entry::offset)
                  == each.node);
        }
}

TEST_CASE("Names.typesOfOneNameWhoseArgumentsAreJustDeclared", "[symbols]")
{
    // As clang writes the nodes of two maps: the type that both are made with is declared once, without its
    // arguments, but what is in the nodes, in a union without a name, is of different types.
    auto made = Description {};
    auto const declared = made.add(Tag::StructureType, { named("Value<Local>"), flag(At::Declaration) });
    auto const pairOf = [&] {
        auto const local = made.add(Tag::StructureType, { named("Local"), number(At::ByteSize, 4) });
        auto const pair = made.begin(Tag::StructureType, { named("Pair<Local>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(local) });
        made.end();
        return pair;
    };
    auto const nodeOf = [&](uint32_t pair) {
        auto const node =
            made.begin(Tag::StructureType, { named("Node<Value<Local>>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(declared) });
        auto const inner = made.begin(Tag::UnionType, { number(At::ByteSize, 4) });
        made.member("value", pair, 0);
        made.end();
        made.add(Tag::Member, { ofType(inner), number(At::DataMemberLocation, 0) });
        made.end();
        return node;
    };
    auto const mapOf = [&](uint32_t pair) {
        auto const map = made.begin(Tag::StructureType, { named("Map<Local>"), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("A"), ofType(pair) });
        made.end();
        return map;
    };
    auto const pairs = std::array { pairOf(), pairOf(), pairOf() };
    auto const nodes = std::array { nodeOf(pairs[0]), nodeOf(pairs[1]) };
    auto const maps = std::array { mapOf(pairs[0]), mapOf(pairs[1]), mapOf(pairs[2]) };
    auto const info = made.open();
    auto names = Names {};
    auto const nodeFor = [&](uint32_t place) {
        return names.typeNamed(info.units().front(), "Node<Value<Local>>", info.entryAt(place).value())
            .transform(&dwarf::Entry::offset);
    };
    CHECK(nodeFor(maps[0]) == nodes[0]);
    CHECK(nodeFor(maps[1]) == nodes[1]);
    CHECK_FALSE(nodeFor(maps[2]).has_value());
}

TEST_CASE("Names.instancesOfATemplate", "[symbols]")
{
    auto made = Description {};
    auto const space = made.begin(Tag::Namespace, { named("app") });
    static_cast<void>(space);
    made.add(Tag::StructureType, { named("Box<int>"), number(At::ByteSize, 4) });
    made.add(Tag::StructureType, { named("Box<char>"), flag(At::Declaration) });
    made.add(Tag::StructureType, { named("Boxes<int>"), number(At::ByteSize, 4) });
    made.end();
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    CHECK(names.instancesOf(unit, "app::Box") == Texts { "app::Box<int>", "app::Box<char>" });
    CHECK(names.instancesOf(unit, "app::Box").size() == 2);
    CHECK(names.instancesOf(unit, "app::Bo").empty());
}

TEST_CASE("Names.typesAreLookedUpOnce", "[symbols]")
{
    auto made = Description {};
    for (auto const index: std::views::iota(0, 500))
        made.add(Tag::StructureType, { named(std::format("Node<{}>", index)), number(At::ByteSize, 1) });
    made.unit();
    made.add(Tag::StructureType, { named("Elsewhere"), number(At::ByteSize, 1) });
    auto const info = made.open();
    auto names = Names {};
    auto const& first = info.units()[0];
    auto const& second = info.units()[1];
    auto const bytes = [&] {
        return info.counters()[dwarf::SectionId::Info];
    };
    auto const found = names.typeNamed(first, "Node<499>");
    REQUIRE(found.has_value());
    CHECK_FALSE(names.typeNamed(first, "Elsewhere").has_value());
    // The second time neither what was found nor that there is none is looked for.
    auto const before = bytes();
    for ([[maybe_unused]] auto const step: std::views::iota(0, 100))
    {
        CHECK(names.typeNamed(first, "Node<499>").transform(&dwarf::Entry::offset) == found->offset());
        CHECK_FALSE(names.typeNamed(first, "Elsewhere").has_value());
    }
    CHECK(bytes() - before < 2000);
    // Each unit has its own types.
    CHECK(names.typeNamed(second, "Elsewhere").has_value());
    CHECK_FALSE(names.typeNamed(second, "Node<499>").has_value());
    auto const kept = names.keptBytes();
    names.trim(0);
    CHECK(kept > 0);
    CHECK(names.keptBytes() == 0);
    // Without room there is no index, and with it one again.
    CHECK_FALSE(names.typeNamed(first, "Node<499>").has_value());
    names.trim(kept);
    CHECK(names.typeNamed(first, "Node<499>").has_value());

    // However many names are asked for, they stay within what may be kept.
    auto small = Names { { .keptBytes = 20'000 } };
    auto most = uint64_t { 0 };
    for (auto const index: std::views::iota(0, 1000))
    {
        CHECK_FALSE(small.typeNamed(second, std::format("Missing{}", index)).has_value());
        most = std::max(most, small.keptBytes());
    }
    // What was found is forgotten at once when there is no more room, so the last count can be any.
    CHECK(most > 10'000);
    CHECK(most <= 20'000);
    // Indexes, names and look-ups together keep no more than they were last trimmed to.
    small.trim(10'000);
    for (auto const index: std::views::iota(1000, 2000))
        CHECK_FALSE(small.typeNamed(second, std::format("Missing{}", index)).has_value());
    CHECK(small.keptBytes() <= 10'000);
}

TEST_CASE("Names.unusualTypes", "[symbols]")
{
    auto made = Description {};
    auto const integer = made.integer();
    auto const point = made.add(Tag::StructureType, { named("Point"), number(At::ByteSize, 8) });
    auto const toArray = made.add(Tag::PtrToMemberType,
                                  { ofType(made.array(integer, { 3 })), refers(At::ContainingType, point) });
    // A member function whose object is of no type.
    auto const anything = made.add(Tag::PointerType, {});
    auto const method = made.begin(Tag::SubroutineType, {});
    made.add(Tag::FormalParameter, { ofType(anything), flag(At::Artificial) });
    made.end();
    auto const toMethod =
        made.add(Tag::PtrToMemberType, { ofType(method), refers(At::ContainingType, point) });
    auto const nothing = made.add(Tag::Typedef, { named("Nothing") });
    auto const nameless = made.add(Tag::Variable, { ofType(integer) });
    for (auto const letter: { 'a', 'b', 'c' })
        made.begin(Tag::Namespace, { named(std::string(9'000, letter)) });
    auto const deep = made.add(Tag::StructureType, { named("Deep"), number(At::ByteSize, 1) });
    auto const info = made.open();

    CHECK(typeName(info, toArray) == "int (Point::*)[3]");
    CHECK(typeName(info, toMethod) == "void (Point::*)()");
    auto names = Names {};
    CHECK(names.variableName(info.entryAt(nameless).value()).empty());
    CHECK(names.typeNamed(info.units().front(), "Nothing").transform(&dwarf::Entry::offset) == nothing);
    // A name of more than 16 KiB loses what it is in, from the outside.
    auto const longest = typeName(info, deep);
    CHECK(longest.starts_with("...::b"));
    CHECK(longest.ends_with("c::Deep"));
}

TEST_CASE("Names.aNodeOfATypeWithTooManyParts", "[symbols]")
{
    // Which of two types of one name is meant is told by the user's own arguments. Of a type with more
    // entries than are looked at that is not known: then none is taken, for it may be the wrong one.
    auto made = Description {};
    auto const integer = made.integer();
    auto const list = [&](std::string_view name, uint32_t functions) {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 4) });
        made.add(Tag::TemplateTypeParameter, { named("T"), ofType(integer) });
        auto const function = made.add(Tag::Subprogram, {});
        auto& section = made.builder().section(dwarf::SectionId::Info);
        auto const code = std::vector<std::byte> { section.view().begin() + function, section.view().end() };
        for ([[maybe_unused]] auto const each: std::views::iota(0U, functions))
            for (auto const byte: code)
                section.u8(std::to_integer<uint8_t>(byte));
        made.end();
        return type;
    };
    auto const small = list("Small<int>", 10);
    auto const large = list("Large<int>", 70'000);
    auto const node = made.begin(Tag::StructureType, { named("Node<int>"), number(At::ByteSize, 4) });
    made.add(Tag::TemplateTypeParameter, { named("T"), ofType(integer) });
    made.end();
    auto const info = made.open();
    auto names = Names {};
    auto const& unit = info.units().front();
    CHECK(names.typeNamed(unit, "Node<int>", info.entryAt(small).value()).transform(&dwarf::Entry::offset)
          == node);
    CHECK_FALSE(names.typeNamed(unit, "Node<int>", info.entryAt(large).value()).has_value());
    // The same of the type looked for: only one who does not ask what it is made of finds it.
    CHECK_FALSE(names.typeNamed(unit, "Large<int>", info.entryAt(small).value()).has_value());
    CHECK(names.typeNamed(unit, "Large<int>").transform(&dwarf::Entry::offset) == large);
}
