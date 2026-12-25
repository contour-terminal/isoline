// SPDX-License-Identifier: Apache-2.0
#pragma once

// The arm64 target: machine::ITarget over arm64's tables (P6 Task 9). Its register file, conventions, frame
// and stack rules are Registers.hpp's rows; its operand constraints are the encoding table's and the
// pseudo-instructions' (Instructions.hpp); selection is the Selector over Selection.def; encoding lays the
// branches out (BranchLayout.hpp) and emits the function through the frame's lowering (Lowering.hpp). Every
// arm64 ABI (Linux, macOS, Windows) has the one host convention row, Aapcs64. Constructed for one
// TargetDescription by create(), which refuses a description it cannot serve; stateless thereafter.

#include <cstdint>
#include <expected>
#include <memory_resource>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64
{

/// The routines the arm64 target generates outside a function body (#541's E23), each emitted once per module
/// or per signature by an ITarget member: scripts/lowering-data-lists.txt's [routine] lists those its
/// Routines.def has no rows for yet, which stage 7 makes steps (machine/Routines.hpp's RoutineRow, Task L8).
enum class RoutineKind : uint8_t
{
    EntryTrampoline, ///< The module's entry trampoline, up to its return (emitEntryTrampoline()).
    /// The module's trap exit, which every trap site and failed stub jumps to: the unwinding path back to the
    /// trampoline's frame, its shadow stack unwound (emitEntryTrampoline()).
    TrapExit,
    EntryAdapter, ///< The entry adapter of a signature (emitEntryAdapter()).
    TypedEntry,   ///< The typed entry of a signature (emitTypedEntry()).
    HostAdapter,  ///< The typed leaf host adapter of a signature (emitHostAdapter()).
};

/// The most bytes of code one arm64 module spans: what b and bl reach (±128 MiB), from its first byte to its
/// last (P6 Decision "Branch ranges").
inline constexpr auto Arm64CodeLimit = uint64_t { 128 } << 20;

/// The offsets of the direct tail calls' b in one function's code, from its @p start in @p buffer: @p named,
/// the lowering's, and every b whose fixup names a function's entry or tail entry of @p labels bound by now,
/// whether or not the lowering named it (machine::isEntryLabel()), which verifyTailBranches() then holds to
/// its row's authentication. A test of each b's label: no work over the module's entries per function.
/// @param buffer The module's code, the function's fixups not resolved yet.
/// @param start Where the function's code starts in @p buffer.
/// @param labels The module's labels.
/// @param named The offsets, from @p start, of the b the lowering emitted as direct tail calls.
/// @param memory Where the result is allocated.
/// @return @p named, then each other such b's offset from @p start, ascending.
[[nodiscard]] std::pmr::vector<uint32_t> directTailBranchesOf(machine::CodeBuffer const& buffer,
                                                              uint64_t start,
                                                              machine::ModuleLabels const& labels,
                                                              std::span<uint32_t const> named,
                                                              std::pmr::memory_resource& memory);

/// The arm64 code generator for one target description.
class Arm64Target final: public machine::ITarget
{
  public:
    /// The target for @p description.
    /// @param description What to generate code for: arm64, an ABI with a host convention row, any of
    ///                    arm64's features.
    /// @return The target; or UnsupportedTarget for another architecture, an ABI without a host convention,
    ///         or a feature of another architecture (x86-64's).
    [[nodiscard]] static std::expected<Arm64Target, CompileError> create(
        machine::TargetDescription description);

    /// The target for @p description whose code is checked against @p hardening rather than the
    /// description's OS row (OsHardeningTable), which it still emits by: the seam through which a test
    /// reaches the refusal of code without the pads and signing a row asks for. encode() refuses a function
    /// that fails the check; emitEntryTrampoline() and emitEntryAdapter() Require their code to pass it, so a
    /// row other than the OS's aborts there.
    /// @param description As create()'s.
    /// @param hardening The row encode(), emitEntryTrampoline() and emitEntryAdapter() verify against.
    /// @return As create()'s.
    [[nodiscard]] static std::expected<Arm64Target, CompileError> create(
        machine::TargetDescription description, OsHardeningRow const& hardening);

    [[nodiscard]] machine::TargetDescription const& description() const noexcept override
    {
        return _description;
    }

    [[nodiscard]] machine::FrameRule frameRule() const noexcept override;

    [[nodiscard]] machine::StackRule stackRule() const noexcept override;

    [[nodiscard]] uint64_t codeLimit() const noexcept override;
    [[nodiscard]] BranchTargetEnforcement branchTargets() const noexcept override;

    [[nodiscard]] FeatureSet loweredFeatures() const noexcept override;

    [[nodiscard]] machine::ConventionRow const& conventionRow(machine::Convention convention) const override;

    [[nodiscard]] machine::ConventionRow const& internalConventionRow(
        machine::ContextReload reload) const noexcept override;

    [[nodiscard]] std::span<machine::PhysicalRegister const> allocatable(
        machine::RegisterClass registerClass) const noexcept override;

    [[nodiscard]] machine::RegisterSet discardedRegisters() const noexcept override;

    [[nodiscard]] machine::RegisterSet unallocatedClobbers() const noexcept override;
    [[nodiscard]] bool copiesRegister(uint16_t machineOpcode) const noexcept override;

    [[nodiscard]] std::span<machine::OperandConstraint const> constraints(
        uint16_t machineOpcode) const override;

    /// Selects @p function (Require: the compile's target is this one's description).
    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context) const override;

    /// Encodes @p function: its branches laid out, the whole function sized and checked against the code
    /// limit from the buffer's start (ArtifactTooLarge, before a byte is written), then emitted, the body's
    /// bytes Required equal to the layout's. @p interruption is asked through the dominator tree, the loop
    /// nesting and the block order, and between the layout, the sizing and the emission (Cancelled).
    [[nodiscard]] std::expected<void, CompileError> encode(
        machine::MachineFunction const& function,
        machine::FrameLayout const& frame,
        machine::ModuleLabels const& labels,
        machine::CodeBuffer& buffer,
        intermediate::IInterruption const& interruption) const override;

    /// The entry adapter of @p type (Trampoline.cpp), hardened as the trampoline is: called with the
    /// function's code in x3 and the RawValue
    /// cells in x4, it keeps both in its frame, passes the arguments under the internal convention (stack
    /// arguments and a result area in its own frame, the area's pointer in x8), calls the function, and
    /// writes the results back into the cells. Refused FrameTooLarge past the frame rule's largest frame,
    /// as a function's frame is.
    [[nodiscard]] std::expected<void, CompileError> emitEntryAdapter(
        binary::FuncType const& type, machine::CodeBuffer& buffer) const override;

    /// The entry adapter's stack arguments and result area (Trampoline.cpp), rounded to 16.
    [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& type) const override;

    /// The entry adapter's whole frame (Trampoline.cpp): its frame record, the stack arguments, the result
    /// area and its two slots, rounded to 16. What emitEntryAdapter() checks against the frame rule's largest
    /// frame.
    /// @param type The functions' type.
    /// @return The bytes.
    [[nodiscard]] static uint64_t entryAdapterFrameBytes(binary::FuncType const& type);

    /// The module's entry trampoline and its trap exit (Trampoline.cpp), by TrampolineEntryRows and
    /// TrapExitRows: the OS row's call-target placement (hardeningFor()), isb, the frame record, x19–x28 and
    /// d8–d15 saved in pairs, x28 and x27 from x0 and x1, sp recorded as ExecutionState::entryStackPointer,
    /// the adapter called through x2; the trap exit resets sp from entryStackPointer, so that both ways out
    /// restore from the same layout and return through the row's placement before a return, with sp what the
    /// entry signed against.
    void emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const override;

    void emitTypedEntry(binary::FuncType const& type,
                        machine::CodeBuffer& buffer,
                        machine::CodeLabel trapExit) const override;

    [[nodiscard]] bool hasTypedEntry(binary::FuncType const& type) const override;

    void emitHostAdapter(std::span<intermediate::Type const> parameters,
                         std::span<intermediate::Type const> results,
                         machine::CodeBuffer& buffer,
                         machine::CodeLabel label) const override;

  private:
    Arm64Target(machine::TargetDescription description, OsHardeningRow const& hardening) noexcept:
        _description { description }, _hardening { hardening }
    {
    }

    machine::TargetDescription _description;
    /// What the code is verified against: encode()'s refusal, and the trampoline's and adapters' Require.
    OsHardeningRow _hardening;
};

} // namespace isoline::compiler::arm64
