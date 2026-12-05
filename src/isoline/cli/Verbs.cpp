// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/Verbs.hpp>

#include <core/Overloaded.hpp>
#include <core/async/Task.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <expected>
#include <format>
#include <new>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/VerbsTables.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/text/ComponentWriter.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/text/ModuleWriter.hpp>
#include <isoline/text/TextError.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::cli
{

namespace
{
    /// The output a verb's arguments name.
    /// @param arguments The arguments of a verb whose output is OutputRule::Required, which IsolineApp
    ///        checked; std::bad_optional_access, reported as an internal error, where it was not.
    /// @return The output's path.
    std::string const& outputOf(VerbArguments const& arguments)
    {
        return arguments.option(VerbOption::Output).value();
    }

    /// Writes a verb's output.
    /// @param context Where to write it.
    /// @param output Its path.
    /// @param bytes What to write.
    /// @return Nothing, or Unwritable.
    std::expected<void, Failure> writeOutput(VerbContext const& context,
                                             std::string_view output,
                                             std::span<std::byte const> bytes)
    {
        return context.files.write(output, bytes).transform_error([output](FileError const& error) {
            return Failure { .refusal = Refusal::Unwritable,
                             .message = std::format("{}: error: cannot write: {}", output, error.reason) };
        });
    }

} // namespace

Failure loadFailure(api::LoadError const& error, std::string_view input)
{
    return std::visit(
        core::Overloaded {
            [input](api::ModuleTooLarge const& tooLarge) {
                // compileText refuses a module past TextLimits::maxModuleBytes, the engine's limit
                // too, before the engine sees it.
                return Failure { .refusal = Refusal::InputTooLarge,
                                 .message = std::format("{}: error: its module of {} bytes is larger "
                                                        "than the limit of {} bytes",
                                                        input,
                                                        tooLarge.bytes,
                                                        tooLarge.limit) };
            },
            [input](api::HostMemoryExhausted const&) {
                return Failure { .refusal = Refusal::OutOfMemory,
                                 .message = std::format("{}: error: out of memory", input) };
            },
            [input](api::CompileLimitExceeded const& tooLarge) {
                // compile and disassemble load with the reference engine, which lowers nothing; run's
                // interpreter and compiled engine refuse this way, past LoadLimits::maxCompileBytes.
                auto const& limit = api::compileLimitRow(tooLarge.kind);
                auto const where = tooLarge.codeIndex == api::ModuleLevel
                                       ? std::string { "the module-level records" }
                                       : std::format("function {}", tooLarge.codeIndex);
                return Failure { .refusal = Refusal::InputTooLarge,
                                 .message =
                                     std::format("{}: error: lowering {} needs {} {}, past the {} of {} {}",
                                                 input,
                                                 where,
                                                 tooLarge.requested,
                                                 limit.unit,
                                                 limit.name,
                                                 tooLarge.limit,
                                                 limit.unit) };
            },
            [input](api::CompileRefused const& refused) {
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: the compiler refused it: {}",
                                                        input,
                                                        compiler::describe(refused.error)) };
            },
            [input](api::EngineUnavailable const& unavailable) {
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format("{}: error: the engine cannot run here: {}",
                                                        input,
                                                        api::engineUnavailableRow(unavailable.reason).text) };
            },
            [input](api::PrecompiledRefused const& refused) {
                return Failure { .refusal = Refusal::EngineRefused,
                                 .message = std::format(
                                     "{}: error: {}", input, api::describe(api::LoadError { refused })) };
            },
            [input](binary::DecodeError const& decode) {
                return Failure { .refusal = Refusal::ModuleMalformed,
                                 .message =
                                     std::format("{}: error: {}", input, binary::specMessage(decode)) };
            },
            [input](validate::ValidationError const& invalid) {
                auto const message = validate::specMessage(invalid);
                auto const where = [&]() -> std::string {
                    if (invalid.function == validate::NoFunction)
                        return {};
                    if (invalid.instruction == validate::NoInstruction)
                        return std::format("function {}: ", invalid.function);
                    return std::format(
                        "function {}, instruction {}: ", invalid.function, invalid.instruction);
                }();
                return Failure { .refusal = Refusal::ModuleInvalid,
                                 .message = std::format("{}: error: {}{}", input, where, message) };
            },
        },
        error);
}

namespace
{

