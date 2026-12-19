// SPDX-License-Identifier: Apache-2.0
#pragma once
// The fiber tests' probes, in assembly (CalleeSavedProbeX86_64.S, CalleeSavedProbeArm64.S, and
// CalleeSavedProbeX86_64.asm for Windows x64 under an MSVC front end; CalleeSavedProbeNone.cpp where the
// build has none, whose callee-saved case skips): the callee-saved registers around a callback, and the
// shadow-stack pointer. Test support, linked into no shipped binary.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>

extern "C"
{
    /// Loads @p pattern into the callee-saved registers, calls @p callback(@p context), and stores the
    /// registers' values after it into @p observed, in CalleeSavedProbeTable's order for the platform. The
    /// registers are the caller's again when it returns.
    /// @param pattern The values to load.
    /// @param observed Where the values after the callback go.
    /// @param callback What to call.
    /// @param context Its argument.
    void isolineProbeCalleeSaved(uint64_t const* pattern,
                                 uint64_t* observed,
                                 void (*callback)(void* context),
                                 void* context);

    /// The shadow-stack pointer: x86-64's SSP (rdsspq), arm64's GCSPR_EL0 where chkfeat reports GCS enabled.
    /// @return It; 0 where the thread runs on no shadow stack.
    uint64_t isolineReadShadowStackPointer();
}

