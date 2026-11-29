// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <span>

#include <isoline/interpreter/Backends.hpp>

// The threaded dispatch's entry points where its probe did not pass (MSVC, which has no labels as values) and
// ThreadedDispatch.cpp is not compiled: no header words, and no code to run.

namespace isoline::interpreter
{

std::span<Word const> threadedHeaderWords() noexcept
{
    return {};
}

void const* threadedPublishedBase() noexcept
{
    return nullptr;
}

// uncovered-begin(threaded-unavailable)
Exit runThreaded(State const& /*state*/) noexcept
{
    // The interpreter runs only an available dispatch (Interpreter's constructor).
    core::unreachable();
}
// uncovered-end(threaded-unavailable)

} // namespace isoline::interpreter
