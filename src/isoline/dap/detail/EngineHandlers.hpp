// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/Protocol.hpp>
#include <isoline/dap/detail/Requests.hpp>
#include <isoline/dap/detail/SessionLogic.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>

namespace isoline::dap::detail
{

/// Where the handlers find the program. Both are asked on the session's thread.
class IGuestAccess
{
  public:
    virtual ~IGuestAccess() = default;

    /// The program; null before it is loaded.
    [[nodiscard]] virtual IDebuggee* debuggee() noexcept = 0;

    /// The guest, while its thread is parked at a stop; else null.
    [[nodiscard]] virtual debug::PausedGuest* pausedGuest() = 0;
};

/// The handlers over the real engine. They call no function of the guest, ever: one that waits would suspend
/// the stop itself (debug::IDebugHandler::onStop()).
class EngineHandlers final: public IRequestHandlers
{
  public:
    /// @param guest The program; must outlive it.
    /// @param limits What an answer may cost.
    EngineHandlers(IGuestAccess& guest, Limits const& limits);

    void clientIs(ClientFeatures const& features) override;
    [[nodiscard]] std::vector<json::Object> programLoaded() override;
    [[nodiscard]] Answer answer(Command command, Request const& request) override;
    [[nodiscard]] std::vector<ThreadEntry> threads() override;
    [[nodiscard]] StopVerdict decide(debug::StopReason reason, PauseAsked asked) override;
    void resumed() override;

  private:
    /// A request that is answered here.
    struct Row
    {
        Command command;                                  ///< Which.
        Answer (EngineHandlers::*answer)(Request const&); ///< What answers it.
    };

    /// Those requests; every other is refused as not supported.
    [[nodiscard]] static std::span<Row const> rows() noexcept;

    [[nodiscard]] Answer stackTrace(Request const& request);

    /// One frame of a stack trace.
    /// @param id The frame's id.
    /// @param guest The paused guest.
    /// @param frame The frame.
    [[nodiscard]] json::Object frameOf(int64_t id, debug::PausedGuest& guest, debug::FrameInfo const& frame);

    /// The place of @p module among the program's.
    /// @return It; nothing where it is none of them.
    [[nodiscard]] std::optional<std::size_t> placeOf(api::Module const& module) const;

    /// What a function is called: by its name, or `func[7]`.
    [[nodiscard]] std::string nameOf(std::size_t module, uint32_t function) const;

    IGuestAccess* _guest;                                ///< The program.
    Limits _limits;                                      ///< What an answer may cost.
    ClientFeatures _client {};                           ///< What the client can do.
    std::vector<std::optional<debug::CodeMap>> _maps {}; ///< Of each module, where it has one.
    /// The first frame id of the stop that is shown; ids are never used again in a session.
    int64_t _firstFrame = 1;
    std::size_t _framesGiven = 0; ///< How many ids the stop took.
};

/// @p name as a person is shown it: without control characters, and cut to @p most bytes. A module may name a
/// function anything.
[[nodiscard]] std::string shownName(std::string_view name, std::size_t most);

} // namespace isoline::dap::detail
