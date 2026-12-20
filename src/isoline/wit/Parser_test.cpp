// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/wit/Ast.hpp>
#include <isoline/wit/Parser.hpp>
#include <isoline/wit/Version.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace ast = isoline::wit::ast;
using isoline::wit::GateKind;
using isoline::wit::parseDocument;
using isoline::wit::Version;
using isoline::wit::WitErrorCode;
using isoline::wit::WitLimits;

namespace
{

/// The vendored WIT's directory.
constexpr auto VendoredWit = std::string_view { ISOLINE_SOURCE_DIR "/wit/wasi/0.3.2/" };

/// One vendored file and how many functions it declares: freestanding ones, methods, static functions
/// and constructors, in interfaces and worlds alike.
struct VendoredFileRow
{
    std::string_view path; ///< The file, under VendoredWit.
    std::size_t functions; ///< Its functions.
};

/// Every vendored file, counted by hand from the pinned WIT (130 functions in all).
constexpr auto VendoredFileRows = std::to_array<VendoredFileRow>({
    { "cli/command.wit", 0 },
    { "cli/environment.wit", 3 },
    { "cli/exit.wit", 2 },
    { "cli/imports.wit", 0 },
    { "cli/run.wit", 1 },
    { "cli/stdio.wit", 3 },
    { "cli/terminal.wit", 3 },
    { "clocks/monotonic-clock.wit", 4 },
    { "clocks/system-clock.wit", 2 },
    { "clocks/timezone.wit", 3 },
    { "clocks/types.wit", 0 },
    { "clocks/world.wit", 0 },
    { "filesystem/preopens.wit", 1 },
    { "filesystem/types.wit", 25 },
    { "filesystem/world.wit", 0 },
    { "http/types.wit", 35 },
    { "http/worlds.wit", 2 },
    { "random/insecure-seed.wit", 1 },
    { "random/insecure.wit", 2 },
    { "random/random.wit", 2 },
    { "random/world.wit", 0 },
    { "sockets/ip-name-lookup.wit", 1 },
    { "sockets/types.wit", 40 },
    { "sockets/world.wit", 0 },
});

std::string readFile(std::string_view path)
{
    auto stream = std::ifstream { std::string { path }, std::ios::binary };
    REQUIRE(stream.good());
    auto buffer = std::ostringstream {};
    buffer << stream.rdbuf();
    return std::move(buffer).str();
}

/// The functions a document declares, wherever they are.
std::size_t functionsOf(ast::Document const& document)
{
    auto count = std::size_t { 0 };
    auto const countInterface = [&count](ast::Interface const& interface) {
        count += interface.functions.size();
        for (auto const& type: interface.types)
            count += type.functions.size();
    };
    auto const countItems = [&](ast::PackageItems const& items) {
        for (auto const& interface: items.interfaces)
            countInterface(interface);
        for (auto const& world: items.worlds)
            for (auto const& item: world.items)
            {
                if (item.function)
                    ++count;
                if (item.inlineInterface)
                    countInterface(*item.inlineInterface);
                if (item.type)
                    count += item.type->functions.size();
            }
    };
    countItems(document.items);
    for (auto const& nested: document.nestedPackages)
        countItems(nested.items);
    return count;
}

ast::Document parseOk(std::string_view source)
{
    auto document = parseDocument("test.wit", source, WitLimits {});
    if (!document)
        FAIL(isoline::wit::describe(document.error()));
    return std::move(*document);
}

WitErrorCode parseError(std::string_view source, WitLimits const& limits = {})
{
    auto const document = parseDocument("test.wit", source, limits);
    REQUIRE_FALSE(document.has_value());
    return document.error().code;
}

/// A type alias whose type is @p depth lists around a `u8`.
std::string nestedLists(std::size_t depth)
{
    auto source = std::string { "interface i { type t = " };
    for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 0 }, depth))
        source += "list<";
    source += "u8";
    source.append(depth, '>');
    source += "; }";
    return source;
}

Version version(std::string_view text)
{
    auto parsed = isoline::wit::parseVersion(text);
    REQUIRE(parsed.has_value());
    return std::move(*parsed);
}

} // namespace

