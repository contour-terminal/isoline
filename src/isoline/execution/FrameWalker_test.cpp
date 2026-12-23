// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>

// The frame walker on a hand-built frame-pointer chain (P5b D17, D18): the frames of the innermost invocation
// from its exit frame to its entry adapter, and the outer invocation's exit restored once a nested one ends.

using isoline::compiler::ExecutionState;
using isoline::compiler::SiteKind;
using isoline::compiler::machine::Architecture;
using isoline::execution::CodePart;
using isoline::execution::CompiledCodeIndex;
using isoline::execution::ExitFrameScope;
using isoline::execution::FrameWalker;
using isoline::execution::testing::FrameChain;
using isoline::execution::testing::syntheticAdapterReturnOffset;
using isoline::execution::testing::syntheticCode;
using isoline::execution::testing::SyntheticFrame;
using isoline::execution::testing::syntheticSiteOffset;

namespace
{

/// The frame pointer and return address of each frame a walk from @p state yields, in order.
[[nodiscard]] std::vector<std::pair<std::uintptr_t, std::uintptr_t>> walk(CompiledCodeIndex const& index,
                                                                          ExecutionState const& state)
{
    auto frames = std::vector<std::pair<std::uintptr_t, std::uintptr_t>> {};
    auto walker = FrameWalker { index, state };
    while (auto const frame = walker.next())
    {
        CHECK(frame->code.part == CodePart::Function);
        frames.emplace_back(frame->framePointer, frame->returnAddress);
    }
    return frames;
}

} // namespace

