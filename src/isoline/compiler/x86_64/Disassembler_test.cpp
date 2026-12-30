// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <memory_resource>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/compiler/CodeDump.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/EncodingSamples.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>

using isoline::compiler::x86_64::DecodeFailure;
using isoline::compiler::x86_64::decodeInstruction;
using isoline::compiler::x86_64::disassembleAt;
using isoline::compiler::x86_64::encodingRow;
using isoline::compiler::x86_64::EncodingTable;
using isoline::compiler::x86_64::textOf;

namespace
{

/// The lines of the cached agreement, tests/encoding/x86_64.golden: `hex<TAB>text<TAB>row`, the text the one
/// llvm-mc reads in the hex.
[[nodiscard]] std::vector<std::string> goldenLines()
{
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/x86_64.golden" };
    auto lines = std::vector<std::string> {};
    auto line = std::string {};
    while (std::getline(stream, line))
        lines.push_back(line);
    return lines;
}

/// The bytes of @p hex, `4c 01 c8`.
[[nodiscard]] std::vector<uint8_t> bytesOf(std::string_view hex)
{
    auto bytes = std::vector<uint8_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, (hex.size() + 1) / 3))
        bytes.push_back(
            static_cast<uint8_t>(std::stoul(std::string { hex.substr(index * 3, 2) }, nullptr, 16)));
    return bytes;
}

/// What decodeInstruction() says of @p hex.
[[nodiscard]] std::expected<std::string, DecodeFailure> decoded(std::string_view hex)
{
    auto const bytes = bytesOf(hex);
    return decodeInstruction(bytes).transform([](auto const& instruction) { return textOf(instruction); });
}

/// @p hex as the code a disassembler reads.
[[nodiscard]] std::vector<std::byte> codeOf(std::string_view hex)
{
    auto code = std::vector<std::byte> {};
    for (auto const byte: bytesOf(hex))
        code.push_back(std::byte { byte });
    return code;
}

/// @p text with each address of two registers added, scale 1 and no displacement (`[rbp + rax]`), spelled in
/// sorted order: one address in either order, which the encoder writes with an rbp or r13 base as the index
/// instead (#42), and scripts/check-encodings.py's commutedAddress row compares alike.
[[nodiscard]] std::string commuted(std::string text)
{
    auto const isName = [](std::string_view name) {
        return !name.empty() && std::isalpha(static_cast<unsigned char>(name.front())) != 0
               && std::ranges::all_of(
                   name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; });
    };
    for (auto open = text.find('['); open != std::string::npos; open = text.find('[', open + 1))
    {
        auto const close = text.find(']', open);
        if (close == std::string::npos)
            break;
        auto const inside = std::string_view { text }.substr(open + 1, close - open - 1);
        auto const plus = inside.find(" + ");
        if (plus == std::string_view::npos)
            continue;
        auto const first = inside.substr(0, plus);
        auto const second = inside.substr(plus + 3);
        if (!isName(first) || !isName(second) || second < first)
            continue;
        text.replace(open + 1, inside.size(), std::string { second } + " + " + std::string { first });
    }
    return text;
}

} // namespace

TEST_CASE("Disassembler.roundTripsEveryGoldenSample")
{
    // Every sample, encoded, decodes back to its row, its length and the text llvm-mc reads in its bytes (the
    // golden's, which scripts/check-encodings.py checked against llvm-mc): encode → decode → text.
    auto const golden = goldenLines();
    auto line = std::size_t { 0 };
    auto rows = std::set<std::string_view> {};
    for (auto const& row: EncodingTable)
        for (auto const& sample: isoline::compiler::x86_64::samplesFor(row.mnemonic))
        {
            auto const bytes = isoline::compiler::x86_64::encodeSample(sample);
            REQUIRE(bytes.has_value());
            auto const instruction = decodeInstruction(*bytes);
            REQUIRE(line < golden.size());
            auto const& expected = golden[line++];
            INFO(expected);
            REQUIRE(instruction.has_value());
            auto const text = textOf(*instruction);
            auto const fields = std::string { isoline::compiler::x86_64::hexOf(*bytes) } + '\t'
                                + commuted(text) + '\t'
                                + std::string { encodingRow(instruction->mnemonic).name };
            if (fields != commuted(expected) || instruction->length != bytes->size())
            {
                CHECK(instruction->length == bytes->size());
                REQUIRE(fields == commuted(expected));
            }
            rows.insert(encodingRow(instruction->mnemonic).name);
        }
    CHECK(line == golden.size());
    CHECK(rows.size() == EncodingTable.size()); // every row decodes
}

