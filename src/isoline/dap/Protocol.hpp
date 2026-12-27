// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/meta/EnumRows.hpp>

/// @file
/// The Debug Adapter Protocol as this server speaks it, as tables: a request, a capability, an error, a
/// reason to stop, a filter of exceptions is a row.

namespace isoline::dap
{

// ---------------------------------------------------------------------------------------------------------------
// The phases of a session.

/// How far a session has come. A request is taken in the phases its row names.
enum class Phase : uint8_t
{
    BeforeInitialize,
    BeforeLaunch,
    Loading,     ///< `launch` came, and the guest's thread loads the program.
    Configuring, ///< `initialized` was sent: breakpoints are set, and no guest code has run.
    Running,     ///< The guest runs, or is stopped.
    Ended,       ///< The loaded program has ended, or never runs. It is still there, with its debugger.
    NoProgram,   ///< No program was loaded, and none will be: there is nothing to ask about.
};

/// The last Phase enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPhase = Phase::NoProgram;

/// One row of PhaseTable: a phase and its words.
struct PhaseRow
{
    Phase phase;            ///< The phase this row describes; equal to the row's index.
    std::string_view words; ///< It, as the end of the sentence "not possible …".
};

/// Every phase, one row per Phase enumerator, in enumerator order.
inline constexpr auto PhaseTable = std::to_array<PhaseRow>({
    { .phase = Phase::BeforeInitialize, .words = "at the beginning" },
    { .phase = Phase::BeforeLaunch, .words = "between `initialize` and `launch`" },
    { .phase = Phase::Loading, .words = "while the program is loaded" },
    { .phase = Phase::Configuring, .words = "before the loaded program runs" },
    { .phase = Phase::Running, .words = "while the program runs" },
    { .phase = Phase::Ended, .words = "after the program ended" },
    { .phase = Phase::NoProgram, .words = "without a program" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastPhase>(PhaseTable, &PhaseRow::phase),
              "PhaseTable must hold one row per Phase, at the index of its enumerator");

/// A set of phases.
class PhaseSet
{
  public:
    /// @param phases Its phases.
    constexpr PhaseSet(std::initializer_list<Phase> phases) noexcept
    {
        for (auto const phase: phases)
            _bits = static_cast<uint8_t>(_bits | bitOf(phase));
    }

    /// Whether @p phase is one of them.
    [[nodiscard]] constexpr bool contains(Phase phase) const noexcept { return (_bits & bitOf(phase)) != 0; }

  private:
    [[nodiscard]] static constexpr uint8_t bitOf(Phase phase) noexcept
    {
        return static_cast<uint8_t>(1U << std::to_underlying(phase));
    }

    uint8_t _bits = 0; ///< One bit per phase.
};

// ---------------------------------------------------------------------------------------------------------------
// Requests.

/// What kind of JSON value a member is.
enum class MemberKind : uint8_t
{
    Boolean,
    Integer,
    String,
    Array,
    Object,
};

/// The last MemberKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastMemberKind = MemberKind::Object;

/// One row of MemberKindTable: a kind and its words.
struct MemberKindRow
{
    MemberKind kind;        ///< The kind this row describes; equal to the row's index.
    std::string_view words; ///< It, as the end of the sentence "… must be".
};

/// Every kind, one row per MemberKind enumerator, in enumerator order.
inline constexpr auto MemberKindTable = std::to_array<MemberKindRow>({
    { .kind = MemberKind::Boolean, .words = "true or false" },
    { .kind = MemberKind::Integer, .words = "an integer" },
    { .kind = MemberKind::String, .words = "a string" },
    { .kind = MemberKind::Array, .words = "an array" },
    { .kind = MemberKind::Object, .words = "an object" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastMemberKind>(MemberKindTable, &MemberKindRow::kind),
              "MemberKindTable must hold one row per MemberKind, at the index of its enumerator");

/// Whether a request must have a member.
enum class Presence : uint8_t
{
    Optional, ///< It need not; null counts as absent.
    Required,
};

/// One member of a request's arguments.
struct MemberRow
{
    std::string_view name;                  ///< Its name.
    MemberKind kind;                        ///< What it must be.
    Presence presence = Presence::Required; ///< Whether it must be there.
};

/// What a request needs of the guest, once the guest runs.
enum class GuestNeed : uint8_t
{
    None,    ///< Nothing: it is answered at once.
    Parked,  ///< The debugger: it is kept aside until the guest's thread is parked.
    Stopped, ///< A stop the client was told of; else it is refused.
};

/// Whether a request is taken while the client is shown a guest that waits for the host, which has no frames.
enum class WhileWaiting : uint8_t
{
    Refused,
    Taken,
};

/// The requests the server takes. The enumerators are the rows of CommandTable, in the same order.
enum class Command : uint8_t
{
    Initialize,
    Launch,
    ConfigurationDone,
    SetBreakpoints,
    SetFunctionBreakpoints,
    SetInstructionBreakpoints,
    SetExceptionBreakpoints,
    BreakpointLocations,
    Threads,
    StackTrace,
    Scopes,
    Variables,
    SetVariable,
    Evaluate,
    Disassemble,
    ReadMemory,
    WriteMemory,
    Next,
    StepIn,
    StepOut,
    Continue,
    Pause,
    Terminate,
    Disconnect,
    ExceptionInfo,
    LoadedSources,
    Modules,
    Cancel,
};

/// The last Command enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastCommand = Command::Cancel;

/// One row of CommandTable: a request and what holds for it before anything is done.
struct CommandRow
{
    Command command;                  ///< The request this row describes; equal to the row's index.
    std::string_view name;            ///< Its `command`.
    PhaseSet phases;                  ///< When it is taken.
    GuestNeed need = GuestNeed::None; ///< What it needs of the guest.
    WhileWaiting whileWaiting = WhileWaiting::Refused; ///< For GuestNeed::Stopped.
    std::span<MemberRow const> members {};             ///< What its arguments hold.
    std::string_view capability {}; ///< The capability that announces it; empty where none does.
};

/// The members of the requests' arguments, those the server reads.
namespace members
{
    // clang-format off
    inline constexpr auto Initialize = std::to_array<MemberRow>({
        { .name = "adapterID", .kind = MemberKind::String },
        { .name = "pathFormat", .kind = MemberKind::String, .presence = Presence::Optional },
        { .name = "linesStartAt1", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "columnsStartAt1", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "supportsVariablePaging", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "supportsVariableType", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "supportsMemoryReferences", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "supportsInvalidatedEvent", .kind = MemberKind::Boolean, .presence = Presence::Optional },
    });
    /// Those the session reads itself; the launcher reads the rest.
    inline constexpr auto Launch = std::to_array<MemberRow>({
        { .name = "noDebug", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "stopOnEntry", .kind = MemberKind::Boolean, .presence = Presence::Optional },
        { .name = "builtInFormatters", .kind = MemberKind::Boolean, .presence = Presence::Optional },
    });
    inline constexpr auto SetBreakpoints = std::to_array<MemberRow>({
        { .name = "source", .kind = MemberKind::Object },
        { .name = "breakpoints", .kind = MemberKind::Array, .presence = Presence::Optional },
    });
    inline constexpr auto Breakpoints = std::to_array<MemberRow>({
        { .name = "breakpoints", .kind = MemberKind::Array },
    });
    inline constexpr auto SetExceptionBreakpoints = std::to_array<MemberRow>({
        { .name = "filters", .kind = MemberKind::Array },
    });
    inline constexpr auto BreakpointLocations = std::to_array<MemberRow>({
        { .name = "source", .kind = MemberKind::Object },
        { .name = "line", .kind = MemberKind::Integer },
        { .name = "endLine", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto StackTrace = std::to_array<MemberRow>({
        { .name = "threadId", .kind = MemberKind::Integer },
        { .name = "startFrame", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "levels", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto Scopes = std::to_array<MemberRow>({
        { .name = "frameId", .kind = MemberKind::Integer },
    });
    inline constexpr auto Variables = std::to_array<MemberRow>({
        { .name = "variablesReference", .kind = MemberKind::Integer },
        { .name = "filter", .kind = MemberKind::String, .presence = Presence::Optional },
        { .name = "start", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "count", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto SetVariable = std::to_array<MemberRow>({
        { .name = "variablesReference", .kind = MemberKind::Integer },
        { .name = "name", .kind = MemberKind::String },
        { .name = "value", .kind = MemberKind::String },
    });
    inline constexpr auto Evaluate = std::to_array<MemberRow>({
        { .name = "expression", .kind = MemberKind::String },
        { .name = "frameId", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "context", .kind = MemberKind::String, .presence = Presence::Optional },
    });
    inline constexpr auto Disassemble = std::to_array<MemberRow>({
        { .name = "memoryReference", .kind = MemberKind::String },
        { .name = "instructionCount", .kind = MemberKind::Integer },
        { .name = "offset", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "instructionOffset", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto ReadMemory = std::to_array<MemberRow>({
        { .name = "memoryReference", .kind = MemberKind::String },
        { .name = "count", .kind = MemberKind::Integer },
        { .name = "offset", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto WriteMemory = std::to_array<MemberRow>({
        { .name = "memoryReference", .kind = MemberKind::String },
        { .name = "data", .kind = MemberKind::String },
        { .name = "offset", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "allowPartial", .kind = MemberKind::Boolean, .presence = Presence::Optional },
    });
    inline constexpr auto Step = std::to_array<MemberRow>({
        { .name = "threadId", .kind = MemberKind::Integer },
        { .name = "granularity", .kind = MemberKind::String, .presence = Presence::Optional },
    });
    inline constexpr auto Modules = std::to_array<MemberRow>({
        { .name = "startModule", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "moduleCount", .kind = MemberKind::Integer, .presence = Presence::Optional },
    });
    inline constexpr auto Thread = std::to_array<MemberRow>({
        { .name = "threadId", .kind = MemberKind::Integer },
    });
    inline constexpr auto Cancel = std::to_array<MemberRow>({
        { .name = "requestId", .kind = MemberKind::Integer, .presence = Presence::Optional },
        { .name = "progressId", .kind = MemberKind::String, .presence = Presence::Optional },
    });
    // clang-format on
} // namespace members

/// The phases in which there is a loaded program, from its breakpoints to its end. What the program's
/// handlers answer is taken in these alone.
inline constexpr auto OnceLoaded = PhaseSet { Phase::Configuring, Phase::Running, Phase::Ended };

/// Every request, one row per Command enumerator, in enumerator order. A request without a row is refused by
/// its name (RequestErrorCode::Unsupported).
inline constexpr auto CommandTable = std::to_array<CommandRow>({
    { .command = Command::Initialize,
      .name = "initialize",
      .phases = { Phase::BeforeInitialize },
      .members = members::Initialize },
    { .command = Command::Launch,
      .name = "launch",
      .phases = { Phase::BeforeLaunch },
      .members = members::Launch },
    { .command = Command::ConfigurationDone,
      .name = "configurationDone",
      .phases = { Phase::Configuring },
      .capability = "supportsConfigurationDoneRequest" },
    { .command = Command::SetBreakpoints,
      .name = "setBreakpoints",
      .phases = OnceLoaded,
      .need = GuestNeed::Parked,
      .members = members::SetBreakpoints },
    { .command = Command::SetFunctionBreakpoints,
      .name = "setFunctionBreakpoints",
      .phases = OnceLoaded,
      .need = GuestNeed::Parked,
      .members = members::Breakpoints,
      .capability = "supportsFunctionBreakpoints" },
    { .command = Command::SetInstructionBreakpoints,
      .name = "setInstructionBreakpoints",
      .phases = OnceLoaded,
      .need = GuestNeed::Parked,
      .members = members::Breakpoints,
      .capability = "supportsInstructionBreakpoints" },
    { .command = Command::SetExceptionBreakpoints,
      .name = "setExceptionBreakpoints",
      .phases = OnceLoaded,
      .members = members::SetExceptionBreakpoints },
    { .command = Command::BreakpointLocations,
      .name = "breakpointLocations",
      .phases = OnceLoaded,
      .members = members::BreakpointLocations,
      .capability = "supportsBreakpointLocationsRequest" },
    { .command = Command::Threads, .name = "threads", .phases = OnceLoaded },
    { .command = Command::StackTrace,
      .name = "stackTrace",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .whileWaiting = WhileWaiting::Taken,
      .members = members::StackTrace,
      .capability = "supportsDelayedStackTraceLoading" },
    { .command = Command::Scopes,
      .name = "scopes",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Scopes },
    { .command = Command::Variables,
      .name = "variables",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Variables },
    { .command = Command::SetVariable,
      .name = "setVariable",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::SetVariable,
      .capability = "supportsSetVariable" },
    { .command = Command::Evaluate,
      .name = "evaluate",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Evaluate,
      .capability = "supportsEvaluateForHovers" },
    { .command = Command::Disassemble,
      .name = "disassemble",
      .phases = OnceLoaded,
      .members = members::Disassemble,
      .capability = "supportsDisassembleRequest" },
    { .command = Command::ReadMemory,
      .name = "readMemory",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::ReadMemory,
      .capability = "supportsReadMemoryRequest" },
    { .command = Command::WriteMemory,
      .name = "writeMemory",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::WriteMemory,
      .capability = "supportsWriteMemoryRequest" },
    { .command = Command::Next,
      .name = "next",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Step,
      .capability = "supportsSteppingGranularity" },
    { .command = Command::StepIn,
      .name = "stepIn",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Step },
    { .command = Command::StepOut,
      .name = "stepOut",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Step },
    { .command = Command::Continue,
      .name = "continue",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .whileWaiting = WhileWaiting::Taken,
      .members = members::Thread },
    { .command = Command::Pause, .name = "pause", .phases = { Phase::Running }, .members = members::Thread },
    { .command = Command::Terminate,
      .name = "terminate",
      .phases = { Phase::Loading, Phase::Configuring, Phase::Running, Phase::Ended, Phase::NoProgram },
      .capability = "supportsTerminateRequest" },
    { .command = Command::Disconnect,
      .name = "disconnect",
      .phases = { Phase::BeforeInitialize,
                  Phase::BeforeLaunch,
                  Phase::Loading,
                  Phase::Configuring,
                  Phase::Running,
                  Phase::Ended,
                  Phase::NoProgram } },
    { .command = Command::ExceptionInfo,
      .name = "exceptionInfo",
      .phases = { Phase::Running },
      .need = GuestNeed::Stopped,
      .members = members::Thread,
      .capability = "supportsExceptionInfoRequest" },
    { .command = Command::LoadedSources,
      .name = "loadedSources",
      .phases = OnceLoaded,
      .capability = "supportsLoadedSourcesRequest" },
    { .command = Command::Modules,
      .name = "modules",
      .phases = OnceLoaded,
      .members = members::Modules,
      .capability = "supportsModulesRequest" },
    { .command = Command::Cancel,
      .name = "cancel",
      .phases = { Phase::BeforeLaunch,
                  Phase::Loading,
                  Phase::Configuring,
                  Phase::Running,
                  Phase::Ended,
                  Phase::NoProgram },
      .members = members::Cancel,
      .capability = "supportsCancelRequest" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastCommand>(CommandTable, &CommandRow::command),
              "CommandTable must hold one row per Command, at the index of its enumerator");

/// The row of @p command.
[[nodiscard]] constexpr CommandRow const& rowOf(Command command) noexcept
{
    return CommandTable[static_cast<std::size_t>(command)];
}

/// Looks a request up.
/// @param name Its `command`.
/// @return Its row; null where the server does not take it.
[[nodiscard]] constexpr CommandRow const* findCommand(std::string_view name) noexcept
{
    auto const row = std::ranges::find(CommandTable, name, &CommandRow::name);
    return row != CommandTable.end() ? &*row : nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
// Capabilities.

/// Whether the server has a capability.
enum class Support : uint8_t
{
    No,
    Yes,
};

/// One row of CapabilityTable.
struct CapabilityRow
{
    std::string_view name; ///< The member of the answer to `initialize`.
    Support support;       ///< Whether the server has it.
};

/// The capabilities no row of CommandTable announces, so that both tables name every one the specification
/// lists.
inline constexpr auto CapabilityTable = std::to_array<CapabilityRow>({
    { .name = "supportsConditionalBreakpoints", .support = Support::Yes },
    { .name = "supportsHitConditionalBreakpoints", .support = Support::Yes },
    { .name = "supportsLogPoints", .support = Support::Yes },
    { .name = "supportsStepBack", .support = Support::No },
    { .name = "supportsRestartFrame", .support = Support::No },
    { .name = "supportsGotoTargetsRequest", .support = Support::No },
    { .name = "supportsDataBreakpoints", .support = Support::No },
    { .name = "supportsDataBreakpointBytes", .support = Support::No },
    { .name = "supportsRestartRequest", .support = Support::No },
    { .name = "supportsStepInTargetsRequest", .support = Support::No },
    { .name = "supportsCompletionsRequest", .support = Support::No },
    { .name = "supportsSetExpression", .support = Support::No },
    { .name = "supportsClipboardContext", .support = Support::No },
    { .name = "supportsValueFormattingOptions", .support = Support::No },
    { .name = "supportsExceptionOptions", .support = Support::No },
    { .name = "supportsExceptionFilterOptions", .support = Support::No },
    { .name = "supportsTerminateThreadsRequest", .support = Support::No },
    { .name = "supportsSingleThreadExecutionRequests", .support = Support::No },
    { .name = "supportTerminateDebuggee", .support = Support::No },
    { .name = "supportSuspendDebuggee", .support = Support::No },
    { .name = "supportsANSIStyling", .support = Support::No },
});

/// What the client can do, of which the server reads this much. The enumerators are the rows of
/// ClientFeatureTable, in the same order.
enum class ClientFeature : uint8_t
{
    LinesStartAt1,
    ColumnsStartAt1,
    VariablePaging,
    VariableType,
    MemoryReferences,
    InvalidatedEvent,
};

/// The last ClientFeature enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastClientFeature = ClientFeature::InvalidatedEvent;

/// One row of ClientFeatureTable.
struct ClientFeatureRow
{
    ClientFeature feature; ///< The feature this row describes; equal to the row's index.
    std::string_view name; ///< The argument of `initialize` that tells of it.
    Support unsaid;        ///< What holds where the client does not say.
};

/// Every feature, one row per ClientFeature enumerator, in enumerator order.
inline constexpr auto ClientFeatureTable = std::to_array<ClientFeatureRow>({
    { .feature = ClientFeature::LinesStartAt1, .name = "linesStartAt1", .unsaid = Support::Yes },
    { .feature = ClientFeature::ColumnsStartAt1, .name = "columnsStartAt1", .unsaid = Support::Yes },
    { .feature = ClientFeature::VariablePaging, .name = "supportsVariablePaging", .unsaid = Support::No },
    { .feature = ClientFeature::VariableType, .name = "supportsVariableType", .unsaid = Support::No },
    { .feature = ClientFeature::MemoryReferences, .name = "supportsMemoryReferences", .unsaid = Support::No },
    { .feature = ClientFeature::InvalidatedEvent, .name = "supportsInvalidatedEvent", .unsaid = Support::No },
});

static_assert(meta::rowsAtEnumeratorIndex<LastClientFeature>(ClientFeatureTable, &ClientFeatureRow::feature),
              "ClientFeatureTable must hold one row per ClientFeature, at the index of its enumerator");

/// For each ClientFeature, whether the client has it.
using ClientFeatures = std::array<Support, ClientFeatureTable.size()>;

// ---------------------------------------------------------------------------------------------------------------
// Errors.

/// Why a request failed. The enumerators are the rows of RequestErrorTable, in the same order.
enum class RequestErrorCode : uint8_t
{
    BadMessage,
    Unsupported,
    WrongPhase,
    MissingMember,
    WrongKind,
    BadValue,
    NotStopped,
    WaitsForHost,
    Ending,
    Busy,
    Cancelled,
    LaunchFailed,
    StaleReference,   ///< A frame or a value of an earlier stop.
    ExpressionFailed, ///< An expression is wrong, or has no value here.
};

/// The last RequestErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRequestErrorCode = RequestErrorCode::ExpressionFailed;

/// Whether a client is asked to show an error to the person at once.
enum class ShowUser : uint8_t
{
    No,
    Yes,
};

/// One row of RequestErrorTable.
struct RequestErrorRow
{
    RequestErrorCode code;   ///< The error this row describes; equal to the row's index.
    std::string_view word;   ///< The response's `message` where the protocol defines one; else empty.
    std::string_view before; ///< What a person is told, before RequestError::detail,
    std::string_view after;  ///< and after it.
    ShowUser showUser;       ///< Whether to show it at once.
};

/// Every error, one row per RequestErrorCode enumerator, in enumerator order.
inline constexpr auto RequestErrorTable = std::to_array<RequestErrorRow>({
    { .code = RequestErrorCode::BadMessage,
      .word = "",
      .before = "the message is no request: ",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::Unsupported,
      .word = "",
      .before = "the request `",
      .after = "` is not supported",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::WrongPhase, .word = "", .before = "", .after = "", .showUser = ShowUser::No },
    { .code = RequestErrorCode::MissingMember,
      .word = "",
      .before = "the argument `",
      .after = "` is missing",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::WrongKind,
      .word = "",
      .before = "the argument ",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::BadValue, .word = "", .before = "", .after = "", .showUser = ShowUser::Yes },
    { .code = RequestErrorCode::NotStopped,
      .word = "notStopped",
      .before = "the program is not stopped",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::WaitsForHost,
      .word = "",
      .before = "the program waits for the host and can only be continued",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::Ending,
      .word = "",
      .before = "the program is being ended",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::Busy,
      .word = "",
      .before = "too many requests wait for the program to stop",
      .after = "",
      .showUser = ShowUser::Yes },
    { .code = RequestErrorCode::Cancelled,
      .word = "cancelled",
      .before = "the request was cancelled",
      .after = "",
      .showUser = ShowUser::No },
    { .code = RequestErrorCode::LaunchFailed,
      .word = "",
      .before = "",
      .after = "",
      .showUser = ShowUser::Yes },
    { .code = RequestErrorCode::StaleReference,
      .word = "",
      .before = "it belongs to an earlier stop",
      .after = "",
      .showUser = ShowUser::No },
    // A hover over any word asks for one.
    { .code = RequestErrorCode::ExpressionFailed,
      .word = "",
      .before = "",
      .after = "",
      .showUser = ShowUser::No },
});

static_assert(meta::rowsAtEnumeratorIndex<LastRequestErrorCode>(RequestErrorTable, &RequestErrorRow::code),
              "RequestErrorTable must hold one row per RequestErrorCode, at the index of its enumerator");

/// Why a request failed.
struct RequestError
{
    RequestErrorCode code;   ///< Why.
    std::string detail = {}; ///< What the row's sentence is about; empty where it says all.

    /// Compares two failures.
    [[nodiscard]] bool operator==(RequestError const&) const = default;
};

// ---------------------------------------------------------------------------------------------------------------
// Stops.

/// Why the client is told that the guest stopped. The enumerators are the rows of StopKindTable, in the same
/// order.
enum class StopKind : uint8_t
{
    Breakpoint,
    FunctionBreakpoint,
    InstructionBreakpoint,
    Step,
    Pause,
    Entry,
    Exception,
};

/// The last StopKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastStopKind = StopKind::Exception;

/// One row of StopKindTable.
struct StopKindRow
{
    StopKind kind;           ///< The kind this row describes; equal to the row's index.
    std::string_view reason; ///< The `reason` of a `stopped` event.
};

/// Every kind, one row per StopKind enumerator, in enumerator order.
inline constexpr auto StopKindTable = std::to_array<StopKindRow>({
    { .kind = StopKind::Breakpoint, .reason = "breakpoint" },
    { .kind = StopKind::FunctionBreakpoint, .reason = "function breakpoint" },
    { .kind = StopKind::InstructionBreakpoint, .reason = "instruction breakpoint" },
    { .kind = StopKind::Step, .reason = "step" },
    { .kind = StopKind::Pause, .reason = "pause" },
    { .kind = StopKind::Entry, .reason = "entry" },
    { .kind = StopKind::Exception, .reason = "exception" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastStopKind>(StopKindTable, &StopKindRow::kind),
              "StopKindTable must hold one row per StopKind, at the index of its enumerator");

/// The kinds of exception a person asks to stop at. The enumerators are the rows of ExceptionFilterTable, in
/// the same order.
enum class ExceptionFilter : uint8_t
{
    Trap,
    Throw,
};

/// The last ExceptionFilter enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastExceptionFilter = ExceptionFilter::Throw;

/// Whether the guest stops at what a filter names.
enum class Stops : uint8_t
{
    No,
    Yes,
};

/// One row of ExceptionFilterTable.
struct ExceptionFilterRow
{
    ExceptionFilter filter;       ///< The filter this row describes; equal to the row's index.
    std::string_view name;        ///< Its `filter`.
    std::string_view label;       ///< What a person reads beside the check box.
    std::string_view description; ///< More of it.
    Stops byDefault;              ///< Whether it is on until the client says otherwise.
};

/// Every filter, one row per ExceptionFilter enumerator, in enumerator order.
inline constexpr auto ExceptionFilterTable = std::to_array<ExceptionFilterRow>({
    { .filter = ExceptionFilter::Trap,
      .name = "trap",
      .label = "Traps",
      .description = "Stops where the program traps, before its frames are gone.",
      .byDefault = Stops::Yes },
    { .filter = ExceptionFilter::Throw,
      .name = "throw",
      .label = "Thrown exceptions",
      .description = "Stops where the program throws an exception, caught or not.",
      .byDefault = Stops::No },
});

static_assert(meta::rowsAtEnumeratorIndex<LastExceptionFilter>(ExceptionFilterTable,
                                                               &ExceptionFilterRow::filter),
              "ExceptionFilterTable must hold one row per ExceptionFilter, at the index of its enumerator");

// ---------------------------------------------------------------------------------------------------------------
// The launch.

/// The keys of a launch the session knows: those it reads itself, and those editors add for themselves. It
/// warns of every other that the launcher did not read, but one that begins with EditorKeyPrefix.
inline constexpr auto KnownLaunchKeys = std::to_array<std::string_view>({
    "noDebug",
    "stopOnEntry",
    "builtInFormatters",
    "type",
    "request",
    "name",
});

/// How a launch key begins that an editor adds for itself.
inline constexpr auto EditorKeyPrefix = std::string_view { "__" };

} // namespace isoline::dap
