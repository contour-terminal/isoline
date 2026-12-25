// SPDX-License-Identifier: Apache-2.0
#pragma once

// The machine layer's target seam: what a backend provides, so that everything between the optimized
// intermediate code and the bytes (layout, liveness, register allocation, the compile pipeline) is
// target-independent. x86-64 implements it (P5), arm64 too (P6). A target is data first: its register
// files (allocatable()), the operand constraints of its opcodes (constraints()), its frame rule and its
// calling conventions (CallingConvention.hpp) are rows; selection, encoding and the entry code are the
// code a new target brings. What code is generated for, TargetDescription, lives in its own data-only
// header, so that what names a target (CompileConfig, an artifact's key) needs nothing of the backend.

#include <algorithm>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>

namespace isoline::binary
{
struct FuncType;
} // namespace isoline::binary

namespace isoline::validate
{
class ValidatedModule;
} // namespace isoline::validate

namespace isoline::compiler::machine
{

class HostAdapterTable;

/// What instruction selection is given beside the function: the compile's configuration, the module the
/// function belongs to, its index in the code section and the module's imported functions, the compile's
/// cancellation, and the arena the machine function allocates from.
struct SelectionContext
{
    CompileConfig const& config;             ///< The compile's configuration (target, mode, guard).
    validate::ValidatedModule const& module; ///< The module.
    uint32_t codeIndex;                      ///< The function's index in the code section.
    /// How many functions the module imports: a direct call's function index less this is its code index.
    /// Counted once per module by its compile, so that no function scans the imports.
    uint32_t importedFunctions;
    intermediate::IInterruption const&
        interruption;                  ///< The compile's cancellation, asked as selection proceeds.
    std::pmr::memory_resource& memory; ///< What the machine function allocates from.
    /// Per memory of the module's index space, imports first, its declared minimum in bytes
    /// (optimization::memoryMinimumBytesOf()): what a checkMemory's clamp is chosen by
    /// (intermediate::memoryClampOf()). Empty where unknown, which no access is clamped by its index for.
    std::span<uint64_t const> memoryMinimumBytes {};
    /// Whether the module's functions keep their InstanceContext in a frame slot and reload it after every
    /// call (translation::contextReloadOf(), computed once per module; P5b Decision D7): the machine function
    /// is made with it, so that its frame has the slot. None, P5's frame, where the caller does not say.
    ContextReload contextReload = ContextReload::None;
    /// Per code index, whether the function returns with the InstanceContext it was entered with
    /// (translation::contextOnReturnOf()), which decides whether a direct call of it reloads the register in
    /// an AfterEveryCall module. Empty, where the caller does not say, for MayDiffer everywhere.
    std::span<ContextOnReturn const> contextOnReturn {};
    /// Whether the module's code records an exception site at every call (computed once per module, as the
    /// translation decides it): where it does, a host tail call's out-of-line call is a Discarded site.
    SiteTables siteTables = SiteTables::None;
    /// The features whose values selection lowers: the compile's target's (ITarget::loweredFeatures()), which
    /// the Compiler passes. None, where the caller does not say, for compiler::moduleFeatures() of the
    /// architecture selected for.
    std::optional<FeatureSet> lowered {};
};

/// What a function's code reaches beyond itself in the module's code buffer: every function of the module,
/// by code index, for a direct call's rel32, and the entry trampoline's trap exit, which every trap site
/// jumps to (P5 Decision "Traps never skip a C++ frame"). The labels belong to the module's CodeBuffer; the
/// module's compile binds them as it emits the functions and the trampoline.
/// Which of a function's tail entries a direct tail call enters, by how the caller's frame cost compares
/// with the callee's, which the caller knows statically: the difference in x15 is then never negative, and
/// the entry adds or subtracts it with one instruction, never testing its sign; or, where they are equal, it
/// leaves the frame counts as they are.
enum class TailEntryKind : uint8_t
{
    Releasing, ///< The caller's frame costs more than the callee's: x15 their difference, given back.
    Charging,  ///< The callee's costs more: x15 the difference, charged, a borrow taking the slow path.
    /// The two cost the same stack values (ValidatedModule::frameCost, which each entry charges) and, as
    /// every frame does, one call of the depth: the release and the charge cancel and cannot borrow, so that
    /// the counts are neither loaded nor stored. x15 is not set.
    Equal,
    /// A tail call through a dispatch row (return_call_indirect, return_call_ref), whose caller knows its own
    /// frame's cost alone: x15 that cost, released here with this function's charge. Reached by br through
    /// the row's tailCode (runtime::FunctionDispatch), so its first word is a call target's landing pad.
    Dispatched,
};

/// How many tail entries each function has: one per TailEntryKind.
inline constexpr auto TailEntryKinds = std::size_t { std::to_underlying(TailEntryKind::Dispatched) } + 1;

/// Both spans of entries ascend by label, as the Compiler creates their labels in order before any
/// function's code: that a label is an entry is a binary search (isEntryLabel()).
struct ModuleLabels
{
    std::span<CodeLabel const> functions {}; ///< Per code index, the label of the function's entry.
    /// Per code index, TailEntryKinds labels, in TailEntryKind order: the function's tail entries, where a
    /// direct return_call of the module enters it with its caller's frame release pending (arm64's); empty
    /// where the compile has none, which every direct tail call then enters at the entry.
    std::span<CodeLabel const> tailEntries {};
    /// The tail entries the function being encoded binds (tailEntries's of its code index); empty outside a
    /// module's compile.
    std::span<CodeLabel const> ownTailEntries {};
    CodeLabel trapExit {}; ///< The trampoline's trap exit.
    /// Per code index, whether its function returns with the InstanceContext it was entered with
    /// (translation::contextOnReturnOf()): arm64's direct call of a Kept one reloads no context after it.
    /// Empty outside a module's compile, or in a module that reloads no context, for MayDiffer everywhere.
    std::span<ContextOnReturn const> contextOnReturn {};
    /// The module's vector constants (P5b Decision D11), which the Compiler emits after its functions; none
    /// for a module the encoding of which reaches no pool (a test's of no vector constant).
    VectorConstantPool* vectorConstants = nullptr;
    /// The module's typed leaf host adapters (docs/design/typed-host-functions.md), which the Compiler emits
    /// after its typed entries; none where no host-call path may reach one (a test's function alone), whose
    /// host-call paths then take the generic path only.
    HostAdapterTable* hostAdapters = nullptr;
};

/// Whether @p label is a function's entry or one of its tail entries in @p labels: a binary search of each
/// span, which ascend by label (ModuleLabels).
/// @param labels The module's labels.
/// @param label The label.
/// @return Whether it is an entry.
[[nodiscard]] inline bool isEntryLabel(ModuleLabels const& labels, CodeLabel label) noexcept
{
    return std::ranges::binary_search(labels.functions, label)
           || std::ranges::binary_search(labels.tailEntries, label);
}

/// A code generator for one instruction set and operating-system ABI.
///
/// Stateless once constructed, and safe to share between compiles: every method is const. A target is
/// constructed for one TargetDescription, through a static factory that refuses a description it cannot
/// serve, and has no setters.
class ITarget
{
  public:
    virtual ~ITarget() = default;

