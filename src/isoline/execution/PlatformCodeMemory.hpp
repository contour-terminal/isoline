// SPDX-License-Identifier: Apache-2.0
#pragma once

// The platform code memory (P7 Task 3): each platform row's sealing sequence as data (SealStepTable), which
// PlatformCodeMemory::seal() interprets over the platform seams, so that no page is ever writable and
// executable at once for any thread. The only writable-and-executable mapping anywhere is macOS arm64's
// MAP_JIT region, whose per-thread write protection seal() toggles around its one copy, on its own thread.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/execution/CodeMemory.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/InstructionCache.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/PlatformTable.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::execution
{

/// One step of a sealing sequence (SealStepTable). The enumerators are in the order a row must list them
/// (isWellFormed()): whatever a row leaves out, what it keeps goes in this order.
enum class SealStep : uint8_t
{
    Reserve,                ///< IVirtualMemory::reserve(): inaccessible pages, nothing committed.
    MapJitReadWrite,        ///< IJitMemory::mapJit(JitMapping::ReadWrite).
    MapJitReadWriteExecute, ///< IJitMemory::mapJit(JitMapping::ReadWriteExecute), behind the toggle.
    /// IVirtualMemory::protect() to ControlFlowGuardSealRow::preparation, where Control Flow Guard is
    /// enforced: committed executable with no valid call target, so that Windows creates the pages' bitmap,
    /// which MarkCallTargets can mark only then. Nothing is written yet, so nothing is writable and
    /// executable at once.
    PrepareCallTargets,
    MakeWritable,  ///< IVirtualMemory::protect(ReadWrite): committed, zeroed.
    OpenJitWrite,  ///< The calling thread's view of MAP_JIT regions made writable (JitWriteScope).
    Copy,          ///< The code copied in.
    CloseJitWrite, ///< The calling thread's view made executable again.
    SynchronizeInstructionCache, ///< IInstructionCache::synchronize() of the code.
    MakeExecutable,      ///< IVirtualMemory::protect() to the final protection (FinalProtectionTable).
    MarkCallTargets,     ///< IControlFlowGuard::markCallTargets(), where it is enforced.
    RegisterUnwindTable, ///< IUnwindRegistration::registerTable(), where the code carries a table.
};

/// The last SealStep enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSealStep = SealStep::RegisterUnwindTable;

/// The steps of CodeMemoryKind::ReserveWriteThenExecute (Linux, FreeBSD, Windows).
inline constexpr auto ReserveWriteThenExecuteSteps = std::to_array<SealStep>({
    SealStep::Reserve,
    SealStep::PrepareCallTargets,
    SealStep::MakeWritable,
    SealStep::Copy,
    SealStep::SynchronizeInstructionCache,
    SealStep::MakeExecutable,
    SealStep::MarkCallTargets,
    SealStep::RegisterUnwindTable,
});

/// The steps of CodeMemoryKind::MapJitWithProtection (macOS x86-64).
inline constexpr auto MapJitWithProtectionSteps = std::to_array<SealStep>({
    SealStep::MapJitReadWrite,
    SealStep::Copy,
    SealStep::SynchronizeInstructionCache,
    SealStep::MakeExecutable,
});

/// The steps of CodeMemoryKind::MapJitWithThreadToggle (macOS arm64).
inline constexpr auto MapJitWithThreadToggleSteps = std::to_array<SealStep>({
    SealStep::MapJitReadWriteExecute,
    SealStep::OpenJitWrite,
    SealStep::Copy,
    SealStep::CloseJitWrite,
    SealStep::SynchronizeInstructionCache,
});

/// How one CodeMemoryKind seals: one row of SealStepTable.
struct SealStepRow
{
    platform::CodeMemoryKind kind = platform::CodeMemoryKind::Unavailable; ///< The kind.
    std::span<SealStep const> steps;                                       ///< Its steps, in order.
    /// The kind sealed with instead where the system lacks the per-thread MAP_JIT toggle
    /// (IJitMemory::threadWriteProtection()): for the toggling kind, page protection's, since its MAP_JIT
    /// pages would be writable and executable to every thread at once; every other kind, itself.
    platform::CodeMemoryKind withoutThreadToggle = platform::CodeMemoryKind::Unavailable;
};

/// Every CodeMemoryKind's sealing sequence (Decisions, "Code memory rows"), at its enumerator's index. A kind
/// that generates no code has no steps.
inline constexpr auto SealStepTable = std::to_array<SealStepRow>({
    { .kind = platform::CodeMemoryKind::ReserveWriteThenExecute,
      .steps = ReserveWriteThenExecuteSteps,
      .withoutThreadToggle = platform::CodeMemoryKind::ReserveWriteThenExecute },
    { .kind = platform::CodeMemoryKind::MapJitWithProtection,
      .steps = MapJitWithProtectionSteps,
      .withoutThreadToggle = platform::CodeMemoryKind::MapJitWithProtection },
    { .kind = platform::CodeMemoryKind::MapJitWithThreadToggle,
      .steps = MapJitWithThreadToggleSteps,
      .withoutThreadToggle = platform::CodeMemoryKind::MapJitWithProtection },
    { .kind = platform::CodeMemoryKind::Unavailable,
      .steps = {},
      .withoutThreadToggle = platform::CodeMemoryKind::Unavailable },
});

static_assert(meta::firstMisplacedRow<platform::LastCodeMemoryKind>(SealStepTable, &SealStepRow::kind)
                  == meta::NoMisplacedRow,
              "SealStepTable has one row per enumerator, at its index");

/// Whether @p step maps the pages (Reserve, MapJitReadWrite, MapJitReadWriteExecute).
/// @param step The step.
/// @return Whether it is a mapping step.
[[nodiscard]] constexpr bool isMappingStep(SealStep step) noexcept
{
    return step == SealStep::Reserve || step == SealStep::MapJitReadWrite
           || step == SealStep::MapJitReadWriteExecute;
}

/// Whether @p row is a sequence seal() can interpret without ever leaving a page writable and executable for
/// any thread: no steps for a kind without code; otherwise its steps go in SealStep's order, each at most
/// once, so that the pages are mapped, made writable, written, synchronized and made executable in that
/// order. It maps once, first, by its kind's mapping (CodeMemoryTable); it copies and synchronizes; reserved
/// pages are made writable before the copy and executable after the synchronization, which MAP_JIT pages
/// mapped writable and executable skip; only reserved pages are prepared for call targets; and a row that
/// toggles per thread opens exactly one write scope before the copy and closes it after (scopes cannot nest:
/// JitWriteScope).
/// @param row The row.
/// @return Whether it is well formed.
[[nodiscard]] constexpr bool isWellFormed(SealStepRow const& row) noexcept
{
    if (row.kind == platform::CodeMemoryKind::Unavailable)
        return row.steps.empty();
    auto const toggles = platform::togglesJitPerThread(row.kind);
    auto mapping = SealStep::Reserve;
    if (platform::mapsJit(row.kind))
        mapping = toggles ? SealStep::MapJitReadWriteExecute : SealStep::MapJitReadWrite;
    auto const has = [&row](SealStep step) {
        return std::ranges::find(row.steps, step) != row.steps.end();
    };
    auto const inOrder =
        std::ranges::adjacent_find(row.steps, [](SealStep step, SealStep next) { return next <= step; })
        == row.steps.end();
    return inOrder && !row.steps.empty() && row.steps.front() == mapping
           && std::ranges::count_if(row.steps, isMappingStep) == 1 && has(SealStep::Copy)
           && has(SealStep::SynchronizeInstructionCache)
           && has(SealStep::MakeWritable) == (mapping == SealStep::Reserve)
           && (!has(SealStep::PrepareCallTargets) || mapping == SealStep::Reserve)
           && has(SealStep::MakeExecutable) == !toggles && has(SealStep::OpenJitWrite) == toggles
           && has(SealStep::CloseJitWrite) == toggles;
}

static_assert(
    [] {
        for (auto const& row: SealStepTable)
            if (!isWellFormed(row))
                return false;
        return true;
    }(),
    "every SealStepTable row maps first, then makes writable, copies, synchronizes and makes executable, in "
    "that order, and toggles around the copy only where it must");
static_assert(std::ranges::all_of(SealStepTable,
                                  [](SealStepRow const& row) {
                                      return !platform::togglesJitPerThread(row.withoutThreadToggle)
                                             && platform::mapsJit(row.withoutThreadToggle)
                                                    == platform::mapsJit(row.kind);
                                  }),
              "without the toggle, every kind seals by page protection, mapping as it would have");

/// The row of @p kind.
/// @param kind The kind.
/// @return Its row of SealStepTable; @p kind must be an enumerator (checked).
[[nodiscard]] constexpr SealStepRow const& sealStepRow(platform::CodeMemoryKind kind) noexcept
{
    Require(std::to_underlying(kind) < SealStepTable.size());
    return SealStepTable[std::to_underlying(kind)];
}

/// The kind a code memory of @p kind seals as, where the system's per-thread MAP_JIT toggle is
/// @p threadToggle. A toggle the system lacks (a macOS virtual machine) is no protection at all: the pages
/// would be writable and executable to every thread, so page protection seals them instead
/// (SealStepRow::withoutThreadToggle).
/// @param kind The platform row's kind.
/// @param threadToggle IJitMemory::threadWriteProtection().
/// @return The kind whose steps sealing runs.
[[nodiscard]] constexpr platform::CodeMemoryKind sealingKind(platform::CodeMemoryKind kind,
                                                             platform::CapabilityState threadToggle) noexcept
{
    if (platform::togglesJitPerThread(kind) && threadToggle == platform::CapabilityState::Unsupported)
        return sealStepRow(kind).withoutThreadToggle;
    return kind;
}

/// What sealing does when the final protection is refused as unsupported.
enum class BranchTargetFallback : uint8_t
{
    None,             ///< Nothing: the refusal is ProtectRefused.
    RetryReadExecute, ///< PROT_BTI refused (EINVAL): protect ReadExecute once more, the pads Unenforced.
};

/// The last BranchTargetFallback enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastBranchTargetFallback = BranchTargetFallback::RetryReadExecute;

/// The final protection of sealed code, for one (platform's branch-target protection, the code's landing
/// pads, the processor's BTI): one row of FinalProtectionTable.
struct FinalProtectionRow
{
    /// The platform row's branch-target protection.
    platform::BranchTargetProtectionKind kind = platform::BranchTargetProtectionKind::None;
    BranchTargetEnforcement request = BranchTargetEnforcement::None; ///< The code's landing pads.
    /// Whether the processor (and the kernel) offer BTI (IHardwareCapabilities).
    platform::CapabilityState capability = platform::CapabilityState::Unsupported;
    platform::Protection protection = platform::Protection::ReadExecute; ///< What the pages are sealed as.
    BranchTargetState state = BranchTargetState::NotRequested;           ///< What the sealed code reports.
    BranchTargetFallback fallback = BranchTargetFallback::None;          ///< On BranchTargetsUnsupported.
};

/// The index of a FinalProtectionTable row: kinds, then requests, then capabilities, in enumerator order.
/// @param kind The platform's branch-target protection.
/// @param request The code's landing pads.
/// @param capability The processor's BTI.
/// @return The row's index.
[[nodiscard]] constexpr std::size_t finalProtectionIndex(platform::BranchTargetProtectionKind kind,
                                                         BranchTargetEnforcement request,
                                                         platform::CapabilityState capability) noexcept
{
    constexpr auto Requests = std::size_t { std::to_underlying(LastBranchTargetEnforcement) } + 1;
    constexpr auto Capabilities =
        std::size_t { std::to_underlying(platform::CapabilityState::Supported) } + 1;
    return (((std::size_t { std::to_underlying(kind) } * Requests) + std::to_underlying(request))
            * Capabilities)
           + std::to_underlying(capability);
}

/// Every (branch-target protection, landing pads, BTI), at finalProtectionIndex() (Decisions, "PROT_BTI
/// rows"): PROT_BTI only where the code has pads, the platform has PROT_BTI and the processor BTI; then a
/// kernel that refuses it still seals, ReadExecute and Unenforced. Pads asked for anywhere else are
/// Unenforced; code without pads is NotRequested.
inline constexpr auto FinalProtectionTable = std::to_array<FinalProtectionRow>({
    { .kind = platform::BranchTargetProtectionKind::None,
      .request = BranchTargetEnforcement::None,
      .capability = platform::CapabilityState::Unsupported },
    { .kind = platform::BranchTargetProtectionKind::None,
      .request = BranchTargetEnforcement::None,
      .capability = platform::CapabilityState::Supported },
    { .kind = platform::BranchTargetProtectionKind::None,
      .request = BranchTargetEnforcement::ArmBti,
      .capability = platform::CapabilityState::Unsupported,
      .state = BranchTargetState::Unenforced },
    { .kind = platform::BranchTargetProtectionKind::None,
      .request = BranchTargetEnforcement::ArmBti,
      .capability = platform::CapabilityState::Supported,
      .state = BranchTargetState::Unenforced },
    { .kind = platform::BranchTargetProtectionKind::LinuxProtBti,
      .request = BranchTargetEnforcement::None,
      .capability = platform::CapabilityState::Unsupported },
    { .kind = platform::BranchTargetProtectionKind::LinuxProtBti,
      .request = BranchTargetEnforcement::None,
      .capability = platform::CapabilityState::Supported },
    { .kind = platform::BranchTargetProtectionKind::LinuxProtBti,
      .request = BranchTargetEnforcement::ArmBti,
      .capability = platform::CapabilityState::Unsupported,
      .state = BranchTargetState::Unenforced },
    { .kind = platform::BranchTargetProtectionKind::LinuxProtBti,
      .request = BranchTargetEnforcement::ArmBti,
      .capability = platform::CapabilityState::Supported,
      .protection = platform::Protection::ReadExecuteBranchTargets,
      .state = BranchTargetState::Enforced,
      .fallback = BranchTargetFallback::RetryReadExecute },
});

static_assert(FinalProtectionTable.size()
                  == finalProtectionIndex(platform::LastBranchTargetProtectionKind,
                                          LastBranchTargetEnforcement,
                                          platform::CapabilityState::Supported)
                         + 1,
              "FinalProtectionTable has one row per (kind, request, capability)");
static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, FinalProtectionTable.size()))
        {
            auto const& row = FinalProtectionTable[index];
            if (finalProtectionIndex(row.kind, row.request, row.capability) != index
                || platform::isWritableAndExecutable(row.protection))
                return false;
        }
        return true;
    }(),
    "every FinalProtectionTable row sits at its finalProtectionIndex(), and none is writable and executable");

