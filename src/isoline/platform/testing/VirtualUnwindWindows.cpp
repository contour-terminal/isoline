// SPDX-License-Identifier: Apache-2.0
// What the Windows rows of the test unwinder share, x64 and arm64: whose system runs the test, and
// RaiseException under __try/__except.
#include <cstdint>

#include <isoline/platform/testing/VirtualUnwind.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform::testing
{

namespace
{
    /// The filter: continues @p code, counting it; searches on for any other.
    [[nodiscard]] int continueIf(DWORD raised, DWORD code, uint32_t& taken) noexcept
    {
        if (raised != code)
            return EXCEPTION_CONTINUE_SEARCH;
        ++taken;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
} // namespace

HostSystem hostSystem() noexcept
{
    static auto const system = [] {
        auto* const ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr ? HostSystem::Wine
                                                                                        : HostSystem::Native;
    }();
    return system;
}

uint32_t runUnderContinuingHandler(void (*body)(void*), void* context, uint32_t code)
{
    auto taken = uint32_t { 0 };
    __try
    {
        body(context);
    }
    __except (continueIf(GetExceptionCode(), static_cast<DWORD>(code), taken))
    {
    }
    return taken;
}

void raiseContinuable(uint32_t code)
{
    RaiseException(static_cast<DWORD>(code), 0, 0, nullptr);
}

} // namespace isoline::platform::testing
