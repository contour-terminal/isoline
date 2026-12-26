// SPDX-License-Identifier: Apache-2.0
// arm64's generated routines as rows of Routines.def (#541's E22, Task L8): the entry trampoline with its
// trap exit, the entry adapters, the typed entries and the typed leaf host adapters, each against the bytes
// and frame records its C++ emitted before it became steps, over a corpus of signatures under every OS ABI,
// and the host adapters under each hardening.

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
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/arm64/BranchLayout.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Routines.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Routines.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace
{

namespace machine = isoline::compiler::machine;
namespace arm64 = isoline::compiler::arm64;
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
/// (past every register of the host convention and of the internal one), none, one and several results.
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

/// The size and an FNV-1a hash of @p text, for a routine too long to record.
[[nodiscard]] std::string hashOf(std::string_view text)
{
    auto hash = uint64_t { 0xCBF2'9CE4'8422'2325 };
    for (auto const character: text)
        hash = (hash ^ static_cast<uint8_t>(character)) * 0x100'0000'01B3U;
    return std::format("{} {:016x}", text.size(), hash);
}

/// Signatures whose slots lie past what one instruction reaches: an add's 12 bits, an access's 32 KiB, and,
/// for one, two adds' 16 MiB; many arguments, many results and both, words and v128s.
[[nodiscard]] std::vector<std::pair<std::string, binary::FuncType>> wideCorpus()
{
    auto corpus = std::vector<std::pair<std::string, binary::FuncType>> {};
    for (auto const& [name, kind]: { std::pair { "i", binary::I32 },
                                     std::pair { "d", binary::F64 },
                                     std::pair { "v", binary::V128 },
                                     std::pair { "r", binary::FuncRef } })
        for (auto const& [params, results]: { std::pair { 600U, 1U },
                                              std::pair { 600U, 600U },
                                              std::pair { 5000U, 5000U },
                                              std::pair { 0U, 5000U } })
            corpus.emplace_back(std::format("{}{}_{}", name, params, results),
                                binary::FuncType { .params = std::vector(params, kind),
                                                   .results = std::vector(results, kind) });
    corpus.emplace_back("i2200000_3",
                        binary::FuncType { .params = std::vector(2'200'000, binary::I32),
                                           .results = { binary::I32, binary::I32, binary::I32 } });
    return corpus;
}

/// The hardenings a host adapter is recorded under: BTI's landing pads and the return address's signing, each
/// on and off.
constexpr auto Hardenings = std::to_array<std::pair<arm64::OsHardeningRow, std::string_view>>({
    { { .abi = OperatingSystemAbi::SystemV,
        .pads = arm64::LandingPads::None,
        .signing = isoline::compiler::ReturnAddressSigning::None },
      "plain" },
    { { .abi = OperatingSystemAbi::SystemV,
        .pads = arm64::LandingPads::Bti,
        .signing = isoline::compiler::ReturnAddressSigning::None },
      "bti" },
    { { .abi = OperatingSystemAbi::SystemV,
        .pads = arm64::LandingPads::None,
        .signing = isoline::compiler::ReturnAddressSigning::KeyASpModifier },
      "pac" },
    { { .abi = OperatingSystemAbi::SystemV,
        .pads = arm64::LandingPads::Bti,
        .signing = isoline::compiler::ReturnAddressSigning::KeyASpModifier },
      "bti+pac" },
});

/// The host adapter of @p parameters and @p results under each hardening, its far branches laid out as
/// Arm64Target::emitHostAdapter() lays them out.
void addHostAdapters(std::vector<std::pair<std::string, std::string>>& texts,
                     std::vector<Type> const& parameters,
                     std::vector<Type> const& results)
{
    for (auto const& [hardening, name]: Hardenings)
    {
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto buffer = machine::CodeBuffer { memory };
        auto const emitAdapter = [&](arm64::IAssembler& assembler, arm64::LocalLabel entry) {
            arm64::emitHostAdapter(assembler, parameters, results, entry, hardening, memory);
        };
        auto const farForms = arm64::layoutStubBranches(emitAdapter, memory);
        auto buffered = arm64::BufferAssembler { buffer, {}, memory };
        auto assembler = arm64::FarBranchAssembler { buffered, farForms, nullptr };
        emitAdapter(assembler, arm64::localOf(buffer.createLabel()));
        auto const isWide = parameters.size() > 20;
        auto text = textOf(buffer);
        texts.emplace_back(isWide ? std::format("{} host {}", name, parameters.size())
                                  : std::format("{} host {}_{}", name, nameOf(parameters), nameOf(results)),
                           isWide ? hashOf(text) : std::move(text));
    }
}

/// Every routine the record covers: under each OS ABI the trampoline (with its trap exit), then per signature
/// its entry adapter and, where it has one, its typed entry; and the host adapters under each hardening.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> routineTexts()
{
    auto texts = std::vector<std::pair<std::string, std::string>> {};
    auto const corpus = signatureCorpus();
    auto const hostCorpus = hostAdapterCorpus();
    for (auto const& [abi, abiName]: Abis)
    {
        auto const target = arm64::Arm64Target::create(
            machine::TargetDescription { .architecture = machine::Architecture::Arm64, .abi = abi });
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
        for (auto const& [name, type]: wideCorpus())
        {
            // The one frame past 16 MiB is long: under one ABI, whose frames' sizes are every one's.
            if (type.params.size() > 5000 && abi != OperatingSystemAbi::SystemV)
                continue;
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto buffer = machine::CodeBuffer { memory };
            REQUIRE(target->emitEntryAdapter(type, buffer).has_value());
            texts.emplace_back(std::format("{} wide {}", abiName, name), hashOf(textOf(buffer)));
        }
    }
    for (auto const& [parameters, results]: hostCorpus)
        addHostAdapters(texts, parameters, results);
    // Its cost past an immediate, its stack words past an access's reach.
    for (auto const kind: { Type::I64, Type::F64, Type::V128 })
        for (auto const count: { 600U, 5000U })
            addHostAdapters(texts, std::vector(count, kind), {});
    return texts;
}

} // namespace

TEST_CASE("Arm64Routines.everyRoutineEmitsTheOldBytes")
{
    // Every routine is its row of Routines.def, the table well formed, and emits what its C++ emitted: its
    // bytes and its frame's records, for every signature of the corpus under every OS ABI, the host adapters
    // under each hardening.
    STATIC_CHECK(machine::isWellFormedRoutineTable<arm64::RoutineKind>(arm64::RoutineTable));
    STATIC_CHECK(arm64::RoutineTable.size() == 5);
    // Not constexpr: its text takes most of the steps a constant may.
    auto const oldRoutines = std::to_array<OldRoutine>({
#include "testing/OldRoutineBytes.inc"
    });
    auto const texts = routineTexts();
    REQUIRE(texts.size() == oldRoutines.size());
    for (auto const& [old, text]: std::views::zip(oldRoutines, texts))
    {
        INFO(old.name);
        CHECK(text.first == old.name);
        CHECK(text.second == old.text);
    }
}

TEST_CASE("Arm64Routines.hostAdapterRelaxesItsGenericWayOut")
{
    // A host adapter's way out to the generic path lies past its arguments' moves, which grow with the
    // signature: past b.cond's and cbnz's 1 MiB its branches to it are relaxed, as its tag test's tbnz to the
    // context entry is (FunctionLabel::HostGeneric, layoutStubBranches()), rather than refused as out of
    // range. Below their reach they stay one instruction, which the record holds.
    constexpr auto Parameters = std::size_t { 160'000 };
    constexpr auto BranchReachBytes = std::size_t { 1 } << 20U;
    auto const target = arm64::Arm64Target::create(machine::TargetDescription {
        .architecture = machine::Architecture::Arm64, .abi = OperatingSystemAbi::SystemV });
    REQUIRE(target.has_value());
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto buffer = machine::CodeBuffer { memory };
    auto const parameters = std::vector(Parameters, Type::I64);
    target->emitHostAdapter(parameters, {}, buffer, buffer.createLabel());
    CHECK(buffer.resolve().has_value());
    // The adapter is long enough that its first branch to the way out would not reach it.
    CHECK(buffer.bytes().size() > BranchReachBytes + 4096);
}
