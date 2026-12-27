// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/VerbSupport.hpp>

#include <core/async/Task.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/VerbsTables.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextError.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::cli
{

std::unexpected<Failure> fail(Refusal refusal, std::string message)
{
    return std::unexpected { Failure { .refusal = refusal, .message = std::move(message) } };
}

std::expected<std::vector<std::byte>, Failure> inputOf(std::expected<std::vector<std::byte>, FileError> bytes,
                                                       std::string_view input,
                                                       std::size_t maxBytes)
{
    if (bytes)
        return std::move(*bytes);
    auto const refusal = InputRefusals[static_cast<std::size_t>(bytes.error().kind)].refusal;
    if (refusal == Refusal::InputTooLarge)
        return fail(refusal, std::format("{}: error: larger than the limit of {} bytes", input, maxBytes));
    return fail(refusal, std::format("{}: error: cannot read: {}", input, bytes.error().reason));
}

std::size_t readLimitOf(std::string_view input, VerbContext const& context)
{
    if (input.ends_with(".wasm"))
        return context.limits.maxModuleBytes;
    if (input.ends_with(".isoline"))
        return context.objects.maxObjectBytes;
    return std::max(context.limits.maxSourceBytes, context.limits.maxModuleBytes);
}

BinaryFormat const& formatOf(std::span<std::byte const> bytes)
{
    auto const format = std::ranges::find_if(BinaryFormats, [bytes](BinaryFormat const& row) {
        return bytes.size() >= row.preamble.size()
               && std::ranges::equal(bytes.first(row.preamble.size()), row.preamble);
    });
    return format == BinaryFormats.end() ? BinaryFormats.front() : *format;
}

bool isObject(std::span<std::byte const> bytes) noexcept
{
    return bytes.size() >= cache::ObjectMagic.size()
           && std::ranges::equal(bytes.first(cache::ObjectMagic.size()), cache::ObjectMagic);
}

Failure keyUnavailable(ToolCacheFailure const& failure, std::string_view input)
{
    return Failure { .refusal = Refusal::KeyUnavailable,
                     .message = std::format("{}: error: {}", input, failure.detail) };
}

bool isBinary(std::span<std::byte const> bytes) noexcept
{
    // Not std::ranges::starts_with, which libstdc++ 14 lacks.
    auto const magic = std::span { BinaryFormats.front().preamble }.first(MagicBytes);
    return bytes.size() >= magic.size() && std::ranges::equal(bytes.first(magic.size()), magic);
}

std::expected<std::vector<std::byte>, Failure> compiledText(std::string_view source,
                                                            VerbContext const& context,
                                                            std::string_view input)
{
    auto bytes = text::compileText(source, context.limits, component::text::Forms);
    if (!bytes)
        return fail(Refusal::TextMalformed,
                    std::format("{}:{}:{}: error: {}",
                                input,
                                bytes.error().position.line,
                                bytes.error().position.column,
                                text::specMessage(bytes.error())));
    return std::move(*bytes);
}

std::expected<std::vector<std::byte>, Failure> binaryOf(std::vector<std::byte> bytes,
                                                        VerbContext const& context,
                                                        std::string_view input)
{
    if (!isBinary(bytes))
    {
        auto compiled = compiledText(
            std::string_view { reinterpret_cast<char const*>(bytes.data()), bytes.size() }, context, input);
        if (!compiled)
            return std::unexpected { std::move(compiled).error() };
        bytes = std::move(*compiled);
    }
    return bytes;
}

std::expected<void, Failure> checkOutput(VerbContext const& context,
                                         std::string_view input,
                                         std::string_view output,
                                         OutputContent content)
{
    if (context.files.isSameFile(input, output))
        return fail(Refusal::OutputIsInput,
                    std::format("{}: error: the output names the input, which it would overwrite", output));
    if (content == OutputContent::Binary && context.files.isTerminal(output))
        return fail(Refusal::BinaryToTerminal,
                    std::format("{}: error: a binary is not written to a terminal; redirect it, or name a "
                                "file with -o",
                                output));
    return {};
}

std::expected<void, Failure> writeOutput(VerbContext const& context,
                                         std::string_view output,
                                         std::span<std::byte const> bytes)
{
    return context.files.write(output, bytes).transform_error([output](FileError const& error) {
        return Failure { .refusal = Refusal::Unwritable,
                         .message = std::format("{}: error: cannot write: {}", output, error.reason) };
    });
}

Work guarded(Work work, std::string subject)
{
    try
    {
        co_return co_await std::move(work);
    }
    catch (...)
    {
        co_return std::unexpected { failureOfCurrentException(subject) };
    }
}

ExitCode reported(VerbContext const& context, std::expected<void, Failure> const& outcome)
{
    if (outcome)
        return ExitCode::Success;
    context.diagnostics << outcome.error().message << '\n';
    return exitCodeOf(outcome.error().refusal);
}

} // namespace isoline::cli
