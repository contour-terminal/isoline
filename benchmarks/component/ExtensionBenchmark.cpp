// SPDX-License-Identifier: Apache-2.0
//
// The extension benchmark's three call paths (plan P11 Task 23). Each builds what its host needs, then
// drive() makes the same calls through it: the calls before the request's phase once each, the phase's as
// often as the request says. Every host answers through one HostServices, so what differs between the paths
// is how the host side of each call lifts and lowers, never what it does.

#include "ExtensionBenchmark.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "GuestRun.hpp"
#include "HandWrittenCodec.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ExtensionWorld.hpp>
#include <isoline/component/api/testing/StatuslineWorld.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>

namespace isoline::benchmarks::component
{

namespace
{
    /// What @p engine is built with: for the compiled engine, this host's CPU features and the proposals its
    /// compiler compiles (configuredForEngine()); the interpreters' defaults otherwise.
    [[nodiscard]] isoline::api::EngineConfig engineConfigOf(isoline::api::ExecutionEngine engine)
    {
        return isoline::benchmarks::configuredForEngine(isoline::api::EngineConfig { .engine = engine },
                                                        isoline::api::HostCpuFeatureProbe {}.features());
    }

    namespace componentApi = ::isoline::component::api;
    namespace world = ::isoline::component::api::testing;
    namespace values = ::isoline::component::canonical;

    using componentApi::ComponentCallError;
    using componentApi::ComponentFunction;
    using componentApi::ComponentInstance;
    using componentApi::HostComponentContext;
    using componentApi::Linker;
    using typed::Borrow;
    using typed::Case;
    using typed::Own;

    // ---- The host every path shares
    // ----------------------------------------------------------------------------

    /// What `run-command("status")` prints.
    constexpr std::string_view StatusOutput = "clean";

    /// The configuration every load is given: Contour's, without a `mode`, so the guest behaves.
    [[nodiscard]] std::vector<world::Assignment> configuration()
    {
        return { world::Assignment { "theme", "dark" } };
    }

    /// The event every update is given.
    [[nodiscard]] world::Event titleEvent()
    {
        return world::Event { std::in_place_index<0>,
                              Case<"title", std::string> { std::string { UpdateTitle } } };
    }

    /// What the host does for each host function, whichever path called it: it answers as Contour's
    /// IHostServices does, and records each call in the run's result.
    class HostServices
    {
      public:
        explicit HostServices(ExtensionRunResult& seen):
            _seen { &seen },
            _state {
                .title = "shell",
                .cwd = "/home/christian",
                .foregroundProcess = "bash",
                .inputMode = world::InputMode::Normal,
                .tabs = { world::Tab { .title = "one", .isActive = false },
                          world::Tab { .title = "two", .isActive = true } },
                .userVars = { world::Assignment { "host", "box" }, world::Assignment { "git", "main" } },
                .progress = world::Progress { .state = world::ProgressState::Normal, .percent = 40 },
                .isFocused = true,
                .size = world::Size { .cols = RenderColumns, .rows = RenderRows },
                .unixTimeMs = 1'795'000'000'000,
                .utcOffsetMinutes = 60,
                .font = world::FontMetrics { .sizePt = 12.5F, .cellWidthPx = 9, .cellHeightPx = 18 },
            }
        {
        }

        /// `host.state`.
        [[nodiscard]] world::StateSnapshot const& state() const noexcept { return _state; }

        /// `host.run-command`: `status` prints StatusOutput; every other command is undeclared.
        [[nodiscard]] std::expected<world::CommandOutput, world::CommandError> runCommand(
            std::string name, std::vector<world::Assignment> const& /*args*/)
        {
            auto const isStatus = name == "status";
            _seen->commands.push_back(std::move(name));
            if (!isStatus)
                return std::unexpected { world::CommandError::NotDeclared };
            return world::CommandOutput { .exitCode = 0,
                                          .standardOutput = { StatusOutput.begin(), StatusOutput.end() },
                                          .standardError = {} };
        }

        /// `host.log`.
        void log(world::LogLevel level, std::string_view message)
        {
            _seen->logs.push_back(std::format("{} {}", std::to_underlying(level), message));
        }

        /// `host.request-frame`.
        void requestFrame(uint32_t afterMs) { _seen->frames.push_back(afterMs); }

      private:
        ExtensionRunResult* _seen;
        world::StateSnapshot _state;
    };

    /// How many calls of @p phase a run of @p request makes: one of each phase before the request's, the
    /// request's iterations of its own, none after it.
    [[nodiscard]] uint32_t callsOf(Phase phase, ExtensionRunRequest const& request) noexcept
    {
        if (phase < request.phase)
            return 1;
        if (phase == request.phase)
            return request.iterations;
        return 0;
    }

    /// Runs the request's calls through @p calls, which offers load(), update() and render(), each answering
    /// nothing or why it failed: each phase before the request's once, the request's as often as it says.
    /// What the calls answer, and every count, goes to @p result, which the host's services record into as
    /// well.
    template <typename Calls>
    [[nodiscard]] std::expected<void, ExtensionRunFailure> drive(ExtensionRunRequest const& request,
                                                                 ExtensionRunResult& result,
                                                                 Calls& calls)
    {
        for (auto const& row: Phases)
        {
            for ([[maybe_unused]] auto const index: std::views::iota(0U, callsOf(row.phase, request)))
            {
                auto called = std::expected<void, std::string> {};
                switch (row.phase)
                {
                    case Phase::Load: called = calls.load(result); break;
                    case Phase::Update: called = calls.update(result); break;
                    case Phase::Render: called = calls.render(result); break;
                }
                if (!called)
                    return std::unexpected { ExtensionRunFailure {
                        .error = ExtensionRunError::CallFailed,
                        .detail = std::format("{}: {}", row.name, called.error()) } };
                ++result.calls;
            }
        }
        return {};
    }

    /// A failure of @p error with @p detail.
    [[nodiscard]] std::unexpected<ExtensionRunFailure> failure(ExtensionRunError error, std::string detail)
    {
        return std::unexpected { ExtensionRunFailure { .error = error, .detail = std::move(detail) } };
    }

