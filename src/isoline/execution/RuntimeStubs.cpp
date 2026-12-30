// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/RuntimeStubs.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/HostScratch.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/InlineCells.hpp>
#include <isoline/execution/ReentryLane.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/reference/Aggregates.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Segment.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/Waiting.hpp>

namespace isoline::execution
{

using compiler::ExecutionState;
using compiler::InstanceContext;
using compiler::RuntimeStub;
using compiler::StubResult;

namespace
{
    /// What every stub's operand rows check: the boundary is words and pointers only (I8).
    template <typename Function>
    constexpr bool IsWordFunction = false;

    template <typename... Words>
    constexpr bool
        IsWordFunction<StubResult (*)(ExecutionState*, InstanceContext const*, Words...) noexcept> =
            (std::is_same_v<Words, uint64_t> && ...);

    static_assert(std::is_trivially_copyable_v<StubResult> && sizeof(StubResult) == 2 * sizeof(uint64_t),
                  "a stub returns two 64-bit words");
    static_assert(
        [] {
            for (auto const& row: RuntimeStubTable)
                if (!std::visit([](auto function) { return IsWordFunction<decltype(function)>; }, row.entry))
                    return false;
            return true;
        }(),
        "every stub takes the state, the context and 64-bit words, and returns a StubResult");

