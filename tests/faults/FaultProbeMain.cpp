// SPDX-License-Identifier: Apache-2.0
// isoline_fault_probe <scenario>: runs one scenario of FaultProbe.hpp. Unknown or missing, it lists them.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include "FaultProbe.hpp"
#include <isoline/HostTarget.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>

namespace isoline::faults
{

namespace
{
    /// The handler a scenario installed, kept until it destroys it or the process ends.
    std::shared_ptr<execution::FaultHandler>& installedHandler()
    {
        static auto handler = std::shared_ptr<execution::FaultHandler> {};
        return handler;
    }

    /// A host fault with Isoline's handler installed over the disposition the process started with.
    int hostFaultUnderTheHandler()
    {
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        hostFault();
        return std::to_underlying(ProbeExit::Survived);
    }

    /// The same once the handler is gone again.
    int hostFaultAfterUninstall()
    {
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        destroyFaultHandler();
        hostFault();
        return std::to_underlying(ProbeExit::Survived);
    }

    /// The scenarios of every platform.
    constexpr auto CommonScenarios = std::to_array<ProbeScenario>({
        { .name = "host-fault", .run = &hostFaultUnderTheHandler },
        { .name = "host-fault-after-uninstall", .run = &hostFaultAfterUninstall },
    });

    /// The scenario named @p name, common or the platform's.
    [[nodiscard]] std::optional<ProbeScenario> scenarioNamed(std::string_view name)
    {
        for (auto const scenarios:
             { std::span<ProbeScenario const> { CommonScenarios }, platformScenarios() })
            if (auto const found = std::ranges::find(scenarios, name, &ProbeScenario::name);
                found != scenarios.end())
                return *found;
        return std::nullopt;
    }
} // namespace

std::expected<void, ProbeExit> installFaultHandler()
{
    // The host target's roles; a host without a backend has no generated code to read them from, and takes
    // the ones its architecture's generated code will pin.
    auto config = execution::FaultHandlerConfig {};
    if (compiler::machine::targetRowOf(HostArchitecture) == nullptr)
    {
        auto const pinned = platform::testing::pinnedRegistersOf(platform::ThisPlatform.architecture);
        if (!pinned)
            return std::unexpected { ProbeExit::InstallFailed };
        config.roles = compiler::machine::RegisterRoles { .executionState = pinned->executionState,
                                                          .instanceContext = pinned->instanceContext,
                                                          .framePointer = pinned->framePointer };
    }
    auto handler = execution::FaultHandler::install(config, platform::systemFaultInterception());
    if (!handler)
        return std::unexpected { ProbeExit::InstallFailed };
    installedHandler() = std::move(*handler);
    if (!interceptsFaults())
        return std::unexpected { ProbeExit::NotIntercepting };
    return {};
}

std::shared_ptr<execution::FaultHandler> installedFaultHandler()
{
    return installedHandler();
}

void destroyFaultHandler()
{
    installedHandler().reset();
}

void hostFault()
{
    // A page reserved and released again: unmapped, so every system raises its access violation for it
    // (SIGSEGV with SEGV_MAPERR, never macOS's SIGBUS for a mapped PROT_NONE page).
    auto memory = platform::SystemVirtualMemory {};
    auto const region = memory.reserve(memory.allocationGranularity());
    if (!region || !memory.release(*region))
        return;
    // Read into a value: std::ignore would bind a reference and read nothing.
    [[maybe_unused]] int const value = *reinterpret_cast<int const volatile*>(region->base);
}

} // namespace isoline::faults

int main(int argc, char** argv)
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const scenario = arguments.size() == 2 ? isoline::faults::scenarioNamed(arguments[1]) : std::nullopt;
    if (!scenario)
    {
        std::cerr << "usage: isoline_fault_probe <scenario>\n";
        return std::to_underlying(isoline::faults::ProbeExit::Usage);
    }
    return scenario->run();
}
