// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>

namespace isoline::debug
{

/// An instruction of a module, as a debugger's client names it.
struct CodeLocation
{
    uint32_t function = 0; ///< The function's index, the imported functions first.
    uint32_t offset = 0;   ///< The module offset of the instruction's first byte.

    /// Equal when both are.
    bool operator==(CodeLocation const&) const = default;
};

/// The module offsets from begin up to, but not including, end.
struct OffsetRange
{
    uint32_t begin = 0; ///< The first offset in it.
    uint32_t end = 0;   ///< The first offset past it.

    /// Equal when both ends are.
    bool operator==(OffsetRange const&) const = default;
};

/// A breakpoint a debugger set. No other breakpoint of that debugger ever has its value, a cleared one's
/// included.
struct BreakpointId
{
    uint32_t value = 0; ///< Its number; 0 names no breakpoint.

    /// Equal when the numbers are.
    bool operator==(BreakpointId const&) const = default;
};

/// Why a breakpoint, or a question about a module's code, was refused.
enum class BreakpointErrorCode : uint8_t
{
    NoSuchFunction,    ///< The module has no function of that index.
    ImportedFunction,  ///< The function is an import, whose code is another module's or the host's.
    NoSuchInstruction, ///< The function has no instruction of that index (CodeMap::locationOf()).
    NotAStop,          ///< No instruction begins there, or it is dead code, which is never reached.
    NoDebugCode,       ///< The module's engine makes no debug code (api::EngineConfig::debugCode).
    NoSuchBreakpoint,  ///< The breakpoint is not set.
};

/// A refused breakpoint or question: why, and where a breakpoint could go instead.
struct BreakpointError
{
    BreakpointErrorCode code = BreakpointErrorCode::NoSuchFunction; ///< Why.

    /// For NotAStop, the function's next instruction that can be stopped at, if one follows.
    std::optional<CodeLocation> nextStop {};

    /// Equal when both are.
    bool operator==(BreakpointError const&) const = default;
};

} // namespace isoline::debug
