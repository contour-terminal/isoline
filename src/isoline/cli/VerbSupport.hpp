// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/Verbs.hpp>

// What every verb's work is made of (cli/Verbs.cpp, cli/RunVerb.cpp): a failure as a value, the reading
// of its input, the guard that turns an exception into a failure, and the report of its outcome.
namespace isoline::cli
{

/// A verb's failure, as the value of a std::expected.
/// @param refusal Why it failed.
/// @param message The diagnostic line.
/// @return The unexpected value.
[[nodiscard]] std::unexpected<Failure> fail(Refusal refusal, std::string message);

/// What reading a verb's input within @p maxBytes gave, as the verb's failure.
/// @param bytes What IFileAccess::read() answered.
/// @param input The input's path.
/// @param maxBytes The most bytes it may hold.
/// @return Its bytes, or InputTooLarge, InputNotFound or Unreadable.
[[nodiscard]] std::expected<std::vector<std::byte>, Failure> inputOf(
    std::expected<std::vector<std::byte>, FileError> bytes, std::string_view input, std::size_t maxBytes);

/// The most bytes a verb reads of @p input: a `.wasm` is a binary, held to the engine's module limit; an
/// `.isoline` is an object, held to the object limit; any other may be text, held to the larger of the
/// text and module limits, and a binary read so is held to the module limit once it is read.
/// @param input The input's path.
/// @param context The limits.
/// @return The bytes.
[[nodiscard]] std::size_t readLimitOf(std::string_view input, VerbContext const& context);

/// The BinaryFormats row of a binary, by its preamble: the core module's when none matches.
/// @param bytes The binary.
/// @return Its row.
[[nodiscard]] BinaryFormat const& formatOf(std::span<std::byte const> bytes);

/// Whether @p bytes start as WebAssembly's binaries do, with `\0asm`: a binary, not text.
/// @param bytes An input.
/// @return Whether it starts with the magic number every BinaryFormats row shares.
[[nodiscard]] bool isBinary(std::span<std::byte const> bytes) noexcept;

/// Compiles a text module or component to its binary (text::compileText, component::text::Forms), without
/// decoding or validating the binary.
/// @param source The text.
/// @param context The limits.
/// @param input The text's path.
/// @return The binary, or TextMalformed, placed at the line and column of the error.
[[nodiscard]] std::expected<std::vector<std::byte>, Failure> compiledText(std::string_view source,
                                                                          VerbContext const& context,
                                                                          std::string_view input);

/// The binary a run's input holds: a core module's or a component's as read, or text compiled to one.
/// @param bytes What was read, no object.
/// @param context The limits.
/// @param input The input's path.
/// @return The binary; or the text's error.
[[nodiscard]] std::expected<std::vector<std::byte>, Failure> binaryOf(std::vector<std::byte> bytes,
                                                                      VerbContext const& context,
                                                                      std::string_view input);

/// Whether @p bytes begin with an object's magic number.
/// @param bytes What was read.
/// @return Whether it is an object, which `aot` made.
[[nodiscard]] bool isObject(std::span<std::byte const> bytes) noexcept;

/// The failure of a key that cannot be had.
/// @param failure Why the tool has none.
/// @param input The input's path.
/// @return KeyUnavailable, naming the path and the reason the cache gave.
[[nodiscard]] Failure keyUnavailable(ToolCacheFailure const& failure, std::string_view input);

/// What a verb writes.
enum class OutputContent : uint8_t
{
    Text,   ///< Text, which a terminal shows.
    Binary, ///< A binary, which a terminal would show as noise.
};

/// Refuses an output that would destroy the input, or show a binary on a terminal, before the input is read.
/// @param context Where the files are.
/// @param input The input's path.
/// @param output The output's path.
/// @param content What the verb writes.
/// @return Nothing, or OutputIsInput, or BinaryToTerminal.
[[nodiscard]] std::expected<void, Failure> checkOutput(VerbContext const& context,
                                                       std::string_view input,
                                                       std::string_view output,
                                                       OutputContent content);

/// Writes a verb's output.
/// @param context Where to write it.
/// @param output Its path.
/// @param bytes What to write.
/// @return Nothing, or Unwritable.
[[nodiscard]] std::expected<void, Failure> writeOutput(VerbContext const& context,
                                                       std::string_view output,
                                                       std::span<std::byte const> bytes);

/// A verb's work, as a task: nothing, or its failure.
using Work = core::async::Task<std::expected<void, Failure>>;

/// Awaits a verb's work, turning a thrown exception into its failure.
/// @param work The work.
/// @param subject What a host failure is reported at: the input's path.
/// @return What the work ended with.
[[nodiscard]] Work guarded(Work work, std::string subject);

/// Reports a verb's outcome.
/// @param context Where to report.
/// @param outcome What the verb's work ended with.
/// @return Success, or the failure's exit code.
[[nodiscard]] ExitCode reported(VerbContext const& context, std::expected<void, Failure> const& outcome);

} // namespace isoline::cli
