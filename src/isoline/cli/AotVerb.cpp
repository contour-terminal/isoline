// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/VerbSupport.hpp>
#include <isoline/cli/Verbs.hpp>

namespace isoline::cli
{

namespace
{
    /// Whether @p bytes begin with an object's magic number.
    /// @param bytes What was read.
    /// @return Whether it is an object, which `aot` already made.
    bool isObject(std::span<std::byte const> bytes) noexcept
    {
        return bytes.size() >= cache::ObjectMagic.size()
               && std::ranges::equal(bytes.first(cache::ObjectMagic.size()), cache::ObjectMagic);
    }

    /// The failure of a key that cannot be had.
    /// @param failure Why the tool has none.
    /// @param input The input's path.
    /// @return KeyUnavailable, naming the path and the reason the cache gave.
    Failure keyFailure(ToolCacheFailure const& failure, std::string_view input)
    {
        return Failure { .refusal = Refusal::KeyUnavailable,
                         .message = std::format("{}: error: {}",
                                                input,
                                                failure.detail.empty() ? std::string { "no per-user "
                                                                                       "directory is known, "
                                                                                       "so there is no key" }
                                                                       : failure.detail) };
    }

    /// Compiles @p arguments' input to an object at its output.
    /// @param context The files, the environment, the features and the limits.
    /// @param arguments The input, the output and the engine's options.
    /// @return Nothing, or the failure.
    Work aot(VerbContext context, VerbArguments arguments)
    {
        auto const& input = arguments.input;
        auto const& output = arguments.option(VerbOption::Output).value();
        if (auto checked = checkOutput(context, input, output, OutputContent::Binary); !checked)
            co_return std::unexpected { std::move(checked).error() };
        auto choice = engineConfigFrom(arguments, context.features, context.limits, context.environment);
        if (!choice)
            co_return std::unexpected { std::move(choice).error() };
        if (choice->config.engine != api::ExecutionEngine::Compiled)
            co_return fail(
                Refusal::CommandLine,
                std::format("{}: error: aot needs --engine compiled: the interpreters have no objects",
                            input));
        auto const maxBytes = std::max(context.limits.maxSourceBytes, context.limits.maxModuleBytes);
        auto read = inputOf(co_await context.files.read(input, maxBytes), input, maxBytes);
        if (!read)
            co_return std::unexpected { std::move(read).error() };
        if (isObject(*read))
            co_return fail(
                Refusal::ObjectInput,
                std::format("{}: error: the input is an object, which is already compiled", input));
        auto bytes = std::move(*read);
        if (!isBinary(bytes))
        {
            auto compiled =
                compiledText(std::string_view { reinterpret_cast<char const*>(bytes.data()), bytes.size() },
                             context,
                             input);
            if (!compiled)
                co_return std::unexpected { std::move(compiled).error() };
            bytes = std::move(*compiled);
        }
        if (formatOf(bytes).kind == BinaryKind::Component)
            co_return fail(Refusal::ComponentInput,
                           std::format("{}: error: components compile with WASI 0.3 (not yet)", input));
        if (bytes.size() > choice->config.load.maxModuleBytes)
            co_return std::unexpected { loadFailure(
                api::ModuleTooLarge { .bytes = bytes.size(), .limit = choice->config.load.maxModuleBytes },
                input) };
        auto payload = api::Engine { choice->config }.precompile(bytes);
        if (!payload)
            co_return std::unexpected { loadFailure(payload.error(), input) };
        auto contents =
            cache::ObjectContents { .source =
                                        cache::CoreModuleSource { .moduleHash = cache::hashModule(bytes) },
                                    .identity = api::identityOf(choice->inputs),
                                    .moduleBytes = std::move(bytes),
                                    .payload = std::move(*payload) };
        // What the module compiles to decides the object's size, so a payload past what a reader accepts is
        // a refusal of the input, not sealObject()'s contract.
        if (!cache::fitsWithin(contents, context.objects))
            co_return fail(Refusal::ObjectTooLarge,
                           std::format("{}: error: the module compiles to an object larger than {} bytes",
                                       input,
                                       context.objects.maxObjectBytes));
        // The key is opened only for a module that compiled, so that a refused input leaves no key behind.
        auto const key = co_await openToolKey(context.environment);
        if (!key)
            co_return std::unexpected { keyFailure(key.error(), input) };
        auto const object = cache::sealObject(*key, std::move(contents), context.objects);
        co_return writeOutput(context, output, object.bytes());
    }
} // namespace

core::async::Task<ExitCode> aotVerb(VerbContext context, VerbArguments arguments)
{
    auto subject = arguments.input;
    co_return reported(context, co_await guarded(aot(context, std::move(arguments)), std::move(subject)));
}

} // namespace isoline::cli
