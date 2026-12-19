// SPDX-License-Identifier: Apache-2.0
// An architecture without a backend (Other): no generated code faults, so no register has a slot.

#include <cstdint>
#include <span>

#include <isoline/platform/NativeFaultContext.hpp>

namespace isoline::platform
{

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return {};
}

std::uintptr_t nativeProgramCounter([[maybe_unused]] void const* context) noexcept
{
    return 0;
}

void setNativeProgramCounter([[maybe_unused]] void* context,
                             [[maybe_unused]] std::uintptr_t programCounter) noexcept
{
}

std::uintptr_t nativeGeneralRegister([[maybe_unused]] void const* context,
                                     [[maybe_unused]] uint8_t number) noexcept
{
    return 0;
}

} // namespace isoline::platform
