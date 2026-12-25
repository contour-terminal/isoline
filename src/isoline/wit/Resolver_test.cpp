// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/wit/Parser.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>
#include <isoline/wit/testing/WitSources.hpp>

using isoline::wit::Direction;
using isoline::wit::GateConfig;
using isoline::wit::GateKind;
using isoline::wit::InterfaceId;
using isoline::wit::PackageSource;
using isoline::wit::PlainName;
using isoline::wit::Resolve;
using isoline::wit::resolve;
using isoline::wit::TypeKind;
using isoline::wit::WitErrorCode;
using isoline::wit::WitLimits;
using isoline::wit::WorldId;
using isoline::wit::testing::HostWorld;
using isoline::wit::testing::packageOf;
using isoline::wit::testing::vendoredWasi;

namespace
{

Resolve resolveOk(std::vector<PackageSource> const& packages, GateConfig const& gates = {})
{
    auto resolved = resolve(packages, gates, WitLimits {});
    if (!resolved)
        FAIL(isoline::wit::describe(resolved.error()));
    return std::move(*resolved);
}

isoline::wit::WitError resolveError(std::vector<PackageSource> const& packages, GateConfig const& gates = {})
{
    auto resolved = resolve(packages, gates, WitLimits {});
    REQUIRE_FALSE(resolved.has_value());
    return resolved.error();
}

/// The names of a world's entries in a direction: plain names, and interfaces by their names.
std::vector<std::string> entryNames(Resolve const& graph, WorldId world, Direction direction)
{
    auto names = std::vector<std::string> {};
    for (auto const& entry: graph.worldAt(world).entries)
    {
        if (entry.direction != direction)
            continue;
        if (auto const* plain = std::get_if<PlainName>(&entry.key))
            names.push_back(plain->name);
        else
            names.push_back(graph.interfaceAt(std::get<InterfaceId>(entry.key)).name);
    }
    return names;
}

} // namespace

TEST_CASE("Resolver.wasiWorldsResolve")
{
    auto const graph = resolveOk(vendoredWasi(ISOLINE_SOURCE_DIR, HostWorld::Included));
    for (auto const name: { "wasi:cli/command@0.3.2",
                            "wasi:cli/imports@0.3.2",
                            "wasi:http/service@0.3.2",
                            "wasi:http/middleware@0.3.2",
                            "isoline:host/wasi" })
    {
        INFO(name);
        CHECK(graph.findWorld(name).has_value());
    }
    CHECK_FALSE(graph.findWorld("wasi:cli/command@0.3.1").has_value());
    CHECK_FALSE(graph.findWorld("wasi:cli/nothing@0.3.2").has_value());
    auto const descriptor = graph.findInterface("wasi:filesystem/types@0.3.2");
    REQUIRE(descriptor.has_value());
    auto const& types = graph.interfaceAt(*descriptor).types;
    CHECK(std::ranges::any_of(types, [&](auto id) {
        return graph.typeAt(id).name == "descriptor" && graph.typeAt(id).kind == TypeKind::Resource;
    }));

    // middleware exports handler (through service) and imports it.
    auto const middleware = *graph.findWorld("wasi:http/middleware@0.3.2");
    auto const imports = entryNames(graph, middleware, Direction::Import);
    auto const exports = entryNames(graph, middleware, Direction::Export);
    CHECK(std::ranges::contains(imports, std::string_view { "handler" }));
    CHECK(std::ranges::contains(exports, std::string_view { "handler" }));
    // Elaborated: service imports client, whose `use types` imports wasi:http/types before it.
    auto const typesAt = std::ranges::find(imports, std::string_view { "types" });
    auto const clientAt = std::ranges::find(imports, std::string_view { "client" });
    REQUIRE(typesAt != imports.end());
    REQUIRE(clientAt != imports.end());
    CHECK(typesAt < clientAt);
}

