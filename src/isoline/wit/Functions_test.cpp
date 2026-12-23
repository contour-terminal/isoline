// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/wit/Functions.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitLimits.hpp>
#include <isoline/wit/testing/WitSources.hpp>

using isoline::wit::Direction;
using isoline::wit::functionsOf;
using isoline::wit::GateConfig;
using isoline::wit::Resolve;
using isoline::wit::WitLimits;
using isoline::wit::testing::HostWorld;
using isoline::wit::testing::vendoredWasi;

namespace
{

/// The first column of the P13 map (docs/design/wasi-0.3-map.md once
/// committed): every function of the pinned WIT, `@unstable` ones included,
/// sorted.
constexpr auto MapPaths = std::to_array<std::string_view>({
    "wasi:cli/environment#get-arguments",
    "wasi:cli/environment#get-environment",
    "wasi:cli/environment#get-initial-cwd",
    "wasi:cli/exit#exit",
    "wasi:cli/exit#exit-with-code",
    "wasi:cli/run#run",
    "wasi:cli/stderr#write-via-stream",
    "wasi:cli/stdin#read-via-stream",
    "wasi:cli/stdout#write-via-stream",
    "wasi:cli/terminal-stderr#get-terminal-stderr",
    "wasi:cli/terminal-stdin#get-terminal-stdin",
    "wasi:cli/terminal-stdout#get-terminal-stdout",
    "wasi:clocks/monotonic-clock#get-resolution",
    "wasi:clocks/monotonic-clock#now",
    "wasi:clocks/monotonic-clock#wait-for",
    "wasi:clocks/monotonic-clock#wait-until",
    "wasi:clocks/system-clock#get-resolution",
    "wasi:clocks/system-clock#now",
    "wasi:clocks/timezone#iana-id",
    "wasi:clocks/timezone#to-debug-string",
    "wasi:clocks/timezone#utc-offset",
    "wasi:filesystem/preopens#get-directories",
    "wasi:filesystem/types#descriptor.advise",
    "wasi:filesystem/types#descriptor.append-via-stream",
    "wasi:filesystem/types#descriptor.create-directory-at",
    "wasi:filesystem/types#descriptor.get-flags",
    "wasi:filesystem/types#descriptor.get-type",
    "wasi:filesystem/types#descriptor.is-same-object",
    "wasi:filesystem/types#descriptor.link-at",
    "wasi:filesystem/types#descriptor.metadata-hash",
    "wasi:filesystem/types#descriptor.metadata-hash-at",
    "wasi:filesystem/types#descriptor.open-at",
    "wasi:filesystem/types#descriptor.read-directory",
    "wasi:filesystem/types#descriptor.readlink-at",
    "wasi:filesystem/types#descriptor.read-via-stream",
    "wasi:filesystem/types#descriptor.remove-directory-at",
    "wasi:filesystem/types#descriptor.rename-at",
    "wasi:filesystem/types#descriptor.set-size",
    "wasi:filesystem/types#descriptor.set-times",
    "wasi:filesystem/types#descriptor.set-times-at",
    "wasi:filesystem/types#descriptor.stat",
    "wasi:filesystem/types#descriptor.stat-at",
    "wasi:filesystem/types#descriptor.symlink-at",
    "wasi:filesystem/types#descriptor.sync",
    "wasi:filesystem/types#descriptor.sync-data",
    "wasi:filesystem/types#descriptor.unlink-file-at",
    "wasi:filesystem/types#descriptor.write-via-stream",
    "wasi:http/client#send",
    "wasi:http/handler#handle",
    "wasi:http/types#fields.append",
    "wasi:http/types#fields.clone",
    "wasi:http/types#fields.constructor",
    "wasi:http/types#fields.copy-all",
    "wasi:http/types#fields.delete",
    "wasi:http/types#fields.from-list",
    "wasi:http/types#fields.get",
    "wasi:http/types#fields.get-and-delete",
    "wasi:http/types#fields.has",
    "wasi:http/types#fields.set",
    "wasi:http/types#request.consume-body",
    "wasi:http/types#request.get-authority",
    "wasi:http/types#request.get-headers",
    "wasi:http/types#request.get-method",
    "wasi:http/types#request.get-options",
    "wasi:http/types#request.get-path-with-query",
    "wasi:http/types#request.get-scheme",
    "wasi:http/types#request.new",
    "wasi:http/types#request-options.clone",
    "wasi:http/types#request-options.constructor",
    "wasi:http/types#request-options.get-between-bytes-timeout",
    "wasi:http/types#request-options.get-connect-timeout",
    "wasi:http/types#request-options.get-first-byte-timeout",
    "wasi:http/types#request-options.set-between-bytes-timeout",
    "wasi:http/types#request-options.set-connect-timeout",
    "wasi:http/types#request-options.set-first-byte-timeout",
    "wasi:http/types#request.set-authority",
    "wasi:http/types#request.set-method",
    "wasi:http/types#request.set-path-with-query",
    "wasi:http/types#request.set-scheme",
    "wasi:http/types#response.consume-body",
    "wasi:http/types#response.get-headers",
    "wasi:http/types#response.get-status-code",
    "wasi:http/types#response.new",
    "wasi:http/types#response.set-status-code",
    "wasi:random/insecure#get-insecure-random-bytes",
    "wasi:random/insecure#get-insecure-random-u64",
    "wasi:random/insecure-seed#get-insecure-seed",
    "wasi:random/random#get-random-bytes",
    "wasi:random/random#get-random-u64",
    "wasi:sockets/ip-name-lookup#resolve-addresses",
    "wasi:sockets/types#tcp-socket.bind",
    "wasi:sockets/types#tcp-socket.connect",
    "wasi:sockets/types#tcp-socket.create",
    "wasi:sockets/types#tcp-socket.get-address-family",
    "wasi:sockets/types#tcp-socket.get-hop-limit",
    "wasi:sockets/types#tcp-socket.get-is-listening",
    "wasi:sockets/types#tcp-socket.get-keep-alive-count",
    "wasi:sockets/types#tcp-socket.get-keep-alive-enabled",
    "wasi:sockets/types#tcp-socket.get-keep-alive-idle-time",
    "wasi:sockets/types#tcp-socket.get-keep-alive-interval",
    "wasi:sockets/types#tcp-socket.get-local-address",
    "wasi:sockets/types#tcp-socket.get-receive-buffer-size",
    "wasi:sockets/types#tcp-socket.get-remote-address",
    "wasi:sockets/types#tcp-socket.get-send-buffer-size",
    "wasi:sockets/types#tcp-socket.listen",
    "wasi:sockets/types#tcp-socket.receive",
    "wasi:sockets/types#tcp-socket.send",
    "wasi:sockets/types#tcp-socket.set-hop-limit",
    "wasi:sockets/types#tcp-socket.set-keep-alive-count",
    "wasi:sockets/types#tcp-socket.set-keep-alive-enabled",
    "wasi:sockets/types#tcp-socket.set-keep-alive-idle-time",
    "wasi:sockets/types#tcp-socket.set-keep-alive-interval",
    "wasi:sockets/types#tcp-socket.set-listen-backlog-size",
    "wasi:sockets/types#tcp-socket.set-receive-buffer-size",
    "wasi:sockets/types#tcp-socket.set-send-buffer-size",
    "wasi:sockets/types#udp-socket.bind",
    "wasi:sockets/types#udp-socket.connect",
    "wasi:sockets/types#udp-socket.create",
    "wasi:sockets/types#udp-socket.disconnect",
    "wasi:sockets/types#udp-socket.get-address-family",
    "wasi:sockets/types#udp-socket.get-local-address",
    "wasi:sockets/types#udp-socket.get-receive-buffer-size",
    "wasi:sockets/types#udp-socket.get-remote-address",
    "wasi:sockets/types#udp-socket.get-send-buffer-size",
    "wasi:sockets/types#udp-socket.get-unicast-hop-limit",
    "wasi:sockets/types#udp-socket.receive",
    "wasi:sockets/types#udp-socket.send",
    "wasi:sockets/types#udp-socket.set-receive-buffer-size",
    "wasi:sockets/types#udp-socket.set-send-buffer-size",
    "wasi:sockets/types#udp-socket.set-unicast-hop-limit",
});

/// Every vendored world but the union world, by name.
constexpr auto VendoredWorlds = std::to_array<std::string_view>({
    "wasi:cli/command@0.3.2",
    "wasi:cli/imports@0.3.2",
    "wasi:clocks/imports@0.3.2",
    "wasi:filesystem/imports@0.3.2",
    "wasi:http/service@0.3.2",
    "wasi:http/middleware@0.3.2",
    "wasi:random/imports@0.3.2",
    "wasi:sockets/imports@0.3.2",
});

Resolve resolveVendored(GateConfig const& gates = {})
{
    auto resolved =
        isoline::wit::resolve(vendoredWasi(ISOLINE_SOURCE_DIR, HostWorld::Included), gates, WitLimits {});
    if (!resolved)
        FAIL(isoline::wit::describe(resolved.error()));
    return std::move(*resolved);
}

/// The paths every vendored world reaches, in the directions given.
std::set<std::string> pathsOf(Resolve const& graph, std::set<Direction> const& directions)
{
    auto paths = std::set<std::string> {};
    for (auto const name: VendoredWorlds)
    {
        auto const world = graph.findWorld(name);
        REQUIRE(world.has_value());
        for (auto const& function: functionsOf(graph, *world))
            if (directions.contains(function.direction))
                paths.insert(function.path);
    }
    return paths;
}

} // namespace

