// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ModuleRun.hpp>

#include <core/Utils.hpp>
#include <core/async/Task.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/GuestDrive.hpp>
#include <isoline/cli/Reactor.hpp>
#include <isoline/cli/RunFailures.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/ValueText.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::cli
{

namespace
{
    /// The refusal of a module that imports @p name of @p moduleName: `run` provides no host imports.
    /// @param moduleName The module the import names.
    /// @param name The imported entity's name.
    /// @param input The input's path.
    /// @return ImportsUnprovided, naming the import.
    std::unexpected<Failure> importsUnprovided(std::string_view moduleName,
                                               std::string_view name,
                                               std::string_view input)
    {
        return fail(
            Refusal::ImportsUnprovided,
            std::format("{}: error: core modules run without host imports; import `{}.{}` is not provided",
                        input,
                        moduleName,
                        name));
    }

    /// Refuses a module that imports anything, having only decoded it, so that no engine compiles what
    /// cannot run: `run` provides no host imports.
    /// @param bytes The module's binary, within the engine's LoadLimits::maxModuleBytes.
    /// @param config The engine's: the proposals and the decoding limits it decodes with.
    /// @param input The input's path.
    /// @return Nothing, also for a module that does not decode, whose load reports why; or
    ///         ImportsUnprovided, naming its first import.
    std::expected<void, Failure> refuseImports(std::span<std::byte const> bytes,
                                               api::EngineConfig const& config,
                                               std::string_view input)
    {
        auto const module = binary::decodeModule(bytes, config.features, config.load.decode);
        if (!module || module->imports.empty())
            return {};
        return importsUnprovided(
            binary::importModuleOf(*module, module->imports.front()), module->imports.front().name, input);
    }

    /// The exported functions of @p module, for a diagnostic.
    /// @param module The module.
    /// @return Their names, comma-separated; `none` when it exports no function.
    std::string exportedFunctions(api::Module const& module)
    {
        auto names = std::string {};
        for (auto const& description: module.exports())
            if (std::holds_alternative<api::FuncType const*>(description.type))
                names += std::format("{}{}", names.empty() ? "" : ", ", description.name);
        return names.empty() ? std::string { "none" } : names;
    }

    /// The export `--invoke` names (`_start` by default), with the trailing arguments read as its
    /// parameters.
    /// @param module The module.
    /// @param arguments The verb's arguments.
    /// @param context The limits.
    /// @return The invocation; or NotInvocable for an export that is no function, a count of arguments
    ///         that is not its parameters', or an argument that is no value of its parameter's type.
    std::expected<ModuleInvocation, Failure> invocationOf(api::Module const& module,
                                                          VerbArguments const& arguments,
                                                          VerbContext const& context)
    {
        auto const& input = arguments.input;
        auto const name = arguments.value(VerbOption::Invoke);
        auto const exports = module.exports();
        auto const found = std::ranges::find_if(exports, [name](api::ExportDescription const& description) {
            return description.name == name && std::holds_alternative<api::FuncType const*>(description.type);
        });
        if (found == exports.end())
            return fail(Refusal::NotInvocable,
                        std::format("{}: error: no exported function {}; it exports these functions: {}",
                                    input,
                                    name,
                                    exportedFunctions(module)));
        auto const* type = std::get<api::FuncType const*>(found->type);
        if (type->params.size() != arguments.trailing.size())
            return fail(Refusal::NotInvocable,
                        std::format("{}: error: {} takes {} arguments, {} given",
                                    input,
                                    name,
                                    type->params.size(),
                                    arguments.trailing.size()));
        auto invocation = ModuleInvocation { .name = found->name, .type = type, .arguments = {} };
        for (auto const& [index, text]: core::views::enumerate(arguments.trailing))
        {
            auto value = parseArgument(text, type->params[static_cast<std::size_t>(index)], context.limits);
            if (!value)
                return fail(
                    Refusal::NotInvocable,
                    std::format("{}: error: argument {} of {}: {}", input, index + 1, name, value.error()));
            invocation.arguments.push_back(*value);
        }
        return invocation;
    }

    /// A module ready to be driven, once its call was checked.
    std::expected<PreparedModule, Failure> preparedModule(VerbContext const& context,
                                                          VerbArguments const& arguments,
                                                          api::Engine const& engine,
                                                          api::Module const& module,
                                                          debug::Debugger* debugger = nullptr)
    {
        return invocationOf(module, arguments, context).transform([&](ModuleInvocation invocation) {
            return PreparedModule {
                context, arguments.input, engine, module, std::move(invocation), debugger
            };
        });
    }

    /// @param options How the cache is opened.
    /// @param context The limits of objects the run reads and seals.
    /// @return @p options, its entries held to the object limits of @p context, so that what the run seals,
    ///         it reads back.
    ToolCacheOptions withObjectLimits(ToolCacheOptions options, VerbContext const& context)
    {
        options.object = context.objects;
        return options;
    }

    /// Reports a cache that could not be used, which never fails the run: its code runs uncached.
    /// @param context Where the diagnostics go.
    /// @param input The input's path.
    /// @param text What is wrong.
    void warnUncached(VerbContext const& context, std::string_view input, std::string_view text)
    {
        context.diagnostics << std::format("{}: warning: {}\n", input, text);
    }

    /// The module of a run, or why it cannot run.
    using LoadedModule = std::expected<api::Module, Failure>;

    /// @param loaded What an engine's load made.
    /// @param input The input's path.
    /// @return The module, or the load's failure as the tool words it.
    LoadedModule moduleOrFailure(std::expected<api::Module, api::LoadError> loaded, std::string_view input)
    {
        if (!loaded)
            return std::unexpected { loadFailure(loaded.error(), input) };
        return std::move(*loaded);
    }

    /// Loads a core module through the per-user cache (D12): a verified entry of the module and the engine's
    /// identity is loaded without compiling; otherwise the module is compiled, sealed, stored and loaded from
    /// the sealed object, so that one path loads every module (D11). A cache that cannot be opened, or an
    /// entry that cannot be stored, costs one warning, never the run.
    /// @param context The environment and the streams; borrowed.
    /// @param input The input's path; borrowed.
    /// @param options How the cache is opened.
    /// @param engine The engine of @p choice, the compiled one; borrowed.
    /// @param bytes The core module's binary; borrowed.
    /// @return The module, or the failure.
    core::async::Task<LoadedModule> loadThroughCache(VerbContext const* context,
                                                     std::string const* input,
                                                     ToolCacheOptions options,
                                                     api::Engine const* engine,
                                                     std::span<std::byte const> bytes)
    {
        auto opened = co_await openToolCache(context->environment, std::move(options));
        if (!opened)
        {
            warnUncached(
                *context, *input, std::format("running without the cache: {}", opened.error().detail));
            co_return moduleOrFailure(engine->load(bytes), *input);
        }
        auto& cache = *opened->cache;
        auto const identity = engine->identity();
        auto const source = cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) };
        auto found = co_await cache.lookup(cache.keyFor(source, identity));
        if (auto const* const hit = std::get_if<cache::VerifiedObject>(&found))
            // An entry the engine refuses (a bug: the key binds build, identity and module) is a miss, not
            // the end of every later run: the module is compiled below and the entry replaced.
            if (auto loaded = engine->loadPrecompiled(*hit, {}); loaded)
                co_return std::move(*loaded);
        auto precompiled = engine->precompileWithProof(bytes);
        if (!precompiled)
            co_return std::unexpected { loadFailure(precompiled.error(), *input) };
        auto contents = cache::ObjectContents { .source = source,
                                                .identity = identity,
                                                .moduleBytes = bytes,
                                                .payload = std::move(precompiled->payload) };
        if (!cache.canSeal(contents))
        // uncovered-begin(oversize-object)
        {
            // A payload past every reader's limit (256 MiB by default) is no object: this run compiles it
            // again, for itself alone. The double compile of that rare case is isoline#59.
            co_return moduleOrFailure(engine->load(bytes), *input);
        }
        // uncovered-end(oversize-object)
        auto sealed = cache.seal(std::move(contents));
        // Loaded before it is stored, and only an entry the engine accepted is kept: an environmental refusal
        // would otherwise be stored, refused and rewritten by every later run. The module owns its decoded
        // copy, so the object is then handed to the cache by move, without a copy of its bytes. The
        // precompile's proof spares the load a second decode and validation of the module it validated
        // (isoline#58).
        auto loaded = moduleOrFailure(engine->loadPrecompiled(sealed, precompiled->proof, {}), *input);
        if (!loaded)
            co_return loaded; // uncovered(load-refused-after-compile)
        auto const stored = co_await cache.store(std::move(sealed));
        // A contended entry is another program's hold on a file that is there already: not a failure of this
        // run's cache, so no warning.
        if (!stored && stored.error().code != cache::StorageErrorCode::Contended)
            warnUncached(*context, *input, std::format("not cached: {}", stored.error().describe()));
        co_return loaded;
    }

    /// @param failure Why an object cannot be run.
    /// @return @p failure, its message saying what to do: compile the object again.
    Failure recompileAdvised(Failure failure)
    {
        failure.message += "; recompile it from the .wasm";
        return failure;
    }

    /// The failure of an object that does not verify.
    /// @param error Why not.
    /// @param input The input's path.
    /// @return A refusal of the input, saying to recompile for another key.
    Failure objectFailure(cache::ObjectError error, std::string_view input)
    {
        if (error == cache::ObjectError::ForeignKey)
            return Failure { .refusal = Refusal::EngineRefused,
                             .message = std::format(
                                 "{}: error: made with another key: recompile it from the .wasm", input) };
        return Failure {
            .refusal = Refusal::ModuleMalformed,
            .message =
                std::format("{}: error: damaged or not an isoline object; recompile it from the .wasm", input)
        };
    }

    /// The host as checkIdentityRunnableHere() judges an identity against it.
    /// @param environment Its probes.
    /// @return The architecture, the ABI, the CPU's features, the page size and the compiled proposals.
    api::HostFacts hostFactsOf(ToolEnvironment const& environment)
    {
        return api::HostFacts {
            .host = compiler::machine::TargetDescription { .architecture = HostArchitecture.value_or(
                                                               api::InterpretedTarget.architecture),
                                                           .abi = HostOperatingSystemAbi,
                                                           .features = environment.cpuProbe.features() },
            .pageSize = environment.pageSizeProbe.pageSize(),
            .compiledFeatures = compiler::compiledFeatures(),
        };
    }
} // namespace

