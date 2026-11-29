// SPDX-License-Identifier: Apache-2.0
// The Windows scenarios beyond the common ones: Control Flow Guard's check of an indirect call into compiled
// code. Chaining is the system's own (a vectored handler returns EXCEPTION_CONTINUE_SEARCH), so there is no
// previous disposition to chain to.

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <utility>
#include <vector>

#include "FaultProbe.hpp"
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::faults
{

namespace
{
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
        auto instance = execution::testing::CompiledInstance::create(
            execution::testing::moduleOf("(module (func (result i32) (i32.const 7)))"),
            execution::testing::hostConfig(runtime::ExecutionMode::Production, {}));
        if (!instance)
            return std::to_underlying(ProbeExit::TrampolineNotCalled);
        auto const called = (*instance)->call(0, {});
        if (!called || *called != std::vector<runtime::Value> { runtime::I32 { .bits = 7 } })
            return std::to_underlying(ProbeExit::TrampolineNotCalled);
        std::cerr << "the trampoline is a valid call target\n";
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
