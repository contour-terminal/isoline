// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/DebugLauncher.hpp>

#include <core/Utf8Path.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/StandardStreams.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/ComponentRun.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/cli/DebugLog.hpp>
#include <isoline/cli/DebugStreams.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/LaunchArguments.hpp>
#include <isoline/cli/ModuleRun.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/dap/ComponentThreads.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::cli
{

namespace
{
    /// What the exit code of a program is that was ended.
    constexpr auto StoppedExitCode = int32_t { 1 };

    /// How the `producers` section begins of a core module that wit-component alone made, its shim or its
    /// fixup: one field, `processed-by`, of one entry. A program's own module names its compiler there, too.
    constexpr auto GlueProducers = std::string_view { "\x01\x0cprocessed-by\x01\x0dwit-component" };

    /// The most bytes a file with debug information may have.
    constexpr auto MaxSymbolFileBytes = std::size_t { 512 } << 20U;

    /// The most bytes a file of rules may have.
    constexpr auto MaxRuleFileBytes = std::size_t { 1 } << 20U;

    /// Where the guest's standard output and error go.
    class GuestOutput
    {
      public:
        /// @param loop Where writes wait. @param sink The client's console. Both outlive this.
        GuestOutput(core::net::EventLoop& loop, dap::IOutputSink& sink): _loop { &loop }, _sink { &sink }
        {
            sink.onRoom([room = _room] { room->raise(); });
        }

        /// A stream for one of the two.
        /// @param category Which.
        /// @param file The file it goes to; null: the client's console.
        [[nodiscard]] std::unique_ptr<core::net::IOutputStream> stream(
            dap::OutputCategory category, std::shared_ptr<OutputFile const> file) const
        {
            if (file != nullptr)
                return std::make_unique<FileOutputStream>(std::move(file));
            return std::make_unique<SinkOutputStream>(*_loop, *_sink, _room, category);
        }

      private:
        core::net::EventLoop* _loop;
        dap::IOutputSink* _sink;
        /// Shared with the function the sink has and with the streams.
        std::shared_ptr<RoomSignal> _room = std::make_shared<RoomSignal>();
    };

    /// The custom sections of the files a launch names for their debug information, one entry a file. Moving
    /// it leaves the sections where they are.
    using SymbolFiles = std::vector<std::vector<binary::CustomSection>>;

    /// A program between the session and the code that `run` drives it with.
    class Debuggee: public dap::IDebuggee, private ITurnHook
    {
      public:
        [[nodiscard]] std::span<dap::ModuleEntry const> modules() const noexcept final { return _modules; }

        [[nodiscard]] dap::GuestEnd run(dap::IGuestGate& gate) final
        {
            _gate = &gate;
            auto const outcome = drive(*this);
            // One that failed by itself has done so, also where the session ends it meanwhile.
            if (!outcome.has_value())
                return { .exitCode = static_cast<int32_t>(exitCodeOf(outcome.error().refusal)),
                         .error = outcome.error().message };
            if (outcome->kind == GuestEndKind::Stopped)
                return { .exitCode = StoppedExitCode };
            return { .exitCode = static_cast<int32_t>(outcome->status) };
        }

        void wake() noexcept final
        {
            // A drive that waits for the host asks its hook every millisecond.
        }

        void end() noexcept final
        {
            auto const lock = std::scoped_lock { _mutex };
            _isToEnd = true;
            if (_interrupter != nullptr)
                _interrupter->interrupt();
        }

        [[nodiscard]] std::vector<dap::ThreadEntry> threads() const final
        {
            auto const* const store = _component.load();
            if (store == nullptr)
                return { dap::ThreadEntry { .id = 1, .name = "main" } };
            return dap::threadsOf(*store);
        }

        [[nodiscard]] std::string trapText() const final
        {
            auto const* const store = _component.load();
            return store == nullptr ? std::string {} : store->trapMessage();
        }

      protected:
        /// @param modules Its core modules.
        /// @param symbolFiles What their external sections lie in.
        Debuggee(std::vector<dap::ModuleEntry> modules, SymbolFiles symbolFiles) noexcept:
            _modules { std::move(modules) }, _symbolFiles { std::move(symbolFiles) }
        {
        }

        /// Whether the session ended it.
        [[nodiscard]] bool isToEnd()
        {
            auto const lock = std::scoped_lock { _mutex };
            return _isToEnd;
        }

      private:
        /// Drives it to its end.
        /// @param turns The hook to drive it with.
        [[nodiscard]] virtual GuestOutcome drive(cli::ITurnHook& turns) = 0;

        [[nodiscard]] Turn betweenTurns() final
        {
            return _gate->betweenTurns() == dap::Turn::End ? Turn::End : Turn::GoOn;
        }

        void storeBegins(GuestStore const& store) final
        {
            _component = store.component;
            auto const lock = std::scoped_lock { _mutex };
            _interrupter = store.interrupter;
            // The session may have ended it before there was anything to interrupt.
            if (_isToEnd)
                _interrupter->interrupt();
        }

        void storeEnds() noexcept final { _component = nullptr; }

        std::vector<dap::ModuleEntry> _modules;
        SymbolFiles _symbolFiles;         ///< They own what _modules' external sections view.
        dap::IGuestGate* _gate = nullptr; ///< The session's, while it runs.
        /// The store of a component, while there is one. Read by the session's thread while this one is
        /// parked.
        std::atomic<component::api::ComponentStore const*> _component { nullptr };
        std::mutex _mutex;                                 ///< Guards what follows.
        std::shared_ptr<api::Interrupter> _interrupter {}; ///< The store's; null before there is one.
        bool _isToEnd = false;                             ///< Whether the session ended it.
    };

    /// A core module. Its results are its output, as `run` prints them.
    class ModuleDebuggee final: public Debuggee
    {
      public:
        /// @param modules Its one module. @param symbolFiles As Debuggee's.
        /// @param module It, prepared. @param results What it prints to. @param output Where that goes.
        /// @param loop Where that is written; outlives this.
        ModuleDebuggee(std::vector<dap::ModuleEntry> modules,
                       SymbolFiles symbolFiles,
                       PreparedModule module,
                       std::unique_ptr<std::ostringstream> results,
                       std::unique_ptr<core::net::IOutputStream> output,
                       core::net::EventLoop& loop):
            Debuggee { std::move(modules), std::move(symbolFiles) },
            _results { std::move(results) },
            _module { std::move(module) },
            _output { std::move(output) },
            _loop { &loop }
        {
        }

      private:
        [[nodiscard]] GuestOutcome drive(cli::ITurnHook& turns) override
        {
            auto outcome = _module.drive(&turns);
            auto const text = _results->str();
            auto const bytes = std::as_bytes(std::span { text });
            if (bytes.empty())
                return outcome;
            auto const written = _loop->blockOn(_output->write({ bytes.begin(), bytes.end() }));
            if (!written)
                return fail(Refusal::Unwritable,
                            std::format("cannot write its results: {}", written.error().toString()));
            // A handle that fails part-way says no more than how far it came.
            if (*written != bytes.size())
                return fail(Refusal::Unwritable,
                            std::format("cannot write its results: only {} of {} bytes were written",
                                        *written,
                                        bytes.size()));
            return outcome;
        }

        std::unique_ptr<std::ostringstream> _results; ///< Its context's output; before what refers to it.
        PreparedModule _module;
        std::unique_ptr<core::net::IOutputStream> _output;
        core::net::EventLoop* _loop;
    };

    /// A component, with what of the process its context names and it does not use.
    class ComponentDebuggee final: public Debuggee
    {
      public:
        /// @param modules Its core modules. @param symbolFiles As Debuggee's.
        /// @param component It, prepared. @param loop Where it is driven. @param sink The client's console.
        /// Both outlive this.
        ComponentDebuggee(std::vector<dap::ModuleEntry> modules,
                          SymbolFiles symbolFiles,
                          PreparedComponent component,
                          core::net::EventLoop& loop,
                          dap::IOutputSink& sink):
            Debuggee { std::move(modules), std::move(symbolFiles) },
            _component { std::move(component) },
            _loop { &loop },
            _sink { &sink }
        {
        }

      private:
        [[nodiscard]] GuestOutcome drive(cli::ITurnHook& turns) override
        {
            return _loop->blockOn(_component.drive(&turns));
        }

        void streamsGivenUp() override
        {
            // Whoever ended it does not wait for its output.
            if (isToEnd())
                return;
            constexpr auto Text = std::string_view {
                "the program ended, but its output was not taken in time: the end of it may be missing\n"
            };
            static_cast<void>(_sink->write(dap::OutputCategory::Console, std::as_bytes(std::span { Text })));
        }

        PreparedComponent _component;
        core::net::EventLoop* _loop;
        dap::IOutputSink* _sink;
    };

    /// What a core module of a component is.
    /// @param module It.
    [[nodiscard]] dap::ModuleRole roleOf(api::Module const& module)
    {
        auto const map = debug::CodeMap::of(module);
        if (!map.has_value())
            return dap::ModuleRole::Program; // uncovered(debug-code-emitted)
        auto const isGlue = [](api::CustomSection const& section) {
            return section.name == "producers"
                   && std::ranges::equal(std::span { section.bytes }.first(
                                             std::min(section.bytes.size(), GlueProducers.size())),
                                         std::as_bytes(std::span { GlueProducers }));
        };
        return std::ranges::any_of(map->customSections(), isGlue) ? dap::ModuleRole::Glue
                                                                  : dap::ModuleRole::Program;
    }

    /// The file a core module says its debug information is in.
    /// @param module It.
    /// @return The file, as the module has it; nothing where it says nothing, or has the information itself.
    [[nodiscard]] std::optional<std::string> symbolFileOf(api::Module const& module)
    {
        auto map = debug::CodeMap::of(module);
        if (!map.has_value())
            return std::nullopt; // uncovered(debug-code-emitted)
        auto const symbols = symbols::DwarfSymbols::create(*std::move(map), {});
        if (symbols.has_value() || symbols.error().code != symbols::SymbolErrorCode::ExternalDebugInformation
            || symbols.error().files.empty())
            return std::nullopt;
        return symbols.error().files.front();
    }

    /// The last part of a path of either form, as a module may name a file of another system.
    [[nodiscard]] std::string_view fileNameOf(std::string_view path)
    {
        auto const separator = path.find_last_of("/\\");
        return separator == std::string_view::npos ? path : path.substr(separator + 1);
    }

    /// The core modules of a component, as a person sees them.
    /// @param component It.
    [[nodiscard]] std::vector<dap::ModuleEntry> modulesOf(component::api::Component const& component)
    {
        auto modules = std::vector<dap::ModuleEntry> {};
        for (auto const& module: component.coreModules())
            modules.push_back({ .name = std::format("module {}", modules.size() + 1),
                                .module = module,
                                .role = roleOf(module) });
        return modules;
    }

    /// Loads one program: what the launch and the session give, and what is made of it on the way.
    class Loading
    {
      public:
        /// @param context The verb's. @param plan The launch, whose features count and not the verb's.
        Loading(VerbContext const& context,
                LaunchPlan const& plan,
                debug::Debugger& debugger,
                dap::IOutputSink& output):
            _context { contextOf(
                context, context.output, featureChoiceNamed(plan.command.value(VerbOption::Features))) },
            _loop { context.environment.loop },
            _sink { &output },
            _output { *_loop, output }
        {
            _setup.debugger = &debugger;
        }

        [[nodiscard]] std::expected<dap::Loaded, Failure> load(LaunchPlan plan)
        {
            _setup.dispatch = plan.dispatch;
            _setup.maxSteps = plan.maxSteps;
            _setup.maxCompileBytes = plan.maxCompileBytes;
            auto const& input = plan.command.input;
            auto const maxBytes = readLimitOf(input, _context);
            auto read = inputOf(_loop->blockOn(_context.files.read(input, maxBytes)), input, maxBytes);
            if (!read)
                return std::unexpected { std::move(read).error() };
            if (isObject(*read))
                return fail(
                    Refusal::ObjectInput,
                    std::format("{}: error: an object holds compiled code, which has nothing to debug; "
                                "launch the .wasm it was made from",
                                input));
            auto bytes = binaryOf(std::move(*read), _context, input);
            if (!bytes)
                return std::unexpected { std::move(bytes).error() };
            if (auto checked = checkOutputs(plan); !checked)
                return std::unexpected { std::move(checked).error() };
            auto loaded = dap::Loaded {};
            for (auto const& path: plan.formatters)
            {
                auto text = readText(path);
                // Values are shown without them, too, so their loss is told and ends nothing.
                if (text.has_value())
                    loaded.ruleFiles.push_back({ .path = path, .text = *std::move(text) });
                else
                    tell(std::format("{}. No rule of this file is used\n", text.error().message));
            }
            if (auto made = makeStreams(plan); !made)
                return std::unexpected { std::move(made).error() };
            auto const isComponent = formatOf(*bytes).kind == BinaryKind::Component;
            auto program =
                isComponent ? loadComponentProgram(plan, *bytes) : loadModuleProgram(plan, *std::move(bytes));
            if (!program)
                return std::unexpected { std::move(program).error() };
            if (auto opened = openOutputs(); !opened)
                return std::unexpected { std::move(opened).error() };
            for (auto const& key:
                 keysWithoutEffect(plan, isComponent ? ProgramKind::Component : ProgramKind::Module))
                tell(std::format(
                    "`{}` has no effect on a {}\n", key, isComponent ? "component" : "core module"));
            loaded.debuggee = *std::move(program);
            loaded.sourceMap = std::move(plan.sourceMap);
            loaded.usedKeys = std::move(plan.usedKeys);
            return loaded;
        }

      private:
        using Program = std::expected<std::unique_ptr<dap::IDebuggee>, Failure>;

        [[nodiscard]] Program loadModuleProgram(LaunchPlan const& plan, std::vector<std::byte> bytes)
        {
            auto command = plan.command;
            command.trailing = plan.invokeArguments;
            auto results = std::make_unique<std::ostringstream>();
            auto prepared = _loop->blockOn(prepareModule(contextOf(_context, *results, _context.features),
                                                         std::move(command),
                                                         std::nullopt,
                                                         std::move(bytes),
                                                         &_setup));
            if (!prepared)
                return std::unexpected { std::move(prepared).error() };
            auto const path = core::pathFromUtf8(plan.command.input);
            auto modules = std::vector<dap::ModuleEntry> {};
            modules.push_back({ .name = path ? core::pathToUtf8(path->filename()) : plan.command.input,
                                .module = prepared->module(),
                                .role = dap::ModuleRole::Program });
            auto symbols = symbolsFor(plan, modules);
            if (!symbols)
                return std::unexpected { std::move(symbols).error() };
            return std::make_unique<ModuleDebuggee>(std::move(modules),
                                                    *std::move(symbols),
                                                    *std::move(prepared),
                                                    std::move(results),
                                                    std::move(_streams.output),
                                                    *_loop);
        }

        [[nodiscard]] Program loadComponentProgram(LaunchPlan const& plan, std::span<std::byte const> bytes)
        {
            auto component = loadComponent(_context, plan.command, bytes, &_setup, plan.grants);
            if (!component)
                return std::unexpected { std::move(component).error() };
            auto modules = modulesOf(component->component);
            auto symbols = symbolsFor(plan, modules);
            if (!symbols)
                return std::unexpected { std::move(symbols).error() };
            auto prepared =
                _loop->blockOn(PreparedComponent::prepare(std::move(*component), std::move(_streams)));
            if (!prepared)
                return std::unexpected { std::move(prepared).error() };
            return std::make_unique<ComponentDebuggee>(
                std::move(modules), *std::move(symbols), *std::move(prepared), *_loop, *_sink);
        }

        /// @p context with another output and other features.
        [[nodiscard]] static VerbContext contextOf(VerbContext const& context,
                                                   std::ostream& output,
                                                   FeatureChoice features)
        {
            return VerbContext { .files = context.files,
                                 .output = output,
                                 .diagnostics = context.diagnostics,
                                 .environment = context.environment,
                                 .features = features,
                                 .limits = context.limits,
                                 .objects = context.objects };
        }

        [[nodiscard]] std::expected<std::string, Failure> readText(std::string const& path)
        {
            auto bytes =
                inputOf(_loop->blockOn(_context.files.read(path, MaxRuleFileBytes)), path, MaxRuleFileBytes);
            return std::move(bytes).transform([](std::vector<std::byte> const& read) {
                return std::string { reinterpret_cast<char const*>(read.data()), read.size() };
            });
        }

        /// Makes the guest's three streams. A file for output is opened by openOutputs() alone.
        [[nodiscard]] std::expected<void, Failure> makeStreams(LaunchPlan const& plan)
        {
            if (plan.input.has_value())
            {
                auto input = _loop->blockOn(openInputFile(&_context.environment.fileSystem, *plan.input));
                if (!input)
                    return fail(Refusal::Unreadable, std::format("error: {}", input.error()));
                _streams.input = *std::move(input);
            }
            else
                _streams.input = std::make_unique<ClosedStandardInput>();
            if (plan.output.has_value())
                _outputs.push_back({ .path = *plan.output, .file = std::make_shared<OutputFile>() });
            _streams.output = _output.stream(dap::OutputCategory::Stdout,
                                             _outputs.empty() ? nullptr : _outputs.back().file);
            auto error = std::shared_ptr<OutputFile> {};
            if (plan.error.has_value() && plan.error == plan.output)
                error = _outputs.back().file;
            else if (plan.error.has_value())
            {
                error = std::make_shared<OutputFile>();
                _outputs.push_back({ .path = *plan.error, .file = error });
            }
            _streams.error = _output.stream(dap::OutputCategory::Stderr, std::move(error));
            return {};
        }

        /// Refuses a launch that would write over what it reads, or over the guest's output.
        [[nodiscard]] std::expected<void, Failure> checkOutputs(LaunchPlan const& plan) const
        {
            for (auto const& output: plan.writtenFiles)
                for (auto const& input: plan.readFiles)
                    if (auto checked = checkOutput(_context, input, output, OutputContent::Text); !checked)
                        return checked;
            // The guest's two streams may share a file, as both append to it. The log replaces it at the end.
            if (auto const& log = plan.command.option(VerbOption::WasiCallLog); log.has_value())
                for (auto const& output: { plan.output, plan.error })
                    if (output.has_value() && _context.files.isSameFile(*output, *log))
                        return fail(Refusal::CommandLine,
                                    std::format("{}: error: `wasiCallLog` names the file of the program's "
                                                "output, which it would overwrite",
                                                *log));
            return {};
        }

        /// Opens the files for the guest's output, the last that can fail of a launch. All are opened before
        /// the first is emptied.
        [[nodiscard]] std::expected<void, Failure> openOutputs()
        {
            for (auto const old: { OldContents::Kept, OldContents::Emptied })
                for (auto const& each: _outputs)
                {
                    auto opened =
                        _loop->blockOn(openOutputFile(&_context.environment.fileSystem, each.path, old));
                    if (!opened)
                        return fail(Refusal::Unwritable, std::format("error: {}", opened.error()));
                    each.file->descriptor = *std::move(opened);
                }
            return {};
        }

        /// Gives @p modules the debug sections of the files the launch names.
        /// @return What the sections lie in.
        [[nodiscard]] std::expected<SymbolFiles, Failure> symbolsFor(LaunchPlan const& plan,
                                                                     std::vector<dap::ModuleEntry>& modules)
        {
            auto files = SymbolFiles {};
            for (auto const& path: plan.symbolFiles)
            {
                auto const bytes = inputOf(
                    _loop->blockOn(_context.files.read(path, MaxSymbolFileBytes)), path, MaxSymbolFileBytes);
                if (!bytes)
                    return std::unexpected { bytes.error() };
                auto file = binary::decodeModule(*bytes, featuresOf(FeatureChoice::All));
                if (!file)
                    return fail(Refusal::ModuleMalformed,
                                std::format("{}: error: {}", path, binary::specMessage(file.error())));
                files.push_back(std::move(file->customs));
                if (!giveSections(path, files.back(), modules))
                    tell(std::format(
                        "{}: not used: no module of the program says that its debug information is "
                        "in a file of this name\n",
                        path));
            }
            return files;
        }

        /// Gives a file's debug sections to the modules that name it.
        /// @param path The file. @param customs Its custom sections. @param modules The program's.
        /// @return Whether one did.
        [[nodiscard]] static bool giveSections(std::string_view path,
                                               std::span<binary::CustomSection const> customs,
                                               std::vector<dap::ModuleEntry>& modules)
        {
            auto sections = dwarf::Sections {};
            for (auto const& custom: customs)
                if (auto const id = dwarf::sectionOf(custom.name); id.has_value())
                    sections[*id] = custom.bytes;
            auto isTaken = false;
            for (auto& module: modules)
                if (auto const named = symbolFileOf(module.module);
                    named.has_value() && fileNameOf(*named) == fileNameOf(path))
                {
                    module.externalSections = sections;
                    isTaken = true;
                }
            return isTaken;
        }

        /// Tells the person something of the launch that does not end it.
        void tell(std::string_view text)
        {
            static_cast<void>(_sink->write(dap::OutputCategory::Console, std::as_bytes(std::span { text })));
        }

        /// A file for the guest's output.
        struct NamedOutput
        {
            std::string path;                 ///< Its path.
            std::shared_ptr<OutputFile> file; ///< Where it is opened into.
        };

        VerbContext _context;
        core::net::EventLoop* _loop;
        dap::IOutputSink* _sink; ///< The client's console.
        DebugSetup _setup {};
        GuestOutput _output;
        core::net::StandardStreams _streams {};
        std::vector<NamedOutput> _outputs {}; ///< Those the launch names, each once.
    };
} // namespace

std::expected<dap::Loaded, dap::LaunchError> DebugLauncher::load(json::Value const& arguments,
                                                                 debug::Debugger& debugger,
                                                                 dap::IOutputSink& output)
{
    auto plan = launchPlanFrom(arguments, _context.environment.processEnvironment);
    if (!plan)
        return std::unexpected { dap::LaunchError { .message = std::move(plan).error() } };
    if (_log != nullptr)
        if (auto begun = _log->begin(plan->readFiles, plan->writtenFiles); !begun)
            return std::unexpected { dap::LaunchError { .message = std::move(begun).error().message } };
    return Loading { _context, *plan, debugger, output }
        .load(*std::move(plan))
        .transform_error(
            [](Failure const& failure) { return dap::LaunchError { .message = failure.message }; });
}

} // namespace isoline::cli
