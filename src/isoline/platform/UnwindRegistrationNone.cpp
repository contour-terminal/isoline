// SPDX-License-Identifier: Apache-2.0
// The row of every platform that registers no unwind information. Windows takes it too until its own rows
// (UnwindRegistrationWindows.cpp, P7 Task 4), while its code carries no table.
#include <memory>

#include <isoline/platform/UnwindRegistration.hpp>

namespace isoline::platform
{

std::unique_ptr<IUnwindRegistration> makeSystemUnwindRegistration()
{
    return std::make_unique<NoUnwindRegistration>();
}

} // namespace isoline::platform