/// The row of (@p kind, @p request, @p capability).
/// @return Its row of FinalProtectionTable; every argument must be an enumerator (checked).
[[nodiscard]] constexpr FinalProtectionRow const& finalProtectionRow(
    platform::BranchTargetProtectionKind kind,
    BranchTargetEnforcement request,
    platform::CapabilityState capability) noexcept
{
    auto const index = finalProtectionIndex(kind, request, capability);
    Require(index < FinalProtectionTable.size());
    return FinalProtectionTable[index];
}

/// Whether sealing marks call targets.
enum class CallTargetMarking : uint8_t
{
    Skipped, ///< No: every executable address is a valid call target, or none is checked.
    Marked,  ///< Yes: exactly SealRequest::callTargets (IControlFlowGuard::markCallTargets()).
};

/// What one ControlFlowGuardEnforcement does to sealing: one row of ControlFlowGuardSealTable.
struct ControlFlowGuardSealRow
{
    /// The process's enforcement.
    platform::ControlFlowGuardEnforcement enforcement = platform::ControlFlowGuardEnforcement::Off;
    /// What PrepareCallTargets commits the pages as before they are made writable; none to skip it.
    std::optional<platform::Protection> preparation {};
    /// Which addresses the final protection leaves valid call targets.
    platform::IndirectCallTargets callTargets = platform::IndirectCallTargets::Every;
    CallTargetMarking marking = CallTargetMarking::Skipped; ///< Whether MarkCallTargets runs.
};

