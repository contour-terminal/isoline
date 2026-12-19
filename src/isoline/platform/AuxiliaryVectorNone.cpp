// SPDX-License-Identifier: Apache-2.0
// The row of every system without an auxiliary vector entry a consumer reads (AuxiliaryVector.hpp): macOS,
// Windows and FreeBSD.
#include <cstdint>
#include <memory>

#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform
{

namespace
{
    class NoAuxiliaryVector final: public IAuxiliaryVector
    {
      public:
        [[nodiscard]] uint64_t hardwareCapabilities() const noexcept override { return 0; }

        [[nodiscard]] uint64_t hardwareCapabilities2() const noexcept override { return 0; }

        [[nodiscard]] uint64_t minimumSignalStackBytes() const noexcept override { return 0; }
    };
} // namespace

std::unique_ptr<IAuxiliaryVector> makeSystemAuxiliaryVector()
{
    return std::make_unique<NoAuxiliaryVector>();
}

} // namespace isoline::platform
