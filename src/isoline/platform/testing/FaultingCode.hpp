// SPDX-License-Identifier: Apache-2.0
#pragma once

// Hand-encoded machine code that faults where a test says, per architecture and calling convention: what
// proves the native fault contexts, the interception and the redirect on every platform without the compiler.
// Each row is a function the test calls through a pointer, its first argument the address it loads from.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include <isoline/platform/Platform.hpp>

namespace isoline::platform::testing
{

/// Which arguments a native call passes in which registers.
enum class ArgumentConvention : uint8_t
{
    SystemV,   ///< x86-64 System V (rdi, rsi, …); arm64's AAPCS64 everywhere (x0, x1, …).
    Microsoft, ///< x86-64 Windows (rcx, rdx, …); arm64 Windows is AAPCS64 as well.
};

/// The convention a native call follows on @p system.
[[nodiscard]] constexpr ArgumentConvention argumentConventionOf(OperatingSystem system) noexcept
{
    return system == OperatingSystem::Windows ? ArgumentConvention::Microsoft : ArgumentConvention::SystemV;
}

/// What a row's function does.
enum class FaultingCodeKind : uint8_t
{
    /// int(void const* address): loads 32 bits from its first argument and returns them; it faults at
    /// faultOffset when the address is inaccessible.
    Load,
    Return, ///< A lone ret: a fault redirected here returns to the load's caller.
    /// int(void const* address, void* pinned): saves the pinned ExecutionState register, loads it from its
    /// second argument, does the faulting load, restores it and returns: what Task 14 drives into applyTrap.
    PinnedEntry,
    /// Where a fault of PinnedEntry is redirected: restores the pinned register as PinnedEntry's epilogue
    /// would, and returns -1.
    Landing,
};

/// One function of hand-encoded code.
struct FaultingCodeRow
{
    Architecture architecture = Architecture::X64;               ///< What it runs on.
    ArgumentConvention convention = ArgumentConvention::SystemV; ///< How its arguments arrive.
    FaultingCodeKind kind = FaultingCodeKind::Load;              ///< What it does.
    std::span<std::byte const> bytes {};                         ///< Its code.
    uint32_t faultOffset = 0; ///< Load, PinnedEntry: the faulting instruction's offset.
    uint8_t addressRegister =
        0; ///< Load, PinnedEntry: the register holding the address, by the target's number.
};

namespace detail
{
    /// @p values as bytes.
    template <std::size_t Count>
    constexpr std::array<std::byte, Count> bytesOf(std::array<uint8_t, Count> values) noexcept
    {
        auto bytes = std::array<std::byte, Count> {};
        for (auto index = std::size_t { 0 }; auto const value: values)
            bytes[index++] = static_cast<std::byte>(value);
        return bytes;
    }

    /// @p words as little-endian bytes: arm64's instructions.
    template <std::size_t Count>
    constexpr std::array<std::byte, Count * 4> wordsOf(std::array<uint32_t, Count> words) noexcept
    {
        auto bytes = std::array<std::byte, Count * 4> {};
        for (auto index = std::size_t { 0 }; auto const word: words)
            for (auto const shift: { 0U, 8U, 16U, 24U })
                bytes[index++] = static_cast<std::byte>((word >> shift) & 0xFFU);
        return bytes;
    }

    // x86-64.
    inline constexpr auto LoadRdi = bytesOf<3>({ 0x8B, 0x07, 0xC3 }); ///< mov eax, [rdi]; ret
    inline constexpr auto LoadRcx = bytesOf<3>({ 0x8B, 0x01, 0xC3 }); ///< mov eax, [rcx]; ret
    inline constexpr auto ReturnX64 = bytesOf<1>({ 0xC3 });           ///< ret
    /// push r15; mov r15, rsi; mov eax, [rdi]; pop r15; ret
    inline constexpr auto PinnedRdi =
        bytesOf<10>({ 0x41, 0x57, 0x49, 0x89, 0xF7, 0x8B, 0x07, 0x41, 0x5F, 0xC3 });
    /// push r15; mov r15, rdx; mov eax, [rcx]; pop r15; ret
    inline constexpr auto PinnedRcx =
        bytesOf<10>({ 0x41, 0x57, 0x49, 0x89, 0xD7, 0x8B, 0x01, 0x41, 0x5F, 0xC3 });
    /// pop r15; mov eax, -1; ret
    inline constexpr auto LandingX64 = bytesOf<8>({ 0x41, 0x5F, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xC3 });

