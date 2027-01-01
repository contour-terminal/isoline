// SPDX-License-Identifier: Apache-2.0
#pragma once

// The SHA-256 digests of a CompiledCode's bytes and metadata, for the determinism checks: equal digests
// within a process (Compiler.isDeterministic) and across two (tests/determinism). Test support, linked into
// no shipped binary.

#include <core/Sha256.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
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
                     tailCodeOffsets,
                     typedEntryOffsets,
                     hostAdapterOffsets,
                     hostScratchValues,
                     adapterAreaBytes,
                     dataRanges,
                     constantPoolOffset,
                     constantPoolBytes,
                     faultSites,
                     frames,
                     unwindRecords,
                     callTargets,
                     unwindTableOffset,
                     unwindTableBytes,
                     branchTargets,
                     exceptionSites,
                     handlers,
                     catches,
                     landingPads,
                     stackMaps,
                     stackMapSlots,
                     wideValues,
                     contextReload,
                     contextSlots] = code;
        hashWord(codeHasher, bytes.size());
        codeHasher.update(bytes);
        hashWords(metadataHasher, functionOffsets);
        hashWords(metadataHasher, adapterOffsets);
        hashWord(metadataHasher, trampolineOffset);
        hashWords(metadataHasher, frameCosts);
        hashWords(metadataHasher, tailCodeOffsets);
        hashWords(metadataHasher, typedEntryOffsets);
        hashWords(metadataHasher, hostAdapterOffsets);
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
        // Hashed only when set, ahead of the early return below: a scalar module's digests stay P5's, so its
        // goldens do too.
        if (wideValues == machine::WideValues::Yes)
            hashWord(metadataHasher, std::to_underlying(wideValues));
        // Hashed only when set too: a module without a cross-instance tail call keeps P5's digests.
        if (contextReload == machine::ContextReload::AfterEveryCall)
            hashWord(metadataHasher, std::to_underlying(contextReload));
        // And the context slot imports (#576) only where there are some.
        for (auto const& import: contextSlots)
        {
            hashWord(metadataHasher, import.function);
            hashWord(metadataHasher, std::to_underlying(import.access.direction));
            hashWord(metadataHasher, std::to_underlying(import.access.width));
            hashWord(metadataHasher, import.access.slot);
        }
        // And the vector constants' place only where there are some (P5b D11): code without keeps its digest.
        if (constantPoolBytes != 0)
        {
            hashWord(metadataHasher, constantPoolOffset);
            hashWord(metadataHasher, constantPoolBytes);
        }
        // Exception handling's records and the frames' spill ranges (P5b D15, D16) follow only where the code
        // has any, so that code without them keeps the digest it had before they existed (the goldens).
        auto const hasSpillRange = std::ranges::any_of(frames, [](FrameDescription const& frame) {
            return frame.spillOffset != 0 || frame.spillBytes != 0;
        });
        if (!hasSpillRange && exceptionSites.empty() && handlers.empty() && catches.empty()
            && landingPads.empty() && stackMaps.empty() && stackMapSlots.empty())
            return;
        for (auto const& frame: frames)
        {
            hashWord(metadataHasher, static_cast<uint64_t>(static_cast<int64_t>(frame.spillOffset)));
            hashWord(metadataHasher, frame.spillBytes);
        }
        hashWord(metadataHasher, exceptionSites.size());
        for (auto const& site: exceptionSites)
        {
            hashWord(metadataHasher, site.returnOffset);
            hashWord(metadataHasher, site.codeIndex);
            hashWord(metadataHasher, site.labelDepth);
            hashWord(metadataHasher, site.innermostHandler);
            hashWord(metadataHasher, site.firstLandingPad);
            hashWord(metadataHasher, site.landingPadCount);
            hashWord(metadataHasher, site.stackMap);
            hashWord(metadataHasher, std::to_underlying(site.kind));
        }
        hashWord(metadataHasher, handlers.size());
        for (auto const& handler: handlers)
        {
            hashWord(metadataHasher, handler.labelDepth);
            hashWord(metadataHasher, handler.parent);
            hashWord(metadataHasher, handler.clausesBegin);
            hashWord(metadataHasher, handler.clausesCount);
        }
        hashWord(metadataHasher, catches.size());
        for (auto const& clause: catches)
        {
            hashWord(metadataHasher, std::to_underlying(clause.kind));
            hashWord(metadataHasher, clause.tag);
        }
        hashWords(metadataHasher, landingPads);
        hashWord(metadataHasher, stackMaps.size());
        for (auto const& entry: stackMaps)
        {
            hashWord(metadataHasher, entry.codeOffset);
            hashWord(metadataHasher, entry.firstSlot);
            hashWord(metadataHasher, entry.slotCount);
            hashWord(metadataHasher, entry.opaqueCount);
        }
        hashWord(metadataHasher, stackMapSlots.size());
        for (auto const slot: stackMapSlots)
            hashWord(metadataHasher, static_cast<uint64_t>(static_cast<int64_t>(slot)));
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

/// Whether a digest covers a CompiledCode's exception records.
enum class ExceptionRecords : uint8_t
{
    Kept,     ///< As compiled.
    Stripped, ///< Its sites, handlers, clauses, pads, maps and slots cleared, and its frames' spill ranges
              ///< zero.
};

/// @p code with its exception records stripped (P5b Decisions D15, D16): what a compile whose features hold
/// exception handling adds to the code of a module that uses none, records only, so that the rest compares
/// with a compile without the feature (Compiler.p5CorpusIsByteIdenticalAtAll).
[[nodiscard]] inline CompiledCode withoutExceptionRecords(CompiledCode code)
{
    code.exceptionSites.clear();
    code.handlers.clear();
    code.catches.clear();
    code.landingPads.clear();
    code.stackMaps.clear();
    code.stackMapSlots.clear();
    for (auto& frame: code.frames)
    {
        frame.spillOffset = 0;
        frame.spillBytes = 0;
    }
    return code;
}

} // namespace isoline::compiler::testing