    /// One stub's call: the state, the record, and, for a stub whose row Settles, the lease settled while it
    /// works and lent again as it ends, however it ends (a stub that forgot would leave the store's budget
    /// Settled under generated code, which every later poll, charge and exit of it would count wrongly).
    class StubCall
    {
      public:
        StubCall(ExecutionState& state, RuntimeStub stub) noexcept:
            _state { &state },
            _record { static_cast<ExecutorRecord*>(state.executorState) },
            _declared { rowOf(stub).settles },
            _settles { settlesOn(_declared, *_record->gate, *_record->store) },
            _stackSwitch { stackSwitchOn(rowOf(stub).stackSwitch, *_record->store) }
        {
            ISOLINE_PRECONDITION(_record != nullptr);
            if (_settles == Settles::Yes)
                _record->gate->settle(
                    _record->lent,
                    runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
        }

        StubCall(StubCall const&) = delete;
        StubCall(StubCall&&) = delete;
        StubCall& operator=(StubCall const&) = delete;
        StubCall& operator=(StubCall&&) = delete;

        ~StubCall()
        {
            if (_settles == Settles::No)
                return;
            _record->lent = _record->gate->lend();
            _state->stepsLeft = _record->lent.steps;
            _state->stackValuesLeft = _record->lent.stackValues;
        }

        /// The store.
        [[nodiscard]] runtime::Store& store() const noexcept { return *_record->store; }

        /// The instance whose code called the stub.
        [[nodiscard]] runtime::ModuleInstance& instance(InstanceContext const& context) const
        {
            return _record->store->moduleInstance(context.moduleInstance);
        }

        /// Polls at @p site through the gate: the store's own order, observer included. Settled, it polls the
        /// store's budget; still lent (Settles::WhenObservedOrSuspends on an unobserved store whose waits
        /// block), it counts down the lent countdown, as generated code's own polls do.
        [[nodiscard]] std::expected<void, runtime::Trap> poll(runtime::PollSite site) const noexcept
        {
            ISOLINE_PRECONDITION(_declared != Settles::No);
            auto& gate = *_record->gate;
            if (_settles == Settles::No)
                return gate.poll(site, _state->stepsLeft);
            auto steps = gate.reload();
            auto polled = gate.poll(site, steps);
            gate.commit(steps);
            return polled;
        }

        /// A granule poll for the bulk routines.
        [[nodiscard]] auto granulePoll() const noexcept
        {
            return [this]() noexcept {
                return poll(runtime::PollSite::BulkGranule);
            };
        }

        /// The executor's record.
        [[nodiscard]] ExecutorRecord& record() const noexcept { return *_record; }

        /// Whether this call may switch the store's stack (mayYield()): its row's StackSwitch, resolved.
        /// @return Whether it is StackSwitch::MayYield.
        [[nodiscard]] bool mayYieldHere() const noexcept { return _stackSwitch == StackSwitch::MayYield; }

        /// Runs @p work, which may switch the store's stack (a host call), keeping the calling stack's state
        /// across it (StackState): restored as soon as it returned, before anything reads it (an exception's
        /// unwind walks from the exit frame); then the thread it returned on, which may be another than it
        /// left on, synchronizes itself through @p code, as a thread first reaching code other than through
        /// the trampoline does (ISealedCode::synchronizeThisThread(): an isb on arm64, nothing where
        /// instruction fetch is coherent). Only a StackSwitch::MayYield stub's call does. The outcome
        /// fields are checked, not kept: nothing is pending (ExecutionState::pending) and no Abrupt is
        /// recorded (ExecutorRecord::abrupt) before the work, nor after it, since another stack's compiled
        /// code that ran meanwhile had its executor take its own before it switched back;
        /// ExecutionState::resume is read by generated code straight after the stub that wrote it returned,
        /// never across a call into the runtime, so it holds nothing to keep or check.
        /// @param code The calling code's.
        /// @param work The work; it does not throw, as no stub does.
        /// @return What it returned.
        template <typename Work>
        [[nodiscard]] auto mayYield(CompiledModuleCode const& code, Work&& work) const noexcept
        {
            ISOLINE_PRECONDITION(_stackSwitch == StackSwitch::MayYield);
            ISOLINE_PRECONDITION(!_record->abrupt.has_value());
            auto const kept = StackState { *_state, *_record->store, _record->preparedThreads };
            // Whether the call returned on the thread it left, no code added meanwhile: what lets the thread
            // skip its synchronization, as it reaches no code it has not synchronized with (the store's code
            // is the only code its own reaches, and an instantiation adds its functions). Where the thread's
            // key is unknown, it always synchronizes.
            auto const generation = std::as_const(*_record->store).callableGeneration();
            auto const thread =
                _record->stackBounds != nullptr ? _record->stackBounds->threadKey() : std::nullopt;
            auto outcome = std::forward<Work>(work)();
            kept.restore(*_state, *_record->store);
            if (!thread || thread != _record->stackBounds->threadKey()
                || generation != std::as_const(*_record->store).callableGeneration())
                code.synchronizeThisThread();
            ISOLINE_PRECONDITION(_state->pending.kind == compiler::PendingKind::None
                                 && !_record->abrupt.has_value());
            return outcome;
        }

        /// The stub did its work, with @p value.
        [[nodiscard]] static StubResult done(uint64_t value = 0) noexcept
        {
            return StubResult { .status = std::to_underlying(StubStatus::Continue), .value = value };
        }

        /// The stub ended with @p abrupt: recorded for the executor, and pending for generated code.
        [[nodiscard]] StubResult pending(runtime::Abrupt const& abrupt) const noexcept
        {
            _record->abrupt = abrupt;
            _state->pending = compiler::PendingAbrupt { .kind = compiler::PendingKind::StubAbrupt };
            return StubResult { .status = std::to_underlying(StubStatus::Pending), .value = 0 };
        }

        /// done(), or pending() with the trap of @p outcome.
        [[nodiscard]] StubResult finish(std::expected<void, runtime::Trap> const& outcome) const noexcept
        {
            if (!outcome)
                return pending(runtime::Abrupt { outcome.error() });
            return done();
        }

      private:
        /// Whether a stub whose row says @p declared settles on @p gate's store:
        /// Settles::WhenObservedOrSuspends resolved to Yes on an observed store and on one whose waits
        /// suspend fibers, and to No on any other.
        [[nodiscard]] static Settles settlesOn(Settles declared,
                                               runtime::PollGate const& gate,
                                               runtime::Store const& store) noexcept
        {
            switch (declared)
            {
                case Settles::No:
                case Settles::Yes: return declared;
                case Settles::WhenObservedOrSuspends: break;
            }
            return gate.isObserved() || store.waitPolicy() == runtime::WaitPolicy::Suspend ? Settles::Yes
                                                                                           : Settles::No;
        }

        /// Whether a stub whose row says @p declared may switch @p store's stack: StackSwitch::WhenSuspends
        /// resolved to MayYield on a store whose waits suspend fibers, and to Never on any other.
        [[nodiscard]] static StackSwitch stackSwitchOn(StackSwitch declared,
                                                       runtime::Store const& store) noexcept
        {
            if (declared == StackSwitch::WhenSuspends)
                return store.waitPolicy() == runtime::WaitPolicy::Suspend ? StackSwitch::MayYield
                                                                          : StackSwitch::Never;
            return declared;
        }

        /// What a StackSwitch::MayYield call keeps of the stack that called it, on that stack's own frame:
        /// the fields of ExecutionState that are the calling stack's, which another stack's compiled
        /// invocations overwrite while this one waits (P12 D6), and the store-wide counts, whose change
        /// meanwhile is other stacks' (NativeStackState's foreign counts), and the thread it ran on, which
        /// the stack may come back on another of (a fiber resumed elsewhere). The exit frame is parked on the
        /// stack (NativeStackState::parked) for as long as the call runs: what the calling invocation's
        /// exception roots walk from meanwhile, a sweep run on this stack or another (#238). Not copied nor
        /// moved: the stack holds its address.
        class StackState
        {
          public:
            /// Keeps @p state's per-stack fields, @p store's counts and the calling thread, and parks the
            /// exit frame. Pre (checked): nothing is pending, and the calling invocation, the innermost on
            /// its stack, has none parked: it calls the stub only from its running code.
            /// @param preparedThreads The stacks a thread resuming the code must have prepared; null for
            /// none.
            StackState(ExecutionState const& state,
                       runtime::Store& store,
                       platform::IAlternateStack const* preparedThreads) noexcept:
                _preparedThreads { preparedThreads },
                _thread { preparedThreads != nullptr ? preparedThreads->currentThread()
                                                     : std::uintptr_t { 0 } },
                _context { &store.executionContext() },
                _entryStackPointer { state.entryStackPointer },
                _faultResume { state.faultResume },
                _nativeStackFloor { state.nativeStackFloor },
                _parked { .exit = { .framePointer = state.exitFramePointer,
                                    .returnAddress = state.exitReturnAddress },
                          .depth = _context->nativeStack().entries,
                          .outer = _context->nativeStack().parked },
                _callDepthLeft { state.callDepthLeft },
                _chargedStackValues { store.chargedStackValues() },
                _foreignCallDepth { _context->nativeStack().foreignCallDepth },
                _foreignStackValues { _context->nativeStack().foreignStackValues }
            {
                // Generated code leaves nothing pending across a call into the runtime: a switch carries
                // none.
                ISOLINE_PRECONDITION(state.pending.kind == compiler::PendingKind::None);
                ISOLINE_PRECONDITION(_parked.outer == nullptr || _parked.outer->depth < _parked.depth);
                _context->nativeStack().parked = &_parked;
            }

            StackState(StackState const&) = delete;
            StackState(StackState&&) = delete;
            StackState& operator=(StackState const&) = delete;
            StackState& operator=(StackState&&) = delete;
            ~StackState() = default;

            /// Restores the kept fields to @p state, and counts what the store-wide counts changed by
            /// meanwhile as other stacks'. Pre (checked): @p store runs on the stack it ran on when kept: a
            /// host function that switched stacks switched back before it returned; and a thread the stack
            /// came back on in place of the one it left is prepared (P12 reconciliation item 21: the
            /// embedder's contract, as for any thread that enters). Only a thread change asks the system,
            /// so a call that stays on its thread pays no system call. The outcome fields are not restored
            /// (mayYield()).
            void restore(ExecutionState& state, runtime::Store& store) const noexcept
            {
                auto const& storeContext = std::as_const(store).executionContext();
                ISOLINE_PRECONDITION(&storeContext == _context);
                // Read anew (IAlternateStack::currentThread()), which no compiler folds across the switch the
                // host function may have made, link-time optimization included: the POSIX row calls glibc's
                // const pthread_self() through a volatile pointer.
                ISOLINE_PRECONDITION(_preparedThreads == nullptr
                                     || _preparedThreads->currentThread() == _thread
                                     || isThreadPrepared(*_preparedThreads));
                state.entryStackPointer = _entryStackPointer;
                state.faultResume = _faultResume;
                state.nativeStackFloor = _nativeStackFloor;
                state.exitFramePointer = _parked.exit.framePointer;
                state.exitReturnAddress = _parked.exit.returnAddress;
                // Running again, the invocation's exit frame is the state's: it is parked no more. Calls
                // parked on the stack meanwhile, by invocations nested on it, each unparked as it returned.
                auto& native = _context->nativeStack();
                auto const* const innermost = native.parked;
                ISOLINE_PRECONDITION(innermost == &_parked);
                native.parked = _parked.outer;
                // This stack's own nested invocations each gave back what they took: the whole difference is
                // other stacks', set absolutely, so that a nested call's update is not counted twice.
                native.foreignCallDepth =
                    _foreignCallDepth
                    + (static_cast<int64_t>(_callDepthLeft) - static_cast<int64_t>(state.callDepthLeft));
                native.foreignStackValues = _foreignStackValues
                                            + (static_cast<int64_t>(store.chargedStackValues())
                                               - static_cast<int64_t>(_chargedStackValues));
            }

          private:
            platform::IAlternateStack const* _preparedThreads; ///< What a resuming thread must have prepared.
            std::uintptr_t _thread;                            ///< The thread the call was made on, if asked.
            runtime::ExecutionContext* _context;               ///< The stack the call was made on.
            std::uintptr_t _entryStackPointer;
            std::uintptr_t _faultResume;
            std::uintptr_t _nativeStackFloor;
            runtime::ParkedExit _parked;  ///< The exit frame, parked on the stack while the call runs.
            uint32_t _callDepthLeft;      ///< The store-wide depth left, as the call began.
            uint64_t _chargedStackValues; ///< The store's charged stack values, as the call began.
            int64_t _foreignCallDepth;    ///< The stack's foreign depth, as the call began.
            int64_t _foreignStackValues;  ///< The stack's foreign stack values, as the call began.
        };

        ExecutionState* _state;
        ExecutorRecord* _record;
        Settles _declared;        ///< What the stub's row says.
        Settles _settles;         ///< Whether this call settles: Yes or No, WhenObserved resolved.
        StackSwitch _stackSwitch; ///< Whether this call may switch: MayYield or Never, WhenSuspends resolved.
    };

    /// What a refused grow returns: -1 as an I64, which translation narrows for a 32-bit memory or table.
    constexpr auto RefusedGrowth = ~uint64_t { 0 };

    /// The float a FloatRound operation rounds.
    enum class RoundedFloat : uint8_t
    {
        F32, ///< Its bits are an f32's, zero-extended.
        F64, ///< Its bits are an f64's.
    };

    /// One rounding FloatRound performs.
    struct FloatRoundRow
    {
        compiler::FloatRoundOperation operation; ///< The operation; equal to the row's index.
        RoundedFloat width;                      ///< Its float.
        numerics::Rounding rounding;             ///< Its rounding: the kernel ceil, floor, trunc or nearest.
    };