TEST_CASE("Disassembler.aTruncatedSampleIsTruncatedOrAShorterInstruction")
{
    // Every golden sample, cut at every length short of its own, decodes to Truncated, or to an instruction
    // within the cut (a valid prefix), never reading past it: each cut is its own allocation, so that a read
    // past it is the sanitizer's finding.
    auto cuts = std::size_t { 0 };
    for (auto const& row: EncodingTable)
        for (auto const& sample: isoline::compiler::x86_64::samplesFor(row.mnemonic))
        {
            auto const bytes = isoline::compiler::x86_64::encodeSample(sample);
            REQUIRE(bytes.has_value());
            for (auto const length: std::views::iota(std::size_t { 0 }, bytes->size()))
            {
                auto const cut = std::vector<uint8_t>(bytes->begin(),
                                                      bytes->begin() + static_cast<std::ptrdiff_t>(length));
                auto const decoded = decodeInstruction(cut);
                if (decoded)
                    CHECK(decoded->length <= length);
                else if (decoded.error() != DecodeFailure::Truncated)
                {
                    INFO(isoline::compiler::x86_64::hexOf(*bytes) << " cut at " << length);
                    CHECK(decoded.error() == DecodeFailure::Truncated);
                }
                auto code = std::vector<std::byte>(length);
                std::ranges::transform(cut, code.begin(), [](uint8_t byte) { return std::byte { byte }; });
                if (length > 0)
                    if (auto const disassembled = disassembleAt(code, 0))
                        CHECK(disassembled->length <= length);
                ++cuts;
            }
        }
    CHECK(cuts > 0);
}

TEST_CASE("Disassembler.refusesWhatTheTableDoesNotHold")
{
    CHECK(decoded("") == std::unexpected { DecodeFailure::Truncated });
    CHECK(decoded("48") == std::unexpected { DecodeFailure::Truncated });
    CHECK(decoded("48 8b") == std::unexpected { DecodeFailure::Truncated });          // its ModRM missing
    CHECK(decoded("48 8b 05 00 00") == std::unexpected { DecodeFailure::Truncated }); // its rip disp32 short
    CHECK(decoded("48 8b 04") == std::unexpected { DecodeFailure::Truncated });       // its SIB missing
    CHECK(decoded("48 8b 80 00 00") == std::unexpected { DecodeFailure::Truncated }); // its disp32 short
    CHECK(decoded("48 81 c0 01 00") == std::unexpected { DecodeFailure::Truncated }); // its imm32 short
    CHECK(decoded("0f 05") == std::unexpected { DecodeFailure::NoRow });              // syscall: no row
    CHECK(decoded("48 03 c1") == std::unexpected { DecodeFailure::NoRow }); // add's RM form, registers
    CHECK(decoded("48 81 c8 01 00 00 00") == "or rax, 1");
    CHECK(decoded("48 81 f8 01 00 00 00") == "cmp rax, 1"); // the digit picks the row
    CHECK(decoded("0f 94 c4") == std::unexpected { DecodeFailure::UnencodableOperand }); // sete ah
    CHECK(decoded("40 0f 94 c4") == "sete spl");
    CHECK(decoded("88 20") == std::unexpected { DecodeFailure::UnencodableOperand }); // mov [rax], ah
    CHECK(decoded("40 88 20") == "mov byte ptr [rax], spl");                          // with a REX: spl
    CHECK(decoded("c4 e3 fb f0 c0 00") == "rorx rax, rax, 0");
    CHECK(decoded("c4 e3 f3 f0 c0 00") == std::unexpected { DecodeFailure::NoRow }); // rorx reads no vvvv
    CHECK(decoded("c4 e2 fb f0 c0 00") == std::unexpected { DecodeFailure::NoRow }); // VEX map 0F 38: no row
    // VEX's two-byte form, and its three-byte one of the same instruction; L = 1 (256 bits) is no row's.
    CHECK(decoded("c5 68 58 cb") == "vaddps xmm9, xmm2, xmm3");
    CHECK(decoded("c4 c1 68 58 cb") == "vaddps xmm1, xmm2, xmm11");
    CHECK(decoded("c5") == std::unexpected { DecodeFailure::Truncated });
    CHECK(decoded("c5 ec 58 cb") == std::unexpected { DecodeFailure::NoRow });
    // A predicate past cmpps's eight, and a blend's register nibble with its low bits set: no encoder's.
    CHECK(decoded("0f c2 c1 07") == "cmpordps xmm0, xmm1");
    CHECK(decoded("0f c2 c1 08") == std::unexpected { DecodeFailure::UnencodableOperand });
    CHECK(decoded("c4 e3 69 4c cb c0") == "vpblendvb xmm1, xmm2, xmm3, xmm12");
    CHECK(decoded("c4 e3 69 4c cb c1") == std::unexpected { DecodeFailure::UnencodableOperand });
    CHECK(decoded("48 8b 04 25 00 00 00 00")
          == std::unexpected { DecodeFailure::UnencodableOperand }); // absolute
    // kmovb k0, eax; its k8 (VEX.R set) names no opmask register.
    CHECK(decoded("c5 f9 92 c0") == "kmovb k0, eax");
    CHECK(decoded("c5 79 92 c0") == std::unexpected { DecodeFailure::UnencodableOperand });
    // EVEX: vcvttss2si eax, xmm16, whose eax has no fifth bit (R'), and which takes no write mask; vmovd
    // xmm0, eax, whose eax in ModRM.rm has none either (X); a map no EVEX prefix row has (map 0).
    CHECK(decoded("62 b1 7e 08 2c c0") == "vcvttss2si eax, xmm16");
    CHECK(decoded("62 a1 7e 08 2c c0") == std::unexpected { DecodeFailure::UnencodableOperand });
    CHECK(decoded("62 b1 7e 09 2c c0") == std::unexpected { DecodeFailure::UnencodableOperand });
    CHECK(decoded("62 f1 7d 08 6e c0") == "vmovd xmm0, eax");
    CHECK(decoded("62 b1 7d 08 6e c0") == std::unexpected { DecodeFailure::UnencodableOperand });
    CHECK(decoded("62 e1 74 08 58 40 7f") == "vaddps xmm16, xmm1, xmmword ptr [rax + 2032]");
    CHECK(decoded("62 e0 74 08 58 40 7f") == std::unexpected { DecodeFailure::NoRow });
    // An index without a base (SIB base 101 under mod 00): a lea's product, its disp32 0 unwritten.
    CHECK(decoded("48 8d 04 8d 00 00 00 00") == "lea rax, [4*rcx]");
    CHECK(decoded("48 8d 04 8d 00 00") == std::unexpected { DecodeFailure::Truncated }); // its disp32 short
}