    /// The failure a component's load reports.
    /// @param error Why component::api::Component::load() refused it.
    /// @param input The text's path.
    /// @return The failure: malformed, invalid, a core module's refusal, or out of memory.
    Failure componentLoadFailure(component::api::ComponentLoadError const& error, std::string_view input)
    {
        // A text form validates in the engine that loads it, so it is refused by validation; a binary form
        // is its bytes, so it may also not decode. The rest is the loader refusing what its engine
        // validated, the host's memory, or another engine's modules, which the tool never makes.
        return std::visit(
            core::Overloaded {
                [input](component::validate::ValidationError const& invalid) {
                    return Failure { .refusal = Refusal::ModuleInvalid,
                                     .message = std::format(
                                         "{}: error: {}", input, component::validate::specMessage(invalid)) };
                },
                [input](component::binary::DecodeError const& decode) {
                    return Failure { .refusal = Refusal::ModuleMalformed,
                                     .message = std::format(
                                         "{}: error: {}", input, component::binary::specMessage(decode)) };
                },
                [input](component::api::CoreModuleLoadError const& module) {
                    // uncovered-begin(component-load-after-validation)
                    // The engine validated the module under the limits it loads it with: only its memory
                    // refuses.
                    auto failure = loadFailure(module.error, input);
                    failure.message.insert(std::format("{}: error: ", input).size(),
                                           std::format("core module {}: ", module.ordinal));
                    return failure;
                },
                // uncovered-end(component-load-after-validation)
                [input](auto const& other) {
                    // uncovered-begin(component-load-after-validation)
                    if constexpr (std::is_same_v<std::decay_t<decltype(other)>, api::HostMemoryExhausted>)
                        return Failure { .refusal = Refusal::OutOfMemory,
                                         .message = std::format("{}: error: out of memory", input) };
                    else
                        return Failure { .refusal = Refusal::InternalError,
                                         .message = std::format(
                                             "{}: error: internal error: core modules of another engine",
                                             input) };
                },
                // uncovered-end(component-load-after-validation)
            },
            error);
    }

    /// Compiles a text, then loads it into an engine of the chosen features, which decodes and
    /// validates it.
    /// @param source The text.
    /// @param context The features and limits.
    /// @param input The text's path.
    /// @return The binary, or the failure.
    std::expected<std::vector<std::byte>, Failure> compileSource(std::string_view source,
                                                                 VerbContext const& context,
                                                                 std::string_view input)
    {
        auto bytes = compiledText(source, context, input);
        if (!bytes)
            return std::unexpected { std::move(bytes).error() };
        // The reference engine: a verb decodes and validates, and runs nothing, so it lowers nothing.
        auto const engine = api::Engine { api::EngineConfig {
            .features = featuresOf(context.features),
            .engine = api::ExecutionEngine::Reference,
            .load = api::LoadLimits { .maxModuleBytes = context.limits.maxModuleBytes } } };
        if (formatOf(*bytes).kind == BinaryKind::Component)
        {
            auto loader = component::api::EngineCoreModuleLoader { engine };
            auto validator = component::api::EngineCoreModuleValidator { engine };
            auto const config = component::api::ComponentConfig {
                .features = component::ComponentFeatureSet::wasi03(),
                .limits = component::ComponentLimits { .maxComponentBytes = context.limits.maxModuleBytes }
            };
            if (auto const loaded =
                    component::api::Component::load(engine, *bytes, config, loader, validator);
                !loaded)
                return std::unexpected { componentLoadFailure(loaded.error(), input) };
            return std::move(*bytes);
        }
        if (auto const loaded = engine.load(*bytes); !loaded)
            return std::unexpected { loadFailure(loaded.error(), input) };
        return std::move(*bytes);
    }

    /// What a verb writes.
    enum class OutputContent : uint8_t
    {
        Text,   ///< Text, which a terminal shows.
        Binary, ///< A binary, which a terminal would show as noise.
    };

    /// Refuses an output that would destroy the input, or show a binary on a terminal, before the input
    /// is read.
    /// @param context Where the files are.
    /// @param input The input's path.
    /// @param output The output's path.
    /// @param content What the verb writes.
    /// @return Nothing, or OutputIsInput, or BinaryToTerminal.
    std::expected<void, Failure> checkOutput(VerbContext const& context,
                                             std::string_view input,
                                             std::string_view output,
                                             OutputContent content)
    {
        if (context.files.isSameFile(input, output))
            return fail(
                Refusal::OutputIsInput,
                std::format("{}: error: the output names the input, which it would overwrite", output));
        if (content == OutputContent::Binary && context.files.isTerminal(output))
            return fail(
                Refusal::BinaryToTerminal,
                std::format("{}: error: a binary is not written to a terminal; redirect it, or name a "
                            "file with -o",
                            output));
        return {};
    }
} // namespace

