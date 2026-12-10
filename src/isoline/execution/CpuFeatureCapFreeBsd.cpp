// SPDX-License-Identifier: Apache-2.0
// cpuFeatureCapInForce() in a test build on FreeBSD: ISOLINE_CPU_FEATURE_CAP from `environ`, read once.
// FreeBSD's <unistd.h> declares no `environ` (POSIX leaves it to the program), so this file declares it; the
// shared POSIX file cannot, since glibc's <unistd.h> does and clang-tidy refuses the redundant declaration
// there (#185 review).

#include <isoline/execution/CpuFeatureCap.hpp>

extern char** environ; // The one declaration FreeBSD's headers leave to the program.

namespace isoline::execution
{

std::optional<CpuFeatureCap> cpuFeatureCapInForce() noexcept
{
    static auto const cap = cpuFeatureCapOrAbort(environmentValueOf(environ, CpuFeatureCapVariable));
    return cap;
}

} // namespace isoline::execution
