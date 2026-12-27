// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/SourceFiles.hpp>

using isoline::symbols::FileFit;
using isoline::symbols::PathPrefix;
using isoline::symbols::SymbolError;
using isoline::symbols::SymbolErrorCode;
using isoline::symbols::detail::normalizedPath;
using isoline::symbols::detail::SourceFiles;

namespace
{

/// The files @p paths, each named once: in table 0, by its place in the list.
[[nodiscard]] SourceFiles filesOf(std::initializer_list<std::string_view> paths,
                                  std::span<PathPrefix const> prefixes = {})
{
    auto files = SourceFiles { prefixes };
    auto number = uint32_t { 0 };
    for (auto const path: paths)
        files.add(path, SourceFiles::Use { .table = 0, .number = number++ });
    return files;
}

/// The path @p files finds for @p path, or the name of the error.
[[nodiscard]] std::string found(SourceFiles const& files, std::string_view path)
{
    auto const file = files.find(path);
    return file.has_value() ? file->path : "error: " + describe(file.error());
}

} // namespace

TEST_CASE("SourceFiles.normalizesPaths")
{
    struct Row
    {
        std::string_view path;
        std::string_view normalized;
    };
    constexpr auto Rows = std::to_array<Row>({
        { "/a/b.c", "/a/b.c" },
        { "/a/./b//c/../d.c", "/a/b/d.c" },
        { "/../../a.c", "/a.c" },
        { "//a//b.c", "/a/b.c" },
        { "/", "/" },
        { "/a/..", "/" },
        { "a.c", "a.c" },
        { "./src/a.c", "src/a.c" },
        { "../src/../a.c", "../a.c" },
        { "../../a.c", "../../a.c" },
        { "a/../../b.c", "../b.c" },
        { "", "" },
        { ".", "" },
        { "a/..", "" },
        { R"(c:\src\a.c)", "C:/src/a.c" },
        { R"(C:/src\sub/..\a.c)", "C:/src/a.c" },
        { R"(z:\..\a.c)", "Z:/a.c" },
        { "d:", "D:/" },
        // No drive, whatever stands before the colon.
        { "1:/../a.c", "a.c" },
        { "~:/../a.c", "a.c" },
        { R"(src\a.c)", "src/a.c" },
        { R"(\\server\share\a.c)", "//server/share/a.c" },
        { R"(\\?\c:\src\a.c)", "C:/src/a.c" },
        { R"(\\?\UNC\server\share\a.c)", "//server/share/a.c" },
        { "/a:b/c.c", "/a:b/c.c" },
        { "/a/...", "/a/..." },
        { "/a b/\xc3\xa4.c", "/a b/\xc3\xa4.c" },
    });
    for (auto const& row: Rows)
    {
        CAPTURE(row.path);
        CHECK(normalizedPath(row.path) == row.normalized);
        CHECK(normalizedPath(normalizedPath(row.path))
                  .ends_with(row.normalized.substr(row.normalized.starts_with("//") ? 1 : 0)));
    }
}

TEST_CASE("SourceFiles.findsAPathHoweverItIsWritten")
{
    auto const files = filesOf({ "/src/a.c", "/src/sub/../b.c", R"(c:\work\c.c)", "d:/work/d.c" });
    CHECK(found(files, "/src/a.c") == "/src/a.c");
    CHECK(found(files, "/src/./x/..//a.c") == "/src/a.c");
    CHECK(found(files, "/src/b.c") == "/src/b.c");
    CHECK(found(files, R"(C:\work\c.c)") == "C:/work/c.c");
    CHECK(found(files, "c:/work/c.c") == "C:/work/c.c");
    CHECK(found(files, R"(D:\work\d.c)") == "D:/work/d.c");
    CHECK(files.paths() == std::vector<std::string> { "/src/a.c", "/src/b.c", "C:/work/c.c", "D:/work/d.c" });
}

TEST_CASE("SourceFiles.keepsEveryUseOfAFile")
{
    auto files = SourceFiles { {} };
    files.add("/a.c", { .table = 0, .number = 0 });
    files.add("/b.c", { .table = 0, .number = 1 });
    files.add("/./a.c", { .table = 0, .number = 2 });
    files.add("/a.c", { .table = 3, .number = 1 });
    files.add("", { .table = 4, .number = 1 });
    auto const file = files.find("/a.c");
    REQUIRE(file.has_value());
    CHECK(std::ranges::equal(
        file->uses,
        std::to_array<SourceFiles::Use>(
            { { .table = 0, .number = 0 }, { .table = 0, .number = 2 }, { .table = 3, .number = 1 } })));
    CHECK(files.paths().size() == 2);
}

