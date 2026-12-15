// SPDX-License-Identifier: Apache-2.0
#pragma once

// Code bytes a test builds or reads as integers: little-endian, as arm64 and x86-64 code and data are on
// every host (arm64's codeWordAt() reads them so), never in the host's byte order, which a memcpy of the
// integers would give and a big-endian host (s390x) gets wrong. Test support, linked into no shipped binary.

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include <isoline/interpreter/LittleEndian.hpp>

namespace isoline::compiler::machine::testing
{

/// Writes @p word into @p code at byte @p offset, little-endian.
/// @param code The code bytes; at least @p offset + 4 of them.
/// @param offset The first byte the word takes.
/// @param word The instruction word.
inline void putWord(std::span<std::byte> code, std::size_t offset, uint32_t word)
{
    interpreter::storeLittleEndian<uint32_t>(code.subspan(offset).first<sizeof(uint32_t)>(), word);
}

/// @p words as code bytes, each little-endian.
/// @param words The instruction words, in order.
/// @return Four bytes per word.
[[nodiscard]] inline std::vector<std::byte> codeOf(std::span<uint32_t const> words)
{
    auto code = std::vector<std::byte>(words.size() * sizeof(uint32_t));
    for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
        putWord(code, index * sizeof(uint32_t), words[index]);
    return code;
}

/// The integer whose little-endian bytes start at byte @p offset of @p code.
/// @tparam T The integer to read.
/// @param code The code bytes; at least @p offset + sizeof(T) of them.
/// @param offset The integer's first byte.
/// @return The integer.
template <interpreter::MemoryInteger T>
[[nodiscard]] T littleEndianAt(std::span<std::byte const> code, std::size_t offset)
{
    return interpreter::loadLittleEndian<T>(code.subspan(offset).first<sizeof(T)>());
}

} // namespace isoline::compiler::machine::testing
