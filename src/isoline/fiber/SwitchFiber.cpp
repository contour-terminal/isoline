// SPDX-License-Identifier: Apache-2.0
// The Switch fiber backend's C++ half (P12 D3): the switcher that drives its assembly (SwitchX86_64.S,
// SwitchArm64.S; SwitchFiberAbi.hpp declares the ABI), and isolineFiberMain, the fiber's first C++ frame. The
// switch sites are the switcher's two members and isolineFiberMain's final switch, each a function of its own
// that is never inlined (D7: nothing thread-affine is live across a switch; scripts/check-thread-local.py
// holds the sites to that). ISOLINE_FIBER_SWITCH_SITE is the front end's noinline attribute
// (fiber/CMakeLists.txt).

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <memory>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/fiber/SwitchFiberAbi.hpp>
#include <isoline/platform/ThisPlatform.hpp>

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
            _stackLowest { stack.lowest() },
            _stackTop { stack.top() },
            _resumer {},
            _fiber { .stackPointer = stack.top(),
                     .shadowStackPointer =
                         stack.shadowStack() ? initialShadowStackPointer(*stack.shadowStack(),
                                                                         platform::ThisPlatform.architecture)
                                             : 0 },
            _entry { .main = main, .argument = argument, .fiber = &_fiber, .resumer = &_resumer }
        {
        }

        SwitchSwitcher(SwitchSwitcher const&) = delete;
        SwitchSwitcher(SwitchSwitcher&&) = delete;
        SwitchSwitcher& operator=(SwitchSwitcher const&) = delete;
        SwitchSwitcher& operator=(SwitchSwitcher&&) = delete;
        ~SwitchSwitcher() override = default;

        /// The first switch in starts the fiber at its stack's top; every later one resumes it.
        ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
        {
            if (_phase == SwitchPhase::Fresh)
            {
                _phase = SwitchPhase::Started;
                isolineFiberStart(&_resumer, &_fiber, &_entry);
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

      private:
        /// Whether the fiber was entered yet.
        enum class SwitchPhase : uint8_t
        {
            Fresh,   ///< Not yet: the first switch in starts it.
            Started, ///< It was: a switch in resumes it.
        };

        std::uintptr_t _stackLowest;             ///< The fiber's stack's first usable byte.
        std::uintptr_t _stackTop;                ///< One past its last.
        SwitchFrame _resumer;                    ///< The resumer's execution, while the fiber runs.
        SwitchFrame _fiber;                      ///< The fiber's execution, while it is switched out.
        SwitchEntry _entry;                      ///< What the fiber runs, and its last switch's frames.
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
    auto const& entry = *static_cast<isoline::fiber::SwitchEntry const*>(argument);
    entry.main(entry.argument);
    // The last switch: the fiber never runs again, and its stack's frames are dead.
    isolineFiberSwitch(entry.fiber, entry.resumer);
    std::abort();
}
