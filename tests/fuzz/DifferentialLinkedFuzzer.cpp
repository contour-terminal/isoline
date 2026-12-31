// SPDX-License-Identifier: Apache-2.0
// isoline_differential_linked_fuzzer: isoline_differential_fuzzer (DifferentialFuzzer.cpp) on two linked
// modules. Each input generates a provider and a consumer that imports its functions and its table
// (ModuleGenerator.hpp's generateLinkedPair()); every engine instantiates both in one store, and what a run
// compares is both instances' (DifferentialRunner.hpp). It takes the same environment and row flags.
//
// A finding is its one input: the pair is generated from it, so the replay main of a build without libFuzzer
// runs it again as it is.
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "DifferentialEntry.hpp"
#include "FuzzTargets.hpp"
#include "FuzzTools.hpp"
#include "FuzzerEntry.hpp"

namespace
{

constexpr auto Engines = isoline::fuzz::EngineSet::Explicit;

constexpr auto Target = isoline::fuzz::DifferentialTarget {
    .name = "isoline_differential_linked_fuzzer",
    .engines = Engines,
    .form = isoline::fuzz::DifferentialForm::LinkedPair,
    .triage = "this target of a build without libFuzzer replays its pair of modules from it",
};

/// The entry, created by initialize() before the first input.
auto entry = std::optional<isoline::fuzz::DifferentialEntry> {};

std::expected<void, std::string> initialize(std::span<std::string_view const> rowFlags)
{
    auto created = isoline::fuzz::DifferentialEntry::create(Target, rowFlags);
    if (!created)
        return std::unexpected { created.error() };
    entry.emplace(std::move(*created));
    return {};
}

std::expected<void, std::string> run(std::span<std::byte const> input)
{
    return entry->run(input);
}

} // namespace

isoline::fuzz::FuzzerEntry const isoline::fuzz::thisFuzzer {
    .tool = isoline::fuzz::FuzzTool::DifferentialLinkedFuzzer,
    .rowFlags = isoline::fuzz::RowFlagUse::Read,
    .initialize = &initialize,
    .run = &run,
};