    /// A host failure of the embedder's: what a host body that cannot answer ends the call with.
    [[nodiscard]] isoline::api::HostFailure embedderFailure() noexcept
    {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = 1,
                                           .mismatch = std::nullopt };
    }

    // ---- The component paths
    // --------------------------------------------------------------------------------------

    /// The path of @p name in @p interface of the extension world.
    [[nodiscard]] std::string pathOf(std::string_view interface, std::string_view name)
    {
        return std::format("isoline-test:extension/{}@0.1.0#{}", interface, name);
    }

    /// The resource types the typed bindings of the world name.
    using WorldResources = typed::ResourceTypes<world::Surface>;

    /// Defines @p body at @p name of @p interface as a host function of @p Signature, labelled @p labels; @p
    /// body is either a typed body or, for the dynamic path, an IHostComponentFunction.
    template <typename Signature, typename Body>
    [[nodiscard]] std::expected<void, std::string> define(Linker& linker,
                                                          WorldResources const& resources,
                                                          std::string_view interface,
                                                          std::string_view name,
                                                          std::span<std::string_view const> labels,
                                                          Body body)
    {
        auto spec = typed::functionType<Signature>(linker, resources, labels);
        if (!spec)
            return std::unexpected { spec.error().message() };
        if constexpr (std::is_convertible_v<Body, std::shared_ptr<componentApi::IHostComponentFunction>>)
            return linker.defineFunction(pathOf(interface, name), *spec, std::move(body))
                .transform_error([](auto const& error) { return error.message(); });
        else
            return linker
                .defineFunction(
                    pathOf(interface, name), *spec, typed::makeTypedHostFunction<Signature>(std::move(body)))
                .transform_error([](auto const& error) { return error.message(); });
    }

    /// The parameter labels of the world's host functions.
    constexpr auto AfterMsLabels = std::to_array<std::string_view>({ "after-ms" });
    constexpr auto LogLabels = std::to_array<std::string_view>({ "level", "message" });
    constexpr auto RunCommandLabels = std::to_array<std::string_view>({ "name", "args" });
    constexpr auto SelfLabels = std::to_array<std::string_view>({ "self" });
    constexpr auto WriteLabels = std::to_array<std::string_view>({ "self", "bytes" });
    constexpr auto PresentLabels = std::to_array<std::string_view>({ "surface" });
    constexpr auto FilterLabels = std::to_array<std::string_view>({ "filter" });

    /// Defines what the world imports and no call of the benchmark reaches (the surface and
    /// control.list-panes): bodies that fail, which no run calls.
    [[nodiscard]] std::expected<void, std::string> defineUnreached(Linker& linker,
                                                                   WorldResources const& resources)
    {
        using Refusal = std::expected<void, isoline::api::HostFailure>;
        return linker.defineResource(pathOf("host", "surface"), resources.get<world::Surface>())
            .transform_error([](auto const& error) { return error.message(); })
            .and_then([&] {
                return define<void(Borrow<world::Surface>, std::vector<uint8_t>)>(
                    linker,
                    resources,
                    "host",
                    "[method]surface.write",
                    WriteLabels,
                    [](Borrow<world::Surface>, std::vector<uint8_t> const&) noexcept -> Refusal {
                        return std::unexpected { embedderFailure() };
                    });
            })
            .and_then([&] {
                return define<world::Size(Borrow<world::Surface>)>(
                    linker,
                    resources,
                    "host",
                    "[method]surface.size",
                    SelfLabels,
                    [](Borrow<world::Surface>) noexcept
                        -> std::expected<world::Size, isoline::api::HostFailure> {
                        return std::unexpected { embedderFailure() };
                    });
            })
            .and_then([&] {
                return define<Own<world::Surface>()>(
                    linker,
                    resources,
                    "host",
                    "open-surface",
                    {},
                    []() noexcept -> std::expected<Own<world::Surface>, isoline::api::HostFailure> {
                        return std::unexpected { embedderFailure() };
                    });
            })
            .and_then([&] {
                return define<void(Own<world::Surface>)>(linker,
                                                         resources,
                                                         "host",
                                                         "present",
                                                         PresentLabels,
                                                         [](Own<world::Surface>) noexcept -> Refusal {
                                                             return std::unexpected { embedderFailure() };
                                                         });
            })
            .and_then([&] {
                return define<world::PaneList(std::optional<std::string>)>(
                    linker,
                    resources,
                    "control",
                    "list-panes",
                    FilterLabels,
                    [](std::optional<std::string> const&) noexcept
                        -> std::expected<world::PaneList, isoline::api::HostFailure> {
                        return std::unexpected { embedderFailure() };
                    });
            });
    }

    /// What every component path builds: the engine, the component, a linker and a store, and once
    /// instantiated, the instance. Neither copied nor moved: the linker's host bodies refer to the services.
    class ComponentRun
    {
      public:
        ComponentRun(ExtensionRunRequest const& request, ExtensionRunResult& seen):
            engine { engineConfigOf(request.engine) },
            linker { componentApi::ComponentConfig {} },
            services { seen },
            resources { componentApi::HostResourceType { "surface", nullptr } },
            _store { engine, _allocator, componentApi::ComponentConfig {} }
        {
        }

        ComponentRun(ComponentRun const&) = delete;
        ComponentRun(ComponentRun&&) = delete;
        ComponentRun& operator=(ComponentRun const&) = delete;
        ComponentRun& operator=(ComponentRun&&) = delete;
        ~ComponentRun() = default;

        /// Loads @p bytes and instantiates them with the linker.
        /// @return The instance; or the step that failed.
        [[nodiscard]] std::expected<ComponentInstance, ExtensionRunFailure> instantiate(
            std::span<std::byte const> bytes)
        {
            auto loader = componentApi::EngineCoreModuleLoader { engine };
            auto validator = componentApi::EngineCoreModuleValidator { engine };
            auto loaded = componentApi::Component::load(
                engine, bytes, componentApi::ComponentConfig {}, loader, validator);
            if (!loaded)
                return failure(ExtensionRunError::LoadFailed, "the component did not load");
            auto instance = _store.instantiate(*loaded, linker);
            if (!instance)
                return failure(ExtensionRunError::InstantiateFailed, "the component did not instantiate");
            return std::move(*instance);
        }

