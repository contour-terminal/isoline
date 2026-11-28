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

// The threaded dispatch: direct threading by labels as values. One function holds every operation's body, as
// the switch loop runs it (placedOperation()), each behind a label of its own and ending in a jump to the
// label of the operation that runs next, which its header word names by the label's offset from the
// function's base label. This is the file CMake compiles where the threaded probe passed
// (interpreter/CMakeLists.txt).

namespace isoline::interpreter
{

static_assert(std::is_same_v<Word, uint64_t>, "a header word is what Threaded.hpp computes");

ISOLINE_INTERPRETER_THREADED_FUNCTION Exit threadedDispatch(State state,
                                                            ThreadedHeaderWords* publish) noexcept
{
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
            (*publish)[index] = threadedHeaderWord(labels[index], base);
        return Exit::Returned;
    }

    auto const origin = threadedOrigin(static_cast<void const*>(__extension__ && dispatchBase));
    // One for every operation, as the switch loop's: a local per label would take a slot each in an
    // unoptimized or sanitized build, hundreds of them in the frame a host re-entry nests.
    auto flow = Flow::Continue;
    void* target = nullptr;
dispatchBase:
    if (flow != Flow::Continue) [[unlikely]]
        return exitOf(flow);
    ISOLINE_INTERPRETER_THREADED_JUMP(target, origin, *state.pc);

// The end of every operation's body: where the build optimizes, the check of its flow and its own jump to the
// next operation's label; where it does not, a jump to the base label's, which checks and jumps for every
// operation, as every value of a label's own check and jump would take a stack slot of its own, at every
// label (8 KiB in all under ASan, in the frame a host re-entry nests).
#ifdef __OPTIMIZE__
    #define ISOLINE_INTERPRETER_THREADED_NEXT    \
        if (flow != Flow::Continue) [[unlikely]] \
            return exitOf(flow);                 \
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

std::span<Word const> threadedHeaderWords() noexcept
{
    static auto const words = [] {
        auto published = ThreadedHeaderWords {};
        static_cast<void>(threadedDispatch(State {}, &published));
        // Every operation has a label of its own, and its header word is no OperationId, so that a header
        // word names its operation under every dispatch (operationOfHeader()).
        auto sorted = published;
        std::ranges::sort(sorted);
        Require(std::ranges::adjacent_find(sorted) == sorted.end());
        Require(std::ranges::all_of(published, [](Word word) { return word >= OperationCount; }));
        return published;
    }();
    return words;
}

Exit runThreaded(State state) noexcept
{
    return threadedDispatch(state, nullptr);
}

} // namespace isoline::interpreter
