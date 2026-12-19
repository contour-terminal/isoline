// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the object fuzz target does with one input (docs/fuzzing.md, "The object loader's target"), as a
// library its executable, the seed writer and the unit tests share. The first byte of an input picks a mode,
// one row of ObjectModes; the rest is that mode's input. Each mode is a function of a fixture and the input,
// returning the finding it made, if any: a crash or a sanitizer report is a finding too, which the process
// reports itself.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::fuzz::objects
{

/// What an input's first byte selects: one row of ObjectModes each, at its value.
enum class ObjectMode : uint8_t
{
    VerifyObject, ///< 0: the rest as an object, verified under the fixed key (before the MAC: fixed offsets).
    LoadPrecompiled, ///< 1: the rest as an envelope whose identity is spliced to the engine's, re-sealed, and
                     ///< loaded.
    DecodePayload,   ///< 2: the rest as a payload, decoded and structure-checked against the fixed module.
};

/// The last ObjectMode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastObjectMode = ObjectMode::DecodePayload;

/// The largest input the target is run with: its libFuzzer -max_len, and the cap of every limit below.
inline constexpr auto MaxInputBytes = std::size_t { 1 } << 20;

/// The code memory mode 1's engine seals through: it records the seals and copies the code, so that nothing a
/// mutated object holds is ever executable (a MAC-valid object's instructions are trusted, D5, and a fuzzer
/// must not run them).
class RecordingCodeMemory final: public execution::ICodeMemory
{
  public:
    /// @return The sealed copy; its pages are heap memory, never executable.
    [[nodiscard]] std::expected<std::unique_ptr<execution::ISealedCode>, execution::CodeMemoryError> seal(
        execution::SealRequest const& request) override;

    /// @return How many seals were asked for so far.
    [[nodiscard]] uint32_t seals() const noexcept { return _seals.load(std::memory_order_relaxed); }

  private:
    std::atomic<uint32_t> _seals { 0 }; ///< The seals asked for so far.
};

/// What every mode reads from: fixed, built once.
struct ObjectFixture
{
    cache::MacKey key; ///< The key objects are sealed and verified with (cache::testing::fixedSealingKey()).
    std::shared_ptr<validate::ValidatedModule const>
        validated;                      ///< The module the payload seeds are compiled from.
    std::vector<std::byte> moduleBytes; ///< The module's binary.
    /// What its code is compiled and decoded under: x86-64 and arm64 System V, both in Deterministic mode.
    /// Either compiles on any host; only the host's runs.
    std::vector<compiler::CompileConfig> configs;
    /// The compiled engine mode 1 loads through, over `codeMemory`; none on a host that runs no compiled
    /// code, where mode 1 does nothing.
    std::shared_ptr<api::Engine const> engine;
    std::shared_ptr<RecordingCodeMemory> codeMemory; ///< The engine's code memory.
};

/// How far mode 1 took an input.
enum class LoadStage : uint8_t
{
    NoEngine,    ///< The host runs no compiled code: nothing was tried.
    NotAnObject, ///< The bytes are no object (acceptFromTrustedChannel() refused them): nothing was loaded.
    Refused,     ///< Re-sealed for the engine, then refused by loadPrecompiled().
    Loaded,      ///< Re-sealed for the engine, and loaded.
};

/// Which loadPrecompiled() overload mode 1 loaded an input through.
enum class LoadRoute : uint8_t
{
    Verified,       ///< The overload for a verified object (the sealed one).
    TrustedChannel, ///< The overload for an object accepted from the trusted channel.
};

/// What mode 1 made of one input.
struct SplicedLoad
{
    LoadRoute route = LoadRoute::Verified; ///< The overload that loaded it, for Refused and Loaded.
    LoadStage stage = LoadStage::NoEngine; ///< How far it got.
    std::optional<api::LoadError> refusal; ///< Why loadPrecompiled() refused, for Refused.
};

/// Mode 1's work on @p input: accepts it as an envelope, splices its identity to the fixture's engine's (the
/// build identity is the running build's by sealing), re-seals
/// it under the fixture's key and loads it once, through one of the two loadPrecompiled() overloads.
/// @param fixture What it reads from.
/// @param input The envelope's bytes.
/// @return How far it got (NotAnObject also for an input whose re-sealing would pass the object limits); or
///         the oracle it broke: the sealed and the parsed view of the re-sealed object differ, or a refusal
///         sealed code, or a load sealed none. Which of the two overloads loads is chosen by the input's last
///         byte's low bit.
[[nodiscard]] std::expected<SplicedLoad, std::string> loadSpliced(ObjectFixture const& fixture,
                                                                  std::span<std::byte const> input);

/// How far mode 0 took an input.
enum class VerifyStage : uint8_t
{
    Refused,  ///< verifyObject() refused it.
    Verified, ///< verifyObject() accepted it: its MAC held.
};

/// Mode 0's work on @p input: verifyObject() under the fixture's key; a verified object must not be torn and
/// must fit its limits.
/// @param fixture The key.
/// @param input The object's bytes.
/// @return How far it got; or the oracle it broke.
[[nodiscard]] std::expected<VerifyStage, std::string> verifyStageOf(ObjectFixture const& fixture,
                                                                    std::span<std::byte const> input);

/// How far mode 2 took a payload, the furthest of the fixture's configurations.
enum class PayloadStage : uint8_t
{
    Undecodable,      ///< No configuration decoded it.
    StructureRefused, ///< Decoded, and refused by object::checkStructure().
    StructureChecked, ///< Decoded, and passed object::checkStructure().
};

/// Mode 2's work on @p input: decodes it as a payload under each of the fixture's configurations, checks what
/// decodes against the fixture's module, and holds it to decode again from its own encoding.
/// @param fixture What it reads from.
/// @param input The payload's bytes.
/// @return How far it got; or the oracle it broke: a decoded payload does not decode again to the same code.
[[nodiscard]] std::expected<PayloadStage, std::string> payloadStageOf(ObjectFixture const& fixture,
                                                                      std::span<std::byte const> input);

/// @param a One view.
/// @param b Another.
/// @return The name of the first field in which they differ; empty when they are equal.
[[nodiscard]] std::string_view firstDifference(cache::ObjectView const& a,
                                               cache::ObjectView const& b) noexcept;

/// @param load One mode-1 result.
/// @return Whether its object was past loadPrecompiled()'s payload decode, the module's hash and its
///         validation, so that object::checkStructure() ran on it (it refused, or the code went on to later
///         checks, or it loaded).
[[nodiscard]] bool reachedStructureCheck(SplicedLoad const& load) noexcept;

/// @return The fixture: a fixed key, the module of Modules[0], the two configurations, and the engine where
///         the host runs compiled code. Fatal when the text or the compiler refuses a sample: that is a
///         broken build.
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

/// What mutates a byte buffer in place: libFuzzer's LLVMFuzzerMutate has this shape.
/// @param data The buffer.
/// @param size The bytes it holds.
/// @param maxSize The bytes it may grow to.
/// @return The size after mutating.
using ByteMutator = std::size_t (*)(std::uint8_t* data, std::size_t size, std::size_t maxSize);

/// Every this many mutations, one is a plain whole-input mutation (the envelope parser's share).
inline constexpr auto PlainMutationPeriod = 16U;

/// Of the payload mutations, one in this many may grow a section; the others never grow it (the byte mutator
/// may still shrink it, but mostly keeps the size, so counts and offsets still agree).
inline constexpr auto GrowthPeriod = 4U;

/// Of the non-plain mode-1 mutations, one in this many mutates the module (and fixes its hashes up) instead
/// of the payload.
inline constexpr auto ModuleMutationPeriod = 4U;

/// The mutator of libFuzzer's custom-mutator hook. A mode-1 input that is an envelope has only its payload
/// mutated (one in ModuleMutationPeriod, a core module's bytes instead, with the source's and the payload's
/// module hash recomputed), and is sealed again under the fixture's key (identity spliced to the engine's),
/// so the mutant is still an object and reaches the payload decode, the structure check and the loader. A
/// mutant that would seal beyond the object limits, or beyond @p maxSize, is a plain mutation instead; one
/// input in PlainMutationPeriod, and any other input, any other mode included, is mutated whole as a byte
/// buffer.
/// @param fixture The key it seals with.
/// @param data The input, mode byte first; the mutant is written back to it.
/// @param size The bytes it holds.
/// @param maxSize The bytes the mutant may take.
/// @param seed libFuzzer's seed for this mutation; it chooses between the two kinds.
/// @param mutate What mutates the payload, or the whole input.
/// @return The mutant's size.
[[nodiscard]] std::size_t mutateObjectInput(ObjectFixture const& fixture,
                                            std::uint8_t* data,
                                            std::size_t size,
                                            std::size_t maxSize,
                                            unsigned seed,
                                            ByteMutator mutate);

/// @return The process's one fixture (makeObjectFixture(), built at the first call).
[[nodiscard]] ObjectFixture const& sharedObjectFixture();

/// The seeds this target writes itself: for each sample module and each architecture the bare payload
/// (mode 2) and the sealed object (mode 0), and where the host runs compiled code, the engine's own sealed
/// object (mode 1), plus one of an embedded core module. The selftest modules' objects (`isoline_spec_runner
/// --write-objects`) are added by make-object-corpus.py.
/// @param fixture The key, engine and configurations they are sealed and compiled under.
/// @return The seeds.
[[nodiscard]] std::vector<ObjectSeed> objectSeeds(ObjectFixture const& fixture);

} // namespace isoline::fuzz::objects
