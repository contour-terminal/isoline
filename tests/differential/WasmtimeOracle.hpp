// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "Observation.hpp"
#include "ProcessRunner.hpp"
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

/// Where the oracle reads a module from: a file, which this seam writes (R15: test tools touch the file
/// system, the library does not).
class IModuleFiles
{
  public:
    virtual ~IModuleFiles() = default;

    /// A file holding @p module's bytes.
    /// @param module The module.
    /// @return The file's path, or why it could not be written.
    [[nodiscard]] virtual std::expected<std::filesystem::path, std::string> write(
        std::span<std::byte const> module) = 0;
};

/// Module files in a directory, each named after a digest of its bytes and written once: a later write of
/// the same module reuses the file.
class DirectoryModuleFiles final: public IModuleFiles
{
  public:
    /// Files in @p directory, which is created when it does not exist.
    /// @param directory The directory.
    explicit DirectoryModuleFiles(std::filesystem::path directory);

    /// @copydoc IModuleFiles::write
    [[nodiscard]] std::expected<std::filesystem::path, std::string> write(
        std::span<std::byte const> module) override;

  private:
    std::filesystem::path _directory;
    uint64_t _writes = 0; ///< The files written so far, which names each one's staging file.
};

/// One module file, overwritten by every write and removed with the object: a long run (a fuzzing campaign)
/// leaves no file behind, or one where its process was killed, where DirectoryModuleFiles keeps one per
/// distinct module. A path it returns holds its module until the next write, so it serves one caller at a
/// time; each fuzzing worker is a process of its own, with an instance of its own.
class ReusedModuleFile final: public IModuleFiles
{
  public:
    /// A file in @p directory, which is created when it does not exist, named apart from every other
    /// instance's.
    /// @param directory The directory.
    explicit ReusedModuleFile(std::filesystem::path directory);
    ~ReusedModuleFile() override;
    ReusedModuleFile(ReusedModuleFile const&) = delete;
    ReusedModuleFile(ReusedModuleFile&&) = delete;
    ReusedModuleFile& operator=(ReusedModuleFile const&) = delete;
    ReusedModuleFile& operator=(ReusedModuleFile&&) = delete;

    /// @copydoc IModuleFiles::write
    [[nodiscard]] std::expected<std::filesystem::path, std::string> write(
        std::span<std::byte const> module) override;

  private:
    std::filesystem::path _directory;
    std::filesystem::path _path;
};

/// A trap Wasmtime reported: its message, and the TrapCodes that agree with it (TrapMapping.hpp).
struct OracleTrap
{
    std::string message;                  ///< Wasmtime's message, after `wasm trap: `.
    std::vector<runtime::TrapCode> codes; ///< The codes that agree.
    [[nodiscard]] bool operator==(OracleTrap const&) const = default;
};

/// An exception Wasmtime reported escaping the call (`thrown Wasm exception`); it shows neither its tag nor
/// its payload.
struct OracleThrown
{
    [[nodiscard]] bool operator==(OracleThrown const&) const = default;
};

/// What Wasmtime made of a call: its results (a NaN as the canonical NaN, Wasmtime printing none's bits),
/// a trap, or an exception.
using OracleResult = std::variant<std::vector<runtime::Value>, OracleTrap, OracleThrown>;

/// @p result as a divergence or a replay's detail prints it: `results …`, `trap '…'` or `thrown exception`.
/// @param result What Wasmtime made of a call.
/// @return Its text.
[[nodiscard]] std::string describe(OracleResult const& result);