        isoline::api::Engine engine; ///< What runs it.
        Linker linker;               ///< The host's definitions.
        HostServices services;       ///< What the host functions answer.
        WorldResources resources;    ///< The world's host resource types.

      private:
        isoline::api::HeapMemoryAllocator _allocator {};
        componentApi::ComponentStore _store;
    };

    /// The message of a failed component call.
    [[nodiscard]] std::string messageOf(ComponentCallError const& error)
    {
        return error.message();
    }

    // ---- (a) the dynamic path
    // ---------------------------------------------------------------------------------

    /// A host function on canonical::Values, of a noexcept callable `(Values const& args, ValueBuilder&
    /// results)
    /// -> std::expected<void, HostFailure>`.
    template <typename F>
    class DynamicHostFunction final: public componentApi::IHostComponentFunction
    {
      public:
        explicit DynamicHostFunction(F function): _function { std::move(function) } {}

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> call(
            HostComponentContext& /*context*/,
            values::Values const& args,
            values::ValueBuilder& results) noexcept override
        {
            return _function(args, results);
        }

      private:
        F _function;
    };

    /// The dynamic host function of @p function.
    template <typename F>
    [[nodiscard]] std::shared_ptr<componentApi::IHostComponentFunction> dynamicHostFunction(F function)
    {
        return std::make_shared<DynamicHostFunction<F>>(std::move(function));
    }

    /// A string value's UTF-8, or a host failure: the host's strings are UTF-8, so a lifted one always is.
    [[nodiscard]] std::expected<std::string, isoline::api::HostFailure> utf8Of(values::ValueView const& value)
    {
        return value.string().utf8().transform_error([](auto const&) { return embedderFailure(); });
    }

    /// Builds @p text as a string value.
    void buildString(values::ValueBuilder& builder, std::string_view text)
    {
        builder.string(text);
    }

    /// Builds @p bytes as a list<u8> value.
    void buildBytes(values::ValueBuilder& builder, std::span<uint8_t const> bytes)
    {
        builder.begin(static_cast<uint32_t>(bytes.size()));
        auto const elements = builder.packedElements();
        if (!elements.empty())
            std::memcpy(elements.data(), bytes.data(), bytes.size());
        builder.end();
    }

    /// Builds the state snapshot @p state, field by field in the record's order.
    void buildState(values::ValueBuilder& builder, world::StateSnapshot const& state)
    {
        builder.begin(12);
        buildString(builder, state.title);
        buildString(builder, state.cwd);
        buildString(builder, state.foregroundProcess);
        builder.scalar(std::to_underlying(state.inputMode));
        builder.begin(static_cast<uint32_t>(state.tabs.size()));
        for (auto const& tab: state.tabs)
        {
            builder.begin(2);
            buildString(builder, tab.title);
            builder.scalar(tab.isActive ? 1 : 0);
            builder.end();
        }
        builder.end();
        builder.begin(static_cast<uint32_t>(state.userVars.size()));
        for (auto const& [name, value]: state.userVars)
        {
            builder.begin(2);
            buildString(builder, name);
            buildString(builder, value);
            builder.end();
        }
        builder.end();
        builder.begin(2)
            .scalar(std::to_underlying(state.progress.state))
            .scalar(state.progress.percent)
            .end();
        builder.scalar(state.isFocused ? 1 : 0);
        builder.begin(2).scalar(state.size.cols).scalar(state.size.rows).end();
        builder.scalar(state.unixTimeMs);
        builder.scalar(static_cast<uint32_t>(state.utcOffsetMinutes));
        builder.begin(3)
            .scalar(std::bit_cast<uint32_t>(state.font.sizePt))
            .scalar(state.font.cellWidthPx)
            .scalar(state.font.cellHeightPx)
            .end();
        builder.end();
    }

    /// The world's load-time host functions on canonical::Values.
    [[nodiscard]] std::expected<void, std::string> defineDynamicHost(ComponentRun& run)
    {
        auto& services = run.services;
        using Outcome = std::expected<void, isoline::api::HostFailure>;
        return define<void(uint32_t)>(
                   run.linker,
                   run.resources,
                   "host",
                   "request-frame",
                   AfterMsLabels,
                   dynamicHostFunction(
                       [&services](values::Values const& args, values::ValueBuilder&) noexcept -> Outcome {
                           services.requestFrame(args.root(0).scalar<uint32_t>());
                           return {};
                       }))
            .and_then([&] {
                return define<void(world::LogLevel, std::string)>(
                    run.linker,
                    run.resources,
                    "host",
                    "log",
                    LogLabels,
                    dynamicHostFunction(
                        [&services](values::Values const& args, values::ValueBuilder&) noexcept -> Outcome {
                            return utf8Of(args.root(1)).transform([&](std::string const& message) {
                                services.log(static_cast<world::LogLevel>(args.root(0).caseIndex()), message);
                            });
                        }));
            })
            .and_then([&] {
                return define<world::StateSnapshot()>(
                    run.linker,
                    run.resources,
                    "host",
                    "state",
                    {},
                    dynamicHostFunction([&services](values::Values const&,
                                                    values::ValueBuilder& results) noexcept -> Outcome {
                        buildState(results, services.state());
                        return {};
                    }));
            })
            .and_then([&] {
                using CommandResult = std::expected<world::CommandOutput, world::CommandError>;
                return define<CommandResult(std::string, std::vector<world::Assignment>)>(
                    run.linker,
                    run.resources,
                    "host",
                    "run-command",
                    RunCommandLabels,
                    dynamicHostFunction([&services](values::Values const& args,
                                                    values::ValueBuilder& results) noexcept -> Outcome {
                        auto name = utf8Of(args.root(0));
                        if (!name)
                            return std::unexpected { name.error() };
                        auto assignments = std::vector<world::Assignment> {};
                        for (auto const entry: args.root(1).children())
                        {
                            auto key = utf8Of(entry.child(0));
                            auto value = utf8Of(entry.child(1));
                            if (!key || !value)
                                return std::unexpected { embedderFailure() };
                            assignments.emplace_back(std::move(*key), std::move(*value));
                        }
                        auto const answer = services.runCommand(std::move(*name), assignments);
                        if (!answer)
                        {
                            results.begin(1).scalar(std::to_underlying(answer.error())).end();
                            return {};
                        }
                        results.begin(0).begin(3).scalar(static_cast<uint32_t>(answer->exitCode));
                        buildBytes(results, answer->standardOutput);
                        buildBytes(results, answer->standardError);
                        results.end().end();
                        return {};
                    }));
            });
    }