    /// What the target generates code for.
    [[nodiscard]] virtual TargetDescription const& description() const noexcept = 0;

    /// The target's bound on a native frame (its FrameRule row).
    [[nodiscard]] virtual FrameRule frameRule() const noexcept = 0;

    /// The target's stack rule: the alignment every call leaves with, and what a call pushes.
    [[nodiscard]] virtual StackRule stackRule() const noexcept = 0;

    /// The most bytes of code one module may span: the reach of the target's call and branch forms, which a
    /// module's code buffer must keep from its first byte to its last (x86-64's rel32: 2 GiB − 1; arm64's
    /// b and bl: 128 MiB). A module past it is refused with ArtifactTooLarge, never encoded.
    [[nodiscard]] virtual uint64_t codeLimit() const noexcept = 0;

    /// The landing pads the target's code carries at every indirect-branch target, which sealing may enforce
    /// (CompiledCode::branchTargets): arm64's where its OS row places them, none on x86-64.
    [[nodiscard]] virtual BranchTargetEnforcement branchTargets() const noexcept = 0;

    /// The features whose modules the target compiles: what the Compiler admits a module by (checkModule()),
    /// and selection a V128 value by (SelectionContext::lowered). A backend's is compiler::moduleFeatures()
    /// of its architecture, CompilerFeatureTable's lowered column; a test's target may name more, to run the
    /// rows of a feature its backend lowers in part before the column names it (P5b's staged SIMD).
    [[nodiscard]] virtual FeatureSet loweredFeatures() const noexcept = 0;

