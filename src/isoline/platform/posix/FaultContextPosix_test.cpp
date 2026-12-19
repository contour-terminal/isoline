// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <tuple>

#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/NativeFaultContext.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/GuardHit.hpp>
#include <isoline/platform/testing/SealedFaultingCode.hpp>

using isoline::platform::faultKindOf;
using isoline::platform::faultSignalsOf;
using isoline::platform::ThisPlatform;
using isoline::platform::testing::guardHitOf;
using isoline::platform::testing::GuardHitOutcome;

namespace
{

/// What the system's own handler saw of a guard hit, in static storage.
struct RawObservation
{
    std::size_t faults = 0;      ///< How many signals arrived.
    int signal = 0;              ///< The last one's signal.
    int code = 0;                ///< Its si_code.
    std::uintptr_t resumeAt = 0; ///< Where the handler redirects.
};

RawObservation rawObserved {};

/// Records the signal and its code, as the kernel delivered them, and resumes at rawObserved.resumeAt.
void observeRaw(int signal, siginfo_t* info, void* context)
{
    ++rawObserved.faults;
    rawObserved.signal = signal;
    rawObserved.code = info->si_code;
    isoline::platform::setNativeProgramCounter(context, rawObserved.resumeAt);
}

} // namespace

TEST_CASE("FaultContext.busErrorIsAFaultToo", "[guardpages]")
{
    // A load from a reserved, inaccessible page, as the kernel reports it to a handler of its own (no
    // Isoline in between): the signal and si_code are one of the system's GuardHitTable outcomes, and
    // FaultCodeTable gives them that outcome's kind, a bus error where the system raises SIGBUS (macOS, and
    // FreeBSD's compatibility translation). The observed pair is printed for the ledger.
    auto const code = isoline::platform::testing::SealedFaultingCode {};
    struct sigaction action {};
    action.sa_sigaction = &observeRaw;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    auto const signals = faultSignalsOf(ThisPlatform.system).intercepted();
    auto saved = std::array<struct sigaction, 2> {};
    for (auto const [index, signal]: core::views::enumerate(signals))
        REQUIRE(sigaction(signal, &action, &saved[static_cast<std::size_t>(index)]) == 0);
    rawObserved = RawObservation { .resumeAt = code.returnAddress() };
    std::ignore = code.load(code.page());
    for (auto const [index, signal]: core::views::enumerate(signals))
        std::ignore = sigaction(signal, &saved[static_cast<std::size_t>(index)], nullptr);

    WARN("guard hit: signal " << rawObserved.signal << ", si_code " << rawObserved.code);
    REQUIRE(rawObserved.faults == 1);
    auto const row = guardHitOf(ThisPlatform.system, ThisPlatform.architecture).possible();
    auto const outcome = std::ranges::find_if(row, [](GuardHitOutcome const& candidate) {
        return candidate.signal == rawObserved.signal && candidate.code == rawObserved.code;
    });
    REQUIRE(outcome != row.end());
    CHECK(faultKindOf(ThisPlatform.system, rawObserved.signal, rawObserved.code) == outcome->kind);
}
