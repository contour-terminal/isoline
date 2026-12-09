// SPDX-License-Identifier: Apache-2.0
#pragma once

// The SHA-256 digests of a CompiledCode's bytes and metadata, for the determinism checks: equal digests
// within a process (Compiler.isDeterministic) and across two (tests/determinism). Test support, linked into
// no shipped binary.

#include <core/Sha256.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/compiler/CompiledCode.hpp>

namespace isoline::compiler::testing
{

/// The two digests of a CompiledCode: its code bytes, and its metadata, apart, so that a golden that changes
/// says which of the two did.
struct CodeDigests
{
    core::Sha256::Digest code;     ///< The digest of the code bytes.
    core::Sha256::Digest metadata; ///< The digest of every metadata field, in declaration order.

    /// Whether both are equal.
    [[nodiscard]] bool operator==(CodeDigests const&) const = default;
};

namespace detail
{

    /// Feeds @p value to @p hasher as eight little-endian bytes.
    inline void hashWord(core::Sha256& hasher, uint64_t value)
    {
        auto little = std::array<std::byte, sizeof(uint64_t)> {};
        for (auto& byte: little)
        {
            byte = static_cast<std::byte>(value & 0xffU);
            value >>= 8U;
        }
        hasher.update(little);
    }

    /// Feeds @p values to @p hasher, prefixed by their count.
    inline void hashWords(core::Sha256& hasher, auto const& values)
    {
        hashWord(hasher, values.size());
        for (auto const value: values)
            hashWord(hasher, value);
    }

    /// Feeds @p code's bytes to @p codeHasher and every metadata field to @p metadataHasher (which may be the
    /// same hasher, after the bytes).
    inline void hashCompiledCode(CompiledCode const& code,
                                 core::Sha256& codeHasher,
                                 core::Sha256& metadataHasher)
    {
        // Every field of CompiledCode, by name: a field added to it fails to compile here until it is hashed
        // below (or named as not hashed, with the reason). config is not: it is the compile's input, which a
        // digest's caller already names (Compiler_test's configs, the goldens' row and mode). codeBytes is
        // not either: it is bytes.size() while the code is held, and the digests are of held code.
        auto const& [config,
                     bytes,
                     codeBytes,
                     functionOffsets,
                     adapterOffsets,
                     trampolineOffset,
                     trapExitOffset,
                     frameCosts,
                     hostScratchValues,
                     adapterAreaBytes,
                     dataRanges,
                     faultSites,
                     frames,
                     unwindRecords,
                     callTargets,
                     unwindTableOffset,
                     unwindTableBytes,
                     branchTargets,
                     wideValues,
                     contextReload] = code;
        hashWord(codeHasher, bytes.size());
        codeHasher.update(bytes);
        hashWords(metadataHasher, functionOffsets);
        hashWords(metadataHasher, adapterOffsets);
        hashWord(metadataHasher, trampolineOffset);
        hashWords(metadataHasher, frameCosts);
        hashWords(metadataHasher, hostScratchValues);
        hashWords(metadataHasher, adapterAreaBytes);
        hashWord(metadataHasher, trapExitOffset);
        hashWord(metadataHasher, dataRanges.size());
        for (auto const& range: dataRanges)
        {
            hashWord(metadataHasher, range.offset);
            hashWord(metadataHasher, range.size);
        }
        hashWord(metadataHasher, faultSites.size());
        for (auto const& site: faultSites)
        {
            hashWord(metadataHasher, site.codeOffset);
            hashWord(metadataHasher, site.memory);
            hashWord(metadataHasher, std::to_underlying(site.trap));
            hashWord(metadataHasher, std::to_underlying(site.stepCountdown.kind));
            hashWord(metadataHasher, site.stepCountdown.registerNumber);
            hashWord(metadataHasher,
                     static_cast<uint64_t>(static_cast<int64_t>(site.stepCountdown.frameDisplacement)));
        }
        hashWord(metadataHasher, frames.size());
        for (auto const& frame: frames)
        {
            hashWord(metadataHasher, frame.functionOffset);
            hashWord(metadataHasher, frame.functionBytes);
            hashWord(metadataHasher, frame.prologueBytes);
            hashWord(metadataHasher, frame.firstRecord);
            hashWord(metadataHasher, frame.recordCount);
            hashWord(metadataHasher, std::to_underlying(frame.signing));
        }
        hashWord(metadataHasher, unwindRecords.size());
        for (auto const& record: unwindRecords)
        {
            hashWord(metadataHasher, record.function);
            hashWord(metadataHasher, record.prologueOffset);
            hashWord(metadataHasher, std::to_underlying(record.operation));
            hashWord(metadataHasher, record.registerNumber);
            hashWord(metadataHasher, record.size);
        }
        hashWords(metadataHasher, callTargets);
        hashWord(metadataHasher, unwindTableOffset);
        hashWord(metadataHasher, unwindTableBytes);
        hashWord(metadataHasher, std::to_underlying(branchTargets));
        // Hashed only when set, the last field: a scalar module's digests stay P5's, so its goldens do too.
        if (wideValues == machine::WideValues::Yes)
            hashWord(metadataHasher, std::to_underlying(wideValues));
        // Hashed only when set too: a module without a cross-instance tail call keeps P5's digests.
        if (contextReload == machine::ContextReload::AfterEveryCall)
            hashWord(metadataHasher, std::to_underlying(contextReload));
    }

} // namespace detail

/// The digests of @p code: its bytes, and apart from them every metadata field, each vector prefixed by its
/// size, every word in little endian order, so that the digests are the same on every host.
[[nodiscard]] inline CodeDigests digestsOf(CompiledCode const& code)
{
    auto codeHasher = core::Sha256 {};
    auto metadataHasher = core::Sha256 {};
    detail::hashCompiledCode(code, codeHasher, metadataHasher);
    return CodeDigests { .code = codeHasher.finish(), .metadata = metadataHasher.finish() };
}

/// The one digest of @p code: its bytes, then every metadata field (digestsOf()'s two inputs in one stream),
/// for a check that needs only equality and for the x86-64 goldens.
[[nodiscard]] inline core::Sha256::Digest digestOf(CompiledCode const& code)
{
    auto hasher = core::Sha256 {};
    detail::hashCompiledCode(code, hasher, hasher);
    return hasher.finish();
} // namespace detail

/// @p digest in lower-case hexadecimal.
[[nodiscard]] inline std::string hexOf(core::Sha256::Digest const& digest)
{
    constexpr auto Digits = std::string_view { "0123456789abcdef" };
    auto text = std::string {};
    for (auto const byte: digest)
    {
        text.push_back(Digits[std::to_integer<std::size_t>(byte) >> 4U]);
        text.push_back(Digits[std::to_integer<std::size_t>(byte) & 0xfU]);
    }
    return text;
}

} // namespace isoline::compiler::testing
