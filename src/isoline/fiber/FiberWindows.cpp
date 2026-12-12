// SPDX-License-Identifier: Apache-2.0
// The WindowsFiber backend (P12 D3, D5): the OS's fibers, CreateFiberEx and SwitchToFiber, which keep the
// TIB's stack bounds, the SEH chain, DeallocationStack and the CET shadow stack consistent; the OS places the
// stack and its guard page (StackPlacement::System). FIBER_FLAG_FLOAT_SWITCH, as Wasmtime passes it, has the
// OS save and load each fiber's FP state with its context (MXCSR and the x87 control word on x86-64), which
// D3's switch leaves alone: as the UContext backend, each side carries the environment it leaves with across
// the switch (fegetenv into the switcher before, fesetenv from it after, and at the fiber's first frame), so
// that the raised flags and control modes are always the ones the thread ran with last, whatever the OS saves
// per fiber.
//
// A thread that is no fiber is converted to one for the switch in and back after it (ConvertThreadToFiber,
// ConvertFiberToThread), so that resume() leaves the thread as it found it; a fiber that resumes a fiber is
// one already. As Wasmtime's crates/fiber/src/windows.rs. The switch sites are the switcher's two members and
// the fiber's procedure, each never inlined (D7; scripts/check-thread-local.py holds them to that). The
// fiber's last switch is Fiber::run's own, through switchOut(): the procedure never returns from main.

#include <cfenv>
#include <cstdint>
#include <expected>
#include <memory>
#include <tuple>

#include <windows.h>