/// Every ControlFlowGuardEnforcement, at its enumerator's index (Decisions, "Windows CFG"): under
/// enforcement the pages are first committed executable with every address an invalid call target
/// (PAGE_TARGETS_INVALID: SetProcessValidCallTargets marks only pages allocated executable), keep that
/// through the writable phase and the final protection (PAGE_TARGETS_NO_UPDATE), and then exactly the
/// trampoline is marked; Off uses neither the flags nor the marking (wine may reject them).
inline constexpr auto ControlFlowGuardSealTable = std::to_array<ControlFlowGuardSealRow>({
    { .enforcement = platform::ControlFlowGuardEnforcement::Off,
      .preparation = std::nullopt,
      .callTargets = platform::IndirectCallTargets::Every,
      .marking = CallTargetMarking::Skipped },
    { .enforcement = platform::ControlFlowGuardEnforcement::On,
      .preparation = platform::Protection::CommitReadExecuteNoCallTargets,
      .callTargets = platform::IndirectCallTargets::MarkedOnly,
      .marking = CallTargetMarking::Marked },
});

static_assert(meta::firstMisplacedRow<platform::LastControlFlowGuardEnforcement>(
                  ControlFlowGuardSealTable, &ControlFlowGuardSealRow::enforcement)
                  == meta::NoMisplacedRow,
              "ControlFlowGuardSealTable has one row per enumerator, at its index");
