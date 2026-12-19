// SPDX-License-Identifier: Apache-2.0
#pragma once

// Hand-encoded machine code that faults where a test says, per architecture and calling convention: what
// proves the native fault contexts, the interception and the redirect on every platform without the compiler.
// Each row is a function the test calls through a pointer, its first argument the address it loads from.

#include <algorithm>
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

/// What a row's function does. Each resumes, after a fault, at resumeOffset: on x86-64 the return site of its
/// call of its faulting body, which the shadow stack holds, as Windows admits no other continuation under
/// enforced CET (docs/platform.md, "A fault resumes at a return, not a jump"). The site pops the shadow stack
/// back to the pointer the function read before the call, which covers Linux (the fault's own pointer comes
/// back) and Windows (it already popped past the site) alike, and does nothing where shadow stacks are off.
enum class FaultingCodeKind : uint8_t
{
    /// int(void const* address): loads 32 bits from its first argument and returns them; it faults at
    /// faultOffset when the address is inaccessible, and a fault resumed at resumeOffset returns to its
    /// caller.
    Load,
    /// int(void const* address, void* executionState, void* instance, void* frame): saves the three pinned
    /// registers (PinnedRegistersTable), loads them from its other arguments, does the faulting load,
    /// restores them and returns -1: what the fault handler's tests drive into applyTrap. A fault resumed at
    /// resumeOffset does the same.
    PinnedEntry,
};

/// One function of hand-encoded code.
struct FaultingCodeRow
{
    Architecture architecture = Architecture::X64;               ///< What it runs on.
    ArgumentConvention convention = ArgumentConvention::SystemV; ///< How its arguments arrive.
    FaultingCodeKind kind = FaultingCodeKind::Load;              ///< What it does.
    std::span<std::byte const> bytes {};                         ///< Its code.
    uint32_t faultOffset = 0;                                    ///< The faulting instruction's offset.
    uint32_t resumeOffset = 0;   ///< Where a fault resumes, an offset into bytes (above).
    uint8_t addressRegister = 0; ///< The register holding the address, by the target's number.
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

    /// @p first, then @p second.
    template <std::size_t First, std::size_t Second>
    constexpr std::array<std::byte, First + Second> concatenated(std::array<std::byte, First> const& first,
                                                                 std::array<std::byte, Second> const& second)
    {
        auto bytes = std::array<std::byte, First + Second> {};
        std::ranges::copy(first, bytes.begin());
        std::ranges::copy(second, bytes.begin() + First);
        return bytes;
    }

    // x86-64. Each function keeps its entry rsp in rbx and the shadow-stack pointer it read (0 where shadow
    // stacks are off) at [rbx - 8], calls its body, and at the return site (resumeOffset) pops the shadow
    // stack back to that pointer: nothing for a 0 pointer or a 0 current one, else (saved - current) / 8
    // entries; rdx and rcx count, volatile in both conventions.
    //
    //   push rbx; mov rbx, rsp; xor edx, edx; rdsspq rdx; push rdx; call body
    //   resume: mov rdx, [rbx - 8]; test rdx, rdx; jz done; xor ecx, ecx; rdsspq rcx; test rcx, rcx; jz done;
    //           sub rdx, rcx; shr rdx, 3; jz done; incsspq rdx
    //   done:   mov rsp, rbx; pop rbx; ret
    //   body:   mov eax, [rdi]; ret          (Microsoft: [rcx])
    inline constexpr auto LoadFrameX64 = bytesOf<57>(
        { 0x53, 0x48, 0x89, 0xE3, 0x31, 0xD2, 0xF3, 0x48, 0x0F, 0x1E, 0xCA, 0x52, 0xE8, 0x28, 0x00,
          0x00, 0x00, 0x48, 0x8B, 0x53, 0xF8, 0x48, 0x85, 0xD2, 0x74, 0x1A, 0x31, 0xC9, 0xF3, 0x48,
          0x0F, 0x1E, 0xC9, 0x48, 0x85, 0xC9, 0x74, 0x0E, 0x48, 0x29, 0xCA, 0x48, 0xC1, 0xEA, 0x03,
          0x74, 0x05, 0xF3, 0x48, 0x0F, 0xAE, 0xEA, 0x48, 0x89, 0xDC, 0x5B, 0xC3 });
    inline constexpr auto LoadRdi = concatenated(LoadFrameX64, bytesOf<3>({ 0x8B, 0x07, 0xC3 }));
    inline constexpr auto LoadRcx = concatenated(LoadFrameX64, bytesOf<3>({ 0x8B, 0x01, 0xC3 }));
    /// Where Load's body faults, and where a fault resumes.
    inline constexpr auto LoadFaultX64 = uint32_t { 57 };
    inline constexpr auto LoadResumeX64 = uint32_t { 17 };

