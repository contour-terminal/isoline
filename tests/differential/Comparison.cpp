// SPDX-License-Identifier: Apache-2.0
#include "Comparison.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "Observation.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

namespace
{
    /// FNV-1a's 64-bit offset basis and prime.
    constexpr auto DigestBasis = uint64_t { 0xcbf2'9ce4'8422'2325 };
    constexpr auto DigestPrime = uint64_t { 0x0000'0100'0000'01b3 };
    /// The words memoryDigest() copies at a time: 4 KiB.
    constexpr auto DigestBlockWords = std::size_t { 512 };

    /// The name of a reference's kind, as the text format spells its instruction.
    [[nodiscard]] std::string_view kindName(runtime::RefKind kind) noexcept
    {
        switch (kind)
        {
            case runtime::RefKind::Null: return "ref.null";
            case runtime::RefKind::Func: return "ref.func";
            case runtime::RefKind::Extern: return "ref.extern";
            case runtime::RefKind::Exn: return "ref.exn";
            case runtime::RefKind::Struct: return "ref.struct";
            case runtime::RefKind::Array: return "ref.array";
            case runtime::RefKind::I31: return "ref.i31";
        }
        return "ref.?";
    }

    [[nodiscard]] std::string describe(runtime::Ref const& reference)
    {
        return std::format("{} heap {}:{} @{}",
                           kindName(reference.kind),
                           std::to_underlying(reference.heap.kind),
                           reference.heap.typeIndex,
                           reference.address);
    }

    [[nodiscard]] std::string describe(runtime::ValueMismatch const& mismatch)
    {
        return std::format("mismatch {} at {}", std::to_underlying(mismatch.kind), mismatch.index);
    }

    /// Items as text, comma-separated in brackets.
    template <typename Items, typename Show>
    [[nodiscard]] std::string listOf(Items const& items, Show const& show)
    {
        auto text = std::string { "[" };
        auto separator = std::string_view {};
        for (auto const& item: items)
        {
            text += separator;
            text += show(item);
            separator = ", ";
        }
        return text + "]";
    }

    /// The text of a field's value in one call: the call's export, then the value.
    [[nodiscard]] std::string inCall(Observation const& observation, std::string const& value)
    {
        return std::format("{}: {}", observation.exportName, value);
    }
} // namespace

uint64_t memoryDigest(std::span<std::byte const> bytes) noexcept
{
    // Eight bytes a step, each word assembled little-endian so that the digest is the same on every host: a
    // memory of 64 MiB is digested after every call, by every participant. The words are copied a block at a
    // time and swapped where the host is big-endian, so that a word costs its arithmetic alone even where the
    // build is unoptimized and sanitized: read one by one, a run whose calls grow the memory to its limit
    // spent minutes in the digest under AddressSanitizer.
    auto digest = DigestBasis;
    auto const mix = [&digest](uint64_t word) noexcept {
        if constexpr (std::endian::native == std::endian::big)
            word = std::byteswap(word);
        digest = (digest ^ word) * DigestPrime;
        digest ^= digest >> 29U;
    };
    auto block = std::array<uint64_t, DigestBlockWords> {};
    auto const words = bytes.size() / sizeof(uint64_t);
    auto const blocks = words / DigestBlockWords;
    for (auto const index: std::views::iota(std::size_t { 0 }, blocks))
    {
        std::memcpy(block.data(), bytes.subspan(index * sizeof(block)).data(), sizeof(block));
        for (auto const word: block)
            mix(word);
    }
    auto const left = words - (blocks * DigestBlockWords);
    // An empty memory's bytes may have no address, which memcpy() must not be given even for no bytes.
    if (left != 0)
        std::memcpy(block.data(), bytes.subspan(blocks * sizeof(block)).data(), left * sizeof(uint64_t));
    for (auto const word: std::span { block }.first(left))
        mix(word);
    for (auto const byte: bytes.subspan(words * sizeof(uint64_t)))
        digest = (digest ^ std::to_integer<uint64_t>(byte)) * DigestPrime;
    return (digest ^ uint64_t { bytes.size() }) * DigestPrime;
}

std::string describe(runtime::Value const& value)
{
    return std::visit(
        []<typename T>(T const& alternative) -> std::string {
            if constexpr (std::is_same_v<T, runtime::I32>)
                return std::format("i32:{:#010x}", alternative.bits);
            else if constexpr (std::is_same_v<T, runtime::I64>)
                return std::format("i64:{:#018x}", alternative.bits);
            else if constexpr (std::is_same_v<T, runtime::F32>)
                return std::format("f32:{:#010x}", alternative.bits);
            else if constexpr (std::is_same_v<T, runtime::F64>)
                return std::format("f64:{:#018x}", alternative.bits);
            else if constexpr (std::is_same_v<T, runtime::V128>)
                return std::format("v128:{:#018x}:{:#018x}", alternative.lanes[1], alternative.lanes[0]);
            else
                return describe(alternative);
        },
        value);
}

std::string describe(std::span<runtime::Value const> values)
{
    return listOf(values, [](runtime::Value const& value) { return describe(value); });
}

std::string describe(runtime::Abrupt const& abrupt)
{
    return std::visit(
        []<typename T>(T const& alternative) -> std::string {
            if constexpr (std::is_same_v<T, runtime::Trap>)
            {
                if (alternative.subject)
                    return std::format(
                        "trap '{}' subject {}", runtime::specMessage(alternative.code), *alternative.subject);
                return std::format("trap '{}'", runtime::specMessage(alternative.code));
            }
            else if constexpr (std::is_same_v<T, runtime::Thrown>)
                return std::format("thrown exception @{}", alternative.exception);
            else
            {
                static_assert(std::is_same_v<T, runtime::HostFailure>,
                              "every Abrupt alternative is described");
                return std::format("host failure {} code {}{}",
                                   std::to_underlying(alternative.kind),
                                   alternative.code,
                                   alternative.mismatch ? " " + describe(*alternative.mismatch)
                                                        : std::string {});
            }
        },
        abrupt);
}

std::string describe(CallOutcome const& outcome)
{
    if (auto const* results = std::get_if<std::vector<runtime::Value>>(&outcome))
        return "results " + describe(std::span<runtime::Value const> { *results });
    return describe(std::get<runtime::Abrupt>(outcome));
}

std::string describe(runtime::InstantiationError const& error)
{
    return std::visit(
        []<typename T>(T const& alternative) -> std::string {
            if constexpr (std::is_same_v<T, runtime::LinkError>)
                return std::format("link error '{}' at import {}",
                                   runtime::specMessage(alternative.code),
                                   alternative.importIndex);
            else if constexpr (std::is_same_v<T, runtime::LimitExceeded>)
                return runtime::describe(alternative);
            else if constexpr (std::is_same_v<T, runtime::AllocationFailure>)
                return std::format("allocation of extern kind {} refused: {}",
                                   std::to_underlying(alternative.kind),
                                   runtime::describe(alternative.reason));
            else if constexpr (std::is_same_v<T, runtime::NativeGrantBelowRequired>)
                return std::format("native stack grant of {} bytes below the {} the module needs",
                                   alternative.granted,
                                   alternative.required);
            else
                return describe(runtime::Abrupt { alternative });
        },
        error);
}

std::string describe(runtime::GrowthRecord const& record)
{
    auto const reason = [](std::optional<runtime::Refusal> const& refusal) {
        return refusal ? std::string { runtime::describe(*refusal) } : std::string { "none" };
    };
    return std::format("memory {}, table {}", reason(record.memory()), reason(record.table()));
}

std::string describePolls(std::span<uint64_t const> polls)
{
    auto text = std::string {};
    auto separator = std::string_view {};
    for (auto const& row: runtime::PollSiteTable)
    {
        text += std::format("{}{} {}", separator, row.name, polls[std::to_underlying(row.site)]);
        separator = ", ";
    }
    return text;
}

std::string describe(std::optional<ThrownException> const& thrown)
{
    if (!thrown)
        return "none";
    return std::format(
        "tag @{} payload {}", thrown->tag, describe(std::span<runtime::Value const> { thrown->payload }));
}

std::string describe(std::span<std::vector<runtime::Ref> const> tables)
{
    // Each run of equal elements once, with its length: a table of thousands of nulls is one item.
    return listOf(tables, [](std::vector<runtime::Ref> const& table) {
        auto runs = std::vector<std::pair<runtime::Ref, std::size_t>> {};
        for (auto const& element: table)
        {
            if (!runs.empty() && runs.back().first == element)
                ++runs.back().second;
            else
                runs.emplace_back(element, 1);
        }
        return listOf(runs, [](std::pair<runtime::Ref, std::size_t> const& run) {
            return run.second == 1 ? describe(run.first)
                                   : std::format("{} x{}", describe(run.first), run.second);
        });
    });
}

std::string describe(std::span<ObservedReference const> references)
{
    return listOf(references, [](ObservedReference const& reference) {
        return std::format("{{kind {} view {} payload {} type {:016x} graph {:016x}{}}}",
                           std::to_underlying(reference.kind),
                           std::to_underlying(reference.view),
                           reference.payload,
                           reference.type,
                           reference.graph,
                           reference.walk == ReferenceWalk::Truncated ? " truncated" : "");
    });
}

std::string describe(std::span<LiveException const> exceptions)
{
    return listOf(exceptions, [](LiveException const& exception) {
        return std::format("@{} tag @{} payload {}",
                           exception.address,
                           exception.tag,
                           describe(std::span<runtime::Value const> { exception.payload }));
    });
}

std::string describe(SegmentStates const& segments)
{
    auto const state = [](SegmentState segment) {
        return std::string { segment == SegmentState::Live ? "live" : "dropped" };
    };
    return std::format(
        "data {}, elements {}", listOf(segments.data, state), listOf(segments.elements, state));
}

std::string describe(std::span<uint64_t const> items)
{
    return listOf(items, [](uint64_t item) { return std::format("{:#018x}", item); });
}

std::string describe(std::span<std::string const> items)
{
    return listOf(items, [](std::string const& item) { return item; });
}

namespace
{
    /// Whether every lane of @p Box (F32 or F64) in which two vectors differ is a NaN in both, the expected
    /// one canonical (of either sign): a NaN the reference made, which a production lowering may leave as
    /// the CPU made it. A NaN the reference passed through keeps its bits in every engine.
    template <typename Box>
    [[nodiscard]] bool differsOnlyInNanLanes(runtime::V128 const& expected,
                                             runtime::V128 const& actual) noexcept
    {
        using Bits = numerics::FloatBits<Box>;
        return std::ranges::all_of(std::views::iota(0U, numerics::LaneCount<Bits>), [&](unsigned lane) {
            auto const left = Box { numerics::laneOf<Bits>(expected, lane) };
            auto const right = Box { numerics::laneOf<Bits>(actual, lane) };
            return left == right
                   || (numerics::magnitudeOf(left) == numerics::FloatFormat<Box>::CanonicalNan
                       && numerics::isNan(right));
        });
    }
} // namespace

bool agreeUpToNanValues(runtime::Value const& expected, runtime::Value const& actual) noexcept
{
    if (expected == actual)
        return true;
    // A vector, lane by lane, under the f32x4 view or the f64x2 view (D21, amended 2026-12-09): a production
    // lowering's NaN lanes where the reference's are canonical, never other bits.
    if (auto const* left = std::get_if<runtime::V128>(&expected))
        if (auto const* right = std::get_if<runtime::V128>(&actual))
            return differsOnlyInNanLanes<runtime::F32>(*left, *right)
                   || differsOnlyInNanLanes<runtime::F64>(*left, *right);
    if (auto const* left = std::get_if<runtime::F32>(&expected))
        if (auto const* right = std::get_if<runtime::F32>(&actual))
            return numerics::isNan(*left) && numerics::isNan(*right);
    if (auto const* left = std::get_if<runtime::F64>(&expected))
        if (auto const* right = std::get_if<runtime::F64>(&actual))
            return numerics::isNan(*left) && numerics::isNan(*right);
    return false;
}

bool agreeUpToNanValues(std::span<runtime::Value const> expected,
                        std::span<runtime::Value const> actual) noexcept
{
    return std::ranges::equal(expected, actual, [](runtime::Value const& left, runtime::Value const& right) {
        return agreeUpToNanValues(left, right);
    });
}

namespace
{
    /// The tag of byte @p index of a float word of @p width bytes (FloatWordTags).
    [[nodiscard]] constexpr uint8_t floatTagOf(uint64_t width, uint64_t index) noexcept
    {
        return static_cast<uint8_t>((width << 4U) | index);
    }
} // namespace

std::vector<uint8_t>& FloatStoreWords::tagsAtLeast(runtime::MemAddr memory, uint64_t bytes)
{
    auto& tags = _tags[memory];
    if (tags.size() < bytes)
        tags.resize(bytes);
    return tags;
}

void FloatStoreWords::written(reference::MemoryRange const& range, reference::MemoryWriteKind kind)
{
    auto& tags = tagsAtLeast(range.memory, range.offset + range.bytes);
    for (auto const index: std::views::iota(uint64_t { 0 }, range.bytes))
        tags[range.offset + index] =
            kind == reference::MemoryWriteKind::Float ? floatTagOf(range.bytes, index) : uint8_t { 0 };
}

void FloatStoreWords::copied(reference::MemoryRange const& destination, reference::MemoryRange const& source)
{
    // The source's tags first, as memory.copy reads every byte before it writes one.
    auto& from = tagsAtLeast(source.memory, source.offset + source.bytes);
    auto const moved =
        std::vector<uint8_t>(from.begin() + static_cast<std::ptrdiff_t>(source.offset),
                             from.begin() + static_cast<std::ptrdiff_t>(source.offset + source.bytes));
    auto& to = tagsAtLeast(destination.memory, destination.offset + destination.bytes);
    std::ranges::copy(moved, to.begin() + static_cast<std::ptrdiff_t>(destination.offset));
}

FloatWordTags FloatStoreWords::tagsOf(std::span<runtime::MemAddr const> memories,
                                      std::span<std::size_t const> sizes) const
{
    auto tags = FloatWordTags {};
    for (auto const index: std::views::iota(std::size_t { 0 }, memories.size()))
    {
        auto& memoryTags = tags.emplace_back(sizes[index], uint8_t { 0 });
        if (auto const found = _tags.find(memories[index]); found != _tags.end())
            std::ranges::copy(std::span { found->second }.first(std::min(found->second.size(), sizes[index])),
                              memoryTags.begin());
    }
    return tags;
}

bool differsOnlyInNanWords(std::span<std::vector<std::byte> const> expected,
                           std::span<std::vector<std::byte> const> actual,
                           FloatWordTags const& floatWords) noexcept
{
    if (expected.size() != actual.size() || floatWords.size() != expected.size())
        return false;
    auto const wordAt = [](std::vector<std::byte> const& bytes, std::size_t offset, std::size_t width) {
        auto word = uint64_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, width))
            word |= std::to_integer<uint64_t>(bytes[offset + index]) << (8 * index);
        return word;
    };
    // Whether the byte at @p offset lies in a word a float store wrote last, whole, and that word is a NaN of
    // its width in both.
    auto const isFloatNanPair = [&](std::vector<std::byte> const& left,
                                    std::vector<std::byte> const& right,
                                    std::vector<uint8_t> const& tags,
                                    std::size_t offset) {
        if (offset >= tags.size() || tags[offset] == 0)
            return false;
        auto const width = std::size_t { tags[offset] } >> 4U;
        auto const start = offset - (tags[offset] & 0xFU);
        if (start + width > tags.size())
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, width))
            if (tags[start + index] != floatTagOf(width, index))
                return false;
        if (width == 4)
            return numerics::isNan(runtime::F32 { static_cast<uint32_t>(wordAt(left, start, 4)) })
                   && numerics::isNan(runtime::F32 { static_cast<uint32_t>(wordAt(right, start, 4)) });
        return width == 8 && numerics::isNan(runtime::F64 { wordAt(left, start, 8) })
               && numerics::isNan(runtime::F64 { wordAt(right, start, 8) });
    };
    for (auto const memory: std::views::iota(std::size_t { 0 }, expected.size()))
    {
        auto const& left = expected[memory];
        auto const& right = actual[memory];
        if (left.size() != right.size())
            return false;
        for (auto const offset: std::views::iota(std::size_t { 0 }, left.size()))
        {
            if (left[offset] == right[offset])
                continue;
            if (!isFloatNanPair(left, right, floatWords[memory], offset))
                return false;
        }
    }
    return true;
}

