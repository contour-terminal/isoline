// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/testing/ModuleEquality.hpp>
#include <isoline/validate/Validator.hpp>

// What the tests of this directory hold the spec corpus to. Apart from Encoder_test.cpp and
// NameSection_test.cpp, since a build without engines (ISOLINE_BINARY_ONLY) has neither the validator nor the
// file system.

using isoline::FeatureSet;
using isoline::binary::canonicalize;
using isoline::binary::decodeModule;
using isoline::binary::decodeNameSection;
using isoline::binary::encodeModule;
using isoline::binary::encodeNameSection;
using isoline::binary::NameSectionName;
using isoline::binary::testing::sameModule;
using isoline::validate::validateModule;

namespace
{

std::vector<std::byte> readFile(std::filesystem::path const& path)
{
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    auto const bytes = std::as_bytes(std::span { *text });
    return { bytes.begin(), bytes.end() };
}

} // namespace

TEST_CASE("Encoder.preservesSpecCorpus", "[Encoder]")
{
    auto const features = FeatureSet::all();
    auto const corpus = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec";
    auto checked = std::size_t { 0 };
    for (auto const& entry: std::filesystem::recursive_directory_iterator { corpus })
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".wasm")
            continue;
        auto const bytes = readFile(entry.path());
        auto const original = decodeModule(bytes, features);
        if (!original)
            continue;
        INFO(entry.path().string());
        ++checked;
        auto const canonical = canonicalize(bytes, features);
        REQUIRE(canonical.has_value());
        auto const reread = decodeModule(*canonical, features);
        REQUIRE(reread.has_value());
        CHECK(sameModule(*reread, *original));
        auto const again = canonicalize(*canonical, features);
        REQUIRE(again.has_value());
        CHECK(*again == *canonical);
        auto const originalValid = validateModule(*original, features);
        auto const rereadValid = validateModule(*reread, features);
        CHECK(rereadValid.has_value() == originalValid.has_value());
        // The encoder alone, on the module as decoded, keeps it too.
        auto const decoded = decodeModule(encodeModule(*original), features);
        REQUIRE(decoded.has_value());
        CHECK(sameModule(*decoded, *original));
    }
    CHECK(checked > 1000);
}

TEST_CASE("NameSection.corpusRoundTrips", "[NameSection]")
{
    // Every name section of the spec corpus decodes, and encodes back to its very bytes: the corpus
    // holds wasm-tools' output, whose subsections are all rows of NameSubsections.
    auto const corpus = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec";
    auto checked = std::size_t { 0 };
    for (auto const& entry: std::filesystem::recursive_directory_iterator { corpus })
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".wasm")
            continue;
        auto const raw = core::platform::NativeFileSystem::instance().readFile(entry.path());
        REQUIRE(raw.has_value());
        auto const bytes = std::as_bytes(std::span { *raw });
        auto const module = decodeModule(bytes, isoline::FeatureSet::all());
        if (!module)
            continue;
        for (auto const& custom: module->customs)
        {
            if (custom.name != NameSectionName)
                continue;
            INFO(entry.path().string());
            ++checked;
            auto const names = decodeNameSection(custom.bytes);
            REQUIRE(names.has_value());
            CHECK(encodeNameSection(*names) == custom.bytes);
        }
    }
    CHECK(checked > 2000);
}