    /// The target's row of @p convention: its internal convention's, its polls' (Safepoint), or its host's
    /// (hostConvention(description())), which the stubs and the entry trampoline use.
    /// @param convention WasmInternal, Safepoint or the host convention (Require).
    [[nodiscard]] virtual ConventionRow const& conventionRow(Convention convention) const = 0;

    /// The target's internal convention for a module of @p reload (P5b Decision D7): its WasmInternal row, or
    /// the context-reload one, which does not preserve the InstanceContext register. What a function's frame
    /// saves by, and its calls are made under.
    /// @param reload Whether the module's functions reload the InstanceContext register after every call.
    [[nodiscard]] virtual ConventionRow const& internalConventionRow(ContextReload reload) const noexcept = 0;

    /// The registers of @p registerClass the allocator may assign, in its order of preference.
    [[nodiscard]] virtual std::span<PhysicalRegister const> allocatable(
        RegisterClass registerClass) const noexcept = 0;

    /// The registers whose writes the target discards: what an instruction writes to one is never read back,
    /// so it holds the same value before and after (arm64's zero register, which a flag-setting compare
    /// names as its destination). None on x86-64. A write to any other register, allocatable or not, changes
    /// what it holds.
    [[nodiscard]] virtual RegisterSet discardedRegisters() const noexcept = 0;

    /// The registers the allocator never assigns that a call, under either of the target's conventions, may
    /// write: arm64's x16 and x17 (IP0 and IP1, which a veneer or the callee may use) and x30 (the link
    /// register its bl writes). None on x86-64, whose unallocated registers (rsp, rbp, r14, r15) every call
    /// preserves. A ClobberOperand's set (forEachClobbered()) names the allocatable registers only; these are
    /// the rest of what the call writes, which no value of the allocator's may live in across it.
    [[nodiscard]] virtual RegisterSet unallocatedClobbers() const noexcept = 0;

    /// What @p machineOpcode asks of each of its operands, by position: their roles, classes, fixed
    /// registers and whether a memory operand will do. An instruction with more operands than rows (a
    /// variadic tail) takes the last row for the rest. A row at an immediate, label, stub or constant
    /// operand's position is not read. A pseudo-instruction's are derived from its contract (Contracts.hpp,
    /// #541's E18) under the host convention: what the allocator and the verifier read of it.
    /// @param machineOpcode An opcode of the target's (Require).
    [[nodiscard]] virtual std::span<OperandConstraint const> constraints(uint16_t machineOpcode) const = 0;

    /// Whether @p machineOpcode copies its second operand's register into its first: the allocator prefers
    /// one register for both, so that the copy becomes a self-copy the encoder may leave out.
    /// @param machineOpcode An opcode of the target's.
    [[nodiscard]] virtual bool copiesRegister(uint16_t machineOpcode) const noexcept = 0;

    /// Selects machine instructions for @p function: its blocks in machine terms, with critical edges
    /// split, so that no block is added after selection.
    /// @param function A verified, optimized function.
    /// @param context The compile's context.
    /// @return The machine function; or why selection refused (Cancelled, a cap).
    [[nodiscard]] virtual std::expected<MachineFunction, CompileError> select(
        intermediate::Function const& function, SelectionContext const& context) const = 0;

