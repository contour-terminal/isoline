// SPDX-License-Identifier: Apache-2.0
// arm64's shadow-stack row, the Guarded Control Stack (compiler/machine/ShadowStack.hpp): its encodings are
// what llvm-mc reads as its text, and run as a trampoline and its trap exit would (execution/testing/
// ShadowStackCode.hpp), they are a no-op where GCS is off and pop the stack back where it is on.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory_resource>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/Selection.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/ShadowStackSamples.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/execution/testing/ShadowStackCode.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>

using isoline::execution::testing::RecurseFrameBytes;
using isoline::execution::testing::SealedShadowStackCode;
using isoline::execution::testing::shadowStackCodeOf;
using isoline::execution::testing::SlotAtExit;

namespace
{

/// arm64's shadow-stack row.
constexpr auto const& GcsRow =
    isoline::compiler::machine::shadowStackRow(isoline::compiler::machine::Architecture::Arm64);

/// The recursion's depth: frames enough that the unwind loops, as a trap exit deep in a guest would.
constexpr auto Depth = uint64_t { 40 };

/// Skips the calling case unless this host runs arm64 code.
void requireArm64()
{
    if (isoline::platform::ThisPlatform.architecture != isoline::platform::Architecture::Arm64)
        SKIP("the code is arm64's");
}

/// Where @p sequence starts in @p code; each match, in order.
[[nodiscard]] std::vector<std::size_t> occurrencesOf(std::span<std::byte const> code,
                                                     std::span<std::byte const> sequence)
{
    auto found = std::vector<std::size_t> {};
    for (auto rest = code; !rest.empty();)
    {
        auto const match = std::ranges::search(rest, sequence);
        if (match.empty())
            break;
        auto const offset = static_cast<std::size_t>(match.begin() - code.begin());
        found.push_back(offset);
        rest = code.subspan(offset + 1);
    }
    return found;
}

} // namespace

TEST_CASE("ShadowStack.gcsRowMatchesTheOracle")
{
    // The row's words are what llvm-mc -mattr=+gcs reads as the row's text, a branch's label resolved to its
    // distance: the cached agreement (tests/encoding/arm64-sequences.golden, which the oracle
    // ctest encoding-oracle.arm64-sequences checks against llvm-mc and rewrites only on agreement).
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/arm64-sequences.golden" };
    REQUIRE(stream.good());
    auto golden = std::vector<std::string> {};
    for (auto line = std::string {}; std::getline(stream, line);)
        golden.push_back(line);
    auto const lines = isoline::compiler::machine::shadowStackSampleLines();
    REQUIRE(lines.has_value());
    CHECK(*lines == golden);
    CHECK(lines->size() == GcsRow.save.size() + GcsRow.unwind.size() + GcsRow.pop.size());
    // The words lie little-endian, as arm64 fetches them; at run time as at compile time.
    auto const word = std::array { uint32_t { 0xd503'251f } };
    CHECK(isoline::compiler::machine::arm64CodeOf(word)
          == std::to_array<std::byte>(
              { std::byte { 0x1f }, std::byte { 0x25 }, std::byte { 0x03 }, std::byte { 0xd5 } }));
    // The lines the oracle reads as the Decision's text.
    for (auto const expected: { std::string_view { "1f 25 03 d5\tchkfeat x16\tArmGcsSave" },
                                std::string_view { "70 00 00 37\ttbnz x16, #0, #12\tArmGcsSave" },
                                std::string_view { "10 01 00 37\ttbnz x16, #0, #32\tArmGcsUnwind" },
                                std::string_view { "31 25 3b d5\tmrs x17, gcspr_el0\tArmGcsUnwind" },
                                std::string_view { "31 77 2b d5\tgcspopm x17\tArmGcsUnwind" },
                                std::string_view { "fc ff ff 17\tb #-16\tArmGcsUnwind" } })
    {
        CAPTURE(expected);
        CHECK(std::ranges::contains(*lines, expected));
    }
}

TEST_CASE("ShadowStack.fixedWidthSamplesRefuseAMalformedSequence")
{
    using isoline::compiler::machine::fixedWidthSampleLines;
    constexpr auto Text = std::to_array<std::string_view>({ "cbz x16, .nowhere" });
    constexpr auto Word =
        std::to_array<std::byte>({ std::byte { 0 }, std::byte { 0 }, std::byte { 0 }, std::byte { 0 } });
    auto const unlabelled = fixedWidthSampleLines("Row", Text, Word);
    REQUIRE_FALSE(unlabelled.has_value());
    CHECK(unlabelled.error() == "Row: `cbz x16, .nowhere` branches to no label");
    auto const truncated = fixedWidthSampleLines("Row", Text, std::span { Word }.first(2));
    REQUIRE_FALSE(truncated.has_value());
    CHECK(truncated.error() == "Row: 2 bytes of code for 1 instructions");
    // x86-64's row carries no encoding: its encoder renders the text, and it has no fixed-width lines.
    CHECK(isoline::compiler::machine::shadowStackRow(isoline::compiler::machine::Architecture::X64)
              .saveCode.empty());
}

TEST_CASE("ShadowStack.arm64TrampolineEmitsTheRow")
{
    // Shape over the code that runs arm64 trampolines and trap exits: each emits the row's save once, and its
    // unwind once after it: the hand-encoded stand-in, and Arm64Target's entry trampoline with its trap exit.
    struct Row
    {
        std::string_view name;
        std::vector<std::byte> code;
    };
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { memory };
    auto const trapExit = buffer.createLabel();
    isoline::compiler::arm64::testing::targetOf(
        isoline::compiler::arm64::testing::descriptionOf(isoline::compiler::machine::CpuFeatures {}))
        .emitEntryTrampoline(buffer, trapExit);
    auto trampoline = std::vector<std::byte> {};
    for (auto const byte: buffer.bytes())
        trampoline.push_back(std::byte { byte });
    auto const rows = std::to_array<Row>(
        { { .name = "testing::ShadowStackCode", .code = shadowStackCodeOf(SlotAtExit::AsSaved).code },
          { .name = "Arm64Target::emitEntryTrampoline", .code = std::move(trampoline) } });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        auto const saves = occurrencesOf(row.code, GcsRow.saveCode);
        auto const unwinds = occurrencesOf(row.code, GcsRow.unwindCode);
        REQUIRE(saves.size() == 1);
        REQUIRE(unwinds.size() == 1);
        CHECK(saves.front() < unwinds.front());
        CHECK(saves.front() % 4 == 0);
        CHECK(unwinds.front() % 4 == 0);
    }
}

TEST_CASE("ShadowStack.gcsSaveIsAHintWithoutGcs", "[arm64]")
{
    // Where GCS is off (qemu's cortex-a53 has no FEAT_GCS; a GCS processor whose process did not enable it),
    // chkfeat leaves x16 as it was: the slot holds 0, the unwind is skipped, and run returns from 40 frames
    // deep through the exit alone.
    requireArm64();
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement()
        == isoline::platform::ShadowStackEnforcement::Enforced)
        SKIP("this process runs on GCS: ShadowStack.gcsUnwindBalances covers it");
    auto const sealed = SealedShadowStackCode { shadowStackCodeOf(SlotAtExit::AsSaved) };
    auto const state = sealed.run(Depth);
    CHECK(state.savedSlot == 0);
    CHECK(state.pointerAfterUnwind == 0);
    CHECK(state.entryStackPointer - state.deepestStackPointer == (Depth + 1) * RecurseFrameBytes);
    // The code runs again alike: nothing of the first run is left behind.
    CHECK(sealed.run(0).savedSlot == 0);
}