/// Why the oracle has no answer.
enum class OracleErrorKind : uint8_t
{
    Ineligible,      ///< The module imports, or the export takes or returns a vector or a reference.
    Unrepresentable, ///< An argument is a NaN other than the canonical one, or the export's name holds a
                     ///< NUL: neither can Wasmtime's command line pass.
    ModuleFile,      ///< The module's file could not be written.
    Process,         ///< Wasmtime could not be run: it did not start, crashed, exited with a shell's 127, or
                     ///< failed without a word.
    UnmappedTrap,    ///< Wasmtime trapped with a message no TrapMappingRows row has.
    Unparsed,        ///< It succeeded, but its output is not the export's results.
    Refused,         ///< A limit of its own refused the module or the call: its error names a
                     ///< WasmtimeLimitRows row.
    Rejected,        ///< It failed with an error that is neither a trap nor one of its limits: an option, an
                     ///< argument or a feature it refused, which the harness asked for.
    Exhausted,       ///< Wasmtime's own timeout ended the call: its answer would not compare.
    Overran,         ///< The runner killed it, on the call's rerun too (OracleRecovery::Rerun): it used its
             ///< timeout and the grace of CPU time, or reached the runner's wall-clock backstop (KillPolicy).
             ///< A hang its own timeout cannot end, as a stall of the machine seldom strikes twice.
};

/// The last OracleErrorKind, for checking OracleErrorRows' size.
inline constexpr auto LastOracleErrorKind = OracleErrorKind::Overran;

/// Whose fault it is that the oracle has no answer.
enum class OracleFault : uint8_t
{
    Tolerated,    ///< The call's or Wasmtime's own: the call is not compared, and the replay goes on.
    HarnessFault, ///< The harness's: the oracle cannot be trusted, and the replay fails.
};

/// One OracleErrorKind: its name, whose fault it is, and what the oracle does about it.
struct OracleErrorRow
{
    OracleErrorKind kind;    ///< The kind.
    std::string_view name;   ///< Its name, as a replay's tally prints it.
    OracleFault fault;       ///< Whose fault, as the call's answer.
    OracleRecovery recovery; ///< What the oracle does about it before answering.
};

/// Every OracleErrorKind, in order.
inline constexpr auto OracleErrorRows = std::to_array<OracleErrorRow>({
    { .kind = OracleErrorKind::Ineligible,
      .name = "ineligible",
      .fault = OracleFault::Tolerated,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Unrepresentable,
      .name = "unrepresentable",
      .fault = OracleFault::Tolerated,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::ModuleFile,
      .name = "module file",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Process,
      .name = "process",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::UnmappedTrap,
      .name = "unmapped trap",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Unparsed,
      .name = "unparsed",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Refused,
      .name = "refused",
      .fault = OracleFault::Tolerated,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Rejected,
      .name = "rejected",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Exhausted,
      .name = "exhausted",
      .fault = OracleFault::Tolerated,
      .recovery = OracleRecovery::Report },
    { .kind = OracleErrorKind::Overran,
      .name = "overran",
      .fault = OracleFault::HarnessFault,
      .recovery = OracleRecovery::Rerun },
});

/// One of Wasmtime's own limits, as its error words it: an instance it cannot allocate, a resource it runs
/// out of. A call it refuses for one is not compared, but counted; every other failure that is no trap is
/// the harness's (OracleErrorKind::Rejected).
struct WasmtimeLimitRow
{
    std::string_view message; ///< What its error says, anywhere in standard error.
    std::string_view meaning; ///< Which limit that is.
};

/// Every limit of Wasmtime 50 (scripts/tools.lock) that refuses a module or a call of the oracle's.
inline constexpr auto WasmtimeLimitRows = std::to_array<WasmtimeLimitRow>({
    { .message = "out of memory (failed to allocate",
      .meaning = "a memory or table larger than the host gives it: measured with a table of 10^11 elements" },
    { .message = "GC heap out of memory",
      .meaning =
          "an allocation its GC heap has no room for: an array.new of 2^31 - 1 i8 elements (P20 Task 14); "
          "Isoline's AllocationLimitExceeded is its own limit too, never compared" },
});

/// Why the oracle has no answer, and what it saw.
struct OracleError
{
    OracleErrorKind kind = OracleErrorKind::Process; ///< Why.
    std::string detail;                              ///< What it saw: the message, the output.
};

/// The flags the oracle runs Wasmtime with: the corpus's features (scripts/tools.lock), the deterministic
/// relaxed-SIMD profile, canonical NaNs, and its timeout.
/// @param timeout How long Wasmtime may run one call.
/// @return The `run` arguments before `--invoke`.
[[nodiscard]] std::vector<std::string> wasmtimeFlags(std::chrono::seconds timeout);