TEST_CASE("Resolver.unstableDroppedUnlessEnabled")
{
    auto const packages = vendoredWasi(ISOLINE_SOURCE_DIR, HostWorld::Excluded);
    auto const byDefault = resolveOk(packages);
    auto const clocks = *byDefault.findWorld("wasi:clocks/imports@0.3.2");
    CHECK_FALSE(std::ranges::contains(entryNames(byDefault, clocks, Direction::Import),
                                      std::string_view { "timezone" }));
    CHECK_FALSE(byDefault.findInterface("wasi:clocks/timezone@0.3.2").has_value());

    auto const enabled = resolveOk(packages, GateConfig { .enabledFeatures = { "clocks-timezone" } });
    auto const clocksEnabled = *enabled.findWorld("wasi:clocks/imports@0.3.2");
    CHECK(std::ranges::contains(entryNames(enabled, clocksEnabled, Direction::Import),
                                std::string_view { "timezone" }));
}

TEST_CASE("Resolver.includedWorldWithGatedOutImport")
{
    auto const source = "package a:b;\n"
                        "@unstable(feature = f) interface u { g: func(); }\n"
                        "interface s { h: func(); }\n"
                        "world v { import s; @unstable(feature = f) import u; }\n"
                        "world w { include v; }\n";
    auto const graph = resolveOk({ packageOf("a.wit", source) });
    auto const world = *graph.findWorld("a:b/w");
    CHECK(entryNames(graph, world, Direction::Import) == std::vector<std::string> { "s" });
    auto const enabled = resolveOk({ packageOf("a.wit", source) }, GateConfig { .enabledFeatures = { "f" } });
    CHECK(entryNames(enabled, *enabled.findWorld("a:b/w"), Direction::Import)
          == std::vector<std::string> { "s", "u" });
}

TEST_CASE("Resolver.ungatedMemberInheritsGate")
{
    auto const graph =
        resolveOk({ packageOf("a.wit",
                              "package a:b;\n"
                              "@since(version = 0.3.0) interface i {\n"
                              "  @since(version = 0.3.0) resource fields { constructor(); get: func(); }\n"
                              "  f: func();\n"
                              "}\n") });
    auto const& interface = graph.interfaceAt(*graph.findInterface("a:b/i"));
    auto const& fields = graph.typeAt(interface.types.front());
    REQUIRE(fields.functions.size() == 2);
    for (auto const id: fields.functions)
    {
        CHECK(graph.functionAt(id).gate.kind == GateKind::Since);
        CHECK(graph.functionAt(id).gate.since == isoline::wit::parseVersion("0.3.0").value());
    }
    CHECK(graph.functionAt(interface.functions.front()).gate.kind == GateKind::Since);
}

TEST_CASE("Resolver.cyclicUseRefused")
{
    auto const error = resolveError({ packageOf("a.wit",
                                                "package x:y;\n"
                                                "interface a { use b.{t}; type s = u8; }\n"
                                                "interface b { use a.{s}; type t = u8; }\n") });
    CHECK(error.code == WitErrorCode::Cycle);
    CHECK(error.subject == "a -> b");
    CHECK(error.file == "a.wit");
    CHECK(error.position.line == 2);

    auto const containment =
        resolveError({ packageOf("a.wit",
                                 "package x:y;\n"
                                 "interface i { record a { b: b } record b { a: option<a> } }\n") });
    CHECK(containment.code == WitErrorCode::Cycle);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i { type a = list<a>; }") }).code
          == WitErrorCode::Cycle);
    // A handle does not contain its resource: a resource may name itself.
    resolveOk({ packageOf("a.wit", "package x:y; interface i { resource r { clone: func() -> r; } }") });
}

TEST_CASE("Resolver.unknownAndDuplicateNames")
{
    auto const unknown =
        resolveError({ packageOf("a.wit", "package x:y;\ninterface i {\n  f: func(a: nothing);\n}") });
    CHECK(unknown.code == WitErrorCode::UnknownName);
    CHECK(unknown.subject == "nothing");
    CHECK(unknown.position.line == 3);
    CHECK(unknown.position.column == 14);

    CHECK(resolveError({ packageOf("a.wit", "package x:y@1.0.0; interface i {}"),
                         packageOf("b.wit", "package x:y@1.0.0; interface j {}") })
              .code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i {} interface i {}") }).code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i { type t = u8; t: func(); }") }).code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i { record r { a: u8, a: u8 } }") }).code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i { use j.{t}; }") }).code
          == WitErrorCode::UnknownName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface j {} interface i { use j.{t}; }") }).code
          == WitErrorCode::UnknownName);
    CHECK(
        resolveError({ packageOf("a.wit", "package x:y; interface i { type t = u8; f: func(a: own<t>); }") })
            .code
        == WitErrorCode::TypeMismatch);
    CHECK(resolveError({ PackageSource { .files = { { .path = "a.wit", .text = "package x:y;" },
                                                    { .path = "b.wit", .text = "package x:z;" } } } })
              .code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "interface i {}") }).code == WitErrorCode::UnknownName);
}

