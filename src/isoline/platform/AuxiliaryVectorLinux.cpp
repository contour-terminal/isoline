// SPDX-License-Identifier: Apache-2.0
// Linux's row: getauxval(3), which glibc and musl both provide.
#include <sys/auxv.h>

#include <cstdint>
#include <memory>

#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform
{

namespace
{
    class SystemAuxiliaryVector final: public IAuxiliaryVector
    {
      public:
        [[nodiscard]] uint64_t hardwareCapabilities() const noexcept override { return getauxval(AT_HWCAP); }

        [[nodiscard]] uint64_t hardwareCapabilities2() const noexcept override
        {
            return getauxval(AT_HWCAP2);
        }

        [[nodiscard]] uint64_t minimumSignalStackBytes() const noexcept override
        {
            return getauxval(AT_MINSIGSTKSZ);
        }
    };
} // namespace

std::unique_ptr<IAuxiliaryVector> makeSystemAuxiliaryVector()
{
    return std::make_unique<SystemAuxiliaryVector>();
}

} // namespace isoline::platform
