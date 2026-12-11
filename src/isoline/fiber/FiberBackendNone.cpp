// SPDX-License-Identifier: Apache-2.0
// The None fiber backend (P12 D3): a target without a backend refuses every fiber. Compiled into every build,
// so that backendOf(FiberBackend::None) always has an answer.
#include <expected>
#include <memory>

#include <isoline/fiber/FiberBackend.hpp>
#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/FiberStack.hpp>

namespace isoline::fiber
{

namespace
{
    /// Refuses every fiber.
    class NoFiberBackend final: public IFiberBackend
    {
      public:
        /// @copydoc IFiberBackend::kind
        [[nodiscard]] FiberBackend kind() const noexcept override { return FiberBackend::None; }

        /// @copydoc IFiberBackend::prepare
        /// Always Unsupported.
        [[nodiscard]] std::expected<std::unique_ptr<IFiberSwitcher>, FiberError> prepare(
            FiberStack& /*stack*/, FiberMain /*main*/, void* /*argument*/) noexcept override
        {
            return std::unexpected { FiberError::Unsupported };
        }
    };
} // namespace

namespace detail
{
    IFiberBackend& fiberBackendInstance(FiberBackendTag<FiberBackend::None> /*tag*/) noexcept
    {
        static auto backend = NoFiberBackend {};
        return backend;
    }
} // namespace detail

} // namespace isoline::fiber
