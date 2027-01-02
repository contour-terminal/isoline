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
    /// check-write permits no more, and its blocking writes wait past it.
    std::size_t maxOutputBacklog = std::size_t { 1 } << 20U;
    uint32_t maxSockets = 1'024;     ///< The TCP and UDP sockets a context holds at once (P14b).
    uint32_t maxPendingLookups = 64; ///< A context's name lookups not yet answered, waiting ones included.
    /// The process's name lookups in flight at once (P14b D3): below the blocking pool's size, so that
    /// stalled lookups never take every thread file I/O needs. Further ones wait first in, first out.
    uint32_t maxInFlightLookups = 8;
    uint32_t maxListenBacklog = 4'096; ///< The largest listen backlog; a guest's larger one is clamped to it.
    uint32_t maxQueuedDatagramOperations =
        64; ///< A UDP socket's sends or receives queued per direction (D4).
    /// The host bytes a store's wasi:http fields, requests and responses hold together (P14b): their lines,
    /// entries and start-line parts, a peer's as a guest's. Each fields is bounded by core::http's head
    /// limits, but a guest may make, or be sent, any number of them; past this cap a constructor or clone
    /// fails, a mutation is refused, and a `send` answers `internal-error` in place of the response.
    std::size_t maxHttpHostBytes = std::size_t { 4 } << 20U;
    /// The host bytes a store's streams hold together: the chunks taken from a guest and not yet written, or
    /// read for it and not yet taken, and what moves them, also after the guest dropped the stream. Each
    /// stream keeps PumpHeldBytes of it, and an HTTP body's BodyHeldBytes, so a stream past the cap fails at
    /// once; the chunks share half of it, and get smaller as that fills (Pump.hpp).
    std::size_t maxStreamHostBytes = std::size_t { 64 } << 20U;
};

} // namespace isoline::wasi
