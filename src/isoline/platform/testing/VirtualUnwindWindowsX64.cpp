// SPDX-License-Identifier: Apache-2.0
// The Windows x64 row of the test unwinder: RtlCaptureContext, then RtlLookupFunctionEntry and
// RtlVirtualUnwind per frame; RaiseException under __try/__except; single steps (the trap flag) recorded by a
// vectored handler.
#include <core/Utils.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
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
    /// The registers of @p context, as an UnwoundFrame holds them.
    [[nodiscard]] UnwoundFrame frameOf(CONTEXT const& context, FunctionEntry entry) noexcept
    {
        auto frame =
            UnwoundFrame { .instructionPointer = context.Rip, .stackPointer = context.Rsp, .entry = entry };
        frame.general = { context.Rax, context.Rcx, context.Rdx, context.Rbx, context.Rsp, context.Rbp,
                          context.Rsi, context.Rdi, context.R8,  context.R9,  context.R10, context.R11,
                          context.R12, context.R13, context.R14, context.R15 };
        auto const xmm = std::span<M128A const> { &context.Xmm0, frame.floats.size() };
        for (auto const [index, saved]: core::views::enumerate(xmm))
            frame.floats[static_cast<std::size_t>(index)] = { saved.Low, static_cast<uint64_t>(saved.High) };
        return frame;
    }

    /// Unwinds @p context one step, in place: by its function entry, or as a leaf (the return address at
    /// rsp).
    /// @return How: whether the system found a function entry for its rip.
    [[nodiscard]] FunctionEntry unwindOnce(CONTEXT& context) noexcept
    {
        auto imageBase = DWORD64 { 0 };
        auto* const function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
        if (function == nullptr)
        {
            context.Rip = *reinterpret_cast<DWORD64 const*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
            return FunctionEntry::Leaf;
        }
        auto* handlerData = static_cast<void*>(nullptr);
        auto establisherFrame = DWORD64 { 0 };
        std::ignore = RtlVirtualUnwind(UNW_FLAG_NHANDLER,
                                       imageBase,
                                       context.Rip,
                                       function,
                                       &context,
                                       &handlerData,
                                       &establisherFrame,
                                       nullptr);
        return FunctionEntry::Found;
    }

    /// What recordSteps() records into, and the range it follows.
    struct Stepping
    {
        uint64_t begin = 0;                    ///< The range's start.
        uint64_t end = 0;                      ///< Its end.
        std::size_t maximum = 0;               ///< How many boundaries to record at most.
        std::vector<SteppedBoundary> recorded; ///< The boundaries, reserved up front.
    };

    /// The stepping the calling thread's handler records into. A vectored handler takes no context of its
    /// own, so this thread-local is the only way to reach it; recordSteps() sets and clears it around its
    /// body, and only the thread that set it records.
    thread_local Stepping* steppingOfThisThread = nullptr;

    /// The vectored handler: each single step of the stepping thread inside the range is recorded and the
    /// trap flag set again; the first one outside clears it. Every other exception passes.
    LONG CALLBACK recordStep(EXCEPTION_POINTERS* exception) noexcept
    {
        auto* const stepping = steppingOfThisThread;
        if (stepping == nullptr || exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
            return EXCEPTION_CONTINUE_SEARCH;
        auto& context = *exception->ContextRecord;
        auto const inside = context.Rip >= stepping->begin && context.Rip < stepping->end
                            && stepping->recorded.size() < stepping->maximum;
        if (!inside)
        {
            context.EFlags &= ~static_cast<DWORD>(TrapFlag);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        auto caller = context;
        auto const entry = unwindOnce(caller);
        stepping->recorded.push_back(
            SteppedBoundary { .at = frameOf(context, entry),
                              .stackTop = *reinterpret_cast<DWORD64 const*>(context.Rsp),
                              .caller = frameOf(caller, entry) });
        context.EFlags |= static_cast<DWORD>(TrapFlag);
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    /// The filter: continues @p code, counting it; searches on for any other.
    [[nodiscard]] int continueIf(DWORD raised, DWORD code, uint32_t& taken) noexcept
    {
        if (raised != code)
            return EXCEPTION_CONTINUE_SEARCH;
        ++taken;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
} // namespace

VirtualUnwinding virtualUnwinding() noexcept
{
    return VirtualUnwinding::Supported;
}

HostSystem hostSystem() noexcept
{
    static auto const system = [] {
        auto* const ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr ? HostSystem::Wine
                                                                                        : HostSystem::Native;
    }();
    return system;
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
        if (context.Rip == stopAt || context.Rip == 0)
            break;
    }
    return frames;
}

std::vector<SteppedBoundary> recordSteps(
    void (*body)(void*), void* context, uint64_t begin, uint64_t end, std::size_t maximum)
{
    auto stepping = Stepping { .begin = begin, .end = end, .maximum = maximum, .recorded = {} };
    // Reserved, so that the handler never allocates.
    stepping.recorded.reserve(maximum);
    steppingOfThisThread = &stepping;
    auto* const handler = AddVectoredExceptionHandler(1, &recordStep);
    body(context);
    if (handler != nullptr)
        RemoveVectoredExceptionHandler(handler);
    steppingOfThisThread = nullptr;
    return std::move(stepping.recorded);
}

uint32_t runUnderContinuingHandler(void (*body)(void*), void* context, uint32_t code)
{
    auto taken = uint32_t { 0 };
    __try
    {
        body(context);
    }
    __except (continueIf(GetExceptionCode(), static_cast<DWORD>(code), taken))
    {
    }
    return taken;
}

void raiseContinuable(uint32_t code)
{
    RaiseException(static_cast<DWORD>(code), 0, 0, nullptr);
}

} // namespace isoline::platform::testing
