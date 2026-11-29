// SPDX-License-Identifier: Apache-2.0
// The Windows x64 row of the test unwinder: RtlCaptureContext, then RtlLookupFunctionEntry and
// RtlVirtualUnwind per frame; RaiseException under __try/__except.
#include <core/Utils.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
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

__declspec(noinline) std::vector<UnwoundFrame> unwindFromHere(uint64_t stopAt, std::size_t maximumFrames)
{
    auto context = CONTEXT {};
    RtlCaptureContext(&context);
    auto frames = std::vector<UnwoundFrame> {};
    // The first unwind leaves this function: its caller's frame is the first one kept.
    for (auto const step: std::views::iota(std::size_t { 0 }, maximumFrames + 1))
    {
        auto imageBase = DWORD64 { 0 };
        auto* const function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
        auto entry = FunctionEntry::Leaf;
        if (function == nullptr)
        {
            context.Rip = *reinterpret_cast<DWORD64 const*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
        }
        else
        {
            entry = FunctionEntry::Found;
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
        }
        if (step != 0)
            frames.push_back(frameOf(context, entry));
        if (context.Rip == stopAt || context.Rip == 0)
            break;
    }
    return frames;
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