PreparedModule::PreparedModule(VerbContext const& context,
                               std::string input,
                               api::Engine engine,
                               api::Module const& module,
                               ModuleInvocation invocation,
                               debug::Debugger* debugger):
    _context { context },
    _input { std::move(input) },
    _engine { std::move(engine) },
    _module { module },
    _invocation { std::move(invocation) },
    _debugger { debugger }
{
}

namespace
{
    /// What a call that failed ended the guest as. Nothing but the hook's owner interrupts its store.
    /// @param error How it failed.
    /// @param input The module's path, for diagnostics.
    [[nodiscard]] GuestOutcome failedCall(api::CallError const& error, std::string_view input)
    {
        if (error.failure() == api::CallFailure::Interrupted)
            return GuestEnd { .kind = GuestEndKind::Stopped };
        return std::unexpected { callFailure(error, input) };
    }

    /// The same of an instantiation, which runs the start function.
    [[nodiscard]] GuestOutcome failedInstantiation(api::InstantiateError const& error, std::string_view input)
    {
        if (auto const* const call = std::get_if<api::CallError>(&error))
            return failedCall(*call, input);
        return std::unexpected { instantiateFailure(error, input) };
    }
} // namespace

GuestOutcome PreparedModule::drive(ITurnHook* turns) const
{
    // This thread, the loop's, calls the guest: prepared before the store is, released after the last
    // call (the token is destroyed last, here).
    auto const thread = _engine.prepareThread();
    if (!thread)
        return fail(
            Refusal::EngineRefused,
            std::format("{}: error: the engine cannot run here: this thread cannot be prepared", _input));
    // The engine's own allocator: the heap's, or in guard mode the memories reserved with the layout its
    // code relies on, which the heap's cannot give.
    auto const allocator = _engine.defaultMemoryAllocator();
    auto options = api::StoreOptions {};
    options.stackFit = api::StackFit::FitToThisThread;
    options.debugger = _debugger;
    auto const store = api::Store::create(_engine, *allocator, options);
    if (!store)
        return std::unexpected { storeFailure(store.error(), _input) }; // uncovered(store-create)
    auto const notice = StoreNotice { turns, GuestStore { .interrupter = (*store)->interrupter() } };
    // Its start function is guest code.
    if (askBetweenTurns(turns) == Turn::End)
        return GuestEnd { .kind = GuestEndKind::Stopped };
    auto const instance = (*store)->instantiate(_module, api::Imports {});
    if (!instance)
        return failedInstantiation(instance.error(), _input);
    if (askBetweenTurns(turns) == Turn::End)
        return GuestEnd { .kind = GuestEndKind::Stopped };
    // A reactor is initialized once, before the export it is run for.
    if (initializesBefore(_module, _invocation.name))
    {
        auto const initialize = instance->function(ReactorInitializer);
        if (auto const called = instance->call(*initialize, {}, {}); !called)
            return failedCall(called.error(), _input);
        if (askBetweenTurns(turns) == Turn::End)
            return GuestEnd { .kind = GuestEndKind::Stopped };
    }
    auto const function = instance->function(_invocation.name);
    auto results = std::vector<api::Value>(_invocation.type->results.size());
    if (auto const called = instance->call(*function, _invocation.arguments, results); !called)
        return failedCall(called.error(), _input);
    for (auto const& result: results)
        _context.output << formatResult(result) << '\n';
    // A full disk or a closed pipe fails the run, as it fails compile's output.
    if (!_context.output.flush())
        return fail(Refusal::Unwritable,
                    std::format("{}: error: cannot write its results to standard output", _input));
    return GuestEnd {};
}

