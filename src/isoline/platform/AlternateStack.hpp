// SPDX-License-Identifier: Apache-2.0
#pragma once

// The calling thread's alternate signal stack: where a signal handler installed with SA_ONSTACK runs, so
// that Isoline's fault handler has room even when the thread's own stack is exhausted or its signal frame is
// large (AVX-512, AMX state). POSIX reaches sigaltstack (AlternateStackPosix.cpp); Windows delivers
// exceptions to a vectored handler on the faulting thread's stack and has no such stack
// (AlternateStackNone.cpp).

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>

#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform
{

/// A range of memory a thread's alternate signal stack occupies.
struct StackArea
{
    std::byte* base = nullptr; ///< Its lowest byte.
    uint64_t bytes = 0;        ///< Its size.

    /// Whether both are the same range.
    [[nodiscard]] constexpr bool operator==(StackArea const&) const noexcept = default;
};

/// A thread's alternate signal stack as the system holds it: where it is, and the flags it was installed
/// with, so that one Isoline replaced goes back exactly as it was.
struct AlternateStackSetting
{
    StackArea area {}; ///< Where it is; empty when none is installed.
    uint32_t flags =
        0; ///< The flags it was installed with beside the area (Linux's SS_AUTODISARM); 0 for none.

    /// Whether both are the same setting.
    [[nodiscard]] constexpr bool operator==(AlternateStackSetting const&) const noexcept = default;
};

/// What the calling thread has for an alternate signal stack.
enum class AlternateStackState : uint8_t
{
    None,      ///< None: a handler installed with SA_ONSTACK runs on the thread's own stack.
    Installed, ///< One is installed (Isoline's, a sanitizer's, a host runtime's).
    NotNeeded, ///< The system has no alternate signal stacks: faults reach a handler on the thread's stack.
};

/// The calling thread's alternate signal stack. Every call is about the calling thread.
class IAlternateStack
{
  public:
    virtual ~IAlternateStack() = default;

    /// What the calling thread has.
    [[nodiscard]] virtual AlternateStackState query() const noexcept = 0;

    /// Installs @p setting as the calling thread's alternate signal stack: Isoline's own with no flags, or
    /// the one it replaced, as current() reported it.
    /// @param setting Its area, of at least minimumBytes(), readable and writable, and its flags.
    /// @return Nothing; or the system's error number (EINVAL, ENOMEM, EPERM while running on it).
    [[nodiscard]] virtual std::expected<void, int> install(AlternateStackSetting setting) noexcept = 0;

    /// The calling thread's installed stack; an empty area when none is. Its flags are the ones it was
    /// installed with, never whether the thread runs on it now (SS_ONSTACK is not a setting).
    [[nodiscard]] virtual AlternateStackSetting current() const noexcept = 0;

    /// Disables the calling thread's alternate signal stack.
    /// @return Nothing; or the system's error number (EPERM while running on it).
    [[nodiscard]] virtual std::expected<void, int> disable() noexcept = 0;

    /// The smallest alternate signal stack a signal frame fits on, read at run time where the system
    /// reports it: the larger of the C library's MINSIGSTKSZ and the kernel's AT_MINSIGSTKSZ.
    [[nodiscard]] virtual uint64_t minimumBytes() const noexcept = 0;

    /// The calling thread, as a number that tells it from every other live thread. Read anew at every call,
    /// link-time optimization included: two calls around a fiber switch may answer for two threads.
    [[nodiscard]] virtual std::uintptr_t currentThread() const noexcept = 0;
};

/// The alternate signal stacks of this build's platform row (AlternateStack{Posix,None}.cpp), whose minimum
/// is read once from @p auxiliaryVector.
/// @param auxiliaryVector The process's auxiliary vector (makeSystemAuxiliaryVector()); not kept.
/// @return One; it holds no state but the minimum, so any number may live at once.
[[nodiscard]] std::unique_ptr<IAlternateStack> makeAlternateStack(IAuxiliaryVector const& auxiliaryVector);

/// The system's alternate signal stacks: makeAlternateStack() of the process's own auxiliary vector.
/// @return One.
[[nodiscard]] std::unique_ptr<IAlternateStack> makeSystemAlternateStack();

} // namespace isoline::platform
