// SPDX-License-Identifier: Apache-2.0
#pragma once
// A core store's per-stack invocation state (P12 D6): the thread's own stack has one, each fiber has one, and
// the store reaches the running stack's through itself, never through thread-local storage (D7).

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>

#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::fiber
{
class FiberStack;
} // namespace isoline::fiber

namespace isoline::execution
{
class TypedLane;
class ReentryLane;
class ReentryEntry;
class LaneRootSlots;

/// Ends a stack's LaneRootSlots (ReentryLane.cpp): the execution layer's, whose layout this one never sees.
struct LaneRootSlotsDelete
{
    /// Ends @p slots, none of whose roots may still be registered.
    /// @param slots The slots.
    void operator()(LaneRootSlots* slots) const noexcept;
};
} // namespace isoline::execution

namespace isoline::runtime
{

class Store;

/// A stack's address range: lowest() to top() of a fiber stack Isoline placed.
struct StackRange
{
    std::uintptr_t lowest = 0; ///< The lowest usable address.
    std::uintptr_t top = 0;    ///< One past the highest usable address: where the stack starts.

    /// Whether @p address lies on the stack.
    /// @param address The address.
    /// @return Whether lowest <= address < top.
    [[nodiscard]] constexpr bool contains(std::uintptr_t address) const noexcept
    {
        return lowest <= address && address < top;
    }
};

/// The exit frame of compiled code (P5b D17): the frame pointer and the return address of the stub call a
/// walk of its frame-pointer chain starts from (compiler::ExecutionState::exitFramePointer,
/// exitReturnAddress).
struct ExitFrame
{
    std::uintptr_t framePointer = 0;  ///< The calling frame's frame pointer; 0 for none recorded.
    std::uintptr_t returnAddress = 0; ///< The return address of the call's site.

    [[nodiscard]] constexpr bool operator==(ExitFrame const&) const noexcept = default;
};

/// One compiled invocation's exit frame, parked while it waits in a host call that may yield, on that call's
/// own frame (NativeStackState::parked).
struct ParkedExit
{
    ExitFrame exit;                    ///< The invocation's exit frame.
    uint32_t depth = 0;                ///< The invocation's depth on its stack (NativeStackState::entries).
    ParkedExit const* outer = nullptr; ///< The stack's record parked before it; null for none.
};

/// What the compiled executor keeps per stack (CompiledExecutor::enter(), the StackSwitch::MayYield stubs).
struct NativeStackState
{
    uint32_t entries = 0; ///< Compiled invocations in progress on this stack: their roots' depth on it.
    /// The exit frames this stack's compiled invocations parked while they wait in host calls that may yield
    /// (the CallHost stub's StackSwitch::MayYield), the innermost first: what each one's exception roots walk
    /// from meanwhile, since the shared execution state's is then the exit frame of whichever invocation, of
    /// this stack or another, ran last (P12 D6, #238). Each record lives on the waiting call's own frame;
    /// null for none.
    ParkedExit const* parked = nullptr;
    /// The native stack floor (the limit with the stub reserve folded in, ExecutionState::nativeStackFloor)
    /// this stack's outermost compiled entry set, which every entry nested on the stack runs under: never the
    /// one another stack's entry left in the shared execution state while this one waited in a host call
    /// (Wasmtime swaps its stack limit at every fiber resume and suspend). Read only while entries > 0.
    std::uintptr_t stackFloor = 0;
    int64_t foreignCallDepth = 0;   ///< Frames other stacks gained while this one waited in host calls.
    int64_t foreignStackValues = 0; ///< Stack values other stacks gained meanwhile.
};

class HostRootScope; // HostRoots.hpp

/// One stack's invocation state in a store (P12 D6): the invocations in progress on it and their nesting
/// (StoreLimits::maxNestedInvocations), the held invocation and growth record chain of its scopes
/// (SharedInvocationScope, RefusalScope), its bounds, and what the compiled executor keeps per stack. The
/// store-wide totals (steps, stack values, the call depth) stay in the store and its executors.
///
/// A context belongs to one store, which it is made for: a store starts on its own
/// (Store::threadExecutionContext()); ExecutionContextSwitch makes another one current for as long as a fiber
/// runs on it. Neither copied nor moved: the store and the scopes opened on it hold its address.
class ExecutionContext
{
  public:
    /// The calling thread's own stack in @p store: its bounds are the executor's (execution::IStackBounds).
    /// @param store The store it belongs to; the store's own (Store::threadExecutionContext()).
    explicit ExecutionContext(Store const& store) noexcept: _store { &store } {}

