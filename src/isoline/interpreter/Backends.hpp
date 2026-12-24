// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <span>

#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Context.hpp>

// The entry points of the dispatch backends, which the executor and lowering reach them through. Internal
// to the interpreter.

namespace isoline::interpreter
{

/// Runs Switch code from @p entry until it returns or traps: a loop over a switch on each operation's
/// OperationId (SwitchDispatch.cpp).
/// @param entry The registers: pc at the function's first operation.
/// @return How it stopped.
[[nodiscard]] Exit runSwitch(State const& entry) noexcept;

/// Runs Switch debug code (runtime::DebugCode::Emitted) from @p entry until it returns or traps:
/// runSwitch()'s loop with the debug stop's case (SwitchDebugDispatch.cpp).
/// @param entry The registers: pc at the function's first operation.
/// @return How it stopped.
[[nodiscard]] Exit runSwitchDebug(State const& entry) noexcept;

/// Runs operation @p Id at State::pc, one whose family the switch and threaded dispatches place out of line
/// (SwitchPlacement::OutOfLine): a function of its own per operation, defined in a translation unit of its
/// own (SwitchDispatchCold.cpp, which instantiates it for every operation), so that its body adds nothing to
/// the loops' frames or code, and its call saves only the registers its own body needs, where one switch over
/// every such operation saved every register its largest one did (a memory.copy: 30 instructions a call).
/// Precondition: @p Id is one of those, and the one at State::pc.
/// @param state The registers, left after it: a copy of the loop's (runStep()), so that the loop's never have
///        their address taken.
/// @return Whether to go on.
template <OperationId Id>
[[nodiscard]] Flow runOutOfLine(State& state) noexcept;

/// Runs Threaded code from @p state until it returns or traps: one function, in which each operation's body
/// ends in a jump to the next one's label, at its header word's offset from the function's base label
/// (ThreadedDispatch.cpp).
/// Precondition: Threaded is available.
/// @param state The registers: pc at the function's first operation.
/// @return How it stopped.
[[nodiscard]] Exit runThreaded(State const& state) noexcept;

/// Runs Threaded debug code (runtime::DebugCode::Emitted) from @p state until it returns or traps: through a
/// function of its own, with the debug stop's label (ThreadedDebugDispatch.cpp).
/// Precondition: Threaded is available.
/// @param state The registers: pc at the function's first operation.
/// @return How it stopped.
[[nodiscard]] Exit runThreadedDebug(State const& state) noexcept;

/// The header words of Threaded code, as the threaded dispatch publishes them: by OperationId; 0, which is no
/// header word, for an operation the function has no label for (the debug stop, in the production one).
using ThreadedHeaderWords = std::array<Word, OperationCount>;

/// What the threaded dispatch publishes, once: its header words, and the address of the base label they are
/// offsets from, which every run checks its own base label against.
struct ThreadedPublication
{
    ThreadedHeaderWords words {}; ///< Every operation's header word, by OperationId, or 0.
    void const* base = nullptr;   ///< The base label of the copy of the function that published them.
};

/// The threaded dispatch's one function of production code, which runThreaded() and threadedHeaderWords()
/// enter: runs Threaded code from @p entry; or, where @p publish is not null, writes every operation's header
/// word and its base label's address into it and runs nothing, so that the offsets code holds are those of
/// the labels this function jumps to.
///
/// Of external linkage, never inlined, nor (GCC) cloned (ISOLINE_INTERPRETER_THREADED_FUNCTION), so that one
/// copy of it exists: a copy's labels may lie at other offsets from its base label than the original's (GCC's
/// manual, "Labels as Values"). Each run checks that it is that copy, by its base label's address against
/// @p publishedBase, once per call: a copy an optimizer made all the same (link-time optimization, say) ends
/// the process rather than jump by another copy's offsets. Precondition: Threaded is available
/// (ThreadedDispatch.cpp defines it).
/// @param entry The registers: pc at the function's first operation; ignored when publishing.
/// @param publish Where to publish the header words and the base label, or null to run.
/// @param publishedBase The base label the header words were published with; ignored when publishing.
/// @return How it stopped; Exit::Returned when it published.
[[nodiscard]] Exit threadedDispatch(State const& entry,
                                    ThreadedPublication* publish,
                                    void const* publishedBase) noexcept;

/// threadedDispatch() for debug code, the debug stop's label included: a function of its own, whose labels,
/// base label and publication are its own (ThreadedDebugDispatch.cpp defines it).
/// @param entry The registers: pc at the function's first operation; ignored when publishing.
/// @param publish Where to publish the header words and the base label, or null to run.
/// @param publishedBase The base label the header words were published with; ignored when publishing.
/// @return How it stopped; Exit::Returned when it published.
[[nodiscard]] Exit threadedDebugDispatch(State const& entry,
                                         ThreadedPublication* publish,
                                         void const* publishedBase) noexcept;

/// A function of the threaded dispatch: threadedDispatch() or threadedDebugDispatch().
using ThreadedFunction = Exit (*)(State const& entry,
                                  ThreadedPublication* publish,
                                  void const* publishedBase) noexcept;

/// Has @p dispatch publish its header words, and checks them: distinct, and none an OperationId.
/// Precondition: Threaded is available (ThreadedDispatch.cpp defines it).
/// @param dispatch The function.
/// @param scratch A word per operation it has a label for, which the words are sorted in: the caller's, in
///        static storage. A second array of every word would take the frame past 4 KiB (-Wframe-larger-than),
///        and the heap may refuse, which this noexcept first lowering under an embedder's allocation limit
///        cannot report (MemoryBounds.loadReportsHostMemoryExhaustion terminated under GCC 14, whose builds
///        lower for Threaded).
/// @return What it published.
[[nodiscard]] ThreadedPublication publishThreaded(ThreadedFunction dispatch,
                                                  std::span<Word> scratch) noexcept;

/// The base label the threaded dispatch published its header words with (ThreadedPublication::base); null
/// where Threaded is not available.
/// @return Its address.
[[nodiscard]] void const* threadedPublishedBase() noexcept;

/// The header words of Threaded production code, by OperationId: each operation's label's offset from the
/// threaded dispatch's base label, biased (ThreadedHeaderBias), every one of them distinct, and 0 for the
/// debug stop, which it has no label for; empty where Threaded is not available. The dispatch publishes them
/// itself, from a one-time call that runs no code.
/// @return The words, OperationCount of them or none.
[[nodiscard]] std::span<Word const> threadedHeaderWords() noexcept;

/// The header words of Threaded debug code, by OperationId, the debug stop's included, as
/// threadedHeaderWords() gives production code's: under a bias of their own (ThreadedDebugHeaderBias), so
/// that none equals one of those.
/// @return The words, OperationCount of them or none.
[[nodiscard]] std::span<Word const> threadedDebugHeaderWords() noexcept;

/// Runs TailCall code from @p state until it returns or traps: calls the first operation's handler, each
/// of which tail-calls the next one's (TailCallControl.cpp). Debug code runs through it too: the debug stop
/// is one more handler, which costs the others nothing. Precondition: TailCall is available.
/// @param state The registers: pc at the function's first operation.
/// @return How it stopped.
[[nodiscard]] Exit runTailCall(State const& state) noexcept;

/// The header words of TailCall code, by OperationId: each operation's handler's address, every one of
/// them distinct; empty where TailCall is not available.
/// @return The words, OperationCount of them or none.
[[nodiscard]] std::span<Word const> tailCallHeaderWords() noexcept;

} // namespace isoline::interpreter
