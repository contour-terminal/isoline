// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iosfwd>
#include <span>
#include <string>
#include <string_view>

#include <isoline/api/Module.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/text/TextLimits.hpp>

// The verbs of the isoline tool, as table rows: what each is called, what it does, and the function
// that does it. IsolineApp turns the rows into commands; adding a verb (P8's `aot` and `run`) is adding
// a row.
namespace isoline::cli
{

/// What a verb's run ends with: the process's exit status (D15). The tool's own failures live in a
/// reserved band, 125 to 127; a trap is 134 on every OS (P14a D10). Any other value is a component's own
/// exit status, which `run` passes through unchanged, 125 to 127 included: the enumerators name the tool's
/// values, and a guest's is any uint8_t.
enum class ExitCode : uint8_t
{
    Success = 0,         ///< The verb did what it was asked.
    Trapped = 134,       ///< The guest trapped or exhausted a limit (wasmtime's Unix value, on every OS).
    ToolFailure = 125,   ///< The command line is wrong, a file could not be read or written, memory ran
                         ///< out, or the tool failed in a way it does not expect.
    InputRefused = 126,  ///< The input cannot be run here: malformed, invalid, or past a limit.
    InputNotFound = 127, ///< The input file does not exist.
};

/// What docs/cli.md's exit status table and the help say of Success, which no refusal ends a run with.
inline constexpr auto SuccessMeaning = std::string_view { "none: the verb did what was asked" };

/// Why a verb, or the command line naming it, failed: one row of Refusals each.
enum class Refusal : uint8_t
{
    CommandLine,      ///< The command line is wrong: an unknown verb or option, a missing operand.
    OutputIsInput,    ///< The output names the input, which writing it would destroy.
    BinaryToTerminal, ///< A binary would be written to a terminal.
    Unreadable,       ///< The input could not be read.
    Unwritable,       ///< The output could not be written.
    OutOfMemory,      ///< The host ran out of memory (std::bad_alloc).
    InternalError,    ///< Any other exception.
    NotInvocable,     ///< `run`: the export to call is missing, not a function, or not given these arguments.
    InputTooLarge,    ///< The input is larger than its limit.
    TextMalformed,    ///< The text does not read as a module, component text included.
    ModuleMalformed,  ///< The binary does not decode.
    ModuleInvalid,    ///< The module decodes but does not validate.
    TextTooLarge,     ///< The module's text would be larger than the text limit.
    PageSizeNotWritable, ///< A memory's page size is one the text format cannot say.
    EngineRefused,       ///< The engine cannot run the module: the compiler refused it, or the host.
    ComponentInput,      ///< `aot`: the input is a component; `run`: a component given --invoke.
    ImportsUnprovided,   ///< `run`: the module imports what the tool provides none of.
    InputNotFound,       ///< The input does not exist.
    Trapped,             ///< The guest trapped or exhausted a limit (`run`, P8 Task 15).
    ObjectInput,         ///< `aot`: the input is an object, which is already compiled.
    KeyUnavailable,      ///< `aot`, `run`: the per-user key cannot be opened or created, or is exposed.
    ObjectTooLarge,      ///< `aot`: the module compiles to an object larger than an object may be.
    NotACommand,         ///< `run`: the component exports no wasi:cli/run (P14a).
    GrantRefused,        ///< `run`: a directory grant cannot be given: missing, or holding the key (P14a D9).
    HostFailure,         ///< `run`: the WASI host failed, not the guest (P14a D10).
    NotAService,         ///< `serve`: the component exports no wasi:http/handler (P14b D9).
    ListenFailed,        ///< `serve`: the address to listen on cannot be listened on (P14b D9).
};

/// The last Refusal enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRefusal = Refusal::ListenFailed;

/// One row of Refusals: a refusal, the exit code it ends the run with, and what it means.
struct RefusalRow
{
    Refusal refusal;          ///< The refusal, at its enumerator's index.
    ExitCode exitCode;        ///< What the run exits with.
    std::string_view meaning; ///< A sentence for the documentation.
};

/// Every refusal and its exit code. docs/cli.md's exit status table lists the same.
inline constexpr auto Refusals = std::to_array<RefusalRow>({
    { .refusal = Refusal::CommandLine,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the command line is wrong" },
    { .refusal = Refusal::OutputIsInput,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the output names the input" },
    { .refusal = Refusal::BinaryToTerminal,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "a binary would be written to a terminal" },
    { .refusal = Refusal::Unreadable,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the input cannot be read" },
    { .refusal = Refusal::Unwritable,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the output cannot be written" },
    { .refusal = Refusal::OutOfMemory,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the host ran out of memory" },
    { .refusal = Refusal::InternalError,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the tool failed unexpectedly" },
    { .refusal = Refusal::NotInvocable,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the export cannot be called as asked" },
    { .refusal = Refusal::InputTooLarge,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the input is too large" },
    { .refusal = Refusal::TextMalformed,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the text is malformed" },
    { .refusal = Refusal::ModuleMalformed,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the binary is malformed" },
    { .refusal = Refusal::ModuleInvalid,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the module is invalid" },
    { .refusal = Refusal::TextTooLarge,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the module's text would be too large" },
    { .refusal = Refusal::PageSizeNotWritable,
      .exitCode = ExitCode::InputRefused,
      .meaning = "a page size the text format cannot say" },
    { .refusal = Refusal::EngineRefused,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the engine cannot run the module" },
    { .refusal = Refusal::ComponentInput,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the input is a component, which aot does not take and run does not --invoke" },
    { .refusal = Refusal::ImportsUnprovided,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the module or component imports what run does not provide" },
    { .refusal = Refusal::InputNotFound,
      .exitCode = ExitCode::InputNotFound,
      .meaning = "the input does not exist" },
    { .refusal = Refusal::Trapped, .exitCode = ExitCode::Trapped, .meaning = "the guest trapped" },
    { .refusal = Refusal::ObjectInput,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the input is an object, which aot does not take" },
    { .refusal = Refusal::KeyUnavailable,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "the per-user key cannot be opened or is exposed" },
    { .refusal = Refusal::ObjectTooLarge,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the module compiles to an object larger than an object may be" },
    { .refusal = Refusal::NotACommand,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the component is not a wasi:cli/command component" },
    { .refusal = Refusal::GrantRefused,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "a granted directory cannot be opened or holds the key" },
    { .refusal = Refusal::HostFailure, .exitCode = ExitCode::ToolFailure, .meaning = "the WASI host failed" },
    { .refusal = Refusal::NotAService,
      .exitCode = ExitCode::InputRefused,
      .meaning = "the component is not a wasi:http/service component, which serve runs" },
    { .refusal = Refusal::ListenFailed,
      .exitCode = ExitCode::ToolFailure,
      .meaning = "serve cannot listen on the address given" },
});

static_assert(meta::firstMisplacedRow<LastRefusal>(Refusals, &RefusalRow::refusal) == meta::NoMisplacedRow,
              "Refusals must hold one row per Refusal, at the index of its enumerator");

/// The exit code a refusal ends a run with.
/// @param refusal The refusal.
/// @return Its row's exit code.
[[nodiscard]] constexpr ExitCode exitCodeOf(Refusal refusal) noexcept
{
    return Refusals[static_cast<std::size_t>(refusal)].exitCode;
}

/// A verb that failed: why, and the diagnostic line that says so, in the form
/// `<file>[:<line>:<column>]: error[ at offset 0x<hex>]: <message>`.
struct Failure
{
    Refusal refusal;     ///< Why it failed.
    std::string message; ///< The diagnostic, without a line end.
};

/// The failure an exception in flight means: OutOfMemory for std::bad_alloc, else InternalError. Call
/// it in a catch handler only.
/// @param subject What the diagnostic names first: the input's path, or the program's name.
/// @return The failure.
[[nodiscard]] Failure failureOfCurrentException(std::string_view subject);

/// The failure a component's load reports.
/// @param error Why component::api::Component::load() refused it.
/// @param input The input's path.
/// @return The failure.
[[nodiscard]] Failure componentLoadFailure(component::api::ComponentLoadError const& error,
                                           std::string_view input);

/// The failure an api::Engine refused a compiled module with. The binary has no place in the text,
/// so a validation error is placed by its function and instruction.
/// @param error Why it was refused.
/// @param input The text's path.
/// @return The failure.
[[nodiscard]] Failure loadFailure(api::LoadError const& error, std::string_view input);

/// Everything a verb runs with but its arguments. Its members are borrowed: what they name outlives the
/// verb's task.
struct VerbContext
{
    IFileAccess& files;        ///< Where it reads and writes.
    std::ostream& output;      ///< Where it prints what it answers: `run`'s results.
    std::ostream& diagnostics; ///< Where it reports a failure, one line each.
    /// The host's collaborators: the CPU features compiled code may use, the page size, the fault handler,
    /// and the file system, randomness, clock and user directories the key and the cache are opened with.
    ToolEnvironment& environment;
    FeatureChoice features = FeatureChoice::All; ///< The proposals the input may use.
    /// The limits of text: the largest source compile reads and the largest text disassemble writes
    /// (maxSourceBytes), and the largest module either reads or produces (maxModuleBytes).
    text::TextLimits limits;
    /// The largest object `aot` seals: what a reader of objects accepts, the default of every shipped one.
    cache::ObjectLimits objects {};
};

/// Compiles a text module or component to a binary: reads it, compiles it (component::text::Forms),
/// loads it into an api::Engine of the chosen features (which decodes and validates it, spec §13's thin
/// client) or, for a component, through component::api::Component::load() under the WASI 0.3 features,
/// and writes it.
///
/// A text error is reported at its place, `<input>:<line>:<column>: error: <message>`. A decode or
/// validation error has no place in the text (the compiled binary carries no source map), so it is
/// reported as `<input>: error: function <N>, instruction <M>: <message>` within a body, else
/// `<input>: error: <message>`.
/// @param context The files, the diagnostics, the features and the limits.
/// @param arguments The text's path, the input (StandardStreamPath: standard input; at most
///        limits.maxSourceBytes), and the binary's, the output (StandardStreamPath: standard output),
///        written only on success; the output is given (OutputRule::Required).
/// @return Success, or the exit code of the refusal reported.
[[nodiscard]] core::async::Task<ExitCode> compileVerb(VerbContext context, VerbArguments arguments);

/// Disassembles a binary to text: reads it, picks its BinaryFormats row by its preamble, decodes it,
/// and writes its text.
///
/// The binary is decoded with binary::decodeModule, not loaded by an api::Engine: it is decoded and not
/// validated, as the writer prints any module that decodes, valid or not. A decode error is reported
/// as `<input>: error at offset 0x<hex>: <message>`.
/// @param context The files, the diagnostics, the features and the limits.
/// @param arguments The binary's path, the input (StandardStreamPath: standard input; at most
///        limits.maxModuleBytes), and the text's, the output (StandardStreamPath: standard output),
///        written only on success; the output is given (OutputRule::Required).
/// @return Success, or the exit code of the refusal reported.
[[nodiscard]] core::async::Task<ExitCode> disassembleVerb(VerbContext context, VerbArguments arguments);

/// Runs a core module or an object: reads it, as a binary, as text, which it compiles, or as an object `aot`
/// made; refuses a module that imports anything before compiling it; loads it into the engine `--engine`
/// names (engineConfigFrom()) and calls the export `--invoke` names (`_start` by default) with the trailing
/// arguments (parseArgument()) in a store fitted to this thread, printing its results one per line
/// (formatResult()).
///
/// A module on the compiled engine is loaded through the per-user cache (`--no-cache`, `--cache-dir`,
/// `--cache-max-bytes`): a verified entry loads without compiling; otherwise the module is compiled, sealed,
/// stored and loaded from the sealed object; an entry the engine refuses counts as a miss and is replaced.
/// A cache that cannot be opened or written is one `<input>: warning: …` line, never a failure. An object
/// is verified under the per-user key, checked to run
/// on this host before any engine exists, and loaded on the engine its identity names; an option that
/// disagrees with that engine is CommandLine; one made by another build of isoline is InputRefused.
///
/// A trap, an exhausted limit and an exception nothing caught end the run with Trapped, reported as
/// `<input>: trap: <message>`; any other failure as `compile`'s are.
/// @param context The files, the output for the results, the diagnostics, the CPU probe, the features and
///        the limits: a binary of at most limits.maxModuleBytes, a text of at most limits.maxSourceBytes, or
///        an object of at most objects.maxObjectBytes.
/// @param arguments The module's path, the input (StandardStreamPath: standard input), the engine, the
///        export and its arguments (TrailingArguments::Allowed).
/// @return Success, or the exit code of the refusal reported.
[[nodiscard]] core::async::Task<ExitCode> runVerb(VerbContext context, VerbArguments arguments);

/// `aot`: compiles a core module for the compiled engine and writes it as a sealed object (an `.isoline`),
/// under the per-user key, which it creates owner-only where missing.
/// @param context The files, the streams, the environment, the features and the limits.
/// @param arguments The input, `-o`, and the engine options.
/// @return Success; or the failure's exit code, reported on the diagnostics.
[[nodiscard]] core::async::Task<ExitCode> aotVerb(VerbContext context, VerbArguments arguments);

/// `serve`: serves a wasi:http/service component (P14b D9). It starts receiving termination requests first,
/// loads the component (refusing one without a wasi:http/handler export, NotAService), opens the key
/// directory, makes one store to check the grants and the imports, listens on `--listen` (ListenFailed), and
/// writes `isoline: serving http://ADDRESS:PORT/` as its first line on the diagnostics, the port the one it
/// got. Each request is then served by a store of its own (a fresh WasiContext of the grants, standard input
/// at its end), until SIGINT or SIGTERM (Ctrl-C, Ctrl-Break or a closed console on Windows): it stops
/// accepting, closes idle connections, lets the requests in flight finish within `--drain-timeout`, closes
/// what remains, writes the call log (`--wasi-call-log`) and exits with Success. The call log is on disk as
/// it grows too, so a serve ended by a termination it never hears (TerminateProcess) still leaves it.
/// @param context The files, the streams, the environment (its loop, its termination requests), the features.
/// @param arguments The component's path, the engine, the grants, the network and the serve's bounds.
/// @return Success once it drained; or the failure's exit code, reported on the diagnostics.
[[nodiscard]] core::async::Task<ExitCode> serveVerb(VerbContext context, VerbArguments arguments);

/// `debug`: a server of the Debug Adapter Protocol for one client, an editor, which started the tool and
/// talks to it over its standard input and output (ToolEnvironment::debugClient). The program to run comes
/// with the client's `launch` (LaunchArguments.hpp); it is run as `run` runs it, on the interpreter. Nothing
/// else is written to standard output.
/// @param context The files, the diagnostics, the environment (its loop, its client) and the limits.
/// @param arguments `--log`; there is no input.
/// @return Success once the client went; Unreadable's exit code where what it sent was no message, or its
/// stream
///         failed, with the reason on the diagnostics or in the log. The program's exit code is the client's
///         to know, not this one.
[[nodiscard]] core::async::Task<ExitCode> debugVerb(VerbContext context, VerbArguments arguments);

/// What runs a verb: its context and its arguments, both by value, as the task keeps them.
using VerbFunction = core::async::Task<ExitCode> (*)(VerbContext, VerbArguments);

/// Whether a verb needs `-o`.
enum class OutputRule : uint8_t
{
    None,     ///< It writes no output file (`run`).
    Required, ///< It writes one, which the command line must name.
};

/// The options of the verbs that turn one form of a module into another: compile and disassemble.
inline constexpr auto ConversionOptions =
    std::to_array<VerbOption>({ VerbOption::Output, VerbOption::Features });

/// The options of `run`: a core module's, and a component's grants (P14a).
inline constexpr auto RunOptions = std::to_array<VerbOption>({ VerbOption::Engine,
                                                               VerbOption::Bounds,
                                                               VerbOption::Mode,
                                                               VerbOption::CpuFeatures,
                                                               VerbOption::Features,
                                                               VerbOption::Invoke,
                                                               VerbOption::NoCache,
                                                               VerbOption::CacheDirectory,
                                                               VerbOption::CacheMaxBytes,
                                                               VerbOption::Directory,
                                                               VerbOption::ReadOnlyDirectory,
                                                               VerbOption::Environment,
                                                               VerbOption::WorkingDirectory,
                                                               VerbOption::WasiCallLog,
                                                               VerbOption::PrepareOnly,
                                                               VerbOption::AllowConnect,
                                                               VerbOption::AllowBind,
                                                               VerbOption::AllowListen,
                                                               VerbOption::AllowLookup,
                                                               VerbOption::InheritNetwork,
                                                               VerbOption::TlsTrust });

/// The options `aot` takes: where its object goes, and the engine it is compiled for, which `run` must
/// choose alike to find the object again.
inline constexpr auto AotOptions = std::to_array<VerbOption>({ VerbOption::Output,
                                                               VerbOption::Engine,
                                                               VerbOption::Bounds,
                                                               VerbOption::Mode,
                                                               VerbOption::CpuFeatures,
                                                               VerbOption::Features });

/// The options of `serve`: a component's engine, grants and network, and the serve's own bounds (P14b D9).
inline constexpr auto ServeOptions = std::to_array<VerbOption>({ VerbOption::Engine,
                                                                 VerbOption::Bounds,
                                                                 VerbOption::Mode,
                                                                 VerbOption::CpuFeatures,
                                                                 VerbOption::Features,
                                                                 VerbOption::Directory,
                                                                 VerbOption::ReadOnlyDirectory,
                                                                 VerbOption::Environment,
                                                                 VerbOption::WorkingDirectory,
                                                                 VerbOption::WasiCallLog,
                                                                 VerbOption::AllowConnect,
                                                                 VerbOption::AllowBind,
                                                                 VerbOption::AllowListen,
                                                                 VerbOption::AllowLookup,
                                                                 VerbOption::InheritNetwork,
                                                                 VerbOption::TlsTrust,
                                                                 VerbOption::Listen,
                                                                 VerbOption::MaxConnections,
                                                                 VerbOption::DrainTimeout,
                                                                 VerbOption::MaxConcurrentRequests,
                                                                 VerbOption::MaxQueuedRequests,
                                                                 VerbOption::RequestTimeout,
                                                                 VerbOption::PostResponseGrace,
                                                                 VerbOption::MemoryBudget });

/// The options of `debug`.
inline constexpr auto DebugOptions = std::to_array<VerbOption>({ VerbOption::Log });

/// One verb of the tool.
struct VerbRow
{
    std::string_view name;                       ///< What the command line calls it.
    std::string_view help;                       ///< One line for the usage text.
    std::span<VerbOption const> options;         ///< The options it takes.
    OperandRule operand = OperandRule::Required; ///< Whether it takes an input.
    OutputRule output;                           ///< Whether it needs `-o`.
    TrailingArguments trailing;                  ///< What may follow its input.
    VerbFunction run;                            ///< What runs it.
};

/// Every verb of the tool. Adding one is adding a row.
inline constexpr auto Verbs = std::to_array<VerbRow>({
    { .name = "compile",
      .help = "Compiles a text module (.wat) to a binary (.wasm).",
      .options = ConversionOptions,
      .operand = OperandRule::Required,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &compileVerb },
    { .name = "disassemble",
      .help = "Writes a binary (.wasm) as text (.wat).",
      .options = ConversionOptions,
      .operand = OperandRule::Required,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &disassembleVerb },
    { .name = "run",
      .help = "Runs a module (.wasm, .wat) or an object (.isoline): calls its _start, or the export "
              "--invoke names; or runs a wasi:cli/command component with the grants given.",
      .options = RunOptions,
      .operand = OperandRule::Required,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Allowed,
      .run = &runVerb },
    { .name = "aot",
      .help = "Compiles a core module (.wasm) to an object (.isoline) that run loads without compiling.",
      .options = AotOptions,
      .operand = OperandRule::Required,
      .output = OutputRule::Required,
      .trailing = TrailingArguments::Refused,
      .run = &aotVerb },
    { .name = "serve",
      .help = "Serves a wasi:http/service component over HTTP, a store per request, until interrupted.",
      .options = ServeOptions,
      .operand = OperandRule::Required,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Refused,
      .run = &serveVerb },
    { .name = "debug",
      .help =
          "Serves an editor over the Debug Adapter Protocol, on standard input and output: the editor starts "
          "it and names the module or component to debug.",
      .options = DebugOptions,
      .operand = OperandRule::None,
      .output = OutputRule::None,
      .trailing = TrailingArguments::Refused,
      .run = &debugVerb },
});

static_assert(meta::firstRepeatedKey(Verbs, &VerbRow::name) == meta::NoRepeatedKey,
              "Verbs must name each verb once, as the command line runs the first row it names");
static_assert(std::ranges::all_of(Verbs,
                                  [](VerbRow const& row) {
                                      return row.operand == OperandRule::Required
                                             || row.trailing == TrailingArguments::Refused;
                                  }),
              "Verbs' trailing arguments follow an input, so a verb without one takes none");

/// The syntax @p verb's command line is parsed by.
/// @param verb The verb.
/// @return Its name, options, operand and trailing rule.
[[nodiscard]] constexpr VerbSyntax syntaxOf(VerbRow const& verb) noexcept
{
    return VerbSyntax {
        .verb = verb.name, .options = verb.options, .trailing = verb.trailing, .operand = verb.operand
    };
}

/// The magic number and version a binary starts with.
using Preamble = std::array<std::byte, 8>;

/// What disassembles one kind of binary.
using Disassembler = std::expected<std::string, Failure> (*)(std::span<std::byte const> bytes,
                                                             VerbContext const& context,
                                                             std::string_view input);

/// What a binary holds.
enum class BinaryKind : uint8_t
{
    CoreModule, ///< A core module, which every verb takes.
    Component,  ///< A component, which `compile`, `disassemble` and `run` take.
};

/// One kind of binary the verbs read: its preamble, what it holds and what disassembles it.
struct BinaryFormat
{
    Preamble preamble;        ///< The first eight bytes of such a binary.
    BinaryKind kind;          ///< What such a binary holds.
    Disassembler disassemble; ///< What disassembles it.
};

/// How many of a preamble's bytes are WebAssembly's magic number, `\0asm`, which every binary starts with.
inline constexpr auto MagicBytes = std::size_t { 4 };

/// Disassembles a core module: decodes it with the chosen features and writes it with a ModuleWriter.
/// @param bytes The binary.
/// @param context The features and limits.
/// @param input The binary's path, for diagnostics.
/// @return The text, or the failure: a decode error, or a module the writer refuses.
[[nodiscard]] std::expected<std::string, Failure> disassembleCoreModule(std::span<std::byte const> bytes,
                                                                        VerbContext const& context,
                                                                        std::string_view input);

/// Disassembles a component: decodes it (binary::decodeComponent, every gated feature admitted) and
/// writes it with a component::text::ComponentWriter, its core modules decoded under every core feature.
/// @param bytes The binary.
/// @param context The limits.
/// @param input The binary's path, for diagnostics.
/// @return The text, or the failure: a decode error, a core module that does not decode, or a text the
///         writer refuses.
[[nodiscard]] std::expected<std::string, Failure> disassembleComponent(std::span<std::byte const> bytes,
                                                                       VerbContext const& context,
                                                                       std::string_view input);

/// Every kind of binary, by preamble. A binary that starts with none of them is read as a core module,
/// whose decoder reports what is wrong with its preamble.
inline constexpr auto BinaryFormats = std::to_array<BinaryFormat>({
    { .preamble = { std::byte { 0x00 },
                    std::byte { 0x61 },
                    std::byte { 0x73 },
                    std::byte { 0x6d },
                    std::byte { 0x01 },
                    std::byte { 0x00 },
                    std::byte { 0x00 },
                    std::byte { 0x00 } },
      .kind = BinaryKind::CoreModule,
      .disassemble = &disassembleCoreModule },
    { .preamble = { std::byte { 0x00 },
                    std::byte { 0x61 },
                    std::byte { 0x73 },
                    std::byte { 0x6d },
                    std::byte { 0x0d },
                    std::byte { 0x00 },
                    std::byte { 0x01 },
                    std::byte { 0x00 } },
      .kind = BinaryKind::Component,
      .disassemble = &disassembleComponent },
});

static_assert(meta::firstRepeatedKey(BinaryFormats, &BinaryFormat::preamble) == meta::NoRepeatedKey,
              "BinaryFormats must hold each preamble once, as disassemble takes the first row it matches");
static_assert(std::ranges::all_of(BinaryFormats,
                                  [](BinaryFormat const& row) {
                                      return std::ranges::equal(
                                          std::span { row.preamble }.first(MagicBytes),
                                          std::span { BinaryFormats.front().preamble }.first(MagicBytes));
                                  }),
              "BinaryFormats' preambles must share the magic number, by which a binary is told from text");

} // namespace isoline::cli