    /// Every FloatRound operation, in compiler::FloatRoundOperation's order.
    constexpr auto FloatRoundTable = std::to_array<FloatRoundRow>({
        { compiler::FloatRoundOperation::F32Ceil, RoundedFloat::F32, numerics::Rounding::Up },
        { compiler::FloatRoundOperation::F32Floor, RoundedFloat::F32, numerics::Rounding::Down },
        { compiler::FloatRoundOperation::F32Trunc, RoundedFloat::F32, numerics::Rounding::TowardZero },
        { compiler::FloatRoundOperation::F32Nearest, RoundedFloat::F32, numerics::Rounding::NearestEven },
        { compiler::FloatRoundOperation::F64Ceil, RoundedFloat::F64, numerics::Rounding::Up },
        { compiler::FloatRoundOperation::F64Floor, RoundedFloat::F64, numerics::Rounding::Down },
        { compiler::FloatRoundOperation::F64Trunc, RoundedFloat::F64, numerics::Rounding::TowardZero },
        { compiler::FloatRoundOperation::F64Nearest, RoundedFloat::F64, numerics::Rounding::NearestEven },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: FloatRoundTable)
                if (static_cast<std::size_t>(row.operation) != index++)
                    return false;
            return index == static_cast<std::size_t>(compiler::FloatRoundOperation::F64Nearest) + 1;
        }(),
        "FloatRoundTable must hold one row per FloatRoundOperation, at the index of its enumerator");

    /// Element @p index of @p items, which holds it (Require): the index spaces and segments generated code
    /// names, which validation bounded.
    template <typename Items>
    [[nodiscard]] auto& itemAt(Items& items, uint64_t index) noexcept
    {
        ISOLINE_PRECONDITION(index < items.size());
        return items[static_cast<std::size_t>(index)];
    }

    /// The memory at index @p memory of @p call's instance.
    [[nodiscard]] runtime::MemoryInstance& memoryAt(StubCall const& call,
                                                    InstanceContext const& context,
                                                    uint64_t memory)
    {
        return call.store().memory(itemAt(call.instance(context).memories, memory));
    }

    /// The table at index @p table of @p call's instance.
    [[nodiscard]] runtime::TableInstance& tableAt(StubCall const& call,
                                                  InstanceContext const& context,
                                                  uint64_t table)
    {
        return call.store().table(itemAt(call.instance(context).tables, table));
    }

} // namespace

runtime::Ref decodeReferenceWord(uint64_t word) noexcept
{
    return runtime::refOf(word);
}

uint64_t encodeReferenceWord(runtime::Ref const& ref) noexcept
{
    return runtime::wordOf(ref);
}

void const* entryAddress(StubEntry const& entry) noexcept
{
    return std::visit([](auto function) { return reinterpret_cast<void const*>(function); }, entry);
}

std::span<void const* const> stubEntries() noexcept
{
    static auto const entries = [] {
        auto addresses = std::array<void const*, RuntimeStubTable.size()> {};
        for (auto const& row: RuntimeStubTable)
            addresses[static_cast<std::size_t>(row.stub)] = entryAddress(row.entry);
        return addresses;
    }();
    return entries;
}

void coverHostScratch(ExecutionState& state, ExecutorRecord& record)
{
    auto const& store = *record.store;
    // Nothing added since the last cover: the scratch covers it already, at the address the state holds.
    if (record.functionsCovered == store.functionCount() && record.tagsCovered == store.tagCount()
        && record.aggregateCells <= record.hostScratch.size()
        && state.hostScratch == record.hostScratch.data()) [[likely]]
        return;
    auto values = std::max(record.hostScratch.size(), record.aggregateCells);
    for (auto const address: std::views::iota(record.functionsCovered, store.functionCount()))
    {
        auto const& function = store.function(static_cast<runtime::FuncAddr>(address));
        if (!function.isHost())
            continue;
        values = std::max<std::size_t>(values, compiler::hostScratchCellsOf(store.type(function.typeId)));
    }
    // A throw hands its payload to the Throw stub through the scratch too, and the unwinder hands the landing
    // pad that catches it its payload and then its exnref (P5b D15): every tag's, whichever instance's code
    // may throw or catch it. The exnref's cell is counted for every tag, not only for those a _ref clause
    // catches: a clause of any module may catch a tag of any other, so no one module's code tells.
    for (auto const address: std::views::iota(record.tagsCovered, store.tagCount()))
        values = std::max<std::size_t>(values,
                                       compiler::caughtScratchCellsOf(store.type(
                                           store.tag(static_cast<runtime::TagAddr>(address)).typeId)));
    if (values > record.hostScratch.size())
        record.hostScratch.resize(values);
    record.functionsCovered = store.functionCount();
    record.tagsCovered = store.tagCount();
    state.hostScratch = record.hostScratch.data();
    state.hostScratchCapacity = static_cast<uint32_t>(record.hostScratch.size());
    state.typedHostFrame.results = state.hostScratch;
}

StubResult pollSlow(ExecutionState* state, InstanceContext const* /*context*/, uint64_t site) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::PollSlow };
    return call.finish(call.poll(static_cast<runtime::PollSite>(site)));
}

StubResult memoryGrow(ExecutionState* state,
                      InstanceContext const* context,
                      uint64_t memory,
                      uint64_t delta) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::MemoryGrow };
    auto const address = itemAt(call.instance(*context).memories, memory);
    // The views generated code reads update themselves (Store::growMemory()).
    return StubCall::done(call.store().growMemory(address, delta).value_or(RefusedGrowth));
}

StubResult memoryFill(ExecutionState* state,
                      InstanceContext const* context,
                      uint64_t memory,
                      uint64_t destination,
                      uint64_t value,
                      uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::MemoryFill };
    auto poll = call.granulePoll();
    return call.finish(runtime::fillItems(memoryAt(call, *context, memory).bytes(),
                                          destination,
                                          count,
                                          static_cast<std::byte>(value),
                                          runtime::TrapCode::OutOfBoundsMemoryAccess,
                                          poll));
}

namespace
{
    /// What memory.copy's one-granule path did.
    enum class GranuleCopy : uint8_t
    {
        Settle, ///< Nothing: the copy needs the settled path (copyItems()).
        Copied, ///< The copy, and its granule's step taken from the lease.
    };

    /// memory.copy of one granule without settling the lease: what copyItems() does for it, in its order.
    /// Both ranges are checked first (an out-of-bounds copy settles, so that copyItems() traps it before
    /// it polls), then the granule's poll as generated code's fast path takes it (the interrupt word read as
    /// a hint, one step taken from the lease, an observed store lending none), then the copy. The count is
    /// masked as copyItems() masks it, so that code ahead of a mispredicted check copies nothing.
    [[nodiscard]] GranuleCopy copyOneGranule(ExecutionState& state,
                                             InstanceContext const& context,
                                             uint64_t destinationMemory,
                                             uint64_t sourceMemory,
                                             uint64_t destination,
                                             uint64_t source,
                                             uint64_t count) noexcept
    {
        if (count - 1 >= runtime::BulkPollBytes || state.stepsLeft == 0
            || state.interruptFlag->load(std::memory_order_relaxed) != runtime::Interrupter::RunningStepWord)
            return GranuleCopy::Settle;
        auto const& to = *context.memories[destinationMemory];
        auto const& from = *context.memories[sourceMemory];
        auto const checked = runtime::checkedRanges<runtime::RangeWidth::Wide>(
            std::array { runtime::ItemRange { source, count, from.bytes },
                         runtime::ItemRange { destination, count, to.bytes } });
        if (checked.left < 0)
            return GranuleCopy::Settle;
        state.stepsLeft -= 1;
        std::memmove(to.base + (destination & checked.mask),
                     from.base + (source & checked.mask),
                     static_cast<std::size_t>(count & checked.mask));
        return GranuleCopy::Copied;
    }
} // namespace

namespace
{
    /// memory.copy with the lease settled: every copy copyOneGranule() leaves (copyItems()).
    ISOLINE_RUNTIME_COLD StubResult copySettled(ExecutionState* state,
                                                InstanceContext const* context,
                                                uint64_t destinationMemory,
                                                uint64_t sourceMemory,
                                                uint64_t destination,
                                                uint64_t source,
                                                uint64_t count) noexcept
    {
        auto const call = StubCall { *state, RuntimeStub::MemoryCopy };
        auto poll = call.granulePoll();
        auto& to = memoryAt(call, *context, destinationMemory);
        auto const& from = memoryAt(call, *context, sourceMemory);
        return call.finish(runtime::copyItems(std::span<std::byte const> { from.bytes() },
                                              source,
                                              to.bytes(),
                                              destination,
                                              count,
                                              runtime::TrapCode::OutOfBoundsMemoryAccess,
                                              poll));
    }
} // namespace

