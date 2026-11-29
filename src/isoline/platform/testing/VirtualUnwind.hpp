// SPDX-License-Identifier: Apache-2.0
#pragma once

// The system's own unwinder, driven from a test: a captured context walked frame by frame
// (RtlCaptureContext, RtlLookupFunctionEntry, RtlVirtualUnwind on Windows x64), and a continuable exception
// dispatched through whatever frames lie between its raise and a frame-based handler (RaiseException,
// __try/__except). The oracle for generated code's unwind tables (UnwindExecuted_test). The platform's half
// is CMake-selected (cmake/IsolinePlatform.cmake: VirtualUnwindWindowsX64.cpp, VirtualUnwindNone.cpp). Tests
// only.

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
    Supported,   ///< Yes (Windows x64).
};

/// Whether the system found a function entry for a frame's instruction pointer.
enum class FunctionEntry : uint8_t
{
    Leaf,  ///< None: unwound as a leaf (the return address at rsp).
    Found, ///< One: unwound by its unwind information.
};

/// One frame's registers, as the unwinder recovered them for it.
struct UnwoundFrame
{
    uint64_t instructionPointer = 0;                   ///< Its rip.
    uint64_t stackPointer = 0;                         ///< Its rsp.
    std::array<uint64_t, 16> general {};               ///< Its General registers, by hardware number.
    std::array<std::array<uint64_t, 2>, 16> floats {}; ///< Its XMM registers, low quadword first.
    FunctionEntry entry = FunctionEntry::Leaf;         ///< How the frame below it was unwound into it.
};

/// Whether this platform's unwinder can be driven.
[[nodiscard]] VirtualUnwinding virtualUnwinding() noexcept;

/// Captures the caller's context and unwinds it a frame at a time, until a frame's instruction pointer is
/// @p stopAt or @p maximumFrames frames were unwound.
/// @return Each frame unwound into, in order: the caller's caller first. Empty where Unsupported.
[[nodiscard]] std::vector<UnwoundFrame> unwindFromHere(uint64_t stopAt, std::size_t maximumFrames);

/// Runs @p body with @p context under a frame-based handler whose filter continues an exception of @p code
/// (EXCEPTION_CONTINUE_EXECUTION) and lets every other pass.
/// @return How often the filter took an exception of @p code; 0 where Unsupported (@p body still runs).
[[nodiscard]] uint32_t runUnderContinuingHandler(void (*body)(void*), void* context, uint32_t code);

/// Raises a continuable exception of @p code, which returns once a handler continues it; nothing where
/// Unsupported.
void raiseContinuable(uint32_t code);

} // namespace isoline::platform::testing
