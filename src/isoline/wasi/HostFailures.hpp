// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

#include <isoline/api/Types.hpp>

namespace isoline::wasi
{

/// The HostFailure codes (kind Embedder) the WASI host fails a call with, one per cause. They end the call
/// and lock the store down: a WIT error value is the guest's, these are the host's.
enum class WasiHostFailure : uint8_t
{
    HostMemoryExhausted = 0xC1, ///< The host had no memory for the call's result.
    ExitRequested = 0xC2,  ///< The guest asked to exit (wasi:cli/exit): WasiContext::exitRequest() holds how.
    HostEndRefused = 0xC3, ///< The store refused a stream or a future the host made for the guest.
    /// The guest broke a WASI 0.2.9 wasi:io precondition that traps: a write past check-write's permit, a
    /// blocking write of more than 4096 bytes, a poll of no pollable.
    IoContractBroken = 0xC4,
};

/// The failure of a call for @p code.
[[nodiscard]] inline isoline::api::HostFailure hostFailure(WasiHostFailure code) noexcept
{
    return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                       .code = static_cast<uint32_t>(code),
                                       .mismatch = std::nullopt };
}

} // namespace isoline::wasi
