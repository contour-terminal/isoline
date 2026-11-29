// SPDX-License-Identifier: Apache-2.0
// isoline-component-fuzz-seeds <directory> <suite>...: writes the component_text target's seeds into
// <directory>, emptied first: each component form of every `.wast` script under each suite directory
// (ComponentFuzzTargets.hpp's componentForms()), one `.wat` file each, named after the script's path below
// the suite's parent and the form's position in it (component-model-values-strings.3.wat). The build runs it
// over the imported suites, so the unit run replays them and a campaign starts from them; a whole script is
// no component text, which the target would only refuse. Exits 0, or ExitUsage when a script cannot be read
// or a seed cannot be written.
#include <core/Utils.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ComponentFuzzTargets.hpp"

namespace
{

/// The `.wast` scripts under @p suite and its subdirectories, in name order.
[[nodiscard]] std::vector<std::filesystem::path> scriptsOf(std::filesystem::path const& suite)
{
    auto scripts = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { suite })
        if (entry.is_regular_file() && entry.path().extension() == ".wast")
            scripts.push_back(entry.path());
    std::ranges::sort(scripts);
    return scripts;
}

/// The seed name of @p script's forms: its path below @p suite's parent, `/` as `-`, without `.wast`.
[[nodiscard]] std::string seedStem(std::filesystem::path const& suite, std::filesystem::path const& script)
{
    auto stem = script.lexically_relative(suite.parent_path()).replace_extension().generic_string();
    std::ranges::replace(stem, '/', '-');
    return stem;
}

} // namespace

int main(int argc, char* argv[])
{
    constexpr auto Name = std::string_view { "isoline-component-fuzz-seeds" };
    auto const operands = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    if (operands.size() < 2)
    {
        std::println(stderr, "usage: {} <directory> <suite>...", Name);
        return isoline::fuzz::component::ExitUsage;
    }
    auto const directory = std::filesystem::path { operands.front() };
    auto error = std::error_code {};
    std::filesystem::remove_all(directory, error);
    std::filesystem::create_directories(directory, error);
    if (error)
    {
        std::println(stderr, "{}: cannot make '{}': {}", Name, directory.string(), error.message());
        return isoline::fuzz::component::ExitUsage;
    }
    auto seeds = 0;
    for (auto const* operand: operands.subspan(1))
    {
        auto const suite = std::filesystem::path { operand }.lexically_normal();
        for (auto const& script: scriptsOf(suite))
        {
            // Empty when it cannot be read; an empty script holds no component either.
            auto const text = core::readFileAsString(script);
            if (text.empty())
            {
                std::println(stderr, "{}: cannot read '{}'", Name, script.string());
                return isoline::fuzz::component::ExitUsage;
            }
            auto const stem = seedStem(suite, script);
            auto index = 0;
            for (auto const form: isoline::fuzz::component::componentForms(text))
            {
                auto const path = directory / std::format("{}.{}.wat", stem, index++);
                auto out = std::ofstream { path, std::ios::binary };
                out << form << '\n';
                if (!out)
                {
                    std::println(stderr, "{}: cannot write '{}'", Name, path.string());
                    return isoline::fuzz::component::ExitUsage;
                }
                ++seeds;
            }
        }
    }
    std::println("{}: {} seeds written to '{}'", Name, seeds, directory.string());
    return 0;
}
