// SPDX-License-Identifier: Apache-2.0
// The Switch fiber backend's C++ half (P12 D3): the ABI of its assembly (SwitchX86_64.S, SwitchArm64.S), the
// switcher that drives it, and isolineFiberMain, the fiber's first C++ frame. The switch sites are the
// switcher's two members and isolineFiberMain's final switch, each a function of its own that is never
// inlined (D7: nothing thread-affine is live across a switch; scripts/check-thread-local.py holds the sites
// to that). ISOLINE_FIBER_SWITCH_SITE is the front end's noinline attribute (fiber/CMakeLists.txt).

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <memory>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/ThisPlatform.hpp>

namespace isoline::fiber
{

namespace
{
    /// One execution's saved state, as the assembly keeps it: its stack pointer (the callee-saved registers
    /// lie above it) and its shadow-stack pointer (x86-64: the SSP, a restore token 8 bytes below it; arm64:
    /// the address of a cap token; 0 where the process runs on no shadow stack).
    struct SwitchFrame
    {
        std::uintptr_t stackPointer = 0;       ///< Where its callee-saved registers lie.
        std::uintptr_t shadowStackPointer = 0; ///< Where its shadow stack's token lies.
    };

    static_assert(offsetof(SwitchFrame, stackPointer) == 0 && offsetof(SwitchFrame, shadowStackPointer) == 8,
                  "the assembly reads SwitchFrame at these offsets");
} // namespace

} // namespace isoline::fiber

extern "C"
{
    /// Saves the running execution in @p save and resumes the one @p load describes.
    /// @param save Where the running execution's state goes.
    /// @param load The execution to resume, which a switch saved.
    void isolineFiberSwitch(isoline::fiber::SwitchFrame* save,
                            isoline::fiber::SwitchFrame const* load) noexcept;

    /// Saves the running execution in @p save and enters the fresh stack @p load describes, at its top: it
    /// runs isolineFiberMain(@p argument) there.
    /// @param save Where the running execution's state goes.
    /// @param load The fresh stack's top and its shadow stack's first pointer.
    /// @param argument isolineFiberMain's argument.
    void isolineFiberStart(isoline::fiber::SwitchFrame* save,
                           isoline::fiber::SwitchFrame const* load,
                           void* argument) noexcept;

    /// The fiber's first C++ frame: runs the switcher's main, then switches out for the last time.
    /// @param argument The SwitchSwitcher.
    [[noreturn]] void isolineFiberMain(void* argument) noexcept;
}

namespace isoline::fiber
{

namespace
{
    /// A fiber's saved execution on the Switch backend.
    class SwitchSwitcher final: public IFiberSwitcher
    {
      public:
        /// @param stack The fiber's stack.
        /// @param main What the fiber runs.
        /// @param argument Its argument.
        SwitchSwitcher(FiberStack const& stack, FiberMain main, void* argument) noexcept:
            _main { main },
            _argument { argument },
            _stackLowest { stack.lowest() },
            _stackTop { stack.top() },
            _resumer {},
            _fiber { .stackPointer = stack.top(),
                     .shadowStackPointer =
                         stack.shadowStack() ? initialShadowStackPointer(*stack.shadowStack(),
                                                                         platform::ThisPlatform.architecture)
                                             : 0 }
        {
        }

        /// The first switch in starts the fiber at its stack's top; every later one resumes it.
        ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
        {
            if (_phase == SwitchPhase::Fresh)
            {
                _phase = SwitchPhase::Started;
                isolineFiberStart(&_resumer, &_fiber, this);
                return;
            }
            isolineFiberSwitch(&_resumer, &_fiber);
        }

        /// @copydoc IFiberSwitcher::switchOut
        ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override
        {
            isolineFiberSwitch(&_fiber, &_resumer);
        }

        /// @copydoc IFiberSwitcher::runsTheCaller
        /// The caller's stack address lies in the fiber's usable stack.
        [[nodiscard]] bool runsTheCaller() const noexcept override
        {
            auto const stackAddress = execution::currentStackAddress();
            return _stackLowest <= stackAddress && stackAddress < _stackTop;
        }

        /// Runs the fiber's main, on the fiber.
        void runMain() const noexcept { _main(_argument); }

      private:
        /// Whether the fiber was entered yet.
        enum class SwitchPhase : uint8_t
        {
            Fresh,   ///< Not yet: the first switch in starts it.
            Started, ///< It was: a switch in resumes it.
        };

        FiberMain _main;                         ///< What the fiber runs.
        void* _argument;                         ///< Its argument.
        std::uintptr_t _stackLowest;             ///< The fiber's stack's first usable byte.
        std::uintptr_t _stackTop;                ///< One past its last.
        SwitchFrame _resumer;                    ///< The resumer's execution, while the fiber runs.
        SwitchFrame _fiber;                      ///< The fiber's execution, while it is switched out.
        SwitchPhase _phase = SwitchPhase::Fresh; ///< Whether it was entered yet.
    };

    /// The Switch backend: Isoline's own assembly.
    class SwitchFiberBackend final: public IFiberBackend
    {
      public:
        /// @copydoc IFiberBackend::kind
        [[nodiscard]] FiberBackend kind() const noexcept override { return FiberBackend::Switch; }

        /// @copydoc IFiberBackend::prepare
        /// An OS-placed stack is refused (Unsupported): the switch needs its top.
        [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
            FiberStack& stack, FiberMain main, void* argument) noexcept override
        {
            if (stack.placement() != StackPlacement::Isoline)
                return std::unexpected { FiberError::Unsupported };
            return std::make_unique<SwitchSwitcher>(stack, main, argument);
        }
    };
} // namespace

namespace detail
{
    IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::Switch> /*tag*/) noexcept
    {
        static auto backend = SwitchFiberBackend {};
        return backend;
    }
} // namespace detail

} // namespace isoline::fiber

ISOLINE_FIBER_SWITCH_SITE void isolineFiberMain(void* argument) noexcept
{
    auto* const switcher = static_cast<isoline::fiber::SwitchSwitcher*>(argument);
    switcher->runMain();
    // The last switch: the fiber never runs again, and its stack's frames are dead.
    switcher->switchOut();
    std::abort();
}
