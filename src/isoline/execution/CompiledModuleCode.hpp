// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CodeRegistry.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/ModuleCode.hpp>

namespace isoline::execution
{

/// Whether @p code is registered with the fault handler: guard-page code with at least one fault site, where
/// a fault may become a trap.
/// @param code Compiled code.
/// @return Whether CompiledModuleCode::create() registers it.
[[nodiscard]] bool needsRegistration(compiler::CompiledCode const& code) noexcept;

/// The sharing of each of @p module's memories, imported ones first: what CompiledModuleCode::create()
/// registers its code's faults with.
/// @param module The module.
/// @return One entry per memory of its index space.
[[nodiscard]] std::vector<binary::Sharing> memorySharingOf(binary::Module const& module);

/// The unwind table of @p code, the bytes of @p compiled, the system's unwinder registers when it is sealed
/// on a host of @p host: all of it where the host runs code of its architecture, none elsewhere. Another
/// architecture's table is in that architecture's layout (an x64 RUNTIME_FUNCTION is not arm64's), and its
/// code never runs here: a test compiling x86-64 code on Windows arm64 seals it without a table.
/// @param compiled Compiled code's metadata.
/// @param code Its bytes.
/// @param host The host's architecture; none where no backend targets it.
/// @return The table, a span of code; empty for none.
[[nodiscard]] std::span<std::byte const> registeredUnwindTableOf(
    compiler::CompiledCode const& compiled,
    std::span<std::byte const> code,
    std::optional<compiler::machine::Architecture> host) noexcept;

/// What sealing @p code, the bytes of @p compiled, asks of the platform: its call targets (the entry
/// trampoline), its unwind table where this host registers it (registeredUnwindTableOf()) and the landing
/// pads it carries.
/// Preconditions (checked): @p code holds compiled's codeBytes, its call targets are the trampoline alone,
/// and its unwind table lies within it.
/// @param compiled The code's metadata.
/// @param code Its bytes: compiled's own, or the compile's code buffer (compiler::ICodeSealer).
/// @return The request, which refers into both.
[[nodiscard]] SealRequest sealRequestOf(compiler::CompiledCode const& compiled,
                                        std::span<std::byte const> code);

/// A module's compiled code sealed for running: what the compiled engine's instances hold as their
/// runtime::ModuleCode (ModuleInstance::code), made once per module and shared by every instance of it in any
/// store, since the code is position independent.
///
/// It keeps the CompiledCode it was sealed from, for the metadata the executor reads (offsets, adapter
/// areas), and the sealed bytes, unmapped when the last instance lets go of it. The engine seals straight
/// from the compile's code buffer, so its CompiledCode holds no copy of the code past sealing. Guard-page
/// code (BoundsMode::GuardPages) with fault sites is registered with the process's fault handler as well
/// (code without any has no fault to turn into a trap, so takes no slot: needsRegistration()), before
/// create() returns it, so before any executor can run it, and unregistered only when the last instance lets
/// go of it, so once no thread runs it: a fault at one of its sites becomes the site's trap from its first
/// instruction on. Its members go in reverse order: the registration first, then the sealed bytes (with
/// whatever the system registered for them), then the metadata the registration read its sites from.
class CompiledModuleCode final: public runtime::ModuleCode
{
  public:
    /// Seals @p code through @p memory, then registers guard-page code with fault sites with @p handler.
    /// Preconditions (checked): @p code is not null; guard-page code comes with a handler.
    /// @param code The compiled code.
    /// @param memory What seals it.
    /// @param handler The process's fault handler, which guard-page code's registration co-owns, so that it
    ///        outlives the module; ignored, and may be null, for explicit code.
    /// @param memorySharing The sharing of each of the module's memories, imported ones first: what the
    ///        handler tells a shared memory's faults by (CodeRegion::sharing).
    /// @return The module's code; or why the system refused to seal it, or RegistryFull when the handler
    ///         holds as much code as it may (nothing stays sealed then).
    [[nodiscard]] static std::expected<std::shared_ptr<CompiledModuleCode const>, CodeMemoryError> create(
        std::shared_ptr<compiler::CompiledCode const> code,
        ICodeMemory& memory,
        std::shared_ptr<FaultHandler> const& handler,
        std::vector<binary::Sharing> memorySharing);

