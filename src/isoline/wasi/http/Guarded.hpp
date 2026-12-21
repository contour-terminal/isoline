// SPDX-License-Identifier: Apache-2.0
#pragma once
// A wasi:http host function's body is noexcept, as the bindings declare it, but copies guest-sized values: an
// allocation that fails ends the call with HostMemoryExhausted rather than the process (spec §4: no host
// OOM).

#include <new>
#include <type_traits>
#include <utility>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/wasi/HostFailures.hpp>

namespace isoline::wasi::http
{

/// Runs @p body, whose result is a HostResult or converts to one.
/// @return Its result; or HostMemoryExhausted when it ran out of memory.
template <typename Body>
[[nodiscard]] auto guarded(Body&& body) noexcept
    -> component::api::typed::HostResult<typename std::invoke_result_t<Body>::value_type>
{
    try
    {
        return std::forward<Body>(body)();
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
    }
    // uncovered-end(out-of-memory)
}

} // namespace isoline::wasi::http
