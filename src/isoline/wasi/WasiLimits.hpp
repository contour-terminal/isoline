// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace isoline::wasi
{

/// What a guest may make the host allocate or hold (spec §7, Review Focus 3): every guest-chosen length is
/// clamped to one of these before the host allocates for it.
struct WasiLimits
{
    std::size_t maxReadChunk = std::size_t { 64 } * 1024;    ///< The most bytes one stream read takes.
    uint64_t maxRandomBytesPerCall = uint64_t { 64 } * 1024; ///< The most get-random-bytes returns.
    uint32_t maxDirectoryEntriesPerRead = 256;               ///< The most entries one directory read takes.
    std::size_t maxArgumentBytes = std::size_t { 1 } << 20U; ///< The arguments' bytes together.
    std::size_t maxEnvironmentBytes =
        std::size_t { 1 } << 20U; ///< The environment's names and values together.
    uint32_t maxPreopens = 256;   ///< The directories granted.
    std::size_t maxStdinRemainder = std::size_t { 64 } * 1024; ///< Standard input read but not yet taken.
    /// A standard output or error stream's bytes queued and not yet written: a WASI 0.2.9 output-stream's
    /// check-write permits no more.
    std::size_t maxOutputBacklog = std::size_t { 1 } << 20U;
};

} // namespace isoline::wasi
