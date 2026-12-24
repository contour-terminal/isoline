// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/cache/ObjectError.hpp>

namespace isoline::cache
{

/// The bytes of @p identity, as a cache key hashes them and an object's envelope carries them: every field of
/// the identity, one row each (the engine, the mode, the features, the Spectre guard, each compile limit, the
/// target's architecture, ABI and CPU features, the guard-page layout, the dispatch, the observer polls), in
/// the order of the encoding's row table, each a one-byte field id and its value as an unsigned LEB128. A bit
/// set is its bits; an optional value is a presence byte (0 or 1) and, when present, its LEB128 members. One
/// identity has one encoding, and two identities differing in any field have different ones.
/// @param identity The identity, as api::identityOf() built it.
/// @return Its bytes.
[[nodiscard]] std::vector<std::byte> encodeIdentity(api::EngineIdentity const& identity);

/// Whether @p identity is one decodeIdentity() accepts: one an engine can have, which api::identityOf()
/// builds from its own inputs. An object sealed over any other is refused by every verifier.
/// @param identity The identity to test.
/// @return Whether its encoding decodes back to it.
[[nodiscard]] bool isCanonicalIdentity(api::EngineIdentity const& identity) noexcept;

/// The inverse of encodeIdentity(), over bytes that may be anyone's: an identity is decoded only when the
/// bytes are exactly an encoding of one an engine can have.
/// @param bytes The bytes, all of which must be the encoding.
/// @return The identity; BadIdentity for any defect: a field missing, repeated, out of order or unknown, a
///         value that is no enumerator or holds a bit no feature names, a varint that is overlong or does not
///         fit its field, a byte after the last field, a feature set without its prerequisites, an ill-formed
///         layout, or an identity api::identityOf() would not build (an interpreting engine with a target, a
///         layout, a guard, caps, a dispatch, observer polls or debug code it does not depend on).
[[nodiscard]] std::expected<api::EngineIdentity, ObjectError> decodeIdentity(
    std::span<std::byte const> bytes);

} // namespace isoline::cache
