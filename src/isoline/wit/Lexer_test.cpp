// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/meta/EnumRows.hpp>
#include <isoline/wit/Lexer.hpp>
#include <isoline/wit/Tokens.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

using isoline::wit::describe;
using isoline::wit::LastWitErrorCode;
using isoline::wit::Lexer;
using isoline::wit::LexMode;
using isoline::wit::TokenKind;
using isoline::wit::WitError;
using isoline::wit::WitErrorCode;
using isoline::wit::WitErrorRow;
using isoline::wit::WitErrorTable;
using isoline::wit::WitLimits;

namespace
{

/// One token as kind and text, for comparing a whole stream at once.
using Lexed = std::pair<TokenKind, std::string>;

/// Lexes @p source to its end in ordinary mode.
/// @return Every token before End; the test fails if the lexer reports an error.
std::vector<Lexed> lexAll(std::string_view source)
{
    auto lexer = Lexer::create("test.wit", source, WitLimits {});
    REQUIRE(lexer.has_value());
    auto tokens = std::vector<Lexed> {};
    while (true)
    {
        auto const token = lexer->next();
        REQUIRE(token.has_value());
        if (token->kind == TokenKind::End)
            return tokens;
        tokens.emplace_back(token->kind, std::string { token->text });
    }
}

/// Lexes @p source in ordinary mode until it fails.
/// @return The first error; the test fails if the source lexes to its end.
WitError lexError(std::string_view source, WitLimits const& limits = {})
{
    auto lexer = Lexer::create("test.wit", source, limits);
    if (!lexer)
        return lexer.error();
    while (true)
    {
        auto const token = lexer->next();
        if (!token)
            return token.error();
        REQUIRE(token->kind != TokenKind::End);
    }
}

} // namespace

TEST_CASE("Lexer.tokensOfAnInterface")
{
    auto const tokens = lexAll("interface x { f: async func(a: u32) -> string; }");
    auto const expected = std::vector<Lexed> {
        { TokenKind::Keyword, "interface" }, { TokenKind::Identifier, "x" },
        { TokenKind::Punctuation, "{" },     { TokenKind::Identifier, "f" },
        { TokenKind::Punctuation, ":" },     { TokenKind::Keyword, "async" },
        { TokenKind::Keyword, "func" },      { TokenKind::Punctuation, "(" },
        { TokenKind::Identifier, "a" },      { TokenKind::Punctuation, ":" },
        { TokenKind::Keyword, "u32" },       { TokenKind::Punctuation, ")" },
        { TokenKind::Punctuation, "->" },    { TokenKind::Keyword, "string" },
        { TokenKind::Punctuation, ";" },     { TokenKind::Punctuation, "}" },
    };
    CHECK(tokens == expected);
}

TEST_CASE("Lexer.punctuationAndIntegers")
{
    auto const tokens = lexAll("result<_, e> list<u8, 4> a.b/c@d*=");
    auto const expected = std::vector<Lexed> {
        { TokenKind::Keyword, "result" }, { TokenKind::Punctuation, "<" }, { TokenKind::Punctuation, "_" },
        { TokenKind::Punctuation, "," },  { TokenKind::Identifier, "e" },  { TokenKind::Punctuation, ">" },
        { TokenKind::Keyword, "list" },   { TokenKind::Punctuation, "<" }, { TokenKind::Keyword, "u8" },
        { TokenKind::Punctuation, "," },  { TokenKind::Integer, "4" },     { TokenKind::Punctuation, ">" },
        { TokenKind::Identifier, "a" },   { TokenKind::Punctuation, "." }, { TokenKind::Identifier, "b" },
        { TokenKind::Punctuation, "/" },  { TokenKind::Identifier, "c" },  { TokenKind::Punctuation, "@" },
        { TokenKind::Identifier, "d" },   { TokenKind::Punctuation, "*" }, { TokenKind::Punctuation, "=" },
    };
    CHECK(tokens == expected);
}

TEST_CASE("Lexer.explicitIdentifier")
{
    CHECK(lexAll("%interface") == std::vector<Lexed> { { TokenKind::ExplicitIdentifier, "interface" } });
    CHECK(lexAll("%foo-bar") == std::vector<Lexed> { { TokenKind::ExplicitIdentifier, "foo-bar" } });
    CHECK(lexError("%").code == WitErrorCode::InvalidIdentifier);
    CHECK(lexError("% x").code == WitErrorCode::InvalidIdentifier);
    CHECK(lexError("%a--b").code == WitErrorCode::InvalidIdentifier);
}