TEST_CASE("FrameWalker.nestedInvocationRestoresTheOuterExit")
{
    // The outer invocation's two frames of module A, its exit at the newest. A host function it called
    // nests an invocation of module B, whose one frame's record leads on past B's entry adapter into the
    // outer frames, as the native stack does through the host's frames. Inside the nested invocation's
    // scope the walk starts at no frame until the nested code records its exit, then yields B's frame only,
    // ending at B's adapter; once the scope ends, the outer exit is back and the walk yields A's two frames.
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    constexpr auto OuterBase = std::uintptr_t { 0x1000'0000 };
    constexpr auto InnerBase = std::uintptr_t { 0x3000'0000 };
    auto const two = std::vector<SyntheticFrame> { { .kind = SiteKind::Call }, { .kind = SiteKind::Call } };
    auto const one = std::vector<SyntheticFrame> { { .kind = SiteKind::Call } };
    auto const outerCode = syntheticCode(architecture, two);
    auto const innerCode = syntheticCode(architecture, one);
    auto index = CompiledCodeIndex {};
    index.add(outerCode, OuterBase);
    index.add(innerCode, InnerBase);
    // Frames 0 and 1 are the outer invocation's, frame 2 the nested one's, below them on the stack.
    auto chain = FrameChain { architecture, 3 };
    chain.link(0, chain.framePointer(1), OuterBase + syntheticSiteOffset(1));
    chain.link(1, 0x10, OuterBase + syntheticAdapterReturnOffset(outerCode, 1));
    auto const inner = chain.framePointer(2);
    chain.link(2, chain.framePointer(0), InnerBase + syntheticAdapterReturnOffset(innerCode));
    auto state = ExecutionState {};
    state.exitFramePointer = chain.framePointer(0);
    state.exitReturnAddress = OuterBase + syntheticSiteOffset(0);
    auto const outer = std::vector<std::pair<std::uintptr_t, std::uintptr_t>> {
        { chain.framePointer(0), OuterBase + syntheticSiteOffset(0) },
        { chain.framePointer(1), OuterBase + syntheticSiteOffset(1) },
    };
    CHECK(walk(index, state) == outer);
    {
        auto const nested = ExitFrameScope { state };
        CHECK(state.exitFramePointer == 0);
        CHECK(state.exitReturnAddress == 0);
        CHECK(walk(index, state).empty());
        state.exitFramePointer = inner;
        state.exitReturnAddress = InnerBase + syntheticSiteOffset(0);
        CHECK(walk(index, state)
              == std::vector<std::pair<std::uintptr_t, std::uintptr_t>> {
                  { inner, InnerBase + syntheticSiteOffset(0) } });
    }
    CHECK(state.exitFramePointer == chain.framePointer(0));
    CHECK(state.exitReturnAddress == OuterBase + syntheticSiteOffset(0));
    CHECK(walk(index, state) == outer);
    // An address no pointer authentication signed comes back as it is.
    CHECK(isoline::execution::strippedReturnAddress(OuterBase + syntheticSiteOffset(0))
          == OuterBase + syntheticSiteOffset(0));
}

#if defined(__aarch64__) && (defined(__GNUC__) || defined(__clang__))
namespace
{

/// @p address signed with the IA key under @p modifier (pacia1716, HINT #8: x17 signed with x16), as a
/// frame's paciasp signs lr; unchanged where pointer authentication is off.
[[nodiscard]] std::uintptr_t signedWithKeyA(std::uintptr_t address, std::uintptr_t modifier) noexcept
{
    auto value = address;
    asm("mov x17, %0\n\tmov x16, %1\n\thint #8\n\tmov %0, x17" : "+r"(value) : "r"(modifier) : "x16", "x17");
    return value;
}

} // namespace

TEST_CASE("FrameWalker.stripsASignedReturnAddress")
{
    // A return address signed as a signing frame stores it, under a stack pointer's modifier: the strip gives
    // the address back, the code in its upper bits removed (where the process runs with pointer
    // authentication off, signing is a NOP and the round trip is the identity).
    auto const address = reinterpret_cast<std::uintptr_t>(&signedWithKeyA);
    auto const modifier = reinterpret_cast<std::uintptr_t>(&address);
    auto const signedAddress = signedWithKeyA(address, modifier);
    INFO("signed: " << signedAddress);
    CHECK(isoline::execution::strippedReturnAddress(signedAddress) == address);
}
#endif

TEST_CASE("FrameWalker.stripsAForgedSignedReturnAddress")
{
    // The walk strips every return address it reads from a frame record before it looks it up (P5b Decision
    // D18): one whose pointer authentication code is forged into its upper bits, as a frame signed under PAC
    // stores it, is found as its address. Runs wherever xpaclri strips (FEAT_PAuth: Apple silicon, qemu -cpu
    // max), whether or not the process signs; where it is a NOP, nothing could be stripped, and the case
    // skips. Unstripped, the lookup finds no code and the walk's invariant ends the process.
    auto const architecture = Architecture::Arm64;
    constexpr auto Base = std::uintptr_t { 0x1000'0000 };
    constexpr auto Code = std::uintptr_t { 0x3A } << 48;
    auto const site = Base + syntheticSiteOffset(1);
    if (isoline::execution::strippedReturnAddress(site | Code) == (site | Code))
        SKIP("xpaclri strips nothing here: no pointer authentication");
    auto const two = std::vector<SyntheticFrame> { { .kind = SiteKind::Call }, { .kind = SiteKind::Call } };
    auto const code = syntheticCode(architecture, two);
    auto index = CompiledCodeIndex {};
    index.add(code, Base);
    auto chain = FrameChain { architecture, 2 };
    chain.link(0, chain.framePointer(1), site | Code);
    chain.link(1, 0x10, (Base + syntheticAdapterReturnOffset(code, 1)) | Code);
    auto state = ExecutionState {};
    state.exitFramePointer = chain.framePointer(0);
    state.exitReturnAddress = (Base + syntheticSiteOffset(0)) | Code;
    CHECK(walk(index, state)
          == std::vector<std::pair<std::uintptr_t, std::uintptr_t>> {
              { chain.framePointer(0), Base + syntheticSiteOffset(0) }, { chain.framePointer(1), site } });
}