static_assert(
    std::ranges::all_of(ControlFlowGuardSealTable,
                        [](ControlFlowGuardSealRow const& row) {
                            return !row.preparation
                                   || (platform::protectionRow(*row.preparation).commitment
                                           == platform::Commitment::Commit
                                       && !platform::isWritableAndExecutable(*row.preparation)
                                       && platform::protectionRow(*row.preparation).callTargets
                                              == row.callTargets);
                        }),
    "a preparation commits the pages, never writable and executable, leaving the final protection's "
    "call targets valid");

/// The protection that allows what @p protection does, but leaves @p callTargets valid indirect-call targets:
/// the ProtectionTable row of equal access and landing pads with that column.
/// @param protection An executable protection.
/// @param callTargets The call targets it leaves valid.
/// @return The protection; there must be one (checked).
[[nodiscard]] platform::Protection withCallTargets(platform::Protection protection,
                                                   platform::IndirectCallTargets callTargets) noexcept;

/// The seams one platform code memory seals through; each must outlive it and every code it sealed.
struct CodeMemoryServices
{
    platform::IVirtualMemory& virtualMemory;           ///< Reserves and protects (every row's protect).
    platform::IJitMemory& jitMemory;                   ///< Maps MAP_JIT and toggles (the macOS rows).
    platform::IInstructionCache& instructionCache;     ///< Makes the copied code visible to fetch.
    platform::IHardwareCapabilities const& hardware;   ///< Whether BTI can be enforced.
    platform::IControlFlowGuard& controlFlowGuard;     ///< Whether call targets are checked, and marks them.
    platform::IUnwindRegistration& unwindRegistration; ///< Registers unwind tables.
};