TEST_CASE("Resolver.worldKeys")
{
    // An interface key de-duplicates through includes; written twice in one world, it is refused
    // (wit-parser's import-twice), as a plain name written twice is, ignoring case and hyphens (strongly
    // unique).
    auto const graph = resolveOk({ packageOf("a.wit",
                                             "package x:y; interface i {} world a { import i; } world b { "
                                             "import i; } world w { include a; include b; }") });
    CHECK(entryNames(graph, *graph.findWorld("x:y/w"), Direction::Import)
          == std::vector<std::string> { "i" });
    CHECK(resolveError({ packageOf("a.wit", "package x:y; interface i {} world w { import i; import i; }") })
              .code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError(
              { packageOf("a.wit", "package x:y; world w { import a-b: func(); import AB: func(); }") })
              .code
          == WitErrorCode::DuplicateName);
    CHECK(resolveError({ packageOf("a.wit", "package x:y; world w { import f: func(); import f: func(); }") })
              .code
          == WitErrorCode::DuplicateName);
    // A plain name and an interface of the same name are different keys.
    auto const both = resolveOk(
        { packageOf("a.wit", "package x:y; interface i {} world w { import i; import i: func(); }") });
    CHECK(entryNames(both, *both.findWorld("x:y/w"), Direction::Import)
          == std::vector<std::string> { "i", "i" });
}

TEST_CASE("Resolver.includeRenamesPlainNames")
{
    auto const graph = resolveOk({ packageOf("a.wit",
                                             "package x:y;\n"
                                             "world a { import f: func(); export e: func(); }\n"
                                             "world b { include a with { f as g } import f: func(); }\n") });
    auto const world = *graph.findWorld("x:y/b");
    CHECK(entryNames(graph, world, Direction::Import) == std::vector<std::string> { "g", "f" });
    CHECK(entryNames(graph, world, Direction::Export) == std::vector<std::string> { "e" });
    CHECK(
        resolveError(
            { packageOf("a.wit",
                        "package x:y; world a { import f: func(); } world b { include a with { h as g } }") })
            .code
        == WitErrorCode::UnknownName);
}

TEST_CASE("Resolver.interfaceRenameRefused")
{
    auto packages = vendoredWasi(ISOLINE_SOURCE_DIR, HostWorld::Excluded);
    packages.push_back(packageOf(
        "r.wit", "package r:s; world w { include wasi:cli/imports@0.3.2 with { stdin as input } }"));
    auto const error = resolveError(packages);
    CHECK(error.code == WitErrorCode::InvalidRename);
    CHECK(error.subject == "stdin");
}

TEST_CASE("Resolver.versionsMatchExactly")
{
    auto const supplied = packageOf("x.wit", "package x:y@1.2.0; interface i { type t = u8; }");
    auto const error =
        resolveError({ supplied, packageOf("a.wit", "package a:b; interface j { use x:y/i@1.0.0.{t}; }") });
    CHECK(error.code == WitErrorCode::UnknownName);
    CHECK(error.subject == "x:y@1.0.0/i");
    resolveOk({ supplied, packageOf("a.wit", "package a:b; interface j { use x:y/i@1.2.0.{t}; }") });
    // Without a version, a path names the unversioned package only (wit-parser 0.264's unversioned-dep), even
    // when a versioned one is the only package of that name.
    auto const unversioned =
        resolveError({ supplied, packageOf("a.wit", "package a:b; interface j { use x:y/i.{t}; }") });
    CHECK(unversioned.code == WitErrorCode::UnknownName);
    CHECK(unversioned.subject == "x:y/i");
    resolveOk({ packageOf("x.wit", "package x:y; interface i { type t = u8; }"),
                packageOf("a.wit", "package a:b; interface j { use x:y/i.{t}; }") });
}

