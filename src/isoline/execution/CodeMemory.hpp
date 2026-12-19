// SPDX-License-Identifier: Apache-2.0
#pragma once

// Executable memory: generated code is sealed into pages that are never writable and executable at once, by
// the platform's own sequence (PlatformCodeMemory.hpp: MAP_JIT on macOS, PROT_BTI on Linux arm64, Windows
// CFG and unwind tables). The interface is the seam both code generators seal through, and a test can stand
// in for.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>

#include <isoline/compiler/IndirectTargets.hpp>

namespace isoline::platform
{
class IVirtualMemory;
} // namespace isoline::platform

namespace isoline::execution
{

// Which landing pads code carries, and the alignment of its call targets: what the Compiler emits.
using compiler::BranchTargetEnforcement;
using compiler::CallTargetAlignment;
using compiler::LastBranchTargetEnforcement;

/// Whether sealed code's landing pads are enforced.
enum class BranchTargetState : uint8_t
{
    NotRequested, ///< The code asked for no enforcement (BranchTargetEnforcement::None).
    Enforced,     ///< Its pages enforce the pads (PROT_BTI): a branch elsewhere faults.
    /// Asked for, but not enforced: a platform without it, a processor without HWCAP2_BTI, or a kernel that
    /// refused PROT_BTI (EINVAL). The pads are there; nothing checks them.
    Unenforced,
};

/// The last BranchTargetState enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastBranchTargetState = BranchTargetState::Unenforced;

/// What to seal: the code and what the platform must know of it.
struct SealRequest
{
    /// The code; empty code is sealed too, as one granule holding nothing.
    std::span<std::byte const> code {};
    /// The offsets into code that host code calls indirectly (the entry trampoline): each a multiple of
    /// CallTargetAlignment and within code (checked). Under Control Flow Guard, the only valid call targets.
    std::span<uint32_t const> callTargets {};
    /// The unwind table inside code (Windows RUNTIME_FUNCTIONs and their unwind blobs), registered once
    /// sealed; empty for none. Within code (checked).
    std::span<std::byte const> unwindTable {};
    /// Which landing pads the code carries.
    BranchTargetEnforcement branchTargets = BranchTargetEnforcement::None;
};

/// Why code could not be sealed.
enum class CodeMemoryError : uint8_t
{
    MapRefused,                  ///< The system refused the pages (out of address space or memory).
    ProtectRefused,              ///< The system refused to change their protection.
    InstructionCacheSyncRefused, ///< Making the code visible to instruction fetch was refused.
    ControlFlowGuardRefused,     ///< Marking its call targets valid was refused.
    UnwindRegistrationRefused,   ///< Registering its unwind table was refused.
    Unavailable,                 ///< The platform generates no code (CodeMemoryKind::Unavailable).
    /// The fault handler's registry holds as many modules' guard-page code as it may (CodeRegistry: Full):
    /// the code could not be registered, so it is not handed out.
    RegistryFull,
};

/// The last CodeMemoryError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCodeMemoryError = CodeMemoryError::RegistryFull;

/// Code sealed into executable memory, unmapped when destroyed. Its bytes never change.
class ISealedCode
{
  public:
    virtual ~ISealedCode() = default;

    /// The code: the bytes seal() was given, at the address they run at.
    [[nodiscard]] virtual std::span<std::byte const> code() const noexcept = 0;

    /// Whether its landing pads are enforced.
    [[nodiscard]] virtual BranchTargetState branchTargets() const noexcept = 0;

    /// Context-synchronizes the calling thread, so that it may execute the code the sealing thread made
    /// visible (arm64 isb; nothing where instruction fetch is coherent): what a thread does before it first
    /// reaches the code other than through the trampoline (CompiledExecutor::prepareInstance()). An
    /// embedder's own ICodeMemory must implement it on arm64, where instruction fetch is not coherent with
    /// the sealing thread's stores (an `isb`, as platform::IInstructionCache::synchronizeThisThread() does):
    /// a thread that skips it may run stale instructions. Where fetch is coherent (x86-64) it may do nothing.
    virtual void synchronizeThisThread() const noexcept = 0;

  protected:
    ISealedCode() = default;
    ISealedCode(ISealedCode const&) = default;
    ISealedCode(ISealedCode&&) = default;
    ISealedCode& operator=(ISealedCode const&) = default;
    ISealedCode& operator=(ISealedCode&&) = default;
};

/// Where generated code is made executable: the DI seam for the platform's executable memory.
class ICodeMemory
{
  public:
    virtual ~ICodeMemory() = default;

    /// Maps pages, copies @p request's code in and seals them executable, never writable and executable at
    /// once. The code's first byte is a page's first, at a multiple of 4 KiB at least: arm64's code reaches
    /// its module's vector constants by page (adrp, P5b Decision D11), counting pages from the code's start.
    /// On success the code is executable by every thread of the process (amended for P6, 2026-11-26: F5),
    /// each thread having synchronized itself (ISealedCode::synchronizeThisThread(), or the trampoline's
    /// isb).
    /// @param request The code and what the platform must know of it.
    /// @return The sealed code; or why the system refused, with nothing left mapped.
    [[nodiscard]] virtual std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        SealRequest const& request) = 0;

  protected:
    ICodeMemory() = default;
    ICodeMemory(ICodeMemory const&) = default;
    ICodeMemory(ICodeMemory&&) = default;
    ICodeMemory& operator=(ICodeMemory const&) = default;
    ICodeMemory& operator=(ICodeMemory&&) = default;
};

/// What builds a code memory over a virtual memory, as execution::makeSystemCodeMemory() builds the system's
/// (EngineConfig::codeMemoryFactory): the code memory; or why it could not be built. A callable, so that a
/// factory may carry its own state (what a test records of its builds).
using CodeMemoryFactory = std::function<std::expected<std::shared_ptr<ICodeMemory>, CodeMemoryError>(
    std::shared_ptr<platform::IVirtualMemory> virtualMemory)>;

} // namespace isoline::execution
