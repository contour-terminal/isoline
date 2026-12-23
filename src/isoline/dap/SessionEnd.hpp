// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::dap
{

/// Why a session ended.
enum class SessionEnd : uint8_t
{
    Disconnected, ///< The client asked for it.
    StreamClosed, ///< The client hung up.
    StreamFailed, ///< Reading from it or writing to it failed, or what came was no message.
};

} // namespace isoline::dap