    //   push r15; push r14; push rbp; push rbx; mov rbx, rsp; mov r15, rsi; mov r14, rdx; mov rbp, rcx
    //                                           (Microsoft: mov r15, rdx; mov r14, r8; mov rbp, r9)
    //   xor edx, edx; rdsspq rdx; push rdx; call body
    //   resume: (as Load's)
    //   done:   mov rsp, rbx; pop rbx; pop rbp; pop r14; pop r15; mov eax, -1; ret
    //   body:   mov eax, [rdi]; ret          (Microsoft: [rcx])
    inline constexpr auto PinnedPinsRdi = bytesOf<18>({ 0x41,
                                                        0x57,
                                                        0x41,
                                                        0x56,
                                                        0x55,
                                                        0x53,
                                                        0x48,
                                                        0x89,
                                                        0xE3,
                                                        0x49,
                                                        0x89,
                                                        0xF7,
                                                        0x49,
                                                        0x89,
                                                        0xD6,
                                                        0x48,
                                                        0x89,
                                                        0xCD });
    inline constexpr auto PinnedPinsRcx = bytesOf<18>({ 0x41,
                                                        0x57,
                                                        0x41,
                                                        0x56,
                                                        0x55,
                                                        0x53,
                                                        0x48,
                                                        0x89,
                                                        0xE3,
                                                        0x49,
                                                        0x89,
                                                        0xD7,
                                                        0x4D,
                                                        0x89,
                                                        0xC6,
                                                        0x4C,
                                                        0x89,
                                                        0xCD });
    inline constexpr auto PinnedFrameX64 = bytesOf<63>(
        { 0x31, 0xD2, 0xF3, 0x48, 0x0F, 0x1E, 0xCA, 0x52, 0xE8, 0x32, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x53,
          0xF8, 0x48, 0x85, 0xD2, 0x74, 0x1A, 0x31, 0xC9, 0xF3, 0x48, 0x0F, 0x1E, 0xC9, 0x48, 0x85, 0xC9,
          0x74, 0x0E, 0x48, 0x29, 0xCA, 0x48, 0xC1, 0xEA, 0x03, 0x74, 0x05, 0xF3, 0x48, 0x0F, 0xAE, 0xEA,
          0x48, 0x89, 0xDC, 0x5B, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0xC3 });
    inline constexpr auto PinnedRdi =
        concatenated(concatenated(PinnedPinsRdi, PinnedFrameX64), bytesOf<3>({ 0x8B, 0x07, 0xC3 }));
    inline constexpr auto PinnedRcx =
        concatenated(concatenated(PinnedPinsRcx, PinnedFrameX64), bytesOf<3>({ 0x8B, 0x01, 0xC3 }));
    /// Where PinnedEntry's body faults, and where a fault resumes.
    inline constexpr auto PinnedFaultX64 = uint32_t { 81 };
    inline constexpr auto PinnedResumeX64 = uint32_t { 31 };

