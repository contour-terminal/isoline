// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/cli/CLI.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/meta/EnumRows.hpp>

// A verb's command line: its options, as table rows, its one operand, the input, and, for a verb that
// passes them on, the arguments after it.
namespace isoline::cli
{

/// An option a verb may take: one row of VerbOptions each. A verb names the ones it takes
/// (VerbRow::options).
enum class VerbOption : uint8_t
{
    Output,            ///< `-o`/`--output`: where the result goes.
    Features,          ///< `--features`: the proposals the input may use.
    Engine,            ///< `--engine`: the engine that runs the input (D14).
    Bounds,            ///< `--bounds`: how memory accesses are bounds-checked (D14).
    Mode,              ///< `--mode`: production or deterministic execution (D14).
    CpuFeatures,       ///< `--cpu-features`: the CPU features compiled code may use (D14).
    Invoke,            ///< `--invoke`: the export to call (D14).
    NoCache,           ///< `--no-cache`: neither read nor write the cache (D14).
    CacheDirectory,    ///< `--cache-dir`: where the cache lies instead of the user's cache directory (D14).
    CacheMaxBytes,     ///< `--cache-max-bytes`: the most bytes the cache holds (D14).
    Directory,         ///< `--dir`: a directory granted to a component, read-write (P14a D9).
    ReadOnlyDirectory, ///< `--read-only-dir`: a directory granted to a component, read-only (P14a D9).
    Environment,       ///< `--env`: an environment variable granted to a component (P14a D9).
    WorkingDirectory,  ///< `--cwd`: a component's initial working directory (P14a).
    WasiCallLog,       ///< `--wasi-call-log`: where the WASI functions a component reached are listed (D11).
    PrepareOnly,       ///< `--prepare-only`: load a component and exit, running nothing (D12).
    AllowConnect,      ///< `--allow-connect`: an address a component may connect to (P14b D10).
    AllowBind,         ///< `--allow-bind`: an address a component may bind (P14b D10).
    AllowListen,       ///< `--allow-listen`: an address a component may listen on (P14b D10).
    AllowLookup,       ///< `--allow-lookup`: a name a component may look up (P14b D10).
    InheritNetwork,    ///< `--inherit-network`: every network operation allowed (P14b D10).
    TlsTrust,          ///< `--tls-trust`: what a component's TLS connections trust (P14b D8).
    Listen,            ///< `--listen`: where `serve` accepts connections (P14b D9).
    MaxConnections,    ///< `--max-connections`: the connections `serve` holds at once (P14b D9).
    DrainTimeout,      ///< `--drain-timeout`: how long `serve` drains its requests once asked to stop (D9).
    MaxConcurrentRequests, ///< `--max-concurrent-requests`: the requests `serve` gives a store at once (D9).
    MaxQueuedRequests,     ///< `--max-queued-requests`: the requests `serve` lets wait for one (D9).
    RequestTimeout,        ///< `--request-timeout`: a request's deadline, its store interrupted past it (D9).
    PostResponseGrace,     ///< `--post-response-grace`: how long a store runs on after its response (D9).
    MemoryBudget, ///< `--memory-budget`: the bytes `serve`'s stores may take together, worst case (D9).
    Log,          ///< `--log`: where `debug` writes its own messages.
};

/// The last VerbOption enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastVerbOption = VerbOption::Log;

/// Whether an option takes a value.
enum class OptionKind : uint8_t
{
    Value, ///< It is given a value: `--name VALUE` or `--name=VALUE`.
    Flag,  ///< It is given or not, with no value: `--name`.
    /// It is given a value, and may be given again: every value is kept, in order (`--dir A --dir B`).
    Repeated,
};

/// The `--engine` values (D14).
inline constexpr auto EngineChoiceNames =
    std::to_array<std::string_view>({ "compiled", "interpreter", "reference" });
/// The `--bounds` values (D14).
inline constexpr auto BoundsChoiceNames = std::to_array<std::string_view>({ "explicit", "guard-pages" });
/// The `--mode` values (D14).
inline constexpr auto ModeChoiceNames = std::to_array<std::string_view>({ "production", "deterministic" });
/// The `--cpu-features` values (D14).
inline constexpr auto CpuFeatureChoiceNames = std::to_array<std::string_view>({ "native", "baseline" });

/// One option a verb may take.
struct VerbOptionRow
{
    VerbOption option;            ///< The option, at its enumerator's index.
    char shortName;               ///< Its one-letter spelling, or '\0' for none.
    std::string_view name;        ///< Its long spelling, and its key in the parsed options.
    OptionKind kind;              ///< Whether it takes a value.
    std::string_view placeholder; ///< What its value is called in the usage text; empty for a flag.
    std::string_view
        defaultValue; ///< Its value when it is not given; empty for none (VerbArguments::value()).
    std::span<std::string_view const> choices; ///< The values it accepts; empty for any.
    std::string_view choiceName; ///< What a value is called where one outside @c choices is refused.
    std::string_view help;       ///< Its line in the usage text.
    /// For a value that spells a number: the least it accepts (0 accepts every number); a verb that parses
    /// the number refuses a smaller one.
    std::uint64_t minimum = 0;
};

/// Every option a verb may take. Adding one is adding a row, and naming it in the verbs that take it.
/// The engine's default depends on the host (D14's row per architecture), so it is none here: the verb
/// that takes it decides.
inline constexpr auto VerbOptions = std::to_array<VerbOptionRow>({
    { .option = VerbOption::Output,
      .shortName = 'o',
      .name = "output",
      .kind = OptionKind::Value,
      .placeholder = "FILE",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Where to write the result; - is standard output. Required." },
    { .option = VerbOption::Features,
      .shortName = '\0',
      .name = "features",
      .kind = OptionKind::Value,
      .placeholder = "SET",
      .defaultValue = "all",
      .choices = FeatureChoiceNames,
      .choiceName = "feature set",
      .help = "The proposals the input may use: all (the default) or wasm3." },
    { .option = VerbOption::Engine,
      .shortName = '\0',
      .name = "engine",
      .kind = OptionKind::Value,
      .placeholder = "ENGINE",
      .defaultValue = {},
      .choices = EngineChoiceNames,
      .choiceName = "engine",
      .help = "The engine: compiled (the default where the host has a code generator), interpreter or "
              "reference." },
    { .option = VerbOption::Bounds,
      .shortName = '\0',
      .name = "bounds",
      .kind = OptionKind::Value,
      .placeholder = "BOUNDS",
      .defaultValue = "explicit",
      .choices = BoundsChoiceNames,
      .choiceName = "bounds mode",
      .help = "How memory accesses are checked: explicit (the default) or guard-pages." },
    { .option = VerbOption::Mode,
      .shortName = '\0',
      .name = "mode",
      .kind = OptionKind::Value,
      .placeholder = "MODE",
      .defaultValue = "production",
      .choices = ModeChoiceNames,
      .choiceName = "mode",
      .help = "How the input runs: production (the default) or deterministic." },
    { .option = VerbOption::CpuFeatures,
      .shortName = '\0',
      .name = "cpu-features",
      .kind = OptionKind::Value,
      .placeholder = "CPU",
      .defaultValue = "native",
      .choices = CpuFeatureChoiceNames,
      .choiceName = "CPU feature set",
      .help = "The CPU features compiled code may use: native (the default, this host's) or baseline." },
    { .option = VerbOption::Invoke,
      .shortName = '\0',
      .name = "invoke",
      .kind = OptionKind::Value,
      .placeholder = "EXPORT",
      .defaultValue = "_start",
      .choices = {},
      .choiceName = {},
      .help = "The export to call: _start by default." },
    { .option = VerbOption::NoCache,
      .shortName = '\0',
      .name = "no-cache",
      .kind = OptionKind::Flag,
      .placeholder = {},
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Neither reads nor writes the cache." },
    { .option = VerbOption::CacheDirectory,
      .shortName = '\0',
      .name = "cache-dir",
      .kind = OptionKind::Value,
      .placeholder = "DIRECTORY",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "The cache's directory, instead of the user's cache directory." },
    { .option = VerbOption::CacheMaxBytes,
      .shortName = '\0',
      .name = "cache-max-bytes",
      .kind = OptionKind::Value,
      .placeholder = "BYTES",
      .defaultValue = "268435456",
      .choices = {},
      .choiceName = {},
      .help = "The most bytes the cache holds: 268435456 (256 MiB) by default; at least 1, --no-cache "
              "turns the cache off.",
      .minimum = 1 },
    { .option = VerbOption::Directory,
      .shortName = '\0',
      .name = "dir",
      .kind = OptionKind::Repeated,
      .placeholder = "HOST[::GUEST]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Grants a component the directory HOST, read-write, as GUEST (by default, the same path). "
              "Repeatable." },
    { .option = VerbOption::ReadOnlyDirectory,
      .shortName = '\0',
      .name = "read-only-dir",
      .kind = OptionKind::Repeated,
      .placeholder = "HOST[::GUEST]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Grants a component the directory HOST, read-only, as GUEST. Repeatable." },
    { .option = VerbOption::Environment,
      .shortName = '\0',
      .name = "env",
      .kind = OptionKind::Repeated,
      .placeholder = "NAME[=VALUE]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Passes a component the variable NAME, with VALUE, or the tool's own value. Repeatable." },
    { .option = VerbOption::WorkingDirectory,
      .shortName = '\0',
      .name = "cwd",
      .kind = OptionKind::Value,
      .placeholder = "GUEST",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "A component's initial working directory, by its guest path: none by default." },
    { .option = VerbOption::WasiCallLog,
      .shortName = '\0',
      .name = "wasi-call-log",
      .kind = OptionKind::Value,
      .placeholder = "FILE",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Writes every WASI function a component reached to FILE, one per line (diagnostics)." },
    { .option = VerbOption::PrepareOnly,
      .shortName = '\0',
      .name = "prepare-only",
      .kind = OptionKind::Flag,
      .placeholder = {},
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Loads a component and exits, running nothing." },
    { .option = VerbOption::AllowConnect,
      .shortName = '\0',
      .name = "allow-connect",
      .kind = OptionKind::Repeated,
      .placeholder = "ADDRESS[/PREFIX]:PORT[-PORT]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Lets a component connect to the addresses and ports given (* for any): TCP, UDP and HTTP. "
              "Repeatable." },
    { .option = VerbOption::AllowBind,
      .shortName = '\0',
      .name = "allow-bind",
      .kind = OptionKind::Repeated,
      .placeholder = "ADDRESS[/PREFIX]:PORT[-PORT]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Lets a component bind a socket to the addresses and ports given. Repeatable." },
    { .option = VerbOption::AllowListen,
      .shortName = '\0',
      .name = "allow-listen",
      .kind = OptionKind::Repeated,
      .placeholder = "ADDRESS[/PREFIX]:PORT[-PORT]",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Lets a component listen on the addresses and ports given. Repeatable." },
    { .option = VerbOption::AllowLookup,
      .shortName = '\0',
      .name = "allow-lookup",
      .kind = OptionKind::Repeated,
      .placeholder = "NAME|*.SUFFIX|*",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Lets a component look up the name, every name below the suffix, or every name. Repeatable." },
    { .option = VerbOption::InheritNetwork,
      .shortName = '\0',
      .name = "inherit-network",
      .kind = OptionKind::Flag,
      .placeholder = {},
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Lets a component connect, bind, listen and look up anything, as the tool could." },
    { .option = VerbOption::TlsTrust,
      .shortName = '\0',
      .name = "tls-trust",
      .kind = OptionKind::Value,
      .placeholder = "system|FILE",
      .defaultValue = "system",
      .choices = {},
      .choiceName = {},
      .help = "What a component's TLS connections trust: the system's store (the default) or the "
              "certificates of a PEM file. Never nothing." },
    { .option = VerbOption::Listen,
      .shortName = '\0',
      .name = "listen",
      .kind = OptionKind::Value,
      .placeholder = "ADDRESS:PORT",
      .defaultValue = "127.0.0.1:8080",
      .choices = {},
      .choiceName = {},
      .help = "Where serve accepts connections: 127.0.0.1:8080 by default; port 0 picks a free one." },
    { .option = VerbOption::MaxConnections,
      .shortName = '\0',
      .name = "max-connections",
      .kind = OptionKind::Value,
      .placeholder = "COUNT",
      .defaultValue = "1024",
      .choices = {},
      .choiceName = {},
      .help = "The connections serve holds at once: 1024 by default; a further one waits to be accepted.",
      .minimum = 1 },
    { .option = VerbOption::DrainTimeout,
      .shortName = '\0',
      .name = "drain-timeout",
      .kind = OptionKind::Value,
      .placeholder = "DURATION",
      .defaultValue = "10s",
      .choices = {},
      .choiceName = {},
      .help = "How long serve lets its requests finish once asked to stop: 10s by default (ms, s or m)." },
    { .option = VerbOption::MaxConcurrentRequests,
      .shortName = '\0',
      .name = "max-concurrent-requests",
      .kind = OptionKind::Value,
      .placeholder = "COUNT",
      .defaultValue = "256",
      .choices = {},
      .choiceName = {},
      .help = "The requests serve gives a store at once: 256 by default; a further one waits in the queue.",
      .minimum = 1 },
    { .option = VerbOption::MaxQueuedRequests,
      .shortName = '\0',
      .name = "max-queued-requests",
      .kind = OptionKind::Value,
      .placeholder = "COUNT",
      .defaultValue = "1024",
      .choices = {},
      .choiceName = {},
      .help = "The requests that may wait for a store: 1024 by default; a further one is answered 503." },
    { .option = VerbOption::RequestTimeout,
      .shortName = '\0',
      .name = "request-timeout",
      .kind = OptionKind::Value,
      .placeholder = "DURATION",
      .defaultValue = "30s",
      .choices = {},
      .choiceName = {},
      .help = "A request's deadline: 30s by default; its store is interrupted past it." },
    { .option = VerbOption::PostResponseGrace,
      .shortName = '\0',
      .name = "post-response-grace",
      .kind = OptionKind::Value,
      .placeholder = "DURATION",
      .defaultValue = "1s",
      .choices = {},
      .choiceName = {},
      .help = "How long a store runs on after its response ended: 1s by default; then it goes." },
    { .option = VerbOption::MemoryBudget,
      .shortName = '\0',
      .name = "memory-budget",
      .kind = OptionKind::Value,
      .placeholder = "BYTES",
      .defaultValue = "4GiB",
      .choices = {},
      .choiceName = {},
      .help = "The memory serve's stores may take together, each counted at its worst case: 4GiB by default "
              "(B, KiB, MiB or GiB)." },
    { .option = VerbOption::Log,
      .shortName = '\0',
      .name = "log",
      .kind = OptionKind::Value,
      .placeholder = "FILE",
      .defaultValue = {},
      .choices = {},
      .choiceName = {},
      .help = "Where debug writes how its session ended, once it has: standard error by default, and then "
              "only what went wrong. Not standard output, which is the client's." },
});

static_assert(meta::firstMisplacedRow<LastVerbOption>(VerbOptions, &VerbOptionRow::option)
                  == meta::NoMisplacedRow,
              "VerbOptions must hold one row per VerbOption, at the index of its enumerator");
static_assert(meta::firstRepeatedKey(VerbOptions, &VerbOptionRow::name) == meta::NoRepeatedKey,
              "VerbOptions must spell each long option once: the command line tells the options apart by it");
static_assert(
    meta::firstRepeatedKey(VerbOptions, &VerbOptionRow::shortName, '\0') == meta::NoRepeatedKey,
    "VerbOptions must spell each short option once: the command line tells the options apart by it");
static_assert(std::ranges::all_of(VerbOptions,
                                  [](VerbOptionRow const& row) {
                                      return row.choices.empty()
                                             || std::ranges::find(row.choices, row.defaultValue)
                                                    != row.choices.end()
                                             || row.defaultValue.empty();
                                  }),
              "VerbOptions' defaults must be among their choices");
static_assert(std::ranges::all_of(VerbOptions,
                                  [](VerbOptionRow const& row) {
                                      return row.kind != OptionKind::Flag
                                             || (row.placeholder.empty() && row.defaultValue.empty()
                                                 && row.choices.empty());
                                  }),
              "VerbOptions' flags take no value: no placeholder, default or choices");
static_assert(std::ranges::all_of(VerbOptions,
                                  [](VerbOptionRow const& row) {
                                      return row.kind != OptionKind::Repeated
                                             || (row.shortName == '\0' && row.defaultValue.empty()
                                                 && row.choices.empty() && row.minimum == 0);
                                  }),
              "VerbOptions' repeated options have a long name alone, and no default, choices or minimum");

/// The row of @p option.
/// @param option The option.
/// @return Its VerbOptions row.
[[nodiscard]] constexpr VerbOptionRow const& rowOf(VerbOption option) noexcept
{
    return VerbOptions[static_cast<std::size_t>(option)];
}

/// Whether a verb names what it works on by an operand.
enum class OperandRule : uint8_t
{
    None,     ///< It has none: any token that is no option is refused.
    Required, ///< One input, which the command line must name.
};

/// What a verb does with positional tokens after its input.
enum class TrailingArguments : uint8_t
{
    Refused, ///< None may follow: `compile`, `disassemble`.
    Allowed, ///< They are passed on: `run`'s arguments to the export it calls (D14).
};

/// A verb's command line, parsed.
struct VerbArguments
{
    std::string input; ///< The one operand; empty for a verb without one (OperandRule::None).
    /// Each VerbOptions row's value, by index; empty when the command line does not give it. An option
    /// given an empty value (`--output=`) holds the empty string, and so does a flag given.
    std::array<std::optional<std::string>, VerbOptions.size()> options {};
    /// The tokens after the input, for a verb whose trailing arguments are Allowed; else empty.
    std::vector<std::string> trailing;
    /// Each Repeated row's values, by index, in the order given; empty for every other row.
    std::array<std::vector<std::string>, VerbOptions.size()> repeated {};

    /// The values of the Repeated @p option, in the order given.
    /// @param option The option.
    /// @return Them; empty when it was not given.
    [[nodiscard]] std::vector<std::string> const& values(VerbOption option) const
    {
        return repeated[static_cast<std::size_t>(option)];
    }

    /// The value of @p option as given.
    /// @param option The option.
    /// @return Its value, or nothing when it was not given.
    [[nodiscard]] std::optional<std::string> const& option(VerbOption option) const
    {
        return options[static_cast<std::size_t>(option)];
    }

    /// The value of @p option: as given, else its row's default.
    /// @param option The option.
    /// @return The value; empty for an option given neither a value nor a default.
    [[nodiscard]] std::string_view value(VerbOption option) const
    {
        auto const& given = this->option(option);
        return given ? std::string_view { *given } : rowOf(option).defaultValue;
    }

    /// Whether @p option was given: what a flag's value is.
    /// @param option The option.
    /// @return Whether the command line gives it.
    [[nodiscard]] bool isGiven(VerbOption option) const { return this->option(option).has_value(); }
};

/// What a verb's command line is parsed by: the verb's name, the options it takes, whether it takes an
/// input, and whether tokens may follow it.
struct VerbSyntax
{
    std::string_view verb;               ///< The verb's name, the prefix of every parsed key.
    std::span<VerbOption const> options; ///< The options it takes.
    TrailingArguments trailing = TrailingArguments::Refused; ///< What follows its input.
    OperandRule operand = OperandRule::Required;             ///< Whether it takes an input.
};

/// The ::core::cli options of a verb, from VerbOptions.
/// @param options The options the verb takes.
/// @param defaultValue Every value option's default: what parsing reports for one not given.
/// @return The options.
[[nodiscard]] ::core::cli::OptionList verbOptionList(std::span<VerbOption const> options,
                                                     std::string_view defaultValue);

/// The ::core::cli description of a verb's operands.
/// @param syntax The verb.
/// @return The `INPUT` operand, whose help says that a name like an option's follows `--`, and the
///         trailing arguments, where the verb allows them.
[[nodiscard]] ::core::cli::Verbatim verbOperand(VerbSyntax const& syntax);

/// The operands of a verb, as ::core::cli takes them.
/// @param syntax The verb.
/// @return verbOperand(); nothing for a verb without an input.
[[nodiscard]] std::optional<::core::cli::Verbatim> verbOperands(VerbSyntax const& syntax);

/// Parses a verb's command line: its options, before and after its input, the input, and the tokens that
/// follow it.
///
/// ::core::cli takes every token from a command's first operand on as an operand
/// (contour-terminal/core-cpp#106), so the options after the input are parsed again here, as a command
/// line of their own; every token is still read by ::core::cli::parse. An option given both before and
/// after the input takes the later value. A `--` before the input ends the options: what follows it is
/// the input, then, where the verb's trailing arguments are Allowed, those arguments, and nothing at
/// all where they are Refused. Without such a `--`, only a token spelled like an option (`-x`, `--name`,
/// `--name=value`) is an option after the input, a value option taking the next token as its value; the
/// options end at the first other token, or at a `--` (`run add.wasm --invoke add 2 3`,
/// `run a.wasm --invoke f -- -1`): from there on every token is a trailing argument, an option's
/// spelling included, and where trailing arguments are Refused, any is refused. So no bare word after the
/// input is an option's name, and no `yes` a flag's value (`run a.wasm --no-cache yes` passes `yes` on). Each
/// part is parsed twice, with two defaults, so that an option not given (both parses report their default) is
/// told from one given (both report its value). A value outside its row's choices is refused, naming them.
///
/// ::core::cli also reads a bare option name as the option (its Natural style), so an input named `o`,
/// `output` or `features` must follow `--`.
///
/// A verb without an input (OperandRule::None) takes options alone, and any other token is refused.
/// @param syntax The verb.
/// A Repeated option (`--dir`) is taken out first, every value kept in order (VerbArguments::values()).
/// @param given The tokens after the verb's name.
/// @return The arguments, or a sentence saying what is wrong.
[[nodiscard]] std::expected<VerbArguments, std::string> parseVerbArguments(
    VerbSyntax const& syntax, std::span<std::string_view const> given);

namespace detail
{
    /// The tokens after a verb's input, split where its options end.
    struct VerbTail
    {
        std::vector<std::string_view> options;  ///< The option tokens, each value option's value with it.
        std::vector<std::string_view> trailing; ///< What follows them.
    };

    /// Splits the tokens after the input (parseVerbArguments()): only a token spelled like an option is
    /// one there, and only a value option of @p syntax takes the next token as its value, so an unknown
    /// option leaves it alone. The options end at the first other token or at a `--`, which is dropped.
    /// Exposed for its tests: ::core::cli refuses an unknown option before anything that follows it.
    /// @param syntax The verb.
    /// @param rest The tokens after the input.
    /// @return The option tokens and the trailing arguments.
    [[nodiscard]] VerbTail splitVerbTail(VerbSyntax const& syntax, std::span<std::string_view const> rest);
} // namespace detail

} // namespace isoline::cli