NanRule ruleOf(Lane lane, ModuleNans nans) noexcept
{
    auto const row = std::ranges::find_if(LaneRules, [&](LaneRuleRow const& candidate) {
        return candidate.lane == lane && candidate.nans == nans;
    });
    return row->rule;
}

std::expected<Verdict, FieldDifference> compare(ModuleObservation const& expected,
                                                ModuleObservation const& actual,
                                                NanRule rule,
                                                RootRule roots,
                                                CollectorComparison collectors)
{
    if (expected.instantiation != actual.instantiation)
        return std::unexpected { FieldDifference {
            .field = "instantiation", .expected = expected.instantiation, .actual = actual.instantiation } };
    auto verdict = Verdict::Agree;
    // What collections keep alive differs between collectors, and between participants that root different
    // references (P20 D6): the fields that depend on it are left out of either comparison.
    auto const comparesCollections =
        collectors == CollectorComparison::SameCollector && roots == RootRule::Exact;
    auto const compareCall =
        [rule, comparesCollections, &verdict](Observation const& expectedCall,
                                              Observation const& actualCall,
                                              std::size_t call) -> std::optional<FieldDifference> {
        for (auto const& field: ObservationFields)
        {
            if (!comparesCollections && field.collector == CollectorDependence::Dependent)
                continue;
            if (field.agree(expectedCall, actualCall))
                continue;
            if (rule == NanRule::NanValuesTolerated && field.agreeUpToNans != nullptr
                && field.agreeUpToNans(expectedCall, actualCall))
            {
                verdict = Verdict::NanPayload;
                continue;
            }
            return FieldDifference { .field = std::string { field.name },
                                     .call = call,
                                     .expected = inCall(expectedCall, field.show(expectedCall)),
                                     .actual = inCall(actualCall, field.show(actualCall)) };
        }
        return std::nullopt;
    };
    // D6's verdict: a first difference at a call the first participant ended on a limit its roots decide,
    // nothing after it compared.
    auto const outOfHeap = [roots](Observation const& expectedCall) {
        if (roots != RootRule::FewerRootsMaySucceed)
            return false;
        auto const* abrupt = std::get_if<runtime::Abrupt>(&expectedCall.outcome);
        auto const* trap = abrupt != nullptr ? std::get_if<runtime::Trap>(abrupt) : nullptr;
        return trap != nullptr && std::ranges::contains(RootDecidedTraps, trap->code);
    };
    if (auto difference = compareCall(expected.instantiated, actual.instantiated, 0))
    {
        if (outOfHeap(expected.instantiated))
            return Verdict::FewerRootsSucceeded;
        return std::unexpected { std::move(*difference) };
    }
    for (auto const index:
         std::views::iota(std::size_t { 0 }, std::min(expected.calls.size(), actual.calls.size())))
    {
        if (auto difference = compareCall(expected.calls[index], actual.calls[index], index + 1))
        {
            if (outOfHeap(expected.calls[index]))
                return Verdict::FewerRootsSucceeded;
            return std::unexpected { std::move(*difference) };
        }
    }
    if (expected.calls.size() != actual.calls.size())
        return std::unexpected { FieldDifference { .field = "calls",
                                                   .expected = std::to_string(expected.calls.size()),
                                                   .actual = std::to_string(actual.calls.size()) } };
    return verdict;
}

std::string describe(Observation const& observation)
{
    auto text = std::string {};
    for (auto const& field: ObservationFields)
        text += std::format("  {}: {}\n", field.name, field.show(observation));
    return text;
}

std::string describe(ModuleObservation const& observation)
{
    auto text = std::format("instantiation: {}\n",
                            observation.instantiation.empty() ? "ok" : observation.instantiation);
    text += describe(observation.instantiated);
    for (auto const& call: observation.calls)
        text += std::format("call {}\n{}", call.exportName, describe(call));
    return text;
}

} // namespace isoline::differential