StubResult memoryCopy(ExecutionState* state,
                      InstanceContext const* context,
                      uint64_t destinationMemory,
                      uint64_t sourceMemory,
                      uint64_t destination,
                      uint64_t source,
                      uint64_t count) noexcept
{
    if (copyOneGranule(*state, *context, destinationMemory, sourceMemory, destination, source, count)
        == GranuleCopy::Copied)
        return StubCall::done();
    return copySettled(state, context, destinationMemory, sourceMemory, destination, source, count);
}

void* copyBytes(void* to, void const* from, std::size_t count) noexcept
{
    return std::memmove(to, from, count);
}

uint64_t memoryCopyStored(ExecutionState* state, InstanceContext const* context) noexcept
{
    auto const& operands = state->stubOperands;
    return memoryCopy(state, context, operands[0], operands[1], operands[2], operands[3], operands[4]).status;
}

StubResult memoryInit(ExecutionState* state,
                      InstanceContext const* context,
                      uint64_t segment,
                      uint64_t memory,
                      uint64_t destination,
                      uint64_t source,
                      uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::MemoryInit };
    auto const& data = itemAt(call.instance(*context).data, segment);
    return call.finish(runtime::copySegment(data.value_or(std::span<std::byte const> {}),
                                            source,
                                            count,
                                            memoryAt(call, *context, memory).bytes(),
                                            destination,
                                            runtime::TrapCode::OutOfBoundsMemoryAccess,
                                            call.granulePoll()));
}

StubResult dataDrop(ExecutionState* state, InstanceContext const* context, uint64_t segment) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::DataDrop };
    itemAt(call.instance(*context).data, segment).reset();
    return StubCall::done();
}

StubResult tableGrow(ExecutionState* state,
                     InstanceContext const* context,
                     uint64_t table,
                     uint64_t initial,
                     uint64_t delta) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableGrow };
    auto const address = itemAt(call.instance(*context).tables, table);
    return StubCall::done(
        call.store().growTable(address, delta, decodeReferenceWord(initial)).value_or(RefusedGrowth));
}

StubResult tableFill(ExecutionState* state,
                     InstanceContext const* context,
                     uint64_t table,
                     uint64_t destination,
                     uint64_t value,
                     uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableFill };
    auto poll = call.granulePoll();
    return call.finish(runtime::fillItems(tableAt(call, *context, table).slots(),
                                          destination,
                                          count,
                                          call.store().slotOf(decodeReferenceWord(value)),
                                          runtime::TrapCode::OutOfBoundsTableAccess,
                                          poll));
}

StubResult tableCopy(ExecutionState* state,
                     InstanceContext const* context,
                     uint64_t destinationTable,
                     uint64_t sourceTable,
                     uint64_t destination,
                     uint64_t source,
                     uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableCopy };
    auto poll = call.granulePoll();
    auto& to = tableAt(call, *context, destinationTable);
    auto const& from = tableAt(call, *context, sourceTable);
    return call.finish(runtime::copyItems(from.slots(),
                                          source,
                                          to.slots(),
                                          destination,
                                          count,
                                          runtime::TrapCode::OutOfBoundsTableAccess,
                                          poll));
}

StubResult tableInit(ExecutionState* state,
                     InstanceContext const* context,
                     uint64_t segment,
                     uint64_t table,
                     uint64_t destination,
                     uint64_t source,
                     uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableInit };
    auto const& elements = itemAt(call.instance(*context).elements, segment);
    return call.finish(runtime::copySegment(
        elements ? std::span<runtime::Ref const> { *elements } : std::span<runtime::Ref const> {},
        source,
        count,
        tableAt(call, *context, table).slots(),
        destination,
        runtime::TrapCode::OutOfBoundsTableAccess,
        call.granulePoll(),
        [&call](runtime::Ref const& reference) { return call.store().slotOf(reference); }));
}

StubResult elementDrop(ExecutionState* state, InstanceContext const* context, uint64_t segment) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::ElementDrop };
    itemAt(call.instance(*context).elements, segment).reset();
    return StubCall::done();
}

StubResult tableGet(ExecutionState* state,
                    InstanceContext const* context,
                    uint64_t table,
                    uint64_t index) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableGet };
    auto const slots = tableAt(call, *context, table).slots();
    if (index >= slots.size())
        return call.pending(runtime::Abrupt { runtime::Trap { runtime::TrapCode::OutOfBoundsTableAccess } });
    return StubCall::done(slots[static_cast<std::size_t>(index)].word());
}

StubResult tableSet(ExecutionState* state,
                    InstanceContext const* context,
                    uint64_t table,
                    uint64_t index,
                    uint64_t value) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TableSet };
    auto const slots = tableAt(call, *context, table).slots();
    if (index >= slots.size())
        return call.pending(runtime::Abrupt { runtime::Trap { runtime::TrapCode::OutOfBoundsTableAccess } });
    slots[static_cast<std::size_t>(index)] = call.store().slotOf(decodeReferenceWord(value));
    return StubCall::done();
}

namespace
{
    /// Unwinds @p exception from the exit frame generated code recorded before it called @p call's stub
    /// (unwind()): Resume where a compiled frame of the invocation catches it, ExecutionState::resume saying
    /// where; else its Abrupt pending, Thrown where none catches it, as the trap exit takes it out of the
    /// invocation. Both targets' code takes Resume to its function's resume sequence (P5b Tasks 14 and 15).
    /// The payload a throw of a tag of @p params left in @p state's host scratch, decoded.
    /// @param state The execution state.
    /// @param params The tag's params.
    /// @return The values.
    [[nodiscard]] std::vector<runtime::Value> thrownPayload(ExecutionState const& state,
                                                            std::span<binary::ValueType const> params)
    {
        auto payload = std::vector<runtime::Value> {};
        payload.reserve(params.size());
        auto const scratch = std::span { state.hostScratch, state.hostScratchCapacity };
        for (auto const [index, parameter]: core::views::enumerate(params))
            payload.push_back(runtime::decodeValue(scratch[static_cast<std::size_t>(index)], parameter));
        return payload;
    }

    [[nodiscard]] StubResult unwound(StubCall const& call,
                                     ExecutionState& state,
                                     runtime::ExnAddr exception) noexcept
    {
        auto& record = call.record();
        ISOLINE_PRECONDITION(record.codeIndex != nullptr);
        auto const resumed = unwind(call.store(), *record.gate, state, *record.codeIndex, exception);
        if (!resumed)
            return call.pending(resumed.error());
        state.resume = *resumed;
        return StubResult { .status = std::to_underlying(StubStatus::Resume), .value = 0 };
    }

    /// The exit frame of one call of a stub that may unwind (P5b D17), spent once it returns: valid while the
    /// stub works (its unwinding and the sweeps under it walk from it), zeroed however the stub ends. So no
    /// later stub call finds this one's pair: code that records no exit (a module compiled without exception
    /// sites) finds 0, from which a walk has no frame and a host's exception leaves as Thrown, never a pair
    /// naming a frame that has returned since.
    class SpentExitFrame
    {
      public:
        explicit SpentExitFrame(ExecutionState& state) noexcept: _state { &state } {}
        ~SpentExitFrame()
        {
            _state->exitFramePointer = 0;
            _state->exitReturnAddress = 0;
        }
        SpentExitFrame(SpentExitFrame const&) = delete;
        SpentExitFrame(SpentExitFrame&&) = delete;
        SpentExitFrame& operator=(SpentExitFrame const&) = delete;
        SpentExitFrame& operator=(SpentExitFrame&&) = delete;

      private:
        ExecutionState* _state;
    };