TEST_CASE("Lexer.labelGrammar")
{
    // Explainer.md's label, as wit-parser validates it: the first word starts with a letter, later words
    // may start with a digit, and each word is all lowercase or all uppercase.
    for (auto const label:
         { "TLS-protocol-error", "a", "a1", "ipv4-address", "a-1b", "DNS-error-payload", "XML" })
        CHECK(lexAll(label) == std::vector<Lexed> { { TokenKind::Identifier, label } });
    for (auto const label: { "a--b", "-a", "a-", "aB", "Ab", "a-bC" })
    {
        INFO(label);
        auto const error = lexError(label);
        CHECK(
            (error.code == WitErrorCode::InvalidIdentifier || error.code == WitErrorCode::InvalidCharacter));
    }
    CHECK(lexError("a-").code == WitErrorCode::InvalidIdentifier);
    CHECK(lexError("-a").code == WitErrorCode::InvalidIdentifier);
    // A digit starts an integer, never a label: `1a` is two tokens.
    CHECK(lexAll("1a") == std::vector<Lexed> { { TokenKind::Integer, "1" }, { TokenKind::Identifier, "a" } });
}

TEST_CASE("Lexer.keywordsAreRows")
{
    for (auto const& row: isoline::wit::KeywordRows)
    {
        INFO(row.spelling);
        CHECK(lexAll(row.spelling)
              == std::vector<Lexed> { { TokenKind::Keyword, std::string { row.spelling } } });
        CHECK(lexAll("%" + std::string { row.spelling })
              == std::vector<Lexed> { { TokenKind::ExplicitIdentifier, std::string { row.spelling } } });
    }
    CHECK(lexAll("since") == std::vector<Lexed> { { TokenKind::Identifier, "since" } });
}

TEST_CASE("Lexer.versionsAreContextual")
{
    {
        auto lexer = Lexer::create("test.wit", "@0.3.0-rc-2025-09-16;", WitLimits {});
        REQUIRE(lexer.has_value());
        auto const at = lexer->next();
        REQUIRE(at.has_value());
        CHECK(at->kind == TokenKind::Punctuation);
        CHECK(at->text == "@");
        auto const version = lexer->next(LexMode::Version);
        REQUIRE(version.has_value());
        CHECK(version->kind == TokenKind::Version);
        CHECK(version->text == "0.3.0-rc-2025-09-16");
        auto const semicolon = lexer->next();
        REQUIRE(semicolon.has_value());
        CHECK(semicolon->text == ";");
    }
    {
        auto lexer = Lexer::create("test.wit", "version = 1.2.3+b.4)", WitLimits {});
        REQUIRE(lexer.has_value());
        REQUIRE(lexer->next().has_value());
        REQUIRE(lexer->next().has_value());
        auto const version = lexer->next(LexMode::Version);
        REQUIRE(version.has_value());
        CHECK(version->kind == TokenKind::Version);
        CHECK(version->text == "1.2.3+b.4");
    }
    {
        // A version before `.{`, as `use a:b/c@1.0.0.{x}` spells it, ends before the `.`.
        auto lexer = Lexer::create("test.wit", "1.0.0.{x}", WitLimits {});
        REQUIRE(lexer.has_value());
        auto const version = lexer->next(LexMode::Version);
        REQUIRE(version.has_value());
        CHECK(version->text == "1.0.0");
        auto const dot = lexer->next();
        REQUIRE(dot.has_value());
        CHECK(dot->text == ".");
    }
    {
        auto lexer = Lexer::create("test.wit", ";", WitLimits {});
        REQUIRE(lexer.has_value());
        auto const version = lexer->next(LexMode::Version);
        REQUIRE_FALSE(version.has_value());
        CHECK(version.error().code == WitErrorCode::InvalidVersion);
    }
    // The same texts in ordinary mode are no tokens.
    CHECK(lexError("0.3.0-rc-2025-09-16").code == WitErrorCode::InvalidIdentifier);
    CHECK(lexError("1.2.3+b.4").code == WitErrorCode::InvalidCharacter);
}

