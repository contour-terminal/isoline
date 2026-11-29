// SPDX-License-Identifier: Apache-2.0
// isoline_branch_target_probe <scenario>: an indirect branch, in code sealed through the system's code memory
// with BTI landing pads asked for (BranchTargetEnforcement::ArmBti), to a target with a `bti j` pad
// (padded: exits 0) or without one (padless: the processor raises a branch-target exception, SIGILL); or,
// for `enforceable`, whether this system can enforce the pads at all. Run by tests/faults/expect_fault.py, on
// Linux arm64 alone (natively, or under qemu -cpu max).
//
// Probe first, then require: the processor's BTI (AT_HWCAP2's HWCAP2_BTI, which a kernel sets only where it
// supports PROT_BTI) decides whether the pads can be enforced here. Where they can, the sealed code must
// report them Enforced, or the probe fails (NotEnforced): a seal that quietly leaves them unenforced is a
// failure, never a skip. Only where they cannot (another architecture, a processor or kernel without BTI)
// does it say so and exit with SkipStatus, which ctest counts as skipped; where the environment forces a
// processor with BTI (qemu's `max`), the tests take no skip status at all.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace
{

/// What ctest counts as a skip (SKIP_RETURN_CODE): the pads cannot be enforced here.
constexpr auto SkipStatus = 4;

/// The pads can be enforced here, yet the sealed code reports them otherwise.
constexpr auto NotEnforced = 5;

/// Where the entry lies in the code: past the bytes UBSan's function check reads before a call's target.
constexpr auto EntryOffset = uint32_t { 16 };

/// arm64 `bti c`: the entry's pad, which the host's indirect call (blr) lands on.
constexpr auto BtiCall = uint32_t { 0xD503'245F };
/// arm64 `bti j`: a pad for an indirect jump (br) through any register.
constexpr auto BtiJump = uint32_t { 0xD503'249F };
/// arm64 `nop`: no pad.
constexpr auto Nop = uint32_t { 0xD503'201F };

/// What a scenario does once the code is sealed.
enum class Branch : uint8_t
{
    Skipped, ///< Nothing: the seal's state is the answer (enforceable).
    Taken,   ///< The indirect branch to the target.
};

/// One scenario: its name, what the branch's target starts with, and whether it is taken.
struct Scenario
{
    std::string_view name; ///< How the command line names it.
    uint32_t target;       ///< The target's first instruction.
    Branch branch;         ///< Whether the code runs.
};

/// Every scenario.
constexpr auto Scenarios = std::to_array<Scenario>({
    { .name = "enforceable", .target = BtiJump, .branch = Branch::Skipped },
    { .name = "padded", .target = BtiJump, .branch = Branch::Taken },
    { .name = "padless", .target = Nop, .branch = Branch::Taken },
});

/// The code: at EntryOffset `bti c; adr x9, target; br x9`, then the target, `<pad>; mov w0, #0; ret`.
/// @param target The target's first instruction.
/// @return Its bytes.
[[nodiscard]] std::vector<std::byte> codeOf(uint32_t target)
{
    constexpr auto AdrX9PlusEight = uint32_t { 0x1000'0049 }; // adr x9, #8: the target, two words on.
    constexpr auto BrX9 = uint32_t { 0xD61F'0120 };
    constexpr auto MovW0Zero = uint32_t { 0x5280'0000 };
    constexpr auto Ret = uint32_t { 0xD65F'03C0 };
    auto const words = std::to_array<uint32_t>({ BtiCall, AdrX9PlusEight, BrX9, target, MovW0Zero, Ret });
    auto bytes = std::vector<std::byte>(EntryOffset, std::byte { 0 });
    for (auto const word: words)
        for (auto const index: std::views::iota(0U, 4U))
            bytes.push_back(static_cast<std::byte>((word >> (8U * index)) & 0xFFU));
    return bytes;
}

} // namespace

int main(int argc, char** argv)
{
    using namespace isoline;
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const scenario =
        std::ranges::find(Scenarios,
                          arguments.size() == 2 ? std::string_view { arguments[1] } : std::string_view {},
                          &Scenario::name);
    if (scenario == Scenarios.end())
    {
        std::fputs("usage: isoline_branch_target_probe enforceable|padded|padless\n", stderr);
        return 2;
    }
    if (platform::ThisPlatform.architecture != platform::Architecture::Arm64)
    {
        std::fputs("branch targets not enforceable here: the code is arm64's\n", stdout);
        return SkipStatus;
    }
    // The probe: whether this processor and kernel can enforce the pads at all.
    if (platform::makeSystemHardwareCapabilities()->branchTargetIdentification()
        != platform::CapabilityState::Supported)
    {
        std::fputs("branch targets not enforceable here: no HWCAP2_BTI\n", stdout);
        return SkipStatus;
    }
    auto const memory = execution::makeSystemCodeMemory(std::make_shared<platform::SystemVirtualMemory>());
    if (!memory)
    {
        std::fputs("the system refused its code memory\n", stderr);
        return 1;
    }
    auto const code = codeOf(scenario->target);
    constexpr auto Entry = std::to_array<uint32_t>({ EntryOffset });
    auto const sealed = (*memory)->seal(execution::SealRequest {
        .code = code, .callTargets = Entry, .branchTargets = execution::BranchTargetEnforcement::ArmBti });
    if (!sealed)
    {
        std::fputs("the system refused to seal the code\n", stderr);
        return 1;
    }
    // Then the requirement: BTI is here, so the seal must have enforced the pads.
    if ((*sealed)->branchTargets() != execution::BranchTargetState::Enforced)
    {
        std::fputs("BTI is present, yet the sealed code's pads are not enforced\n", stderr);
        return NotEnforced;
    }
    if (scenario->branch == Branch::Skipped)
    {
        std::fputs("branch targets enforced\n", stdout);
        return 0;
    }
    (*sealed)->synchronizeThisThread();
    using Function = int (*)();
    auto const function = reinterpret_cast<Function>(
        reinterpret_cast<std::uintptr_t>((*sealed)->code().subspan(EntryOffset).data()));
    if (function() != 0)
        return 1;
    std::fputs("the branch landed\n", stdout);
    return 0;
}
