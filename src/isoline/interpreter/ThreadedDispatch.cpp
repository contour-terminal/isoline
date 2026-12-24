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

// The threaded dispatch of production code, whose function is ThreadedFunction.inc's. This is a file CMake
// compiles where the threaded probe passed (interpreter/CMakeLists.txt).

namespace isoline::interpreter
{

static_assert(std::is_same_v<Word, uint64_t>, "a header word is what Threaded.hpp computes");

// Production code holds no debug stop, and its function no label for one: an operation more there costs every
// guest. The function's own check of its labels keeps it so.
#define ISOLINE_INTERPRETER_DEBUG_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result)
#define ISOLINE_INTERPRETER_THREADED_NAME   threadedDispatch
#define ISOLINE_INTERPRETER_THREADED_BIAS   ThreadedHeaderBias
#define ISOLINE_INTERPRETER_THREADED_LABELS ProductionOperationCount
#include <isoline/interpreter/ThreadedFunction.inc>
#undef ISOLINE_INTERPRETER_THREADED_LABELS
#undef ISOLINE_INTERPRETER_THREADED_BIAS
#undef ISOLINE_INTERPRETER_THREADED_NAME
#undef ISOLINE_INTERPRETER_DEBUG_OPERATION

ThreadedPublication publishThreaded(ThreadedFunction dispatch, std::span<Word> scratch) noexcept
{
    auto made = ThreadedPublication {};
    static_cast<void>(dispatch(State {}, &made, nullptr));
    // Every operation the function runs has a label of its own, and its header word is no OperationId, so
    // that a header word names its operation under every dispatch (operationOfHeader()).
    auto const words = std::span { made.words }.first(scratch.size());
    std::ranges::copy(words, scratch.begin());
    std::ranges::sort(scratch);
    Require(std::ranges::adjacent_find(scratch) == scratch.end());
    Require(std::ranges::all_of(words, [](Word word) { return word >= OperationCount; }));
    Require(made.base != nullptr);
    return made;
}

namespace
{

    /// The production function's publication, made once, by a call that runs no code.
    ThreadedPublication const& publication() noexcept
    {
        static auto scratch = std::array<Word, ProductionOperationCount> {};
        static auto const published = publishThreaded(&threadedDispatch, scratch);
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

Exit runThreaded(State const& state) noexcept
{
    return threadedDispatch(state, nullptr, publication().base);
}

} // namespace isoline::interpreter