    /// The exports, called on canonical::Values.
    class DynamicCalls
    {
      public:
        DynamicCalls(ComponentInstance instance,
                     ComponentFunction load,
                     ComponentFunction update,
                     ComponentFunction render) noexcept:
            _instance { std::move(instance) },
            _load { std::move(load) },
            _update { std::move(update) },
            _render { std::move(render) }
        {
        }

        [[nodiscard]] std::expected<void, std::string> load(ExtensionRunResult& result)
        {
            auto builder = _instance.argumentsFor(_load);
            if (!builder)
                return std::unexpected { messageOf(builder.error()) };
            auto const config = configuration();
            builder->begin(static_cast<uint32_t>(config.size()));
            for (auto const& [name, value]: config)
            {
                builder->begin(2);
                buildString(*builder, name);
                buildString(*builder, value);
                builder->end();
            }
            builder->end();
            return call(_load, *builder).transform([&](values::Values const& answer) {
                result.eventKinds = answer.root(0).flagBits();
            });
        }

        [[nodiscard]] std::expected<void, std::string> update(ExtensionRunResult& result)
        {
            auto builder = _instance.argumentsFor(_update);
            if (!builder)
                return std::unexpected { messageOf(builder.error()) };
            builder->begin(0);
            buildString(*builder, UpdateTitle);
            builder->end();
            return call(_update, *builder).transform([&](values::Values const& answer) {
                result.renderRequest = answer.root(0).caseIndex();
            });
        }

        [[nodiscard]] std::expected<void, std::string> render(ExtensionRunResult& result)
        {
            auto builder = _instance.argumentsFor(_render);
            if (!builder)
                return std::unexpected { messageOf(builder.error()) };
            builder->scalar(RenderColumns).scalar(RenderRows);
            return call(_render, *builder).transform([&](values::Values const& answer) {
                auto const bytes = answer.root(0).packedElementBytes();
                result.rendered.resize(bytes.size());
                if (!bytes.empty())
                    std::memcpy(result.rendered.data(), bytes.data(), bytes.size());
            });
        }

      private:
        ComponentInstance _instance;
        ComponentFunction _load;
        ComponentFunction _update;
        ComponentFunction _render;

        /// Finishes @p builder's arguments and calls @p function with them.
        [[nodiscard]] std::expected<values::Values, std::string> call(ComponentFunction const& function,
                                                                      values::ValueBuilder& builder)
        {
            auto arguments = builder.finish();
            if (!arguments)
                return std::unexpected { arguments.error().message() };
            return _instance.call(function, *arguments).transform_error(&messageOf);
        }
    };

    /// The export @p name of @p instance.
    [[nodiscard]] std::expected<ComponentFunction, ExtensionRunFailure> exportOf(
        ComponentInstance const& instance, std::string_view name)
    {
        auto found = instance.function(name);
        if (!found || !*found)
            return failure(ExtensionRunError::ExportMissing, std::format("no export {}", name));
        return std::move(**found);
    }

    /// Runs @p request on the dynamic path.
    [[nodiscard]] std::expected<ExtensionRunResult, ExtensionRunFailure> runDynamic(
        ExtensionRunRequest const& request)
    {
        auto result = ExtensionRunResult {};
        auto run = ComponentRun { request, result };
        if (auto defined =
                defineUnreached(run.linker, run.resources).and_then([&] { return defineDynamicHost(run); });
            !defined)
            return failure(ExtensionRunError::InstantiateFailed, defined.error());
        auto instance = run.instantiate(request.component);
        if (!instance)
            return std::unexpected { instance.error() };
        auto load = exportOf(*instance, "load");
        auto update = exportOf(*instance, "update");
        auto render = exportOf(*instance, "render");
        if (!load || !update || !render)
            return failure(ExtensionRunError::ExportMissing, "the world's exports are missing");
        auto calls =
            DynamicCalls { std::move(*instance), std::move(*load), std::move(*update), std::move(*render) };
        return drive(request, result, calls).transform([&] { return std::move(result); });
    }

    // ---- (b) the typed path
    // -----------------------------------------------------------------------------------

    /// The world's load-time host functions as typed bodies.
    [[nodiscard]] std::expected<void, std::string> defineTypedHost(ComponentRun& run)
    {
        auto& services = run.services;
        using CommandResult = std::expected<world::CommandOutput, world::CommandError>;
        return define<void(uint32_t)>(
                   run.linker,
                   run.resources,
                   "host",
                   "request-frame",
                   AfterMsLabels,
                   [&services](uint32_t afterMs) noexcept { services.requestFrame(afterMs); })
            .and_then([&] {
                return define<void(world::LogLevel, std::string)>(
                    run.linker,
                    run.resources,
                    "host",
                    "log",
                    LogLabels,
                    [&services](world::LogLevel level, std::string const& message) noexcept {
                        services.log(level, message);
                    });
            })
            .and_then([&] {
                return define<world::StateSnapshot()>(
                    run.linker, run.resources, "host", "state", {}, [&services]() noexcept {
                        return services.state();
                    });
            })
            .and_then([&] {
                return define<CommandResult(std::string, std::vector<world::Assignment>)>(
                    run.linker,
                    run.resources,
                    "host",
                    "run-command",
                    RunCommandLabels,
                    [&services](std::string name, std::vector<world::Assignment> const& args) noexcept
                        -> CommandResult { return services.runCommand(std::move(name), args); });
            });
    }