namespace
{

/// An interface `i` of `count` type definitions, each built on the previous one by @p step, which forms the
/// definition of type `n` from the name of type `n - 1`; type 0 is @p first.
std::string chainOf(std::size_t count, std::string_view first, std::string (*step)(std::size_t, std::string))
{
    auto text = std::format("package a:b; interface i {{ {}", first);
    for (auto const n: std::views::iota(std::size_t { 1 }, count))
        text += step(n, std::format("t{}", n - 1));
    return text + " }";
}

std::string aliasStep(std::size_t n, std::string previous)
{
    return std::format(" type t{} = {};", n, previous);
}

std::string recordStep(std::size_t n, std::string previous)
{
    return std::format(" record t{} {{ x: {} }}", n, previous);
}

} // namespace

TEST_CASE("Resolver.typeNestingCountsNames")
{
    // wit-parser 0.264's MAX_TYPE_DEPTH, through named types and aliases: a type is one deeper than the
    // deepest type it names directly (a primitive is none deep), and one 100 deep is refused.
    resolveOk({ packageOf("a.wit", chainOf(99, "type t0 = u32;", aliasStep)) });
    auto const aliases = resolveError({ packageOf("a.wit", chainOf(100, "type t0 = u32;", aliasStep)) });
    CHECK(aliases.code == WitErrorCode::NestingTooDeep);
    CHECK(aliases.subject == "t99");

    resolveOk({ packageOf("a.wit", chainOf(99, "record t0 { x: u32 }", recordStep)) });
    auto const records =
        resolveError({ packageOf("a.wit", chainOf(100, "record t0 { x: u32 }", recordStep)) });
    CHECK(records.code == WitErrorCode::NestingTooDeep);
    CHECK(records.subject == "t99");

    // Written in any order: a type declared before the types it names counts once they are filled.
    auto reversed = chainOf(99, "type t0 = u32;", aliasStep);
    reversed.insert(reversed.find('{') + 1, " type t99 = t98;");
    CHECK(resolveError({ packageOf("a.wit", reversed) }).subject == "t99");
}

TEST_CASE("Resolver.typeNestingCountsAnonymousTypes")
{
    // An anonymous type is a type too: a list of a type 99 deep is 100 deep, in a function or a resource's
    // method as in a definition. A definition of an anonymous type is that type, not one more.
    auto const chain = chainOf(99, "type t0 = u32;", aliasStep);
    auto const with = [&chain](std::string_view tail) {
        return chain.substr(0, chain.size() - 1) + std::string { tail } + " }";
    };
    resolveOk({ packageOf("a.wit", with("type ok = option<t97>; record r { x: list<t96> }")) });
    auto const named = resolveError({ packageOf("a.wit", with("type deep = list<t98>;")) });
    CHECK(named.code == WitErrorCode::NestingTooDeep);
    CHECK(named.subject == "deep");
    for (auto const* tail: { "record r { x: list<t98> }",
                             "f: func(a: list<t98>);",
                             "f: func() -> result<t98>;",
                             "resource r { m: func(a: tuple<t98>); }" })
    {
        INFO(tail);
        CHECK(resolveError({ packageOf("a.wit", with(tail)) }).code == WitErrorCode::NestingTooDeep);
    }
}

TEST_CASE("Resolver.typeNestingCountsHandlesAndUses")
{
    // A handle is one deeper than its resource; a `use` brings a type in as an alias, one deeper again.
    auto const handles = chainOf(98, "resource t0;", [](std::size_t n, std::string previous) {
        return n == 1 ? std::format(" type t1 = own<{}>;", previous) : aliasStep(n, std::move(previous));
    });
    resolveOk({ packageOf("a.wit", handles) });
    auto const deeper = handles.substr(0, handles.size() - 1) + "type t98 = t97; type t99 = t98; }";
    CHECK(resolveError({ packageOf("a.wit", deeper) }).subject == "t99");

    resolveOk(
        { packageOf("a.wit", chainOf(98, "type t0 = u32;", aliasStep) + " interface j { use i.{t97}; }") });
    auto const used = resolveError(
        { packageOf("a.wit", chainOf(99, "type t0 = u32;", aliasStep) + " interface j { use i.{t98}; }") });
    CHECK(used.code == WitErrorCode::NestingTooDeep);
    CHECK(used.subject == "t98");
}

