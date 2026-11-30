// SPDX-License-Identifier: Apache-2.0
// The Windows arm64 row of the test unwinder: RtlCaptureContext, then RtlLookupFunctionEntry and
// RtlVirtualUnwind per frame. arm64 has no trap flag a vectored handler could single-step with, so
// recordSteps() records nothing (UnwindExecuted's boundary case is x64's). What both Windows architectures
// share is VirtualUnwindWindows.cpp's.
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <tuple>
#include <vector>

#include <isoline/platform/testing/VirtualUnwind.hpp>

// windows.h defines min and max as macros, which break std::numeric_limits<…>::max() and std::min
// wherever they follow it; NOMINMAX leaves them out.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform::testing
{

namespace
{
    /// The registers of @p context, as an UnwoundFrame holds them: x0–x28, fp, lr; v0–v31.
    [[nodiscard]] UnwoundFrame frameOf(CONTEXT const& context, FunctionEntry entry) noexcept
    {
        auto frame =
            UnwoundFrame { .instructionPointer = context.Pc, .stackPointer = context.Sp, .entry = entry };
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 29 }))
            frame.general[index] = context.X[index];
        frame.general[29] = context.Fp;
        frame.general[30] = context.Lr;
        for (auto const index: std::views::iota(std::size_t { 0 }, frame.floats.size()))
            frame.floats[index] = { context.V[index].Low, static_cast<uint64_t>(context.V[index].High) };
        return frame;
    }

    /// Unwinds @p context one step, in place: by its function entry, or as a leaf (the return address in
    /// lr).
    /// @return How: whether the system found a function entry for its pc.
    [[nodiscard]] FunctionEntry unwindOnce(CONTEXT& context) noexcept
    {
        auto imageBase = DWORD64 { 0 };
        auto* const function = RtlLookupFunctionEntry(context.Pc, &imageBase, nullptr);
        if (function == nullptr)
        {
            context.Pc = context.Lr;
            return FunctionEntry::Leaf;
        }
        auto* handlerData = static_cast<void*>(nullptr);
        auto establisherFrame = DWORD64 { 0 };
        std::ignore = RtlVirtualUnwind(UNW_FLAG_NHANDLER,
                                       imageBase,
                                       context.Pc,
                                       function,
                                       &context,
                                       &handlerData,
                                       &establisherFrame,
                                       nullptr);
        return FunctionEntry::Found;
    }
} // namespace

VirtualUnwinding virtualUnwinding() noexcept
{
    return VirtualUnwinding::Supported;
}

__declspec(noinline) std::vector<UnwoundFrame> unwindFromHere(uint64_t stopAt, std::size_t maximumFrames)
{
    auto context = CONTEXT {};
    RtlCaptureContext(&context);
    auto frames = std::vector<UnwoundFrame> {};
    // The first unwind leaves this function: its caller's frame is the first one kept.
    for (auto const step: std::views::iota(std::size_t { 0 }, maximumFrames + 1))
    {
        auto const entry = unwindOnce(context);
        if (step != 0)
            frames.push_back(frameOf(context, entry));
        if (context.Pc == stopAt || context.Pc == 0)
            break;
    }
    return frames;
}

std::vector<SteppedBoundary> recordSteps(
    void (*body)(void*), void* context, uint64_t /*begin*/, uint64_t /*end*/, std::size_t /*maximum*/)
{
    body(context);
    return {};
}

} // namespace isoline::platform::testing
