// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>
#include <core/async/Task.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/RunFailures.hpp>
#include <isoline/cli/ValueText.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/text/TextLimits.hpp>

namespace isoline::cli
{

namespace
{
    /// The core module a run's input holds: a binary as read, or text compiled to one.
    /// @param bytes What was read.
    /// @param context The limits.
    /// @param input The input's path.
    /// @return The module's binary; or the text's error, or ComponentInput.
    std::expected<std::vector<std::byte>, Failure> moduleOf(std::vector<std::byte> bytes,
                                                            VerbContext const& context,
                                                            std::string_view input)
    {
        if (!isBinary(bytes))
        {
            auto compiled =
                compiledText(std::string_view { reinterpret_cast<char const*>(bytes.data()), bytes.size() },
                             context,
                             input);
            if (!compiled)
                return std::unexpected { std::move(compiled).error() };
            bytes = std::move(*compiled);
        }
        if (formatOf(bytes).kind == BinaryKind::Component)
            return fail(Refusal::ComponentInput,
                        std::format("{}: error: components run with WASI 0.3 (not yet)", input));
        return bytes;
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
        auto const& first = module->imports.front();
        return fail(
            Refusal::ImportsUnprovided,
            std::format("{}: error: core modules run without host imports; import `{}.{}` is not provided",
                        input,
                        binary::importModuleOf(*module, first),
                        first.name));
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

    /// The function a run calls, and its arguments.
    struct Invocation
    {
        std::string_view name;             ///< The export's name.
        api::FuncType const* type;         ///< Its type, inside the module.
        std::vector<api::Value> arguments; ///< Its arguments, one per parameter.
    };

    /// The export `--invoke` names (`_start` by default), with the trailing arguments read as its
    /// parameters.
    /// @param module The module.
    /// @param arguments The verb's arguments.
    /// @param context The limits.
    /// @return The invocation; or NotInvocable for an export that is no function, a count of arguments
    ///         that is not its parameters', or an argument that is no value of its parameter's type.
    std::expected<Invocation, Failure> invocationOf(api::Module const& module,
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
        auto invocation = Invocation { .name = found->name, .type = type, .arguments = {} };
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

    /// Instantiates @p module in a store fitted to this thread and calls the export the arguments name,
    /// printing its results.
    /// @param engine The engine that loaded @p module.
    /// @param module The module.
    /// @param arguments The verb's arguments.
    /// @param context Where the results go.
    /// @return Nothing; or the failure: NotInvocable, EngineRefused, Trapped.
    std::expected<void, Failure> invoke(api::Engine const& engine,
                                        api::Module const& module,
                                        VerbArguments const& arguments,
                                        VerbContext const& context)
    {
        auto const& input = arguments.input;
        auto const invocation = invocationOf(module, arguments, context);
        if (!invocation)
            return std::unexpected { invocation.error() };
        // This thread, the loop's, calls the guest: prepared before the store is, released after the last
        // call (the token is destroyed last, here).
        auto const thread = engine.prepareThread();
        if (!thread)
            // uncovered-begin(prepare-thread)
            return fail(
                Refusal::EngineRefused,
                std::format("{}: error: the engine cannot run here: this thread cannot be prepared", input));
        // uncovered-end(prepare-thread)
        // The engine's own allocator: the heap's, or in guard mode the memories reserved with the layout its
        // code relies on, which the heap's cannot give.
        auto const allocator = engine.defaultMemoryAllocator();
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto const store = api::Store::create(engine, *allocator, options);
        if (!store)
            return std::unexpected { storeFailure(store.error(), input) }; // uncovered(store-create)
        auto const instance = (*store)->instantiate(module, api::Imports {});
        if (!instance)
            return std::unexpected { instantiateFailure(instance.error(), input) };
        auto const function = instance->function(invocation->name);
        auto results = std::vector<api::Value>(invocation->type->results.size());
        if (auto const called = instance->call(*function, invocation->arguments, results); !called)
            return std::unexpected { callFailure(called.error(), input) };
        for (auto const& result: results)
            context.output << formatResult(result) << '\n';
        // A full disk or a closed pipe fails the run, as it fails compile's output.
        if (!context.output.flush())
            return fail(Refusal::Unwritable,
                        std::format("{}: error: cannot write its results to standard output", input));
        return {};
    }

    /// The most bytes a run reads of @p input: a `.wasm` is a binary, held to the engine's module limit; any
    /// other may be text, held to the larger of the two, and a binary read so is held to the module limit
    /// once it is read (run()).
    /// @param input The input's path.
    /// @param limits The limits.
    /// @return The bytes.
    std::size_t readLimitOf(std::string_view input, text::TextLimits const& limits)
    {
        if (input.ends_with(".wasm"))
            return limits.maxModuleBytes;
        return std::max(limits.maxSourceBytes, limits.maxModuleBytes);
    }

    /// Runs @p arguments' input.
    /// @param context The files, the streams, the CPU probe, the features and the limits.
    /// @param arguments The input, the engine, the export and its arguments.
    /// @return Nothing, or the failure.
    Work run(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto const maxBytes = readLimitOf(input, context.limits);
        auto read = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!read)
            co_return std::unexpected { std::move(read).error() };
        auto const bytes = moduleOf(std::move(*read), context, input);
        if (!bytes)
            co_return std::unexpected { bytes.error() };
        auto const choice =
            engineConfigFrom(arguments, context.features, context.limits, context.environment);
        if (!choice)
            co_return std::unexpected { choice.error() };
        auto const& config = choice->config;
        // The engine's limit, before anything decodes it: a binary read as possible text may be larger.
        if (bytes->size() > config.load.maxModuleBytes)
            co_return std::unexpected { loadFailure(
                api::ModuleTooLarge { .bytes = bytes->size(), .limit = config.load.maxModuleBytes }, input) };
        if (auto refused = refuseImports(*bytes, config, input); !refused)
            co_return std::unexpected { std::move(refused).error() };
        auto const engine = api::Engine { config };
        auto const module = engine.load(*bytes);
        if (!module)
            co_return std::unexpected { loadFailure(module.error(), input) };
        co_return invoke(engine, *module, arguments, context);
    }
} // namespace

core::async::Task<ExitCode> runVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    co_return reported(context, co_await guarded(run(context, std::move(arguments)), std::move(subject)));
}

} // namespace isoline::cli