TEST_CASE("ShadowStack.gcsUnwindSkipsAStaleSlotWithoutGcs", "[arm64]")
{
    // The slot is not 0 but GCS is off at the exit, as where a host call turned it off after the save: the
    // unwind asks chkfeat again and skips, never touching gcspr_el0 or gcspopm, which are undefined
    // (cortex-a53) or trapped where GCS is off. Trusting the slot instead ends the process with SIGILL here.
    requireArm64();
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement()
        == isoline::platform::ShadowStackEnforcement::Enforced)
        SKIP("this process runs on GCS: the stale slot would be popped to, which is what GCS on means");
    auto const sealed = SealedShadowStackCode { shadowStackCodeOf(SlotAtExit::Forged) };
    auto const state = sealed.run(Depth);
    CHECK(state.savedSlot == state.entryStackPointer);
    CHECK(state.pointerAfterUnwind == 0);
    CHECK(state.entryStackPointer - state.deepestStackPointer == (Depth + 1) * RecurseFrameBytes);
}

TEST_CASE("ShadowStack.gcsUnwindBalances", "[shadow-stack][gcs]")
{
    // On GCS: the slot holds gcspr_el0 as run read it (an entry's address, 8-aligned), the exit pops the 41
    // entries recurse pushed back to it, and run's ret matches the entry its caller pushed: the process lives
    // (a mismatch is a GCS fault, SIGSEGV).
    // On arm64 this case can only run or skip: ISOLINE_SHADOW_STACK is an x86-64 build option, so no arm64
    // build asks for shadow stacks and requireShadowStacks() never fails here. The "require" half rests on
    // the linux-arm64-clang job's `isoline_shadow_stack_enforcement enforced` step, which runs before this
    // case wherever the runner can enforce GCS.
    requireArm64();
    isoline::execution::testing::requireShadowStacks();
    auto const sealed = SealedShadowStackCode { shadowStackCodeOf(SlotAtExit::AsSaved) };
    for (auto const depth: { Depth, uint64_t { 0 }, Depth })
    {
        CAPTURE(depth);
        auto const state = sealed.run(depth);
        CHECK(state.savedSlot != 0);
        CHECK(state.savedSlot % GcsRow.entryBytes == 0);
        CHECK(state.pointerAfterUnwind == state.savedSlot);
        CHECK(state.entryStackPointer - state.deepestStackPointer == (depth + 1) * RecurseFrameBytes);
    }
}