    /// A fiber's stack in @p store.
    /// @param store The store it belongs to, the only one it may be made current in; must outlive its use.
    /// @param range Its bounds: an Isoline-placed stack's; nullopt for one the system placed, whose bounds
    ///        the executor asks of the thread (WindowsFiber: GetCurrentThreadStackLimits answers for the
    ///        running fiber).
    /// @param nestingCap The most invocations that may nest on the stack, below
    ///        StoreLimits::maxNestedInvocations (fittedNesting()); nullopt for that limit alone.
    ExecutionContext(Store const& store,
                     std::optional<StackRange> range,
                     std::optional<uint32_t> nestingCap) noexcept:
        _store { &store }, _range { range }, _nestingCap { nestingCap }
    {
    }

    /// The context of a fiber running on @p stack in @p store: its range when Isoline placed it, the bounds
    /// the thread reports when the system did.
    /// @param store As the constructor's.
    /// @param stack The fiber's stack; it is not referenced afterwards.
    /// @param nestingCap As the constructor's.
    /// @return The context, idle.
    [[nodiscard]] static ExecutionContext ofFiberStack(Store const& store,
                                                       fiber::FiberStack const& stack,
                                                       std::optional<uint32_t> nestingCap) noexcept;

    ExecutionContext(ExecutionContext const&) = delete;
    ExecutionContext(ExecutionContext&&) = delete;
    ExecutionContext& operator=(ExecutionContext const&) = delete;
    ExecutionContext& operator=(ExecutionContext&&) = delete;

    /// Pre (checked): not current in a store, and no invocation is in progress or held on it.
    ~ExecutionContext();

    /// The stack's bounds.
    /// @return Them for a stack Isoline placed; nullopt for the thread's own, and for a system-placed one,
    /// whose
    ///         bounds the executor asks of the thread.
    [[nodiscard]] std::optional<StackRange> stackRange() const noexcept { return _range; }

    /// The most invocations that may nest on the stack, beside StoreLimits::maxNestedInvocations.
    /// @return It; nullopt where that limit alone holds (the thread's own stack).
    [[nodiscard]] std::optional<uint32_t> nestingCap() const noexcept { return _nestingCap; }

    /// Whether one more invocation may begin on the stack while it is a store's current context: fewer are
    /// in progress on it than that store's StoreLimits::maxNestedInvocations and its own nestingCap(). One
    /// compare: the store folds the two into the context's limit when it makes the context current.
    /// @return True when one may begin; false on a context no store has made current.
    [[nodiscard]] bool admitsInvocation() const noexcept { return _invocationDepth < _nestingLimit; }

    /// The stack's current refusal scope's first refused grow of each kind (Store::growthRecord()).
    /// @return The record.
    [[nodiscard]] GrowthRecord const& growthRecord() const noexcept { return _growthRecord; }

    /// Whether an invocation is in progress or held on the stack: what a store counts of the contexts it does
    /// not run on (Store::~Store()).
    /// @return Whether an invocation is in progress on it (Store::invocationDepth()) or
    ///         heldInvocationDepth() is set.
    [[nodiscard]] bool hasInvocations() const noexcept
    {
        return _invocationDepth > 0 || _heldDepth.has_value();
    }

    /// The invocation depth at which the stack's innermost SharedInvocationScope holding a record was opened.
    /// @return It; nullopt when none is held on the stack.
    [[nodiscard]] std::optional<uint32_t> heldInvocationDepth() const noexcept { return _heldDepth; }

