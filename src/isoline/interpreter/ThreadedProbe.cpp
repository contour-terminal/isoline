// SPDX-License-Identifier: Apache-2.0
#include <cstdint>

#include <isoline/interpreter/Threaded.hpp>

// The file the threaded probe compiles (interpreter/CMakeLists.txt), with the target policy's flags and
// warnings as errors, -Wpedantic's among them: a label's address, a jump to one by its header word, and the
// dispatch function's attributes, spelled as ThreadedFunction.inc spells them. Never part of a build.

namespace isoline::interpreter::probe
{

ISOLINE_INTERPRETER_THREADED_FUNCTION int threadedProbe(int select) noexcept;

int threadedProbe(int select) noexcept
{
    auto const origin = threadedOrigin(static_cast<void const*>(__extension__ && base), ThreadedHeaderBias);
    auto const second = threadedHeaderWord(static_cast<void const*>(__extension__ && two),
                                           static_cast<void const*>(__extension__ && base),
                                           ThreadedHeaderBias);
    void* target = nullptr;
    if (select != 0)
        ISOLINE_INTERPRETER_THREADED_JUMP(target, origin, second);
base:
    return 1;
two:
    ISOLINE_INTERPRETER_THREADED_MARK(2);
    return 2;
}

} // namespace isoline::interpreter::probe
