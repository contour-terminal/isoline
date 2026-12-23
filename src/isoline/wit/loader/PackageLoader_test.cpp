// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <isoline/testing/FileSystemFixtures.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>
#include <isoline/wit/loader/PackageLoader.hpp>

using isoline::testing::MemoryFileSystemFixture;
using isoline::wit::WitErrorCode;
using isoline::wit::WitLimits;
using isoline::wit::loader::loadPackageDirectories;

TEST_CASE("PackageLoader.readsDirectories")
{
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory("wit");
    fixture.model().addDirectory("wit/a");
    fixture.model().addFile("wit/a/z.wit", "package a:b;");
    fixture.model().addFile("wit/a/m.wit", "interface i {}");
    fixture.model().addFile("wit/a/notes.txt", "not WIT");
    fixture.model().addDirectory("wit/a/deps");
    fixture.model().addFile("wit/a/deps/x.wit", "package x:y;");
    fixture.model().addDirectory("wit/c");
    fixture.model().addFile("wit/c/c.wit", "package c:d;");
    auto const root = fixture.root();
    auto const directories = std::vector<std::string> { "wit/a", "wit/c" };
    auto const packages = fixture.run(loadPackageDirectories(root.get(), directories, WitLimits {}));
    REQUIRE(packages.has_value());
    REQUIRE(packages->size() == 2);
    REQUIRE((*packages)[0].files.size() == 2);
    CHECK((*packages)[0].files[0].path == "wit/a/m.wit");
    CHECK((*packages)[0].files[0].text == "interface i {}");
    CHECK((*packages)[0].files[1].path == "wit/a/z.wit");
    REQUIRE((*packages)[1].files.size() == 1);
    CHECK((*packages)[1].files[0].text == "package c:d;");
}

TEST_CASE("PackageLoader.refusesBeyondItsLimits")
{
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory("p");
    for (auto const name: { "a.wit", "b.wit", "c.wit", "d.wit" })
        fixture.model().addFile(std::string { "p/" } + name, "package p:q;");
    auto const root = fixture.root();
    auto const directories = std::vector<std::string> { "p" };

    auto limits = WitLimits {};
    limits.maxFiles = 3;
    auto const files = fixture.run(loadPackageDirectories(root.get(), directories, limits));
    REQUIRE_FALSE(files.has_value());
    CHECK(files.error().code == WitErrorCode::TooManyFiles);

    limits = WitLimits {};
    limits.maxSourceBytes = 11;
    auto const large = fixture.run(loadPackageDirectories(root.get(), directories, limits));
    REQUIRE_FALSE(large.has_value());
    CHECK(large.error().code == WitErrorCode::SourceTooLarge);
    CHECK(large.error().file == "p/a.wit");
    limits.maxSourceBytes = 12;
    CHECK(fixture.run(loadPackageDirectories(root.get(), directories, limits)).has_value());

    // The graph's bytes together: four files of 12 bytes are 48, which a cap of 47 refuses at the last file.
    limits = WitLimits {};
    limits.maxGraphSourceBytes = 47;
    auto const graph = fixture.run(loadPackageDirectories(root.get(), directories, limits));
    REQUIRE_FALSE(graph.has_value());
    CHECK(graph.error().code == WitErrorCode::SourceTooLarge);
    CHECK(graph.error().file == "p/d.wit");
    CHECK(graph.error().subject == "the package graph: more than 47 bytes");
    limits.maxGraphSourceBytes = 48;
    CHECK(fixture.run(loadPackageDirectories(root.get(), directories, limits)).has_value());

    auto const missing = std::vector<std::string> { "nothing" };
    auto const unreadable = fixture.run(loadPackageDirectories(root.get(), missing, WitLimits {}));
    REQUIRE_FALSE(unreadable.has_value());
    CHECK(unreadable.error().code == WitErrorCode::Unreadable);
    CHECK(unreadable.error().file == "nothing");
}