namespace isoline::fiber::testing
{

/// The most callee-saved registers a platform's probe covers (arm64's 11 + 8).
inline constexpr std::size_t CalleeSavedSlots = 19;

/// The callee-saved registers' values, one per slot.
using CalleeSavedValues = std::array<uint64_t, CalleeSavedSlots>;

/// The compiler front end a probe row is for, where the probe's assembler depends on it.
enum class ProbeFrontEnd : uint8_t
{
    Any,  ///< Every front end.
    Gnu,  ///< GCC's and Clang's own (MinGW on Windows).
    Msvc, ///< MSVC's and clang-cl's, which alone assemble the MASM probe (src/isoline/fiber/CMakeLists.txt).
};

/// This build's front end: MSVC's wherever the compiler names _MSC_VER.
inline constexpr auto ThisProbeFrontEnd =
#ifdef _MSC_VER
    ProbeFrontEnd::Msvc;
#else
    ProbeFrontEnd::Gnu;
#endif

/// What one platform's probe covers.
struct CalleeSavedProbeRow
{
    platform::OperatingSystem system = platform::OperatingSystem::Linux; ///< The operating system.
    platform::Architecture architecture = platform::Architecture::X64;   ///< The architecture.
    ProbeFrontEnd frontEnd = ProbeFrontEnd::Any;                         ///< The front end it is for.
    std::size_t slots = 0;      ///< How many slots its probe loads and stores; 0 where it has none.
    std::string_view registers; ///< Which registers, slot by slot; or why there is no probe.
};

/// Every platform's probe; a platform without a row has none.
inline constexpr auto CalleeSavedProbeTable = std::to_array<CalleeSavedProbeRow>({
    { .system = platform::OperatingSystem::Linux,
      .architecture = platform::Architecture::X64,
      .slots = 6,
      .registers = "System V: rbx, rbp, r12 to r15" },
    { .system = platform::OperatingSystem::MacOS,
      .architecture = platform::Architecture::X64,
      .slots = 6,
      .registers = "System V: rbx, rbp, r12 to r15" },
    { .system = platform::OperatingSystem::FreeBSD,
      .architecture = platform::Architecture::X64,
      .slots = 6,
      .registers = "System V: rbx, rbp, r12 to r15" },
    { .system = platform::OperatingSystem::Windows,
      .architecture = platform::Architecture::X64,
      .frontEnd = ProbeFrontEnd::Msvc,
      .slots = 18,
      .registers = "Win64: rbx, rbp, rdi, rsi, r12 to r15, the low halves of xmm6 to xmm15" },
    { .system = platform::OperatingSystem::Windows,
      .architecture = platform::Architecture::X64,
      .frontEnd = ProbeFrontEnd::Gnu,
      .slots = 0,
      .registers = "no GNU-assembler Win64 probe; the MASM one needs an MSVC front end" },
    { .system = platform::OperatingSystem::Linux,
      .architecture = platform::Architecture::Arm64,
      .slots = CalleeSavedSlots,
      .registers = "AAPCS64: x19 to x29, d8 to d15" },
    { .system = platform::OperatingSystem::MacOS,
      .architecture = platform::Architecture::Arm64,
      .slots = CalleeSavedSlots,
      .registers = "AAPCS64: x19 to x29, d8 to d15" },
    { .system = platform::OperatingSystem::FreeBSD,
      .architecture = platform::Architecture::Arm64,
      .slots = CalleeSavedSlots,
      .registers = "AAPCS64: x19 to x29, d8 to d15" },
    { .system = platform::OperatingSystem::Windows,
      .architecture = platform::Architecture::Arm64,
      .slots = 0,
      .registers = "no armasm64 probe; SwitchToFiber is the OS's" },
    { .system = platform::OperatingSystem::Linux,
      .architecture = platform::Architecture::Other,
      .slots = 0,
      .registers = "no callee-saved probe for s390x; ucontext is glibc's" },
});

/// The probe row of this build's platform.
/// @return It; none where the platform has no row.
[[nodiscard]] constexpr std::optional<CalleeSavedProbeRow> calleeSavedProbeOfThisPlatform() noexcept
{
    for (auto const& row: CalleeSavedProbeTable)
        if (row.system == platform::ThisPlatform.system
            && row.architecture == platform::ThisPlatform.architecture
            && (row.frontEnd == ProbeFrontEnd::Any || row.frontEnd == ThisProbeFrontEnd))
            return row;
    return std::nullopt;
}

/// Why this build has no callee-saved probe.
/// @return The reason; none where it has one.
[[nodiscard]] constexpr std::optional<std::string_view> calleeSavedProbeAbsence() noexcept
{
    auto const row = calleeSavedProbeOfThisPlatform();
    if (!row)
        return std::string_view { "no callee-saved probe for this platform" };
    if (row->slots == 0)
        return row->registers;
    return std::nullopt;
}

/// How many of the slots this build's platform's probe covers.
/// @return Its row's slots; 0 where it has none.
[[nodiscard]] constexpr std::size_t calleeSavedSlotsOfThisPlatform() noexcept
{
    auto const row = calleeSavedProbeOfThisPlatform();
    return row ? row->slots : 0;
}

/// A pattern of distinct values derived from @p seed, none a valid address.
/// @param seed The pattern's seed.
/// @return The values.
[[nodiscard]] constexpr CalleeSavedValues calleeSavedPattern(uint64_t seed) noexcept
{
    auto values = CalleeSavedValues {};
    auto index = uint64_t { 0 };
    for (auto& value: values)
        value = 0x5A5A'0000'0000'0000ULL ^ (seed << 32U) ^ (0x0101'0101ULL * ++index);
    return values;
}

/// The covered slots of @p values.
/// @param values Values of every slot.
/// @return Those this platform's probe loads and stores.
[[nodiscard]] inline std::span<uint64_t const> coveredSlots(CalleeSavedValues const& values) noexcept
{
    return std::span { values }.first(calleeSavedSlotsOfThisPlatform());
}

/// Runs @p callback with @p pattern in the callee-saved registers.
/// @param pattern What to load.
/// @param callback What to run; called once.
/// @return The registers' values after it.
template <typename Callback>
    requires std::is_invocable_v<Callback&>
[[nodiscard]] CalleeSavedValues probeCalleeSaved(CalleeSavedValues const& pattern, Callback callback)
{
    auto observed = CalleeSavedValues {};
    isolineProbeCalleeSaved(
        pattern.data(),
        observed.data(),
        [](void* context) { (*static_cast<Callback*>(context))(); },
        &callback);
    return observed;
}

/// The shadow-stack pointer.
/// @return It; 0 where the thread runs on no shadow stack.
[[nodiscard]] inline std::uintptr_t readShadowStackPointer() noexcept
{
    return static_cast<std::uintptr_t>(isolineReadShadowStackPointer());
}

} // namespace isoline::fiber::testing
