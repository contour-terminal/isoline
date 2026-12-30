// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/WideValues.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::compiler
{

/// The bytes a module's code starts with before its first entry (CompiledCode's pad): a caller instrumented
/// by UBSan's function check reads the 8 bytes before an indirect call's target, which must lie in the
/// mapping (P7's carry: code memory keeps call targets off a region's first 16 bytes). CompiledModuleCode
/// checks every entry lies past it.
inline constexpr auto LeadingPadBytes = std::size_t { 16 };

/// The bytes before the trampoline, the one entry host code calls indirectly, that the compiler keeps zero:
/// UBSan's function check reads them as a signature (0xc105cafe) and a type hash, so a constant of the
/// guest's there (a function's literals, the vector constant pool) would make a sanitized caller check the
/// trampoline as instrumented and report a type mismatch. Zeros are no signature. The leading pad's zeros are
/// enough when no function precedes the trampoline.
inline constexpr auto EntryPrefixBytes = std::size_t { 8 };

static_assert(LeadingPadBytes >= EntryPrefixBytes, "the leading pad must cover an entry's prefix");

/// Whether the EntryPrefixBytes before @p offset of @p code are zero.
/// @param code The module's code.
/// @param offset An entry's offset into it.
/// @return Whether the prefix lies within the code, all zero.
[[nodiscard]] inline bool hasZeroEntryPrefix(std::span<std::byte const> code, uint64_t offset) noexcept
{
    return offset >= EntryPrefixBytes && offset <= code.size()
           && std::ranges::all_of(code.subspan(offset - EntryPrefixBytes, EntryPrefixBytes),
                                  [](std::byte byte) { return byte == std::byte { 0 }; });
}

/// A run of a module's code, by offset.
struct CodeRange
{
    uint32_t offset = 0; ///< Where it starts.
    uint32_t size = 0;   ///< How many bytes it spans.

    /// Whether both are the same run.
    [[nodiscard]] bool operator==(CodeRange const&) const = default;
};

/// A module's compiled code: the bytes Compiler::compile() generated and the metadata that runs them, made
/// once per module and shared by every instance of it in any store.
///
/// It holds no pointer and no absolute address: the code is position independent (calls within it are
/// rel32, jump tables RIP-relative, runtime addresses come through ExecutionState and InstanceContext), so
/// the same bytes run wherever they are sealed, and P8 serializes the struct as it is. Its layout, in code
/// order: a pad no entry lies in, every function of the code section, a pad to CallTargetAlignment, the entry
/// trampoline with its trap exit, then one entry adapter per function, then per type that has one its typed
/// entry, after a pad to CallTargetAlignment in a frame of its own; for a Windows target, a pad to 4 and the
/// unwind table (unwindTableOffset). Equal input and configuration give an equal CompiledCode, byte for
/// byte (Compiler.isDeterministic).
struct CompiledCode
{
    CompileConfig config; ///< How it was compiled: its target, mode, guard and caps.
    /// The code; empty when it was sealed straight from the compile's code buffer (ICodeSealer).
    std::vector<std::byte> code;
    uint32_t codeBytes = 0;                ///< The code's size, held in code or sealed.
    std::vector<uint32_t> functionOffsets; ///< Per code index, its function's offset into code.
    std::vector<uint32_t> adapterOffsets;  ///< Per code index, its entry adapter's offset into code.
    uint32_t trampolineOffset = 0;         ///< The entry trampoline's offset into code.
    /// The trampoline's trap exit's offset into code, within the trampoline: where every trap site jumps, and
    /// where a fault at one of faultSites leaves from, past the return site it resumes at
    /// (ExecutionState::faultResume, execution::FaultHandler).
    uint32_t trapExitOffset = 0;
    std::vector<uint64_t> frameCosts; ///< Per code index, its frame's cost in stack values (charged).
    /// Per code index, the offset into code of its function's Dispatched tail entry
    /// (machine::TailEntryKind::Dispatched), which a dispatch row's tailCode points at
    /// (runtime::FunctionDispatch); empty where the target gives its functions no tail entries.
    std::vector<uint32_t> tailCodeOffsets;
    /// Per code index, the offset into code of the typed entry of its function's type (TypedEntryRecord,
    /// docs/design/typed-host-calls.md), which functions of one type index share; 0, where no entry lies, for
    /// a type that has none (machine::ITarget::hasTypedEntry()).
    std::vector<uint32_t> typedEntryOffsets;
    /// The offsets into code of the module's typed leaf host adapters (docs/design/typed-host-functions.md,
    /// machine::ITarget::emitHostAdapter()), ascending, each in a frame of its own past the typed entries:
    /// what its host-call paths reach a typed leaf host function's thunk through, by bl or call.
    std::vector<uint32_t> hostAdapterOffsets;
    /// Per imported function, in import order, the host-call scratch cells a call of it takes:
    /// max(params, results), the RawValue cells a CallHost of it marshals through
    /// (ExecutionState::hostScratch).
    std::vector<uint32_t> hostScratchValues;
    /// Per code index, the stack its entry adapter takes beyond the published entry overhead
    /// (machine::ITarget::entryAdapterAreaBytes()): what an entry into it checks against the native stack
    /// limit before it calls the trampoline.
    std::vector<uint64_t> adapterAreaBytes;
    /// The runs of code that are data, not instructions (the jump tables, the vector constants), in offset
    /// order: what a disassembler of it skips (CodeMap.hpp).
    std::vector<CodeRange> dataRanges;
    /// Where the module's vector constants lie in code (machine::VectorConstantPool, P5b Decision D11):
    /// 16-byte aligned, a whole number of 16-byte constants, inside one of dataRanges (D19); 0 with
    /// constantPoolBytes 0 for none.
    uint32_t constantPoolOffset = 0;
    uint32_t constantPoolBytes = 0; ///< The vector constants' bytes; 0 for none.
    /// Every instruction whose memory operand may fault in a guard page (BoundsMode::GuardPages), sorted by
    /// codeOffset, unique, offsets into code: where the fault handler turns a fault into the site's trap.
    /// Empty in explicit mode.
    std::vector<FaultSite> faultSites;
    /// The code's frame descriptions, which are code ranges, not one per function: one per range of code that
    /// unwinds alike, in code order. Each function takes two, its own and then its pre-frame range (what runs
    /// before its frame is built: the FunctionEntry poll's slow path and the exits from before the pushes;
    /// the pad before the trampoline lies at its end); then the trampoline's and one per adapter. Sorted,
    /// disjoint and none empty, they cover the code exactly, from LeadingPadBytes to the end of the last
    /// adapter (the start of the unwind table's pad): no byte between is in none (FrameDescription_test).
    std::vector<FrameDescription> frames;
    /// The prologue records of every frame, frame by frame (FrameDescription::firstRecord).
    std::vector<UnwindRecord> unwindRecords;
    /// The offsets into code that host code calls indirectly, ascending: the trampoline's, then each typed
    /// entry's, each a multiple of
    /// CallTargetAlignment. Under Windows Control Flow Guard, the only valid call targets.
    std::vector<uint32_t> callTargets;
    /// Where in code the Windows unwind table lies (encodeWindowsUnwindInfo()): RUNTIME_FUNCTIONs, then
    /// their unwind blobs, registered when the code is sealed; 0 with unwindTableBytes 0 for none (POSIX).
    uint32_t unwindTableOffset = 0;
    uint32_t unwindTableBytes = 0; ///< The unwind table's bytes; 0 for none.
    /// Which landing pads the code carries at its indirect branch targets, which sealing may enforce
    /// (execution::SealRequest::branchTargets): the target's (machine::ITarget::branchTargets()).
    BranchTargetEnforcement branchTargets = BranchTargetEnforcement::None;
    /// Every call site an exception may unwind through, sorted by returnOffset, unique (StackMaps.hpp): what
    /// the unwinder looks each return address up in (P5b D15). Empty without exception handling, as are the
    /// five vectors after it.
    std::vector<ExceptionSite> exceptionSites {};
    /// Every try_table of the code, each function's in a run, a try_table after the one around it
    /// (ExceptionSite::innermostHandler, HandlerRecord::parent).
    std::vector<HandlerRecord> handlers {};
    std::vector<CatchRecord> catches {}; ///< Every catch clause, each try_table's in a run (HandlerRecord).
    /// Per site and clause it tries, the offset into code of the clause's landing pad
    /// (ExceptionSite::firstLandingPad): the split edge block that takes the payload and goes on at its
    /// label.
    std::vector<uint32_t> landingPads {};
    /// Every site's exception roots, sorted by codeOffset, unique (P5b D16).
    std::vector<StackMapEntry> stackMaps {};
    /// The stack maps' slots, each map's in a run (StackMapEntry::firstSlot): frame-pointer-relative offsets
    /// of root cells, each a one-word RefWord, inside their frame's spill range
    /// (FrameDescription::spillOffset).
    std::vector<int32_t> stackMapSlots {};
    /// Whether the module involves a v128 anywhere (wideValuesOf()), so that its frames take the wide rate
    /// and a Deterministic store must grant the wide native stack to instantiate it (P5b Decision D5).
    machine::WideValues wideValues = machine::WideValues::No;
    /// Whether the module's functions keep their InstanceContext in a frame slot and reload it after every
    /// call (translation::contextReloadOf(): a module with a cross-instance tail call, or with a try_table,
    /// whose frames the unwinder reads the instance of from that slot; P5b Decisions D6 and D7).
    machine::ContextReload contextReload = machine::ContextReload::None;
    /// The function imports whose direct calls the code makes as context slot accesses, as
    /// Compiler::compile() was given them: the code is right only where each is bound to that access.
    std::vector<runtime::ContextSlotImport> contextSlots {};

    /// Whether both are the same code with the same metadata.
    [[nodiscard]] bool operator==(CompiledCode const&) const = default;
};

/// The offsets host code calls indirectly, ascending (CompiledCode::callTargets): the trampoline's, then each
/// typed entry's once, which the compiler emits after it in the order its types first appear.
/// @param trampolineOffset CompiledCode::trampolineOffset.
/// @param typedEntryOffsets CompiledCode::typedEntryOffsets.
/// @return The offsets.
[[nodiscard]] std::vector<uint32_t> hostCallTargetsOf(uint32_t trampolineOffset,
                                                      std::span<uint32_t const> typedEntryOffsets);

/// Where a module's code is sealed straight from the compile's code buffer, once it is resolved and before
/// the buffer is freed (Compiler::compile()): the engine's code memory, so that the compile never copies the
/// code out of its budget (LoadLimits::maxCompileBytes) and CompiledCode holds no second copy past sealing.
class ICodeSealer
{
  public:
    ICodeSealer() = default;
    ICodeSealer(ICodeSealer const&) = delete;
    ICodeSealer(ICodeSealer&&) = delete;
    ICodeSealer& operator=(ICodeSealer const&) = delete;
    ICodeSealer& operator=(ICodeSealer&&) = delete;
    virtual ~ICodeSealer() = default;

    /// Seals @p code, a module's whole code, as @p compiled describes it (its call targets, landing pads and
    /// unwind table); an implementation keeps its outcome, which the compile does not read (a sealing failure
    /// is the engine's, not a compile error).
    /// @param code The code, valid for the call only.
    /// @param compiled Its metadata; its code is empty.
    virtual void seal(std::span<std::byte const> code, CompiledCode const& compiled) = 0;
};

} // namespace isoline::compiler
