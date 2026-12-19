// SPDX-License-Identifier: Apache-2.0
// The row of every platform without a shadow-stack probe of its own: no requirement met, enforcement Off
// (Linux x86-64 and Windows have their own rows, ShadowStackStatusLinux.cpp and
// ShadowStackStatusWindows.cpp).
#include <memory>

#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::platform
{

std::unique_ptr<IShadowStackStatus> makeSystemShadowStackStatus()
{
    return std::make_unique<NoShadowStackStatus>();
}

} // namespace isoline::platform