TEST_CASE("Resolver.fixedLengthListRefused")
{
    auto const error =
        resolveError({ packageOf("a.wit", "package x:y; interface i { type t = list<u8, 4>; }") });
    CHECK(error.code == WitErrorCode::UnsupportedFeature);
    CHECK(error.subject == "fixed-length lists");
}

TEST_CASE("Resolver.typesAreInterned")
{
    auto const graph = resolveOk({ packageOf(
        "a.wit",
        "package x:y; interface i {"
        " f: func(a: list<u8>) -> list<u8>; g: func(b: result<_, string>) -> result<_, string>; }") });
    auto const& interface = graph.interfaceAt(*graph.findInterface("x:y/i"));
    auto const& f = graph.functionAt(interface.functions[0]);
    auto const& g = graph.functionAt(interface.functions[1]);
    CHECK(f.params.front().second == *f.result);
    CHECK(g.params.front().second == *g.result);
    auto const& result = graph.typeAt(*g.result);
    CHECK(result.kind == TypeKind::Result);
    REQUIRE(result.payloads.size() == 2);
    CHECK_FALSE(result.payloads[0].has_value());
    CHECK(graph.typeAt(*result.payloads[1]).kind == TypeKind::String);
}

TEST_CASE("Resolver.limits")
{
    auto limits = WitLimits {};
    limits.maxFiles = 1;
    auto const two =
        std::vector<PackageSource> { packageOf("a.wit", "package a:b;"), packageOf("c.wit", "package c:d;") };
    auto const files = resolve(two, GateConfig {}, limits);
    REQUIRE_FALSE(files.has_value());
    CHECK(files.error().code == WitErrorCode::TooManyFiles);
    limits = WitLimits {};
    limits.maxPackages = 1;
    auto const packages = resolve(two, GateConfig {}, limits);
    REQUIRE_FALSE(packages.has_value());
    CHECK(packages.error().code == WitErrorCode::TooManyPackages);
}

TEST_CASE("Resolver.nestedPackagesCapped")
{
    // A file's nested package counts against the cap as a package of its own.
    auto limits = WitLimits {};
    limits.maxPackages = 1;
    auto const packages = std::vector { packageOf("a.wit", "package a:b; package c:d {}") };
    auto const nested = resolve(packages, GateConfig {}, limits);
    REQUIRE_FALSE(nested.has_value());
    CHECK(nested.error().code == WitErrorCode::TooManyPackages);
}

TEST_CASE("Resolver.gatedTopLevelUseDropped")
{
    // An `@unstable` top-level use of a disabled feature names nothing, so its alias does not exist.
    auto const source = "package x:y;\n@unstable(feature = f)\nuse x:y/i as j;\ninterface i {}\n";
    std::ignore = resolveOk({ packageOf("a.wit", source) });
    std::ignore = resolveOk({ packageOf("a.wit", source) }, GateConfig { .enabledFeatures = { "f" } });
}

TEST_CASE("Resolver.constructorResultMayOwnItsResource")
{
    std::ignore = resolveOk({ packageOf(
        "a.wit", "package x:y; interface i { resource r { constructor() -> result<own<r>, u8>; } }") });
    CHECK(resolveError(
              { packageOf("a.wit",
                          "package x:y; interface i { resource r { constructor() -> result<u8, u8>; } }") })
              .code
          == WitErrorCode::InvalidType);
}

TEST_CASE("Resolver.worldUseCollidesWithAnImport")
{
    CHECK(resolveError({ packageOf("a.wit",
                                   "package x:y; interface i { type t = u32; } "
                                   "world w { import t: func(); use i.{t}; }") })
              .code
          == WitErrorCode::DuplicateName);
}

