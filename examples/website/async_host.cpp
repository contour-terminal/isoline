// SPDX-License-Identifier: Apache-2.0
//
// An asynchronous host function (docs/embedding.md, "Async host functions and the event loop"): echo-slowly
// resolves its call in the store's next turn. Neither its body nor its deferred work may throw, so each
// catches std::bad_alloc and fails the call instead. The program defines it on a Linker, which checks it.

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <new>
#include <print>

#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>

using namespace isoline::component::api;
using isoline::api::HostFailure;
using isoline::api::HostFailureKind;

namespace
{

// --8<-- [start:out-of-memory]
// The failure of a host that ran out of memory.
[[nodiscard]] HostFailure outOfMemory() noexcept
{
    return HostFailure { .kind = HostFailureKind::Embedder, .code = 1, .mismatch = {} };
}
// --8<-- [end:out-of-memory]

/// Defines echo-slowly on a linker.
/// @return The program's exit status.
int run()
{
    auto linker = Linker { ComponentConfig {} };
    // --8<-- [start:define]
    auto spec = typed::asyncFunctionType<uint32_t(uint32_t)>(linker);
    if (!spec)
        return EXIT_FAILURE;
    auto const defined = linker.defineAsyncFunction(
        "echo-slowly",
        *spec,
        typed::makeTypedAsyncHostFunction<uint32_t(uint32_t)>(
            [](HostComponentContext& context,
               uint32_t x,
               typed::TypedCompletion<uint32_t> const& done) noexcept -> std::expected<void, HostFailure> {
                try
                {
                    // Resolve in the store's next turn, as Wasmtime's host yields once (yield_now).
                    auto deferred = context.deferToNextTurn(
                        [x, done](HostComponentContext&) noexcept -> std::expected<void, HostFailure> {
                            try
                            {
                                done.resolve(x);
                                return {};
                            }
                            catch (std::bad_alloc const&)
                            {
                                return std::unexpected { outOfMemory() };
                            }
                        });
                    if (!deferred)
                        return std::unexpected { outOfMemory() };
                    return {};
                }
                catch (std::bad_alloc const&)
                {
                    return std::unexpected { outOfMemory() };
                }
            }));
    // --8<-- [end:define]
    if (!defined)
    {
        std::println(stderr, "{}", defined.error().message());
        return EXIT_FAILURE;
    }
    std::println("echo-slowly defined");
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    return run();
}
