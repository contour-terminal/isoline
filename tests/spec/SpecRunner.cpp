// SPDX-License-Identifier: Apache-2.0
//
// isoline_spec_runner <dir> <skips> --features <set> [--engine <e>] [--dispatch <d>] [--mode <m>]
// [--suite <s>] [--component-features <f>] [--seeds <n>]:
// runs one imported .wast file of a spec suite, <dir>/<name>.wast with its oracle <dir>/<name>.oracle,
// against the text reader, the decoder, the validator and an engine (ScriptRunner, which runs each thread of
// the script as an agent of its own), with the features of <set> on (wasm2, wasm3 or all). A component, told
// apart by its preamble (layerOf()), is loaded through the component api on engine <e>, each in a store of
// its own, and linked against the component spectest; a component suite (<s> = component) asserts its
// messages by substring and words core traps as Wasmtime does (D12). It fails when a command fails, when a
// module given as text does not encode as the oracle's binary does, and when the script skips other than
// <skips> commands: every skip is pinned in tests/spec/files.txt, so none appears unnoticed. A script that
// starts threads runs again under each of <n> seeds, its threads interleaved by the deterministic scheduler
// (ThreadSchedule::Interleaved, D15), and fails when any of those runs does.

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>
#include <core/Sha256.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "Oracle.hpp"
#include "Script.hpp"
#include "ScriptRunner.hpp"
#include "SpecCheck.hpp"
#include "SpecEngine.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/binary/Encoder.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::spectest
{

namespace
{
    /// A failure of the harness itself: a file it cannot read.
    [[nodiscard]] Failure harnessFailure(std::string message)
    {
        return Failure { .stage = Stage::Harness, .message = std::move(message) };
    }

    [[nodiscard]] std::expected<std::vector<std::byte>, Failure> readFile(std::filesystem::path const& path)
    {
        auto stream = std::ifstream { path, std::ios::binary };
        if (!stream)
            return std::unexpected { harnessFailure(std::format("cannot open {}", path.string())) };
        auto bytes = std::vector<std::byte> {};
        std::ranges::transform(std::istreambuf_iterator<char> { stream },
                               std::istreambuf_iterator<char> {},
                               std::back_inserter(bytes),
                               [](char byte) { return static_cast<std::byte>(byte); });
        return bytes;
    }

    /// The commands of a script, and the oracle its modules given as text are checked against.
    struct Script
    {
        std::vector<Command> commands; ///< The commands, skips applied.
        Oracle oracle;                 ///< The script's oracle.
    };

    /// Why a script cannot be run: it or a file it needs cannot be read (exit status 2), or the oracle
    /// does not describe it (a Harness failure, exit status 1).
    struct ScriptError
    {
        int status = 2;      ///< The exit status.
        std::string message; ///< What is wrong.
    };

    /// Reads a text file whole.
    [[nodiscard]] std::expected<std::string, ScriptError> readText(std::filesystem::path const& path)
    {
        return readFile(path)
            .transform([](std::vector<std::byte> const& bytes) {
                return std::string { reinterpret_cast<char const*>(bytes.data()), bytes.size() };
            })
            .transform_error([](Failure const& failure) {
                return ScriptError { .status = 2, .message = failure.message };
            });
    }

    /// The error of a script or manifest that does not parse.
    [[nodiscard]] ScriptError parseFailure(std::filesystem::path const& path, ParseError const& error)
    {
        return ScriptError { .status = 2,
                             .message = std::format("{}:{}: {}", path.string(), error.line, error.message) };
    }

    /// The reason of a recorded parity divergence, `0x<offset> sha256:<digest> <reason>`: what follows its
    /// second space.
    [[nodiscard]] std::string_view parityReasonOf(std::string_view parity) noexcept
    {
        auto const digest = parity.find(' ');
        auto const reason = digest == std::string_view::npos ? digest : parity.find(' ', digest + 1);
        return reason == std::string_view::npos ? std::string_view {} : parity.substr(reason + 1);
    }

    /// Checks a script and its oracle against @p policy. Under SkipReasons, every skip's reason and every
    /// parity divergence's must be a SkipReasons row of its use. Under AnyReason, whose reasons go unpoliced,
    /// the script may hold no component: a component suite's file run without its rules (`--suite
    /// component`) would accept any reason.
    [[nodiscard]] std::expected<void, std::string> checkReasons(Oracle const& oracle,
                                                                std::span<Command const> commands,
                                                                SkipPolicy policy)
    {
        if (policy == SkipPolicy::AnyReason)
        {
            for (auto const [ordinal, command]: core::views::enumerate(commands))
                if (isComponentForm(command.source.form))
                    return std::unexpected { std::format(
                        "command {} (line {}) is a component, which runs under the component suites' rules "
                        "only (--suite component)",
                        ordinal,
                        command.line) };
            return {};
        }
        for (auto const& [ordinal, entry]: oracle.entries)
        {
            if (entry.skip && reasonRowOf(*entry.skip, ReasonUse::Skip) == nullptr)
                return std::unexpected { std::format(
                    "command {} (line {}) is skipped for '{}', which is no SkipReasons row of a skip",
                    ordinal,
                    entry.line,
                    *entry.skip) };
            if (entry.parity && reasonRowOf(parityReasonOf(*entry.parity), ReasonUse::Parity) == nullptr)
                return std::unexpected { std::format("command {} (line {}) records a parity divergence for "
                                                     "'{}', which is no SkipReasons row of a "
                                                     "parity divergence",
                                                     ordinal,
                                                     entry.line,
                                                     parityReasonOf(*entry.parity)) };
        }
        return {};
    }

    /// Reads `<name>.wast` and its oracle, which must count its commands alike, whose every entry must fit
    /// the command it lands on (checkEntries) and which must hold to @p policy (checkReasons), and
    /// marks the commands the oracle skips: they are never compiled nor run.
    [[nodiscard]] std::expected<Script, ScriptError> readWast(std::filesystem::path const& scriptPath,
                                                              SkipPolicy policy)
    {
        auto const text = readText(scriptPath);
        if (!text)
            return std::unexpected { text.error() };
        auto commands = parseWast(*text, text::TextLimits {});
        if (!commands)
            return std::unexpected { parseFailure(scriptPath, commands.error()) };
        auto oraclePath = scriptPath;
        oraclePath.replace_extension(".oracle");
        auto const manifest = readText(oraclePath);
        if (!manifest)
            return std::unexpected { manifest.error() };
        auto oracle = parseOracle(*manifest);
        if (!oracle)
            return std::unexpected { parseFailure(oraclePath, oracle.error()) };
        auto const aligned = checkAlignment(*oracle, commands->size())
                                 .and_then([&] { return checkEntries(*oracle, *commands); })
                                 .and_then([&] { return checkReasons(*oracle, *commands, policy); });
        if (!aligned)
            return std::unexpected { ScriptError {
                .status = 1,
                .message = std::format("{}: harness failure: {}", oraclePath.string(), aligned.error()) } };
        for (auto const& [ordinal, entry]: oracle->entries)
        {
            if (!entry.skip)
                continue;
            auto& command = commands->at(ordinal);
            command.kind = CommandKind::Skip;
            command.text = *entry.skip;
        }
        return Script { .commands = std::move(*commands), .oracle = std::move(*oracle) };
    }

    /// How a module given as text compared with the oracle's binary of it.
    enum class ParityKind : uint8_t
    {
        NotCompared, ///< The command has no module given as text, or the oracle no binary of it.
        NoEncoding,  ///< Isoline produces no encoding: the text does not compile (the command reports it).
        Agrees,      ///< The encodings mean the same module.
        Differs,     ///< They do not.
    };

    /// What checkParity() found.
    struct Parity
    {
        ParityKind kind = ParityKind::NotCompared; ///< How the encodings compared.
        /// Why they differ, `encoding differs from the oracle: …`; empty unless they do.
        std::string difference {};
        /// The first offset they differ at, as difference spells it (`0x…`); empty unless both decode.
        std::string offset {};
        /// `sha256:<hex>` of Isoline's encoding as compared (canonical when it decodes); empty when there
        /// is none.
        std::string digest {};
    };

    /// The `sha256:<hex>` digest of @p bytes, lower-case hex, as a parity divergence records it.
    [[nodiscard]] std::string digestOf(std::span<std::byte const> bytes)
    {
        auto digest = std::string { "sha256:" };
        for (auto const byte: core::Sha256::hash(bytes))
            digest += std::format("{:02x}", static_cast<unsigned>(byte));
        return digest;
    }

    /// The canonical form of a module or a component, by the layer of its bytes: binary::canonicalize, or
    /// component::binary::canonicalizeComponent under every gated feature, as the text is compiled.
    /// @param bytes A module or a component.
    /// @param features The core features the decoder accepts.
    /// @return The canonical bytes, or the decoder's message.
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> canonicalOf(
        std::span<std::byte const> bytes, FeatureSet const& features)
    {
        if (component::binary::layerOf(bytes) == component::binary::LayerKind::Component)
        {
            auto modules = component::text::P10CoreModules {};
            return component::binary::canonicalizeComponent(bytes,
                                                            component::text::everyComponentFeature(),
                                                            component::ComponentLimits {},
                                                            modules)
                .transform_error([](component::binary::DecodeError const& error) {
                    return component::binary::specMessage(error);
                });
        }
        return binary::canonicalize(bytes, features).transform_error([](binary::DecodeError const& error) {
            return std::string { binary::specMessage(error) };
        });
    }

    /// Checks that a module given as text encodes as the oracle's binary does, canonically
    /// (binary::canonicalize): encoding choices aside, the two must mean the same module. Two that do not
    /// decode are compared byte for byte; one that decodes and one that does not differ.
    /// @param command The command.
    /// @param entry What the oracle says of it, if anything.
    /// @param directory The script's directory, which holds the oracle's binaries.
    /// @param features The features the decoder accepts.
    /// @return How the encodings compare, or why the oracle's binary cannot be read.
    [[nodiscard]] std::expected<Parity, std::string> checkParity(Command const& command,
                                                                 OracleEntry const* entry,
                                                                 std::filesystem::path const& directory,
                                                                 FeatureSet const& features)
    {
        if (!entry || !entry->wasm || !isTextForm(command.source.form))
            return Parity {};
        auto const ours = moduleBytesOf(command.source);
        if (!ours)
            return Parity { .kind = ParityKind::NoEncoding };
        auto const theirs = readFile(directory / *entry->wasm);
        if (!theirs)
            return std::unexpected { theirs.error().message };
        auto const ourCanonical = canonicalOf(*ours, features);
        auto const theirCanonical = canonicalOf(*theirs, features);
        auto const& left = ourCanonical ? *ourCanonical : *ours;
        auto parity = Parity { .kind = ParityKind::Differs, .digest = digestOf(left) };
        if (ourCanonical.has_value() != theirCanonical.has_value())
        {
            parity.difference = std::format("encoding differs from the oracle: {} does not decode ({})",
                                            ourCanonical ? "the oracle's" : "Isoline's",
                                            ourCanonical ? theirCanonical.error() : ourCanonical.error());
            return parity;
        }
        auto const& right = theirCanonical ? *theirCanonical : *theirs;
        auto const [differs, _] = std::ranges::mismatch(left, right);
        if (differs == left.end() && left.size() == right.size())
            return Parity { .kind = ParityKind::Agrees };
        parity.offset = std::format("{:#x}", static_cast<std::size_t>(differs - left.begin()));
        parity.difference = std::format("encoding differs from the oracle: {}", parity.offset);
        return parity;
    }

    /// Holds a parity check to what the oracle records. Where it records no parity divergence, the
    /// encodings must agree. Where it records one, `0x<offset> sha256:<hex> <reason>`, they must differ
    /// first at exactly that offset, and Isoline's encoding must have exactly that digest: a divergence
    /// that no longer occurs or moves fails, and so does any later change to Isoline's encoding, so the
    /// record cannot go stale. A second difference already present behind the first when the row was
    /// recorded is not seen here: whoever records the row checks there is none.
    /// @param parity The parity check's result (checkParity).
    /// @param entry What the oracle says of the command, if anything.
    /// @return Nothing when the check agrees with the record, else why not.
    [[nodiscard]] std::expected<void, std::string> holdToRecord(
        std::expected<Parity, std::string> const& parity, OracleEntry const* entry)
    {
        if (!parity)
            return std::unexpected { parity.error() };
        if (!entry || !entry->parity)
        {
            if (parity->kind == ParityKind::Differs)
                return std::unexpected { parity->difference };
            return {};
        }
        auto const record = std::string_view { *entry->parity };
        auto const offset = record.substr(0, record.find(' '));
        auto const digest =
            record.substr(offset.size() + 1, record.find(' ', offset.size() + 1) - offset.size() - 1);
        switch (parity->kind)
        {
            case ParityKind::NotCompared:
                return std::unexpected { std::format(
                    "the recorded parity divergence at {} is not compared: the command has no module given "
                    "as text with an oracle binary",
                    offset) };
            case ParityKind::NoEncoding:
                return std::unexpected { std::format(
                    "the recorded parity divergence at {} cannot be checked: Isoline produces no encoding",
                    offset) };
            case ParityKind::Agrees:
                return std::unexpected { std::format(
                    "the recorded parity divergence at {} does not occur: the encodings agree", offset) };
            case ParityKind::Differs: break;
        }
        if (parity->offset != offset)
            return std::unexpected { std::format(
                "expected the recorded parity divergence at {}, got: {}", offset, parity->difference) };
        if (parity->digest != digest)
            return std::unexpected { std::format("the recorded parity divergence at {} is stale: Isoline's "
                                                 "encoding is now {}, not the recorded {}",
                                                 offset,
                                                 parity->digest,
                                                 digest) };
        return {};
    }

    /// Runs @p run on a thread with the stack the run's engine needs (EngineRow::threadStack()) and a MiB
    /// besides; on the calling thread when it needs none.
    /// @return What @p run returned; 2 when no such thread could run.
    [[nodiscard]] int runOnThread(ScriptOptions const& options, std::function<int()> const& run)
    {
        auto const needed = options.engine.row->threadStack(engineConfigOf(options.features, options.engine),
                                                            runtime::StoreLimits {});
        if (needed == 0)
            return run();
        auto status = 2;
        auto const ran = runtime::testing::runOnSmallStack(
            static_cast<std::size_t>(needed + (uint64_t { 1 } << 20)), [&] { status = run(); });
        if (!ran)
        {
            std::cerr << "isoline_spec_runner: no thread of the stack the run needs\n";
            return 2;
        }
        return status;
    }

    /// Runs @p script again under each of ScriptOptions::interleavedSeeds seeds, its threads interleaved
    /// (ThreadSchedule::Interleaved), if it starts any: each run must fail no command and skip as many as the
    /// concurrent run did. A failure is printed with its seed.
    /// @param script The script, its skips marked.
    /// @param location Its path.
    /// @param options How it ran concurrently.
    /// @param skipped How many commands the concurrent run skipped.
    /// @return How many seeds' runs failed.
    [[nodiscard]] uint32_t runInterleaved(Script const& script,
                                          std::string const& location,
                                          ScriptOptions const& options,
                                          std::size_t skipped)
    {
        auto const startsThreads =
            std::ranges::find(script.commands, CommandKind::Thread, &Command::kind) != script.commands.end();
        if (!startsThreads || options.interleavedSeeds == 0)
            return 0;
        auto observer = NoAgentObserver {};
        auto failed = uint32_t { 0 };
        for (auto const seed: std::views::iota(uint32_t { 0 }, options.interleavedSeeds))
        {
            auto interleaved = options;
            interleaved.schedule = ThreadSchedule::Interleaved;
            interleaved.scheduleSeed = seed;
            auto const runner = ScriptRunner { interleaved, std::cout, observer };
            auto const verdicts =
                runner.run(script.commands, script.oracle, std::format("{} (seed {})", location, seed));
            auto const seedSkipped = static_cast<std::size_t>(std::ranges::count(verdicts, Verdict::Skipped));
            if (std::ranges::find(verdicts, Verdict::Failed) != verdicts.end() || seedSkipped != skipped)
                ++failed;
        }
        std::cout << std::format("interleaved: {} seeds, {} failed\n", options.interleavedSeeds, failed);
        return failed;
    }

    /// Runs the script in @p directory: `<name>.wast` against `<name>.oracle`.
    /// @param directory The directory of one imported .wast file.
    /// @param expectedSkips How many of its commands are skipped.
    /// @param options The features the decoder and the validator accept, the engine and the suite's rules.
    /// @return 0 when every command passed and exactly @p expectedSkips were skipped, 1 when not or when
    ///         the oracle does not describe the script, and 2 when a file cannot be read.
    [[nodiscard]] int runDirectory(std::filesystem::path directory,
                                   std::size_t expectedSkips,
                                   ScriptOptions const& options)
    {
        if (!directory.has_filename())
            directory = directory.parent_path();
        auto const scriptPath = directory / (directory.filename().string() + ".wast");
        auto const script = readWast(scriptPath, options.suite.skips);
        if (!script)
        {
            (script.error().status == 2 ? std::cerr : std::cout) << script.error().message << '\n';
            return script.error().status;
        }

        auto const location = scriptPath.string();
        // Parity is a fact of each module's text, checked before anything runs; a command whose check fails
        // fails whatever its run gives.
        auto parityHolds = std::vector<bool>(script->commands.size(), true);
        for (auto const [ordinal, command]: core::views::enumerate(script->commands))
        {
            if (command.kind == CommandKind::Skip)
                continue;
            auto const entry = script->oracle.entries.find(ordinal);
            auto const* const oracleEntry = entry == script->oracle.entries.end() ? nullptr : &entry->second;
            auto const parity =
                holdToRecord(checkParity(command, oracleEntry, directory, options.features), oracleEntry);
            if (parity)
                continue;
            std::cout << std::format("{}:{}: {}\n", location, command.line, parity.error());
            parityHolds[ordinal] = false;
        }

        auto observer = NoAgentObserver {};
        auto const runner = ScriptRunner { options, std::cout, observer };
        auto const verdicts = runner.run(script->commands, script->oracle, location);
        auto counts = std::array<std::size_t, 3> {};
        for (auto const [ordinal, verdict]: core::views::enumerate(verdicts))
            ++counts.at(static_cast<std::size_t>(parityHolds[ordinal] ? verdict : Verdict::Failed));
        std::cout << std::format("passed {}, failed {}, skipped {}\n",
                                 counts[static_cast<std::size_t>(Verdict::Passed)],
                                 counts[static_cast<std::size_t>(Verdict::Failed)],
                                 counts[static_cast<std::size_t>(Verdict::Skipped)]);
        auto const skipped = counts[static_cast<std::size_t>(Verdict::Skipped)];
        if (skipped != expectedSkips)
            std::cout << std::format(
                "{}: skipped {}, but {} skips are pinned\n", location, skipped, expectedSkips);
        auto const seedsFailed = runInterleaved(*script, location, options, skipped);
        return counts[static_cast<std::size_t>(Verdict::Failed)] == 0 && skipped == expectedSkips
                       && seedsFailed == 0
                   ? 0
                   : 1;
    }

    /// The skip count a command line names.
    /// @param text The argument.
    /// @return Its value, or nullopt when it is no decimal number.
    [[nodiscard]] std::optional<std::size_t> parseCount(std::string_view text)
    {
        auto count = std::size_t { 0 };
        auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
        if (error != std::errc {} || end != text.data() + text.size())
            return std::nullopt;
        return count;
    }

    /// Reads an option's value into the options, or says why it names nothing.
    using OptionReader = std::expected<void, std::string> (*)(ScriptOptions& options, std::string_view value);

    /// One of the runner's own options: its flag, what reads its value, and its value for the usage line.
    /// Each is optional; the core options are parseOptions()'s.
    struct OptionRow
    {
        std::string_view flag;  ///< `--suite` and its siblings.
        OptionReader read;      ///< What reads its value.
        std::string_view usage; ///< Its value, for the usage line.
    };

    /// The row of @p rows whose `name` is @p name, or nullptr.
    template <typename Row, std::size_t Count>
    [[nodiscard]] constexpr Row const* rowNamed(std::array<Row, Count> const& rows,
                                                std::string_view name) noexcept
    {
        auto const found = std::ranges::find(rows, name, &Row::name);
        return found == rows.end() ? nullptr : &*found;
    }

    /// The gated features a `--component-features` value names: `none`, or feature names (wasm-tools'
    /// `--features` spellings) joined by commas.
    [[nodiscard]] std::expected<component::ComponentFeatureSet, std::string> componentFeaturesNamed(
        std::string_view value)
    {
        auto features = component::ComponentFeatureSet::defaults();
        if (value == "none")
            return features;
        for (auto const name: std::views::split(value, ','))
        {
            auto const text = std::string_view { name.begin(), name.end() };
            auto const row = std::ranges::find(
                component::ComponentFeatureTable, text, &component::ComponentFeatureRow::name);
            if (row == component::ComponentFeatureTable.end())
                return std::unexpected { std::format("no component feature named '{}'", text) };
            features = features.with(row->feature);
        }
        return features;
    }

    /// The runner's own options. Adding one is adding a row.
    constexpr auto Options = std::to_array<OptionRow>({
        { .flag = "--suite",
          .read = [](ScriptOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const* const row = rowNamed(Suites, value);
              if (row == nullptr)
                  return std::unexpected { std::format("no suite named '{}'", value) };
              options.suite = *row;
              return {};
          },
          .usage = "<core|component|wasm-tools>" },
        { .flag = "--component-features",
          .read = [](ScriptOptions& options, std::string_view value) -> std::expected<void, std::string> {
              return componentFeaturesNamed(value).transform(
                  [&](component::ComponentFeatureSet features) { options.componentFeatures = features; });
          },
          .usage = "<none|name,name…>" },
        { .flag = "--seeds",
          .read = [](ScriptOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const count = parseCount(value);
              if (!count || *count > std::numeric_limits<uint32_t>::max())
                  return std::unexpected { std::format("--seeds takes a count of seeds, not '{}'", value) };
              options.interleavedSeeds = static_cast<uint32_t>(*count);
              return {};
          },
          .usage = "<count>" },
    });

    /// The options a command line gives after its directory and skip count, as `--flag value` pairs: the
    /// runner's own (Options), each at most once, and the core ones, which parseOptions() reads.
    /// @param arguments The pairs.
    /// @return The options; or why they are none (an unknown or repeated flag, a bad value, a missing one).
    [[nodiscard]] std::expected<ScriptOptions, std::string> parseScriptOptions(
        std::span<char const* const> arguments)
    {
        if (arguments.size() % 2 != 0)
            return std::unexpected { std::string { "every option takes one value" } };
        auto options = ScriptOptions {};
        auto given = std::array<std::size_t, Options.size()> {};
        auto core = std::vector<char const*> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size() / 2))
        {
            auto const flag = std::string_view { arguments[2 * index] };
            auto const row = std::ranges::find(Options, flag, &OptionRow::flag);
            if (row == Options.end())
            {
                core.push_back(arguments[2 * index]);
                core.push_back(arguments[(2 * index) + 1]);
                continue;
            }
            if (++given.at(static_cast<std::size_t>(row - Options.begin())) > 1)
                return std::unexpected { std::format("{} is given twice", flag) };
            if (auto const read = row->read(options, arguments[(2 * index) + 1]); !read)
                return std::unexpected { read.error() };
        }
        auto run = parseOptions(core);
        if (!run)
            return std::unexpected { run.error() };
        options.features = run->features;
        options.engine = run->engine;
        return options;
    }

    /// The command line's usage, every option listed.
    [[nodiscard]] std::string usage()
    {
        auto text = std::string {
            "usage: isoline_spec_runner <directory> <expected skips> --features <wasm2|wasm3|all>[,-feature…]"
            " [--engine <reference|interpreter|compiled>] [--dispatch <switch|threaded|tailcall>]"
            " [--mode <production|deterministic>]"
        };
        for (auto const& option: Options)
            text += std::format(" [{} {}]", option.flag, option.usage);
        return text;
    }
} // namespace

} // namespace isoline::spectest

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const expectedSkips =
        arguments.size() >= 3 ? isoline::spectest::parseCount(arguments[2]) : std::nullopt;
    auto const options =
        arguments.size() >= 3
            ? isoline::spectest::parseScriptOptions(arguments.subspan(3))
            : std::expected<isoline::spectest::ScriptOptions, std::string> { std::unexpect,
                                                                             "no directory and skip count" };
    if (!expectedSkips || !options)
    {
        if (!options)
            std::cerr << "isoline_spec_runner: " << options.error() << '\n';
        std::cerr << isoline::spectest::usage() << '\n';
        return 2;
    }
    try
    {
        return isoline::spectest::runOnThread(*options, [&] {
            return isoline::spectest::runDirectory(arguments[1], *expectedSkips, *options);
        });
    }
    catch (std::exception const& error)
    {
        std::cerr << "isoline_spec_runner: " << error.what() << '\n';
        return 2;
    }
}
