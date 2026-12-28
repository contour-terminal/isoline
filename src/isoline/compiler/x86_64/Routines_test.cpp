// SPDX-License-Identifier: Apache-2.0
// x86-64's generated routines as rows of Routines.def (#541's E22, Task L8): the entry trampoline with its
// trap exit, the entry adapters, the typed entries and the typed leaf host adapters, each against the bytes
// and frame records its C++ emitted before it became steps, over a corpus of signatures under every OS ABI.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Routines.hpp>
#include <isoline/compiler/x86_64/Target.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace x64 = isoline::compiler::x86_64;
namespace binary = isoline::binary;
using isoline::compiler::intermediate::Type;
using machine::OperatingSystemAbi;

/// One recorded routine: what it is, and its bytes and records as text.
struct OldRoutine
{
    std::string_view name; ///< The routine, its signature and its OS ABI.
    std::string_view text; ///< Its bytes as hex, then its frames' records.
};

/// The text of @p buffer once its routine is emitted: its bytes as hex, then each frame and its unwind
/// records.
[[nodiscard]] std::string textOf(machine::CodeBuffer& buffer)
{
    REQUIRE(buffer.resolve().has_value());
    auto text = std::string {};
    for (auto const byte: buffer.bytes())
        text += std::format("{:02x}", byte);
    for (auto const& frame: buffer.frames())
    {
        text += std::format(" F{}+{}/{}s{}",
                            frame.functionOffset,
                            frame.functionBytes,
                            frame.prologueBytes,
                            std::to_underlying(frame.signing));
        for (auto const& record: buffer.unwindRecords().subspan(frame.firstRecord, frame.recordCount))
            text += std::format(" u{}:{}:{}:{}",
                                record.prologueOffset,
                                std::to_underlying(record.operation),
                                record.registerNumber,
                                record.size);
    }
    return text;
}

/// The OS ABIs a routine is recorded under, and their names.
constexpr auto Abis = std::to_array<std::pair<OperatingSystemAbi, std::string_view>>({
    { OperatingSystemAbi::SystemV, "sysv" },
    { OperatingSystemAbi::Windows, "win" },
    { OperatingSystemAbi::Apple, "apple" },
});

/// @return The short name of @p type.
[[nodiscard]] std::string_view nameOf(binary::ValueType const& type)
{
    switch (type.kind)
    {
        case binary::ValueKind::I32: return "i";
        case binary::ValueKind::I64: return "l";
        case binary::ValueKind::F32: return "f";
        case binary::ValueKind::F64: return "d";
        case binary::ValueKind::V128: return "v";
        case binary::ValueKind::Ref: return "r";
    }
    return "?";
}

/// @return The name of @p type: its parameters' short names, then its results'.
[[nodiscard]] std::string nameOf(binary::FuncType const& type)
{
    auto name = std::string {};
    for (auto const& parameter: type.params)
        name += nameOf(parameter);
    name += "_";
    for (auto const& result: type.results)
        name += nameOf(result);
    return name;
}

/// The signature corpus: every cell form (numbers, a v128, references) alone and mixed, 0 to 20 parameters
/// (past every register of both host conventions and of the internal one), none, one and several results.
[[nodiscard]] std::vector<binary::FuncType> signatureCorpus()
{
    auto const kinds = std::to_array<binary::ValueType>(
        { binary::I32, binary::I64, binary::F32, binary::F64, binary::V128, binary::FuncRef });
    auto const mixed = std::to_array<binary::ValueType>(
        { binary::I32, binary::F64, binary::V128, binary::ExternRef, binary::I64, binary::F32 });
    auto corpus = std::vector<binary::FuncType> {};
    for (auto const& kind: kinds)
        for (auto const count: { 1U, 5U, 9U, 20U })
            corpus.push_back(binary::FuncType { .params = std::vector(count, kind), .results = { kind } });
    for (auto const count: std::views::iota(0U, 21U))
    {
        auto type = binary::FuncType {};
        for (auto const index: std::views::iota(0U, count))
            type.params.push_back(mixed[(index + count) % mixed.size()]);
        if (count % 3 == 1)
            type.results = { mixed[count % mixed.size()] };
        else if (count % 3 == 2)
            type.results = { binary::I64, binary::F32, binary::V128, binary::FuncRef };
        corpus.push_back(std::move(type));
    }
    for (auto const count: { 2U, 3U, 8U, 12U })
    {
        auto type = binary::FuncType { .params = { binary::I32 }, .results = {} };
        for (auto const index: std::views::iota(0U, count))
            type.results.push_back(mixed[index % mixed.size()]);
        corpus.push_back(std::move(type));
    }
    return corpus;
}