core::async::Task<std::expected<PreparedModule, Failure>> prepareModule(
    VerbContext context,
    VerbArguments arguments,
    std::optional<ToolCacheOptions> cacheOptions,
    std::vector<std::byte> bytes,
    DebugSetup const* debugged)
{
    auto const& input = arguments.input;
    auto choice = engineConfigFrom(arguments, context.features, context.limits, context.environment);
    if (!choice)
        co_return std::unexpected { choice.error() };
    applyDebugSetup(debugged, choice->config);
    auto const& config = choice->config;
    // The engine's limit, before anything decodes it: a binary read as possible text may be larger.
    if (bytes.size() > config.load.maxModuleBytes)
        co_return std::unexpected { loadFailure(
            api::ModuleTooLarge { .bytes = bytes.size(), .limit = config.load.maxModuleBytes }, input) };
    if (auto refused = refuseImports(bytes, config, input); !refused)
        co_return std::unexpected { std::move(refused).error() };
    auto const engine = api::Engine { config };
    // Only the compiled engine has code worth keeping, only a run that did not turn the cache off touches
    // it, and a host that cannot run compiled code is refused by the load, before any key or cache
    // exists.
    auto const useCache = config.engine == api::ExecutionEngine::Compiled && cacheOptions.has_value()
                          && api::checkCompiledHere(config).has_value();
    auto const loaded = useCache
                            ? co_await loadThroughCache(
                                  &context, &input, withObjectLimits(*cacheOptions, context), &engine, bytes)
                            : moduleOrFailure(engine.load(bytes), input);
    if (!loaded)
        co_return std::unexpected { loaded.error() };
    co_return preparedModule(
        context, arguments, engine, *loaded, debugged == nullptr ? nullptr : debugged->debugger);
}