TEST_CASE("Parser.everyVendoredFileParses")
{
    auto total = std::size_t { 0 };
    for (auto const& row: VendoredFileRows)
    {
        INFO(row.path);
        auto const path = std::string { VendoredWit } + std::string { row.path };
        auto const source = readFile(path);
        auto const document = parseDocument(row.path, source, WitLimits {});
        if (!document)
            FAIL(isoline::wit::describe(document.error()));
        // Some files of a package leave the declaration to another (cli's and sockets' do).
        if (document->package)
        {
            CHECK(document->package->packageNamespace == "wasi");
            CHECK(document->package->version == version("0.3.2"));
        }
        CHECK(functionsOf(*document) == row.functions);
        total += functionsOf(*document);
    }
    CHECK(total == 130);
}

TEST_CASE("Parser.gatesRecorded")
{
    auto const source = readFile(std::string { VendoredWit } + "clocks/timezone.wit");
    auto const document = parseDocument("clocks/timezone.wit", source, WitLimits {});
    REQUIRE(document.has_value());
    REQUIRE(document->items.interfaces.size() == 1);
    auto const& timezone = document->items.interfaces.front();
    CHECK(timezone.name == "timezone");
    CHECK(timezone.gate.kind == GateKind::Unstable);
    CHECK(timezone.gate.feature == "clocks-timezone");
    // At the pin, timezone's functions are gated as their interface is, not `@since`.
    REQUIRE(timezone.functions.size() == 3);
    for (auto const& function: timezone.functions)
    {
        CHECK(function.gate.kind == GateKind::Unstable);
        CHECK(function.gate.feature == "clocks-timezone");
    }
    REQUIRE(timezone.uses.size() == 1);
    CHECK(timezone.uses.front().gate.kind == GateKind::Unstable);

    auto const monotonic = readFile(std::string { VendoredWit } + "clocks/monotonic-clock.wit");
    auto const clock = parseDocument("clocks/monotonic-clock.wit", monotonic, WitLimits {});
    REQUIRE(clock.has_value());
    for (auto const& function: clock->items.interfaces.front().functions)
    {
        CHECK(function.gate.kind == GateKind::Since);
        CHECK(function.gate.since == version("0.3.0"));
    }

    auto const gated = parseOk("@since(version = 1.0.0) @deprecated(version = 2.0.0) interface i { "
                               "f: func(); @unstable(feature = x) g: func(); }");
    auto const& interface = gated.items.interfaces.front();
    CHECK(interface.gate.kind == GateKind::Since);
    CHECK(interface.gate.since == version("1.0.0"));
    CHECK(interface.gate.deprecated == version("2.0.0"));
    CHECK(interface.functions[0].gate.kind == GateKind::None);
    CHECK(interface.functions[1].gate.kind == GateKind::Unstable);

    CHECK(parseError("@since(version = 1.0.0) @unstable(feature = x) interface i {}")
          == WitErrorCode::InvalidGate);
    CHECK(parseError("@since(version = 1.0.0) @since(version = 1.0.0) interface i {}")
          == WitErrorCode::InvalidGate);
    CHECK(parseError("@deprecated(version = 1.0.0) interface i {}") == WitErrorCode::InvalidGate);
    CHECK(parseError("@stable(version = 1.0.0) interface i {}") == WitErrorCode::InvalidGate);
    CHECK(parseError("@since(feature = x) interface i {}") == WitErrorCode::UnexpectedToken);
}

TEST_CASE("Parser.prereleaseVersions")
{
    auto const document = parseOk("package a:b@0.3.0-rc-2025-09-16;\n"
                                  "@since(version = 0.3.0-rc-2025-09-16) interface i {"
                                  " use c:d/e@1.0.0.{x}; }");
    REQUIRE(document.package.has_value());
    CHECK(document.package->version == version("0.3.0-rc-2025-09-16"));
    auto const& interface = document.items.interfaces.front();
    CHECK(interface.gate.since == version("0.3.0-rc-2025-09-16"));
    REQUIRE(interface.uses.size() == 1);
    auto const& use = interface.uses.front();
    REQUIRE(use.path.package.has_value());
    CHECK(use.path.package->packageNamespace == "c");
    CHECK(use.path.package->name == "d");
    CHECK(use.path.package->version == version("1.0.0"));
    CHECK(use.path.name == "e");
    REQUIRE(use.names.size() == 1);
    CHECK(use.names.front().name == "x");

    CHECK(parseError("package a:b@1..0;") == WitErrorCode::InvalidVersion);
    CHECK(parseError("package a:b@;") == WitErrorCode::InvalidVersion);
    CHECK(parseError("@since(version = 01.0.0) interface i {}") == WitErrorCode::InvalidVersion);
}