    // arm64: no shadow stack asks for a return site (Linux's GCS restores through sigreturn and admits any
    // pc), so a fault resumes at the function's own ret, or at a landing appended to it.
    inline constexpr auto LoadArm64 = wordsOf<2>({ 0xB940'0000U, 0xD65F'03C0U }); ///< ldr w0, [x0]; ret
    /// stp x27, x28, [sp, #-32]!; str x29, [sp, #16]; mov x28, x1; mov x27, x2; mov x29, x3; ldr w0, [x0];
    /// ldr x29, [sp, #16]; ldp x27, x28, [sp], #32; ret; then the landing a fault resumes at:
    /// ldr x29, [sp, #16]; ldp x27, x28, [sp], #32; mov w0, #-1; ret
    inline constexpr auto PinnedArm64 = wordsOf<13>({ 0xA9BE'73FBU,
                                                      0xF900'0BFDU,
                                                      0xAA01'03FCU,
                                                      0xAA02'03FBU,
                                                      0xAA03'03FDU,
                                                      0xB940'0000U,
                                                      0xF940'0BFDU,
                                                      0xA8C2'73FBU,
                                                      0xD65F'03C0U,
                                                      0xF940'0BFDU,
                                                      0xA8C2'73FBU,
                                                      0x1280'0000U,
                                                      0xD65F'03C0U });
} // namespace detail

/// Every row: per architecture and convention, each kind.
inline constexpr auto FaultingCodeTable = std::to_array<FaultingCodeRow>({
    { Architecture::X64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::Load,
      detail::LoadRdi,
      detail::LoadFaultX64,
      detail::LoadResumeX64,
      7 },
    { Architecture::X64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedRdi,
      detail::PinnedFaultX64,
      detail::PinnedResumeX64,
      7 },
    { Architecture::X64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::Load,
      detail::LoadRcx,
      detail::LoadFaultX64,
      detail::LoadResumeX64,
      1 },
    { Architecture::X64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedRcx,
      detail::PinnedFaultX64,
      detail::PinnedResumeX64,
      1 },
    { Architecture::Arm64, ArgumentConvention::SystemV, FaultingCodeKind::Load, detail::LoadArm64, 0, 4, 0 },
    { Architecture::Arm64,
      ArgumentConvention::SystemV,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedArm64,
      20,
      36,
      0 },
    { Architecture::Arm64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::Load,
      detail::LoadArm64,
      0,
      4,
      0 },
    { Architecture::Arm64,
      ArgumentConvention::Microsoft,
      FaultingCodeKind::PinnedEntry,
      detail::PinnedArm64,
      20,
      36,
      0 },
});

static_assert(
    [] {
        for (auto const& row: FaultingCodeTable)
            if (row.faultOffset >= row.bytes.size() || row.resumeOffset >= row.bytes.size())
                return false;
        return true;
    }(),
    "every row faults and resumes within its own code");

/// The registers PinnedEntry pins, by the target's numbers: the roles the architecture's generated code
/// gives them (the plan's Decisions: x86-64 r15, r14, rbp; arm64 x28, x27, x29), which a target row's
/// RegisterRoles must equal.
struct PinnedRegisters
{
    Architecture architecture = Architecture::X64; ///< The architecture; equal to the row's index.
    uint8_t executionState = 0;                    ///< PinnedEntry's second argument goes here.
    uint8_t instanceContext = 0;                   ///< Its third.
    uint8_t framePointer = 0;                      ///< Its fourth.
};

/// Every architecture with FaultingCode rows, at its enumerator's index.
inline constexpr auto PinnedRegistersTable = std::to_array<PinnedRegisters>({
    { .architecture = Architecture::X64, .executionState = 15, .instanceContext = 14, .framePointer = 5 },
    { .architecture = Architecture::Arm64, .executionState = 28, .instanceContext = 27, .framePointer = 29 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: PinnedRegistersTable)
            if (static_cast<std::size_t>(row.architecture) != index++)
                return false;
        return true;
    }(),
    "PinnedRegistersTable holds one row per Architecture with code, at its enumerator's index");

/// The registers PinnedEntry pins on @p architecture.
/// @return Them; std::nullopt for an architecture without rows (Other).
[[nodiscard]] inline std::optional<PinnedRegisters> pinnedRegistersOf(Architecture architecture) noexcept
{
    auto const index = static_cast<std::size_t>(architecture);
    if (index >= PinnedRegistersTable.size())
        return std::nullopt;
    return PinnedRegistersTable[index];
}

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
