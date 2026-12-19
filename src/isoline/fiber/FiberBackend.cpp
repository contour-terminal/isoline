// SPDX-License-Identifier: Apache-2.0
// backendOf(): the instance of each backend this build compiled (FiberBackendChoice.hpp's
// CompiledFiberBackends), the others never named, so that no build links a backend its target does not have.

#include <isoline/fiber/FiberBackend.hpp>

#include <cstddef>
#include <utility>

#include <isoline/fiber/FiberBackendChoice.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::fiber
{

namespace
{
    /// The instance of @p backend among the compiled backends at @p Index.
    /// @param backend The backend.
    /// @return It; null where it is not compiled.
    template <std::size_t... Index>
    [[nodiscard]] IFiberBackend* compiledBackendOf(FiberBackend backend,
                                                   std::index_sequence<Index...> /*indexes*/) noexcept
    {
        auto* found = static_cast<IFiberBackend*>(nullptr);
        ((backend == CompiledFiberBackends[Index]
              ? static_cast<void>(
                    found = &detail::fiberBackendInstance(FiberBackendTag<CompiledFiberBackends[Index]> {}))
              : static_cast<void>(0)),
         ...);
        return found;
    }
} // namespace

IFiberBackend& backendOf(FiberBackend backend) noexcept
{
    auto* const found = compiledBackendOf(backend, std::make_index_sequence<CompiledFiberBackends.size()> {});
    ISOLINE_PRECONDITION(found != nullptr);
    return *found;
}

} // namespace isoline::fiber