    /// The exports, called through the typed bindings.
    class TypedCalls
    {
      public:
        using Load = typed::TypedFunction<world::EventKinds(std::vector<world::Assignment>)>;
        using Update = typed::TypedFunction<world::RenderRequest(world::Event)>;
        using Render = typed::TypedFunction<std::vector<uint8_t>(uint32_t, uint32_t)>;

        TypedCalls(Load load, Update update, Render render) noexcept:
            _load { std::move(load) }, _update { std::move(update) }, _render { std::move(render) }
        {
        }

        [[nodiscard]] std::expected<void, std::string> load(ExtensionRunResult& result)
        {
            return _load(configuration())
                .transform([&](world::EventKinds kinds) { result.eventKinds = kinds.bits; })
                .transform_error(&messageOf);
        }

        [[nodiscard]] std::expected<void, std::string> update(ExtensionRunResult& result)
        {
            return _update(titleEvent())
                .transform(
                    [&](world::RenderRequest request) { result.renderRequest = std::to_underlying(request); })
                .transform_error(&messageOf);
        }

        [[nodiscard]] std::expected<void, std::string> render(ExtensionRunResult& result)
        {
            return _render(RenderColumns, RenderRows)
                .transform([&](std::vector<uint8_t> bytes) { result.rendered = std::move(bytes); })
                .transform_error(&messageOf);
        }

      private:
        Load _load;
        Update _update;
        Render _render;
    };

    /// Runs @p request on the typed path.
    [[nodiscard]] std::expected<ExtensionRunResult, ExtensionRunFailure> runTyped(
        ExtensionRunRequest const& request)
    {
        auto result = ExtensionRunResult {};
        auto run = ComponentRun { request, result };
        if (auto defined =
                defineUnreached(run.linker, run.resources).and_then([&] { return defineTypedHost(run); });
            !defined)
            return failure(ExtensionRunError::InstantiateFailed, defined.error());
        auto instance = run.instantiate(request.component);
        if (!instance)
            return std::unexpected { instance.error() };
        auto load = TypedCalls::Load::bind(*instance, "load");
        auto update = TypedCalls::Update::bind(*instance, "update");
        auto render = TypedCalls::Render::bind(*instance, "render");
        if (!load || !update || !render)
            return failure(ExtensionRunError::ExportMissing,
                           "the world's exports are missing or of other types");
        auto calls = TypedCalls { std::move(*load), std::move(*update), std::move(*render) };
        return drive(request, result, calls).transform([&] { return std::move(result); });
    }

    // ---- (c) the hand-written path
    // ----------------------------------------------------------------------------

    /// Contour's ExtensionLimits: the most bytes one render may return, and one host call may lift.
    constexpr auto MaxRenderBytes = std::size_t { 1 } << 20;
    constexpr auto MaxHostCallBytes = uint64_t { 64 } * 1024;

    /// What the hand-written host needs of the module: Contour's CompiledExtension export shapes, the
    /// required ones.
    constexpr auto RequiredExports =
        std::to_array<std::string_view>({ "memory", "cabi_realloc", "load", "update", "render" });

    /// Whether a host call is running: host calls do not nest (Contour's Instance::HostCallState).
    enum class HostCallState : uint8_t
    {
        Idle,       ///< None runs.
        InProgress, ///< One runs.
    };

    /// The guest's memory as Contour's Instance::GuestMemory reaches it, from the host's side of an export
    /// call: bounds-checked by the store, copied out once, allocated through cabi_realloc, the lift budget
    /// per call.
    class ExportCallMemory final: public IGuestMemory
    {
      public:
        ExportCallMemory(isoline::api::Instance const& instance,
                         isoline::api::Memory memory,
                         isoline::api::Function realloc) noexcept:
            _instance { &instance }, _memory { std::move(memory) }, _realloc { std::move(realloc) }
        {
        }

        /// Gives the next lift the full budget of one call.
        void resetLiftBudget() noexcept { _liftBudget = MaxHostCallBytes; }

        /// The guest's cabi_realloc, for the host calls that allocate through their context.
        [[nodiscard]] isoline::api::FuncAddr reallocAddress() const noexcept { return _realloc.address(); }

        [[nodiscard]] Result<void> read(Address address, std::span<std::byte> into) override
        {
            // An if, not transform() on the temporary: GCC 16 -O3 reads its closure as uninitialized.
            auto const bytes = writable(address, static_cast<uint32_t>(into.size()));
            if (!bytes)
                return std::unexpected(bytes.error());
            if (!bytes->empty())
                std::memcpy(into.data(), bytes->data(), bytes->size());
            return {};
        }

        [[nodiscard]] Result<std::span<std::byte>> writable(Address address, uint32_t size) override
        {
            return _instance->memoryRange(_memory, address, size).transform_error([](auto const&) {
                return CodecError::Trapped;
            });
        }

        [[nodiscard]] Result<Address> allocate(uint32_t size, uint32_t alignment) override
        {
            auto const args = std::array<isoline::api::Value, 4> { isoline::api::I32 { 0 },
                                                                   isoline::api::I32 { 0 },
                                                                   isoline::api::I32 { alignment },
                                                                   isoline::api::I32 { size } };
            auto results = std::array<isoline::api::Value, 1> {};
            if (!_instance->call(_realloc, args, results))
                return std::unexpected(CodecError::Trapped);
            // The guest's allocator is the guest's: what it answers is checked like any other address.
            auto const address = std::get<isoline::api::I32>(results[0]).bits;
            if (alignment == 0 || address % alignment != 0)
                return std::unexpected(CodecError::Trapped);
            return writable(address, size).transform([&](std::span<std::byte>) { return address; });
        }

        [[nodiscard]] Result<void> chargeLift(uint64_t bytes) override
        {
            if (bytes > _liftBudget)
                return std::unexpected(CodecError::Trapped);
            _liftBudget -= bytes;
            return {};
        }

      private:
        isoline::api::Instance const* _instance;
        isoline::api::Memory _memory;
        isoline::api::Function _realloc;
        uint64_t _liftBudget = MaxHostCallBytes;
    };