TEST_CASE("Parser.resourceFunctionKinds")
{
    auto const document =
        parseOk("interface i { resource r { constructor(); m: func(); s: static async func(); "
                "c2: async func(x: u32,) -> string; } resource q; }");
    auto const& types = document.items.interfaces.front().types;
    REQUIRE(types.size() == 2);
    CHECK(types[0].kind == ast::TypeDefinitionKind::Resource);
    auto const& functions = types[0].functions;
    REQUIRE(functions.size() == 4);
    CHECK(functions[0].kind == ast::FunctionKind::Constructor);
    CHECK(functions[1].kind == ast::FunctionKind::Method);
    CHECK(functions[1].asyncness == ast::Asyncness::Sync);
    CHECK(functions[2].kind == ast::FunctionKind::Static);
    CHECK(functions[2].asyncness == ast::Asyncness::Async);
    CHECK(functions[3].kind == ast::FunctionKind::Method);
    CHECK(functions[3].asyncness == ast::Asyncness::Async);
    REQUIRE(functions[3].params.size() == 1);
    CHECK(functions[3].params[0].name == "x");
    CHECK(functions[3].result.has_value());
    CHECK(types[1].functions.empty());

    auto const withResult =
        parseOk("interface i { resource r { constructor(a: u8) -> result<r, string>; } }");
    CHECK(withResult.items.interfaces.front().types.front().functions.front().result.has_value());
}

