// SPDX-License-Identifier: Apache-2.0
// The row of every platform that registers no unwind information: POSIX, whose walkers follow the
// frame-pointer chain.
#include <memory>

#include <isoline/platform/UnwindRegistration.hpp>

namespace isoline::platform
{

std::unique_ptr<IUnwindRegistration> makeSystemUnwindRegistration()
{
    return std::make_unique<NoUnwindRegistration>();
}

} // namespace isoline::platform