namespace
{
    /// Compiles @p arguments' input to its output.
    /// @param context The files, the diagnostics, the features and the limits.
    /// @param arguments The input and the output.
    /// @return Nothing, or the failure.
    Work compile(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto const& output = outputOf(arguments);
        if (auto checked = checkOutput(context, input, output, OutputContent::Binary); !checked)
            co_return std::unexpected { std::move(checked).error() };
        auto const maxBytes = context.limits.maxSourceBytes;
        auto source = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!source)
            co_return std::unexpected { std::move(source).error() };
        auto const text = std::string_view { reinterpret_cast<char const*>(source->data()), source->size() };
        auto binary = compileSource(text, context, input);
        if (!binary)
            co_return std::unexpected { std::move(binary).error() };
        co_return writeOutput(context, output, *binary);
    }

    /// Disassembles @p arguments' input to its output.
    /// @param context The files, the diagnostics, the features and the limits.
    /// @param arguments The input and the output.
    /// @return Nothing, or the failure.
    Work disassemble(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto const& output = outputOf(arguments);
        if (auto checked = checkOutput(context, input, output, OutputContent::Text); !checked)
            co_return std::unexpected { std::move(checked).error() };
        auto const maxBytes = context.limits.maxModuleBytes;
        auto binary = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!binary)
            co_return std::unexpected { std::move(binary).error() };
        auto text = formatOf(*binary).disassemble(*binary, context, input);
        if (!text)
            co_return std::unexpected { std::move(text).error() };
        co_return writeOutput(context, output, std::as_bytes(std::span { *text }));
    }
} // namespace

core::async::Task<ExitCode> compileVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    co_return reported(context, co_await guarded(compile(context, std::move(arguments)), std::move(subject)));
}

core::async::Task<ExitCode> disassembleVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    co_return reported(context,
                       co_await guarded(disassemble(context, std::move(arguments)), std::move(subject)));
}

std::expected<std::string, Failure> disassembleCoreModule(std::span<std::byte const> bytes,
                                                          VerbContext const& context,
                                                          std::string_view input)
{
    auto const module = binary::decodeModule(bytes, featuresOf(context.features));
    if (!module)
        return fail(Refusal::ModuleMalformed,
                    std::format("{}: error at offset {:#x}: {}",
                                input,
                                module.error().offset,
                                binary::specMessage(module.error())));
    // The text it writes must read back: no larger than the reader's source limit.
    auto text =
        text::ModuleWriter { text::WriterOptions { .maxTextBytes = context.limits.maxSourceBytes } }.write(
            *module);
    if (text)
        return std::move(*text);
    auto const& row = WriteRefusals[static_cast<std::size_t>(text.error())];
    return fail(row.refusal,
                std::format("{}: error: {}",
                            input,
                            std::vformat(row.message, std::make_format_args(context.limits.maxSourceBytes))));
}

std::expected<std::string, Failure> disassembleComponent(std::span<std::byte const> bytes,
                                                         VerbContext const& context,
                                                         std::string_view input)
{
    auto const pool = component::binary::decodeComponent(
        bytes,
        component::text::everyComponentFeature(),
        component::ComponentLimits { .maxComponentBytes = context.limits.maxModuleBytes });
    if (!pool)
        return fail(Refusal::ModuleMalformed,
                    std::format("{}: error at offset {:#x}: {}",
                                input,
                                pool.error().offset,
                                component::binary::specMessage(pool.error())));
    auto text = component::text::ComponentWriter { text::WriterOptions { .maxTextBytes =
                                                                             context.limits.maxSourceBytes },
                                                   featuresOf(context.features) }
                    .write(*pool);
    if (text)
        return std::move(*text);
    return std::visit(
        core::Overloaded {
            [&](text::WriteError error) {
                auto const& row = WriteRefusals[static_cast<std::size_t>(error)];
                return fail(row.refusal,
                            std::format("{}: error: {}",
                                        input,
                                        std::vformat(row.message,
                                                     std::make_format_args(context.limits.maxSourceBytes))));
            },
            [&](component::text::CoreModuleMalformed const& module) {
                return fail(Refusal::ModuleMalformed,
                            std::format("{}: error: core module {} at offset {:#x}: {}",
                                        input,
                                        module.ordinal,
                                        module.error.offset,
                                        binary::specMessage(module.error)));
            },
        },
        text.error());
}

Failure failureOfCurrentException(std::string_view subject)
{
    try
    {
        throw;
    }
    catch (std::bad_alloc const&)
    {
        return Failure { .refusal = Refusal::OutOfMemory,
                         .message = std::format("{}: error: out of memory", subject) };
    }
    catch (std::exception const& exception)
    {
        return Failure { .refusal = Refusal::InternalError,
                         .message = std::format("{}: error: internal error: {}", subject, exception.what()) };
    }
    catch (...)
    {
        return Failure { .refusal = Refusal::InternalError,
                         .message = std::format("{}: error: internal error: an unknown exception", subject) };
    }
}

} // namespace isoline::cli
