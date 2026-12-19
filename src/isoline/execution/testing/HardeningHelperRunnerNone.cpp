// SPDX-License-Identifier: Apache-2.0
// The hardening helper's runner where no helper is built (every system but arm64 Linux): none runs.

#include <chrono>
#include <optional>
#include <string_view>

#include <isoline/execution/testing/HardeningHelper.hpp>

namespace isoline::execution::testing
{

std::optional<ProcessEnd> runHardeningHelper(std::string_view /*path*/,
                                             HardeningHelperProgram /*program*/,
                                             std::chrono::milliseconds /*deadline*/,
                                             platform::IHardwareCapabilities const& /*hardware*/)
{
    return std::nullopt;
}

} // namespace isoline::execution::testing
