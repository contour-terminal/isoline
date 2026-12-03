// SPDX-License-Identifier: Apache-2.0
#pragma once

// Hand-encoded arm64 code whose frames an unwinder must walk, with the frame descriptions and unwind records
// a prologue emitter would give it (compiler/FrameDescription.hpp): the oracle's subject for the Windows
// arm64 unwind table (UnwindExecuted_test) and for PAC-signed frame records on every arm64 host, until P6's
// arm64 encoder feeds the same tests. Four functions, sealed together:
//
//   outer(context, capture, probe): saves x19–x28 and d8–d15 in its frame, sets each to its outer sentinel
//     (outerSentinelOf()), calls probe(context, capture), restores and returns.
//   probe(context, capture): [paciasp or pacibsp;] stp x29, x30, [sp, #-48]!; mov x29, sp;
//     stp x19, x20, [sp, #16]; stp d8, d9, [sp, #32]; [mov x15, #allocation / 16; bl stackProbe;]
//     sub sp, sp, #allocation; sets x19, x20, d8, d9 to its probe sentinels (probeSentinelOf()), calls
//     capture(x29), and undoes it all [with autiasp or autibsp] before ret.
//   stackProbe: touches each page of a frame of a page or more, top down (a leaf, as Windows' __chkstk).
//   strip(address): the address with its pointer authentication code removed, by xpaclri (a leaf).
//
// So an unwinder that walks from capture through probe into outer recovers outer's sentinels in every
// callee-saved register, outer's stack pointer, and the return address into outer: unsigned, though a
// signed probe's frame record holds it signed. Test support, linked into no shipped binary.

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>

