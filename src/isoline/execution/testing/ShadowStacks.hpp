// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a [shadow-stack] case does on this runner, by P7's Decisions "Shadow-stack proof: probe first, then
// require": it runs where this process runs on a shadow stack; it fails where the build asked for shadow
// stacks (ISOLINE_SHADOW_STACK: the clang-cet preset, windows-cfg-cet) and the runner could enforce them, but
// the process runs without (an object built unmarked, a tunable not set); and it skips, with the exact
// reason, everywhere else. Test support, linked into no shipped binary.

#include <cstdint>
#include <format>
#include <string>

#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::execution::testing
{

/// Whether a build asks for shadow stacks.
enum class ShadowStackBuild : uint8_t
{
    Unrequested, ///< It does not (every build but ISOLINE_SHADOW_STACK's: the sanitizers' runtimes are
                 ///< unmarked).
    Requested,   ///< It does: every object compiled and linked for them (ISOLINE_SHADOW_STACK).
};

/// This build's (ISOLINE_TEST_REQUESTS_SHADOW_STACKS, set by src/isoline/CMakeLists.txt).
inline constexpr auto ThisShadowStackBuild =
    ISOLINE_TEST_REQUESTS_SHADOW_STACKS != 0 ? ShadowStackBuild::Requested : ShadowStackBuild::Unrequested;

/// What a [shadow-stack] case does.
enum class ShadowStackCase : uint8_t
{
    Skips, ///< It skips, for the reason given: shadow stacks cannot be on here.
    Runs,  ///< It runs: this process runs on a shadow stack.
    Fails, ///< It fails, for the reason given: they could and should be on, and are not.
};

/// What a [shadow-stack] case does, and why.
struct ShadowStackDecision
{
    ShadowStackCase action = ShadowStackCase::Skips; ///< What it does.
    std::string reason {};                           ///< Why it skips or fails; empty when it runs.
};

/// What a [shadow-stack] case does in a process @p status describes, of a build that @p build says.
/// @param status The runner's and the process's answers.
/// @param build Whether the build asks for shadow stacks.
/// @return The decision.
[[nodiscard]] inline ShadowStackDecision shadowStackDecisionOf(platform::IShadowStackStatus const& status,
                                                               ShadowStackBuild build)
{
    if (status.enforcement() == platform::ShadowStackEnforcement::Enforced)
        return ShadowStackDecision { .action = ShadowStackCase::Runs };
    auto const enforceable = platform::enforceability(status);
    if (!enforceable)
        return ShadowStackDecision { .action = ShadowStackCase::Skips,
                                     .reason = std::format("shadow stacks not enforceable on this runner: {}",
                                                           platform::describeMissing(enforceable.error())) };
    if (build == ShadowStackBuild::Unrequested)
        return ShadowStackDecision {
            .action = ShadowStackCase::Skips,
            .reason = "this build does not ask for shadow stacks (ISOLINE_SHADOW_STACK: the clang-cet preset)"
        };
    return ShadowStackDecision {
        .action = ShadowStackCase::Fails,
        .reason =
            "the runner can enforce shadow stacks and the build asks for them, but this process runs "
            "without: an object linked unmarked, or GLIBC_TUNABLES lacks glibc.cpu.hwcaps=SHSTK (x86-64) "
            "or glibc.cpu.aarch64_gcs=1 (arm64)"
    };
}

} // namespace isoline::execution::testing
