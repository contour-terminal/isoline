// SPDX-License-Identifier: Apache-2.0
//
// The threaded dispatch's function: direct threading by labels as values. One function holds every
// operation's body, as the switch loop runs it (placedOperation()), each behind a label of its own and ending
// in a jump to the label of the operation that runs next, which its header word names by the label's offset
// from the function's base label.
//
// Its text, once for the function that runs production code (ThreadedDispatch.cpp) and once for the one that
// runs debug code (ThreadedDebugDispatch.cpp). It has no include guard; each includer includes it in
// namespace isoline::interpreter and defines:
//
// ISOLINE_INTERPRETER_THREADED_NAME    the function's name, declared in Backends.hpp.
// ISOLINE_INTERPRETER_THREADED_BIAS    what its header words add to their labels' offsets (Threaded.hpp).
// ISOLINE_INTERPRETER_THREADED_LABELS  the number of operations it has a label for.
//
// and ISOLINE_INTERPRETER_DEBUG_OPERATION, empty, where it has none for the debug stop (Operations.def).

ISOLINE_INTERPRETER_THREADED_FUNCTION Exit ISOLINE_INTERPRETER_THREADED_NAME(
    State const& entry, ThreadedPublication* publish, void const* publishedBase) noexcept
{
    // The registers in a local of the function's own, not the caller's State, as the switch loop keeps them
    // (SwitchDispatch.cpp).
    auto state = entry;
    if (publish != nullptr) [[unlikely]]
    {
        // The labels by OperationId, in one table rather than an expression per operation, whose every value
        // an unoptimized build would give a stack slot of its own. A label's address kept in a static also
        // keeps GCC from copying the function (GCC's manual, "Labels as Values").
        static void const* const labels[] = {
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    static_cast<void const*>(__extension__ && operation##Name),
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
        };
        static_assert(std::size(labels) == ISOLINE_INTERPRETER_THREADED_LABELS,
                      "a label per operation of the code the function runs, and no other");
        auto const* const base = static_cast<void const*>(__extension__ && dispatchBase);
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size(labels)))
            publish->words[index] =
                threadedHeaderWord(labels[index], base, ISOLINE_INTERPRETER_THREADED_BIAS);
        publish->base = base;
        return Exit::Returned;
    }

    // The copy that published the header words, which are offsets from its base label (Backends.hpp).
    auto const* const base = static_cast<void const*>(__extension__ && dispatchBase);
    ISOLINE_INVARIANT(base == publishedBase);
    auto const origin = opaqueOrigin(threadedOrigin(base, ISOLINE_INTERPRETER_THREADED_BIAS));
    // One for every operation, as the switch loop's: a local per label would take a slot each in an
    // unoptimized or sanitized build, hundreds of them in the frame a host re-entry nests.
    auto flow = Flow::Continue;
    void* target = nullptr;
dispatchBase:
    if (flow != Flow::Continue) [[unlikely]]
        return exitWith(*state.context, state.stepsLeft, flow);
    ISOLINE_INTERPRETER_THREADED_JUMP(target, origin, *state.pc);

// The end of every operation's body: where the build optimizes, the check of its flow and its own jump to the
// next operation's label; where it does not, a jump to the base label's, which checks and jumps for every
// operation, as every value of a label's own check and jump would take a stack slot of its own, at every
// label (8 KiB in all under ASan, in the frame a host re-entry nests).
#ifdef __OPTIMIZE__
    #define ISOLINE_INTERPRETER_THREADED_NEXT                       \
        if (flow != Flow::Continue) [[unlikely]]                    \
            return exitWith(*state.context, state.stepsLeft, flow); \
        ISOLINE_INTERPRETER_THREADED_PIN(state.pc);                 \
        ISOLINE_INTERPRETER_THREADED_JUMP(target, origin, *state.pc)
#else
    #define ISOLINE_INTERPRETER_THREADED_NEXT __extension__({ goto*(__extension__ && dispatchBase); })
#endif

// Each operation's label, marked as its own, and body, then the jump to the next one's. The OperationIds are
// cast, not std::to_underlying()'d: a call per operation would take a stack slot each in an unoptimized
// build.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    operation##Name:                                                                       \
        ISOLINE_INTERPRETER_THREADED_MARK(                                                 \
            static_cast<std::underlying_type_t<OperationId>>(OperationId::Name));          \
    flow = placedOperation<OperationId::Name, &OperationFamilyRow::inThreaded>(state);     \
    ISOLINE_INTERPRETER_THREADED_NEXT;
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
#undef ISOLINE_INTERPRETER_THREADED_NEXT
}
