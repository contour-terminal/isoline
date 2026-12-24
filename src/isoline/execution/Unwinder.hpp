// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiled unwinder and the compiled exception roots (P5b D15, D16): what the runtime reads of compiled
// frames through their site tables, never through C++ exceptions or a per-call check. Both walk the innermost
// invocation's Wasm frames (FrameWalker) and look each frame's return address up in its code's
// ExceptionSites.
//
// unwind() counts an exception's items as the fast interpreter does (runtime::UnwindItems: every label, every
// clause tried and every frame left, polling at PollSite::Unwind), matches each frame's clauses through the
// frame's own instance (its context slot's InstanceContext::tags), never the thrower's, and releases the
// depth and stack charge of every Wasm frame it leaves. A Discarded site's frame (D7) is a native frame only:
// it is popped, and nothing of it counts, releases or catches. Where a clause catches, it hands the clause's
// landing pad the payload and the exnref through the host-call scratch before generated code resumes there.
// A frame of code compiled without exception handling has no site table: it is left as a frame without
// handlers, only its frame item counted, and it holds no root (D15, frames without sites).
//
// CompiledRoots is the root source (garbagecollection::IRootSource) of one invocation of compiled code: each
// of its frames' stack map, the root cells of every exnref in the reference's root set (dead ones included),
// each a one-word RefWord at a frame-pointer-relative spill slot, and the count of the rest. It walks from
// the exit frame the invocation parked while it waits in a host call that may yield (runtime::ParkedExit), on
// any stack, under nested invocations or not; from the execution state's only while it runs (P12 D6, #238).

#include <expected>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::execution
{

/// The site of @p code at the return offset @p returnOffset, by a binary search of its ExceptionSites.
/// Precondition (checked): there is one: every call a walk stops at is a site of its code.
/// @param code The code.
/// @param returnOffset The offset into it of a walked frame's return address.
/// @return The site.
[[nodiscard]] compiler::ExceptionSite const& exceptionSiteAt(compiler::CompiledCode const& code,
                                                             uint32_t returnOffset) noexcept;

/// The site @p frame is stopped at: the one of its return address (exceptionSiteAt()); none where its code
/// was compiled without exception handling, which records no site
/// (compiler::translation::exceptionSitesFor()).
/// @param frame A walked frame.
/// @return Its site; null for code without site tables.
[[nodiscard]] compiler::ExceptionSite const* exceptionSiteOf(WalkedFrame const& frame) noexcept;

/// Unwinds @p exception through the innermost invocation's compiled frames, from the exit frame @p state
/// records, until a clause catches it or the walk reaches the invocation's entry adapter. Where a clause
/// catches it, its landing pad's values are in @p state's host-call scratch when this returns: the payload,
/// one value per cell, where the clause catches by tag, then the exnref where it hands it (catch_ref,
/// catch_all_ref). A frame whose code has no site table (exceptionSiteOf()) is left as a frame without
/// handlers whose labels are not known: only its frame item is counted.
///
/// Precondition (checked): the store's budget is Settled (a stub that Settles called it).
/// @param store The store; every frame left gives its stack charge back to it (Store::releaseFrame()).
/// @param gate The store's poll gate, which the Unwind polls go through.
/// @param state The execution state: its exit frame starts the walk, its call depth gains a call for every
///        Wasm frame left, and its host-call scratch receives the caught values.
/// @param index Every module's code the executor runs.
/// @param exception The exception, live.
/// @return Where generated code resumes: the catching frame, its clause's landing pad and the frames left;
///         or the Abrupt the invocation ends with: Thrown when no frame catches it, or the trap of an Unwind
///         poll (Interrupted, StepLimitExceeded, or one an observer caused).
[[nodiscard]] std::expected<compiler::ResumeTarget, runtime::Abrupt> unwind(
    runtime::Store& store,
    runtime::PollGate& gate,
    compiler::ExecutionState& state,
    CompiledCodeIndex const& index,
    runtime::ExnAddr exception) noexcept;

/// The roots of one invocation of compiled code, registered with the store for its run
/// (garbagecollection::RootSourceRegistration): its exnrefs and, in a compile with garbage collection, its
/// objects and externrefs (P20b), every Wasm frame of the invocation from its exit frame to its entry
/// adapter, each at its site's stack map. The exit frame is the one the invocation parked, while it waits in
/// a host call that may yield (runtime::ParkedExit): whatever ran since, nested on its stack or on another
/// stack, left its own in the execution state. Otherwise it is the execution state's, the invocation then the
/// one running. No frame of another invocation is read: the walk ends at the invocation's own adapter.
class CompiledRoots final: public garbagecollection::IRootSource
{
  public:
    /// The roots of the invocation running on @p state, the innermost of those in progress on @p stack.
    /// @param index Every module's code the executor runs; must outlive the roots.
    /// @param state The execution state; must outlive the roots.
    /// @param stack What the executor keeps of the invocation's stack; must outlive the roots. Its entries,
    ///              this invocation included, are now this invocation's depth on the stack, by which it finds
    ///              the exit frame it parked (runtime::NativeStackState::parked), and which they must still
    ///              be whenever the roots are appended with none parked: other stacks' invocations, which
    ///              begin and end out of LIFO order with it, are not counted.
    CompiledRoots(CompiledCodeIndex const& index,
                  compiler::ExecutionState const& state,
                  runtime::NativeStackState const& stack) noexcept;

    /// The roots of the invocation at @p depth of @p stack, made before it runs (TypedLane).
    /// @param index As above.
    /// @param state As above.
    /// @param stack As above.
    /// @param depth The stack's entries while it runs.
    /// Inline, as every typed call back makes one (execution::ReentryEntry): four stores.
    CompiledRoots(CompiledCodeIndex const& index,
                  compiler::ExecutionState const& state,
                  runtime::NativeStackState const& stack,
                  uint32_t depth) noexcept:
        _index { &index }, _state { &state }, _stack { &stack }, _depth { depth }
    {
    }

    /// Visits every root cell of every frame in place, each a one-word RefWord at its frame-pointer-relative
    /// spill slot (garbagecollection::RootEncoding::ReferenceWord), and counts every frame's opaque items
    /// unread (RootVisitor::visitOpaque()). Invariant: with no exit frame parked, the invocation is the
    /// innermost on its stack, as a collection always finds a running one.
    /// @param visitor Receives them.
    /// @return Stop once a visit answered Stop.
    [[nodiscard]] garbagecollection::RootWalk visitRoots(garbagecollection::RootVisitor& visitor) override;

  private:
    CompiledCodeIndex const* _index;
    compiler::ExecutionState const* _state;
    runtime::NativeStackState const* _stack; ///< Its stack's entries and parked exits, read at every append.
    uint32_t _depth;                         ///< This invocation's: the stack's entries when it was made.
};

} // namespace isoline::execution
