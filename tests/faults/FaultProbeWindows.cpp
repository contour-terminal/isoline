// SPDX-License-Identifier: Apache-2.0
// The Windows scenarios beyond the common ones: Control Flow Guard's check of an indirect call into compiled
// code. Chaining is the system's own (a vectored handler returns EXCEPTION_CONTINUE_SEARCH), so there is no
// previous disposition to chain to.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iostream>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "FaultProbe.hpp"
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::faults
{

namespace
{
    /// Prints how one step of the sealing trace ended, so that a run that fails fast names its last step.
    /// @param step The step.
    /// @param systemCode The system's error code; none when the step succeeded.
    /// @return Whether it succeeded.
    bool report(std::string_view step, std::optional<int> systemCode)
    {
        if (systemCode)
            std::cerr << "cfg step: " << step << ": refused, error " << *systemCode << '\n';
        else
            std::cerr << "cfg step: " << step << ": done\n";
        return !systemCode;
    }

    /// The error code of @p result, a VirtualMemoryFailure's system code; none on success.
    /// @param result A virtual-memory call's result.
    /// @return Its error code.
    template <typename T>
    std::optional<int> errorOf(std::expected<T, platform::VirtualMemoryFailure> const& result)
    {
        return result ? std::nullopt : std::optional<int> { result.error().systemCode };
    }

    /// PlatformCodeMemory's sealing sequence under enforcement, step by step through the same platform seams,
    /// each step printed before the next: commit executable with no valid call target, make writable, copy a
    /// function, make executable keeping the bitmap, mark its entry, call it. A run that fails fast in a step
    /// names that step in its output (Control Flow Guard is enforced only natively, never under wine).
    /// @return Whether the marked function was called and returned.
    bool traceSealing()
    {
        // mov eax, 7; ret
        constexpr auto function = std::to_array<unsigned char>({ 0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3 });
        auto memory = platform::SystemVirtualMemory {};
        auto const reserved = memory.reserve(memory.allocationGranularity());
        if (!report("reserve", errorOf(reserved)))
            return false;
        auto const region = *reserved;
        auto const steps = [&] {
            if (!report("commit executable, no valid call target",
                        errorOf(memory.protect(region, platform::Protection::CommitReadExecuteNoCallTargets)))
                || !report("make writable", errorOf(memory.protect(region, platform::Protection::ReadWrite))))
                return false;
            std::memcpy(region.base, function.data(), function.size());
            if (!report("make executable, keeping the call targets",
                        errorOf(memory.protect(region, platform::Protection::ReadExecuteMarkedCallTargets))))
                return false;
            auto const marked = std::to_array<uint32_t>({ 0 });
            auto const done = platform::makeSystemControlFlowGuard()->markCallTargets(region, marked);
            if (!report("mark the entry a valid call target",
                        done ? std::nullopt : std::optional<int> { done.error() }))
                return false;
            std::cerr << "cfg step: call the marked entry\n";
            // Volatile, so the call stays indirect and checked.
            int (*volatile entry)() = reinterpret_cast<int (*)()>(region.base);
            auto const returned = entry();
            std::cerr << "cfg step: the marked entry returned " << returned << '\n';
            return returned == 7;
        };
        auto const called = steps();
        std::ignore = memory.release(region);
        return called;
    }

    /// An indirect call, checked by Control Flow Guard (this file is compiled with /guard:cf where the test
    /// runs), to 16 bytes past a module's trampoline: a mid-function address sealing left an invalid call
    /// target, so the check fails fast (0xC0000409) before anything there runs. Probe first, then require:
    /// without enforcement it exits ControlFlowGuardNotEnforced. Its positive control first: a call of a
    /// function through the executor, whose call of the trampoline is checked the same way, returns.
    int callMidFunction()
    {
        if (platform::makeSystemControlFlowGuard()->enforcement()
            == platform::ControlFlowGuardEnforcement::Off)
            return std::to_underlying(ProbeExit::ControlFlowGuardNotEnforced);
        if (!traceSealing())
            return std::to_underlying(ProbeExit::TrampolineNotCalled);
        std::cerr << "cfg step: compile and seal a module\n";
        auto instance = execution::testing::CompiledInstance::create(
            execution::testing::moduleOf("(module (func (result i32) (i32.const 7)))"),
            execution::testing::hostConfig(runtime::ExecutionMode::Production, {}));
        if (!instance)
            return std::to_underlying(ProbeExit::TrampolineNotCalled);
        std::cerr << "cfg step: call the module's trampoline through the executor\n";
        auto const called = (*instance)->call(0, {});
        if (!called || *called != std::vector<runtime::Value> { runtime::I32 { .bits = 7 } })
            return std::to_underlying(ProbeExit::TrampolineNotCalled);
        std::cerr << "the trampoline is a valid call target\n";
        std::cerr << "cfg step: call 16 bytes into the trampoline, which must fail fast\n";
        auto const trampoline = reinterpret_cast<std::uintptr_t>((*instance)->code().trampoline());
        // Volatile, so the call stays indirect and checked.
        compiler::EntryTrampoline volatile midFunction =
            reinterpret_cast<compiler::EntryTrampoline>(trampoline + 16);
        auto values = std::array<runtime::RawValue, 1> {};
        std::ignore = midFunction(nullptr, nullptr, nullptr, nullptr, values.data());
        return std::to_underlying(ProbeExit::Survived);
    }

    /// The Windows scenarios.
    constexpr auto WindowsScenarios = std::to_array<ProbeScenario>({
        { .name = "cfg-mid-function-call", .run = &callMidFunction },
    });
} // namespace

bool interceptsFaults()
{
    // A vectored exception handler cannot be read back: install()'s success is all there is to check.
    return true;
}

std::span<ProbeScenario const> platformScenarios() noexcept
{
    return WindowsScenarios;
}

} // namespace isoline::faults
