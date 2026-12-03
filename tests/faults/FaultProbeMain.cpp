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
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "FaultProbe.hpp"
#include <isoline/HostTarget.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/ExecutableCode.hpp>
#include <isoline/platform/testing/FaultingCode.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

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

    /// A host fault inside a host function that guard-page code called: the fault is at no site of the
    /// module, though the module's code is on the stack beneath it, so it goes to the disposition the process
    /// started with and the process dies of it. Its positive control first: the module's own load straddling
    /// the end faults at its site and becomes the guest's trap, so the handler and the registration are live,
    /// which it says on stderr before the host's fault.
    int hostFaultInHostCall()
    {
        if (!execution::hostRunsGuardPageCode())
        {
            std::cerr << "skipped: this host's backend withholds guard-page code (TargetRow::guardPages)\n";
            return std::to_underlying(ProbeExit::GuardPageCodeWithheld);
        }
        if (auto const installed = installFaultHandler(); !installed)
            return std::to_underlying(installed.error());
        constexpr auto Calling = std::string_view {
            R"((module (import "host" "f" (func $f)) (memory 1) (func (call $f) (drop (i32.load (i32.const 0))))
  (func (drop (i32.load (i32.const 65534))))))"
        };
        auto const imports = [](runtime::Store& store) {
            auto const address = store.addHostFunction(
                binary::FuncType {},
                runtime::makeHostFunction([](runtime::HostContext& /*context*/,
                                             std::span<runtime::Value const> /*arguments*/,
                                             std::span<runtime::Value> /*results*/) noexcept
                                              -> std::expected<void, runtime::Abrupt> {
                    hostFault();
                    return {};
                }));
            return address ? std::vector { runtime::ExternValue { .kind = binary::ExternKind::Func,
                                                                  .address = *address } }
                           : std::vector<runtime::ExternValue> {};
        };
        auto const layout = runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                    .guardBytes = uint64_t { 1 } << 16 };
        auto instance = execution::testing::CompiledInstance::create(
            execution::testing::moduleOf(Calling),
            execution::testing::guardConfig(runtime::ExecutionMode::Deterministic, layout),
            execution::testing::InstanceOptions { .imports = imports,
                                                  .faultHandler = installedFaultHandler() });
        if (!instance)
            return std::to_underlying(ProbeExit::InstallFailed);
        // Guard-page code with fault sites, else the control's access would trap by an explicit check.
        if ((*instance)->code().compiled().faultSites.empty())
            return std::to_underlying(ProbeExit::GuestFaultNotTrapped);
        auto const control = (*instance)->call(1, {});
        auto const* const trap = control ? nullptr : std::get_if<runtime::Trap>(&control.error());
        if (trap == nullptr || trap->code != runtime::TrapCode::OutOfBoundsMemoryAccess)
            return std::to_underlying(ProbeExit::GuestFaultNotTrapped);
        // What the test's expected output holds: an untrapped guest fault would end the process with the same
        // signal as the host's, so only this line tells the two apart.
        std::cerr << "the guest's fault trapped\n";
        std::ignore = (*instance)->call(0, {});
        return std::to_underlying(ProbeExit::Survived);
    }

    /// Which thread writes to sealed code.
    enum class SealedCodeWriter : uint8_t
    {
        SealingThread, ///< The one that sealed it (MAP_JIT's toggle back to executable included).
        FreshThread,   ///< One started after the seal, which never toggled anything.
    };

    /// A write to sealed code from @p writer: sealed pages are never writable to any thread, on any row, so
    /// the process dies of the write. Its positive control first: the sealed code holds what was sealed and
    /// runs, so the write faults on live code rather than on nothing. Where the platform toggles MAP_JIT
    /// per thread, it says whether this system has the toggle (a macOS virtual machine may not, and code
    /// memory then seals by page protection).
    int writeToSealedCode(SealedCodeWriter writer)
    {
        if (platform::togglesJitPerThread(platform::ThisPlatform.codeMemory))
            std::cerr << "the per-thread MAP_JIT toggle is "
                      << (platform::SystemJitMemory {}.threadWriteProtection()
                                  == platform::CapabilityState::Supported
                              ? "present"
                              : "absent")
                      << "\n";
        auto memory = execution::makeSystemCodeMemory(std::make_shared<platform::SystemVirtualMemory>());
        if (!memory)
            return std::to_underlying(ProbeExit::CodeNotSealed);
        constexpr auto Returned = uint16_t { 42 };
        auto code = std::vector<std::byte>(platform::testing::FirstFunctionOffset, std::byte { 0 });
        auto const body =
            platform::testing::returnConstantCode(platform::ThisPlatform.architecture, Returned);
        code.insert(code.end(), body.begin(), body.end());
        auto const entry = std::to_array<uint32_t>({ platform::testing::FirstFunctionOffset });
        auto const sealed = (*memory)->seal(execution::SealRequest { .code = code, .callTargets = entry });
        if (!sealed || body.empty() || !std::ranges::equal((*sealed)->code(), code))
            return std::to_underlying(ProbeExit::CodeNotSealed);
        (*sealed)->synchronizeThisThread();
        auto const address = reinterpret_cast<std::uintptr_t>((*sealed)->code().data());
        auto const function = reinterpret_cast<platform::testing::ConstantFunction>(
            address + platform::testing::FirstFunctionOffset);
        if (function() != Returned)
            return std::to_underlying(ProbeExit::CodeNotSealed);
        std::cerr << "the sealed code ran\n";
        auto const write = [address] {
            *reinterpret_cast<std::byte volatile*>(address) = std::byte { 0xCC };
        };
        switch (writer)
        {
            case SealedCodeWriter::SealingThread: write(); break;
            case SealedCodeWriter::FreshThread: {
                auto thread = std::thread { write };
                thread.join();
            }
            break;
        }
        return std::to_underlying(ProbeExit::Survived);
    }

    /// The scenarios of every platform.
    constexpr auto CommonScenarios = std::to_array<ProbeScenario>({
        { .name = "host-fault", .run = &hostFaultUnderTheHandler },
        { .name = "host-fault-after-uninstall", .run = &hostFaultAfterUninstall },
        { .name = "host-fault-in-host-call", .run = &hostFaultInHostCall },
        { .name = "write-sealed-code",
          .run = [] { return writeToSealedCode(SealedCodeWriter::SealingThread); } },
        { .name = "write-sealed-code-fresh-thread",
          .run = [] { return writeToSealedCode(SealedCodeWriter::FreshThread); } },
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