TEST_CASE("SourceFiles.translatesPrefixesBothWays")
{
    auto const prefixes = std::to_array<PathPrefix>({
        { .debugInformation = "/guest", .client = "/home/me/project" },
        { .debugInformation = "/guest/generated/", .client = R"(D:\out\gen)" },
        { .debugInformation = "/build", .client = "/home/me/project/" },
        { .debugInformation = ".", .client = "/home/me/relative" },
    });
    auto const files =
        filesOf({ "/guest/a.c", "/guest/generated/sub/b.c", "/guests/c.c", "/build/a.c", "./d.c", "/guest" },
                prefixes);
    CHECK(files.paths()
          == std::vector<std::string> { "/guests/c.c",
                                        "/home/me/project",
                                        "/home/me/project/a.c",
                                        "/home/me/relative/d.c",
                                        R"(D:\out\gen\sub\b.c)" });

    // The client's own path, and what the debug information calls it.
    CHECK(found(files, "/home/me/project/a.c") == "/home/me/project/a.c");
    CHECK(found(files, "/guest/a.c") == "/home/me/project/a.c");
    CHECK(found(files, R"(d:\out\gen\sub\b.c)") == R"(D:\out\gen\sub\b.c)");
    CHECK(found(files, "/guest/generated/sub/b.c") == R"(D:\out\gen\sub\b.c)");
    CHECK(found(files, "d.c") == "/home/me/relative/d.c");

    // Two directories of the debug information that are one for the client: one file.
    auto const both = files.find("/home/me/project/a.c");
    REQUIRE(both.has_value());
    CHECK(both->uses.size() == 2);
}

TEST_CASE("SourceFiles.translatesRoots")
{
    auto const prefixes = std::to_array<PathPrefix>({
        { .debugInformation = "/", .client = R"(\\host\guest)" },
        { .debugInformation = R"(C:\)", .client = "/mnt/c" },
        { .debugInformation = "/tmp/x", .client = "" },
    });
    auto const files = filesOf({ "/a/b.c", R"(c:\d.c)", R"(\\other\e.c)", "/tmp/x/f.c" }, prefixes);
    CHECK(files.paths()
          == std::vector<std::string> { "//other/e.c", "/mnt/c/d.c", R"(\\host\guest\a\b.c)", "f.c" });
}

TEST_CASE("SourceFiles.writesPathsLikeTheLongestPrefixOfTheClient")
{
    // The client's own directories lie in each other, and are written differently.
    auto prefixes = std::to_array<PathPrefix>({
        { .debugInformation = "/a", .client = R"(C:\work)" },
        { .debugInformation = "/b", .client = "C:/work/sub" },
    });
    for ([[maybe_unused]] auto const order: { 0, 1 })
    {
        auto const files = filesOf({ "/a/x.c", "/b/y.c" }, prefixes);
        CHECK(files.paths() == std::vector<std::string> { "C:/work/sub/y.c", R"(C:\work\x.c)" });
        CHECK(files.clientPathFor("/a/./z.c") == R"(C:\work\z.c)");
        std::ranges::reverse(prefixes);
    }
}

TEST_CASE("SourceFiles.takesTheOnlyFileWithTheLongestCommonEnd")
{
    auto const files = filesOf(
        { "/guest/lib/util.c", "/guest/app/util.c", "/guest/app/main.c", "rel/only.c", "C:/w/win.c" });
    CHECK(found(files, "main.c") == "/guest/app/main.c");
    CHECK(found(files, "/elsewhere/main.c") == "/guest/app/main.c");
    CHECK(found(files, "/home/me/lib/util.c") == "/guest/lib/util.c");
    CHECK(found(files, R"(E:\me\app\util.c)") == "/guest/app/util.c");
    CHECK(found(files, "/src/rel/only.c") == "rel/only.c");
    CHECK(found(files, R"(w\win.c)") == "C:/w/win.c");

    // Whole parts count, not letters, and the name has to be the same.
    auto const missing = SymbolError { .code = SymbolErrorCode::NoSuchFile };
    for (auto const path: { "til.c", "/guest/app/xutil.c", "Main.c", "/guest/app", "", "/", "c" })
    {
        CAPTURE(path);
        auto const file = files.find(path);
        REQUIRE_FALSE(file.has_value());
        CHECK(file.error() == missing);
    }
}

