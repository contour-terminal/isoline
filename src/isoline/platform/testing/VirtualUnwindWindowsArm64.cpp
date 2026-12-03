// SPDX-License-Identifier: Apache-2.0
// The Windows arm64 row of the test unwinder: RtlCaptureContext, then RtlLookupFunctionEntry and
// RtlVirtualUnwind per frame. arm64 has no trap flag a vectored handler could single-step with, so
// recordSteps() records nothing (UnwindExecuted's boundary case is x64's). What both Windows architectures
// share is VirtualUnwindWindows.cpp's.
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <tuple>
#include <utility>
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

    /// Unwinds @p context a frame at a time, until a frame's pc is @p stopAt (or 0) or @p maximumFrames
    /// frames were unwound, appending each frame unwound into to @p frames.
    void unwindInto(CONTEXT context,
                    uint64_t stopAt,
                    std::size_t maximumFrames,
                    std::vector<UnwoundFrame>& frames)
    {
        for ([[maybe_unused]] auto const step: std::views::iota(std::size_t { 0 }, maximumFrames))
        {
            auto const entry = unwindOnce(context);
            frames.push_back(frameOf(context, entry));
            if (context.Pc == stopAt || context.Pc == 0)
                break;
        }
    }

    /// What the breakpoint handler of a thread unwinds to and into.
    struct BreakpointUnwind
    {
        uint64_t stopAt = 0;           ///< Where the walk ends.
        std::size_t maximumFrames = 0; ///< How many frames it unwinds at most.
        std::vector<UnwoundFrame>
            frames;         ///< The frames unwound from the first breakpoint, reserved up front.
        uint32_t taken = 0; ///< How many breakpoints the handler took.
    };

    /// The unwind the calling thread's breakpoint handler fills. A vectored handler takes no context of its
    /// own, so this thread-local is the only way to reach it; unwindFromBreakpoint() sets and clears it
    /// around its body, and only the thread that set it handles breakpoints.
    thread_local BreakpointUnwind* breakpointUnwindOfThisThread = nullptr;

    /// The vectored handler: the first breakpoint of the unwinding thread is unwound from; each resumes at
    /// lr, as the leaf's ret the breakpoint replaced. Every other exception passes.
    LONG CALLBACK unwindAtBreakpoint(EXCEPTION_POINTERS* exception) noexcept
    {
        auto* const unwind = breakpointUnwindOfThisThread;
        if (unwind == nullptr || exception->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT)
            return EXCEPTION_CONTINUE_SEARCH;
        auto& context = *exception->ContextRecord;
        if (unwind->taken++ == 0)
            unwindInto(context, unwind->stopAt, unwind->maximumFrames, unwind->frames);
        context.Pc = context.Lr;
        return EXCEPTION_CONTINUE_EXECUTION;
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
    // The first unwind leaves this function: its caller's frame is the first one kept.
    std::ignore = unwindOnce(context);
    auto frames = std::vector<UnwoundFrame> {};
    if (context.Pc != stopAt && context.Pc != 0)
        unwindInto(context, stopAt, maximumFrames, frames);
    return frames;
}

std::vector<UnwoundFrame> unwindFromBreakpoint(void (*body)(void*),
                                               void* context,
                                               uint64_t stopAt,
                                               std::size_t maximumFrames)
{
    auto unwind =
        BreakpointUnwind { .stopAt = stopAt, .maximumFrames = maximumFrames, .frames = {}, .taken = 0 };
    // Reserved, so that the handler never allocates.
    unwind.frames.reserve(maximumFrames);
    breakpointUnwindOfThisThread = &unwind;
    auto* const handler = AddVectoredExceptionHandler(1, &unwindAtBreakpoint);
    body(context);
    if (handler != nullptr)
        RemoveVectoredExceptionHandler(handler);
    breakpointUnwindOfThisThread = nullptr;
    return std::move(unwind.frames);
}

std::vector<SteppedBoundary> recordSteps(
    void (*body)(void*), void* context, uint64_t /*begin*/, uint64_t /*end*/, std::size_t /*maximum*/)
{
    body(context);
    return {};
}

} // namespace isoline::platform::testing
