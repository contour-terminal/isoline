// SPDX-License-Identifier: Apache-2.0
// macOS x86-64: ucontext_t::uc_mcontext->__ss, an __darwin_x86_thread_state64.
#include <sys/ucontext.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/platform/NativeFaultContext.hpp>

namespace isoline::platform
{

namespace
{
    /// RegisterTable's numbers to __darwin_x86_thread_state64 (rax 0 … r15 15).
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(__darwin_x86_thread_state64, __rax) },
        { .number = 1, .offset = offsetof(__darwin_x86_thread_state64, __rcx) },
        { .number = 2, .offset = offsetof(__darwin_x86_thread_state64, __rdx) },
        { .number = 3, .offset = offsetof(__darwin_x86_thread_state64, __rbx) },
        { .number = 4, .offset = offsetof(__darwin_x86_thread_state64, __rsp) },
        { .number = 5, .offset = offsetof(__darwin_x86_thread_state64, __rbp) },
        { .number = 6, .offset = offsetof(__darwin_x86_thread_state64, __rsi) },
        { .number = 7, .offset = offsetof(__darwin_x86_thread_state64, __rdi) },
        { .number = 8, .offset = offsetof(__darwin_x86_thread_state64, __r8) },
        { .number = 9, .offset = offsetof(__darwin_x86_thread_state64, __r9) },
        { .number = 10, .offset = offsetof(__darwin_x86_thread_state64, __r10) },
        { .number = 11, .offset = offsetof(__darwin_x86_thread_state64, __r11) },
        { .number = 12, .offset = offsetof(__darwin_x86_thread_state64, __r12) },
        { .number = 13, .offset = offsetof(__darwin_x86_thread_state64, __r13) },
        { .number = 14, .offset = offsetof(__darwin_x86_thread_state64, __r14) },
        { .number = 15, .offset = offsetof(__darwin_x86_thread_state64, __r15) },
    });

    /// The register block: uc_mcontext->__ss.
    void const* blockOf(void const* context) noexcept
    {
        return &static_cast<ucontext_t const*>(context)->uc_mcontext->__ss;
    }
} // namespace

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return RegisterSlotTable;
}

std::uintptr_t nativeProgramCounter(void const* context) noexcept
{
    return registerAt(blockOf(context), offsetof(__darwin_x86_thread_state64, __rip));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<ucontext_t*>(context)->uc_mcontext->__ss.__rip = programCounter;
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