    /// The module's code of @p code, already sealed as @p sealed straight from the compile's code buffer
    /// (compiler::ICodeSealer; @p code holds no bytes of its own), its guard-page code registered with
    /// @p handler.
    /// Preconditions (checked): neither is null, @p sealed holds @p code's codeBytes, and guard-page code
    /// comes with a handler.
    /// @param code The compiled code's metadata.
    /// @param sealed Its code, sealed.
    /// @param handler As the other create()'s.
    /// @param memorySharing As the other create()'s.
    /// @return The module's code; or RegistryFull when the handler holds as much code as it may.
    [[nodiscard]] static std::expected<std::shared_ptr<CompiledModuleCode const>, CodeMemoryError> create(
        std::shared_ptr<compiler::CompiledCode const> code,
        std::unique_ptr<ISealedCode> sealed,
        std::shared_ptr<FaultHandler> const& handler,
        std::vector<binary::Sharing> memorySharing);

    /// The code and its metadata.
    [[nodiscard]] compiler::CompiledCode const& compiled() const noexcept { return *_code; }

    /// The imports whose accesses the code makes inline (compiler::CompiledCode::contextSlots).
    /// @return Them, ascending by function.
    [[nodiscard]] std::span<runtime::ContextSlotImport const> contextSlots() const noexcept override
    {
        return _code->contextSlots;
    }

    /// The execution mode it was compiled for, which its executor's must be.
    [[nodiscard]] runtime::ExecutionMode mode() const noexcept { return _code->config.mode; }

    /// The entry trampoline, as the host calls it.
    [[nodiscard]] compiler::EntryTrampoline trampoline() const noexcept;

    /// The function of code index @p codeIndex's entry (Require: one of the module's).
    [[nodiscard]] void const* function(uint32_t codeIndex) const;

    /// The entry adapter of the function of code index @p codeIndex (Require: one of the module's).
    [[nodiscard]] void const* adapter(uint32_t codeIndex) const;

    /// Whether the platform enforces the landing pads the code carries (CompiledCode::branchTargets), as it
    /// sealed them: a property of the sealing, not of the bytes, so the same code may be Enforced on one
    /// kernel and Unenforced on another.
    /// @return NotRequested for code without pads; else Enforced or Unenforced.
    [[nodiscard]] BranchTargetState branchTargets() const noexcept;

    /// Context-synchronizes the calling thread, so that it may execute the code (ISealedCode).
    void synchronizeThisThread() const noexcept;

    /// What lies at @p offset of the sealed code (Require: within it).
    [[nodiscard]] void const* at(uint64_t offset) const;

    /// Each function's entry and Dispatched tail entry (null where the code has none), by code index: what
    /// every instance's dispatch rows are bound to (runtime::Store::bindDispatch()), computed once, as the
    /// code is sealed, so that preparing an instance looks none of them up.
    [[nodiscard]] std::span<runtime::DispatchEntry const> dispatchEntries() const noexcept
    {
        return _entries;
    }

    /// For create() (Require: neither null; a registration exactly when needsRegistration()), the
    /// registration reading its sharing from @p memorySharing's buffer, which a move keeps.
    CompiledModuleCode(std::shared_ptr<compiler::CompiledCode const> code,
                       std::unique_ptr<ISealedCode> sealed,
                       std::vector<binary::Sharing> memorySharing,
                       std::optional<CodeRegistration> registration);

  private:
    std::shared_ptr<compiler::CompiledCode const> _code; ///< The metadata, the fault sites among it.
    std::unique_ptr<ISealedCode> _sealed;                ///< The sealed bytes.
    std::vector<binary::Sharing> _memorySharing;         ///< Each memory's sharing, the registration reads.
    std::optional<CodeRegistration> _registration;       ///< Guard-page code's registration; else none.
    std::vector<runtime::DispatchEntry> _entries;        ///< dispatchEntries(), into _sealed.
};

} // namespace isoline::execution
