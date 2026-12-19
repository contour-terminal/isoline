// SPDX-License-Identifier: Apache-2.0
// FreeBSD arm64: ucontext_t::uc_mcontext.mc_gpregs: gp_x[30], gp_lr, gp_sp, gp_elr (the pc).
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <ucontext.h>

#include <isoline/platform/NativeFaultContext.hpp>

namespace isoline::platform
{

namespace
{
    /// x0 … x29, lr, sp.
    constexpr auto RegisterSlotTable = std::to_array<RegisterSlotRow>({
        { .number = 0, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (0 * sizeof(register_t)) },
        { .number = 1, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (1 * sizeof(register_t)) },
        { .number = 2, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (2 * sizeof(register_t)) },
        { .number = 3, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (3 * sizeof(register_t)) },
        { .number = 4, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (4 * sizeof(register_t)) },
        { .number = 5, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (5 * sizeof(register_t)) },
        { .number = 6, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (6 * sizeof(register_t)) },
        { .number = 7, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (7 * sizeof(register_t)) },
        { .number = 8, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (8 * sizeof(register_t)) },
        { .number = 9, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (9 * sizeof(register_t)) },
        { .number = 10, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (10 * sizeof(register_t)) },
        { .number = 11, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (11 * sizeof(register_t)) },
        { .number = 12, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (12 * sizeof(register_t)) },
        { .number = 13, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (13 * sizeof(register_t)) },
        { .number = 14, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (14 * sizeof(register_t)) },
        { .number = 15, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (15 * sizeof(register_t)) },
        { .number = 16, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (16 * sizeof(register_t)) },
        { .number = 17, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (17 * sizeof(register_t)) },
        { .number = 18, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (18 * sizeof(register_t)) },
        { .number = 19, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (19 * sizeof(register_t)) },
        { .number = 20, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (20 * sizeof(register_t)) },
        { .number = 21, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (21 * sizeof(register_t)) },
        { .number = 22, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (22 * sizeof(register_t)) },
        { .number = 23, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (23 * sizeof(register_t)) },
        { .number = 24, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (24 * sizeof(register_t)) },
        { .number = 25, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (25 * sizeof(register_t)) },
        { .number = 26, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (26 * sizeof(register_t)) },
        { .number = 27, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (27 * sizeof(register_t)) },
        { .number = 28, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (28 * sizeof(register_t)) },
        { .number = 29, .offset = offsetof(mcontext_t, mc_gpregs.gp_x) + (29 * sizeof(register_t)) },
        { .number = 30, .offset = offsetof(mcontext_t, mc_gpregs.gp_lr) },
        { .number = 31, .offset = offsetof(mcontext_t, mc_gpregs.gp_sp) },
    });

    /// The register block: uc_mcontext.
    void const* blockOf(void const* context) noexcept
    {
        return &static_cast<ucontext_t const*>(context)->uc_mcontext;
    }
} // namespace

std::span<RegisterSlotRow const> registerSlotRows() noexcept
{
    return RegisterSlotTable;
}

std::uintptr_t nativeProgramCounter(void const* context) noexcept
{
    return registerAt(blockOf(context), offsetof(mcontext_t, mc_gpregs.gp_elr));
}

void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept
{
    static_cast<ucontext_t*>(context)->uc_mcontext.mc_gpregs.gp_elr = static_cast<register_t>(programCounter);
}

std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept
{
    return registerOf(blockOf(context), RegisterSlotTable, number);
}

} // namespace isoline::platform