    /// CallHost of @p function, a `context.get` or `context.set` that makes @p access, through
    /// runtime::callContextSlot(), the one routine of every engine: its argument from the host scratch of
    /// @p state, or its result to it. With no poll and no frame, and no code run that could switch the stack.
    [[nodiscard]] StubResult accessContextSlot(StubCall const& call,
                                               ExecutionState const& state,
                                               runtime::FunctionInstance const& function,
                                               runtime::ContextSlotAccess access) noexcept
    {
        auto const& type = *function.type;
        auto const scratch = std::span { state.hostScratch, state.hostScratchCapacity };
        auto argument = std::array<runtime::Value, 1> {};
        auto result = std::array<runtime::Value, 1> {};
        auto const arguments = std::span { argument }.first(type.params.size());
        auto const results = std::span { result }.first(type.results.size());
        if (!arguments.empty())
            arguments[0] = runtime::decodeValue(scratch[0], type.params[0]);
        runtime::callContextSlot(call.store(), access, arguments, results);
        if (!results.empty())
            scratch[0] = runtime::encodeValue(results[0]);
        return StubCall::done();
    }
} // namespace

StubResult callHost(ExecutionState* state, InstanceContext const* context, uint64_t function) noexcept
{
    auto const exit = SpentExitFrame { *state };
    auto const call = StubCall { *state, RuntimeStub::CallHost };
    auto& store = call.store();
    auto const& host = store.function(static_cast<runtime::FuncAddr>(function));
    if (auto const access = host.contextSlot)
        return accessContextSlot(call, *state, host, *access);
    // The callee's entry in the reference's order: the FunctionEntry poll, then the host frame
    // (runtime::callHostFunction() charges it, calls, and polls at HostReturn).
    if (auto const polled = call.poll(runtime::PollSite::FunctionEntry); !polled)
        return call.pending(runtime::Abrupt { polled.error() });
    auto const& type = store.type(host.typeId);
    ISOLINE_INVARIANT(std::max(type.params.size(), type.results.size()) <= state->hostScratchCapacity);
    auto const& instanceCode = call.record().instanceCode;
    ISOLINE_INVARIANT(context->moduleInstance < instanceCode.size()
                      && instanceCode[context->moduleInstance] != nullptr);
    auto const& callerCode = *instanceCode[context->moduleInstance];
    try
    {
        auto values = InlineCells<runtime::Value> { type.params.size() + type.results.size() };
        auto const arguments = values.cells().first(type.params.size());
        auto const results = values.cells().subspan(type.params.size());
        auto const scratch = std::span { state->hostScratch, state->hostScratchCapacity };
        for (auto const [index, parameter]: core::views::enumerate(type.params))
            arguments[static_cast<std::size_t>(index)] =
                runtime::decodeValue(scratch[static_cast<std::size_t>(index)], parameter);
        auto const done = call.mayYield(callerCode, [&] {
            return runtime::callHostFunction(
                store, *call.record().executor, host, context->moduleInstance, arguments, results);
        });
        if (!done)
        {
            // A host's exception unwinds from the dispatched call's site that took the host path (P5b D15).
            if (auto const* thrown = std::get_if<runtime::Thrown>(&done.error()))
                return unwound(call, *state, thrown->exception);
            return call.pending(done.error());
        }
        // The host may have added a wider host function, which generated code may call next, or a wider tag.
        coverHostScratch(*state, call.record());
        for (auto const [index, result]: core::views::enumerate(results))
            state->hostScratch[static_cast<std::size_t>(index)] = runtime::encodeValue(result);
    }
    catch (std::bad_alloc const&)
    {
        return call.pending(runtime::Abrupt { runtime::Trap { runtime::TrapCode::CallStackExhausted } });
    }
    return StubCall::done();
}

runtime::TypedHostResult runTypedContext(runtime::TypedHostFrame* frame,
                                         uint64_t cost,
                                         runtime::TypedHostBody body,
                                         void* data) noexcept
{
    // The frame is the execution state's own (ExecutionState::typedHostFrame); the adapter wrote the caller.
    auto* const state = reinterpret_cast<ExecutionState*>(reinterpret_cast<std::byte*>(frame)
                                                          - offsetof(ExecutionState, typedHostFrame));
    auto const* const context = static_cast<InstanceContext const*>(frame->caller);
    ISOLINE_PRECONDITION(context != nullptr);
    // CallHost's frame around the call, which the typed one shares: the budget settled while the host runs, a
    // stack switch below it kept, the exit frame spent however it ends.
    auto const exit = SpentExitFrame { *state };
    auto const call = StubCall { *state, RuntimeStub::CallHost };
    auto const& instanceCode = call.record().instanceCode;
    ISOLINE_INVARIANT(context->moduleInstance < instanceCode.size()
                      && instanceCode[context->moduleInstance] != nullptr);
    auto const done = call.mayYield(*instanceCode[context->moduleInstance], [&] {
        return runtime::callTypedHost(
            call.store(), *call.record().executor, context->moduleInstance, cost, body, data);
    });
    if (!done)
    {
        // A host's exception unwinds from the exit frame the host-call path recorded, as CallHost's does.
        if (auto const* thrown = std::get_if<runtime::Thrown>(&done.error()))
        {
            auto const resumed = unwound(call, *state, thrown->exception);
            return runtime::TypedHostResult { .status =
                                                  resumed.status == std::to_underlying(StubStatus::Resume)
                                                      ? runtime::TypedHostResumed
                                                      : runtime::TypedHostPending,
                                              .value = 0 };
        }
        std::ignore = call.pending(done.error());
        return runtime::TypedHostResult { .status = runtime::TypedHostPending, .value = 0 };
    }
    // The host may have added a wider host function, which generated code may call next, or a wider tag.
    coverHostScratch(*state, call.record());
    return runtime::TypedHostResult { .status = runtime::TypedHostContextReturned, .value = 0 };
}

std::expected<void, runtime::Abrupt> reenterChecked(ExecutionState& state,
                                                    runtime::BorrowedRoots& borrowed,
                                                    runtime::FuncAddr function,
                                                    std::span<runtime::Value const> args,
                                                    std::span<runtime::Value> results) noexcept
{
    // The adapter wrote the caller, as for a context callable's call.
    auto const* const context = static_cast<InstanceContext const*>(state.typedHostFrame.caller);
    ISOLINE_PRECONDITION(context != nullptr);
    // CallHost's frame around a host call, opened now, around the call back alone: the budget settled while
    // it runs and lent again after, the exit frame parked for the invocation around it, and the thread it
    // returns on synchronized. The exit frame stays the re-entry callable's call's, which spends it.
    auto const call = StubCall { state, RuntimeStub::CallHost };
    auto& store = call.store();
    auto const& instanceCode = call.record().instanceCode;
    ISOLINE_INVARIANT(context->moduleInstance < instanceCode.size()
                      && instanceCode[context->moduleInstance] != nullptr);
    return call.mayYield(*instanceCode[context->moduleInstance], [&] {
        // Counted as the embedder's host call it is, so that an exception the call back throws is pinned
        // (HostContext::pinBorrowed()).
        auto const counted = runtime::HostCallCount { store };
        auto host =
            runtime::HostContext { store, *call.record().executor, context->moduleInstance, &borrowed };
        return host.invoke(function, args, results);
    });
}

StubResult typedHostFailed(ExecutionState* state, InstanceContext const* /*context*/) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::TypedHostFailed };
    ISOLINE_PRECONDITION(call.record().abrupt.has_value());
    auto const abrupt = *call.record().abrupt;
    // A leaf takes no HostContext, so no exception of the store is its to throw: a Thrown it names, live or
    // not, is a HostFailure{ResultMismatch}, as a generic host function's of an exception the store does not
    // hold is (runtime::checkHostAbrupt()).
    if (std::holds_alternative<runtime::Thrown>(abrupt))
        return call.pending(runtime::Abrupt { runtime::HostFailure {
            .kind = runtime::HostFailureKind::ResultMismatch, .code = 0, .mismatch = std::nullopt } });
    return call.pending(abrupt);
}

