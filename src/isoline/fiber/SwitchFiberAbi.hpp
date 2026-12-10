// SPDX-License-Identifier: Apache-2.0
#pragma once
// The Switch fiber backend's assembly ABI (SwitchX86_64.S, SwitchArm64.S): what SwitchFiber.cpp drives, and
// what isoline-benchmark-fiber-switch times bare, without a Fiber around it (benchmarks/FiberSwitch.cpp).
// Private: never installed. Its functions exist only where the configure compiles the Switch backend
// (FiberBackendChoice.hpp's HostFiberBackend), so a caller outside SwitchFiber.cpp reaches them only from
// code that is discarded elsewhere.

#include <cstddef>
#include <cstdint>

#include <isoline/fiber/FiberBackend.hpp>

namespace isoline::fiber
{

/// One execution's saved state, as the assembly keeps it: its stack pointer (the callee-saved registers lie
/// above it) and its shadow-stack pointer (x86-64: the SSP, a restore token 8 bytes below it; arm64: the
/// address of a cap token; 0 where the process runs on no shadow stack).
struct SwitchFrame
{
    std::uintptr_t stackPointer = 0;       ///< Where its callee-saved registers lie.
    std::uintptr_t shadowStackPointer = 0; ///< Where its shadow stack's token lies.
};

static_assert(offsetof(SwitchFrame, stackPointer) == 0 && offsetof(SwitchFrame, shadowStackPointer) == 8,
              "the assembly reads SwitchFrame at these offsets");

/// What a fresh stack runs, isolineFiberMain's argument: main(argument), then the last switch from @c fiber
/// to
/// @c resumer.
struct SwitchEntry
{
    FiberMain main = nullptr;             ///< What the fiber runs.
    void* argument = nullptr;             ///< Its argument.
    SwitchFrame* fiber = nullptr;         ///< Where the fiber's execution is saved by its last switch.
    SwitchFrame const* resumer = nullptr; ///< The execution its last switch resumes.
};

} // namespace isoline::fiber

extern "C"
{
    /// Saves the running execution in @p save and resumes the one @p load describes.
    /// @param save Where the running execution's state goes.
    /// @param load The execution to resume, which a switch saved.
    void isolineFiberSwitch(isoline::fiber::SwitchFrame* save,
                            isoline::fiber::SwitchFrame const* load) noexcept;

    /// Saves the running execution in @p save and enters the fresh stack @p load describes, at its top: it
    /// runs isolineFiberMain(@p entry) there.
    /// @param save Where the running execution's state goes.
    /// @param load The fresh stack's top and its shadow stack's first pointer.
    /// @param entry isolineFiberMain's argument; must outlive the fiber.
    void isolineFiberStart(isoline::fiber::SwitchFrame* save,
                           isoline::fiber::SwitchFrame const* load,
                           isoline::fiber::SwitchEntry const* entry) noexcept;

    /// The fiber's first C++ frame (SwitchFiber.cpp): runs the entry's main, then switches out for the last
    /// time.
    /// @param argument The SwitchEntry.
    [[noreturn]] void isolineFiberMain(void* argument) noexcept;
}
