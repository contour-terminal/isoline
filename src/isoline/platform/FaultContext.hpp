// SPDX-License-Identifier: Apache-2.0
#pragma once

// A faulting thread's state as Isoline's fault handler sees it: what the kernel says the fault was, where it
// happened, and the general registers of the native context. Each (OS, architecture) row implements it over
// its native context (siginfo_t + ucontext_t, EXCEPTION_POINTERS; Task 13); the fault classification reads it
// alone (execution/FaultClassification.hpp), so its every decision is testable with a fake.

#include <cstdint>

namespace isoline::platform
{

/// What kind of fault the kernel reports, from the OS's FaultCodeTable (Task 13).
enum class FaultKind : uint8_t
{
    Other,           ///< Anything else: never a guest's trap.
    AccessViolation, ///< An access to a page it may not touch (SEGV_MAPERR, SEGV_ACCERR, a read or write AV).
    BusError,        ///< macOS's SIGBUS for a PROT_NONE access, FreeBSD's in its compatibility translation.
};

/// Who raised the fault.
enum class FaultOrigin : uint8_t
{
    Kernel, ///< The kernel, for the faulting instruction.
    Sent,   ///< Another process or thread (kill, tgkill, sigqueue: SentCodeTable), whose address is
            ///< meaningless.
};

/// The faulting thread's state as the handler sees it. Every member is async-signal-safe: plain reads of the
/// native context, and one write of its program counter.
class IFaultContext
{
  public:
    virtual ~IFaultContext() = default;

    /// The fault's kind (si_code; Windows' ExceptionInformation[0]).
    [[nodiscard]] virtual FaultKind kind() const noexcept = 0;

    /// Who raised it (a si_code of the system's SentCodeTable is Sent; every Windows exception is Kernel).
    [[nodiscard]] virtual FaultOrigin origin() const noexcept = 0;

    /// The address of the faulting instruction.
    [[nodiscard]] virtual std::uintptr_t programCounter() const noexcept = 0;

    /// The address the instruction accessed (si_addr; Windows' ExceptionInformation[1]).
    [[nodiscard]] virtual std::uintptr_t faultAddress() const noexcept = 0;

    /// A general register of the native context.
    /// @param number Its number in the target's register file (x86-64's RegisterTable: rax 0 … r15 15).
    /// @return Its value at the fault.
    [[nodiscard]] virtual std::uintptr_t generalRegister(uint8_t number) const noexcept = 0;

    /// Makes the thread resume at @p programCounter when the handler returns, every other register as it was.
    /// @param programCounter Where it resumes.
    virtual void redirect(std::uintptr_t programCounter) noexcept = 0;
};

} // namespace isoline::platform