StubResult floatRound(ExecutionState* state,
                      InstanceContext const* /*context*/,
                      uint64_t operation,
                      uint64_t bits) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::FloatRound };
    ISOLINE_INVARIANT(operation < FloatRoundTable.size());
    auto const& row = FloatRoundTable[static_cast<std::size_t>(operation)];
    if (row.width == RoundedFloat::F32)
        return StubCall::done(
            numerics::roundToIntegral(runtime::F32 { .bits = static_cast<uint32_t>(bits) }, row.rounding)
                .bits);
    return StubCall::done(numerics::roundToIntegral(runtime::F64 { .bits = bits }, row.rounding).bits);
}

namespace
{
    /// One fused multiply-add VectorFusedMultiplyAdd computes: the relaxed instruction whose fused choice it
    /// is.
    struct FusedMultiplyAddRow
    {
        compiler::FusedMultiplyAddOperation operation; ///< The operation; equal to the row's index.
        binary::Opcode opcode;                         ///< Its relaxed instruction.
    };

    /// Every VectorFusedMultiplyAdd operation, in compiler::FusedMultiplyAddOperation's order.
    constexpr auto FusedMultiplyAddTable = std::to_array<FusedMultiplyAddRow>({
        { compiler::FusedMultiplyAddOperation::F32x4Madd, binary::Opcode::F32x4RelaxedMadd },
        { compiler::FusedMultiplyAddOperation::F32x4Nmadd, binary::Opcode::F32x4RelaxedNmadd },
        { compiler::FusedMultiplyAddOperation::F64x2Madd, binary::Opcode::F64x2RelaxedMadd },
        { compiler::FusedMultiplyAddOperation::F64x2Nmadd, binary::Opcode::F64x2RelaxedNmadd },
    });

    /// The choice of RelaxedChoiceTable that is fused (R_fmadd = 1): choice 0 of every madd and nmadd.
    constexpr auto FusedChoice = uint8_t { 0 };

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: FusedMultiplyAddTable)
                if (static_cast<std::size_t>(row.operation) != index++
                    || numerics::relaxedChoiceRow(row.opcode, FusedChoice).parameter
                           != numerics::RelaxedParameter::Fmadd
                    || numerics::relaxedChoiceRow(row.opcode, FusedChoice).parameterValue != 1)
                    return false;
            return index == static_cast<std::size_t>(compiler::LastFusedMultiplyAddOperation) + 1;
        }(),
        "FusedMultiplyAddTable must hold one row per FusedMultiplyAddOperation, at the index of its "
        "enumerator, each of a fused choice");
} // namespace

StubResult vectorFusedMultiplyAdd(ExecutionState* state,
                                  InstanceContext const* /*context*/,
                                  uint64_t operation,
                                  uint64_t a,
                                  uint64_t b,
                                  uint64_t c) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::VectorFusedMultiplyAdd };
    ISOLINE_INVARIANT(operation < FusedMultiplyAddTable.size());
    auto const& row = FusedMultiplyAddTable[static_cast<std::size_t>(operation)];
    // The half in a vector's low lanes: each lane of a multiply-add is its own, so the zeros above it change
    // nothing of it.
    auto const operands = std::to_array<runtime::V128>({ runtime::V128 { .lanes = { a, 0 } },
                                                         runtime::V128 { .lanes = { b, 0 } },
                                                         runtime::V128 { .lanes = { c, 0 } } });
    return StubCall::done(numerics::evaluateRelaxed(row.opcode, FusedChoice, operands).lanes[0]);
}

StubResult vectorSwizzle(ExecutionState* state,
                         InstanceContext const* /*context*/,
                         uint64_t low,
                         uint64_t high,
                         uint64_t indices) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::VectorSwizzle };
    // The indices in the low lanes: each result byte is its own index's, so the zeros above change nothing.
    auto const swizzled = numerics::simdBinaryKernel(binary::Opcode::I8x16Swizzle)(
        runtime::V128 { .lanes = { low, high } }, runtime::V128 { .lanes = { indices, 0 } });
    return StubCall::done(swizzled.lanes[0]);
}

namespace
{
    /// memory.atomic.wait32 or wait64 of @p width bytes (atomicWait32(), atomicWait64()), as the interpreters
    /// run it: the checks, the AtomicWait poll, then the store's wait at the masked address (D9), whose
    /// compare load the mask keeps inside the memory under a mispredicted check.
    [[nodiscard]] StubResult atomicWaitOf(ExecutionState& state,
                                          InstanceContext const& context,
                                          RuntimeStub stub,
                                          uint8_t width,
                                          uint64_t memory,
                                          uint64_t address,
                                          uint64_t offset,
                                          uint64_t expected,
                                          uint64_t timeout) noexcept
    {
        auto const call = StubCall { state, stub };
        auto& instance = memoryAt(call, context, memory);
        auto const view = runtime::atomicMemoryOf(instance);
        auto const effective =
            runtime::checkAtomicAddress(runtime::AtomicAddressUse::Wait, view, address, offset, width);
        if (!effective)
            return call.finish(std::unexpected { effective.error() });
        // D7 step 2: the AtomicWait poll, a wait's only one, stays on every wait. Its row settles only on an
        // observed store or one whose waits suspend (Settles::WhenObservedOrSuspends): the poll is all a wait
        // charges, and on any other store it counts down the lent countdown as generated code's polls do, so
        // the settle and the lend are dropped.
        if (auto const polled = call.poll(runtime::PollSite::AtomicWait); !polled)
            return call.finish(std::unexpected { polled.error() });
        // The wait's checks trap on an unshared memory before this, so it has a shared one.
        static_assert(runtime::checksAddress(runtime::AtomicAddressUse::Wait, runtime::AtomicCheck::Sharing),
                      "memory.atomic.wait checks sharing, so that it never waits on an unshared memory");
        auto const wait = [&] {
            return call.store().atomicWait(*instance.shared(),
                                           runtime::maskedAtomicAddress(*effective, view, width),
                                           runtime::ExpectedValue { .value = expected, .widthBytes = width },
                                           static_cast<int64_t>(timeout));
        };
        // On a store whose waits suspend fibers (WaitPolicy::Suspend), the wait may switch the store's stack
        // as a host call does, so it keeps the stack's state across it; on any other it never does.
        auto const outcome = call.mayYieldHere()
                                 ? call.mayYield(*call.record().instanceCode[context.moduleInstance], wait)
                                 : wait();
        if (!outcome)
            return call.finish(std::unexpected { outcome.error() });
        return StubCall::done(
            uint64_t { runtime::WaitOutcomeTable[std::to_underlying(*outcome)].resultCode });
    }
} // namespace

StubResult atomicWait32(ExecutionState* state,
                        InstanceContext const* context,
                        uint64_t memory,
                        uint64_t address,
                        uint64_t offset,
                        uint64_t expected,
                        uint64_t timeout) noexcept
{
    return atomicWaitOf(*state,
                        *context,
                        RuntimeStub::AtomicWait32,
                        sizeof(uint32_t),
                        memory,
                        address,
                        offset,
                        expected,
                        timeout);
}

StubResult atomicWait64(ExecutionState* state,
                        InstanceContext const* context,
                        uint64_t memory,
                        uint64_t address,
                        uint64_t offset,
                        uint64_t expected,
                        uint64_t timeout) noexcept
{
    return atomicWaitOf(*state,
                        *context,
                        RuntimeStub::AtomicWait64,
                        sizeof(uint64_t),
                        memory,
                        address,
                        offset,
                        expected,
                        timeout);
}

