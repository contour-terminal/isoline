// SPDX-License-Identifier: Apache-2.0
#pragma once

// The process's auxiliary vector: how the kernel tells a process what it would otherwise have to probe for,
// the hardware capabilities and the stack a signal frame needs among them. Linux has one (getauxval,
// AuxiliaryVectorLinux.cpp, on glibc and musl alike); every other row reports nothing
// (AuxiliaryVectorNone.cpp): macOS and Windows have none, and FreeBSD's (elf_aux_info) has neither entry a
// consumer reads, AT_HWCAP and AT_HWCAP2 being read only for Linux arm64's GCS and BTI and AT_MINSIGSTKSZ
// being Linux's alone (FreeBSD's sys/elf_common.h ends at AT_COUNT 40 without it).

#include <cstdint>
#include <memory>

namespace isoline::platform
{

/// The process's auxiliary vector.
class IAuxiliaryVector
{
  public:
    virtual ~IAuxiliaryVector() = default;

    /// The AT_HWCAP entry: the first word of hardware-capability bits (Linux arm64's GCS among them).
    /// @return Its bits; 0 when the kernel passes none.
    [[nodiscard]] virtual uint64_t hardwareCapabilities() const noexcept = 0;

    /// The AT_HWCAP2 entry: the second word of hardware-capability bits.
    /// @return Its bits; 0 when the kernel passes none.
    [[nodiscard]] virtual uint64_t hardwareCapabilities2() const noexcept = 0;

    /// The AT_MINSIGSTKSZ entry: the stack the kernel needs to deliver a signal frame on this processor,
    /// which grows with its register state (AVX-512, AMX, SVE, SME) beyond the C library's constant.
    /// @return Its bytes; 0 when the kernel passes none.
    [[nodiscard]] virtual uint64_t minimumSignalStackBytes() const noexcept = 0;
};

/// The process's own auxiliary vector, by this build's platform row (AuxiliaryVector{Linux,None}.cpp).
/// @return It; it holds no state, so any number may live at once.
[[nodiscard]] std::unique_ptr<IAuxiliaryVector> makeSystemAuxiliaryVector();

} // namespace isoline::platform
