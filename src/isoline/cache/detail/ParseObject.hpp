// SPDX-License-Identifier: Apache-2.0
#pragma once

// Not installed (isoline_cache's PRIVATE sources): only the roots parse-object-roots names call it.

#include <cstddef>
#include <expected>
#include <span>

#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/cache/detail/EnvelopeSeams.hpp>

namespace isoline::cache::detail
{

/// The structure checks of an object (D7), with no key: its size against the limit and the least an object
/// can be, the magic, the version, the reserved bytes, each length against its cap and their sum against the
/// size, the source kind, the identity (by @p decode) and the module hash. It never reads beyond the stated
/// lengths. verifyObject() calls it only once the MAC has verified; acceptFromTrustedChannel() calls it
/// alone.
/// @param bytes The object, MAC included.
/// @param limits The caps on the object and its lengths.
/// @param decode How the identity is decoded.
/// @return The object's fields, pointing into @p bytes, or why it is none.
[[nodiscard]] std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes,
                                                                 ObjectLimits limits,
                                                                 IdentityDecoder decode);

/// parseObject() with the identity decoded by decodeIdentity().
/// @param bytes The object, MAC included.
/// @param limits The caps on the object and its lengths.
/// @return The object's fields, pointing into @p bytes, or why it is none.
[[nodiscard]] std::expected<ObjectView, ObjectError> parseObject(std::span<std::byte const> bytes,
                                                                 ObjectLimits limits);

} // namespace isoline::cache::detail