/// Whether the oracle can run export @p type of @p module: the module imports nothing, and the export takes
/// i32, i64, f32 and f64 only (Wasmtime's command line passes no other) and returns numbers, vectors, or
/// references of the any and the extern hierarchies, of which Wasmtime prints the hierarchy and whether
/// it is null (`<anyref>`, `<null externref>`): what the oracle compares of them.
/// @param module The decoded module.
/// @param type The export's function type.
/// @return Whether it is eligible.
[[nodiscard]] bool isOracleEligible(binary::Module const& module, binary::FuncType const& type) noexcept;

/// Whether Isoline's outcome of a call agrees with the oracle's: equal results, where a NaN agrees with any
/// NaN (Wasmtime prints none's bits); a trap whose code is one the oracle's message maps to; or an exception
/// thrown out of the call.
/// @param oracle The oracle's result.
/// @param outcome Isoline's outcome.
/// @return Whether they agree.
[[nodiscard]] bool agreesWithOracle(OracleResult const& oracle, CallOutcome const& outcome) noexcept;

/// Wasmtime as an oracle: it runs one export of an import-free module whose exports take and return numbers,
/// with `wasmtime run <flags> --invoke <name> <module> <args>`, and maps its output to results, a trap
/// (through TrapMappingRows) or an exception. It compares results and traps only: Wasmtime's limits are not
/// Isoline's, so steps, polls and the state a call leaves are the differential runner's to compare.
class WasmtimeOracle
{
  public:
    /// How long Wasmtime may run one call, by default.
    static constexpr auto DefaultTimeout = std::chrono::seconds { 10 };
    /// How much more than its own timeout the process may use before the runner kills it, by default:
    /// start-up, and a slow machine. The sum is a CPU budget (ProcessRunner's KillRule); the wall time a
    /// process may take is bounded by the runner's KillPolicy, which a fuzzer keeps below libFuzzer's
    /// -timeout.
    static constexpr auto ProcessGrace = std::chrono::seconds { 50 };

    /// An oracle running @p wasmtime through @p runner, on files @p files writes.
    /// @param wasmtime The pinned Wasmtime (scripts/fetch-tools.py --tool wasmtime).
    /// @param runner Runs it; must outlive the oracle.
    /// @param files Writes the modules it reads; must outlive the oracle.
    /// @param timeout How long it may run one call.
    /// @param grace How much more than @p timeout its process may use, of CPU time, before it is killed; the
    ///              wall time it may take is @p runner's to bound.
    WasmtimeOracle(std::filesystem::path wasmtime,
                   IProcessRunner& runner,
                   IModuleFiles& files,
                   std::chrono::seconds timeout = DefaultTimeout,
                   std::chrono::seconds grace = ProcessGrace);

    /// Calls export @p name of @p module with @p args in a fresh instance, and once more where the first
    /// run's error asks for it (OracleErrorRow::recovery).
    /// @param module The module's bytes.
    /// @param name The export.
    /// @param args The arguments.
    /// @return What Wasmtime made of the call, or why it has no answer.
    [[nodiscard]] std::expected<OracleResult, OracleError> call(std::span<std::byte const> module,
                                                                std::string_view name,
                                                                std::span<runtime::Value const> args) const;

    /// How many calls were run a second time (OracleRecovery::Rerun): how noisy the machine is.
    /// @return The count, over the oracle's life.
    [[nodiscard]] uint64_t reruns() const noexcept { return _reruns.load(std::memory_order_relaxed); }

  private:
    /// One run of a call, its process killed past @p deadline.
    [[nodiscard]] std::expected<OracleResult, OracleError> run(std::span<std::byte const> module,
                                                               std::string_view name,
                                                               std::span<runtime::Value const> args,
                                                               std::chrono::milliseconds deadline) const;

    std::filesystem::path _wasmtime;
    IProcessRunner* _runner;
    IModuleFiles* _files;
    std::chrono::seconds _timeout;
    std::chrono::seconds _grace;
    /// The calls rerun: a statistic, so the const call() counts it.
    mutable std::atomic<uint64_t> _reruns { 0 };
};

} // namespace isoline::differential
