// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include <isoline/cache/Digest.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/Sections.hpp>

namespace isoline::object
{

/// A decoded payload: the compiled code and the hash of the module it was compiled from.
struct DecodedPayload
{
    compiler::CompiledCode code; ///< The code, with the configuration the caller decoded it for.
    cache::Digest moduleHash {}; ///< The SHA-256 of the core module the code was compiled from.
};

/// The payload of an object holding @p code: a LEB128 section count, then one section per row of
/// PayloadSections, in their order, each its u8 id, a LEB128 length and that many bytes. The code's
/// configuration is not written: the object's engine identity carries it.
/// @param code The code; its bytes held, not sealed (Require: code.code.size() == code.codeBytes).
/// @param moduleHash The SHA-256 of the core module @p code was compiled from.
/// @return The payload's bytes; equal for equal arguments.
[[nodiscard]] std::vector<std::byte> encodePayload(compiler::CompiledCode const& code,
                                                   cache::Digest const& moduleHash);

/// Decodes @p payload, refusing anything but every section of PayloadSections exactly once, in order, each
/// decoded in full, and nothing after the last. Every count is checked against the bytes left and @p limits
/// before anything is reserved; every enumerator is range-checked. What the code claims about itself is left
/// to the structure checks.
/// @param payload The payload's bytes: untrusted.
/// @param config The configuration the code was compiled under, from the object's engine identity.
/// @param limits The caps it is decoded under.
/// @return The code (with @p config) and its module's hash, or why the payload is none.
[[nodiscard]] std::expected<DecodedPayload, PayloadError> decodePayload(std::span<std::byte const> payload,
                                                                        compiler::CompileConfig const& config,
                                                                        PayloadLimits limits);

} // namespace isoline::object