StubResult atomicNotify(ExecutionState* state,
                        InstanceContext const* context,
                        uint64_t memory,
                        uint64_t address,
                        uint64_t offset,
                        uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::AtomicNotify };
    auto& instance = memoryAt(call, *context, memory);
    auto const view = runtime::atomicMemoryOf(instance);
    auto const effective = runtime::checkAtomicAddress(
        runtime::AtomicAddressUse::Notify, view, address, offset, uint32_t { sizeof(uint32_t) });
    if (!effective)
        return call.finish(std::unexpected { effective.error() });
    if (view.sharing != binary::Sharing::Shared)
        return StubCall::done(0);
    return StubCall::done(uint64_t { instance.shared()->waiters().notify(
        runtime::maskedAtomicAddress(*effective, view, sizeof(uint32_t)), static_cast<uint32_t>(count)) });
}

StubResult sharedMemoryFill(ExecutionState* state,
                            InstanceContext const* context,
                            uint64_t memory,
                            uint64_t destination,
                            uint64_t value,
                            uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::SharedMemoryFill };
    auto poll = call.granulePoll();
    auto const bytes = runtime::bytesNowOf(memoryAt(call, *context, memory));
    return call.finish(runtime::fillSharedBytes(bytes.data(),
                                                bytes.size(),
                                                destination,
                                                count,
                                                static_cast<uint8_t>(value),
                                                runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                poll));
}

StubResult sharedMemoryCopy(ExecutionState* state,
                            InstanceContext const* context,
                            uint64_t destinationMemory,
                            uint64_t sourceMemory,
                            uint64_t destination,
                            uint64_t source,
                            uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::SharedMemoryCopy };
    auto poll = call.granulePoll();
    auto const to = runtime::bytesNowOf(memoryAt(call, *context, destinationMemory));
    auto const from = runtime::bytesNowOf(memoryAt(call, *context, sourceMemory));
    return call.finish(runtime::copySharedBytes(from.data(),
                                                from.size(),
                                                source,
                                                to.data(),
                                                to.size(),
                                                destination,
                                                count,
                                                runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                poll));
}

uint64_t sharedMemoryCopyStored(ExecutionState* state, InstanceContext const* context) noexcept
{
    auto const& operands = state->stubOperands;
    return sharedMemoryCopy(state, context, operands[0], operands[1], operands[2], operands[3], operands[4])
        .status;
}

uint64_t memoryFillStored(ExecutionState* state, InstanceContext const* context) noexcept
{
    auto const& operands = state->stubOperands;
    return memoryFill(state, context, operands[0], operands[1], operands[2], operands[3]).status;
}

uint64_t sharedMemoryFillStored(ExecutionState* state, InstanceContext const* context) noexcept
{
    auto const& operands = state->stubOperands;
    return sharedMemoryFill(state, context, operands[0], operands[1], operands[2], operands[3]).status;
}

StubResult sharedMemoryInit(ExecutionState* state,
                            InstanceContext const* context,
                            uint64_t segment,
                            uint64_t memory,
                            uint64_t destination,
                            uint64_t source,
                            uint64_t count) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::SharedMemoryInit };
    auto const& data = itemAt(call.instance(*context).data, segment);
    auto const bytes = runtime::bytesNowOf(memoryAt(call, *context, memory));
    return call.finish(runtime::copySegmentToShared(data.value_or(std::span<std::byte const> {}),
                                                    source,
                                                    count,
                                                    bytes.data(),
                                                    bytes.size(),
                                                    destination,
                                                    runtime::TrapCode::OutOfBoundsMemoryAccess,
                                                    call.granulePoll()));
}

StubResult throwException(ExecutionState* state, InstanceContext const* context, uint64_t tag) noexcept
{
    auto const exit = SpentExitFrame { *state };
    auto const call = StubCall { *state, RuntimeStub::Throw };
    auto& store = call.store();
    auto const address = context->tags[tag];
    auto const& params = store.type(store.tag(address).typeId).params;
    ISOLINE_INVARIANT(params.size() <= state->hostScratchCapacity);
    try
    {
        // The payload decoded in a frame of its own, which is gone before the arena may collect: this one
        // stays under the collection, deep in the reserve (StackBounds.stubReserveCoversEveryStub).
        auto const exception = store.addException(address, thrownPayload(*state, params));
        if (!exception)
            return call.pending(runtime::Abrupt { exception.error() });
        return unwound(call, *state, *exception);
    }
    catch (std::bad_alloc const&)
    {
        // The payload's values, or the arena's slot, refused: a resource exhausted, as CallHost's refusal is.
        return call.pending(runtime::Abrupt { runtime::Trap { runtime::TrapCode::CallStackExhausted } });
    }
}

StubResult throwReference(ExecutionState* state,
                          InstanceContext const* /*context*/,
                          uint64_t reference) noexcept
{
    auto const exit = SpentExitFrame { *state };
    auto const call = StubCall { *state, RuntimeStub::ThrowReference };
    auto const ref = decodeReferenceWord(reference);
    if (ref.kind == runtime::RefKind::Null)
        return call.pending(runtime::Abrupt { runtime::Trap { runtime::TrapCode::NullExceptionReference } });
    // Validation typed it an exnref, and every exnref from a host is checked: its address is an exception's,
    // and a live one, as every root that holds it is one a sweep reads (compiled frames' through
    // CompiledRoots).
    ISOLINE_INVARIANT(call.store().isLiveException(ref.address));
    return unwound(call, *state, ref.address);
}

namespace
{
    /// The types of the operands GC instruction @p opcode of the instance's type @p type takes, in operand
    /// order (P20b): what AllocateObject and BulkArray decode the host scratch's cells by. A reference
    /// operand is decoded by its cell, whatever heap the type names (runtime::decodeValue()).
    [[nodiscard]] std::vector<binary::ValueType> aggregateOperandsOf(binary::SubType const& type,
                                                                     binary::Opcode opcode,
                                                                     uint32_t b)
    {
        using binary::Opcode;
        auto const reference = binary::ValueType { .kind = binary::ValueKind::Ref,
                                                   .heap = { .kind = binary::AbstractHeapType::Any } };
        auto const element = [&type] {
            return binary::unpackedType(std::get<binary::ArrayType>(type.composite).element.storage);
        };
        auto const fields = [&type] {
            auto operands = std::vector<binary::ValueType> {};
            for (auto const& field: std::get<binary::StructType>(type.composite).fields)
                operands.push_back(binary::unpackedType(field.storage));
            return operands;
        };
        // array.new_data and array.copy take stubs of their own, without an operand stack
        // (newDataArrayStub(), copyArrayStub()).
        switch (opcode)
        {
            case Opcode::StructNew: return fields();
            case Opcode::StructNewDefault: return {};
            case Opcode::ArrayNew: return { element(), binary::I32 };
            case Opcode::ArrayNewDefault: return { binary::I32 };
            case Opcode::ArrayNewFixed: return std::vector<binary::ValueType>(b, element());
            case Opcode::ArrayNewElem: return { binary::I32, binary::I32 };
            case Opcode::ArrayFill: return { reference, binary::I32, element(), binary::I32 };
            case Opcode::ArrayInitData:
            case Opcode::ArrayInitElem: return { reference, binary::I32, binary::I32, binary::I32 };
            default: break; // uncovered(stub-of-another-opcode)
        }
        Require(false); // uncovered(stub-of-another-opcode): translation calls these two alone
        return {};      // uncovered(stub-of-another-opcode)
    }

