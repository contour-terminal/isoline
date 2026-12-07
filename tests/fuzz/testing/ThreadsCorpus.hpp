// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <ranges>
#include <vector>

// The threads lanes' test corpus: input @p index of it is the same bytes on every host and every run.
namespace isoline::fuzz::testing
{

/// How many bytes of entropy each corpus input carries: enough for a body of every statement the generator
/// allows.
inline constexpr auto ThreadsCorpusInputBytes = std::size_t { 768 };

/// Input @p index of the corpus: its argument seed and its entropy, from a PRNG of the index alone
/// (std::mt19937_64's sequence is the standard's, so every host draws the same).
/// @param index The input's index.
/// @return Its bytes, ArgumentSeedBytes of seed first.
[[nodiscard]] inline std::vector<std::byte> threadsCorpusInput(uint64_t index)
{
    auto random = std::mt19937_64 { (index * 0x9E37'79B9'7F4A'7C15U) + 1 };
    auto bytes = std::vector<std::byte>(ThreadsCorpusInputBytes);
    for (auto& byte: bytes)
        byte = static_cast<std::byte>(random() & 0xFFU);
    return bytes;
}

} // namespace isoline::fuzz::testing
