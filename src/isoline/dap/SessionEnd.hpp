// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>

namespace isoline::dap
{

/// Why a session ended.
enum class SessionEnd : uint8_t
{
    Disconnected, ///< The client asked for it.
    StreamClosed, ///< The client hung up.
    StreamFailed, ///< Reading from it or writing to it failed, or what came was no message.
};

/// How a session ended.
struct SessionOutcome
{
    SessionEnd end = SessionEnd::Disconnected; ///< Why.
    /// For SessionEnd::StreamFailed, what was wrong with what came, for a person; empty where that is not
    /// known. The client was told if it was listening yet; an embedder writes it where a person looks when it
    /// was not.
    std::string reason {};
};

} // namespace isoline::dap
