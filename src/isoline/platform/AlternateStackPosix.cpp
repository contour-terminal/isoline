// SPDX-License-Identifier: Apache-2.0
// The POSIX row: sigaltstack(2) on the calling thread.

#include <algorithm>
#include <bit>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>

#include <pthread.h>

#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/AuxiliaryVector.hpp>

namespace isoline::platform
{

namespace
{
    static_assert(sizeof(pthread_t) == sizeof(std::uintptr_t), "a thread is a word on every POSIX row");

    /// pthread_self(), called through a pointer the optimizer must load at every call: glibc declares it
    /// const, so that once link-time optimization devirtualizes and inlines currentThread(), two reads
    /// around a host call that switched fibers (the CallHost stub's) could fold into one, and a fiber resumed
    /// on another thread would go unseen.
    pthread_t (*const volatile threadSelf)() = &pthread_self;

    /// The calling thread's sigaltstack, or nothing when the system refuses to report it.
    [[nodiscard]] std::expected<stack_t, int> installedStack() noexcept
    {
        auto stack = stack_t {};
        if (sigaltstack(nullptr, &stack) != 0)
            return std::unexpected { errno }; // uncovered(sigaltstack-query-refused)
        return stack;
    }

    class PosixAlternateStack final: public IAlternateStack
    {
      public:
        explicit PosixAlternateStack(uint64_t minimumBytes) noexcept: _minimumBytes { minimumBytes } {}

        [[nodiscard]] AlternateStackState query() const noexcept override
        {
            auto const stack = installedStack();
            if (!stack || (stack->ss_flags & SS_DISABLE) != 0)
                return AlternateStackState::None;
            return AlternateStackState::Installed;
        }

        [[nodiscard]] std::expected<void, int> install(AlternateStackSetting setting) noexcept override
        {
            auto stack = stack_t {};
            stack.ss_sp = setting.area.base;
            stack.ss_size = static_cast<std::size_t>(setting.area.bytes);
            stack.ss_flags = static_cast<int>(setting.flags);
            if (sigaltstack(&stack, nullptr) != 0)
                return std::unexpected { errno };
            return {};
        }

        [[nodiscard]] AlternateStackSetting current() const noexcept override
        {
            auto const stack = installedStack();
            if (!stack || (stack->ss_flags & SS_DISABLE) != 0)
                return {};
            // SS_ONSTACK says the thread runs on it now, which is no flag to install it with.
            return AlternateStackSetting { .area = StackArea { .base = static_cast<std::byte*>(stack->ss_sp),
                                                               .bytes = stack->ss_size },
                                           .flags = static_cast<uint32_t>(stack->ss_flags & ~SS_ONSTACK) };
        }

        [[nodiscard]] std::expected<void, int> disable() noexcept override
        {
            // POSIX ignores the area of a disabling stack_t, but macOS refuses one smaller than MINSIGSTKSZ
            // (ENOMEM) all the same: it is given the system's minimum.
            auto stack = stack_t {};
            stack.ss_size = static_cast<std::size_t>(_minimumBytes);
            stack.ss_flags = SS_DISABLE;
            if (sigaltstack(&stack, nullptr) != 0)
                return std::unexpected { errno }; // uncovered(sigaltstack-disable-refused)
            return {};
        }

        [[nodiscard]] uint64_t minimumBytes() const noexcept override { return _minimumBytes; }

        [[nodiscard]] std::uintptr_t currentThread() const noexcept override
        {
            return std::bit_cast<std::uintptr_t>(threadSelf());
        }

      private:
        uint64_t _minimumBytes; ///< max(MINSIGSTKSZ, AT_MINSIGSTKSZ), read at construction.
    };
} // namespace

std::unique_ptr<IAlternateStack> makeAlternateStack(IAuxiliaryVector const& auxiliaryVector)
{
    // glibc's MINSIGSTKSZ is sysconf(_SC_MINSIGSTKSZ), which reads AT_MINSIGSTKSZ itself; musl's is a
    // constant, which AT_MINSIGSTKSZ exceeds on a processor with large register state (AMX, SME).
    return std::make_unique<PosixAlternateStack>(
        std::max(static_cast<uint64_t>(MINSIGSTKSZ), auxiliaryVector.minimumSignalStackBytes()));
}

std::unique_ptr<IAlternateStack> makeSystemAlternateStack()
{
    return makeAlternateStack(*makeSystemAuxiliaryVector());
}

} // namespace isoline::platform
