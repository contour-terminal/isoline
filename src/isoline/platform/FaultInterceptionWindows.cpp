// SPDX-License-Identifier: Apache-2.0
// The Windows fault interception: the first vectored exception handler, which looks at access violations
// alone and returns every exception it does not resume to the next handler, so chaining is the system's.

#include <atomic>
#include <cstdint>
#include <expected>
#include <mutex>

#include <isoline/platform/FaultCodes.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/Immortal.hpp>
#include <isoline/platform/NativeFaultContext.hpp>
#include <isoline/platform/ThisPlatform.hpp>

// windows.h defines min and max as macros otherwise.
#define NOMINMAX
#include <windows.h>

namespace isoline::platform
{

namespace
{
    // The table's numbers are Windows' own (FaultCodes.hpp).
    static_assert(detail::WindowsAccessViolation == static_cast<int>(EXCEPTION_ACCESS_VIOLATION));
    static_assert(faultKindOf(OperatingSystem::Windows, static_cast<int>(EXCEPTION_IN_PAGE_ERROR), 0)
                  == FaultKind::Other);

    /// The interception's state, in static storage that is never freed.
    struct Interception
    {
        std::atomic<FaultEntry> entry { nullptr }; ///< What an access violation reaches first.
        void* handler = nullptr; ///< AddVectoredExceptionHandler's handle; the writers' alone.
        std::mutex writers;      ///< Serializes install() and uninstall().
    };

    Interception& interception() noexcept
    {
        // A signature we do not own: a vectored handler receives no user pointer, so its state is a global.
        // Never destroyed, like the interception that reads it: a fault handler a static holds may
        // uninstall during exit, after a function-local static made later would be gone.
        static auto instance = Immortal<Interception> {};
        return instance.value;
    }

    /// The installed handler.
    LONG CALLBACK handleException(EXCEPTION_POINTERS* exception) noexcept
    {
        auto const& record = *exception->ExceptionRecord;
        if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2)
            return EXCEPTION_CONTINUE_SEARCH;
        auto const entry = interception().entry.load(std::memory_order_acquire);
        if (entry == nullptr)
            return EXCEPTION_CONTINUE_SEARCH;
        auto native = NativeFaultContext {
            faultKindOf(OperatingSystem::Windows,
                        static_cast<int>(record.ExceptionCode),
                        static_cast<int>(record.ExceptionInformation[0])),
            FaultOrigin::Kernel,
            static_cast<std::uintptr_t>(record.ExceptionInformation[1]),
            exception->ContextRecord,
        };
        return entry(native) == FaultVerdict::Resume ? EXCEPTION_CONTINUE_EXECUTION
                                                     : EXCEPTION_CONTINUE_SEARCH;
    }

    class WindowsFaultInterception final: public IFaultInterception
    {
      public:
        [[nodiscard]] std::expected<void, InterceptionError> install(FaultEntry entry) noexcept override
        {
            auto& state = interception();
            auto const lock = std::scoped_lock { state.writers };
            if (state.handler != nullptr)
                return std::unexpected { InterceptionError::AlreadyIntercepting };
            state.entry.store(entry, std::memory_order_release);
            // First: ahead of every handler added before, as a guest's fault is no one else's.
            state.handler = AddVectoredExceptionHandler(1, &handleException);
            if (state.handler == nullptr)
            {
                state.entry.store(nullptr, std::memory_order_release);
                return std::unexpected { InterceptionError::InstallRefused };
            }
            return {};
        }

        [[nodiscard]] InterceptionState uninstall() noexcept override
        {
            auto& state = interception();
            auto const lock = std::scoped_lock { state.writers };
            state.entry.store(nullptr, std::memory_order_release);
            if (state.handler != nullptr)
                RemoveVectoredExceptionHandler(state.handler);
            state.handler = nullptr;
            // Vectored handlers form a list, not a chain: removing one never cuts another's.
            return InterceptionState::Removed;
        }
    };
} // namespace

IFaultInterception& systemFaultInterception() noexcept
{
    // Never destroyed: a fault handler a static holds may uninstall through it during exit.
    static auto instance = Immortal<WindowsFaultInterception> {};
    return instance.value;
}

} // namespace isoline::platform
