// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/FeatureSupport.hpp>

namespace isoline::fuzz
{

/// What a generated module does with the NaNs its float operations produce.
enum class NanPolicy : uint8_t
{
    Raw, ///< Nothing: a NaN keeps whatever payload and sign its operation gave it.
    /// Every float whose bits may be an engine's (a NaN-producing operation's result) is canonicalized where
    /// it reaches a sink (NanCanonicalizationInstructions): a store, a global.set or local.set, a call's
    /// argument, a return or a branch out of the function, a reinterpretation, and copysign's sign. Loads,
    /// reinterpretations, abs, neg, copysign, variables and constants are bit-exact and stay as they are, so
    /// an operation feeds another, a load an operation, and a load a store, as unconstrained code does.
    Canonicalize,
};

/// The instructions that canonicalize a float `x` on top of the stack before a sink, under
/// NanPolicy::Canonicalize: `local.tee s; <float>.const +nan; local.get s; local.get s; <float>.eq; select;
/// local.tee s`, which leaves `x` unless it is a NaN, and the positive canonical NaN
/// (numerics::CanonicalNanF32, CanonicalNanF64) when it is, and the scratch local s exact again. So no
/// payload or sign of an engine's NaN is ever observed, and an engine that lowers Production otherwise
/// compares exactly.
inline constexpr auto NanCanonicalizationInstructions = uint32_t { 7 };

/// How often a generated memory access lies at an edge: of its memory, of the 32-bit address space, or of the
/// guard pages after a memory (spec §7).
enum class AccessEdges : uint8_t
{
    /// Mostly within memory's first page, now and then at its end, so that most calls do not trap at once:
    /// what every committed input generates with.
    Rare,
    /// Half of the addresses an edge seed: the last in-bounds index (bytes − size), one straddling the end,
    /// the end (bytes), the top of the address space (2^32 − 1, or 2^64 − 1), and an i32 wrapped from an
    /// i64 whose upper word is not zero; and a quarter of the static offsets the guard's: guard − size and
    /// guard, for each published layout's guard (runtime::MemoryLayoutTable). What guard-page code is fuzzed
    /// with.
    Biased,
};

/// What operands a generated module gives a relaxed SIMD operator (P5b Decision D14).
enum class RelaxedOperands : uint8_t
{
    /// Any: what each choice computes may differ (numerics/RelaxedResults.hpp). Lane 2 compares them exactly,
    /// the reference following the choice of the lowering compared (RelaxedChoicePolicy).
    Any,
    /// Only operands on which every choice computes the same (RelaxedConditioning): for a participant whose
    /// choices are not Isoline's, the Wasmtime oracle's.
    Unambiguous,
};

/// The features every generated module validates under: WebAssembly 3.0, GC included (GeneratorMode::
/// GarbageCollection), and the proposals Isoline runs beyond it whose instructions or types a module states:
/// wide arithmetic and custom page sizes.
inline constexpr auto GeneratorFeatures =
    FeatureSet::wasm3().with(Feature::WideArithmetic).with(Feature::CustomPageSizes);

/// GeneratorFeatures without GC: what GeneratorMode::Harness and GeneratorMode::Oracle draw from, as they
/// did before the generator wrote GC (P20 Task 14), so that every input pinned before it builds the module
/// it did. A lane opts into GC by its generator mode (GeneratorMode::GarbageCollection).
inline constexpr auto NonGcGeneratorFeatures = GeneratorFeatures.without(Feature::GarbageCollection);

/// GeneratorFeatures but every feature @p table does not yet compile (Deferred, Intermediate or Staged): what
/// GeneratorMode::Compiled draws from under a compiler feature table.
/// @param table The compiler's feature table, one row per Feature.
/// @return The features.
[[nodiscard]] constexpr FeatureSet compiledGeneratorFeaturesOf(
    std::span<compiler::CompilerFeatureRow const> table) noexcept
{
    auto features = GeneratorFeatures;
    for (auto const& row: table)
        if (row.support != compiler::CompilerSupport::Compiled)
            features = features.without(row.feature);
    return features;
}

/// The features the live fuzzer's GeneratorMode::Compiled modules use: GeneratorFeatures but every feature
/// the compiler does not yet offer (compiler::CompilerFeatureTable), so that the compiled engine compiles
/// what it is given. It follows the table, so a row's flip changes what an entropy generates: an input the
/// repository pins names its own set instead (GeneratorLimits::compiledFeatures, docs/fuzzing.md).
inline constexpr auto CompiledGeneratorFeatures = compiledGeneratorFeaturesOf(compiler::CompilerFeatureTable);

/// The features GeneratorMode::Compiled drew from before P5b flipped its first row: P5's compiled features,
/// WebAssembly 3.0 and custom page sizes but vectors, tail calls, typed function references, exceptions and
/// wide arithmetic. Every input the repository pinned before that flip names it.
inline constexpr auto P5CompiledGeneratorFeatures = NonGcGeneratorFeatures.without(Feature::Simd)
                                                        .without(Feature::RelaxedSimd)
                                                        .without(Feature::TailCall)
                                                        .without(Feature::TypedFunctionReferences)
                                                        .without(Feature::ExceptionHandling)
                                                        .without(Feature::WideArithmetic);

/// The caps on what generateModule() builds, what its bodies do with NaNs, how often its accesses lie at an
/// edge, and the features its GeneratorMode::Compiled modules draw from.
struct GeneratorLimits
{
    uint32_t maxFunctions = 8;          ///< The most functions the module defines; its imports aside.
    uint32_t maxBodyInstructions = 400; ///< The most instructions of a body, operands and ends counted.
    uint32_t maxNesting = 16;           ///< The deepest nesting of blocks, loops, ifs and try_tables.
    /// The most globals the module defines now and then past its one of each value type: a store's
    /// instantiation appends every one, which a per-append cost would make quadratic.
    uint32_t maxExtraGlobals = 32'768;
    /// The most empty functions it defines now and then past its own: in the store, as many function
    /// instances.
    uint32_t maxExtraFunctions = 8'192;
    NanPolicy nans = NanPolicy::Raw;                        ///< What the bodies do with the NaNs they make.
    AccessEdges accessEdges = AccessEdges::Rare;            ///< How often an access lies at an edge.
    RelaxedOperands relaxedOperands = RelaxedOperands::Any; ///< What operands a relaxed SIMD operator takes.
    /// The features a GeneratorMode::Compiled module draws from, within GeneratorFeatures: the live fuzzer's
    /// CompiledGeneratorFeatures, which follows the compiler's feature table, or the set a pinned input names
    /// (a digest test's constant, a committed input's record), which no row's flip changes. The other modes
    /// draw from GeneratorFeatures, which follows no table.
    FeatureSet compiledFeatures = CompiledGeneratorFeatures;
    /// The most struct and array types the recursion group of a GeneratorMode::GarbageCollection module
    /// holds, its list node included (at least one).
    uint32_t maxGcTypes = 6;
    /// The most functions of GC statements such a module defines past its random ones.
    uint32_t maxGcFunctions = 6;
    /// The most GC statements one of them holds.
    uint32_t maxGcStatements = 24;
    /// The most globals such a module defines now and then past its own, within maxExtraGlobals: the stress
    /// collector walks every global at each of its collections, work no step charges
    /// (differential::budgetedGcGlobals()).
    uint32_t maxGcExtraGlobals = 32'768;
    /// The most iterations of one allocation loop: enough that a few calls fill the collection trigger
    /// (garbagecollection::GcTriggerMinimumBytes) within differential::FuzzLimits' steps.
    uint32_t maxAllocationIterations = 512;
};

/// Whom a generated module is for.
enum class GeneratorMode : uint8_t
{
    /// The differential harness: it imports HostImports, which its RecordingHost binds, and its functions
    /// take and return every value type.
    Harness,
    /// The Wasmtime oracle as well: it imports nothing, and its functions take numbers and return numbers or
    /// vectors, which Wasmtime's command line passes (WasmtimeOracle.hpp's eligibility). Reference and
    /// interpreter share their numeric kernels, so only the oracle checks those.
    Oracle,
    /// The differential harness with the compiled engine: as Harness, within
    /// GeneratorLimits::compiledFeatures (by default CompiledGeneratorFeatures, the features the compiled
    /// engine offers).
    Compiled,
    /// GC (P20 Task 14): as Oracle, so that Wasmtime runs it too, and past its random functions a recursion
    /// group of struct and array types (a list node first, subtypes, packed and reference fields) and up to
    /// GeneratorLimits::maxGcFunctions functions of GC statements: allocations, field and element accesses,
    /// bulk array operations, casts that succeed and casts that fail, branches on casts, i31, ref.eq, the
    /// extern conversions, and allocation loops that keep a list or drop it, so that calls collect. Their
    /// exports take an i32 and return an i32 that folds what they read, or a reference. Only engines that run
    /// GC take part in a lane of it (fuzz::ParticipantNameRow::garbageCollection).
    GarbageCollection,
};

/// A function every generated module of GeneratorMode::Harness imports, as function indices 0 and 1, from the
/// differential harness's RecordingHost: `host` derives its results from its arguments, `reenter` re-enters
/// the guest at every call.
struct HostImport
{
    std::string_view module; ///< The import's module name.
    std::string_view name;   ///< Its field name.
};

/// The host imports, in import order.
inline constexpr auto HostImports = std::to_array<HostImport>({
    { .module = "env", .name = "host" },
    { .module = "env", .name = "reenter" },
});

/// The most instructions one function's body holds under @p limits: its budget, or what closing an empty
/// body takes, when that is more.
/// @param limits The caps.
/// @return The instructions, operands and ends counted.
[[nodiscard]] uint64_t maxFunctionInstructions(GeneratorLimits const& limits) noexcept;

/// The most bytes generateModule() returns under @p limits, whatever the entropy: the fixed sections, and per
/// function its locals and maxFunctionInstructions() instructions of the longest encoding one may take.
/// @param limits The caps.
/// @return The bytes.
[[nodiscard]] uint64_t maxModuleBytes(GeneratorLimits const& limits) noexcept;

/// Builds a module that validates under GeneratorFeatures, driven by the fuzzer's bytes.
///
/// Instructions come from OpcodeTable's OpcodeSignature rows, the memory accesses of MemoryAccessTable, and a
/// table of special rows (control, calls, memory, tables, references, exceptions); operands an instruction
/// does not find on the stack are made by constants and reads of locals and globals, and every block is
/// closed with exactly its results. A loop tests and decrements its counter at its head, so every branch to
/// it, from a br, br_if, br_table, br_on_null or catch clause, is bounded. A table of program shapes adds
/// functions that reach the hard edges no random body reaches: an unwind past UnwindPollItems labels, and
/// more exceptions than the store holds, which sweeps. The module imports per @p mode, and defines two
/// tables, three memories (the second 64-bit, the third of 1-byte pages), a global of each value type, two
/// tags, an active and a passive segment of each kind, and exports every function it defines as `f<index>`.
/// From the entropy left once all of that is built, now and then, a module also gets tails that only add
/// entities after every other: a fused pair whose operands are the values of one call or block (a mul and the
/// add of its product, an add and the load of its sum), and up to GeneratorLimits::maxExtraGlobals globals
/// and maxExtraFunctions empty functions. An input written before the tails builds the module it did.
/// A mode's features leave out the rows, value types, tags and shapes they do not have (ModeRows), and
/// @p limits' NanPolicy canonicalizes every float a body makes (NanCanonicalizationInstructions).
/// The same entropy builds the same module; when the entropy runs out, every open block is closed and the
/// module ends there, so an empty entropy builds a module of one empty function. Termination is not
/// guaranteed: loops count down, but calls may recurse, so the runner's maxSteps bounds it.
/// @param entropy The fuzzer's bytes.
/// @param limits The caps.
/// @param mode Whom the module is for.
/// @return The module's bytes, at most maxModuleBytes(@p limits).
[[nodiscard]] std::vector<std::byte> generateModule(std::span<std::byte const> entropy,
                                                    GeneratorLimits const& limits,
                                                    GeneratorMode mode);

/// generateModule() for the differential harness (GeneratorMode::Harness).
/// @param entropy The fuzzer's bytes.
/// @param limits The caps.
/// @return The module's bytes.
[[nodiscard]] std::vector<std::byte> generateModule(std::span<std::byte const> entropy,
                                                    GeneratorLimits const& limits);

/// The module name the consumer of a LinkedPair imports the provider's exports by.
inline constexpr auto ProviderModuleName = std::string_view { "provider" };

/// The name the provider of a LinkedPair exports its function table by.
inline constexpr auto ProviderTableName = std::string_view { "table" };

/// The first entropy bytes of a linked pair, little-endian: how many of the bytes after them the provider is
/// built from, reduced to what there is; the consumer is built from the rest.
inline constexpr auto LinkedPairSplitBytes = std::size_t { 2 };

/// Two modules to instantiate in one store, the provider first.
struct LinkedPair
{
    std::vector<std::byte> provider; ///< Exports its functions, and its function table as ProviderTableName.
    std::vector<std::byte> consumer; ///< Imports them by name from ProviderModuleName, beside HostImports.
};

/// The most bytes either module of generateLinkedPair() takes under @p limits, whatever the entropy.
/// @param limits The caps, which hold for each module of the pair.
/// @return The bytes.
[[nodiscard]] uint64_t maxLinkedModuleBytes(GeneratorLimits const& limits) noexcept;

/// Builds a pair of modules whose calls cross instances: a provider as generateModule() builds one, which
/// also exports its function table, and a consumer that imports the host's functions, some of the provider's,
/// and that table.
///
/// The consumer's imports are functions like any other of its index space, so its bodies call them, tail-call
/// them, take references of them, and find them in its own table; its call_indirect and its table
/// instructions also pick the provider's table, whose functions are the provider's. Now and then the consumer
/// writes its own functions over some of that table's at its instantiation, so that the provider's
/// call_indirect crosses back. The types of the imported functions are among those of the consumer's own, so
/// that their results often match a tail call's.
/// Both modules validate, and the consumer's imports match the provider's exports. The same entropy builds
/// the same pair; an empty one builds a pair of modules of one empty function each.
/// @param entropy The fuzzer's bytes: LinkedPairSplitBytes, then the provider's and the consumer's.
/// @param limits The caps of each module.
/// @param mode Whom the modules are for. Precondition (checked): a mode that imports HostImports.
/// @return The pair, neither module longer than maxLinkedModuleBytes(@p limits).
[[nodiscard]] LinkedPair generateLinkedPair(std::span<std::byte const> entropy,
                                            GeneratorLimits const& limits,
                                            GeneratorMode mode);

} // namespace isoline::fuzz
