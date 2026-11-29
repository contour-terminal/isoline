// SPDX-License-Identifier: Apache-2.0
#pragma once

// The process's guest-fault handler: what turns a fault of guard-page code at one of its recorded sites into
// the guest's trap, and hands every other fault to the handler that would have run without Isoline. One per
// process, constructed by the embedder and shared with every guard-mode engine; every code registration
// co-owns it, so it outlives each module registered with it. Its entry runs on the faulting thread, from a
// signal or a vectored exception: it classifies the fault (classifyFault()) and, for a trap, applies it
// (applyTrap()), nothing else.

#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/platform/FaultContext.hpp>
#include <isoline/platform/FaultInterception.hpp>

namespace isoline::execution
{

namespace testing
{
    class FaultHandlerAccess;
} // namespace testing

/// What a fault handler is built with.
struct FaultHandlerConfig
{
    uint32_t maxCodeRegions = 4'096; ///< How many modules' code it holds at once (CodeRegistry capacity).
    /// The registers the generated code pins; empty for the host target's (machine::TargetRow::registerRoles
    /// of HostArchitecture), which install() refuses with NoHostTarget where no backend has a row.
    std::optional<compiler::machine::RegisterRoles> roles {};
};

/// Why FaultHandler::install() refused.
enum class FaultHandlerError : uint8_t
{
    AlreadyInstalled, ///< A handler (or another entry of the interception) is installed already.
    InstallRefused,   ///< The system refused the interception.
    NoHostTarget,     ///< No roles given, and no backend generates code for this host to take them from.
};

/// The process's guest-fault handler.
class FaultHandler: public std::enable_shared_from_this<FaultHandler>
{
    /// Lets install() construct one through std::make_shared, and nothing else.
    struct ConstructionKey
    {
    };

  public:
    /// Installs the process's guest-fault handler. One per process; the embedder owns it and shares it with
    /// every guard-mode engine; every code registration co-owns it, so it outlives every module registered
    /// with it.
    /// @param config Its capacity and the pinned registers.
    /// @param interception Where faults reach it (platform::systemFaultInterception()); it outlives the
    ///        handler.
    /// Valid only once the previous handler's destructor has returned: until then it is still installed.
    /// @return The handler; or AlreadyInstalled while another lives, InstallRefused, or NoHostTarget.
    [[nodiscard]] static std::expected<std::shared_ptr<FaultHandler>, FaultHandlerError> install(
        FaultHandlerConfig config, platform::IFaultInterception& interception);

    /// For install() alone (ConstructionKey is private).
    FaultHandler(ConstructionKey key,
                 uint32_t maxCodeRegions,
                 compiler::machine::RegisterRoles roles,
                 platform::IFaultInterception& interception);

    FaultHandler(FaultHandler const&) = delete;
    FaultHandler(FaultHandler&&) = delete;
    FaultHandler& operator=(FaultHandler const&) = delete;
    FaultHandler& operator=(FaultHandler&&) = delete;

    /// Uninstalls: the previous dispositions come back, or, under a handler installed over Isoline's, the
    /// interception passes every fault through (platform::InterceptionState). Then, whether it was
    /// installed or its install was refused after it was published, it returns only once no fault on any
    /// thread is inside the entry, so that none reads the registry it destroys. The count of faults inside
    /// the entry is process-wide, so it waits for every handler's.
    ///
    /// The wait has no deadline, on purpose: giving up would free a registry an entry still reads. It
    /// blocks for as long as an entry does not return: a fault inside the entry (a host bug in it) chained
    /// to a handler that leaves by longjmp, which never decrements the count; or a thread stopped inside the
    /// entry by a debugger that does not stop all threads, or by SuspendThread. The child of a fork() starts
    /// with no fault in flight (platform::runInForkChildren() resets the count), since the threads that
    /// were in the entry do not exist there.
    ~FaultHandler();

    /// Registers one module's guard-page code, whose faults at its sites become traps.
    /// @param region The code (CodeRegistry::add()'s precondition).
    /// @return The registration, which keeps this handler alive; or Full.
    [[nodiscard]] std::expected<CodeRegistration, RegistryError> registerCode(CodeRegion const& region);

    /// The registers it reads the guest's state from: the config's, or the host target's.
    [[nodiscard]] compiler::machine::RegisterRoles roles() const noexcept { return _roles; }

  private:
    friend class testing::FaultHandlerAccess;

    /// What every fault reaches first: a trap for a guest's fault at a site, Chain for any other.
    [[nodiscard]] static platform::FaultVerdict entry(platform::IFaultContext& context) noexcept;

    CodeRegistry _registry;                      ///< The registered code.
    compiler::machine::RegisterRoles _roles;     ///< The pinned registers.
    platform::IFaultInterception* _interception; ///< Where it is installed.
    /// The faults entry() turned into traps, for the tests (testing::FaultHandlerAccess): counted in the
    /// signal handler, hence lock-free.
    mutable std::atomic<uint64_t> _convertedFaults { 0 };
    static_assert(std::atomic<uint64_t>::is_always_lock_free, "a signal handler counts the converted faults");
};

} // namespace isoline::execution