    /// Encodes @p function, allocated, with its frame @p frame, into @p buffer, at its current offset: the
    /// prologue, the blocks in the layout linearize() gives, the moves the allocator inserted before each
    /// instruction, and the out-of-line paths (trap sites, slow paths, jump tables) after them.
    /// @param function The allocated function.
    /// @param frame Its frame.
    /// @param labels The module's labels its calls and trap sites reach.
    /// @param buffer The module's code buffer.
    /// @param interruption The compile's cancellation, asked as encoding proceeds (CancellationPoll).
    /// @return Nothing; Cancelled; or why encoding refused (an instruction the target cannot encode: a
    ///         compiler bug).
    [[nodiscard]] virtual std::expected<void, CompileError> encode(
        MachineFunction const& function,
        FrameLayout const& frame,
        ModuleLabels const& labels,
        CodeBuffer& buffer,
        intermediate::IInterruption const& interruption) const = 0;

    /// Emits the entry adapter of functions of @p type at @p buffer's current offset: what the entry
    /// trampoline calls (EntryTrampoline's adapter), with the pinned registers set and, in registers of the
    /// target's choosing that the trampoline and its adapters agree on, the function's code and the RawValue
    /// cells. It passes the cells' arguments under the internal convention, calls the function, and writes
    /// its results back into the cells.
    /// @param type The functions' type: one compiledFeatures() admits.
    /// @param buffer The module's code buffer.
    /// @return Nothing; or FrameTooLarge for an adapter whose frame passes the target's frame rule
    ///         (FrameRule::largestFrameBytes): a signature of enough parameters or results under raised
    ///         DecodeLimits reaches it, so a refusal, never a Require. Nothing is emitted then.
    [[nodiscard]] virtual std::expected<void, CompileError> emitEntryAdapter(binary::FuncType const& type,
                                                                             CodeBuffer& buffer) const = 0;

    /// The stack the entry adapter of @p type takes beyond the published entry overhead
    /// (execution::EntryOverheadBytes, which covers the trampoline's saves and the adapter's fixed slots):
    /// the stack arguments and the result area the internal convention places for a type that does not fit
    /// its registers, 0 for one that does. What an entry checks against the native stack limit before it
    /// calls the trampoline, so that a wide signature's adapter cannot run past the limit before the first
    /// prologue checks it.
    /// @param type The functions' type: one compiledFeatures() admits.
    /// @return The bytes.
    [[nodiscard]] virtual uint64_t entryAdapterAreaBytes(binary::FuncType const& type) const = 0;

    /// Emits the module's entry trampoline at @p buffer's current offset, which is EntryTrampoline's entry:
    /// the host's callee-saved registers saved per the host convention, the pinned registers set, the entry
    /// stack pointer and the fault resumption recorded (ExecutionState::faultResume: the return site of its
    /// call, which leaves through the trap exit when a trap is pending), the adapter called; and binds
    /// @p trapExit, its trap exit, which every trap site and failed stub of the module's functions jumps to
    /// (ModuleLabels::trapExit). Both ways out restore every callee-saved register and return an
    /// EntryStatus.
    /// @param buffer The module's code buffer.
    /// @param trapExit The module's trap-exit label, not bound yet.
    virtual void emitEntryTrampoline(CodeBuffer& buffer, CodeLabel trapExit) const = 0;

    /// Emits the typed entry of functions of @p type at @p buffer's current offset, a call target as the
    /// trampoline's is (compiler::TypedEntryRecord says what it is called with): the trampoline's frame, so
    /// that the trap exit leaves through it unchanged, and the function called from it, its arguments moved
    /// from the host convention's places to the internal one's. A function that returned preserved what the
    /// internal convention says, so that a return reloads the rest alone. It runs no context synchronization:
    /// a caller on arm64 proves its thread synchronized since the code was sealed.
    /// @param type The functions' type.
    /// @param buffer The module's code buffer.
    /// @param trapExit The module's trap exit, bound by the trampoline.
    virtual void emitTypedEntry(binary::FuncType const& type,
                                CodeBuffer& buffer,
                                CodeLabel trapExit) const = 0;

    /// Whether functions of @p type have a typed entry: none for a reference among its types, or an area past
    /// compiler::TypedEntryAreaLimit (compiler::typedEntryLayoutOf()).
    /// @param type The functions' type.
    /// @return Whether emitTypedEntry() may be called for it.
    [[nodiscard]] virtual bool hasTypedEntry(binary::FuncType const& type) const = 0;