    /// What the compiled executor keeps for the stack.
    /// @return It, mutable: the executor's to change.
    [[nodiscard]] NativeStackState& nativeStack() noexcept { return _native; }

    /// The innermost host-root scope open on the stack (HostRootScope), whose slots the handles the host
    /// takes on it go in: scopes nest LIFO per stack, as a fiber's host calls interleave with another's.
    /// @return It, null when none is open, as the scope's to set.
    [[nodiscard]] HostRootScope*& innermostRootScope() noexcept { return _innermostRootScope; }

    /// Marks the stack as unwinding (P12 D13): a component thread's fiber resumed to end its frames, which
    /// run no guest code. A host function returning on it skips its HostReturn poll (callHostFunction()), so
    /// neither an observer nor an interrupt replaces the trap that ends the frames. For good: an unwound
    /// fiber's context is not resumed again.
    void markUnwinding() noexcept { _unwinding = StackUnwinding::Yes; }

    /// Whether the stack is unwinding (markUnwinding()).
    /// @return Whether it is.
    [[nodiscard]] bool isUnwinding() const noexcept { return _unwinding == StackUnwinding::Yes; }

  private:
    friend class Store;
    friend class InvocationScope;
    friend class execution::TypedLane;   // opens an invocation as InvocationScope does, its checks made ahead
    friend class execution::ReentryLane; // the same, nested, for a call back from a re-entry callable
    friend class execution::ReentryEntry; // what such a call keeps, made as it begins
    friend class SharedInvocationScope;
    friend class RefusalScope;

    /// Whether the stack unwinds (markUnwinding()).
    enum class StackUnwinding : uint8_t
    {
        No,  ///< Its frames run as usual.
        Yes, ///< Its frames end, running no guest code.
    };

    /// Whether a store runs on the context.
    enum class Use : uint8_t
    {
        Idle,    ///< No store runs on it: it may be switched to.
        Current, ///< A store's current context (Store::executionContext()).
    };

