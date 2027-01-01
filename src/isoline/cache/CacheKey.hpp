// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/cache/KeyId.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::cache
{

/// A core module the embedder compiles as it is: named by the SHA-256 of its bytes (D4), and by the imports
/// its code takes for context slot accesses, since the same bytes compiled for another list are other code.
struct CoreModuleSource
{
    Digest moduleHash {}; ///< hashModule() of the module's bytes.
    /// The list the code is compiled for (api::Engine::load()): empty for a module loaded alone.
    std::vector<runtime::ContextSlotImport> contextSlots {};

    /// Two sources are equal when their hashes and lists are.
    [[nodiscard]] bool operator==(CoreModuleSource const&) const = default;
};

/// A core module embedded in a component: named by the component's hash and its ordinal there (D4), which
/// with the build fix its context slot imports too.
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

/// What every cache key's hash begins with: the derivation's name and version, which a change to what the key
/// hashes, or how, bumps.
inline constexpr auto CacheKeyDomain = std::string_view { "isoline-cache-key-v2" };

/// The key of the entry holding the code of @p source, compiled by build @p build for an engine of
/// @p identity, sealed by the key holder @p keyId (D4): SHA-256(CacheKeyDomain ‖ keyId ‖ source ‖ build ‖
/// encodeIdentity(identity)), where a source is its alternative's index as one byte (0 a core module, 1 an
/// embedded one), then its hash, and for an embedded module its ordinal as four bytes, little-endian, for a
/// core module the number of its context slot imports as four bytes, then eight bytes for each: the function
/// index, little-endian, the direction (0 a get, 1 a set), the width (0 i32, 1 i64), the slot and a zero.
/// Every input that decides what the code is, or whose entry it is, is in it (spec §14 rule 4), so that two
/// differing in any of them never share an entry.
/// @param keyId The key holder's key id (MacKey::id()).
/// @param source The module the code was compiled from.
/// @param build The build that compiled it (buildIdentity()).
/// @param identity The identity of the engine it was compiled for.
/// @return The key.
[[nodiscard]] CacheKey deriveKey(KeyId keyId,
                                 ModuleSource const& source,
                                 BuildIdentity const& build,
                                 api::EngineIdentity const& identity);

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
