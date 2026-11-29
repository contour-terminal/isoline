// SPDX-License-Identifier: Apache-2.0
// The row of a system without alternate signal stacks (Windows): a vectored exception handler runs on the
// faulting thread's own stack, which the system extends through its guard page, so nothing is installed.

#include <cerrno>
#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform
{

namespace
{
    class NoAlternateStack final: public IAlternateStack
    {
      public:
        [[nodiscard]] AlternateStackState query() const noexcept override
        {
            return AlternateStackState::NotNeeded;
        }

        [[nodiscard]] std::expected<void, int> install(AlternateStackSetting /*setting*/) noexcept override
        {
            return std::unexpected { ENOSYS };
        }

        [[nodiscard]] AlternateStackSetting current() const noexcept override { return {}; }

        [[nodiscard]] std::expected<void, int> disable() noexcept override { return {}; }

        [[nodiscard]] uint64_t minimumBytes() const noexcept override { return 0; }

        [[nodiscard]] std::uintptr_t currentThread() const noexcept override { return 0; }
    };
} // namespace

std::unique_ptr<IAlternateStack> makeAlternateStack(IAuxiliaryVector const& /*auxiliaryVector*/)
{
    return std::make_unique<NoAlternateStack>();
}

std::unique_ptr<IAlternateStack> makeSystemAlternateStack()
{
    return makeAlternateStack(*makeSystemAuxiliaryVector());
}

} // namespace isoline::platform
