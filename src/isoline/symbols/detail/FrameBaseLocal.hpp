// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/binary/Module.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>

namespace isoline::symbols::detail
{

/// Whether the local that has a function's frame base (DW_AT_frame_base) still has it where the function
/// stands.
///
/// LLVM keeps the address of the stack frame in a local that the prologue writes, and gives that local to
/// other values once no code that follows needs the address: in a branch that ends in a call that never
/// returns, or all the way to the end of a function that never does. The debug information goes on to count
/// the variables from it.
///
/// LocalStates takes every write before the place for one that may have run, which would hide the stack
/// variables behind each such branch. This follows the function's branches instead: a write counts where some
/// way leads from it to the place. The prologue's own writes do not count: those of the stack pointer, less
/// the frame's size, aligned and copied, or else the first one before any branch or call. The stack pointer
/// is a global, or the result of the call that the function begins with. Without optimisation a prologue may
/// write the local more than once; it has the address behind the last. Where there is none, the local is
/// taken to have the address from the beginning, as an argument has.
/// @param function The function, with its instructions' places.
/// @param codeSectionOffset Where the code section's contents begin in the module.
/// @param local The local.
/// @param pc The address of the instruction the function stands at, which has not run, as DWARF counts.
/// @return Unchanged, or MaybeOverwritten: also before the prologue's last write has run, and for a function
/// whose
///         loops are too entangled to tell.
[[nodiscard]] LocalState frameBaseLocalAt(binary::Function const& function,
                                          uint32_t codeSectionOffset,
                                          uint32_t local,
                                          uint64_t pc);

} // namespace isoline::symbols::detail
