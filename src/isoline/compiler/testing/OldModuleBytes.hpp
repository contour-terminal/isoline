// SPDX-License-Identifier: Apache-2.0
#pragma once

// The bytes a module's functions compile to under each OS ABI and execution mode, as hex: what a family's old
// bytes are recorded as (testing/Old<Family>Bytes.inc, #541's Global Constraints) where its expansion needs a
// whole function around it (an out-of-line section, a trap site, the module's trap exit).

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

namespace isoline::compiler::testing
{

/// The hex text of @p bytes.
[[nodiscard]] inline std::string hexOfBytes(std::span<std::byte const> bytes)
{
    auto text = std::string {};
    text.reserve(2 * bytes.size());
    for (auto const byte: bytes)
        text += std::format("{:02x}", std::to_integer<unsigned>(byte));
    return text;
}

/// Each function of @p wat compiled for @p architecture under each OS ABI and each execution mode: its name
/// (`<abi> <mode> f<code index>`) and its bytes as hex, from its offset to where the next function or the
/// module's code past the functions starts.
[[nodiscard]] inline std::vector<std::pair<std::string, std::string>> functionTextsOf(
    std::string_view wat, machine::Architecture architecture)
{
    using machine::OperatingSystemAbi;
    using runtime::ExecutionMode;
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const module = execution::testing::moduleOf(wat);
    for (auto const& [abi, abiName]: { std::pair { OperatingSystemAbi::SystemV, "SystemV" },
                                       std::pair { OperatingSystemAbi::Windows, "Windows" },
                                       std::pair { OperatingSystemAbi::Apple, "Apple" } })
        for (auto const& [mode, modeName]: { std::pair { ExecutionMode::Production, "Production" },
                                             std::pair { ExecutionMode::Deterministic, "Deterministic" } })
        {
            auto config = execution::testing::configFor(architecture, mode, {});
            config.target.abi = abi;
            auto const code = execution::testing::compileModule(*module, config);
            REQUIRE(code.has_value());
            auto const& compiled = (*code)->compiled();
            // Where each function ends: the next offset of anything the module's code holds past its start.
            auto starts = std::vector<uint32_t> { compiled.codeBytes,
                                                  compiled.trampolineOffset,
                                                  compiled.trapExitOffset };
            for (auto const offsets: { std::span<uint32_t const> { compiled.functionOffsets },
                                       std::span<uint32_t const> { compiled.adapterOffsets },
                                       std::span<uint32_t const> { compiled.tailCodeOffsets },
                                       std::span<uint32_t const> { compiled.typedEntryOffsets },
                                       std::span<uint32_t const> { compiled.hostAdapterOffsets } })
                starts.insert(starts.end(), offsets.begin(), offsets.end());
            if (compiled.constantPoolOffset != 0)
                starts.push_back(compiled.constantPoolOffset);
            std::ranges::sort(starts);
            auto const bytes = std::as_bytes(std::span { compiled.code });
            for (auto const index: std::views::iota(std::size_t { 0 }, compiled.functionOffsets.size()))
            {
                auto const offset = compiled.functionOffsets[index];
                auto const end = *std::ranges::upper_bound(starts, offset);
                texts.emplace_back(std::format("{} {} f{}", abiName, modeName, index),
                                   hexOfBytes(bytes.subspan(offset, end - offset)));
            }
        }
    return texts;
}

} // namespace isoline::compiler::testing
