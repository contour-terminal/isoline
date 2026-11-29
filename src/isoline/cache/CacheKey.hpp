// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/cache/Digest.hpp>
#include <isoline/cache/KeyId.hpp>

namespace isoline::cache
{

/// A core module the embedder compiles as it is: named by the SHA-256 of its bytes (D4).
struct CoreModuleSource
{
    Digest moduleHash; ///< hashModule() of the module's bytes.

    /// Two sources are equal when their hashes are.
    [[nodiscard]] bool operator==(CoreModuleSource const&) const = default;
};

/// A core module embedded in a component: named by the component's hash and its ordinal there (D4).
struct EmbeddedCoreModuleSource
{
    Digest componentHash;  ///< The SHA-256 of the component's bytes.
    std::uint32_t ordinal; ///< Which of the component's core modules it is, counting from 0.

    /// Two sources are equal when their hashes and ordinals are.
    [[nodiscard]] bool operator==(EmbeddedCoreModuleSource const&) const = default;
};

/// What the code of a cache entry was compiled from.
using ModuleSource = std::variant<CoreModuleSource, EmbeddedCoreModuleSource>;

/// @param bytes A module's bytes.
/// @return Their SHA-256, which names the module in a cache key.
[[nodiscard]] Digest hashModule(std::span<std::byte const> bytes) noexcept;

/// The name of one cache entry: a SHA-256 over the key holder, the module source, the build and the engine
/// identity (D4). An index, not an integrity mechanism (spec §14 rule 3): the entry's MAC is that.
struct CacheKey
{
    Digest value; ///< The SHA-256 that names the entry.

    /// Ordered by digest, so that entries of equal age are ordered by name.
    [[nodiscard]] auto operator<=>(CacheKey const&) const = default;
};

/// How many characters toHex() spells a cache key with.
inline constexpr auto CacheKeyHexDigits = std::size_t { 2 * sizeof(Digest) };

/// @param key A cache key.
/// @return Its digest as CacheKeyHexDigits lowercase hex digits, the first byte first.
[[nodiscard]] std::string toHex(CacheKey const& key);

/// The inverse of toHex().
/// @param hex Exactly CacheKeyHexDigits lowercase hex digits.
/// @return The key they spell; nullopt for anything else (upper case, another length, another character).
[[nodiscard]] std::optional<CacheKey> parseCacheKey(std::string_view hex) noexcept;

} // namespace isoline::cache
