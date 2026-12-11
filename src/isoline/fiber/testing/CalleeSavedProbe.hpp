// SPDX-License-Identifier: Apache-2.0
#pragma once
// The fiber tests' probes, in the Switch backend's assembly (CalleeSavedProbeX86_64.S,
// CalleeSavedProbeArm64.S; CalleeSavedProbeNone.cpp where the build has no Switch backend, whose fiber cases
// skip): the callee-saved registers around a callback, and the shadow-stack pointer. Test support, linked
// into no shipped binary.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>

extern "C"
{
    /// Loads @p pattern into the callee-saved registers, calls @p callback(@p context), and stores the
    /// registers' values after it into @p observed: x86-64 rbx, rbp, r12 to r15 (slots 0 to 5); arm64 x19 to
    /// x29 and d8 to d15 (slots 0 to 18). The registers are the caller's again when it returns.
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

/// The most callee-saved registers an architecture's probe covers (arm64's 11 + 8).
inline constexpr std::size_t CalleeSavedSlots = 19;

/// The callee-saved registers' values, one per slot.
using CalleeSavedValues = std::array<uint64_t, CalleeSavedSlots>;

/// How many of the slots this build's architecture's probe covers.
/// @return 6 on x86-64, 19 on arm64, 0 elsewhere.
[[nodiscard]] constexpr std::size_t calleeSavedSlotsOfThisArchitecture() noexcept
{
    switch (platform::ThisPlatform.architecture)
    {
        case platform::Architecture::X64: return 6;
        case platform::Architecture::Arm64: return CalleeSavedSlots;
        case platform::Architecture::Other: return 0;
    }
    return 0;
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
/// @return Those this architecture's probe loads and stores.
[[nodiscard]] inline std::span<uint64_t const> coveredSlots(CalleeSavedValues const& values) noexcept
{
    return std::span { values }.first(calleeSavedSlotsOfThisArchitecture());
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
