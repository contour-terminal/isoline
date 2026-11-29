// SPDX-License-Identifier: Apache-2.0
// Windows x86-64: the CONTEXT of the exception's EXCEPTION_POINTERS.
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
    /// RegisterTable's numbers to CONTEXT (rax 0 … r15 15).
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(CONTEXT, Rax) },
        { .number = 1, .offset = offsetof(CONTEXT, Rcx) },
        { .number = 2, .offset = offsetof(CONTEXT, Rdx) },
        { .number = 3, .offset = offsetof(CONTEXT, Rbx) },
        { .number = 4, .offset = offsetof(CONTEXT, Rsp) },
        { .number = 5, .offset = offsetof(CONTEXT, Rbp) },
        { .number = 6, .offset = offsetof(CONTEXT, Rsi) },
        { .number = 7, .offset = offsetof(CONTEXT, Rdi) },
        { .number = 8, .offset = offsetof(CONTEXT, R8) },
        { .number = 9, .offset = offsetof(CONTEXT, R9) },
        { .number = 10, .offset = offsetof(CONTEXT, R10) },
        { .number = 11, .offset = offsetof(CONTEXT, R11) },
        { .number = 12, .offset = offsetof(CONTEXT, R12) },
        { .number = 13, .offset = offsetof(CONTEXT, R13) },
        { .number = 14, .offset = offsetof(CONTEXT, R14) },
        { .number = 15, .offset = offsetof(CONTEXT, R15) },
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
    return registerAt(blockOf(context), offsetof(CONTEXT, Rip));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<CONTEXT*>(context)->Rip = programCounter;
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
