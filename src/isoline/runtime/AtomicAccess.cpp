// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/AtomicAccess.hpp>

namespace isoline::runtime
{

V128 sharedVectorLoad(std::byte const* address) noexcept
{
    return sharedVectorLoadWith(address, RelaxedSharedSteps {});
}

void sharedVectorStore(std::byte* address, V128 value) noexcept
{
    sharedVectorStoreWith(address, value, RelaxedSharedSteps {});
}

} // namespace isoline::runtime
