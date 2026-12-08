// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <ranges>
#include <span>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/AtomicAccess.hpp>

// The bulk operations on a shared memory's bytes (plan D5): memory.copy, memory.fill and memory.init, an
// active data segment and a host's write. Each is made of relaxed atomic steps, so that a guest racing with
// it is no data race in Isoline's own code: word-wise only where every pointer it steps through is 8-aligned,
// byte-wise otherwise, never realigning one side against the other. sharedCopy() runs a per-target assembly
// kernel instead where the build has one (HasSharedCopyKernel), as machine code is outside the C++ object
// model, at the best of its tiers the host runs (sharedCopyTiers()).

namespace isoline::runtime
{

namespace detail
{
    /// The bytes one word step moves.
    inline constexpr auto SharedWordBytes = sizeof(uint64_t);
} // namespace detail

/// Copies @p bytes bytes from @p source to @p destination, both in shared memories (the same one, overlapping
/// or not), in relaxed steps: forward where @p destination is at or below @p source, backward otherwise, so
/// that an overlap reads every byte before it is overwritten. Word-wise where both are 8-aligned, byte-wise
/// otherwise.
/// @param steps The steps it is made of.
/// @param destination The first byte written.
/// @param source The first byte read.
/// @param bytes How many bytes.
template <typename Steps>
void relaxedSharedCopyWith(Steps const& steps,
                           std::byte* destination,
                           std::byte const* source,
                           uint64_t bytes) noexcept
{
    auto const words = detail::isAligned(destination, detail::SharedWordBytes)
                               && detail::isAligned(source, detail::SharedWordBytes)
                           ? bytes / detail::SharedWordBytes
                           : 0;
    auto const wordBytes = words * detail::SharedWordBytes;
    auto const copyWord = [&](uint64_t offset) {
        steps.template store<uint64_t>(destination + offset, steps.template load<uint64_t>(source + offset));
    };
    auto const copyByte = [&](uint64_t offset) {
        steps.template store<uint8_t>(destination + offset, steps.template load<uint8_t>(source + offset));
    };
    if (std::less_equal<> {}(destination, source))
    {
        for (auto const word: std::views::iota(uint64_t { 0 }, words))
            copyWord(word * detail::SharedWordBytes);
        for (auto const offset: std::views::iota(wordBytes, bytes))
            copyByte(offset);
        return;
    }
    for (auto const offset: std::views::iota(wordBytes, bytes) | std::views::reverse)
        copyByte(offset);
    for (auto const word: std::views::iota(uint64_t { 0 }, words) | std::views::reverse)
        copyWord(word * detail::SharedWordBytes);
}

/// Sets @p bytes bytes from @p destination in a shared memory to @p value, in relaxed steps: word-wise where
/// @p destination is 8-aligned, byte-wise otherwise.
/// @param steps The steps it is made of.
/// @param destination The first byte written.
/// @param value The byte.
/// @param bytes How many bytes.
template <typename Steps>
void relaxedSharedFillWith(Steps const& steps, std::byte* destination, uint8_t value, uint64_t bytes) noexcept
{
    auto const words =
        detail::isAligned(destination, detail::SharedWordBytes) ? bytes / detail::SharedWordBytes : 0;
    auto const pattern = uint64_t { value } * uint64_t { 0x0101'0101'0101'0101 };
    for (auto const word: std::views::iota(uint64_t { 0 }, words))
        steps.template store<uint64_t>(destination + (word * detail::SharedWordBytes), pattern);
    for (auto const offset: std::views::iota(words * detail::SharedWordBytes, bytes))
        steps.template store<uint8_t>(destination + offset, value);
}

/// Writes @p source, bytes no other agent can see (a data segment, a host's buffer), to a shared memory from
/// @p destination, in relaxed steps: word-wise where @p destination is 8-aligned, byte-wise otherwise. Only
/// the destination is shared, so a word is read from @p source as it lies, at any alignment.
/// @param steps The steps it is made of.
/// @param destination The first byte written.
/// @param source The bytes.
template <typename Steps>
void relaxedSharedWriteWith(Steps const& steps,
                            std::byte* destination,
                            std::span<std::byte const> source) noexcept
{
    auto const bytes = source.size();
    auto const words =
        detail::isAligned(destination, detail::SharedWordBytes) ? bytes / detail::SharedWordBytes : 0;
    for (auto const word: std::views::iota(std::size_t { 0 }, words))
    {
        auto const offset = word * detail::SharedWordBytes;
        auto value = uint64_t {};
        std::memcpy(&value, source.data() + offset, sizeof(value));
        steps.template store<uint64_t>(destination + offset, value);
    }
    for (auto const offset: std::views::iota(words * detail::SharedWordBytes, bytes))
        steps.template store<uint8_t>(destination + offset, std::to_integer<uint8_t>(source[offset]));
}

/// relaxedSharedCopyWith() through the relaxed steps: the portable copy, and the reference the assembly
/// kernel is tested against.
/// @param destination The first byte written.
/// @param source The first byte read.
/// @param bytes How many bytes.
void relaxedSharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;

/// The vector width a per-target copy kernel steps with, each tier one the host must run.
enum class SharedCopyTier : uint8_t
{
    Baseline, ///< What every core of the target runs: SSE2 on x86-64, the one tier of arm64 and of the C++
              ///< steps.
    Wide,     ///< 32-byte vectors: AVX2 on x86-64.
    Evex256,  ///< 32-byte EVEX vectors with opmask tails: AVX-512 VL on x86-64, for a core whose clock drops
              ///< under zmm (execution::ZmmFrequency::Lowered).
    Evex512,  ///< 64-byte zmm vectors with opmask tails: AVX-512 F and BW on x86-64.
};

/// The last SharedCopyTier enumerator.
inline constexpr auto LastSharedCopyTier = SharedCopyTier::Evex512;

/// A tier's kernel: copies @p bytes bytes from @p source to @p destination, overlap-safe, as memmove does.
using SharedCopyEntry = void (*)(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;

/// The widest registers a tier steps with, which decide whether a core's clock drops while it runs.
enum class SharedCopyRegisters : uint8_t
{
    UpTo256, ///< xmm or ymm: no frequency licence on any core.
    Zmm,     ///< zmm: refused where execution::ZmmFrequency is Lowered.
};

/// One tier of a build's kernel: what a CPU must have to run it, and its entry.
struct SharedCopyTierRow
{
    SharedCopyTier tier = SharedCopyTier::Baseline; ///< The tier.
    compiler::machine::CpuFeatures needs {};        ///< The features its instructions need, the OS's
                                                    ///< state included (execution::CpuidFeatureTable's
                                                    ///< osState).
    SharedCopyRegisters registers = SharedCopyRegisters::UpTo256; ///< The widest registers it uses.
    SharedCopyEntry entry = nullptr;                              ///< The kernel.
};

/// This build's kernel tiers, best first; the last needs nothing, so that every CPU of the target runs one.
/// The x86-64 kernel's are AVX-512's two, AVX2's and SSE2's (runtime/SharedCopyX86_64Tiers.cpp); arm64's and
/// the relaxed C++ steps' are one Baseline row each (cmake/IsolineSharedCopyKernel.cmake picks the source).
/// @return The rows.
[[nodiscard]] std::span<SharedCopyTierRow const> sharedCopyTiers() noexcept;

/// The best of @p tiers a CPU runs: the first whose features it has, passing over a zmm row where zmm lowers
/// its clock. Precondition (checked): the last row needs nothing and uses no zmm.
/// @param tiers The rows, best first (sharedCopyTiers(), or a test's).
/// @param features The CPU's features.
/// @param zmm What zmm costs its clock.
/// @return The row.
[[nodiscard]] SharedCopyTierRow const& sharedCopyTierFor(std::span<SharedCopyTierRow const> tiers,
                                                         compiler::machine::CpuFeatures features,
                                                         execution::ZmmFrequency zmm) noexcept;

/// The tier this host runs (sharedCopyTierFor() of sharedCopyTiers(), the host's probed features and its zmm
/// rule). Decided once.
/// @return The tier.
[[nodiscard]] SharedCopyTier hostSharedCopyTier() noexcept;

/// The entry of hostSharedCopyTier(): what sharedCopy() runs, and what generated code calls directly
/// (compiler::ExecutionState::sharedCopyBytes).
/// @return The entry.
[[nodiscard]] SharedCopyEntry hostSharedCopyEntry() noexcept;

/// The kernel of @p tier, where this build's kernel has a row of it, else its last (Baseline) row: the C++
/// steps where the build has no kernel (HasSharedCopyKernel). Precondition: the host runs @p tier.
/// @param tier The tier it steps with.
/// @param destination The first byte written.
/// @param source The first byte read.
/// @param bytes How many bytes.
void sharedCopyKernel(SharedCopyTier tier,
                      std::byte* destination,
                      std::byte const* source,
                      uint64_t bytes) noexcept;

/// memory.copy on a shared memory: overlap-safe, through the assembly kernel at the host's tier where the
/// build has one, else in relaxed steps (relaxedSharedCopy()).
/// @param destination The first byte written.
/// @param source The first byte read.
/// @param bytes How many bytes.
void sharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;

/// memory.fill on a shared memory (relaxedSharedFillWith(), through the relaxed steps).
/// @param destination The first byte written.
/// @param value The byte.
/// @param bytes How many bytes.
void sharedFill(std::byte* destination, uint8_t value, uint64_t bytes) noexcept;

/// memory.init, an active data segment, or a host's write to a shared memory (relaxedSharedWriteWith(),
/// through the relaxed steps).
/// @param destination The first byte written.
/// @param source The bytes, which no other agent can see.
void sharedWrite(std::byte* destination, std::span<std::byte const> source) noexcept;

} // namespace isoline::runtime
