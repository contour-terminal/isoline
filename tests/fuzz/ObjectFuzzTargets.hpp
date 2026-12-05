// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the object fuzz target does with one input (docs/fuzzing.md, "The object loader's target"), as a
// library its executable, the seed writer and the unit tests share. The first byte of an input picks a mode,
// one row of ObjectModes; the rest is that mode's input. Each mode is a function of a fixture and the input,
// returning the finding it made, if any: a crash or a sanitizer report is a finding too, which the process
// reports itself.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cache/MacKey.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::fuzz::objects
{

/// What an input's first byte selects: one row of ObjectModes each, at its value.
enum class ObjectMode : uint8_t
{
    VerifyObject, ///< 0: the rest as an object, verified under the fixed key (before the MAC: fixed offsets).
    LoadPrecompiled, ///< 1: the rest as an envelope re-sealed and loaded (Task 12 part B; a stub until then).
    DecodePayload,   ///< 2: the rest as a payload, decoded and structure-checked against the fixed module.
};

/// The last ObjectMode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastObjectMode = ObjectMode::DecodePayload;

/// The largest input the target is run with: its libFuzzer -max_len, and the cap of every limit below.
inline constexpr auto MaxInputBytes = std::size_t { 1 } << 20;

/// What every mode reads from: fixed, built once.
struct ObjectFixture
{
    cache::MacKey key; ///< The key objects are sealed and verified with.
    std::shared_ptr<validate::ValidatedModule const>
        module;                         ///< The module the payload seeds are compiled from.
    std::vector<std::byte> moduleBytes; ///< The module's binary.
    compiler::CompileConfig config;     ///< What its code is compiled and decoded under.
};

/// @return The fixture: a fixed key, the module of Modules[0] and the configuration of x86-64 System V code
/// in
///         Deterministic mode. Fatal when the text or the compiler refuses it: that is a broken build.
[[nodiscard]] ObjectFixture makeObjectFixture();

/// One mode of the target: its name and what it does with the bytes after the mode byte.
struct ObjectModeRow
{
    ObjectMode mode;       ///< The mode, at its enumerator's index.
    std::string_view name; ///< What it is called in reports and the documentation.
    /// Runs one input.
    /// @return Nothing, or the oracle it broke.
    std::expected<void, std::string> (*run)(ObjectFixture const& fixture, std::span<std::byte const> input);
};

/// Every mode. Adding one is adding a row.
/// @return The rows, one per ObjectMode, in order.
[[nodiscard]] std::span<ObjectModeRow const> objectModes() noexcept;

/// Runs @p input: its first byte selects the mode, a byte no row names selects none, and an empty input is
/// none either.
/// @param fixture What the modes read from.
/// @param input The bytes.
/// @return Nothing, or the oracle a mode broke.
[[nodiscard]] std::expected<void, std::string> runObject(ObjectFixture const& fixture,
                                                         std::span<std::byte const> input);

/// runObject() on the process's one fixture (makeObjectFixture(), built at the first call): the target's
/// entry.
/// @param input The bytes.
/// @return Nothing, or the oracle a mode broke.
[[nodiscard]] std::expected<void, std::string> runObjectOnSharedFixture(std::span<std::byte const> input);

/// One seed: a file's name and its bytes, mode byte first.
struct ObjectSeed
{
    std::string name;             ///< The file's name.
    std::vector<std::byte> bytes; ///< Its contents.
};

/// The interim seeds of the target: for each sample module, the sealed object of its compiled code (mode
/// 0) and the bare payload (mode 2). They come from the sample modules of src/isoline/object/testing, until
/// Task 11's runner writes the selftest modules' own objects.
/// @param fixture The key and configuration they are sealed and compiled under.
/// @return The seeds.
[[nodiscard]] std::vector<ObjectSeed> objectSeeds(ObjectFixture const& fixture);

} // namespace isoline::fuzz::objects