/// The bytes code of @p bytes is sealed into: whole granules of @p granularity, at least one.
/// @param bytes The code's size.
/// @param granularity The allocation granularity, a power of two.
/// @return The mapping's size.
[[nodiscard]] constexpr uint64_t mappedBytesOf(uint64_t bytes, uint64_t granularity) noexcept
{
    auto const wanted = bytes == 0 ? uint64_t { 1 } : bytes;
    return (wanted + granularity - 1) & ~(granularity - 1);
}

/// The code memory of one platform row: seal() interprets the row's SealStepTable sequence over the
/// services, with the final protection from FinalProtectionTable and ControlFlowGuardSealTable. Any refusal
/// releases what was mapped and returns the error; MAP_JIT's toggle is restored on every path
/// (JitWriteScope). The sealed code owns its unwind registration and destroys it before unmapping. Stateless
/// beyond its configuration, so one serves every thread.
class PlatformCodeMemory final: public ICodeMemory
{
  public:
    /// The code memory of @p row over @p services.
    /// @param row The platform row; its codeMemory and branchTargets columns decide.
    /// @param services The seams; must outlive the code memory and every code it seals.
    /// @return It; or Unavailable for a row that generates no code (CodeMemoryKind::Unavailable).
    [[nodiscard]] static std::expected<std::unique_ptr<PlatformCodeMemory>, CodeMemoryError> create(
        platform::PlatformRow const& row, CodeMemoryServices services);