TEST_CASE("Parser.typeDefinitions")
{
    auto const document = parseOk("interface i {\n"
                                  "  /// A record.\n"
                                  "  record point { x: s32, y: s32, }\n"
                                  "  variant v { none, some(u8), %enum(string) }\n"
                                  "  enum e { a, b }\n"
                                  "  flags f { read, write, }\n"
                                  "  type t = tuple<u8, string,>;\n"
                                  "  type r = result<_, e>;\n"
                                  "  type o = result<u8>;\n"
                                  "  type b = result;\n"
                                  "  type s = stream;\n"
                                  "  type fs = future<list<u8, 4>>;\n"
                                  "  type m = map<string, u32>;\n"
                                  "  type c = error-context;\n"
                                  "  type h = borrow<res>;\n"
                                  "}");
    auto const& types = document.items.interfaces.front().types;
    REQUIRE(types.size() == 13);
    CHECK(types[0].kind == ast::TypeDefinitionKind::Record);
    CHECK(types[0].docs == " A record.");
    REQUIRE(types[0].fields.size() == 2);
    CHECK(types[0].fields[1].name == "y");
    CHECK(types[1].kind == ast::TypeDefinitionKind::Variant);
    REQUIRE(types[1].cases.size() == 3);
    CHECK_FALSE(types[1].cases[0].type.has_value());
    CHECK(types[1].cases[1].type.has_value());
    CHECK(types[1].cases[2].name == "enum");
    CHECK(types[2].kind == ast::TypeDefinitionKind::Enum);
    CHECK(types[2].cases.size() == 2);
    CHECK(types[3].kind == ast::TypeDefinitionKind::Flags);
    CHECK(types[3].cases.size() == 2);

    auto const& expressions = document.typeExpressions;
    auto const targetOf = [&](std::size_t index) -> ast::TypeExpression const& {
        REQUIRE(types[index].target.has_value());
        return expressions.at(*types[index].target);
    };
    CHECK(targetOf(4).kind == ast::TypeExpressionKind::Tuple);
    CHECK(targetOf(4).children.size() == 2);
    CHECK(targetOf(5).resultShape == ast::ResultShape::ErrorOnly);
    CHECK(targetOf(5).children.size() == 1);
    CHECK(targetOf(6).resultShape == ast::ResultShape::OkOnly);
    CHECK(targetOf(7).resultShape == ast::ResultShape::Empty);
    CHECK(targetOf(7).children.empty());
    CHECK(targetOf(8).kind == ast::TypeExpressionKind::Stream);
    CHECK(targetOf(8).children.empty());
    REQUIRE(targetOf(9).children.size() == 1);
    auto const& list = expressions.at(targetOf(9).children.front());
    CHECK(list.kind == ast::TypeExpressionKind::List);
    CHECK(list.fixedLength == 4U);
    CHECK(targetOf(10).kind == ast::TypeExpressionKind::Map);
    CHECK(targetOf(10).children.size() == 2);
    CHECK(targetOf(11).kind == ast::TypeExpressionKind::ErrorContext);
    CHECK(targetOf(12).kind == ast::TypeExpressionKind::Borrow);
    CHECK(targetOf(12).name == "res");

    CHECK(parseError("interface i { type t = list<u8, 0>; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { type t = list<u8, 4294967296>; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { type t = option<u8; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { type t = map<u8>; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { type t = tuple<>; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { type t = own; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { record r { a: u8 b: u8 } }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { f: func() }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("interface i { f: func(); ") == WitErrorCode::UnexpectedToken);
}

TEST_CASE("Parser.worldItems")
{
    auto const document = parseOk("world w {\n"
                                  "  use a.{t};\n"
                                  "  type x = u32;\n"
                                  "  import name: func();\n"
                                  "  import n: a:b/i;\n"
                                  "  import p: local;\n"
                                  "  export e: interface { f: func(); }\n"
                                  "  import a:b/c@1.2.3;\n"
                                  "  export run;\n"
                                  "  export g: async func() -> u8;\n"
                                  "  include other;\n"
                                  "}");
    REQUIRE(document.items.worlds.size() == 1);
    auto const& items = document.items.worlds.front().items;
    auto const kinds = std::vector<ast::WorldItemKind> {
        ast::WorldItemKind::Use,
        ast::WorldItemKind::Type,
        ast::WorldItemKind::ImportNamedFunction,
        ast::WorldItemKind::ImportNamedPath,
        ast::WorldItemKind::ImportNamedPath,
        ast::WorldItemKind::ExportNamedInterface,
        ast::WorldItemKind::ImportPath,
        ast::WorldItemKind::ExportPath,
        ast::WorldItemKind::ExportNamedFunction,
        ast::WorldItemKind::Include,
    };
    REQUIRE(items.size() == kinds.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, kinds.size()))
        CHECK(items[index].kind == kinds[index]);
    CHECK(items[1].name == "x");
    CHECK(items[2].name == "name");
    CHECK(items[3].name == "n");
    REQUIRE(items[3].path.has_value());
    REQUIRE(items[3].path->package.has_value());
    CHECK(items[3].path->package->name == "b");
    CHECK(items[3].path->name == "i");
    CHECK(items[4].path->name == "local");
    CHECK_FALSE(items[4].path->package.has_value());
    REQUIRE(items[5].inlineInterface.has_value());
    CHECK(items[5].inlineInterface->functions.size() == 1);
    REQUIRE(items[6].path.has_value());
    CHECK(items[6].path->package->version == version("1.2.3"));
    CHECK(items[7].path->name == "run");
    REQUIRE(items[8].function.has_value());
    CHECK(items[8].function->asyncness == ast::Asyncness::Async);

    CHECK(parseError("world w { import; }") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("world w { func(); }") == WitErrorCode::UnexpectedToken);
}

TEST_CASE("Parser.deepTypeIsFlat")
{
    // 100 levels is P11's deepest type; the 101st is refused before it is built.
    auto const deep = parseOk(nestedLists(100));
    CHECK(deep.typeExpressions.size() == 101);
    CHECK(parseError(nestedLists(101)) == WitErrorCode::NestingTooDeep);
    // A million levels is refused at the 101st, after reading 101 tokens of it.
    CHECK(parseError(nestedLists(1'000'000)) == WitErrorCode::NestingTooDeep);
    // With the cap raised, 200 000 levels parse on the test thread's stack: the parser does not recurse
    // per level, so this is no deeper on the native stack than one level, and the tree is linear in them.
    auto const raised = WitLimits { .maxSourceBytes = std::size_t { 16 } << 20U,
                                    .maxFiles = 1,
                                    .maxPackages = 1,
                                    .maxIdentifierBytes = 1'024,
                                    .maxTypeNesting = 1'000'000,
                                    .maxItems = 1'000'000 };
    auto const source = nestedLists(200'000);
    auto const flat = parseDocument("deep.wit", source, raised);
    REQUIRE(flat.has_value());
    CHECK(flat->typeExpressions.size() == 200'001);
}

TEST_CASE("Parser.itemsAreCapped")
{
    auto const limits = WitLimits { .maxSourceBytes = std::size_t { 16 } << 20U,
                                    .maxFiles = 1,
                                    .maxPackages = 1,
                                    .maxIdentifierBytes = 1'024,
                                    .maxTypeNesting = 100,
                                    .maxItems = 10 };
    auto source = std::string { "interface i {" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
        source += " f: func();";
    source += " }";
    CHECK(parseError(source, limits) == WitErrorCode::TooManyItems);
}

TEST_CASE("Parser.nestedPackages")
{
    auto const document =
        parseOk("package a:b; package c:d@1.0.0 { interface i {} world w {} } interface j {}");
    REQUIRE(document.package.has_value());
    CHECK(document.package->name == "b");
    REQUIRE(document.nestedPackages.size() == 1);
    auto const& nested = document.nestedPackages.front();
    CHECK(nested.name.packageNamespace == "c");
    CHECK(nested.name.version == version("1.0.0"));
    CHECK(nested.items.interfaces.size() == 1);
    CHECK(nested.items.worlds.size() == 1);
    CHECK(document.items.interfaces.size() == 1);

    CHECK(parseError("interface j {} package a:b;") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("package a:b; package c:d;") == WitErrorCode::UnexpectedToken);
    CHECK(parseError("package a;") == WitErrorCode::UnexpectedToken);
}

TEST_CASE("Parser.topLevelUse")
{
    auto const document = parseOk("use a:b/c@1.0.0 as d; use e:f/g;");
    REQUIRE(document.items.topLevelUses.size() == 2);
    CHECK(document.items.topLevelUses[0].as == "d");
    CHECK(document.items.topLevelUses[0].path.name == "c");
    CHECK_FALSE(document.items.topLevelUses[1].as.has_value());
}

TEST_CASE("Parser.includeWith")
{
    auto const document = parseOk("world w { include x with { a as b, c as d, } include y; }");
    auto const& items = document.items.worlds.front().items;
    REQUIRE(items.size() == 2);
    CHECK(items[0].kind == ast::WorldItemKind::Include);
    REQUIRE(items[0].includeRenames.size() == 2);
    CHECK(items[0].includeRenames[0].from == "a");
    CHECK(items[0].includeRenames[0].to == "b");
    CHECK(items[0].includeRenames[1].from == "c");
    CHECK(items[1].includeRenames.empty());
    CHECK(parseError("world w { include x with { a b } }") == WitErrorCode::UnexpectedToken);
}

TEST_CASE("Parser.errorsArePositioned")
{
    auto const document = parseDocument("pos.wit", "interface i {\n  f: func(a u8);\n}", WitLimits {});
    REQUIRE_FALSE(document.has_value());
    CHECK(document.error().code == WitErrorCode::UnexpectedToken);
    CHECK(document.error().file == "pos.wit");
    CHECK(document.error().position.line == 2);
    CHECK(document.error().position.column == 13);
}

TEST_CASE("Parser.everyItemCountedAgainstTheCap")
{
    // A document with an item of every kind the parser counts: under every cap below its count, the parse
    // stops with TooManyItems at the item that crossed it, whichever kind that is.
    constexpr auto Source = std::string_view { "package a:b;\n"
                                               "use a:b/j as k;\n"
                                               "interface i {\n"
                                               "  use j.{t as u};\n"
                                               "  record r { x: u32 }\n"
                                               "  variant v { c(u32) }\n"
                                               "  enum e { k }\n"
                                               "  flags f { g }\n"
                                               "  type a = list<u32>;\n"
                                               "  resource res { constructor(p: u32); m: func(); }\n"
                                               "  h: func(p: u32) -> u32;\n"
                                               "}\n"
                                               "interface j { type t = u32; }\n"
                                               "world w {\n"
                                               "  use j.{t};\n"
                                               "  import n: func();\n"
                                               "  import j;\n"
                                               "  include v with { n as n2 }\n"
                                               "}\n"
                                               "world v { import n: func(); }\n" };
    auto items = uint32_t { 0 };
    while (true)
    {
        auto limits = WitLimits {};
        limits.maxItems = items;
        auto const document = parseDocument("test.wit", Source, limits);
        if (document)
            break;
        INFO(isoline::wit::describe(document.error()));
        REQUIRE(document.error().code == WitErrorCode::TooManyItems);
        ++items;
    }
    // Every kind above is one item at least.
    CHECK(items > 20);
}