TEST_CASE("Lexer.nestedBlockComment")
{
    CHECK(lexAll("/* a /* b */ c */ x") == std::vector<Lexed> { { TokenKind::Identifier, "x" } });
    CHECK(lexAll("// line\nx // tail") == std::vector<Lexed> { { TokenKind::Identifier, "x" } });
    CHECK(lexAll("/**/ x").size() == 1);
    auto const error = lexError("x\n  /* a /* b */ c");
    CHECK(error.code == WitErrorCode::UnterminatedComment);
    CHECK(error.position.line == 2);
    CHECK(error.position.column == 3);
    CHECK(error.position.offset == 4);
    CHECK(error.file == "test.wit");
}

TEST_CASE("Lexer.docCommentsKept")
{
    CHECK(lexAll("/// d\nx")
          == std::vector<Lexed> { { TokenKind::DocComment, " d" }, { TokenKind::Identifier, "x" } });
    CHECK(lexAll("/// d\r\nx")
          == std::vector<Lexed> { { TokenKind::DocComment, " d" }, { TokenKind::Identifier, "x" } });
    CHECK(lexAll("/** b /* n */ */x")
          == std::vector<Lexed> { { TokenKind::DocComment, " b /* n */ " }, { TokenKind::Identifier, "x" } });
    CHECK(lexAll("//// not a doc\nx") == std::vector<Lexed> { { TokenKind::Identifier, "x" } });
    CHECK(lexError("/** open").code == WitErrorCode::UnterminatedComment);
}

TEST_CASE("Lexer.positionsCountLines")
{
    auto lexer = Lexer::create("test.wit", "a\r\nb\rc\n\n  d", WitLimits {});
    REQUIRE(lexer.has_value());
    auto const expected =
        std::vector<std::pair<uint32_t, uint32_t>> { { 1, 1 }, { 2, 1 }, { 3, 1 }, { 5, 3 } };
    for (auto const& [line, column]: expected)
    {
        auto const token = lexer->next();
        REQUIRE(token.has_value());
        CHECK(token->position.line == line);
        CHECK(token->position.column == column);
    }
    // A position before the last one computed is computed again from the start.
    CHECK(lexer->positionOf(3).line == 2);
}

TEST_CASE("Lexer.refusesInvalidUtf8")
{
    auto const error = lexError("x // \xC3\x28");
    CHECK(error.code == WitErrorCode::InvalidUtf8);
    CHECK(error.position.offset == 5);
    for (auto const bytes: { "\xC0\x80", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xE2\x82", "\x80" })
        CHECK(lexError(std::string { "// " } + bytes).code == WitErrorCode::InvalidUtf8);
    // Valid UTF-8 in a comment is fine; outside one, no token holds it.
    CHECK(lexAll("// \xE2\x98\x83 \xF0\x9F\x98\x80\nx").size() == 1);
    CHECK(lexError("\xE2\x98\x83").code == WitErrorCode::InvalidCharacter);
}

TEST_CASE("Lexer.sourceAndIdentifierCaps")
{
    auto const limits = WitLimits { .maxSourceBytes = 16,
                                    .maxFiles = 1,
                                    .maxPackages = 1,
                                    .maxIdentifierBytes = 1'024,
                                    .maxTypeNesting = 100,
                                    .maxItems = 1'000 };
    CHECK(lexError(std::string(17, ' '), limits).code == WitErrorCode::SourceTooLarge);
    // At the cap the source is lexed: SourceTooLarge is decided before any token.
    CHECK(lexAll(std::string(16, ' ')).empty());
    CHECK(lexError(std::string(17, '\xFF'), limits).code == WitErrorCode::SourceTooLarge);

    CHECK(lexAll(std::string(1'024, 'a')).size() == 1);
    CHECK(lexError(std::string(1'025, 'a')).code == WitErrorCode::IdentifierTooLong);
    CHECK(lexError(std::string(1'025, '1')).code == WitErrorCode::IdentifierTooLong);
}

TEST_CASE("WitError.tableIsComplete")
{
    STATIC_CHECK(isoline::meta::firstMisplacedRow<LastWitErrorCode>(WitErrorTable, &WitErrorRow::code)
                 == isoline::meta::NoMisplacedRow);
    for (auto const& row: WitErrorTable)
        CHECK_FALSE(row.message.empty());
}

TEST_CASE("WitError.describe")
{
    auto const error = WitError { .code = WitErrorCode::UnknownName,
                                  .file = "a.wit",
                                  .position = { .line = 3, .column = 7, .offset = 20 },
                                  .subject = "x" };
    CHECK(describe(error) == "a.wit:3:7: unknown name: x");
    CHECK(describe(WitError { .code = WitErrorCode::Cycle, .file = {}, .position = {}, .subject = {} })
          == "cycle");
}