    /// The guest's memory from inside a host call: the caller's memory, re-fetched after every cabi_realloc,
    /// which the host call invokes through its context.
    class HostCallMemory final: public IGuestMemory
    {
      public:
        HostCallMemory(isoline::api::HostContext& context, isoline::api::FuncAddr realloc) noexcept:
            _context { &context }, _realloc { realloc }
        {
        }

        [[nodiscard]] Result<void> read(Address address, std::span<std::byte> into) override
        {
            // An if, not transform() on the temporary: GCC 16 -O3 reads its closure as uninitialized.
            auto const bytes = writable(address, static_cast<uint32_t>(into.size()));
            if (!bytes)
                return std::unexpected(bytes.error());
            if (!bytes->empty())
                std::memcpy(into.data(), bytes->data(), bytes->size());
            return {};
        }

        [[nodiscard]] Result<std::span<std::byte>> writable(Address address, uint32_t size) override
        {
            auto const memory = _context->callerMemory(0);
            if (!memory || uint64_t { address } + size > memory->size())
                return std::unexpected(CodecError::Trapped);
            return memory->subspan(address, size);
        }

        [[nodiscard]] Result<Address> allocate(uint32_t size, uint32_t alignment) override
        {
            auto const args = std::array<isoline::api::Value, 4> { isoline::api::I32 { 0 },
                                                                   isoline::api::I32 { 0 },
                                                                   isoline::api::I32 { alignment },
                                                                   isoline::api::I32 { size } };
            auto results = std::array<isoline::api::Value, 1> {};
            if (!_context->invoke(_realloc, args, results))
                return std::unexpected(CodecError::Trapped);
            auto const address = std::get<isoline::api::I32>(results[0]).bits;
            if (alignment == 0 || address % alignment != 0)
                return std::unexpected(CodecError::Trapped);
            return writable(address, size).transform([&](std::span<std::byte>) { return address; });
        }

        [[nodiscard]] Result<void> chargeLift(uint64_t bytes) override
        {
            if (bytes > _liftBudget)
                return std::unexpected(CodecError::Trapped);
            _liftBudget -= bytes;
            return {};
        }

      private:
        isoline::api::HostContext* _context;
        isoline::api::FuncAddr _realloc;
        uint64_t _liftBudget = MaxHostCallBytes;
    };

    /// What a host function receives: the services and the guest's memory.
    using HostHandler = Result<void> (*)(HostServices& services,
                                         IGuestMemory& memory,
                                         std::span<uint32_t const> arguments);

    /// Contour's Instance::HostCalls, over the world's types.
    struct HostCalls
    {
        /// `request-frame: func(after-ms: u32)`.
        static Result<void> requestFrame(HostServices& services,
                                         IGuestMemory& /*memory*/,
                                         std::span<uint32_t const> arguments)
        {
            services.requestFrame(arguments[0]);
            return {};
        }

        /// `log: func(level: log-level, message: string)`.
        static Result<void> log(HostServices& services,
                                IGuestMemory& memory,
                                std::span<uint32_t const> arguments)
        {
            auto reader = FlatReader(arguments);
            auto const lifted = Codec<world::LogLevel>::liftFlat(memory, reader);
            if (!lifted)
                return std::unexpected(lifted.error());
            auto const message = Codec<std::string>::liftFlat(memory, reader);
            if (!message)
                return std::unexpected(message.error());
            services.log(*lifted, *message);
            return {};
        }

        /// `state: func() -> state-snapshot`, whose result the guest receives at the address it passes.
        static Result<void> state(HostServices& services,
                                  IGuestMemory& memory,
                                  std::span<uint32_t const> arguments)
        {
            return Codec<world::StateSnapshot>::store(memory, arguments[0], services.state());
        }

        /// `run-command: func(name: string, args: list<tuple<string, string>>) -> result<command-output,
        /// command-error>`, whose result the guest receives at the address it passes last.
        static Result<void> runCommand(HostServices& services,
                                       IGuestMemory& memory,
                                       std::span<uint32_t const> arguments)
        {
            auto reader = FlatReader(arguments.first(4));
            auto const resultAddress = arguments[4];
            auto name = Codec<std::string>::liftFlat(memory, reader);
            if (!name)
                return std::unexpected(name.error());
            auto const args = Codec<std::vector<world::Assignment>>::liftFlat(memory, reader);
            if (!args)
                return std::unexpected(args.error());
            using CommandResult = std::expected<world::CommandOutput, world::CommandError>;
            return Codec<CommandResult>::store(
                memory, resultAddress, services.runCommand(std::move(*name), *args));
        }

        /// What the world imports and no call of the benchmark reaches: it traps.
        static Result<void> unreached(HostServices& /*services*/,
                                      IGuestMemory& /*memory*/,
                                      std::span<uint32_t const> /*arguments*/)
        {
            return std::unexpected(CodecError::Trapped);
        }
    };

    /// One row of HostImports: an import of the core module and what runs it.
    struct HostImport
    {
        std::string_view module; ///< Its module.
        std::string_view name;   ///< Its name.
        HostHandler handler;     ///< What runs it.
    };