    // arm64.
    inline constexpr auto LoadArm64 = wordsOf<2>({ 0xB940'0000U, 0xD65F'03C0U }); ///< ldr w0, [x0]; ret
    inline constexpr auto ReturnArm64 = wordsOf<1>({ 0xD65F'03C0U });             ///< ret
    /// str x28, [sp, #-16]!; mov x28, x1; ldr w0, [x0]; ldr x28, [sp], #16; ret
    inline constexpr auto PinnedArm64 =
        wordsOf<5>({ 0xF81F'0FFCU, 0xAA01'03FCU, 0xB940'0000U, 0xF841'07FCU, 0xD65F'03C0U });
    /// ldr x28, [sp], #16; mov w0, #-1; ret
    inline constexpr auto LandingArm64 = wordsOf<3>({ 0xF841'07FCU, 0x1280'0000U, 0xD65F'03C0U });
} // namespace detail

/// Every row: per architecture and convention, each kind.
inline constexpr auto FaultingCodeTable = std::to_array<FaultingCodeRow>({
    { Architecture::X64, ArgumentConvention::SystemV, FaultingCodeKind::Load, detail::LoadRdi, 0, 7 },
    { Architecture::X64, ArgumentConvention::SystemV, FaultingCodeKind::Return, detail::ReturnX64, 0, 0 },
    { Architecture::X64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedRdi,
      5,
      7 },
    { Architecture::X64, ArgumentConvention::SystemV, FaultingCodeKind::Landing, detail::LandingX64, 0, 0 },
    { Architecture::X64, ArgumentConvention::Microsoft, FaultingCodeKind::Load, detail::LoadRcx, 0, 1 },
    { Architecture::X64, ArgumentConvention::Microsoft, FaultingCodeKind::Return, detail::ReturnX64, 0, 0 },
    { Architecture::X64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedRcx,
      5,
      1 },
    { Architecture::X64, ArgumentConvention::Microsoft, FaultingCodeKind::Landing, detail::LandingX64, 0, 0 },
    { Architecture::Arm64, ArgumentConvention::SystemV, FaultingCodeKind::Load, detail::LoadArm64, 0, 0 },
    { Architecture::Arm64, ArgumentConvention::SystemV, FaultingCodeKind::Return, detail::ReturnArm64, 0, 0 },
    { Architecture::Arm64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedArm64,
      8,
      0 },
    { Architecture::Arm64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::Landing,
      detail::LandingArm64,
      0,
      0 },
    { Architecture::Arm64, ArgumentConvention::Microsoft, FaultingCodeKind::Load, detail::LoadArm64, 0, 0 },
    { Architecture::Arm64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::Return,
      detail::ReturnArm64,
      0,
      0 },
    { Architecture::Arm64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedArm64,
      8,
      0 },
    { Architecture::Arm64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::Landing,
      detail::LandingArm64,
      0,
      0 },
});

/// The row of (@p architecture, @p convention, @p kind).
/// @return It; std::nullopt for an architecture without rows (Other).
[[nodiscard]] inline std::optional<FaultingCodeRow> faultingCodeOf(Architecture architecture,
                                                                   ArgumentConvention convention,
                                                                   FaultingCodeKind kind) noexcept
{
    for (auto const& row: FaultingCodeTable)
        if (row.architecture == architecture && row.convention == convention && row.kind == kind)
            return row;
    return std::nullopt;
}

} // namespace isoline::platform::testing
