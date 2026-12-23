// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string_view>

#include <isoline/wit/generator/Names.hpp>

using namespace isoline::wit::generator;

namespace
{

struct NameCase
{
    std::string_view wit;
    NamePosition position;
    std::string_view cpp;
};

} // namespace

TEST_CASE("Names.caseRules")
{
    constexpr auto Cases = std::to_array<NameCase>({
        { .wit = "read-via-stream", .position = NamePosition::Function, .cpp = "readViaStream" },
        { .wit = "descriptor-stat", .position = NamePosition::Type, .cpp = "DescriptorStat" },
        { .wit = "HTTP-request-URI-too-long",
          .position = NamePosition::Enumerator,
          .cpp = "HttpRequestUriTooLong" },
        { .wit = "TLS-protocol-error", .position = NamePosition::Enumerator, .cpp = "TlsProtocolError" },
        { .wit = "insecure-seed", .position = NamePosition::Namespace, .cpp = "insecureSeed" },
        { .wit = "ipv4-address", .position = NamePosition::Type, .cpp = "Ipv4Address" },
        { .wit = "%use", .position = NamePosition::Field, .cpp = "use" },
        // Not WIT, which has no empty word: the C++ name skips it.
        { .wit = "a--b", .position = NamePosition::Function, .cpp = "aB" },
    });
    for (auto const& item: Cases)
    {
        INFO(item.wit);
        CHECK(cppName(item.wit, item.position) == item.cpp);
    }
}

TEST_CASE("Names.reservedWordsEscaped")
{
    constexpr auto Cases = std::to_array<NameCase>({
        { .wit = "new", .position = NamePosition::Function, .cpp = "newFunction" },
        { .wit = "default", .position = NamePosition::Field, .cpp = "defaultField" },
        { .wit = "stdout", .position = NamePosition::Namespace, .cpp = "stdoutInterface" },
        { .wit = "interface", .position = NamePosition::Parameter, .cpp = "interfaceParameter" },
        { .wit = "call", .position = NamePosition::Parameter, .cpp = "callParameter" },
        { .wit = "min", .position = NamePosition::Field, .cpp = "minField" },
        { .wit = "errno", .position = NamePosition::Field, .cpp = "errnoField" },
    });
    for (auto const& item: Cases)
    {
        INFO(item.wit);
        CHECK(cppName(item.wit, item.position) == item.cpp);
    }
    // Every row's position escapes it.
    for (auto const& row: NamePositionRows)
        CHECK(NamePositionRows[static_cast<std::size_t>(row.position)].position == row.position);
}

TEST_CASE("Names.generatorNamesEscapedWhereTheyCollide")
{
    // A name the generated code declares is escaped in the positions whose scope it shares, and only there:
    // an import's glue declares `host` beside the parameters, Exports declares `bind` beside the exports.
    constexpr auto Cases = std::to_array<NameCase>({
        { .wit = "host", .position = NamePosition::Parameter, .cpp = "hostParameter" },
        { .wit = "host", .position = NamePosition::Function, .cpp = "host" },
        { .wit = "self", .position = NamePosition::Parameter, .cpp = "selfParameter" },
        { .wit = "types", .position = NamePosition::Parameter, .cpp = "typesParameter" },
        { .wit = "types", .position = NamePosition::Namespace, .cpp = "types" },
        { .wit = "types", .position = NamePosition::Export, .cpp = "typesFunction" },
        { .wit = "bind", .position = NamePosition::Export, .cpp = "bindFunction" },
        { .wit = "bind", .position = NamePosition::Function, .cpp = "bind" },
        { .wit = "observer", .position = NamePosition::Export, .cpp = "observerFunction" },
        { .wit = "std", .position = NamePosition::Field, .cpp = "stdField" },
        { .wit = "typed", .position = NamePosition::Namespace, .cpp = "typedInterface" },
    });
    for (auto const& item: Cases)
    {
        INFO(item.wit << " " << static_cast<int>(item.position));
        CHECK(cppName(item.wit, item.position) == item.cpp);
    }
}

TEST_CASE("Names.collisionRefused")
{
    auto scope = NameScope {};
    REQUIRE(scope.claim("new-function", NamePosition::Function, {}).value() == "newFunction");
    // The same WIT name twice is one name.
    CHECK(scope.claim("new-function", NamePosition::Function, {}).value() == "newFunction");
    auto const clash = scope.claim("new", NamePosition::Function, {});
    REQUIRE_FALSE(clash.has_value());
    CHECK(clash.error().code == isoline::wit::WitErrorCode::NameCollision);
    CHECK(clash.error().subject == "new-function and new as newFunction");
}