    /// The core imports of the world, as wit-component names them: the table every hand-written host is
    /// created with (Contour's StatuslineHostFunctions).
    constexpr auto HostImports = std::to_array<HostImport>({
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "request-frame",
          .handler = &HostCalls::requestFrame },
        { .module = "isoline-test:extension/host@0.1.0", .name = "log", .handler = &HostCalls::log },
        { .module = "isoline-test:extension/host@0.1.0", .name = "state", .handler = &HostCalls::state },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "run-command",
          .handler = &HostCalls::runCommand },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "[resource-drop]surface",
          .handler = &HostCalls::unreached },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "[method]surface.write",
          .handler = &HostCalls::unreached },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "[method]surface.size",
          .handler = &HostCalls::unreached },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "open-surface",
          .handler = &HostCalls::unreached },
        { .module = "isoline-test:extension/host@0.1.0",
          .name = "present",
          .handler = &HostCalls::unreached },
        { .module = "isoline-test:extension/control@0.1.0",
          .name = "list-panes",
          .handler = &HostCalls::unreached },
    });

    /// The name of @p error, as a failed call reports it.
    [[nodiscard]] std::string_view nameOf(CodecError error) noexcept
    {
        switch (error)
        {
            case CodecError::Trapped: return "trapped";
            case CodecError::OutOfMemory: return "out of memory";
            case CodecError::OutputTooLarge: return "output too large";
        }
        return "trapped";
    }

    /// The module's export @p name, as the kind @p Kind.
    template <typename Kind>
    [[nodiscard]] std::optional<Kind> exportedAs(isoline::api::Instance const& instance,
                                                 std::string_view name)
    {
        if constexpr (std::is_same_v<Kind, isoline::api::Memory>)
            return instance.memory(name);
        else
            return instance.function(name);
    }

    /// The hand-written host of one core instance: Contour's Instance, its exports, memory and host calls.
    class HandWrittenCalls
    {
      public:
        HandWrittenCalls(isoline::api::Instance instance,
                         isoline::api::Memory memory,
                         isoline::api::Function realloc,
                         std::array<isoline::api::Function, 3> exports,
                         std::optional<isoline::api::Function> postRender) noexcept:
            _instance { std::move(instance) },
            _memory { _instance, std::move(memory), std::move(realloc) },
            _exports { std::move(exports) },
            _postRender { std::move(postRender) }
        {
        }

        HandWrittenCalls(HandWrittenCalls const&) = delete;
        HandWrittenCalls(HandWrittenCalls&&) = delete;
        HandWrittenCalls& operator=(HandWrittenCalls const&) = delete;
        HandWrittenCalls& operator=(HandWrittenCalls&&) = delete;
        ~HandWrittenCalls() = default;

        /// Contour's Instance::load.
        [[nodiscard]] std::expected<void, std::string> load(ExtensionRunResult& result)
        {
            _memory.resetLiftBudget();
            auto argv = FlatValues {};
            if (auto lowered =
                    Codec<std::vector<world::Assignment>>::lowerFlat(_memory, configuration(), argv);
                !lowered)
                return std::unexpected { std::string { nameOf(lowered.error()) } };
            auto answer = callExport(_exports[0], argv);
            if (!answer)
                return std::unexpected { answer.error() };
            auto const flat = std::array { *answer };
            auto reader = FlatReader(flat);
            auto const kinds = Codec<world::EventKinds>::liftFlat(_memory, reader);
            if (!kinds)
                return std::unexpected { std::string { nameOf(kinds.error()) } };
            result.eventKinds = kinds->bits;
            return {};
        }

        /// Contour's Instance::update.
        [[nodiscard]] std::expected<void, std::string> update(ExtensionRunResult& result)
        {
            _memory.resetLiftBudget();
            auto argv = FlatValues {};
            if (auto lowered = Codec<world::Event>::lowerFlat(_memory, titleEvent(), argv); !lowered)
                return std::unexpected { std::string { nameOf(lowered.error()) } };
            auto answer = callExport(_exports[1], argv);
            if (!answer)
                return std::unexpected { answer.error() };
            auto const flat = std::array { *answer };
            auto reader = FlatReader(flat);
            auto const request = Codec<world::RenderRequest>::liftFlat(_memory, reader);
            if (!request)
                return std::unexpected { std::string { nameOf(request.error()) } };
            result.renderRequest = std::to_underlying(*request);
            return {};
        }

        /// Contour's Instance::render.
        [[nodiscard]] std::expected<void, std::string> render(ExtensionRunResult& result)
        {
            _memory.resetLiftBudget();
            auto const argv = std::array { RenderColumns, RenderRows };
            auto const resultAddress = callExport(_exports[2], argv);
            if (!resultAddress)
                return std::unexpected { resultAddress.error() };
            auto bytes = loadByteString(_memory, *resultAddress, MaxRenderBytes);
            if (!bytes)
                return std::unexpected { std::string { nameOf(bytes.error()) } };
            if (_postRender)
                if (auto posted = callExport(*_postRender, std::array { *resultAddress }); !posted)
                    return std::unexpected { posted.error() };
            result.rendered.assign(bytes->begin(), bytes->end());
            return {};
        }

        /// Runs the host import @p row for a guest's call: Contour's Instance::callHost.
        [[nodiscard]] std::expected<void, isoline::runtime::Abrupt> callHost(
            HostImport const& row,
            HostServices& services,
            isoline::api::HostContext& context,
            std::span<isoline::api::Value const> args) noexcept
        {
            // Host calls do not nest: the only way into one from inside another is the guest's cabi_realloc,
            // which would then run host code against a half-stored result.
            if (_hostCall == HostCallState::InProgress)
                return std::unexpected { isoline::runtime::Abrupt { embedderFailure() } };
            auto arguments = std::array<uint32_t, 5> {};
            if (args.size() > arguments.size())
                return std::unexpected { isoline::runtime::Abrupt { embedderFailure() } };
            for (auto const index: std::views::iota(std::size_t { 0 }, args.size()))
                arguments.at(index) = std::get<isoline::api::I32>(args[index]).bits;
            _hostCall = HostCallState::InProgress;
            auto result = Result<void> {};
            try
            {
                auto memory = HostCallMemory { context, _memory.reallocAddress() };
                result = row.handler(services, memory, std::span { arguments }.first(args.size()));
            }
            catch (...)
            {
                result = std::unexpected(CodecError::Trapped);
            }
            _hostCall = HostCallState::Idle;
            if (!result)
                return std::unexpected { isoline::runtime::Abrupt { embedderFailure() } };
            return {};
        }

      private:
        isoline::api::Instance _instance;
        ExportCallMemory _memory;
        std::array<isoline::api::Function, 3> _exports; ///< load, update, render.
        std::optional<isoline::api::Function> _postRender;
        HostCallState _hostCall = HostCallState::Idle;

        /// Calls @p function with the flat i32 arguments @p argv: Contour's Instance::callExport.
        /// @return Its one result, or 0 for none; or why the call failed.
        [[nodiscard]] std::expected<uint32_t, std::string> callExport(isoline::api::Function const& function,
                                                                      std::span<uint32_t const> argv)
        {
            auto args = std::vector<isoline::api::Value> {};
            args.reserve(argv.size());
            for (auto const value: argv)
                args.emplace_back(isoline::api::I32 { value });
            auto results = std::array<isoline::api::Value, 1> {};
            auto const resultCount = function.type().results.size();
            if (!_instance.call(function, args, std::span { results }.first(resultCount)))
                return std::unexpected { std::string { "the guest trapped" } };
            return resultCount == 0 ? 0U : std::get<isoline::api::I32>(results[0]).bits;
        }
    };

    /// Runs @p request on the hand-written path.
    [[nodiscard]] std::expected<ExtensionRunResult, ExtensionRunFailure> runHandWritten(
        ExtensionRunRequest const& request)
    {
        auto result = ExtensionRunResult {};
        auto services = HostServices { result };
        auto const engine = isoline::api::Engine { engineConfigOf(request.engine) };
        auto loader = componentApi::EngineCoreModuleLoader { engine };
        auto validator = componentApi::EngineCoreModuleValidator { engine };
        auto component = componentApi::Component::load(
            engine, request.component, componentApi::ComponentConfig {}, loader, validator);
        if (!component)
            return failure(ExtensionRunError::LoadFailed, "the component did not load");
        // The main core module: the one exporting everything Contour's host requires of an extension.
        auto const modules = component->coreModules();
        auto const main = std::ranges::find_if(modules, [](isoline::api::Module const& module) {
            return std::ranges::all_of(RequiredExports, [&](std::string_view name) {
                return std::ranges::any_of(module.exports(),
                                           [&](auto const& entry) { return entry.name == name; });
            });
        });
        if (main == modules.end())
            return failure(ExtensionRunError::ExportMissing, "no core module exports what the host requires");

        auto allocator = isoline::api::HeapMemoryAllocator {};
        auto store = isoline::api::Store { engine, allocator };
        // Set once the instance exists; the host functions run only from calls made after.
        auto host = std::unique_ptr<HandWrittenCalls> {};
        auto imports = isoline::api::Imports {};
        for (auto const& import: main->imports())
        {
            auto const* const type = std::get_if<isoline::api::FuncType const*>(&import.type);
            auto const row = std::ranges::find_if(HostImports, [&](HostImport const& entry) {
                return entry.module == import.module && entry.name == import.name;
            });
            if (type == nullptr || row == HostImports.end())
                return failure(ExtensionRunError::InstantiateFailed,
                               std::format("no row of the host defines {} {}", import.module, import.name));
            imports.define(std::string { import.module },
                           std::string { import.name },
                           **type,
                           isoline::api::makeHostFunction(
                               [&host, &services, row](isoline::api::HostContext& context,
                                                       std::span<isoline::api::Value const> args,
                                                       std::span<isoline::api::Value>) noexcept
                                   -> std::expected<void, isoline::runtime::Abrupt> {
                                   return host->callHost(*row, services, context, args);
                               }));
        }
        auto instance = store.instantiate(*main, imports);
        if (!instance)
            return failure(ExtensionRunError::InstantiateFailed, "the core module did not instantiate");
        auto const memory = instance->memory("memory");
        auto const realloc = instance->function("cabi_realloc");
        auto const load = instance->function("load");
        auto const update = instance->function("update");
        auto const render = instance->function("render");
        if (!memory || !realloc || !load || !update || !render)
            return failure(ExtensionRunError::ExportMissing,
                           "the core module's exports are not of their kinds");
        host = std::make_unique<HandWrittenCalls>(*instance,
                                                  *memory,
                                                  *realloc,
                                                  std::array { *load, *update, *render },
                                                  instance->function("cabi_post_render"));
        return drive(request, result, *host).transform([&] { return std::move(result); });
    }

    /// One row of PathRuns: a path and what runs a request on it.
    struct PathRun
    {
        CallPath path; ///< The path.
        std::expected<ExtensionRunResult, ExtensionRunFailure> (*run)(
            ExtensionRunRequest const&); ///< What runs it.
    };

    /// What runs each path.
    constexpr auto PathRuns = std::to_array<PathRun>({
        { .path = CallPath::Dynamic, .run = &runDynamic },
        { .path = CallPath::Typed, .run = &runTyped },
        { .path = CallPath::HandWritten, .run = &runHandWritten },
    });

    /// Mixes @p bytes into the FNV-1a hash @p hash.
    [[nodiscard]] constexpr uint64_t mixed(uint64_t hash, std::span<std::byte const> bytes) noexcept
    {
        for (auto const byte: bytes)
            hash = (hash ^ std::to_integer<uint64_t>(byte)) * 0x100'0000'01b3U;
        return hash;
    }

    /// Mixes the bytes of @p value, an integer, into @p hash.
    template <typename T>
    [[nodiscard]] uint64_t mixedValue(uint64_t hash, T value) noexcept
    {
        return mixed(hash, std::as_bytes(std::span { &value, 1 }));
    }

} // namespace

std::expected<ExtensionRunResult, ExtensionRunFailure> runExtension(ExtensionRunRequest const& request)
{
    auto const row = std::ranges::find(PathRuns, request.path, &PathRun::path);
    return row->run(request);
}

uint64_t checksumOf(ExtensionRunResult const& result) noexcept
{
    auto hash = uint64_t { 0xcbf2'9ce4'8422'2325U };
    hash = mixedValue(hash, result.eventKinds);
    hash = mixedValue(hash, result.renderRequest);
    hash = mixed(hash, std::as_bytes(std::span { result.rendered }));
    for (auto const& entries: { std::cref(result.logs), std::cref(result.commands) })
        for (auto const& entry: entries.get())
            hash = mixedValue(mixed(hash, std::as_bytes(std::span { entry })), entry.size());
    for (auto const frame: result.frames)
        hash = mixedValue(hash, frame);
    return mixedValue(hash, result.calls);
}

} // namespace isoline::benchmarks::component