TEST_CASE("Disassembler.namesItsFailures")
{
    using isoline::compiler::x86_64::describe;
    CHECK(describe(DecodeFailure::Truncated) == "truncated");
    CHECK(describe(DecodeFailure::NoRow) == "no row");
    CHECK(describe(DecodeFailure::UnencodableOperand) == "unencodable operand");
}

TEST_CASE("Disassembler.namesBranchTargets")
{
    // A jmp forward and one back, a call, a rip-relative lea: each the offset it reaches.
    auto const code = codeOf("e9 05 00 00 00 e9 f6 ff ff ff e8 00 00 00 00 48 8d 05 f8 ff ff ff 90");
    auto const forward = disassembleAt(code, 0);
    REQUIRE(forward.has_value());
    CHECK(forward->text == "jmp 5");
    CHECK(forward->length == 5);
    CHECK(forward->target == 10);
    auto const back = disassembleAt(code, 5);
    REQUIRE(back.has_value());
    CHECK(back->text == "jmp -10");
    CHECK(back->target == 0);
    auto const call = disassembleAt(code, 10);
    REQUIRE(call.has_value());
    CHECK(call->target == 15);
    auto const lea = disassembleAt(code, 15);
    REQUIRE(lea.has_value());
    CHECK(lea->text == "lea rax, [rip - 8]");
    CHECK(lea->target == 14);
    // An instruction without a target, and bytes that are none.
    auto const ret = disassembleAt(codeOf("c3"), 0);
    REQUIRE(ret.has_value());
    CHECK(ret->text == "ret");
    CHECK(ret->target == std::nullopt);
    CHECK(disassembleAt(code, 22) == std::nullopt); // nop: the encoder never emits one
}