TEST_CASE("Functions.wasiCountsMatchTheMap")
{
    auto const both = std::set { Direction::Import, Direction::Export };
    auto const graph = resolveVendored();
    auto const paths = pathsOf(graph, both);
    CHECK(paths.size() == 127);
    CHECK(pathsOf(graph, { Direction::Import }).size() == 126);
    auto const perPackage = [](std::set<std::string> const& of) {
        auto counts = std::map<std::string, std::size_t> {};
        for (auto const& path: of)
            ++counts[path.substr(0, path.find('/'))];
        return counts;
    };
    CHECK(perPackage(paths)
          == std::map<std::string, std::size_t> { { "wasi:cli", 12 },
                                                  { "wasi:clocks", 6 },
                                                  { "wasi:filesystem", 26 },
                                                  { "wasi:http", 37 },
                                                  { "wasi:random", 5 },
                                                  { "wasi:sockets", 41 } });

    auto const enabled = resolveVendored(GateConfig { .enabledFeatures = { "clocks-timezone" } });
    auto const all = pathsOf(enabled, both);
    CHECK(all.size() == 130);
    CHECK(perPackage(all).at("wasi:clocks") == 9);
}

TEST_CASE("Functions.obligationsByDirection")
{
    auto const graph = resolveVendored();
    auto const world = graph.findWorld("isoline:host/wasi");
    REQUIRE(world.has_value());
    auto obligations = std::set<std::pair<std::string, Direction>> {};
    for (auto const& function: functionsOf(graph, *world))
        obligations.emplace(function.path, function.direction);
    // 128 of WASI 0.3.2; D13's 0.2.9 interfaces add 33 functions, 7 of them on a path 0.3.2 has too
    // (functionsOf() spells no version: get-environment, get-arguments, exit, now and the three
    // get-terminal-*).
    CHECK(obligations.size() == 154);
    CHECK(obligations.contains({ "wasi:http/handler#handle", Direction::Import }));
    CHECK(obligations.contains({ "wasi:http/handler#handle", Direction::Export }));
    CHECK(obligations.contains({ "wasi:cli/run#run", Direction::Export }));
    CHECK_FALSE(obligations.contains({ "wasi:cli/run#run", Direction::Import }));
}

