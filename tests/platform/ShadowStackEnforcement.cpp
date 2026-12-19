// SPDX-License-Identifier: Apache-2.0
//
// The shadow-stack proof's two ctests (P7 Decisions "Shadow-stack proof: probe first, then require"),
// registered by tests/CMakeLists.txt in a build that asks for shadow stacks (ISOLINE_SHADOW_STACK), and run
// directly by the arm64 job's GCS step:
//
//   platform.shadowStackEnforceable  `enforceable`: whether this runner can enforce shadow stacks (processor,
//                                    kernel, C library). It can: exit 0. It cannot: the visible skip, exit
//                                    SkipExit, its reason printed.
//   platform.shadowStackEnforced     `enforced`: where the runner can, this process, built and run exactly as
//                                    every test of the build, must run on a shadow stack, or the run fails;
//                                    where it cannot, the same visible skip.
//
// A pass is never silent and a skip never a permanent red: an unenforceable runner says so, in the job's log
// and summary, and an enforceable one must enforce.

#include <cstdint>
#include <cstdio>
#include <print>
#include <string_view>

#include <isoline/platform/ShadowStackStatus.hpp>

namespace
{

/// The exit a ctest reads as skipped (SKIP_RETURN_CODE, tests/CMakeLists.txt).
constexpr auto SkipExit = 77;

/// What a run is asked to prove.
enum class Proof : uint8_t
{
    Enforceable, ///< That the runner can enforce shadow stacks.
    Enforced,    ///< That, where it can, this process runs on one.
};

} // namespace

int main(int argc, char** argv)
{
    auto const usage = [] {
        std::println(stderr, "usage: isoline_shadow_stack_enforcement (enforceable | enforced)");
        return 2;
    };
    if (argc != 2)
        return usage();
    auto const verb = std::string_view { argv[1] };
    if (verb != "enforceable" && verb != "enforced")
        return usage();
    auto const proof = verb == "enforceable" ? Proof::Enforceable : Proof::Enforced;
    auto const status = isoline::platform::makeSystemShadowStackStatus();
    if (auto const enforceable = isoline::platform::enforceability(*status); !enforceable)
    {
        std::println("shadow stacks not enforceable on this runner: {}",
                     isoline::platform::describeMissing(enforceable.error()));
        return SkipExit;
    }
    if (proof == Proof::Enforceable)
    {
        std::println(
            "shadow stacks are enforceable on this runner: processor, kernel and C library support them");
        return 0;
    }
    if (status->enforcement() == isoline::platform::ShadowStackEnforcement::Enforced)
    {
        std::println("this process runs on a shadow stack");
        return 0;
    }
    std::println(
        stderr,
        "the runner can enforce shadow stacks, but this process runs without: an object linked unmarked, "
        "or GLIBC_TUNABLES lacks glibc.cpu.hwcaps=SHSTK (x86-64; the clang-cet test preset sets it) or "
        "glibc.cpu.aarch64_gcs=1 (arm64)");
    return 1;
}