    /// @copydoc ICodeMemory::seal
    /// Preconditions (checked): every call target is a multiple of CallTargetAlignment and within the code;
    /// the unwind table lies within the code.
    [[nodiscard]] std::expected<std::unique_ptr<ISealedCode>, CodeMemoryError> seal(
        SealRequest const& request) override;

  private:
    PlatformCodeMemory(platform::CodeMemoryKind kind,
                       platform::BranchTargetProtectionKind branchTargets,
                       CodeMemoryServices services) noexcept;

    platform::CodeMemoryKind _kind;                      ///< Its sealing sequence.
    platform::BranchTargetProtectionKind _branchTargets; ///< How it may enforce landing pads.
    CodeMemoryServices _services;                        ///< What it seals through.
};

/// This system's code memory: PlatformCodeMemory of ThisPlatform over the system's seams (MAP_JIT memory,
/// instruction cache, hardware capabilities, control-flow guard and unwind registration), which it owns, and
/// which every code it seals keeps alive. Built once per engine, before any lock-down: the instruction cache
/// registers membarrier's SYNC_CORE here on Linux arm64.
/// @param virtualMemory The virtual memory it reserves and protects in.
/// @return It; or Unavailable where this platform generates no code, or InstructionCacheSyncRefused when the
///         instruction cache could not be built.
[[nodiscard]] std::expected<std::shared_ptr<ICodeMemory>, CodeMemoryError> makeSystemCodeMemory(
    std::shared_ptr<platform::IVirtualMemory> virtualMemory);

/// The code memory of @p row over this system's seams, as makeSystemCodeMemory() builds ThisPlatform's: for a
/// test on a host whose own row maps no code (an architecture without a backend), which still seals the code
/// it compiles for another one, and never runs it (execution/testing/SystemCodeMemory.hpp).
/// @param row The platform row whose sealing it follows.
/// @param virtualMemory The virtual memory it reserves and protects in.
/// @return It; or Unavailable where @p row maps no code, or InstructionCacheSyncRefused when the instruction
///         cache could not be built.
[[nodiscard]] std::expected<std::shared_ptr<ICodeMemory>, CodeMemoryError> makeSystemCodeMemoryOf(
    platform::PlatformRow const& row, std::shared_ptr<platform::IVirtualMemory> virtualMemory);

} // namespace isoline::execution