    /// Emits a typed leaf host adapter at @p label (docs/design/typed-host-functions.md): what a host-call
    /// path of @p parameters to @p results calls, with the row's runtime::TypedHostRecord, to call the
    /// record's thunk natively, and which returns whether the call was made, is to take the generic path, or
    /// ended abruptly. Only signatures of numbers and V128s have one.
    /// @param parameters The signature's parameters.
    /// @param results The signature's results.
    /// @param buffer The module's code buffer, where the adapter opens a frame of its own
    /// (CodeBuffer::recordFrame()),
    ///        which the compiler closes.
    /// @param label Its label, which this binds.
    virtual void emitHostAdapter(std::span<intermediate::Type const> parameters,
                                 std::span<intermediate::Type const> results,
                                 CodeBuffer& buffer,
                                 CodeLabel label) const = 0;

  protected:
    ITarget() = default;
    ITarget(ITarget const&) = default;
    ITarget(ITarget&&) = default;
    ITarget& operator=(ITarget const&) = default;
    ITarget& operator=(ITarget&&) = default;
};

/// Visits the registers a call under @p row clobbers out of the allocatable @p general then @p floats: each
/// the row does not preserve, in their order. The one derivation of a clobber list: callerSavedRegisters()
/// runs it on a target, and a target's constexpr operand rows run it on the register files the target
/// allocates.
/// @param row The convention row.
/// @param general The allocatable General registers.
/// @param floats The allocatable Float registers.
/// @param visit Called with each clobbered register.
template <typename Visit>
constexpr void forEachCallerSaved(ConventionRow const& row,
                                  std::span<PhysicalRegister const> general,
                                  std::span<PhysicalRegister const> floats,
                                  Visit const& visit)
{
    for (auto const files: { general, floats })
        for (auto const reg: files)
            if (!row.calleeSaved.contains(reg))
                visit(reg);
}

/// Visits the registers a ClobberOperand naming @p convention writes on @p target: every allocatable register
/// its row does not preserve, General then Float, in the target's order (forEachCallerSaved()).
/// @param target The target.
/// @param convention The convention the operand names.
/// @param visit Called with each clobbered register.
template <typename Visit>
void forEachClobbered(ITarget const& target, Convention convention, Visit const& visit)
{
    forEachCallerSaved(target.conventionRow(convention),
                       target.allocatable(RegisterClass::General),
                       target.allocatable(RegisterClass::Float),
                       visit);
}

/// Visits the registers @p clobber writes on @p target: its convention's unpreserved ones (forEachClobbered()
/// of its convention), or, for ClobberScope::Everything, every allocatable register, General then Float, in
/// the target's order (P5b Decision D15).
/// @param target The target.
/// @param clobber The operand.
/// @param visit Called with each clobbered register.
template <typename Visit>
void forEachClobbered(ITarget const& target, ClobberOperand const& clobber, Visit const& visit)
{
    if (clobber.scope == ClobberScope::Unpreserved)
    {
        forEachClobbered(target, clobber.convention, visit);
        return;
    }
    for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
        for (auto const reg: target.allocatable(registerClass))
            visit(reg);
}

/// The registers a call under @p convention clobbers on @p target: every allocatable register its row does
/// not preserve, General then Float, in the target's order. What a call's, a poll's, a stub's and CallHost's
/// physical definitions are, derived from the convention row and never listed by hand. (Registers the
/// allocator never assigns, such as the pinned ones, are not tracked, so a clobber of one is not listed.)
/// @param target The target.
/// @param convention Its internal convention, or its host's (Require).
/// @param memory What the list allocates from.
[[nodiscard]] inline std::pmr::vector<PhysicalRegister> callerSavedRegisters(
    ITarget const& target, Convention convention, std::pmr::memory_resource& memory)
{
    auto clobbered = std::pmr::vector<PhysicalRegister> { &memory };
    forEachClobbered(target, convention, [&](PhysicalRegister reg) { clobbered.push_back(reg); });
    return clobbered;
}

} // namespace isoline::compiler::machine
