// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform::testing
{

/// An auxiliary vector with chosen entries.
class FakeAuxiliaryVector final: public IAuxiliaryVector
{
  public:
    uint64_t capabilities = 0;       ///< What hardwareCapabilities() reports.
    uint64_t capabilities2 = 0;      ///< What hardwareCapabilities2() reports.
    uint64_t minimumSignalStack = 0; ///< What minimumSignalStackBytes() reports.

    [[nodiscard]] uint64_t hardwareCapabilities() const noexcept override { return capabilities; }

    [[nodiscard]] uint64_t hardwareCapabilities2() const noexcept override { return capabilities2; }

    [[nodiscard]] uint64_t minimumSignalStackBytes() const noexcept override { return minimumSignalStack; }
};

} // namespace isoline::platform::testing
