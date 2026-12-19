// SPDX-License-Identifier: Apache-2.0
#pragma once

// The system's own unwinder, driven from a test: a captured context walked frame by frame
// (RtlCaptureContext, RtlLookupFunctionEntry, RtlVirtualUnwind on Windows x64 and arm64), and a continuable
// exception dispatched through whatever frames lie between its raise and a frame-based handler
// (RaiseException,
// __try/__except). The oracle for generated code's unwind tables (UnwindExecuted_test). The platform's half
// is CMake-selected (cmake/IsolinePlatform.cmake: VirtualUnwindWindows.cpp beside VirtualUnwindWindowsX64.cpp
// or VirtualUnwindWindowsArm64.cpp, else VirtualUnwindNone.cpp). Tests only.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace isoline::platform::testing
{

/// Whether this platform's unwinder can be driven from a test.
enum class VirtualUnwinding : uint8_t
{
    Unsupported, ///< No: a platform that registers no unwind tables (POSIX), or one not yet covered.
    Supported,   ///< Yes (Windows x64 and arm64).
};

/// Whether the system found a function entry for a frame's instruction pointer.
enum class FunctionEntry : uint8_t
{
    Leaf,  ///< None: unwound as a leaf (the return address at rsp; arm64's in lr).
    Found, ///< One: unwound by its unwind information.
};

/// One frame's registers, as the unwinder recovered them for it.
struct UnwoundFrame
{
    uint64_t instructionPointer = 0; ///< Its rip (arm64: pc).
    uint64_t stackPointer = 0;       ///< Its rsp (arm64: sp).
    /// Its General registers, by hardware number: x64's 16; arm64's x0–x30 (x29 the frame pointer, x30 lr).
    std::array<uint64_t, 32> general {};
    /// Its vector registers, low quadword first: x64's 16 XMM; arm64's 32 V (d<n> the low quadword of v<n>).
    std::array<std::array<uint64_t, 2>, 32> floats {};
    FunctionEntry entry = FunctionEntry::Leaf; ///< How the frame below it was unwound into it.
};

/// One instruction boundary a single-stepped run stopped at: the registers there, the word at their rsp, and
/// the frame one step of the system's unwinder recovers from them.
struct SteppedBoundary
{
    UnwoundFrame at {};     ///< The registers at the boundary; entry: whether rip's function entry was found.
    uint64_t stackTop = 0;  ///< The word at rsp: a return address at a function's first instruction.
    UnwoundFrame caller {}; ///< One unwind step from them (RtlVirtualUnwind, or a leaf's).
};

/// Whose system the test runs on: the operating system's own, or wine's reimplementation of it.
enum class HostSystem : uint8_t
{
    Native, ///< The system's own (every platform but wine).
    Wine,   ///< Wine (ntdll exports wine_get_version), whose exception delivery is its own.
};

/// The trap flag (EFLAGS.TF): set, the processor stops after every instruction.
inline constexpr auto TrapFlag = uint64_t { 0x100 };

/// Whether this platform's unwinder can be driven.
[[nodiscard]] VirtualUnwinding virtualUnwinding() noexcept;

/// Whose system runs the test (probed once: ntdll's wine_get_version on Windows; Native elsewhere).
[[nodiscard]] HostSystem hostSystem() noexcept;

/// Runs @p body while a vectored handler records single steps: whatever @p body calls sets the trap flag
/// (a SentinelThunk stepping its call), and from then on every instruction boundary whose rip lies in
/// [@p begin, @p end) is recorded, with the unwind step from it, and stepping continues; the first boundary
/// outside the range ends it (generated code that calls out of the range is not followed), and so does the
/// @p maximum th one.
/// @return The boundaries, in the order they were reached; empty where Unsupported (@p body still runs).
[[nodiscard]] std::vector<SteppedBoundary> recordSteps(
    void (*body)(void*), void* context, uint64_t begin, uint64_t end, std::size_t maximum);

/// Captures the caller's context and unwinds it a frame at a time, until a frame's instruction pointer is
/// @p stopAt or @p maximumFrames frames were unwound.
/// @return Each frame unwound into, in order: the caller's caller first. Empty where Unsupported.
[[nodiscard]] std::vector<UnwoundFrame> unwindFromHere(uint64_t stopAt, std::size_t maximumFrames);

/// Runs @p body with @p context under a vectored handler that takes each arm64 breakpoint (`brk #0xf000`)
/// @p body reaches. At the first, it unwinds from the breakpoint's registers a frame at a time, until a
/// frame's instruction pointer is @p stopAt or @p maximumFrames frames were unwound; at each, it resumes at
/// lr, as the leaf's `ret` the breakpoint stands for would.
/// @return Each frame unwound into, the breakpoint's caller first. Empty where Unsupported or not arm64,
/// where
/// @p body does not run (no handler would take its breakpoint).
[[nodiscard]] std::vector<UnwoundFrame> unwindFromBreakpoint(void (*body)(void*),
                                                             void* context,
                                                             uint64_t stopAt,
                                                             std::size_t maximumFrames);

/// Runs @p body with @p context under a frame-based handler whose filter continues an exception of @p code
/// (EXCEPTION_CONTINUE_EXECUTION) and lets every other pass.
/// @return How often the filter took an exception of @p code; 0 where Unsupported (@p body still runs).
[[nodiscard]] uint32_t runUnderContinuingHandler(void (*body)(void*), void* context, uint32_t code);

/// Raises a continuable exception of @p code, which returns once a handler continues it; nothing where
/// Unsupported.
void raiseContinuable(uint32_t code);

} // namespace isoline::platform::testing