namespace isoline::execution::testing
{

/// One shape of the probe: how much it allocates below its saves, and whether it signs its return address.
struct UnwindProbeRow
{
    std::string_view name;   ///< The row's name, for a test's output.
    uint32_t allocation = 0; ///< Its `sub sp, sp, #allocation` (a multiple of 16).
    compiler::ReturnAddressSigning signing = compiler::ReturnAddressSigning::None; ///< Its key, if any.
};

/// Every probe shape: an allocation per alloc_s, alloc_m and alloc_l form (alloc_l's past a page, so it
/// probes the stack), and a frame signed with each key (key B is the Windows row's).
inline constexpr auto UnwindProbeRows = std::to_array<UnwindProbeRow>({
    { .name = "alloc_s", .allocation = 32, .signing = compiler::ReturnAddressSigning::None },
    { .name = "alloc_m", .allocation = 1024, .signing = compiler::ReturnAddressSigning::None },
    { .name = "alloc_l", .allocation = 0x10000, .signing = compiler::ReturnAddressSigning::None },
    { .name = "signed-a", .allocation = 32, .signing = compiler::ReturnAddressSigning::KeyASpModifier },
    { .name = "signed-b", .allocation = 32, .signing = compiler::ReturnAddressSigning::KeyBSpModifier },
});

/// The page a stack probe touches each of: Windows' guard page, the smallest page of every arm64 host.
inline constexpr auto StackProbePageBytes = uint32_t { 4096 };

/// Whether a frame allocating @p allocation below its saves probes the stack first: a page or more.
[[nodiscard]] constexpr bool probesTheStack(uint32_t allocation) noexcept
{
    return allocation >= StackProbePageBytes;
}

/// The bytes probe's `stp x29, x30, [sp, #-ProbeSaveBytes]!` reserves for its frame record and saves.
inline constexpr auto ProbeSaveBytes = uint32_t { 48 };

/// outer's code, probe's, stackProbe's and strip's, then their Windows arm64 unwind table; with their frames
/// and records.
struct UnwindProbeCode
{
    std::vector<std::byte> code;                    ///< The instructions, then the unwind table.
    std::vector<compiler::FrameDescription> frames; ///< outer's, probe's, stackProbe's and strip's frames.
    std::vector<compiler::UnwindRecord> records;    ///< Their records, outer's first, in prologue order.
    uint32_t outerOffset = 0;                       ///< Where outer starts (a call target).
    uint32_t probeOffset = 0;                       ///< Where probe starts.
    uint32_t stackProbeOffset = 0;                  ///< Where stackProbe starts.
    uint32_t stripOffset = 0;                       ///< Where strip starts (a call target).
    uint32_t outerReturnOffset = 0;                 ///< The return address of outer's call of probe.
    uint32_t probeReturnOffset = 0;                 ///< The return address of probe's call of capture.
    uint32_t stackProbeCallReturnOffset = 0;        ///< The return address of probe's bl stackProbe; 0: none.
    uint32_t stackProbeReturnOffset = 0;            ///< Where stackProbe's ret is.
    uint32_t unwindTableOffset = 0;                 ///< Where the unwind table starts.
};

/// The code of @p row.
[[nodiscard]] UnwindProbeCode unwindProbeCodeOf(UnwindProbeRow const& row);

/// Windows' arm64 breakpoint, `brk #0xf000` (what __debugbreak emits): EXCEPTION_BREAKPOINT at its address.
inline constexpr auto Arm64Breakpoint = uint32_t { 0xd43e'0000 };

/// @p code with stackProbe's ret replaced by Arm64Breakpoint: a test's stop inside stackProbe, after every
/// page is touched, whose handler resumes at lr as the ret would have.
[[nodiscard]] UnwindProbeCode breakingInStackProbe(UnwindProbeCode code);

/// The register files the sentinels name: x19–x28 and d8–d15, the ones AAPCS64 preserves.
enum class ProbeRegisterFile : uint8_t
{
    General, ///< x<n>.
    Float,   ///< d<n>.
};

/// What outer sets @p file's register @p number to before it calls probe.
[[nodiscard]] constexpr uint64_t outerSentinelOf(ProbeRegisterFile file, uint32_t number) noexcept
{
    return 0x5eed'0000'0000'0000ULL | (file == ProbeRegisterFile::Float ? 0xd000U : 0xa000U) | number;
}

/// What probe sets @p file's register @p number to before it calls capture.
[[nodiscard]] constexpr uint64_t probeSentinelOf(ProbeRegisterFile file, uint32_t number) noexcept
{
    return 0x5eed'0000'0000'0000ULL | (file == ProbeRegisterFile::Float ? 0xe000U : 0xb000U) | number;
}

/// outer's signature: outer(context, capture, probe).
using UnwindProbeOuter = void (*)(void* context, void (*capture)(void* framePointer), void const* probe);

/// strip's signature: strip(address).
using UnwindProbeStrip = uint64_t (*)(uint64_t address);

/// UnwindProbeCode sealed through the system's code memory, its unwind table registered.
class SealedUnwindProbe
{
  public:
    /// Seals @p code (Require: the seal succeeds).
    explicit SealedUnwindProbe(UnwindProbeCode code);

    /// Calls outer, which calls probe, which calls @p capture with its frame pointer.
    /// @param context What outer and probe pass through untouched in x0 (capture gets probe's x29 instead).
    void run(void (*capture)(void* framePointer), void* context = nullptr) const;

    /// The code it sealed.
    [[nodiscard]] UnwindProbeCode const& code() const noexcept { return _code; }

    /// The address of @p offset in the sealed code.
    [[nodiscard]] uint64_t addressOf(uint32_t offset) const noexcept;

    /// @p address with its pointer authentication code removed, by the sealed strip's `xpaclri` (a NOP
    /// where the CPU has no PAC): what a frame-record walker reads a saved, possibly signed, return address
    /// as. The same instruction under every compiler, MSVC's included, which has no arm64 inline assembly.
    [[nodiscard]] uint64_t strippedReturnAddress(uint64_t address) const;

  private:
    UnwindProbeCode _code;                ///< The code and its descriptions.
    std::unique_ptr<ISealedCode> _sealed; ///< Its sealed copy.
};

} // namespace isoline::execution::testing
