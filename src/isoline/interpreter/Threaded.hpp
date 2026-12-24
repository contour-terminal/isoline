// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstdint>

#include <isoline/interpreter/DispatchAvailability.hpp>

// The threaded dispatch's spelling of labels as values, a GNU extension: a jump to a label's address, and the
// mark that keeps every label its own. A label's address is spelled where it is taken, `__extension__
// &&label`, as no macro can take a label for an argument; the dispatch function's attributes are CMake's
// (ISOLINE_INTERPRETER_THREADED_FUNCTION, DispatchAvailability.hpp). Included by ThreadedDispatch.cpp and
// ThreadedDebugDispatch.cpp, which CMake compiles where the threaded probe passed, and by ThreadedProbe.cpp,
// the file the probe compiles, so that the probe decides with this very spelling. A header word is a Word, a
// uint64_t (Code.hpp; ThreadedDispatch.cpp checks it), which this header does not include, so that the probe
// compiles it nearly alone.
//
// `__extension__` marks each label address and indirect jump as intended, so that -Wpedantic still reports
// every other extension in the files that include this one.

namespace isoline::interpreter
{

/// What every header word of threaded production code adds to its label's offset from the dispatch's base
/// label: the offsets are small, of either sign, so biased by half the word's range none is an OperationId,
/// which Switch's header words are (operationOfHeader()).
inline constexpr auto ThreadedHeaderBias = uint64_t { 1 } << 63;

/// What every header word of threaded debug code adds to its label's offset, in place of ThreadedHeaderBias:
/// so far from it that no debug header word equals a production one, though both functions' offsets are
/// alike.
inline constexpr auto ThreadedDebugHeaderBias = (uint64_t { 1 } << 63) | (uint64_t { 1 } << 62);

/// The address of a label, as a word.
/// @param address The label's address, as `&&label` gives it.
/// @return It as an unsigned word.
[[nodiscard]] inline uint64_t labelWord(void const* address) noexcept
{
    return uint64_t { std::bit_cast<uintptr_t>(address) };
}

/// The header word of the label at @p label in a dispatch whose base label is at @p base: the label's offset
/// from it, plus @p bias. Position-independent: the same in every process.
/// @param label The label's address.
/// @param base The base label's address.
/// @param bias The dispatch's bias (ThreadedHeaderBias, ThreadedDebugHeaderBias).
/// @return Its header word.
[[nodiscard]] inline uint64_t threadedHeaderWord(void const* label, void const* base, uint64_t bias) noexcept
{
    return labelWord(label) - labelWord(base) + bias;
}

/// The address a threaded jump goes to: the base label's address less the bias, @p origin, plus a header
/// word.
/// @param origin The base label's address less the bias (threadedOrigin()).
/// @param header The header word of the operation to run.
/// @return The address of its label.
[[nodiscard]] inline void* threadedTarget(uint64_t origin, uint64_t header) noexcept
{
    return std::bit_cast<void*>(static_cast<uintptr_t>(origin + header));
}

/// What threadedTarget() adds a header word to: the base label's address less the bias.
/// @param base The base label's address.
/// @param bias The dispatch's bias (ThreadedHeaderBias, ThreadedDebugHeaderBias).
/// @return The origin.
[[nodiscard]] inline uint64_t threadedOrigin(void const* base, uint64_t bias) noexcept
{
    return labelWord(base) - bias;
}

/// @p origin (threadedOrigin()) as a value the compiler cannot see through, so that every jump adds a header
/// word to the one register that holds it. On x86-64 alone: no add there takes a 64-bit immediate, so Clang,
/// seeing the origin as the base label less the bias, re-associates it per jump into a second add of the bias
/// from a register of its own or, short of one, a movabs of it besides, in every operation. P20's GC labels
/// tipped it into the movabs, +1.5 to +7.8 % on the threaded dispatch's non-GC guests (Clang 22,
/// scripts/benchmark.py's flags); opaque, one add. AArch64 holds the origin in a register as it is, where the
/// same barrier costs Apple Clang moves at the loop back-edge (micro-loop +0.7 %).
/// @param origin The origin.
/// @return The same origin.
[[nodiscard]] inline uint64_t opaqueOrigin(uint64_t origin) noexcept
{
#ifdef __x86_64__
    __asm__("" : "+r"(origin));
#endif
    return origin;
}

} // namespace isoline::interpreter

/// Jumps to the label whose header word @p header is, in a dispatch of origin @p origin (threadedOrigin()),
/// through @p target, a `void*` the dispatch declares once: no temporary per jump, which an unoptimized or
/// sanitized build would give a stack slot of its own, one per operation.
#define ISOLINE_INTERPRETER_THREADED_JUMP(target, origin, header)              \
    __extension__({                                                            \
        (target) = ::isoline::interpreter::threadedTarget((origin), (header)); \
        goto*(target);                                                         \
    })

/// Makes @p pc, the next operation's, a value in a register at this point: the next header is read through
/// it, after the operation advanced it. Without it GCC keeps the operation's own pc in a second register to
/// read the header at an offset from it, a move more in every operation (shootout-keccak: one in 12).
#define ISOLINE_INTERPRETER_THREADED_PIN(pc) __asm__("" : "+r"(pc))

/// Marks the label of the operation whose OperationId is @p id with an empty assembly statement of that
/// operand: no instruction, but a difference between any two labels' code, so that the compiler merges no two
/// operations whose bodies compile alike (I32Load and F32Load, say) into one label, and every operation's
/// header word names it alone (operationOfHeader()).
#define ISOLINE_INTERPRETER_THREADED_MARK(id) __asm__ __volatile__("" : : "i"(id))
