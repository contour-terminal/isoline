// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <vector>

#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/SessionEnd.hpp>
#include <isoline/dap/WaitClock.hpp>
#include <isoline/symbols/FormatterRules.hpp>

namespace isoline::dap
{

/// What is fixed for a session.
struct SessionOptions
{
    Limits limits {}; ///< What the client may cost.
    /// Rules for showing the values of the embedder's own types: behind the user's, before the built-in ones.
    std::vector<symbols::FormatterRules> embedderRules {};
};

/// One client, one program. It makes no thread: its embedder calls each of the three functions on a thread of
/// its own, once. Each returns when the session ends, an exception out of any of them included.
///
/// The session ends when the client disconnects or hangs up, and the program has ended with it. Where the
/// client hangs up, what is queued for it may still be written for Limits::writingAfterEnd; then the stream
/// is closed, so that a client which reads no more cannot hold the session.
class Session
{
  public:
    /// @param client The client's stream.
    /// @param launcher What loads its program.
    /// @param clock The time. All three must outlive it.
    /// @param options What is fixed for it.
    Session(IByteStream& client, ILauncher& launcher, IWaitClock& clock, SessionOptions const& options = {});

    Session(Session const&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session const&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session();

    /// Reads the client's messages.
    void read();

    /// Answers them, and sends every message.
    void serve();

    /// Loads and runs the program. What the launcher or the program throws is told to the client.
    /// @return How the session ended.
    [[nodiscard]] SessionOutcome run();

  private:
    class Parts;
    std::unique_ptr<Parts> _parts; ///< What it is made of; never null.
};

} // namespace isoline::dap
