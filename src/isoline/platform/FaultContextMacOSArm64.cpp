// SPDX-License-Identifier: Apache-2.0
// macOS arm64: ucontext_t::uc_mcontext->__ss, an arm_thread_state64_t; the pc through its accessors. Isoline
// builds plain arm64, where they read and store the address as it is. On arm64e (pointer authentication,
// Apple's own binaries) get_pc strips the state's signature, and set_pc_fptr takes a function pointer signed
// with the process's instruction key, authenticates it, and re-signs it for the thread state: an arm64e build
// must sign a raw address before passing it.
#include <sys/ucontext.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/platform/NativeFaultContext.hpp>
#include <mach/arm/thread_status.h>

namespace isoline::platform
{

namespace
{
    /// x0 … x28, fp, lr, sp.
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(__darwin_arm_thread_state64, __x) + (0 * sizeof(uint64_t)) },
        { .number = 1, .offset = offsetof(__darwin_arm_thread_state64, __x) + (1 * sizeof(uint64_t)) },
        { .number = 2, .offset = offsetof(__darwin_arm_thread_state64, __x) + (2 * sizeof(uint64_t)) },
        { .number = 3, .offset = offsetof(__darwin_arm_thread_state64, __x) + (3 * sizeof(uint64_t)) },
        { .number = 4, .offset = offsetof(__darwin_arm_thread_state64, __x) + (4 * sizeof(uint64_t)) },
        { .number = 5, .offset = offsetof(__darwin_arm_thread_state64, __x) + (5 * sizeof(uint64_t)) },
        { .number = 6, .offset = offsetof(__darwin_arm_thread_state64, __x) + (6 * sizeof(uint64_t)) },
        { .number = 7, .offset = offsetof(__darwin_arm_thread_state64, __x) + (7 * sizeof(uint64_t)) },
        { .number = 8, .offset = offsetof(__darwin_arm_thread_state64, __x) + (8 * sizeof(uint64_t)) },
        { .number = 9, .offset = offsetof(__darwin_arm_thread_state64, __x) + (9 * sizeof(uint64_t)) },
        { .number = 10, .offset = offsetof(__darwin_arm_thread_state64, __x) + (10 * sizeof(uint64_t)) },
        { .number = 11, .offset = offsetof(__darwin_arm_thread_state64, __x) + (11 * sizeof(uint64_t)) },
        { .number = 12, .offset = offsetof(__darwin_arm_thread_state64, __x) + (12 * sizeof(uint64_t)) },
        { .number = 13, .offset = offsetof(__darwin_arm_thread_state64, __x) + (13 * sizeof(uint64_t)) },
        { .number = 14, .offset = offsetof(__darwin_arm_thread_state64, __x) + (14 * sizeof(uint64_t)) },
        { .number = 15, .offset = offsetof(__darwin_arm_thread_state64, __x) + (15 * sizeof(uint64_t)) },
        { .number = 16, .offset = offsetof(__darwin_arm_thread_state64, __x) + (16 * sizeof(uint64_t)) },
        { .number = 17, .offset = offsetof(__darwin_arm_thread_state64, __x) + (17 * sizeof(uint64_t)) },
        { .number = 18, .offset = offsetof(__darwin_arm_thread_state64, __x) + (18 * sizeof(uint64_t)) },
        { .number = 19, .offset = offsetof(__darwin_arm_thread_state64, __x) + (19 * sizeof(uint64_t)) },
        { .number = 20, .offset = offsetof(__darwin_arm_thread_state64, __x) + (20 * sizeof(uint64_t)) },
        { .number = 21, .offset = offsetof(__darwin_arm_thread_state64, __x) + (21 * sizeof(uint64_t)) },
        { .number = 22, .offset = offsetof(__darwin_arm_thread_state64, __x) + (22 * sizeof(uint64_t)) },
        { .number = 23, .offset = offsetof(__darwin_arm_thread_state64, __x) + (23 * sizeof(uint64_t)) },
        { .number = 24, .offset = offsetof(__darwin_arm_thread_state64, __x) + (24 * sizeof(uint64_t)) },
        { .number = 25, .offset = offsetof(__darwin_arm_thread_state64, __x) + (25 * sizeof(uint64_t)) },
        { .number = 26, .offset = offsetof(__darwin_arm_thread_state64, __x) + (26 * sizeof(uint64_t)) },
        { .number = 27, .offset = offsetof(__darwin_arm_thread_state64, __x) + (27 * sizeof(uint64_t)) },
        { .number = 28, .offset = offsetof(__darwin_arm_thread_state64, __x) + (28 * sizeof(uint64_t)) },
        { .number = 29, .offset = offsetof(__darwin_arm_thread_state64, __fp) },
        { .number = 30, .offset = offsetof(__darwin_arm_thread_state64, __lr) },
        { .number = 31, .offset = offsetof(__darwin_arm_thread_state64, __sp) },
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
    return static_cast<std::uintptr_t>(
        arm_thread_state64_get_pc(static_cast<ucontext_t const*>(context)->uc_mcontext->__ss));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    // The pc as a function pointer: stored as it is on arm64; arm64e needs it signed first (see above).
    arm_thread_state64_set_pc_fptr(static_cast<ucontext_t*>(context)->uc_mcontext->__ss,
                                   reinterpret_cast<void*>(programCounter));
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