    /// Executes the GC instruction @p opcode of immediates @p a and @p b as the reference interpreter does,
    /// its operands decoded from the host scratch into a vector rooted while it runs, so that a collection
    /// the instruction's allocation runs rewrites them in place (D18; the scratch-cell root source of P20b
    /// Task 22's ruling 5).
    /// @return Its result's Ref word, 0 for one without; or its trap pending.
    [[nodiscard]] StubResult executeAggregateStub(StubCall const& call,
                                                  ExecutionState& state,
                                                  InstanceContext const& context,
                                                  uint64_t opcode,
                                                  uint64_t a,
                                                  uint64_t b) noexcept
    {
        auto& store = call.store();
        auto const& instance = call.instance(context);
        auto const instruction = binary::Instruction { .opcode = static_cast<binary::Opcode>(opcode),
                                                       .a = static_cast<uint32_t>(a),
                                                       .b = static_cast<uint32_t>(b) };
        // The operands' types, and their values, refused by the host's memory: a resource exhausted, as
        // CallHost's refusal is.
        auto const exhausted = runtime::Abrupt { runtime::Trap { runtime::TrapCode::CallStackExhausted } };
        auto types = std::vector<binary::ValueType> {};
        try
        {
            types = aggregateOperandsOf(
                store.subType(instance.types.at(instruction.a)), instruction.opcode, instruction.b);
        }
        catch (std::bad_alloc const&)
        {
            return call.pending(exhausted);
        }
        // The executor covered every GC instruction's operands (compiler::aggregateScratchCellsOf()).
        ISOLINE_INVARIANT(types.size() <= state.hostScratchCapacity);
        try
        {
            auto operands = std::vector<runtime::Value> {};
            operands.reserve(types.size() + 1);
            for (auto const [index, type]: core::views::enumerate(types))
                operands.push_back(
                    runtime::decodeValue(state.hostScratch[static_cast<std::size_t>(index)], type));
            auto roots =
                garbagecollection::VectorRoots<runtime::Value, garbagecollection::RootEncoding::ValueCell> {
                    operands
                };
            auto const registration =
                garbagecollection::RootSourceRegistration { store.rootSources(), roots };
            auto const executed = reference::executeAggregate(
                reference::AggregateMachine { .store = store, .instance = instance, .operands = operands },
                instruction);
            if (!executed)
                return call.pending(runtime::Abrupt { executed.error() });
            auto const word = operands.empty() ? uint64_t { 0 }
                                               : encodeReferenceWord(std::get<runtime::Ref>(operands.back()));
            return StubCall::done(word);
        }
        catch (std::bad_alloc const&)
        {
            return call.pending(exhausted);
        }
    }
} // namespace

namespace
{
    /// The i32 a host scratch cell holds: the low half of its first word (runtime::encodeWords()), read
    /// without decodeValue()'s Value, as a stub that knows its operands' types reads them.
    /// @param cell The cell.
    /// @return The i32's bits.
    [[nodiscard]] uint32_t scratchI32(runtime::RawValue const& cell) noexcept
    {
        return static_cast<uint32_t>(cell.words[0]);
    }

    /// The reference a host scratch cell holds (runtime::referenceOfWords()), in the form every engine stores
    /// it (checked, as decodeValue() checks it).
    /// @param cell The cell.
    /// @return The reference.
    [[nodiscard]] runtime::Ref scratchRef(runtime::RawValue const& cell) noexcept
    {
        auto const reference = runtime::referenceOfWords(cell.words[0], cell.words[1]);
        ISOLINE_PRECONDITION(runtime::isStoredForm(reference));
        return reference;
    }

    /// array.new_data of immediates @p a and @p b on its two operands in the host scratch, as
    /// executeAggregateStub() would execute it, without its operand stack: its operands are numbers, so its
    /// allocation roots nothing of them (reference::newDataArray()).
    /// @return The new array's Ref word; or its trap pending.
    [[nodiscard]] StubResult newDataArrayStub(StubCall const& call,
                                              ExecutionState const& state,
                                              InstanceContext const& context,
                                              uint64_t a,
                                              uint64_t b) noexcept
    {
        auto const scratch = std::span { state.hostScratch, state.hostScratchCapacity };
        // The executor covered array.new_data's operands (compiler::aggregateScratchCellsOf()).
        ISOLINE_INVARIANT(scratch.size() >= 2);
        auto const word = [&](std::size_t cell) {
            return scratchI32(scratch[cell]);
        };
        auto const made =
            reference::newDataArray(call.store(),
                                    call.instance(context),
                                    binary::Instruction { .opcode = binary::Opcode::ArrayNewData,
                                                          .a = static_cast<uint32_t>(a),
                                                          .b = static_cast<uint32_t>(b) },
                                    reference::ArrayNewDataOperands { .offset = word(0), .length = word(1) });
        if (!made)
            return call.pending(runtime::Abrupt { made.error() });
        return StubCall::done(encodeReferenceWord(*made));
    }
} // namespace

StubResult allocateObject(
    ExecutionState* state, InstanceContext const* context, uint64_t opcode, uint64_t a, uint64_t b) noexcept
{
    auto const exit = SpentExitFrame { *state };
    auto const call = StubCall { *state, RuntimeStub::AllocateObject };
    // array.new_data, whose operands are numbers, without the operand stack and its root source.
    if (static_cast<binary::Opcode>(opcode) == binary::Opcode::ArrayNewData)
        return newDataArrayStub(call, *state, *context, a, b);
    return executeAggregateStub(call, *state, *context, opcode, a, b);
}

namespace
{
    /// array.copy of immediates @p a and @p b on its five operands in the host scratch, as
    /// executeAggregateStub() would execute it, without its operand stack: it allocates nothing, so it roots
    /// nothing (reference::copyArray()).
    /// @return 0; or its trap pending.
    [[nodiscard]] StubResult copyArrayStub(StubCall const& call,
                                           ExecutionState const& state,
                                           InstanceContext const& context,
                                           uint64_t a,
                                           uint64_t b) noexcept
    {
        auto const scratch = std::span { state.hostScratch, state.hostScratchCapacity };
        // The executor covered array.copy's operands (compiler::aggregateScratchCellsOf()).
        ISOLINE_INVARIANT(scratch.size() >= 5);
        auto const word = [&](std::size_t cell) {
            return scratchI32(scratch[cell]);
        };
        auto const ref = [&](std::size_t cell) {
            return scratchRef(scratch[cell]);
        };
        auto const copied = reference::copyArray(call.store(),
                                                 call.instance(context),
                                                 binary::Instruction { .opcode = binary::Opcode::ArrayCopy,
                                                                       .a = static_cast<uint32_t>(a),
                                                                       .b = static_cast<uint32_t>(b) },
                                                 reference::ArrayCopyOperands { .destination = ref(0),
                                                                                .destinationOffset = word(1),
                                                                                .source = ref(2),
                                                                                .sourceOffset = word(3),
                                                                                .count = word(4) });
        if (!copied)
            return call.pending(runtime::Abrupt { copied.error() });
        return StubCall::done(0);
    }
} // namespace

StubResult bulkArray(
    ExecutionState* state, InstanceContext const* context, uint64_t opcode, uint64_t a, uint64_t b) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::BulkArray };
    // array.copy, which allocates nothing, without the operand stack and its root source.
    if (static_cast<binary::Opcode>(opcode) == binary::Opcode::ArrayCopy)
        return copyArrayStub(call, *state, *context, a, b);
    return executeAggregateStub(call, *state, *context, opcode, a, b);
}

StubResult castSlow(ExecutionState* state,
                    InstanceContext const* /*context*/,
                    uint64_t sub,
                    uint64_t super) noexcept
{
    auto const call = StubCall { *state, RuntimeStub::CastSlow };
    auto const& store = call.store();
    auto const isSubtype =
        store.isTypeSubtype(static_cast<runtime::TypeId>(sub), static_cast<runtime::TypeId>(super));
    return StubCall::done(isSubtype ? uint64_t { 1 } : uint64_t { 0 });
}

StubResult copyElements(ExecutionState* state,
                        InstanceContext const* /*context*/,
                        uint64_t destination,
                        uint64_t source,
                        uint64_t bytes) noexcept
{
    // A leaf of the code's own: no StubCall, as nothing here reads the store, polls or fails. The code
    // checked both ranges against the arrays' lengths and the heap's bound, and charged the step.
    auto* const base = state->gcHeap->base;
    std::memmove(base + destination, base + source, static_cast<std::size_t>(bytes));
    return StubCall::done();
}

} // namespace isoline::execution