/// The host adapters' corpus: typed leaf signatures (numbers and v128s), 0 to 20 parameters, none, one or
/// several results.
[[nodiscard]] std::vector<std::pair<std::vector<Type>, std::vector<Type>>> hostAdapterCorpus()
{
    auto const kinds = std::to_array<Type>({ Type::I32, Type::I64, Type::F32, Type::F64, Type::V128 });
    auto corpus = std::vector<std::pair<std::vector<Type>, std::vector<Type>>> {};
    for (auto const kind: kinds)
        for (auto const count: { 0U, 1U, 4U, 7U, 9U, 20U })
        {
            corpus.emplace_back(std::vector(count, kind), std::vector { kind });
            corpus.emplace_back(std::vector(count, kind), std::vector<Type> {});
        }
    for (auto const count: std::views::iota(0U, 21U))
    {
        auto parameters = std::vector<Type> {};
        for (auto const index: std::views::iota(0U, count))
            parameters.push_back(kinds[(index + count) % kinds.size()]);
        auto results = std::vector<Type> {};
        if (count % 3 == 1)
            results = { kinds[count % kinds.size()] };
        else if (count % 3 == 2)
            results = { Type::I64, Type::F64, Type::V128 };
        corpus.emplace_back(std::move(parameters), std::move(results));
    }
    return corpus;
}

/// @return The short name of @p types.
[[nodiscard]] std::string nameOf(std::span<Type const> types)
{
    auto name = std::string {};
    for (auto const type: types)
        name += std::to_underlying(type) < 6
                    ? std::string_view { "ildfrp" }.substr(std::to_underlying(type), 1)
                    : std::string_view { "v" };
    return name;
}

/// Every routine the record covers, under each OS ABI: the trampoline (with its trap exit), then per
/// signature its entry adapter and, where it has one, its typed entry, then the host adapters.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> routineTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const corpus = signatureCorpus();
    auto const hostCorpus = hostAdapterCorpus();
    for (auto const& [abi, abiName]: Abis)
    {
        auto const target = x64::X64Target::create(
            machine::TargetDescription { .architecture = machine::Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        {
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto buffer = machine::CodeBuffer { memory };
            target->emitEntryTrampoline(buffer, buffer.createLabel());
            texts.emplace_back(std::format("{} trampoline", abiName), textOf(buffer));
        }
        for (auto const& type: corpus)
        {
            {
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto buffer = machine::CodeBuffer { memory };
                REQUIRE(target->emitEntryAdapter(type, buffer).has_value());
                texts.emplace_back(std::format("{} adapter {}", abiName, nameOf(type)), textOf(buffer));
            }
            if (!target->hasTypedEntry(type))
                continue;
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto buffer = machine::CodeBuffer { memory };
            auto const trapExit = buffer.createLabel();
            target->emitTypedEntry(type, buffer, trapExit);
            buffer.bind(trapExit);
            texts.emplace_back(std::format("{} typed {}", abiName, nameOf(type)), textOf(buffer));
        }
        for (auto const& [parameters, results]: hostCorpus)
        {
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto buffer = machine::CodeBuffer { memory };
            target->emitHostAdapter(parameters, results, buffer, buffer.createLabel());
            texts.emplace_back(std::format("{} host {}_{}", abiName, nameOf(parameters), nameOf(results)),
                               textOf(buffer));
        }
    }
    return texts;
}

} // namespace

TEST_CASE("X86_64Routines.everyRoutineEmitsTheOldBytes")
{
    // Every routine is its row of Routines.def, the table well formed, and emits what its C++ emitted: its
    // bytes and its frame's records, for every signature of the corpus under every OS ABI.
    STATIC_CHECK(machine::isWellFormedRoutineTable<x64::RoutineKind>(x64::RoutineTable));
    constexpr auto Old = std::to_array<OldRoutine>({
#include "testing/OldRoutineBytes.inc"
    });
    auto const texts = routineTexts();
    REQUIRE(texts.size() == Old.size());
    for (auto const& [old, text]: std::views::zip(Old, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.text);
    }
}

TEST_CASE("X86_64Routines.entryAdapterTouchesAFrameOfAPage")
{
    // The call into the function pushes its return address below the adapter's frame: a frame of exactly a
    // page puts it past the page below the caller's, so the new rsp is touched first (test [rsp], rsp). A
    // smaller frame stays within reach, and a larger one's pages are touched by its loop.
    auto const target = x64::X64Target::create(machine::TargetDescription {
        .architecture = machine::Architecture::X64, .abi = OperatingSystemAbi::SystemV });
    REQUIRE(target.has_value());
    constexpr auto Allocates = std::string_view { "4881ec" };
    constexpr auto AllocatesAPage = std::string_view { "4881ec00100000" };
    constexpr auto TouchesBottom = std::string_view { "48852424" };
    auto framesOfAPage = 0;
    // Around the 510 words of stack arguments that make the frame a page with the two words it keeps.
    for (auto const count: std::views::iota(500U, 530U))
    {
        INFO(count);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto buffer = machine::CodeBuffer { memory };
        auto const type = binary::FuncType { .params = std::vector(count, binary::ValueType { binary::I64 }),
                                             .results = {} };
        REQUIRE(target->emitEntryAdapter(type, buffer).has_value());
        // From its first sub rsp on, the frame's: what the callee popped is taken back by another.
        auto const text = textOf(buffer);
        auto const allocation = text.find(Allocates);
        REQUIRE(allocation != std::string::npos);
        auto const fromAllocation = std::string_view { text }.substr(allocation);
        auto const isAPage = fromAllocation.starts_with(AllocatesAPage);
        framesOfAPage += isAPage ? 1 : 0;
        CHECK(fromAllocation.starts_with(std::format("{}{}", AllocatesAPage, TouchesBottom)) == isAPage);
        CHECK(text.contains(TouchesBottom) == isAPage);
    }
    CHECK(framesOfAPage > 0);
}
