// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::dwarf
{

/// What the reader refuses to go beyond, so that no input makes it run or grow without bound. What passes a
/// limit gives LimitReached, entries nested too deeply give TooDeep.
struct Limits
{
    /// Entries nested in one another, the outermost included.
    uint16_t entryDepth = 512;
    /// Attributes of one abbreviation. An attribute may take no byte in its entry, so without this bound
    /// entries of one byte could each cost a walk over a whole section.
    uint16_t entryAttributes = 256;
    /// Units of .debug_info: each takes memory from the start.
    uint32_t units = 1U << 18U;
    /// Bytes of one string.
    uint32_t stringLength = 64U << 10U;
    /// Bytes of the path of a source file, and of each name it is made of.
    uint32_t pathLength = 4096;
    /// Files of one line table, and directories of one.
    uint32_t lineFiles = 1U << 16U;
    /// Ranges kept for one entry, and for all of an AddressIndex, whose rows take 24 bytes each: at most two
    /// for a range. In the index ranges of one unit that nearly touch are one.
    uint32_t addressRanges = 1U << 20U;
    /// Ranges read for these, with those that a linker dropped and the end of each list: many units may name
    /// one long list.
    uint32_t addressRangesRead = 1U << 24U;
    /// Operators one expression may execute.
    uint32_t expressionSteps = 4096;
    /// Values on the stack of an expression.
    uint32_t expressionStack = 256;
    /// References followed from one entry to the next. The reader follows none by itself: this is for callers
    /// who do, by Attribute::asReference() again and again.
    uint32_t referenceChain = 32;
    /// Bytes of one section. Offsets are kept in 32 bits, as Wasm and the 32-bit DWARF format write them.
    uint32_t sectionSize = 0xffff'ffff;
};

} // namespace isoline::dwarf