#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::fiber
{

namespace
{
    /// Whether the calling thread was converted to a fiber for a switch, and so is converted back after it.
    enum class ThreadConversion : uint8_t
    {
        AlreadyAFiber, ///< It was a fiber: nothing to undo.
        Converted,     ///< It was a thread: ConvertFiberToThread() undoes it.
    };

    /// A fiber's saved execution on the WindowsFiber backend.
    class WindowsFiberSwitcher final: public IFiberSwitcher
    {
      public:
        /// A switcher whose first switch in runs @p main(@p argument) on a stack the OS reserves.
        /// @param stack The fiber's stack, system-placed: its usable size is the reservation asked for.
        /// @param main What the fiber runs.
        /// @param argument Its argument.
        /// @return It; or SystemRefused, where CreateFiberEx refused.
        /// @throws std::bad_alloc When the switcher cannot be allocated.
        [[nodiscard]] static std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> make(
            FiberStack const& stack, FiberMain main, void* argument)
        {
            // The fiber holds the switcher's address, so the switcher is placed first.
            auto switcher = std::make_unique<WindowsFiberSwitcher>(main, argument);
            switcher->_fiber = ::CreateFiberEx(0,
                                               static_cast<SIZE_T>(stack.usableBytes()),
                                               FIBER_FLAG_FLOAT_SWITCH,
                                               &WindowsFiberSwitcher::fiberProc,
                                               switcher.get());
            if (switcher->_fiber == nullptr)
                return std::unexpected { FiberError::SystemRefused };
            return switcher;
        }

        WindowsFiberSwitcher(WindowsFiberSwitcher const&) = delete;
        WindowsFiberSwitcher(WindowsFiberSwitcher&&) = delete;
        WindowsFiberSwitcher& operator=(WindowsFiberSwitcher const&) = delete;
        WindowsFiberSwitcher& operator=(WindowsFiberSwitcher&&) = delete;

        /// Deletes the fiber, which frees its stack; on a thread that is no fiber, converted for the call and
        /// back, as Wasmtime does (a refused conversion is a failed precondition, as Wasmtime asserts it).
        ~WindowsFiberSwitcher() override
        {
            if (_fiber == nullptr)
                return;
            auto const conversion = convertToAFiber();
            ::DeleteFiber(_fiber);
            if (conversion == ThreadConversion::Converted)
                ::ConvertFiberToThread();
        }

        /// Switches to the fiber from the calling thread's current fiber, which it converts the thread to
        /// first where it is none, and back after the switch; the FP environment is carried across.
        ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
        {
            auto const conversion = convertToAFiber();
            _resumer = ::GetCurrentFiber();
            std::ignore = std::fegetenv(&_carried);
            ::SwitchToFiber(_fiber);
            std::ignore = std::fesetenv(&_carried);
            // The resumer is the thread's own fiber, which only this thread runs: the switch returns here on
            // it.
            if (conversion == ThreadConversion::Converted)
                ::ConvertFiberToThread();
        }

        /// @copydoc IFiberSwitcher::switchOut
        /// The FP environment is carried across.
        ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override
        {
            std::ignore = std::fegetenv(&_carried);
            ::SwitchToFiber(_resumer);
            std::ignore = std::fesetenv(&_carried);
        }

        /// @copydoc IFiberSwitcher::runsTheCaller
        /// The OS's current fiber is this one.
        [[nodiscard]] bool runsTheCaller() const noexcept override
        {
            // GetCurrentFiber() reads the TIB's fiber data, which is no fiber on a thread that is none.
            return ::IsThreadAFiber() != FALSE && ::GetCurrentFiber() == _fiber;
        }

        /// A switcher without its fiber yet: make() creates it, once the switcher has the address the fiber
        /// keeps.
        /// @param main What the fiber runs.
        /// @param argument Its argument.
        WindowsFiberSwitcher(FiberMain main, void* argument) noexcept:
            _main { main }, _argument { argument }, _carried {}
        {
        }

      private:
        /// Converts the calling thread to a fiber where it is none (a refusal is a failed precondition).
        /// @return Whether it did, and so whether ConvertFiberToThread() undoes it.
        [[nodiscard]] static ThreadConversion convertToAFiber() noexcept
        {
            if (::IsThreadAFiber() != FALSE)
                return ThreadConversion::AlreadyAFiber;
            auto* const converted = ::ConvertThreadToFiber(nullptr);
            ISOLINE_PRECONDITION(converted != nullptr);
            return ThreadConversion::Converted;
        }

        /// The fiber's first frame: takes the environment its first resumer left with and runs main, which
        /// never returns: its last switch out is its own (Fiber::run's), and a fiber procedure that returned
        /// would end its thread.
        /// @param parameter The switcher.
        ISOLINE_FIBER_SWITCH_SITE static void CALLBACK fiberProc(void* parameter) noexcept
        {
            auto const& switcher = *static_cast<WindowsFiberSwitcher const*>(parameter);
            std::ignore = std::fesetenv(&switcher._carried);
            switcher._main(switcher._argument);
            ISOLINE_PRECONDITION(
                false); // main switched out for the last time and was never switched in again
        }

        FiberMain _main;          ///< What the fiber runs.
        void* _argument;          ///< Its argument.
        void* _fiber = nullptr;   ///< The fiber, CreateFiberEx's.
        void* _resumer = nullptr; ///< The fiber that switched in last, while the fiber runs.
        std::fenv_t _carried;     ///< The FP environment the side that switched last left with.
    };

    /// The WindowsFiber backend: the OS's fibers.
    class WindowsFiberBackend final: public IFiberBackend
    {
      public:
        /// @copydoc IFiberBackend::kind
        [[nodiscard]] FiberBackend kind() const noexcept override { return FiberBackend::WindowsFiber; }

        /// @copydoc IFiberBackend::prepare
        /// An Isoline-placed stack is refused (Unsupported): CreateFiberEx reserves the fiber's stack itself;
        /// a refused CreateFiberEx is SystemRefused.
        [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
            FiberStack& stack, FiberMain main, void* argument) override
        {
            if (stack.placement() != StackPlacement::System)
                return std::unexpected { FiberError::Unsupported };
            return WindowsFiberSwitcher::make(stack, main, argument);
        }
    };
} // namespace

namespace detail
{
    IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::WindowsFiber> /*tag*/) noexcept
    {
        static auto backend = WindowsFiberBackend {};
        return backend;
    }
} // namespace detail

} // namespace isoline::fiber