    Store const* _store;                 ///< The store it belongs to: the only one it is made current in.
    std::optional<StackRange> _range;    ///< The bounds; nullopt for the executor's to ask of the thread.
    std::optional<uint32_t> _nestingCap; ///< The stack's own nesting cap, if any.
    uint32_t _invocationDepth = 0;       ///< The invocations in progress on the stack, nested ones included.
    /// The most invocations that may nest on it (admitsInvocation()): the current store's limit and the
    /// stack's cap together, written when the store makes the context current; 0 before any has.
    uint32_t _nestingLimit = 0;
    std::optional<uint32_t> _heldDepth; ///< The depth of the stack's innermost held record, if any.
    GrowthRecord _growthRecord {};      ///< The current refusal scope's first refused grow per kind.
    NativeStackState _native {};        ///< What the compiled executor keeps for the stack.
    Use _use = Use::Idle;               ///< Whether a store runs on it.
    StackUnwinding _unwinding = StackUnwinding::No; ///< Whether its frames unwind.
    HostRootScope* _innermostRootScope = nullptr;   ///< The innermost host-root scope open on it; non-owning.
    /// The roots of the calls back through the re-entry lane on this stack, one slot per depth on it
    /// (execution::LaneRootSlots): off the C++ stack, and the stack's own, so that they move with a fiber to
    /// whichever thread resumes it (P12 D7) and never meet another stack's. Made by the stack's first such
    /// call; null before.
    std::unique_ptr<execution::LaneRootSlots, execution::LaneRootSlotsDelete> _laneRoots {};
};

/// What one host-to-guest hop takes of a stack, and what the stack's first entry takes before any hop: the
/// per-build constants fittedNesting() fits a fiber's nesting to (Calls.stackPerHop and
/// Typed.stackPerDirectReentryHop measure them).
struct HopCost
{
    uint64_t bytesPerHop = 0; ///< One hop.
    uint64_t base = 0;        ///< Before the first.
};

/// This build's hop cost: the most of the three engines and both hop shapes Calls.stackPerHop and
/// Typed.stackPerDirectReentryHop measured, times 2 (P12 reconciliation item 22). Sanitizers and optimization
/// change frame sizes, so each build flavour has its own row.
/// @return It.
[[nodiscard]] HopCost buildHopCost() noexcept;

/// How far invocations may nest on a fiber, and how much of its stack the host part takes.
struct FittedNesting
{
    uint32_t nesting = 0;   ///< The fiber context's nesting cap (ExecutionContext's nestingCap).
    uint64_t hostBytes = 0; ///< The stack the host part needs.
};

/// Fits a fiber's nesting to its host reserve (P12 D4, reconciliation items 13 and 22). In Production the
/// nesting is what the reserve holds: min(maxNestedCalls, maxNestedInvocations, (reserve - base) / hop). In
/// Deterministic the nesting is never fitted, so that every host nests alike: it is
/// min(maxNestedCalls, maxNestedInvocations), and the host part is raised to hold it, nesting * hop + base,
/// at least the reserve. The charge against the fiber stack budget stays the configured reserve either way.
/// @param mode The store's execution mode.
/// @param reserveBytes The configured host reserve per fiber.
/// @param maxNestedCalls The component nesting limit.
/// @param maxNestedInvocations The core nesting limit (StoreLimits::maxNestedInvocations).
/// @param cost The hop cost (buildHopCost() outside tests).
/// @return The nesting cap and the host part.
[[nodiscard]] constexpr FittedNesting fittedNesting(ExecutionMode mode,
                                                    uint64_t reserveBytes,
                                                    uint32_t maxNestedCalls,
                                                    uint32_t maxNestedInvocations,
                                                    HopCost cost) noexcept
{
    auto const limit = std::min(maxNestedCalls, maxNestedInvocations);
    auto const hop = std::max(cost.bytesPerHop, uint64_t { 1 });
    auto const room = reserveBytes > cost.base ? (reserveBytes - cost.base) / hop : uint64_t { 0 };
    switch (mode)
    {
        case ExecutionMode::Production:
            return FittedNesting { .nesting = static_cast<uint32_t>(std::min<uint64_t>(limit, room)),
                                   .hostBytes = reserveBytes };
        case ExecutionMode::Deterministic: break;
    }
    return FittedNesting { .nesting = limit,
                           .hostBytes = std::max(reserveBytes, uint64_t { limit } * hop + cost.base) };
}

/// Makes a context current in a store for as long as it lives (Store::switchExecutionContext()), and the one
/// current before it again when it ends: what runs a fiber's guest calls on the fiber's own context.
///
/// It is the switching thread's own entry into the guest code on that context, so it pins the floating-point
/// environment to the IEEE defaults (FloatEnvironmentScope), as every invocation on the context does again
/// (InvocationScope), and gives the thread its own back when the fiber suspends or ends, whatever host code
/// on the fiber left (FloatRestorePolicy::Always): a fiber resumed on another thread then never leaves the
/// starting thread's environment there, nor a fiber's host code its own on the thread (P12 D7). Every switch
/// onto a fiber's context therefore goes through it: Store::switchExecutionContext() is private, reached only
/// from here.
class ExecutionContextSwitch
{
  public:
    /// Makes @p context current in @p store. Preconditions as Store::switchExecutionContext()'s.
    /// @param store The store; must outlive the switch.
    /// @param context The context; must outlive the switch.
    ExecutionContextSwitch(Store& store, ExecutionContext& context) noexcept;

    /// Makes the context current before it current again.
    ~ExecutionContextSwitch();

    ExecutionContextSwitch(ExecutionContextSwitch const&) = delete;
    ExecutionContextSwitch(ExecutionContextSwitch&&) = delete;
    ExecutionContextSwitch& operator=(ExecutionContextSwitch const&) = delete;
    ExecutionContextSwitch& operator=(ExecutionContextSwitch&&) = delete;

  private:
    Store* _store;
    ExecutionContext* _previous; ///< The context current before the switch.
    /// The IEEE defaults, for as long as the switch holds; the thread's own environment at its end.
    FloatEnvironmentScope _floatEnvironment;
};

} // namespace isoline::runtime
