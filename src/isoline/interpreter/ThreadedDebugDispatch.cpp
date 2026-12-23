// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <span>
#include <type_traits>

#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>
#include <isoline/interpreter/Threaded.hpp>
#include <isoline/meta/Check.hpp>

// The threaded dispatch of debug code: ThreadedFunction.inc's function with the debug stop's label, apart
// from the production one (ThreadedDispatch.cpp), which that label would cost on every guest. This is a file
// CMake compiles where the threaded probe passed (interpreter/CMakeLists.txt).

namespace isoline::interpreter
{

#define ISOLINE_INTERPRETER_THREADED_NAME   threadedDebugDispatch
#define ISOLINE_INTERPRETER_THREADED_BIAS   ThreadedDebugHeaderBias
#define ISOLINE_INTERPRETER_THREADED_LABELS OperationCount
#include <isoline/interpreter/ThreadedFunction.inc>
#undef ISOLINE_INTERPRETER_THREADED_LABELS
#undef ISOLINE_INTERPRETER_THREADED_BIAS
#undef ISOLINE_INTERPRETER_THREADED_NAME

namespace
{

    /// The debug function's publication, made once, by a call that runs no code.
    ThreadedPublication const& debugPublication() noexcept
    {
        static auto scratch = std::array<Word, OperationCount> {};
        static auto const published = publishThreaded(&threadedDebugDispatch, scratch);
        return published;
    }

} // namespace

std::span<Word const> threadedDebugHeaderWords() noexcept
{
    return debugPublication().words;
}

Exit runThreadedDebug(State const& state) noexcept
{
    return threadedDebugDispatch(state, nullptr, debugPublication().base);
}

} // namespace isoline::interpreter
