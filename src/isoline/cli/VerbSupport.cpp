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

BinaryFormat const& formatOf(std::span<std::byte const> bytes)
{
    auto const format = std::ranges::find_if(BinaryFormats, [bytes](BinaryFormat const& row) {
        return bytes.size() >= row.preamble.size()
               && std::ranges::equal(bytes.first(row.preamble.size()), row.preamble);
    });
    return format == BinaryFormats.end() ? BinaryFormats.front() : *format;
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
