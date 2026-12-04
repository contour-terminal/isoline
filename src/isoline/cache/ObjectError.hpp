// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::cache
{

/// Why the bytes of an object (an `.isoline` file or a cache entry) are no object this key holder may load.
/// Decoding an envelope answers every row (Task 4); adding a defect is appending an enumerator.
enum class ObjectError : std::uint8_t
{
    TooLarge,                 ///< Larger than the limit it is read under.
    Truncated,                ///< Shorter than its fixed fields, or than the lengths they state.
    BadMagic,                 ///< It does not begin with the object magic.
    UnsupportedFormatVersion, ///< Its format version is not one this build reads.
    ForeignKey,               ///< It was sealed under another key holder's key.
    MacMismatch,              ///< Its MAC does not verify: tampered with, or torn.
    NonZeroReserved,          ///< A reserved field is not zero.
    LengthMismatch,           ///< A stated length disagrees with the bytes it frames.
    BadSource,                ///< Its module source is malformed.
    BadIdentity,              ///< Its engine identity is malformed or not canonical.
    ModuleHashMismatch,       ///< Its module hash is not that of the module it is loaded for.
};

/// The last ObjectError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastObjectError = ObjectError::ModuleHashMismatch;

} // namespace isoline::cache
