// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/Address.hpp>

#include <format>

namespace isoline::dap
{

std::optional<std::string> referenceTo(CodeAddress const& address)
{
    if (address.module == 0 || address.module > MostAddressedModules)
        return std::nullopt;
    return std::format("0x{:x}", (uint64_t { address.module } << 32U) | address.offset);
}

} // namespace isoline::dap
