// SPDX-License-Identifier: Apache-2.0
// Linux's shadow stacks: map_shadow_stack(2) (Linux 6.6 on x86-64, 6.13 on arm64) with
// SHADOW_STACK_SET_TOKEN, which puts a restore token (x86-64) or a cap token (arm64) in the top 8 bytes, and
// munmap. The system call's number and flag are spelled here because older kernel headers lack them (as
// ShadowStackStatusLinux.cpp spells ARCH_SHSTK_*); the number is the same on every architecture (the generic
// system call table).
#include <sys/mman.h>
#include <sys/syscall.h>

#include <cstddef>
#include <cstdint>
#include <expected>

#include <unistd.h>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>

namespace isoline::fiber
{

namespace
{
    /// map_shadow_stack(2)'s system call number (include/uapi/asm-generic/unistd.h).
    constexpr auto MapShadowStackCall = long { 453 };

    /// map_shadow_stack(2)'s flag that puts a token at the top (SHADOW_STACK_SET_TOKEN).
    constexpr auto ShadowStackSetToken = 1UL;
} // namespace

std::expected<ShadowStackRegion, FiberError> SystemShadowStackAllocator::map(uint64_t bytes) noexcept
{
    auto const address =
        syscall(MapShadowStackCall, 0UL, static_cast<unsigned long>(bytes), ShadowStackSetToken);
    if (address == -1)
        return std::unexpected { FiberError::ShadowStackUnavailable };
    return ShadowStackRegion { .base = static_cast<std::uintptr_t>(address), .bytes = bytes };
}

void SystemShadowStackAllocator::unmap(ShadowStackRegion region) noexcept
{
    munmap(reinterpret_cast<void*>(region.base), static_cast<std::size_t>(region.bytes));
}

} // namespace isoline::fiber