TEST_CASE("CodeDump.assemblyDecodesEveryInstruction")
{
    // A module over most of what the compiler emits: every byte of its code but the pads and the jump tables
    // is an instruction the disassembler reads, so the dump holds no .byte between the leading pad and the
    // trampoline's (the trampoline is a call target, aligned), and none past that.
    auto const module = isoline::execution::testing::moduleOf(R"((module
      (import "host" "f" (func $host (param i32) (result i32)))
      (memory 1) (table 2 funcref) (global $g (mut i64) (i64.const 7))
      (type $t (func (param i32) (result i32)))
      (elem (i32.const 0) $host $square)
      (func $square (type $t) (i32.mul (local.get 0) (local.get 0)))
      (func $sum (param i32) (result i32) (local i32)
        (loop $l
          (local.set 1 (i32.add (local.get 1) (call_indirect (type $t) (local.get 0) (i32.rem_u (local.get 0) (i32.const 2)))))
          (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
        (i32.store (i32.const 8) (local.get 1))
        (global.set $g (i64.extend_i32_u (local.get 1)))
        (i32.load (i32.const 8)))
      (func $floats (param f64) (result f64)
        (f64.add (f64.sqrt (local.get 0)) (f64.promote_f32 (f32.demote_f64 (local.get 0)))))
      (func $switch (param i32) (result i32)
        (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
          (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))
    )");
    auto const config = isoline::execution::testing::configFor(
        isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
    auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const code =
        isoline::compiler::Compiler { config, *target, arena, cancellation }.compile(*module, {});
    REQUIRE(code.has_value());
    auto const map =
        isoline::compiler::codeMapOf(*code, isoline::compiler::functionNamesOf(module->module()));
    auto const text = isoline::compiler::dumpText(
        isoline::compiler::DumpFormat::Assembly,
        isoline::compiler::DumpInput { .code = *code, .map = map, .selection = map });
    REQUIRE(text.has_value());
    auto const afterPad = text->find("square (function");
    REQUIRE(afterPad != std::string::npos);
    INFO(text->substr(afterPad));
    auto const trampoline = text->find("trampoline (trampoline");
    REQUIRE(trampoline != std::string::npos);
    CHECK(text->substr(0, afterPad).contains(".byte 0x00"));
    // The lines before the trampoline: the functions', then its pad, at most 15 zero bytes.
    auto lines = std::vector<std::string_view> {};
    for (auto const line:
         std::views::split(std::string_view { *text }.substr(afterPad, trampoline - afterPad), '\n'))
        if (!line.empty())
            lines.emplace_back(line.begin(), line.end());
    auto padBytes = std::size_t { 0 };
    while (!lines.empty() && lines.back().ends_with(".byte 0x00"))
    {
        lines.pop_back();
        ++padBytes;
    }
    CHECK(padBytes < 16);
    CHECK(std::ranges::none_of(lines, [](std::string_view line) { return line.contains(".byte"); }));
    // Past the trampoline every byte is an instruction up to the unwind table (Windows), which is data, but
    // for the pads of zeros before the typed entries, each a region of its own.
    auto const unwindTable = text->find("unwind table (unwind table");
    CHECK((unwindTable == std::string::npos) == (code->unwindTableBytes == 0));
    auto region = std::string_view {};
    auto pads = std::size_t { 0 };
    for (auto const part:
         std::views::split(std::string_view { *text }.substr(trampoline, unwindTable - trampoline), '\n'))
    {
        auto const line = std::string_view { part.begin(), part.end() };
        if (!line.empty() && !line.starts_with(' '))
        {
            region = line;
            pads += line.starts_with("pad (pad") ? 1 : 0;
            continue;
        }
        INFO(region << ": " << line);
        if (region.starts_with("pad (pad"))
            CHECK((line.empty() || line.ends_with(".byte 0x00") || line.contains("add byte ptr [rax], al")));
        else
            CHECK_FALSE(line.contains(".byte"));
    }
    auto entries = std::set<uint32_t>(code->typedEntryOffsets.begin(), code->typedEntryOffsets.end());
    entries.erase(0);
    CHECK(pads == entries.size());
    // The jump table, as data; a call, with the function it reaches; a branch within its function.
    CHECK(text->contains(".long "));
    CHECK(text->contains("call "));
    CHECK(text->contains(" <sum+0x"));
    CHECK(text->contains("ret"));
}

TEST_CASE("CodeDump.aTargetPastTheCodeHasNoRegion")
{
    // A function of one jmp whose target lies past the code: its offset is named, no region.
    using isoline::compiler::CodeRegion;
    using isoline::compiler::CodeRegionKind;
    auto const code = isoline::compiler::CompiledCode {
        .config = isoline::execution::testing::configFor(
            isoline::compiler::machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {}),
        .code = codeOf("e9 00 01 00 00"),
        .codeBytes = 5,
        .functionOffsets = { 0 },
        .adapterOffsets = { 5 },
        .trampolineOffset = 5,
        .trapExitOffset = 5,
        .frameCosts = {},
        .tailCodeOffsets = {},
        .typedEntryOffsets = {},
        .hostAdapterOffsets = {},
        .hostScratchValues = {},
        .adapterAreaBytes = {},
        .dataRanges = {},
        .faultSites = {},
        .frames = {},
        .unwindRecords = {},
        .callTargets = {},
        .unwindTableOffset = 0,
        .unwindTableBytes = 0
    };
    auto const map = std::vector { CodeRegion {
        .kind = CodeRegionKind::Function, .functionIndex = 0, .name = "f", .offset = 0, .size = 5 } };
    auto const text = isoline::compiler::dumpText(
        isoline::compiler::DumpFormat::Assembly,
        isoline::compiler::DumpInput { .code = code, .map = map, .selection = map });
    REQUIRE(text.has_value());
    CHECK(*text
          == "f (function, 0x0, 5 bytes):\n  00000000  e9 00 01 00 00                jmp 256  # 00000105\n");
}

TEST_CASE("CodeDump.noDisassemblerForAnArchitectureWithoutARow")
{
    CHECK(isoline::compiler::disassemblerFor(isoline::compiler::machine::Architecture::X64).has_value());
    CHECK_FALSE(
        isoline::compiler::disassemblerFor(isoline::compiler::machine::Architecture::Arm64).has_value());
    using isoline::compiler::machine::Architecture;
    auto const code = isoline::compiler::CompiledCode {
        .config =
            isoline::compiler::CompileConfig {
                isoline::compiler::machine::TargetDescription {
                    .architecture = Architecture::Arm64,
                    .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
                    .features = {} },
                isoline::runtime::ExecutionMode::Production },
        .code = {},
        .codeBytes = 0,
        .functionOffsets = {},
        .adapterOffsets = {},
        .trampolineOffset = 0,
        .trapExitOffset = 0,
        .frameCosts = {},
        .tailCodeOffsets = {},
        .typedEntryOffsets = {},
        .hostAdapterOffsets = {},
        .hostScratchValues = {},
        .adapterAreaBytes = {},
        .dataRanges = {},
        .faultSites = {},
        .frames = {},
        .unwindRecords = {},
        .callTargets = {},
        .unwindTableOffset = 0,
        .unwindTableBytes = 0
    };
    CHECK(
        isoline::compiler::dumpText(isoline::compiler::DumpFormat::Assembly,
                                    isoline::compiler::DumpInput { .code = code, .map = {}, .selection = {} })
        == std::unexpected { isoline::compiler::DumpError::NoDisassembler });
}

namespace
{

/// Code of @p functions functions, each a call of the first and DataRunsPerFunction jump-table entries, each
/// a data run of its own, with its map: the shape of a module of many small functions and many jump tables,
/// every line looking up the map or the data runs.
struct ManyFunctions
{
    isoline::compiler::CompiledCode code;
    std::vector<isoline::compiler::CodeRegion> map;
};

constexpr auto DataRunsPerFunction = uint32_t { 8 };

[[nodiscard]] ManyFunctions manyFunctions(std::size_t functions)
{
    constexpr auto FunctionBytes = 5 + (4 * DataRunsPerFunction); // call rel32, then the .longs
    auto result = ManyFunctions {
        .code = isoline::compiler::CompiledCode { .config = isoline::execution::testing::configFor(
                                                      isoline::compiler::machine::Architecture::X64,
                                                      isoline::runtime::ExecutionMode::Production,
                                                      {}),
                                                  .code = {},
                                                  .codeBytes = 0,
                                                  .functionOffsets = {},
                                                  .adapterOffsets = {},
                                                  .trampolineOffset = 0,
                                                  .trapExitOffset = 0,
                                                  .frameCosts = {},
                                                  .tailCodeOffsets = {},
                                                  .typedEntryOffsets = {},
                                                  .hostAdapterOffsets = {},
                                                  .hostScratchValues = {},
                                                  .adapterAreaBytes = {},
                                                  .dataRanges = {},
                                                  .faultSites = {},
                                                  .frames = {},
                                                  .unwindRecords = {},
                                                  .callTargets = {},
                                                  .unwindTableOffset = 0,
                                                  .unwindTableBytes = 0 },
        .map = {}
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, functions))
    {
        auto const offset = static_cast<uint32_t>(index) * FunctionBytes;
        auto const relative = static_cast<uint32_t>(-static_cast<int64_t>(offset + 5));
        result.code.code.push_back(std::byte { 0xe8 });
        for (auto const shift: { 0U, 8U, 16U, 24U })
            result.code.code.push_back(static_cast<std::byte>((relative >> shift) & 0xffU));
        for (auto const entry: std::views::iota(uint32_t { 0 }, DataRunsPerFunction))
        {
            result.code.dataRanges.push_back(
                isoline::compiler::CodeRange { .offset = offset + 5 + (4 * entry), .size = 4 });
            for ([[maybe_unused]] auto const byte: std::views::iota(0, 4))
                result.code.code.push_back(std::byte { 0 });
        }
        result.code.functionOffsets.push_back(offset);
        result.code.codeBytes = static_cast<uint32_t>(result.code.code.size());
        result.map.push_back(
            isoline::compiler::CodeRegion { .kind = isoline::compiler::CodeRegionKind::Function,
                                            .functionIndex = static_cast<uint32_t>(index),
                                            .name = std::format("func[{}]", index),
                                            .offset = offset,
                                            .size = FunctionBytes });
    }
    return result;
}

/// The time of one assembly dump of @p shape, each line counted and dropped.
[[nodiscard]] std::chrono::nanoseconds assemblyDumpTime(ManyFunctions const& shape)
{
    class CountingSink final: public isoline::compiler::IDumpSink
    {
      public:
        [[nodiscard]] std::expected<void, isoline::compiler::DumpError> write(std::string_view line) override
        {
            bytes += line.size();
            return {};
        }
        std::size_t bytes = 0;
    };
    auto sink = CountingSink {};
    auto const started = std::chrono::steady_clock::now();
    REQUIRE(isoline::compiler::dump(
        isoline::compiler::DumpFormat::Assembly,
        isoline::compiler::DumpInput { .code = shape.code, .map = shape.map, .selection = shape.map },
        sink));
    auto const elapsed = std::chrono::steady_clock::now() - started;
    CHECK(sink.bytes > shape.code.code.size());
    return elapsed;
}

} // namespace

TEST_CASE("CodeDump.manyFunctionsDumpInLinearTime")
{
    // Sixteen times the functions take about sixteen times as long (a binary search per lookup), not the
    // hundred times and more a scan of the map and the data runs per line took.
    constexpr auto Few = std::size_t { 500 };
    constexpr auto Scale = std::size_t { 16 };
    auto const few = manyFunctions(Few);
    auto const many = manyFunctions(Few * Scale);
    // Each call names the function it reaches, and each jump-table entry reads as data.
    auto const text = isoline::compiler::dumpText(
        isoline::compiler::DumpFormat::Assembly,
        isoline::compiler::DumpInput {
            .code = few.code, .map = few.map, .selection = std::span { few.map }.subspan(1, 1) });
    REQUIRE(text.has_value());
    CHECK(text->contains("<func[0]+0x0>"));
    CHECK(text->contains(".long 0"));
    // The two alternate, each its best of several, so that a change of the machine's load between them
    // weighs on both alike.
    auto fewTime = std::chrono::nanoseconds::max();
    auto manyTime = std::chrono::nanoseconds::max();
    for ([[maybe_unused]] auto const run: std::views::iota(0, 4))
    {
        fewTime = std::min(fewTime, assemblyDumpTime(few));
        manyTime = std::min(manyTime, assemblyDumpTime(many));
    }
    auto const ratio = static_cast<double>(manyTime.count())
                       / static_cast<double>(std::max(fewTime.count(), std::chrono::nanoseconds::rep { 1 }));
    INFO("few " << fewTime.count() << " ns, many " << manyTime.count() << " ns, ratio " << ratio);
    // The bound sits between the two: a scan per lookup measures above a hundred, the binary search about
    // twenty, the caches and its logarithm lifting it past Scale itself.
    CHECK(ratio < 4.0 * Scale);
}