TEST_CASE("SourceFiles.listsTheFilesOfAnAmbiguousPath")
{
    auto const prefixes = std::to_array<PathPrefix>({ { .debugInformation = "/g", .client = R"(E:\g)" } });
    auto const files = filesOf({ "/lib/util.c", "/g/util.c", "/x/other.c" }, prefixes);
    auto const file = files.find("/home/util.c");
    REQUIRE_FALSE(file.has_value());
    CHECK(file.error()
          == SymbolError { .code = SymbolErrorCode::AmbiguousFile,
                           .files = { "/lib/util.c", R"(E:\g\util.c)" } });
    CHECK(describe(file.error()) == R"(several files have such a path: /lib/util.c, E:\g\util.c)");

    // A program may have a file of one name in every directory.
    auto many = SourceFiles { {} };
    for (auto const index: std::views::iota(0U, 1000U))
        many.add(std::format("/{}/index.c", index), { .table = index, .number = 1 });
    CHECK(many.find("index.c").error().files.size() == 100);
}

TEST_CASE("SourceFiles.countsWhatItKeeps")
{
    auto files = SourceFiles { {} };
    CHECK(files.keptBytes() == 0);
    auto const path = "/" + std::string(1000, 'a');
    files.add(path, { .table = 0, .number = 1 });
    auto const one = files.keptBytes();
    CHECK(one > 1000);
    CHECK(one < 1400);
    // A file that is named again takes no more than the use.
    for (auto const table: std::views::iota(1U, 1001U))
        files.add(path, { .table = table, .number = 1 });
    CHECK(files.keptBytes() - one <= std::size_t { 2048 } * sizeof(SourceFiles::Use));
    files.add("", { .table = 0, .number = 1 });
    CHECK(files.paths().size() == 1);
}

TEST_CASE("SourceFiles.givesPathsAsTextWhateverTheirBytesAre")
{
    // One in Latin-1, one cut off within a character, and one in order.
    auto files = SourceFiles { {} };
    files.add("/src/caf\xe9.c", { .table = 0, .number = 1 });
    files.add("/src/cut\xe2\x82", { .table = 0, .number = 2 });
    files.add("/src/\u00e9.c", { .table = 0, .number = 3 });
    CHECK(files.paths()
          == std::vector<std::string> { "/src/caf\ufffd.c", "/src/cut\ufffd\ufffd", "/src/\u00e9.c" });
    // Each is found by the path it was given with, and by its own bytes.
    for (auto const* const path: { "/src/caf\ufffd.c", "/src/caf\xe9.c" })
        CHECK(files.find(path).value().path == "/src/caf\ufffd.c");
}

TEST_CASE("SourceFiles.saysHowWellAPathFits")
{
    auto const prefixes =
        std::to_array<PathPrefix>({ { .debugInformation = "/build", .client = "/home/me" } });
    auto const files = filesOf({ "/build/app/util.c", "/build/lib/util.c", "/other/lib/x.c" }, prefixes);
    struct Row
    {
        std::string_view path;
        FileFit fit;
    };
    for (auto const& row:
         std::vector<Row> { { "/home/me/app/util.c", { FileFit::SamePath, { "/home/me/app/util.c" } } },
                            // As the debug information has it.
                            { "/build/./app/util.c", { FileFit::SamePath, { "/home/me/app/util.c" } } },
                            { "/x/app/util.c", { 2, { "/home/me/app/util.c" } } },
                            { "/x/util.c", { 1, { "/home/me/app/util.c", "/home/me/lib/util.c" } } },
                            { "util.c", { 1, { "/home/me/app/util.c", "/home/me/lib/util.c" } } },
                            { "/x/lib", { 0, {} } },
                            { "", { 0, {} } } })
    {
        CAPTURE(row.path);
        CHECK(files.fitOf(row.path) == row.fit);
    }
}