TEST_CASE("Functions.pathsMatchTheMap")
{
    auto const graph = resolveVendored(GateConfig { .enabledFeatures = { "clocks-timezone" } });
    auto const paths = pathsOf(graph, { Direction::Import, Direction::Export });
    auto const expected = std::set<std::string>(MapPaths.begin(), MapPaths.end());
    CHECK(expected.size() == 130);
    CHECK(paths == expected);
}

TEST_CASE("Functions.asyncnessAndKinds")
{
    auto const graph = resolveVendored(GateConfig { .enabledFeatures = { "clocks-timezone" } });
    auto asyncPaths = std::set<std::string> {};
    for (auto const name: VendoredWorlds)
        for (auto const& function: functionsOf(graph, *graph.findWorld(name)))
            if (function.asyncness == isoline::wit::ast::Asyncness::Async)
                asyncPaths.insert(function.path);
    // The P13 map's count: 30 async functions at the pin.
    CHECK(asyncPaths.size() == 30);
    CHECK(asyncPaths.contains("wasi:filesystem/types#descriptor.get-flags"));
    CHECK_FALSE(asyncPaths.contains("wasi:filesystem/types#descriptor.read-via-stream"));
}

TEST_CASE("Functions.worldsOwnFunctionsAndInlineInterfaces")
{
    // A world's own function is reached by its bare name, an inline interface's by its import name; a world's
    // own type reaches no function.
    auto const packages = std::vector { isoline::wit::testing::packageOf(
        "a.wit",
        "package x:y;\nworld w {\n  type t = u32;\n  import f: func(a: t);\n"
        "  import inline: interface { g: func(); }\n}\n") };
    auto const graph = isoline::wit::resolve(packages, GateConfig {}, WitLimits {});
    REQUIRE(graph.has_value());
    auto paths = std::vector<std::string> {};
    for (auto const& function: functionsOf(*graph, *graph->findWorld("x:y/w")))
        paths.push_back(function.path);
    CHECK(paths == std::vector<std::string> { "f", "inline#g" });
}