core::async::Task<std::expected<PreparedModule, Failure>> prepareObject(VerbContext context,
                                                                        VerbArguments arguments,
                                                                        std::vector<std::byte> bytes)
{
    auto const& input = arguments.input;
    auto const key = co_await openToolKey(context.environment);
    if (!key)
        co_return std::unexpected { keyUnavailable(key.error(), input) };
    auto const verified = cache::verifyObject(*key, std::move(bytes), context.objects);
    if (!verified)
        co_return std::unexpected { objectFailure(verified.error(), input) };
    auto const& identity = verified->view().identity;
    // Before an engine is constructed: an identity this host cannot honour is a refusal, where the
    // engine's constructor would stop the process.
    if (auto const runnable = api::checkIdentityRunnableHere(identity, hostFactsOf(context.environment));
        !runnable)
        co_return std::unexpected { recompileAdvised(
            loadFailure(api::LoadError { runnable.error() }, input)) };
    auto const choice =
        engineConfigFrom(identity, context.features, arguments, context.limits, context.environment);
    if (!choice)
        co_return std::unexpected { choice.error() };
    auto const engine = api::Engine { choice->config };
    auto const module = moduleOrFailure(engine.loadPrecompiled(*verified, {}), input);
    if (!module)
        co_return std::unexpected { recompileAdvised(module.error()) };
    // The same refusal as a binary's, though the module is decoded already: an object may hold what no
    // run can provide, since `aot` seals any module.
    if (auto const imports = module->imports(); !imports.empty())
        co_return importsUnprovided(imports.front().module, imports.front().name, input);
    co_return preparedModule(context, arguments, engine, *module);
}

} // namespace isoline::cli
