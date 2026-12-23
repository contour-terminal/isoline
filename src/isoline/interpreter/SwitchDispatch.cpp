// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <array>

#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>

namespace isoline::interpreter
{

// Production code holds no debug stop, and its loop no code for one: an operation more there costs every
// guest.
#define ISOLINE_INTERPRETER_DEBUG_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result)

namespace
{
    /// The operations the loop has a case for: the rows Operations.def expands to in this file.
    constexpr auto LoopOperations = std::to_array<OperationId>({
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) OperationId::Name,
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION
    });
    static_assert(LoopOperations.size() == ProductionOperationCount,
                  "a case per operation but the debug stop");
} // namespace

// The case of every row of Operations.def, defined outside the loop so that only the rows are inside it.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    case OperationId::Name:                                                                \
        flow = placedOperation<OperationId::Name, &OperationFamilyRow::inSwitch>(state);   \
        break;

// The debug stop's row: only debug code holds one, which runSwitchDebug() runs. Where header words are
// trusted (CMakeLists.txt), its label stands for every word that names no operation, so that the compiler
// checks no range on every operation. LoopOperations' assertion above holds the cases complete, which a
// default hides from the compiler's own warning.
#undef ISOLINE_INTERPRETER_DEBUG_OPERATION
#ifdef ISOLINE_INTERPRETER_TRUSTED_HEADER_WORDS
    #define ISOLINE_INTERPRETER_DEBUG_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
        default: core::unreachable(); // uncovered(debug-stop)
#else
    #define ISOLINE_INTERPRETER_DEBUG_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
        case OperationId::Name: core::unreachable(); // uncovered(debug-stop)
#endif

Exit runSwitch(State const& entry) noexcept
{
    // The registers in a local of the loop's own, not the caller's State: through the reference Clang would
    // store pc to that memory and load pc and fp from it on every operation; a local's fields it keeps in
    // registers.
    auto state = entry;
    while (true)
    {
        auto flow = Flow::Continue;
        switch (static_cast<OperationId>(*state.pc))
        {
#include <isoline/interpreter/Operations.def>
        }
        if (flow != Flow::Continue) [[unlikely]]
            return exitWith(*state.context, state.stepsLeft, flow);
    }
}

#undef ISOLINE_INTERPRETER_OPERATION
#undef ISOLINE_INTERPRETER_DEBUG_OPERATION

} // namespace isoline::interpreter
