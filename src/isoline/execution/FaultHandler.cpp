// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/FaultHandler.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/FaultClassification.hpp>
#include <isoline/platform/ForkHandlers.hpp>

namespace isoline::execution
{

namespace
{
    /// The installed handler, as its entry finds it, and how many faults are inside the entry.
    struct ActiveHandler
    {
        std::atomic<FaultHandler const*> handler { nullptr }; ///< The installed one; null when none is.
        std::atomic<uint32_t> faultsInFlight { 0 };           ///< Entries that have not returned yet.
    };

    // The entry runs in a signal or a vectored handler: what it reads is lock-free.
    static_assert(std::atomic<FaultHandler const*>::is_always_lock_free);
    static_assert(std::atomic<uint32_t>::is_always_lock_free);

    /// A signature we do not own: a signal handler and a vectored exception handler receive no user pointer,
    /// so the one installed handler is reached through this process-global, which install() sets and the
    /// destructor clears. Never freed, as nothing in it needs freeing.
    ActiveHandler activeHandler {};

    /// Counts a fault inside the entry for as long as it lives. Sequentially consistent, as is the
    /// destructor's clear-then-wait: either an entry sees no handler, or the destructor sees it in flight.
    class FaultInFlight
    {
      public:
        FaultInFlight() noexcept { activeHandler.faultsInFlight.fetch_add(1, std::memory_order_seq_cst); }
        FaultInFlight(FaultInFlight const&) = delete;
        FaultInFlight(FaultInFlight&&) = delete;
        FaultInFlight& operator=(FaultInFlight const&) = delete;
        FaultInFlight& operator=(FaultInFlight&&) = delete;
        ~FaultInFlight() { activeHandler.faultsInFlight.fetch_sub(1, std::memory_order_seq_cst); }
    };

    /// What install() reports for each refusal of the interception, at the refusal's index.
    constexpr auto InstallErrorTable = std::to_array<FaultHandlerError>({
        FaultHandlerError::InstallRefused,   // InterceptionError::InstallRefused
        FaultHandlerError::AlreadyInstalled, // InterceptionError::AlreadyIntercepting: one entry per process
    });

    /// Resets the count of faults in the entry in the child of a fork(): the forking thread is its only
    /// thread, and it is not in the entry.
    // uncovered-begin(fork-child)
    void forgetFaultsInFlight() noexcept
    {
        activeHandler.faultsInFlight.store(0, std::memory_order_seq_cst);
    }
    // uncovered-end(fork-child)

    /// Waits until no fault is inside the entry, with no deadline (FaultHandler::~FaultHandler()).
    void waitForFaultsInFlight() noexcept
    {
        while (activeHandler.faultsInFlight.load(std::memory_order_seq_cst) != 0)
            std::this_thread::yield();
    }

    static_assert(InstallErrorTable.size()
                      == std::size_t { std::to_underlying(platform::InterceptionError::AlreadyIntercepting) }
                             + 1,
                  "InstallErrorTable holds one row per InterceptionError");
} // namespace

std::expected<std::shared_ptr<FaultHandler>, FaultHandlerError> FaultHandler::install(
    FaultHandlerConfig config, platform::IFaultInterception& interception)
{
    auto const* const hostRow = compiler::machine::targetRowOf(HostArchitecture);
    if (!config.roles && hostRow == nullptr)
        return std::unexpected { FaultHandlerError::NoHostTarget }; // uncovered(no-host-target)
    // A fork child must not wait for faults its parent's other threads were in: registered once, before the
    // first handler is published.
    static auto const forkChildren = platform::runInForkChildren(&forgetFaultsInFlight);
    if (!forkChildren)
        return std::unexpected { FaultHandlerError::InstallRefused }; // uncovered(atfork-refused)
    auto handler = std::make_shared<FaultHandler>(
        ConstructionKey {},
        config.maxCodeRegions,
        config.roles.value_or(hostRow != nullptr ? hostRow->registerRoles
                                                 : compiler::machine::RegisterRoles {}),
        interception);
    // Published before the interception goes in, so that the first fault finds it.
    auto const* none = static_cast<FaultHandler const*>(nullptr);
    if (!activeHandler.handler.compare_exchange_strong(none, handler.get(), std::memory_order_seq_cst))
        return std::unexpected { FaultHandlerError::AlreadyInstalled };
    if (auto const installed = interception.install(&FaultHandler::entry); !installed)
    {
        // Withdrawn, so that the destructor finds another's (or none) and uninstalls nothing; a fault that
        // found it meanwhile is waited for there.
        activeHandler.handler.store(nullptr, std::memory_order_seq_cst);
        return std::unexpected { InstallErrorTable[std::to_underlying(installed.error())] };
    }
    return handler;
}

FaultHandler::FaultHandler(ConstructionKey /*key*/,
                           uint32_t maxCodeRegions,
                           compiler::machine::RegisterRoles roles,
                           platform::IFaultInterception& interception):
    _registry { maxCodeRegions }, _roles { roles }, _interception { &interception }
{
}

FaultHandler::~FaultHandler()
{
    // Only the installed one uninstalls. Every one waits: one whose install was refused was published
    // until then, and a fault may have found it.
    auto const* self = static_cast<FaultHandler const*>(this);
    if (activeHandler.handler.compare_exchange_strong(self, nullptr, std::memory_order_seq_cst))
        std::ignore = _interception->uninstall();
    waitForFaultsInFlight();
}

std::expected<CodeRegistration, RegistryError> FaultHandler::registerCode(CodeRegion const& region)
{
    return _registry.add(region, shared_from_this());
}

platform::FaultVerdict FaultHandler::entry(platform::IFaultContext& context) noexcept
{
    auto const inFlight = FaultInFlight {};
    auto const* const handler = activeHandler.handler.load(std::memory_order_seq_cst);
    if (handler == nullptr)
        return platform::FaultVerdict::Chain;
    auto const decision = classifyFault(context, handler->_registry, handler->_roles);
    auto const* const trap = std::get_if<TrapAtFault>(&decision);
    if (trap == nullptr)
        return platform::FaultVerdict::Chain;
    applyTrap(context, *trap, handler->_roles);
    handler->_convertedFaults.fetch_add(1, std::memory_order_relaxed);
    return platform::FaultVerdict::Resume;
}

} // namespace isoline::execution
