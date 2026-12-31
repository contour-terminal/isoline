// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/meta/EnumRows.hpp>

// The command lines of the fuzz tools: what each one does, what it takes, and its usage text, as one
// table that both the parsers and the help read. docs/fuzzing.md is the guide they point at.
namespace isoline::fuzz
{

/// A fuzz tool: one row of FuzzTools each.
enum class FuzzTool : uint8_t
{
    DifferentialFuzzer,            ///< isoline_differential_fuzzer.
    LoadFuzzer,                    ///< isoline_load_fuzzer.
    TextFuzzer,                    ///< isoline_text_fuzzer.
    CompileFuzzer,                 ///< isoline_compile_fuzzer.
    DisassemblerFuzzer,            ///< isoline_disassembler_fuzzer.
    ThreadsFuzzer,                 ///< isoline_threads_fuzzer.
    ModuleWriter,                  ///< isoline-fuzz-module.
    SeedWriter,                    ///< isoline-fuzz-seeds.
    GarbageCollectionOracleFuzzer, ///< isoline_garbage_collection_oracle_fuzzer.
    CApiSequenceFuzzer,            ///< isoline_c_api_sequence_fuzzer.
    DifferentialLinkedFuzzer,      ///< isoline_differential_linked_fuzzer.
};

/// The last FuzzTool enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFuzzTool = FuzzTool::DifferentialLinkedFuzzer;

/// What a fuzz tool is.
enum class FuzzToolKind : uint8_t
{
    Writer, ///< A tool that writes files for a campaign: it runs once and exits.
    Fuzzer, ///< A fuzz target: under libFuzzer it fuzzes, in every other build it replays the inputs it is
            ///< given.
};

/// The build a fuzz target is linked in, which decides what its command line is.
enum class FuzzBuild : uint8_t
{
    Replay,    ///< FuzzReplayMain.cpp: it runs the inputs it is given, and exits.
    LibFuzzer, ///< The clang-fuzz presets: libFuzzer's main fuzzes.
};

/// An option every fuzz tool takes: one row of FuzzToolOptions each.
enum class FuzzToolOption : uint8_t
{
    Help, ///< `-h`/`--help`: prints the tool's usage and exits.
};

/// The last FuzzToolOption enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFuzzToolOption = FuzzToolOption::Help;

/// One option of every fuzz tool.
struct FuzzToolOptionRow
{
    FuzzToolOption option; ///< The option, at its enumerator's index.
    char shortName;        ///< Its one-letter spelling.
    std::string_view name; ///< Its long spelling.
    std::string_view help; ///< Its line in the usage text.
};

/// Every option every fuzz tool takes. Adding one is adding a row, and handling it where the tools read
/// their command line (parseToolCommandLine(), screenLibFuzzerCommandLine()).
inline constexpr auto FuzzToolOptions = std::to_array<FuzzToolOptionRow>({
    { .option = FuzzToolOption::Help,
      .shortName = 'h',
      .name = "help",
      .help = "Prints this help, and exits with status 0." },
});

static_assert(meta::firstMisplacedRow<LastFuzzToolOption>(FuzzToolOptions, &FuzzToolOptionRow::option)
                  == meta::NoMisplacedRow,
              "FuzzToolOptions must hold one row per FuzzToolOption, at the index of its enumerator");

/// Whether a command line must give an operand.
enum class OperandPresence : uint8_t
{
    Required, ///< It must be given.
    Optional, ///< It may be left out, and with it every operand after it: optional operands come last.
};

/// One operand of a tool's command line.
struct FuzzToolOperand
{
    std::string_view placeholder;                         ///< What it is called in the usage text.
    std::string_view help;                                ///< What it is.
    OperandPresence presence = OperandPresence::Required; ///< Whether it must be given.
};

/// How many operands a tool takes.
enum class OperandCount : uint8_t
{
    Exactly,          ///< One per FuzzToolRow::operands row.
    AtLeast,          ///< One or more of the last row, after one of each before it.
    TrailingOptional, ///< One per row, but the Optional rows', which may be left out from the last on.
};

/// The replay main's operand: every fuzz target's, outside libFuzzer.
inline constexpr auto ReplayOperands = std::to_array<FuzzToolOperand>({
    { .placeholder = "INPUT",
      .help = "A file to run, or a directory whose files are run in name order. Give as many as you like." },
});

/// isoline-fuzz-module's operands.
inline constexpr auto ModuleWriterOperands = std::to_array<FuzzToolOperand>({
    { .placeholder = "INPUT",
      .help = "A differential fuzzer input: a finding (crash-<hash>), or a corpus file." },
    { .placeholder = "DIRECTORY",
      .help = "Where <seed>.wasm is written: tests/differential/regressions for a regression." },
    { .placeholder = "LANE",
      .help = "The lane whose module to write, deterministic or production; deterministic when left out.",
      .presence = OperandPresence::Optional },
    { .placeholder = "ENGINES",
      .help = "The engine set whose module to write, explicit or guard-pages (the guard-page fuzzer's); "
              "explicit when left out.",
      .presence = OperandPresence::Optional },
});

/// isoline-fuzz-seeds's operands.
inline constexpr auto SeedWriterOperands = std::to_array<FuzzToolOperand>({
    { .placeholder = "TARGET", .help = "The target whose seeds to write: load or text." },
    { .placeholder = "DIRECTORY", .help = "Where to write them; created when missing." },
    { .placeholder = "MAX_LEN",
      .help = "The target's -max_len in bytes (262144 for both): a longer seed is an error, not written." },
});

/// The -timeout every documented command line gives libFuzzer, unless a target's row gives its own
/// (FuzzToolRow::libFuzzerTimeout): the usage text's, and CI's (fuzz.yml). A target that runs an engine or a
/// process under a deadline of its own keeps that deadline below its -timeout, so that a hang is a divergence
/// naming what hung, not libFuzzer's anonymous timeout.
inline constexpr auto DocumentedLibFuzzerTimeout = std::chrono::seconds { 10 };

/// One fuzz tool: what it does and what it takes, which its usage text says.
struct FuzzToolRow
{
    FuzzTool tool;                             ///< The tool, at its enumerator's index.
    FuzzToolKind kind;                         ///< A writer, or a fuzz target.
    std::string_view name;                     ///< Its executable's name.
    std::string_view summary;                  ///< What it does, in a sentence or three.
    std::span<FuzzToolOperand const> operands; ///< Its operands outside libFuzzer.
    OperandCount operandCount;                 ///< How many it takes.
    std::string_view inputs;      ///< A fuzz target's committed inputs, under tests/fuzz/regressions/.
    std::size_t maxLength;        ///< A fuzz target's -max_len in bytes, as CI runs it; 0 for a writer.
    std::string_view seeds;       ///< How a fuzz target's generated seeds are written, or empty.
    std::string_view environment; ///< The environment it reads, or empty.
    /// A fuzz target's -timeout, as its usage text and CI give it.
    std::chrono::seconds libFuzzerTimeout = DocumentedLibFuzzerTimeout;
};

/// Every fuzz tool. Adding one is adding a row, and its executable in tests/fuzz/CMakeLists.txt.
inline constexpr auto FuzzTools = std::to_array<FuzzToolRow>({
    { .tool = FuzzTool::DifferentialFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_differential_fuzzer",
      .summary =
          "Generates a valid module from each input and runs it on every engine of the build, comparing "
          "every observable (results, traps, memory, globals, tables) against the reference "
          "interpreter. A difference is a finding: it prints the divergence and stops. A fuzz-table row's "
          "-isoline_participants=, -isoline_lane= and -isoline_features= narrow the engines, the lane and "
          "the "
          "modules (tests/fuzz/targets.txt).",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "differential",
      .maxLength = 8192,
      .seeds = "",
      .environment =
          "ISOLINE_FUZZ_LANE=deterministic|production runs that one lane; unset, every active lane." },
    { .tool = FuzzTool::LoadFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_load_fuzzer",
      .summary = "Decodes and validates each input as a binary module, and lowers it within a small compile "
                 "budget. A crash, or a lowering past one of its published bounds (code size, work, memory), "
                 "is a finding; a lowering that is not linear shows as a timeout or past the RSS limit.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "load",
      .maxLength = 262144,
      .seeds = "isoline-fuzz-seeds load out/fuzz/seeds/load 262144",
      .environment = "" },
    { .tool = FuzzTool::TextFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_text_fuzzer",
      .summary = "Compiles each input as the WebAssembly text format, and gives what compiles to the load "
                 "target. A crash in the text reader, or a broken lowering bound, is a finding.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "text",
      .maxLength = 262144,
      .seeds = "isoline-fuzz-seeds text out/fuzz/seeds/text 262144",
      .environment = "" },
    { .tool = FuzzTool::CompileFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_compile_fuzzer",
      .summary =
          "Compiles each input's module for x86-64 through the compiler alone: a module the generator "
          "builds within the compiled engine's features, or the input's bytes, as its first byte asks. "
          "A generated module the compiler refuses, or a raw one refused for a compiler bug, is a "
          "finding. Nothing runs, so it fuzzes on every host.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "compile",
      .maxLength = 262144,
      .seeds = "",
      .environment = "" },
    { .tool = FuzzTool::DisassemblerFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_disassembler_fuzzer",
      .summary =
          "Decodes each input as x86-64 machine code from every offset with the disassembler, and dumps "
          "it as one function's assembly. An instruction read past the bytes, or one without a text, "
          "is a finding.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "disassembler",
      .maxLength = 4096,
      .seeds = "",
      .environment = "" },
    { .tool = FuzzTool::ThreadsFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_threads_fuzzer",
      .summary =
          "Generates a threads program from each input (agents sharing one memory) and runs it on every "
          "engine of the build in each threads lane: T1 under the interleaving scheduler, every value "
          "exactly; T2 race-free on real threads, what no schedule changes; T2s one agent, exactly. A "
          "difference is a finding: it prints the divergence and stops.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "threads",
      .maxLength = 4096,
      .seeds = "",
      .environment = "ISOLINE_FUZZ_LANE=t1|t2|t2s, or -isoline_lane=, runs that one lane; unset, every lane. "
                     "ISOLINE_WASMTIME and ISOLINE_WASMTIME_THREADS_RUNNER add Wasmtime to T2s and T2.",
      // Room for a Wasmtime run killed at its deadline and its rerun at four times that (OracleRecovery).
      .libFuzzerTimeout = std::chrono::seconds { 30 } },
    { .tool = FuzzTool::ModuleWriter,
      .kind = FuzzToolKind::Writer,
      .name = "isoline-fuzz-module",
      .summary = "Writes the module a differential fuzzer input generates as DIRECTORY/<seed>.wasm, the form "
                 "of a differential regression, which isoline-differential-replay replays with that seed. "
                 "Prints the path written. Never overwrites a file.",
      .operands = ModuleWriterOperands,
      .operandCount = OperandCount::TrailingOptional,
      .inputs = "",
      .maxLength = 0,
      .seeds = "",
      .environment = "" },
    { .tool = FuzzTool::SeedWriter,
      .kind = FuzzToolKind::Writer,
      .name = "isoline-fuzz-seeds",
      .summary = "Writes a fuzz target's generated seeds into DIRECTORY: for load, linear lowering's hostile "
                 "shapes scaled down and generated modules; for text, generated modules in the text format.",
      .operands = SeedWriterOperands,
      .operandCount = OperandCount::Exactly,
      .inputs = "",
      .maxLength = 0,
      .seeds = "",
      .environment = "" },
    { .tool = FuzzTool::GarbageCollectionOracleFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_garbage_collection_oracle_fuzzer",
      .summary =
          "Generates a GC module from each input and calls each eligible export once on the reference "
          "interpreter and on Wasmtime, comparing results and traps: the reference x Wasmtime lane of P20. "
          "A disagreement, or a call the harness failed to put to Wasmtime, is a finding.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "garbage_collection_oracle",
      .maxLength = 8192,
      .seeds = "",
      .environment = "ISOLINE_WASMTIME names the pinned Wasmtime; unset, each module runs on the reference "
                     "alone and nothing is compared.",
      // Room for every export's Wasmtime run killed at its backstop and rerun
      // (GarbageCollectionOracleFuzzer.cpp).
      .libFuzzerTimeout = std::chrono::seconds { 360 } },
    { .tool = FuzzTool::CApiSequenceFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_c_api_sequence_fuzzer",
      .summary =
          "Runs each input as a script of at most 256 calls of the C API, its arguments hostile: NULLs, "
          "handles of another store or a deleted one, sizes that lie, nonzero reserved bytes, unknown "
          "option keys, calls from inside a host function. A precondition of the C++ code reached from C, "
          "a crash or a leak is a finding; a refusal is not.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "c_api_sequence",
      .maxLength = 4096,
      .seeds = "",
      .environment = "" },
    { .tool = FuzzTool::DifferentialLinkedFuzzer,
      .kind = FuzzToolKind::Fuzzer,
      .name = "isoline_differential_linked_fuzzer",
      .summary =
          "Generates two linked modules from each input, a provider and a consumer that imports its "
          "functions "
          "and its table, and runs both in one store on every engine of the build, comparing every "
          "observable "
          "of both instances against the reference interpreter. A difference is a finding: it prints the "
          "divergence and stops. It takes isoline_differential_fuzzer's fuzz-table row flags.",
      .operands = ReplayOperands,
      .operandCount = OperandCount::AtLeast,
      .inputs = "differential_linked",
      .maxLength = 8192,
      .seeds = "",
      .environment =
          "ISOLINE_FUZZ_LANE=deterministic|production runs that one lane; unset, every active lane." },
});

static_assert(meta::firstMisplacedRow<LastFuzzTool>(FuzzTools, &FuzzToolRow::tool) == meta::NoMisplacedRow,
              "FuzzTools must hold one row per FuzzTool, at the index of its enumerator");
static_assert(meta::firstRepeatedKey(FuzzTools, &FuzzToolRow::name) == meta::NoRepeatedKey,
              "FuzzTools must name each executable once");

/// One libFuzzer flag a person running a campaign wants, for a fuzz target's usage text.
struct LibFuzzerFlagRow
{
    std::string_view flag; ///< The flag, with a placeholder for its value.
    std::string_view help; ///< What it does.
};

/// The libFuzzer flags a fuzz target's usage text lists; `-help=1` lists every one.
inline constexpr auto LibFuzzerFlags = std::to_array<LibFuzzerFlagRow>({
    { .flag = "-max_total_time=S", .help = "Stops after S seconds." },
    { .flag = "-max_len=N", .help = "The longest input made, in bytes." },
    { .flag = "-timeout=S", .help = "One input past S seconds is a finding (timeout-<hash>)." },
    { .flag = "-rss_limit_mb=MB", .help = "Resident memory past MB megabytes is a finding (oom-<hash>)." },
    { .flag = "-fork=N", .help = "Fuzzes in N child processes; Ctrl+C stops them all." },
    { .flag = "-artifact_prefix=DIR/",
      .help = "Where findings are written; the working directory if not given." },
    { .flag = "-print_final_stats=1", .help = "Prints the run's statistics when it ends." },
    { .flag = "-runs=N", .help = "Stops after N inputs; -runs=0 only runs the corpus." },
    { .flag = "-merge=1 OUT IN...",
      .help = "Merges the inputs of IN into OUT that add coverage, then exits." },
    { .flag = "-help=1", .help = "Lists every libFuzzer flag." },
});

/// The exit status of a tool whose command line was refused.
inline constexpr auto ExitUsage = 2;

/// Why a tool stops before it starts its work.
enum class EarlyExitKind : uint8_t
{
    Help,        ///< `-h`/`--help`: its usage goes to standard output, and it exits with status 0.
    CommandLine, ///< Its command line is wrong: why goes to standard error, and it exits with ExitUsage.
};

/// A tool stopping before it starts its work, and what it prints.
struct EarlyExit
{
    EarlyExitKind kind = EarlyExitKind::CommandLine; ///< Why.
    std::string text;                                ///< What it prints, a newline at its end.
};

/// The row of @p tool.
/// @param tool The tool.
/// @return Its FuzzTools row.
[[nodiscard]] constexpr FuzzToolRow const& fuzzToolRow(FuzzTool tool) noexcept
{
    return FuzzTools[static_cast<std::size_t>(tool)];
}

/// The usage text of @p tool in @p build: what it does, its options and operands, and for a fuzz target its
/// directories, environment, libFuzzer flags and the command lines of a smoke run and a campaign.
/// @param tool The tool.
/// @param build The build it is linked in; a writer's text is the same in both.
/// @return The text, a newline at its end.
[[nodiscard]] std::string toolHelp(FuzzTool tool, FuzzBuild build);

/// Parses the command line of @p tool outside libFuzzer (a writer, or a fuzz target's replay main) by
/// FuzzToolOptions and its operands: an option it does not know is refused, never taken for an operand.
/// @param tool The tool.
/// @param tokens Its arguments, after its name.
/// @return Its operands, or how it stops: its help, or why its command line is refused.
[[nodiscard]] std::expected<std::vector<std::string>, EarlyExit> parseToolCommandLine(
    FuzzTool tool, std::span<std::string_view const> tokens);

/// Screens a fuzz target's command line under libFuzzer, before libFuzzer reads it: `-h` and `--help`
/// stop it with its help (libFuzzer would fuzz the working directory, warning that it ignores them), and
/// any other `--` token is refused, as is a one-dash token without a `=` (`-help`, `-nope`): every libFuzzer
/// flag is `-name=value`. Every other token is libFuzzer's: its flags, its corpus directories and its input
/// files.
/// @param tool The fuzz target.
/// @param tokens Its arguments, after its name.
/// @return Nothing when libFuzzer may go on, or how it stops.
[[nodiscard]] std::expected<void, EarlyExit> screenLibFuzzerCommandLine(
    FuzzTool tool, std::span<std::string_view const> tokens);

/// A refused command line of @p tool: @p why, and how to see its usage.
/// @param tool The tool.
/// @param why What is wrong, a sentence.
/// @return The early exit.
[[nodiscard]] EarlyExit commandLineRefusal(FuzzTool tool, std::string_view why);

/// Prints @p exit's text where its kind says, standard output or standard error.
/// @param exit How the tool stops.
/// @return The status the tool exits with: 0 for its help, ExitUsage for a refused command line.
[[nodiscard]] int reportEarlyExit(EarlyExit const& exit);

/// The arguments of a main(), after the program's name.
/// @param argc Its argument count.
/// @param argv Its arguments.
/// @return Each one as a view.
[[nodiscard]] std::vector<std::string_view> argumentsOf(int argc, char const* const* argv);

} // namespace isoline::fuzz
