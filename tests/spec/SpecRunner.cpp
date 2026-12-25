// SPDX-License-Identifier: Apache-2.0
//
// isoline_spec_runner <dir> <skips> --features <set> [--engine <e>] [--dispatch <d>]
// [--debug-code <omitted|emitted>] [--mode <m>] [--bounds <b>] [--suite <s>] [--component-features <f>]
// [--force-fibers <on|off>] [--seeds <n>]
// [--via-object <r>] [--expect-outside <n>] [--write-objects <directory>] [--pending <n>]
// [--debug <compare|step>] [--debug-sample <n|leading|sparse>] [--debug-plant <[fault:]n>]:
// runs one imported .wast file of a spec suite, <dir>/<name>.wast with its oracle <dir>/<name>.oracle,
// against the text reader, the decoder, the validator and an engine (ScriptRunner, which runs each thread of
// the script as an agent of its own), with the features of <set> on (wasm2, wasm3 or all). A component, told
// apart by its preamble (layerOf()), is loaded through the component api on engine <e>, each in a store of
// its own, and linked against the component spectest; a component suite (<s> = component) asserts its
// messages by substring and words core traps as Wasmtime does (D12). It fails when a command fails, when a
// module given as text does not encode as the oracle's binary does, and when the script skips other than
// <skips> commands, or other than <n> are pending (refused by the engine for work a later P20 task does,
// PendingRows): every skip and every pending command is pinned in tests/spec/files.txt, so none appears
// unnoticed. A script that
// starts threads runs again under each of <n> seeds, its threads interleaved by the deterministic scheduler
// (ThreadSchedule::Interleaved, D15), and fails when any of those runs does. A guard-page run (--bounds) on a
// host whose backend withholds guard-page code (execution::hostRunsGuardPageCode()) runs nothing and exits
// with status 4, which its test counts as skipped. A `--via-object` run sends the compiled engine's code
// through sealed objects (ObjectRoundTrip), and `--write-objects` keeps them. A `--debug compare` run, on
// debug code, compares its state before every instruction, or every <n>-th, with the reference interpreter's
// (StateTrace), and with --debug-plant must find the state of the <n>-th falsified; a script that starts
// threads is not compared, and exits with status 5, a skip too.
// A `--debug step` run steps through every instruction of every agent under a debugger that reads all there
// is, and must do as a run without one (SteppingHandler, OutcomeLog). Under the stress collector either
// collects at every stop too.
// `--debug-sample leading` reads every stop of the first million and every 64th after (LeadingStops),
// `sparse` fewer (SparseStops), which of the 64 depending on the script's name; the count line says how many
// were read, and which bound ended the reading of every stop.

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>
#include <core/Sha256.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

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
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "Oracle.hpp"
#include "OutcomeLog.hpp"
#include "Script.hpp"
#include "ScriptRunner.hpp"
#include "SpecCheck.hpp"
#include "SpecEngine.hpp"
#include "StateTrace.hpp"
#include "SteppingHandler.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/FixedKey.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/binary/Encoder.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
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
        auto const text = core::platform::NativeFileSystem::instance().readFile(path);
        if (!text)
            return std::unexpected { harnessFailure(std::format("cannot open {}", path.string())) };
        auto const bytes = std::as_bytes(std::span { *text });
        return std::vector<std::byte> { bytes.begin(), bytes.end() };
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

    /// How a module's compiled code reaches the store (P8 D11): `--via-object`'s value.
    enum class ObjectRoute : uint8_t
    {
        None,      ///< The engine compiles and seals it itself.
        Alternate, ///< Every second module through the key holder's path, the others through the channel's.
        Sealed,    ///< Every module precompiled, sealed, verified with the key, then loaded.
        Channel,   ///< Every module precompiled, sealed, then accepted from the trusted channel and loaded.
    };

    /// One `--via-object` value and the route it names.
    struct ObjectRouteRow
    {
        std::string_view name; ///< The value.
        ObjectRoute route;     ///< The route.
    };

    /// The routes `--via-object` names. Adding a route is adding a row.
    constexpr auto ObjectRoutes = std::to_array<ObjectRouteRow>({
        { .name = "alternate", .route = ObjectRoute::Alternate },
        { .name = "sealed", .route = ObjectRoute::Sealed },
        { .name = "channel", .route = ObjectRoute::Channel },
    });

    /// How many modules went through a sealed object, how many of those were accepted from the trusted
    /// channel rather than verified, and how many could not go through one (IObjectRoute::noteOutside()).
    struct ObjectCounts
    {
        std::size_t sealed = 0;   ///< Through a sealed object.
        std::size_t accepted = 0; ///< Of those, accepted from the trusted channel.
        std::size_t outside = 0;  ///< Outside the route.
    };

    /// The sealed-object round trip a `--via-object` run sends every module's code through (P8 D11): the
    /// engine precompiles the module, the fixed test key seals the payload, and the object is loaded back,
    /// verified with the key or accepted from the trusted channel as the route says. Every agent of a run
    /// shares it, so each call holds its mutex: the objects are numbered, and counted, one at a time.
    class ObjectRoundTrip final: public IObjectRoute
    {
      public:
        /// @param config The run's engine configuration; its features narrowed to what the compiler compiles,
        ///        which an api::Engine admits (a module using more is the runner's deferral, not this
        ///        class's).
        /// @param route How each object is loaded back; not None.
        /// @param directory Where each object is written, if anywhere.
        /// @param stem What its files' names start with.
        ObjectRoundTrip(isoline::api::EngineConfig config,
                        ObjectRoute route,
                        std::optional<std::filesystem::path> directory,
                        std::string stem):
            _engine { narrowed(std::move(config)) },
            _key { cache::testing::fixedSealingKey() },
            _route { route },
            _directory { std::move(directory) },
            _stem { std::move(stem) }
        {
        }

        [[nodiscard]] CodeResult codeOf(std::span<std::byte const> bytes) override
        {
            auto const lock = std::scoped_lock { _mutex };
            return _engine.precompileWithProof(bytes)
                .transform_error([](api::LoadError error) { return CodeError { std::move(error) }; })
                .and_then([&](api::PrecompiledModule precompiled) {
                    return loadSealed(bytes, std::move(precompiled));
                });
        }

        void noteOutside() override
        {
            auto const lock = std::scoped_lock { _mutex };
            ++_counts.outside;
        }

        /// @return What went through the route so far, and what stayed outside it.
        [[nodiscard]] ObjectCounts counts() const
        {
            auto const lock = std::scoped_lock { _mutex };
            return _counts;
        }

      private:
        /// @p config under the features the compiler compiles.
        [[nodiscard]] static isoline::api::EngineConfig narrowed(isoline::api::EngineConfig config)
        {
            config.features = compiler::compiledFeatures();
            return config;
        }

        /// Seals the payload of the module @p bytes, writes the object where asked, and loads it back: with
        /// the precompile's proof where the key verifies it, which this process sealed (isoline#58), so that
        /// its module is not validated twice; in full from the trusted channel, which crossed no proof.
        [[nodiscard]] CodeResult loadSealed(std::span<std::byte const> bytes,
                                            api::PrecompiledModule precompiled)
        {
            auto const sealed = cache::sealObject(
                _key,
                cache::ObjectContents {
                    .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) },
                    .identity = _engine.identity(),
                    .moduleBytes = bytes,
                    .payload = std::move(precompiled.payload) });
            auto const ordinal = _counts.sealed++;
            if (auto const written = write(ordinal, sealed.bytes()); !written)
                return std::unexpected { CodeError { ObjectFailure { .message = written.error() } } };
            // A copy, as a channel or a cache hands bytes over: the receiver owns its own.
            auto copy = std::vector<std::byte> { sealed.bytes().begin(), sealed.bytes().end() };
            auto const usesKey =
                _route == ObjectRoute::Sealed || (_route == ObjectRoute::Alternate && ordinal % 2 == 0);
            _counts.accepted += usesKey ? 0 : 1;
            return (usesKey ? loadVerified(std::move(copy), precompiled.proof)
                            : loadAccepted(std::move(copy)))
                .transform([](api::Module const& module) { return module.code(); });
        }

        /// @p bytes verified with the key, then loaded with @p proof of their module's validation.
        [[nodiscard]] std::expected<api::Module, CodeError> loadVerified(
            std::vector<std::byte> bytes, api::ValidationProof const& proof) const
        {
            auto const verified = cache::verifyObject(_key, std::move(bytes), cache::ObjectLimits {});
            if (!verified)
                return std::unexpected { rejected("the key rejected", verified.error()) };
            return _engine.loadPrecompiled(*verified, proof, api::CallerModuleBytes {})
                .transform_error([](api::LoadError error) { return CodeError { std::move(error) }; });
        }

        /// @p bytes accepted from the trusted channel, then loaded.
        [[nodiscard]] std::expected<api::Module, CodeError> loadAccepted(std::vector<std::byte> bytes) const
        {
            auto const accepted = cache::acceptFromTrustedChannel(std::move(bytes), cache::ObjectLimits {});
            if (!accepted)
                return std::unexpected { rejected("the trusted channel rejected", accepted.error()) };
            return _engine.loadPrecompiled(*accepted, api::CallerModuleBytes {})
                .transform_error([](api::LoadError error) { return CodeError { std::move(error) }; });
        }

        /// @return The failure of an object a verification refused.
        [[nodiscard]] static CodeError rejected(std::string_view who, cache::ObjectError error)
        {
            return ObjectFailure { .message = std::format("{} the object it sealed (ObjectError {})",
                                                          who,
                                                          std::to_underlying(error)) };
        }

        /// Writes object @p ordinal to the directory, if one was asked for, and prints its digest.
        /// @return Nothing; or why the directory or the file could not be written.
        [[nodiscard]] std::expected<void, std::string> write(std::size_t ordinal,
                                                             std::span<std::byte const> object) const
        {
            if (!_directory)
                return {};
            auto const name = std::format("{}.{}.isoline", _stem, ordinal);
            auto const path = *_directory / name;
            auto error = std::error_code {};
            std::filesystem::create_directories(*_directory, error);
            if (error)
                return std::unexpected { std::format(
                    "cannot create {}: {}", _directory->string(), error.message()) };
            auto file = std::ofstream { path, std::ios::binary };
            file.write(reinterpret_cast<char const*>(object.data()),
                       static_cast<std::streamsize>(object.size()));
            file.close();
            if (file.fail())
                return std::unexpected { std::format("cannot write {}", path.string()) };
            auto digest = std::string {};
            for (auto const byte: core::Sha256::hash(object))
                digest += std::format("{:02x}", static_cast<unsigned>(byte));
            std::cout << std::format("object\t{}\t{}\n", name, digest);
            return {};
        }

        isoline::api::Engine _engine;                    ///< The engine that precompiles and loads.
        cache::MacKey _key;                              ///< Seals and verifies.
        ObjectRoute _route;                              ///< How objects are loaded back.
        std::optional<std::filesystem::path> _directory; ///< Where objects are written.
        std::string _stem;                               ///< What their names start with.
        mutable std::mutex _mutex;                       ///< Serializes the agents' calls.
        ObjectCounts _counts;                            ///< What went through, and what did not.
    };

    /// What a run of debug code is checked against, beside its script.
    enum class DebugRun : uint8_t
    {
        None,    ///< Nothing.
        Compare, ///< The reference interpreter's state before every instruction (compareStates()).
        Step,    ///< A run without a debugger, while one steps through every instruction (SteppingHandler).
    };

    /// A command line's options: how the script runs, and how its compiled code goes through objects.
    struct RunnerOptions
    {
        ScriptOptions script; ///< How the script runs.
        /// How the compiled engine's code reaches the store: made by the engine (None), or through a sealed
        /// object (`--via-object`).
        ObjectRoute objectRoute = ObjectRoute::None;
        /// Where `--write-objects` writes each module's sealed object; none writes nothing.
        std::optional<std::filesystem::path> objectDirectory;
        /// How many modules the object route may leave outside it (`--expect-outside`, pinned per file in
        /// tests/spec/object-outside.txt): the run fails on any other number, so the fallback cannot widen.
        std::size_t expectedOutside = 0;
        /// How many commands are pinned pending (PendingRows): `--pending`, tests/spec/files.txt's count of
        /// the engine.
        std::size_t pending = 0;
        /// What a run of debug code is checked against (`--debug`).
        DebugRun debugRun = DebugRun::None;
        /// Which stops are read (`--debug-sample`): every one, unless given.
        TraceOptions debugStops;
        /// The stop whose state on debug code is falsified (`--debug-plant`), to test that it is found.
        std::optional<uint64_t> debugPlant;
        /// What is falsified under the debugger (`--debug-plant <fault>:<stop>`), likewise.
        std::optional<SteppingPlant> steppingPlant;
    };

    /// The exit status of a guard-page run on a host whose backend withholds guard-page code: its test's
    /// SKIP_RETURN_CODE (tests/spec/CMakeLists.txt).
    constexpr auto GuardPageCodeWithheldStatus = 4;

    /// The exit status of a `--debug compare` run of a script that starts threads, which runs nothing: its
    /// test's SKIP_RETURN_CODE.
    constexpr auto SeveralAgentsStatus = 5;

    /// Removes the objects an earlier run left in @p directory, so that none but this run's can be found
    /// there. Only `.isoline` files go; the directory is made if it does not exist.
    /// @param directory The `--write-objects` directory.
    /// @return Nothing; or why the directory could not be made or cleared.
    [[nodiscard]] std::expected<void, std::string> clearObjects(std::filesystem::path const& directory)
    {
        auto error = std::error_code {};
        std::filesystem::create_directories(directory, error);
        if (error)
            return std::unexpected { std::format(
                "cannot create {}: {}", directory.string(), error.message()) };
        // Not a range-for: its ++ is the throwing one, and a directory that fails mid-listing is a value
        // here.
        auto entries = std::filesystem::directory_iterator { directory, error };
        for (; !error && entries != std::filesystem::directory_iterator {}; entries.increment(error))
            if (entries->path().extension() == ".isoline")
            {
                auto removal = std::error_code {};
                std::filesystem::remove(entries->path(), removal);
                if (removal)
                    return std::unexpected { std::format(
                        "cannot remove {}: {}", entries->path().string(), removal.message()) };
            }
        if (error)
            return std::unexpected { std::format("cannot list {}: {}", directory.string(), error.message()) };
        return {};
    }

    /// The fault handler guard-page code needs (SpecEngine::guardPages), installed for the process; null for
    /// explicit checks.
    /// @return The handler, or null; or why it did not install.
    [[nodiscard]] std::expected<std::shared_ptr<execution::FaultHandler>, std::string> faultHandlerOf(
        SpecEngine const& engine)
    {
        if (!engine.guardPages)
            return nullptr;
        return execution::FaultHandler::install(execution::FaultHandlerConfig {},
                                                platform::systemFaultInterception())
            .transform_error([](execution::FaultHandlerError error) {
                return std::format("the fault handler did not install (error {})", std::to_underlying(error));
            });
    }

    /// Runs @p run on a thread with the stack the run's engine needs (EngineRow::threadStack()) and a MiB
    /// besides; on the calling thread when it needs none.
    /// @return What @p run returned; 2 when no such thread could run.
    [[nodiscard]] int runOnThread(ScriptOptions const& options, std::function<int()> const& run)
    {
        auto const needed = options.engine.row->threadStack(
            engineConfigOf(options.features, options.engine, nullptr), runtime::StoreLimits {});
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

    /// Whether @p script starts a thread.
    [[nodiscard]] bool startsThreads(Script const& script)
    {
        return std::ranges::contains(script.commands, CommandKind::Thread, &Command::kind);
    }

    /// Runs @p script again under each of ScriptOptions::interleavedSeeds seeds, its threads interleaved
    /// (ThreadSchedule::Interleaved), if it starts any: each run must fail no command and skip, and leave
    /// pending, as many as the concurrent run did. A failure is printed with its seed.
    /// @param script The script, its skips marked.
    /// @param location Its path.
    /// @param options How it ran concurrently.
    /// @param skipped How many commands the concurrent run skipped.
    /// @param pending How many commands the concurrent run left pending.
    /// @return How many seeds' runs failed.
    [[nodiscard]] uint32_t runInterleaved(Script const& script,
                                          std::string const& location,
                                          ScriptOptions const& options,
                                          std::size_t skipped,
                                          std::size_t pending)
    {
        if (!startsThreads(script) || options.interleavedSeeds == 0)
            return 0;
        auto observer = NoAgentObserver {};
        auto failed = uint32_t { 0 };
        for (auto const seed: std::views::iota(uint32_t { 0 }, options.interleavedSeeds))
        {
            auto interleaved = options;
            // The concurrent run checked the object route; the interleavings check the threads alone.
            interleaved.objectRoute = nullptr;
            interleaved.schedule = ThreadSchedule::Interleaved;
            interleaved.scheduleSeed = seed;
            auto const runner = ScriptRunner { interleaved, std::cout, observer };
            auto const verdicts =
                runner.run(script.commands, script.oracle, std::format("{} (seed {})", location, seed));
            auto const seedSkipped = static_cast<std::size_t>(std::ranges::count(verdicts, Verdict::Skipped));
            auto const seedPending = static_cast<std::size_t>(std::ranges::count(verdicts, Verdict::Pending));
            if (std::ranges::find(verdicts, Verdict::Failed) != verdicts.end() || seedSkipped != skipped
                || seedPending != pending)
                ++failed;
        }
        std::cout << std::format("interleaved: {} seeds, {} failed\n", options.interleavedSeeds, failed);
        return failed;
    }

    /// Tells another observer of every stop, but of one a depth too large: how a test sees the runner find a
    /// difference.
    class PlantedDifference final: public IStopObserver
    {
      public:
        /// @param stops What it tells.
        /// @param at The stop, from 0, whose depth is wrong.
        PlantedDifference(IStopObserver& stops, uint64_t at) noexcept: _stops { stops }, _at { at } {}

        void stopped(runtime::Store& store,
                     runtime::IDebuggedInvocation const& invocation,
                     uint32_t depth) override
        {
            _stops.stopped(store, invocation, depth + (_stop++ == _at ? 1 : 0));
        }

        void ended(runtime::IDebuggedInvocation const& invocation) noexcept override
        {
            _stops.ended(invocation);
        }

      private:
        IStopObserver& _stops;
        uint64_t _at;
        uint64_t _stop = 0;
    };

    /// Runs @p script on debug code as @p options say, and compares its state before every instruction with
    /// the reference interpreter's, which runs it too: the first difference is printed, with both states. The
    /// reference's own verdicts must be the interpreter's.
    /// @param script The script, its skips marked.
    /// @param location Its path.
    /// @param options How it runs, on debug code.
    /// @param trace What is compared.
    /// @param planted The stop at which debug code's state is falsified (`--debug-plant`); none for none.
    /// @return The interpreter's verdicts; or nothing where the two differ.
    [[nodiscard]] std::optional<std::vector<Verdict>> runCompared(Script const& script,
                                                                  std::string const& location,
                                                                  ScriptOptions const& options,
                                                                  TraceOptions const& trace,
                                                                  std::optional<uint64_t> planted)
    {
        auto observer = NoAgentObserver {};
        // A run's failures are printed the first time only: the others repeat it.
        auto discarded = std::ostringstream {};
        auto const runOn = [&](SpecEngine const& engine, std::optional<std::vector<Verdict>>& verdicts) {
            return [&, engine](IStopObserver& stops) {
                auto traced = options;
                traced.engine = engine;
                traced.stops = &stops;
                auto const runner = ScriptRunner {
                    traced, verdicts ? static_cast<std::ostream&>(discarded) : std::cout, observer
                };
                verdicts = runner.run(script.commands, script.oracle, location);
            };
        };
        auto referenceEngine = options.engine;
        referenceEngine.row = api::engines::rowOf(runtime::ExecutionEngine::Reference);
        referenceEngine.debugCode = runtime::DebugCode::Omitted;
        auto expected = std::optional<std::vector<Verdict>> {};
        auto actual = std::optional<std::vector<Verdict>> {};
        auto const compared = compareStates(
            runOn(referenceEngine, expected),
            [&, run = runOn(options.engine, actual)](IStopObserver& stops) {
                if (!planted)
                {
                    run(stops);
                    return;
                }
                auto falsified = PlantedDifference { stops, *planted };
                run(falsified);
            },
            trace);
        if (!compared)
        {
            auto const& difference = compared.error();
            std::cout << std::format("{}: the states differ at stop {}\nreference: {}{}: {}",
                                     location,
                                     difference.stop,
                                     difference.expected,
                                     options.engine.row->name,
                                     difference.actual);
            return std::nullopt;
        }
        if (expected != actual)
        {
            std::cout << std::format("{}: the reference's verdicts differ\n", location);
            return std::nullopt;
        }
        if (planted)
        {
            std::cout << std::format("{}: the state planted at stop {} was not found\n", location, *planted);
            return std::nullopt;
        }
        if (compared->read == 0 && compared->stops != 0)
        {
            std::cout << std::format("{}: the sample read none of {} stops\n", location, compared->stops);
            return std::nullopt;
        }
        std::cout << std::format("debug: {} of {} states compared, {}, none differs{}\n",
                                 compared->read,
                                 compared->stops,
                                 trace.parts == StateParts::Values ? "positions, locals and operands"
                                                                   : "positions alone",
                                 describe(trace, compared->bound));
        return actual;
    }

    /// Runs @p script on debug code as @p options say, and again under a debugger that steps through every
    /// instruction and reads all there is at each (SteppingHandler): it must be shown what the engine holds,
    /// and the script must do as it did, in results, traps, memories and steps (OutcomeLog).
    /// @param script The script, its skips marked.
    /// @param location Its path.
    /// @param options How it runs, on debug code.
    /// @param stepping The stops the guest is read at, and what is falsified (`--debug-plant`).
    /// @return The verdicts; or nothing where a value was shown wrong or the runs differ.
    [[nodiscard]] std::optional<std::vector<Verdict>> runStepped(Script const& script,
                                                                 std::string const& location,
                                                                 ScriptOptions const& options,
                                                                 SteppingOptions const& stepping)
    {
        auto const agents = startsThreads(script) ? Agents::Several : Agents::One;
        auto alone = OutcomeLog { agents };
        auto const expected =
            ScriptRunner { options, std::cout, alone }.run(script.commands, script.oracle, location);
        auto report = SteppingReport {};
        auto stepped = options;
        stepped.stepping = &report;
        stepped.steppingOptions = stepping;
        auto debugged = OutcomeLog { agents };
        auto actual =
            ScriptRunner { stepped, std::cout, debugged }.run(script.commands, script.oracle, location);
        if (report.wrong())
        {
            std::cout << std::format(
                "{}: the debugger shows what the engine does not hold: {}\n", location, *report.wrong());
            return std::nullopt;
        }
        // A debugger that lost a stop would leave the rest unread, and nothing else would tell. The threads
        // of a script may take other ways each time.
        if (agents == Agents::One)
        {
            auto counter = StopCounter {};
            auto counted = options;
            counted.stops = &counter;
            auto observer = NoAgentObserver {};
            auto discarded = std::ostringstream {};
            std::ignore =
                ScriptRunner { counted, discarded, observer }.run(script.commands, script.oracle, location);
            if (counter.counts() != report.counts())
            {
                auto const text = [](StopCounts const& counts) {
                    return std::format("{} stops, {} entries, {} throws, {} traps",
                                       counts.instructions,
                                       counts.entries,
                                       counts.throws,
                                       counts.traps);
                };
                std::cout << std::format("{}: the debugger reports {}, but the engine has {}\n",
                                         location,
                                         text(report.counts()),
                                         text(counter.counts()));
                return std::nullopt;
            }
        }
        if (stepping.plant)
        {
            std::cout << std::format(
                "{}: what was planted at stop {} was not found\n", location, stepping.plant->stop);
            return std::nullopt;
        }
        if (auto const difference = alone.firstDifference(debugged))
        {
            std::cout << std::format("{}: under the debugger the runs differ: {}\n", location, *difference);
            return std::nullopt;
        }
        if (expected != actual)
        {
            std::cout << std::format("{}: under the debugger the verdicts differ\n", location);
            return std::nullopt;
        }
        auto const stops = report.counts().instructions + report.counts().traps;
        if (report.read() == 0 && stops != 0)
        {
            std::cout << std::format("{}: the sample read none of {} stops\n", location, stops);
            return std::nullopt;
        }
        std::cout << std::format(
            "debug: {} of {} stops read, {} of all at a trap, {} outcomes equal without a debugger{}\n",
            report.read(),
            stops,
            report.counts().traps,
            alone.size(),
            describe(stepping.stops, report.bound()));
        return actual;
    }

    /// Runs the script in @p directory: `<name>.wast` against `<name>.oracle`.
    /// @param directory The directory of one imported .wast file.
    /// @param expectedSkips How many of its commands are skipped.
    /// @param runnerOptions The features the decoder and the validator accept, the engine, the suite's rules
    ///        and the object route.
    /// @return 0 when every command passed, exactly @p expectedSkips were skipped and the options' pinned
    ///         count were pending, 1 when not or when
    ///         the oracle does not describe the script, 2 when a file cannot be read, and
    ///         GuardPageCodeWithheldStatus when the run needs guard-page code this host does not run, and
    ///         SeveralAgentsStatus when states cannot be compared.
    [[nodiscard]] int runDirectory(std::filesystem::path directory,
                                   std::size_t expectedSkips,
                                   RunnerOptions const& runnerOptions)
    {
        auto options = runnerOptions.script;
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
        if (runnerOptions.debugRun == DebugRun::Compare && startsThreads(*script))
        {
            std::cout << "isoline_spec_runner: skipped, no two engines interleave a script's threads alike\n";
            return SeveralAgentsStatus;
        }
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

        if (options.engine.guardPages && !execution::hostRunsGuardPageCode())
        {
            std::cout << "isoline_spec_runner: skipped, this host's backend withholds guard-page code "
                         "(TargetRow::guardPages)\n";
            return GuardPageCodeWithheldStatus;
        }
        auto faultHandler = faultHandlerOf(options.engine);
        if (!faultHandler)
        {
            std::cerr << std::format("isoline_spec_runner: {}\n", faultHandler.error());
            return 2;
        }
        options.faultHandler = std::move(*faultHandler);
        if (runnerOptions.objectDirectory)
            if (auto const cleared = clearObjects(*runnerOptions.objectDirectory); !cleared)
            {
                std::cerr << std::format("isoline_spec_runner: {}\n", cleared.error());
                return 2;
            }
        auto objects = runnerOptions.objectRoute == ObjectRoute::None
                           ? nullptr
                           : std::make_unique<ObjectRoundTrip>(
                                 engineConfigOf(options.features, options.engine, options.faultHandler),
                                 runnerOptions.objectRoute,
                                 runnerOptions.objectDirectory,
                                 scriptPath.stem().string());
        options.objectRoute = objects.get();

        auto observer = NoAgentObserver {};
        auto const runner = ScriptRunner { options, std::cout, observer };
        // The script's own name, which is the same wherever the suite lies.
        auto const debugStops = optionsFor(runnerOptions.debugStops, directory.filename().string());
        auto const verdicts = [&]() -> std::optional<std::vector<Verdict>> {
            switch (runnerOptions.debugRun)
            {
                case DebugRun::Compare:
                    return runCompared(*script, location, options, debugStops, runnerOptions.debugPlant);
                case DebugRun::Step:
                    return runStepped(
                        *script,
                        location,
                        options,
                        SteppingOptions { .stops = debugStops, .plant = runnerOptions.steppingPlant });
                case DebugRun::None: break;
            }
            return runner.run(script->commands, script->oracle, location);
        }();
        if (!verdicts)
            return 1;
        auto counts = std::array<std::size_t, static_cast<std::size_t>(Verdict::Pending) + 1> {};
        for (auto const [ordinal, verdict]: core::views::enumerate(*verdicts))
            ++counts.at(static_cast<std::size_t>(parityHolds[ordinal] ? verdict : Verdict::Failed));
        std::cout << std::format("passed {}, failed {}, skipped {}, pending {}\n",
                                 counts[static_cast<std::size_t>(Verdict::Passed)],
                                 counts[static_cast<std::size_t>(Verdict::Failed)],
                                 counts[static_cast<std::size_t>(Verdict::Skipped)],
                                 counts[static_cast<std::size_t>(Verdict::Pending)]);
        auto const skipped = counts[static_cast<std::size_t>(Verdict::Skipped)];
        if (skipped != expectedSkips)
            std::cout << std::format(
                "{}: skipped {}, but {} skips are pinned\n", location, skipped, expectedSkips);
        auto const pending = counts[static_cast<std::size_t>(Verdict::Pending)];
        if (pending != runnerOptions.pending)
            std::cout << std::format(
                "{}: {} pending, but {} are pinned\n", location, pending, runnerOptions.pending);
        auto const objectCounts = objects ? objects->counts() : ObjectCounts {};
        if (objects)
            std::cout << std::format("objects: {} modules through sealed objects, {} verified, {} accepted "
                                     "from the channel, {} outside them\n",
                                     objectCounts.sealed,
                                     objectCounts.sealed - objectCounts.accepted,
                                     objectCounts.accepted,
                                     objectCounts.outside);
        auto const outsidePinned = !objects || objectCounts.outside == runnerOptions.expectedOutside;
        if (!outsidePinned)
            std::cout << std::format("{}: {} modules outside the object route, but {} are pinned "
                                     "(tests/spec/object-outside.txt)\n",
                                     location,
                                     objectCounts.outside,
                                     runnerOptions.expectedOutside);
        auto const seedsFailed = runInterleaved(*script, location, options, skipped, pending);
        return counts[static_cast<std::size_t>(Verdict::Failed)] == 0 && skipped == expectedSkips
                       && pending == runnerOptions.pending && outsidePinned && seedsFailed == 0
                   ? 0
                   : 1;
    }

    /// The skip or pending count a command line names.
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
    using OptionReader = std::expected<void, std::string> (*)(RunnerOptions& options, std::string_view value);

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
            // A gate wasm-tools has no flag for has no name, and no empty name selects it.
            if (text.empty() || row == component::ComponentFeatureTable.end())
                return std::unexpected { std::format("no component feature named '{}'", text) };
            features = features.with(row->feature);
        }
        return features;
    }

    /// A `--force-fibers` value and the fiber policy it names.
    struct FiberPolicyName
    {
        std::string_view name;                  ///< `on` or `off`.
        component::runtime::FiberPolicy policy; ///< What component stores run their calls on.
    };

    /// The `--force-fibers` values: `on` runs every component call on a fiber (the `.fibers` variants).
    constexpr auto FiberPolicyNames = std::to_array<FiberPolicyName>({
        { .name = "off", .policy = component::runtime::FiberPolicy::Static },
        { .name = "on", .policy = component::runtime::FiberPolicy::Always },
    });

    /// A `--debug` value and the run it names.
    struct DebugRunName
    {
        std::string_view name; ///< `compare` or `step`.
        DebugRun run;          ///< What the run is checked against.
    };

    /// The `--debug` values.
    constexpr auto DebugRunNames = std::to_array<DebugRunName>({
        { .name = "compare", .run = DebugRun::Compare },
        { .name = "step", .run = DebugRun::Step },
    });

    /// A `--debug-sample` value that names a choice of stops.
    struct StopChoice
    {
        std::string_view name; ///< `leading` or `sparse`.
        TraceOptions stops;    ///< The stops.
    };

    /// The `--debug-sample` values that are no count.
    constexpr auto StopChoices = std::to_array<StopChoice>({
        { .name = "leading", .stops = LeadingStops },
        { .name = "sparse", .stops = SparseStops },
    });

    /// A fault `--debug-plant` plants in a `--debug step` run.
    struct PlantedFaultName
    {
        std::string_view name; ///< `lost`, `entry`, `value` or `reason`.
        PlantedFault fault;    ///< The fault.
    };

    /// The faults, by name.
    constexpr auto PlantedFaults = std::to_array<PlantedFaultName>({
        { .name = "lost", .fault = PlantedFault::LostStop },
        { .name = "entry", .fault = PlantedFault::LostEntry },
        { .name = "value", .fault = PlantedFault::WrongValue },
        { .name = "reason", .fault = PlantedFault::WrongReason },
    });

    /// The runner's own options. Adding one is adding a row.
    constexpr auto Options = std::to_array<OptionRow>({
        { .flag = "--suite",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const* const row = rowNamed(Suites, value);
              if (row == nullptr)
                  return std::unexpected { std::format("no suite named '{}'", value) };
              options.script.suite = *row;
              return {};
          },
          .usage = "<core|component|wasm-tools>" },
        { .flag = "--component-features",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              return componentFeaturesNamed(value).transform([&](component::ComponentFeatureSet features) {
                  options.script.componentFeatures = features;
              });
          },
          .usage = "<none|name,name…>" },
        { .flag = "--force-fibers",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const row = std::ranges::find(FiberPolicyNames, value, &FiberPolicyName::name);
              if (row == FiberPolicyNames.end())
                  return std::unexpected { std::format("--force-fibers takes on or off, not '{}'", value) };
              options.script.fiberPolicy = row->policy;
              return {};
          },
          .usage = "<on|off>" },
        { .flag = "--seeds",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const count = parseCount(value);
              if (!count || *count > std::numeric_limits<uint32_t>::max())
                  return std::unexpected { std::format("--seeds takes a count of seeds, not '{}'", value) };
              options.script.interleavedSeeds = static_cast<uint32_t>(*count);
              return {};
          },
          .usage = "<count>" },
        { .flag = "--via-object",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const row = std::ranges::find(ObjectRoutes, value, &ObjectRouteRow::name);
              if (row == ObjectRoutes.end())
                  return std::unexpected { std::format("no object route named '{}'", value) };
              options.objectRoute = row->route;
              return {};
          },
          .usage = "<alternate|sealed|channel>" },
        { .flag = "--expect-outside",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const count = parseCount(value);
              if (!count)
                  return std::unexpected { std::format("'{}' is no count", value) };
              options.expectedOutside = *count;
              return {};
          },
          .usage = "<count>" },
        { .flag = "--write-objects",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              options.objectDirectory = std::filesystem::path { value };
              return {};
          },
          .usage = "<directory>" },
        { .flag = "--pending",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const count = parseCount(value);
              if (!count)
                  return std::unexpected { std::format("'{}' is no pending count", value) };
              options.pending = *count;
              return {};
          },
          .usage = "<count>" },
        { .flag = "--debug",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const row = std::ranges::find(DebugRunNames, value, &DebugRunName::name);
              if (row == DebugRunNames.end())
                  return std::unexpected { std::format("--debug takes compare or step, not '{}'", value) };
              options.debugRun = row->run;
              return {};
          },
          .usage = "<compare|step>" },
        { .flag = "--debug-plant",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              auto const colon = value.find(':');
              auto const stop = parseCount(colon == std::string_view::npos ? value : value.substr(colon + 1));
              if (!stop)
                  return std::unexpected { std::format("--debug-plant takes a stop, not '{}'", value) };
              if (colon == std::string_view::npos)
              {
                  options.debugPlant = stop;
                  return {};
              }
              auto const row =
                  std::ranges::find(PlantedFaults, value.substr(0, colon), &PlantedFaultName::name);
              if (row == PlantedFaults.end())
                  return std::unexpected { std::format("--debug-plant knows no fault '{}'",
                                                       value.substr(0, colon)) };
              options.steppingPlant = SteppingPlant { .fault = row->fault, .stop = *stop };
              return {};
          },
          .usage = "<[lost:|entry:|value:|reason:]stop>" },
        { .flag = "--debug-sample",
          .read = [](RunnerOptions& options, std::string_view value) -> std::expected<void, std::string> {
              if (auto const row = std::ranges::find(StopChoices, value, &StopChoice::name);
                  row != StopChoices.end())
              {
                  options.debugStops = row->stops;
                  return {};
              }
              auto const count = parseCount(value);
              if (!count || *count == 0 || *count > std::numeric_limits<uint32_t>::max())
                  return std::unexpected { std::format(
                      "--debug-sample takes leading, sparse or a count from 1, not '{}'", value) };
              options.debugStops.sample = static_cast<uint32_t>(*count);
              return {};
          },
          .usage = "<leading|sparse|count>" },
    });

    /// The options a command line gives after its directory and skip count, as `--flag value` pairs: the
    /// runner's own (Options), each at most once, and the core ones, which parseOptions() reads.
    /// @param arguments The pairs.
    /// @return The options; or why they are none (an unknown or repeated flag, a bad value, a missing one).
    [[nodiscard]] std::expected<RunnerOptions, std::string> parseRunnerOptions(
        std::span<char const* const> arguments)
    {
        if (arguments.size() % 2 != 0)
            return std::unexpected { std::string { "every option takes one value" } };
        auto options = RunnerOptions {};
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
        options.script.features = run->features;
        options.script.engine = run->engine;
        if (options.objectRoute == ObjectRoute::None && options.objectDirectory)
            return std::unexpected { std::string { "--write-objects needs --via-object" } };
        if (options.objectRoute != ObjectRoute::None
            && options.script.engine.row->engine != runtime::ExecutionEngine::Compiled)
            return std::unexpected { std::string { "--via-object needs --engine compiled" } };
        if (options.objectRoute == ObjectRoute::None && options.expectedOutside != 0)
            return std::unexpected { std::string { "--expect-outside needs --via-object" } };
        if (options.debugRun != DebugRun::None
            && options.script.engine.debugCode != runtime::DebugCode::Emitted)
            return std::unexpected { std::string { "--debug needs --debug-code emitted" } };
        // A component's guests run in stores of their own, which tell of no stop.
        if (options.debugRun != DebugRun::None && options.script.suite.name != Suites.front().name)
            return std::unexpected { std::string { "--debug needs the core suite" } };
        if (options.debugRun == DebugRun::None && options.debugStops != TraceOptions {})
            return std::unexpected { std::string { "--debug-sample needs --debug" } };
        if (options.debugRun != DebugRun::Step && options.steppingPlant)
            return std::unexpected { std::string { "--debug-plant <fault>:<stop> needs --debug step" } };
        if (options.debugRun != DebugRun::Compare && options.debugPlant)
            return std::unexpected { std::string { "--debug-plant needs --debug compare" } };
        return options;
    }

    /// The command line's usage, every option listed.
    [[nodiscard]] std::string usage()
    {
        auto text = std::string {
            "usage: isoline_spec_runner <directory> <expected skips> --features <wasm2|wasm3|all>[,-feature…]"
            " [--engine <reference|interpreter|compiled>] [--dispatch <switch|threaded|tailcall>]"
            " [--debug-code <omitted|emitted>]"
            " [--mode <production|deterministic>] [--bounds <explicit|guard-parity|guard-capped>]"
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
            ? isoline::spectest::parseRunnerOptions(arguments.subspan(3))
            : std::expected<isoline::spectest::RunnerOptions, std::string> { std::unexpect,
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
        return isoline::spectest::runOnThread(options->script, [&] {
            return isoline::spectest::runDirectory(arguments[1], *expectedSkips, *options);
        });
    }
    catch (std::exception const& error)
    {
        std::cerr << "isoline_spec_runner: " << error.what() << '\n';
        return 2;
    }
}
