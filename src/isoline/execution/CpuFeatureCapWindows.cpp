// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapInForce() in a test build on Windows: ISOLINE_CPU_FEATURE_CAP from GetEnvironmentVariableA(),
// read once.

#include <optional>
#include <string>
#include <string_view>

#include <windows.h>

#include <isoline/execution/CpuFeatureCap.hpp>

namespace isoline::execution
{

namespace
{
    /// The variable's value; none where it is unset (or empty: Windows reports both as length 0).
    [[nodiscard]] std::optional<std::string> capVariable()
    {
        auto const name = std::string { CpuFeatureCapVariable };
        // With no buffer, the length the value needs, its terminator included.
        auto const needed = ::GetEnvironmentVariableA(name.c_str(), nullptr, 0);
        if (needed == 0)
            return std::nullopt;
        auto value = std::string(needed, '\0');
        auto const length = ::GetEnvironmentVariableA(name.c_str(), value.data(), needed);
        if (length == 0 || length >= needed)
            return std::nullopt;
        value.resize(length);
        return value;
    }
} // namespace

std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept
{
    static auto const cap = [] {
        auto const value = capVariable();
        return cpuFeatureCapOrAbort(value ? std::optional<std::string_view> { *value } : std::nullopt);
    }();
    return cap;
}

} // namespace isoline::execution
