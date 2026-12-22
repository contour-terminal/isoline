// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include <isoline/interpreter/TailCall.hpp>

namespace isoline::interpreter
{

namespace
{

    /// The debug stop's handler: goes on where the debugger did not ask for the stop, and leaves one it asked
    /// for to handler<OperationId::DebugStop>, which tests it again. That one makes a stack frame for the
    /// call it holds, before its test; this one holds no call but tail calls, so the stop that debug code
    /// runs before every instruction needs no frame.
    Exit idleDebugStop(Word const* pc,
                       Slot* fp,
                       Context* context,
                       std::byte* memory0,
                       uint64_t memory0Size,
                       uint64_t stepsLeft)
    {
        if (isStopAskedFor(*context, pc)) [[unlikely]]
            ISOLINE_INTERPRETER_MUSTTAIL return handler<OperationId::DebugStop>(
                pc, fp, context, memory0, memory0Size, stepsLeft);
        context->lastStop = pc;
        pc += operationRow(OperationId::DebugStop).words;
        ISOLINE_INTERPRETER_MUSTTAIL return std::bit_cast<Handler>(*pc)(
            pc, fp, context, memory0, memory0Size, stepsLeft);
    }

} // namespace

std::array<Handler, OperationCount> const& debugHandlers() noexcept
{
    static constexpr auto Handlers = [] {
        auto handlers = familyHandlers<OperationFamily::Debug>();
        std::ranges::replace(
            handlers, Handler { &handler<OperationId::DebugStop> }, Handler { &idleDebugStop });
        return handlers;
    }();
    return Handlers;
}

} // namespace isoline::interpreter
