// SPDX-License-Identifier: Apache-2.0
// The UContext fiber backend (P12 D3): getcontext, makecontext and swapcontext, for Linux and FreeBSD on the
// architectures Isoline's own switch does not know (s390x, ...), and beside Switch on the others, so that its
// fiber tests run there too. Each swapcontext sets the signal mask, a system call per switch.
//
// swapcontext also saves and restores the FP environment (glibc's x86-64 fldenv and ldmxcsr, s390x's fpc),
// which D3's switch leaves alone: each side carries the environment it leaves with across the switch
// (fegetenv into the switcher before, fesetenv from it after), so that the raised flags and control modes are
// always the ones the thread ran with last, whichever side set them, never those swapcontext saved when the
// side switched out.
//
// The fiber's last switch is Fiber::run's own, through switchOut(), as on every backend: the trampoline never
// returns from main, so the context has no link (uc_link is null) and nothing the C library would release on
// a return through one is released (glibc's shadow stack, where the process runs on one: the reason this
// backend is refused under a shadow stack stays). The switch sites are the switcher's two members, each never
// inlined (D7; scripts/check-thread-local.py holds them to that).

#include <cfenv>
#include <cstdint>
#include <expected>
#include <memory>
#include <tuple>

#include <ucontext.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::fiber
{

namespace
{
    /// A fiber's saved execution on the UContext backend.
    class UContextSwitcher final: public IFiberSwitcher
    {
      public:
        /// A switcher whose first switch in runs @p main(@p argument) on @p stack.
        /// @param stack The fiber's stack, Isoline-placed.
        /// @param main What the fiber runs.
        /// @param argument Its argument.
        /// @return It; or SystemRefused, where getcontext refused.
        /// @throws std::bad_alloc When the switcher cannot be allocated.
        [[nodiscard]] static std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> make(
            FiberStack const& stack, FiberMain main, void* argument)
        {
            // makecontext keeps the context's address, so the switcher is placed first.
            auto switcher = std::make_unique<UContextSwitcher>(stack, main, argument);
            if (::getcontext(&switcher->_fiber) != 0)
                return std::unexpected { FiberError::SystemRefused }; // uncovered(system-refusal)
            auto const usable = stack.usable();
            switcher->_fiber.uc_stack.ss_sp = usable.data();
            switcher->_fiber.uc_stack.ss_size = usable.size();
            switcher->_fiber.uc_stack.ss_flags = 0;
            switcher->_fiber.uc_link = nullptr;
            // makecontext passes int arguments only: the switcher's address goes in two halves.
            auto const address = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(switcher.get()));
            ::makecontext(&switcher->_fiber,
                          reinterpret_cast<void (*)()>(&UContextSwitcher::trampoline),
                          2,
                          static_cast<uint32_t>(address),
                          static_cast<uint32_t>(address >> 32U));
            return switcher;
        }

        UContextSwitcher(UContextSwitcher const&) = delete;
        UContextSwitcher(UContextSwitcher&&) = delete;
        UContextSwitcher& operator=(UContextSwitcher const&) = delete;
        UContextSwitcher& operator=(UContextSwitcher&&) = delete;
        ~UContextSwitcher() override = default;

        /// The first switch in starts the fiber at the trampoline; every later one resumes it.
        ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
        {
            std::ignore = std::fegetenv(&_carried);
            std::ignore = ::swapcontext(&_resumer, &_fiber);
            std::ignore = std::fesetenv(&_carried);
        }

        /// @copydoc IFiberSwitcher::switchOut
        ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override
        {
            std::ignore = std::fegetenv(&_carried);
            std::ignore = ::swapcontext(&_fiber, &_resumer);
            std::ignore = std::fesetenv(&_carried);
        }

        /// @copydoc IFiberSwitcher::runsTheCaller
        /// The caller's stack address lies in the fiber's usable stack.
        [[nodiscard]] bool runsTheCaller() const noexcept override
        {
            auto const stackAddress = execution::currentStackAddress();
            return _stackLowest <= stackAddress && stackAddress < _stackTop;
        }

        /// A switcher without its contexts yet: make() sets them up, once the switcher has the address they
        /// keep.
        /// @param stack The fiber's stack.
        /// @param main What the fiber runs.
        /// @param argument Its argument.
        UContextSwitcher(FiberStack const& stack, FiberMain main, void* argument) noexcept:
            _stackLowest { stack.lowest() },
            _stackTop { stack.top() },
            _main { main },
            _argument { argument },
            _resumer {},
            _fiber {},
            _carried {}
        {
        }

      private:
        /// The fiber's first frame: takes the environment its first resumer left with and runs main, which
        /// never returns: its last switch out is its own (Fiber::run's), and a context without a link that
        /// returned would end its thread.
        /// @param low The switcher's address, its low 32 bits.
        /// @param high Its high 32 bits.
        static void trampoline(uint32_t low, uint32_t high) noexcept
        {
            auto* const switcher = reinterpret_cast<UContextSwitcher*>(
                static_cast<std::uintptr_t>((uint64_t { high } << 32U) | low));
            std::ignore = std::fesetenv(&switcher->_carried);
            switcher->_main(switcher->_argument);
            ISOLINE_PRECONDITION(
                false); // main switched out for the last time and was never switched in again
        }

        std::uintptr_t _stackLowest; ///< The fiber's stack's first usable byte.
        std::uintptr_t _stackTop;    ///< One past its last.
        FiberMain _main;             ///< What the fiber runs.
        void* _argument;             ///< Its argument.
        ucontext_t _resumer;         ///< The resumer's execution, while the fiber runs.
        ucontext_t _fiber;           ///< The fiber's execution, while it is switched out.
        std::fenv_t _carried;        ///< The FP environment the side that switched last left with.
    };

    /// The UContext backend: the C library's contexts.
    class UContextFiberBackend final: public IFiberBackend
    {
      public:
        /// @param processShadowStack Whether this process runs on a shadow stack
        ///        (platform::IShadowStackStatus::enforcement()).
        explicit UContextFiberBackend(platform::ShadowStackEnforcement processShadowStack) noexcept:
            _processShadowStack { processShadowStack }
        {
        }

        /// @copydoc IFiberBackend::kind
        [[nodiscard]] FiberBackend kind() const noexcept override { return FiberBackend::UContext; }

        /// @copydoc IFiberBackend::prepare
        /// An OS-placed stack is refused (Unsupported): the context needs its bounds. So is every stack while
        /// the process runs on a shadow stack, and a stack that carries one (Unsupported, the row's
        /// UnderShadowStack::Refused): the C library's contexts switch the stack but not its shadow stack,
        /// and the process is asked as well as the stack, since an allocator need not attach one. A refused
        /// getcontext is SystemRefused.
        [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
            FiberStack& stack, FiberMain main, void* argument) override
        {
            if (stack.placement() != StackPlacement::Isoline)
                return std::unexpected { FiberError::Unsupported };
            if (_processShadowStack == platform::ShadowStackEnforcement::Enforced
                || !runsUnderItsShadowStack(kind(), stack))
                return std::unexpected { FiberError::Unsupported };
            return UContextSwitcher::make(stack, main, argument);
        }

      private:
        platform::ShadowStackEnforcement
            _processShadowStack; ///< Whether this process runs on a shadow stack.
    };
} // namespace

namespace detail
{
    IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::UContext> /*tag*/) noexcept
    {
        static auto backend = UContextFiberBackend { platform::makeSystemShadowStackStatus()->enforcement() };
        return backend;
    }
} // namespace detail

} // namespace isoline::fiber