TEST_CASE("Resolver.malformedQualifiedNamesFindNothing")
{
    auto const graph = resolveOk({ packageOf("a.wit", "package x:y; interface i {} world w {}") });
    CHECK(graph.findWorld("x:y/w").has_value());
    CHECK(graph.findInterface("x:y/i").has_value());
    for (auto const name: { "w", "x/y:w", "x:y/w@not-a-version" })
    {
        INFO(name);
        CHECK_FALSE(graph.findWorld(name).has_value());
        CHECK_FALSE(graph.findInterface(name).has_value());
    }
}

TEST_CASE("Resolver.requirementsSeeAliasesDeclaredLater")
{
    // WIT's types may be written in any order: a map key, or the resource of a handle, may name an alias
    // declared after its user, which is checked once every type of the scope is known.
    std::ignore = resolveOk(
        { packageOf("a.wit", "package x:y; interface i { type m = map<k, u32>; type k = string; }") });
    std::ignore = resolveOk(
        { packageOf("a.wit", "package x:y; interface i { type h = own<r2>; type r2 = r; resource r; }") });
    std::ignore = resolveOk({ packageOf(
        "a.wit",
        "package x:y; world w { type h = borrow<r2>; type r2 = r; resource r; import f: func(x: h); }") });
    // The requirements still hold, whichever order the types come in.
    auto const key = resolveError(
        { packageOf("a.wit", "package x:y; interface i { type m = map<k, u32>; type k = f32; }") });
    CHECK(key.code == WitErrorCode::InvalidType);
    CHECK(key.subject == "a map key of that type");
    auto const handle =
        resolveError({ packageOf("a.wit", "package x:y; interface i { type h = own<r2>; type r2 = u32; }") });
    CHECK(handle.code == WitErrorCode::TypeMismatch);
    CHECK(handle.subject == "r2 is not a resource");
}

TEST_CASE("Resolver.graphLimits")
{
    // The caps on the package graph as a whole, beside each file's own.
    auto const two =
        std::vector<PackageSource> { packageOf("a.wit", "package a:b; interface i { f: func(); }"),
                                     packageOf("c.wit", "package c:d; interface j { g: func(); }") };
    auto const first = std::string_view { "package a:b; interface i { f: func(); }" }.size();
    auto limits = WitLimits {};
    limits.maxGraphSourceBytes = first;
    auto const bytes = resolve(two, GateConfig {}, limits);
    REQUIRE_FALSE(bytes.has_value());
    CHECK(bytes.error().code == WitErrorCode::SourceTooLarge);
    CHECK(bytes.error().file == "c.wit");
    limits.maxGraphSourceBytes = 2 * first;
    CHECK(resolve(two, GateConfig {}, limits).has_value());

    // A cap of the first file's nodes leaves the second none.
    auto const parsed =
        isoline::wit::parseDocument("a.wit", "package a:b; interface i { f: func(); }", WitLimits {});
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->itemCount > 0);
    limits = WitLimits {};
    limits.maxGraphItems = parsed->itemCount;
    REQUIRE(resolve(std::vector { two.front() }, GateConfig {}, limits).has_value());
    auto const items = resolve(two, GateConfig {}, limits);
    REQUIRE_FALSE(items.has_value());
    CHECK(items.error().code == WitErrorCode::TooManyItems);
    CHECK(items.error().file == "c.wit");
}

TEST_CASE("Resolver.worldEntriesCapped")
{
    // A chain of worlds each including the one before holds quadratically many entries: the graph's cap on
    // them refuses it, and an `include` checks its entries by key, not one by one.
    auto source = std::string { "package x:y;\nworld w0 { import run0: func(); }\n" };
    for (auto const index: std::views::iota(1, 40))
        source +=
            std::format("world w{} {{ include w{}; import run{}: func(); }}\n", index, index - 1, index);
    auto const chain = std::vector { packageOf("a.wit", source) };
    // 1 + 2 + … + 40 = 820 entries.
    auto limits = WitLimits {};
    limits.maxWorldEntries = 820;
    auto const fits = resolve(chain, GateConfig {}, limits);
    if (!fits)
        FAIL(isoline::wit::describe(fits.error()));
    limits.maxWorldEntries = 819;
    auto const refused = resolve(chain, GateConfig {}, limits);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == WitErrorCode::TooManyWorldEntries);
}
