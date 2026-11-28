// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>
#include <isoline/interpreter/Threaded.hpp>
#include <isoline/meta/Check.hpp>

// The threaded dispatch: direct threading by labels as values. One function holds every operation's body, as
// the switch loop runs it (placedOperation()), each behind a label of its own and ending in a jump to the
// label of the operation that runs next, which its header word names by the label's offset from the
// function's base label. This is the file CMake compiles where the threaded probe passed
// (interpreter/CMakeLists.txt).

namespace isoline::interpreter
{

static_assert(std::is_same_v<Word, uint64_t>, "a header word is what Threaded.hpp computes");

ISOLINE_INTERPRETER_THREADED_FUNCTION Exit threadedDispatch(State entry,
                                                            ThreadedPublication* publish,
                                                            void const* publishedBase) noexcept
{
    // The registers in a local of the function's own, not the parameter, as the switch loop keeps them
    // (SwitchDispatch.cpp): Clang keeps a by-value parameter passed in memory in that memory.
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
        static_assert(std::size(labels) == OperationCount, "a label per operation");
        auto const* const base = static_cast<void const*>(__extension__ && dispatchBase);
        for (auto const index: std::views::iota(std::size_t { 0 }, OperationCount))
            publish->words[index] = threadedHeaderWord(labels[index], base);
        publish->base = base;
        return Exit::Returned;
    }

    // The copy that published the header words, which are offsets from its base label (Backends.hpp).
    auto const* const base = static_cast<void const*>(__extension__ && dispatchBase);
    ISOLINE_INVARIANT(base == publishedBase);
    auto const origin = threadedOrigin(base);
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
    flow = placedOperation<OperationId::Name>(state);                                      \
    ISOLINE_INTERPRETER_THREADED_NEXT;
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
#undef ISOLINE_INTERPRETER_THREADED_NEXT
}

namespace
{

    /// The threaded dispatch's publication, made once, by a call that runs no code.
    ThreadedPublication const& publication() noexcept
    {
        static auto const published = [] {
            auto made = ThreadedPublication {};
            static_cast<void>(threadedDispatch(State {}, &made, nullptr));
            // Every operation has a label of its own, and its header word is no OperationId, so that a header
            // word names its operation under every dispatch (operationOfHeader()).
            // Sorted in static storage: a second array of every word would take the frame past 4 KiB
            // (-Wframe-larger-than), and the heap may refuse, which this noexcept first lowering under an
            // embedder's allocation limit cannot report (MemoryBounds.loadReportsHostMemoryExhaustion
            // terminated under GCC 14, whose builds lower for Threaded).
            static auto sorted = std::array<Word, OperationCount> {};
            std::ranges::copy(made.words, sorted.begin());
            std::ranges::sort(sorted);
            Require(std::ranges::adjacent_find(sorted) == sorted.end());
            Require(std::ranges::all_of(made.words, [](Word word) { return word >= OperationCount; }));
            Require(made.base != nullptr);
            return made;
        }();
        return published;
    }

} // namespace

std::span<Word const> threadedHeaderWords() noexcept
{
    return publication().words;
}

void const* threadedPublishedBase() noexcept
{
    return publication().base;
}

Exit runThreaded(State state) noexcept
{
    return threadedDispatch(state, nullptr, publication().base);
}

} // namespace isoline::interpreter
