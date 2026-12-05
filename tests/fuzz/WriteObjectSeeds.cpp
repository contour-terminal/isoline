// SPDX-License-Identifier: Apache-2.0
// isoline-object-seeds <directory>: writes the object fuzz target's own seeds (ObjectFuzzTargets.hpp's
// objectSeeds()) into <directory>, created when missing. tests/fuzz/make-object-corpus.py runs it.
// isoline-object-seeds stats <file or directory>...: runs mode 1 on each file (a whole input, mode byte
// first; others are skipped) and prints how far the inputs got, which a campaign's report quotes.
#include <array>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ObjectFuzzTargets.hpp"
#include <isoline/api/Module.hpp>

namespace
{

using isoline::fuzz::objects::LoadStage;

/// @return @p path's bytes; none when it cannot be read.
[[nodiscard]] std::optional<std::vector<std::byte>> readFile(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::nullopt;
    auto bytes = std::vector<char> { std::istreambuf_iterator<char> { file }, {} };
    return std::vector<std::byte> { reinterpret_cast<std::byte const*>(bytes.data()),
                                    reinterpret_cast<std::byte const*>(bytes.data()) + bytes.size() };
}

/// The files @p arguments name, directories expanded (not recursively).
[[nodiscard]] std::vector<std::filesystem::path> filesOf(std::span<char* const> arguments)
{
    auto files = std::vector<std::filesystem::path> {};
    for (auto const* const argument: arguments)
    {
        auto const path = std::filesystem::path { argument };
        auto error = std::error_code {};
        if (!std::filesystem::is_directory(path, error))
        {
            files.push_back(path);
            continue;
        }
        auto directory = std::filesystem::directory_iterator { path, error };
        for (; !error && directory != std::filesystem::directory_iterator {}; directory.increment(error))
            if (directory->is_regular_file(error))
                files.push_back(directory->path());
    }
    return files;
}

/// Mode 1's tally over @p files.
int stats(std::span<char* const> arguments)
{
    auto const fixture = isoline::fuzz::objects::makeObjectFixture();
    auto counts = std::array<std::size_t, 4> {};
    auto reached = std::size_t { 0 };
    auto findings = std::size_t { 0 };
    auto refusals = std::map<std::string, std::size_t> {};
    for (auto const& file: filesOf(arguments))
    {
        auto const bytes = readFile(file);
        constexpr auto Mode =
            std::byte { static_cast<unsigned char>(isoline::fuzz::objects::ObjectMode::LoadPrecompiled) };
        if (!bytes || bytes->empty() || bytes->front() != Mode)
            continue;
        auto const load = isoline::fuzz::objects::loadSpliced(fixture, std::span { *bytes }.subspan(1));
        if (!load)
        {
            ++findings;
            std::println(stderr, "finding in {}: {}", file.string(), load.error());
            continue;
        }
        ++counts[static_cast<std::size_t>(load->stage)];
        if (load->refusal)
        {
            auto const* const refused = std::get_if<isoline::api::PrecompiledRefused>(&*load->refusal);
            ++refusals[refused != nullptr
                           ? std::string { isoline::api::precompiledRefusalRow(refused->reason).text }
                           : std::format("load-error-alternative-{}", load->refusal->index())];
        }
        if (isoline::fuzz::objects::reachedStructureCheck(*load))
            ++reached;
    }
    auto const total = counts[0] + counts[1] + counts[2] + counts[3];
    std::println(
        "mode-1 inputs {}: no engine {}, not an object {}, refused {}, loaded {}; reached checkStructure {}; "
        "findings {}",
        total,
        counts[static_cast<std::size_t>(LoadStage::NoEngine)],
        counts[static_cast<std::size_t>(LoadStage::NotAnObject)],
        counts[static_cast<std::size_t>(LoadStage::Refused)],
        counts[static_cast<std::size_t>(LoadStage::Loaded)],
        reached,
        findings);
    for (auto const& [why, count]: refusals)
        std::println("  refused: {} x {}", why, count);
    return findings == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char* argv[])
{
    if (argc >= 2 && std::string_view { argv[1] } == "stats")
        return stats(std::span { argv, static_cast<std::size_t>(argc) }.subspan(2));
    if (argc != 2)
    {
        std::println(stderr,
                     "usage: isoline-object-seeds <directory> | isoline-object-seeds stats <path>...");
        return 2;
    }
    auto const directory = std::filesystem::path { argv[1] };
    std::filesystem::create_directories(directory);
    auto const seeds = isoline::fuzz::objects::objectSeeds(isoline::fuzz::objects::makeObjectFixture());
    for (auto const& seed: seeds)
    {
        auto file = std::ofstream { directory / seed.name, std::ios::binary };
        file.write(reinterpret_cast<char const*>(seed.bytes.data()),
                   static_cast<std::streamsize>(seed.bytes.size()));
        if (!file)
        {
            std::println(stderr, "isoline-object-seeds: cannot write '{}'", (directory / seed.name).string());
            return 1;
        }
    }
    std::println("isoline-object-seeds: {} seeds written to {}", seeds.size(), directory.string());
    return 0;
}
