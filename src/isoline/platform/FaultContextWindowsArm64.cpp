// SPDX-License-Identifier: Apache-2.0
// Windows arm64: the CONTEXT of the exception's EXCEPTION_POINTERS, X[0 … 30], Sp and Pc.
// windows.h defines min and max as macros otherwise.
#define NOMINMAX
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <windows.h>

#include <isoline/platform/NativeFaultContext.hpp>

namespace isoline::platform
{

namespace
{
    /// x0 … x30, sp.
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(CONTEXT, X) + (0 * sizeof(DWORD64)) },
        { .number = 1, .offset = offsetof(CONTEXT, X) + (1 * sizeof(DWORD64)) },
        { .number = 2, .offset = offsetof(CONTEXT, X) + (2 * sizeof(DWORD64)) },
        { .number = 3, .offset = offsetof(CONTEXT, X) + (3 * sizeof(DWORD64)) },
        { .number = 4, .offset = offsetof(CONTEXT, X) + (4 * sizeof(DWORD64)) },
        { .number = 5, .offset = offsetof(CONTEXT, X) + (5 * sizeof(DWORD64)) },
        { .number = 6, .offset = offsetof(CONTEXT, X) + (6 * sizeof(DWORD64)) },
        { .number = 7, .offset = offsetof(CONTEXT, X) + (7 * sizeof(DWORD64)) },
        { .number = 8, .offset = offsetof(CONTEXT, X) + (8 * sizeof(DWORD64)) },
        { .number = 9, .offset = offsetof(CONTEXT, X) + (9 * sizeof(DWORD64)) },
        { .number = 10, .offset = offsetof(CONTEXT, X) + (10 * sizeof(DWORD64)) },
        { .number = 11, .offset = offsetof(CONTEXT, X) + (11 * sizeof(DWORD64)) },
        { .number = 12, .offset = offsetof(CONTEXT, X) + (12 * sizeof(DWORD64)) },
        { .number = 13, .offset = offsetof(CONTEXT, X) + (13 * sizeof(DWORD64)) },
        { .number = 14, .offset = offsetof(CONTEXT, X) + (14 * sizeof(DWORD64)) },
        { .number = 15, .offset = offsetof(CONTEXT, X) + (15 * sizeof(DWORD64)) },
        { .number = 16, .offset = offsetof(CONTEXT, X) + (16 * sizeof(DWORD64)) },
        { .number = 17, .offset = offsetof(CONTEXT, X) + (17 * sizeof(DWORD64)) },
        { .number = 18, .offset = offsetof(CONTEXT, X) + (18 * sizeof(DWORD64)) },
        { .number = 19, .offset = offsetof(CONTEXT, X) + (19 * sizeof(DWORD64)) },
        { .number = 20, .offset = offsetof(CONTEXT, X) + (20 * sizeof(DWORD64)) },
        { .number = 21, .offset = offsetof(CONTEXT, X) + (21 * sizeof(DWORD64)) },
        { .number = 22, .offset = offsetof(CONTEXT, X) + (22 * sizeof(DWORD64)) },
        { .number = 23, .offset = offsetof(CONTEXT, X) + (23 * sizeof(DWORD64)) },
        { .number = 24, .offset = offsetof(CONTEXT, X) + (24 * sizeof(DWORD64)) },
        { .number = 25, .offset = offsetof(CONTEXT, X) + (25 * sizeof(DWORD64)) },
        { .number = 26, .offset = offsetof(CONTEXT, X) + (26 * sizeof(DWORD64)) },
        { .number = 27, .offset = offsetof(CONTEXT, X) + (27 * sizeof(DWORD64)) },
        { .number = 28, .offset = offsetof(CONTEXT, X) + (28 * sizeof(DWORD64)) },
        { .number = 29, .offset = offsetof(CONTEXT, X) + (29 * sizeof(DWORD64)) },
        { .number = 30, .offset = offsetof(CONTEXT, X) + (30 * sizeof(DWORD64)) },
        { .number = 31, .offset = offsetof(CONTEXT, Sp) },
    });

    /// The register block: the CONTEXT itself.
    void const* blockOf(void const* context) noexcept
    {
        return context;
    }
} // namespace

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return RegisterSlotTable;
}

std::uintptr_t nativeProgramCounter(void const* context) noexcept
{
    return registerAt(blockOf(context), offsetof(CONTEXT, Pc));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<CONTEXT*>(context)->Pc = programCounter;
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
