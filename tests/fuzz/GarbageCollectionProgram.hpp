// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include "Entropy.hpp"
#include "ModuleGenerator.hpp"
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>

// The GC part of a GeneratorMode::GarbageCollection module (P20 Task 14): a recursion group of struct and
// array types and functions of GC statements, drawn from the entropy before the module's random functions,
// so that it never starves, and appended after every other type and function, so that nothing before it
// moves.
namespace isoline::fuzz
{

/// What a GC function returns: what the Wasmtime oracle reads of it.
enum class GarbageCollectionResult : uint8_t
{
    Folded, ///< An i32 that folds every value the statements read: compared exactly by every participant.
    Any,    ///< The anyref the statements left in their anyref local: its kind, null and hierarchy.
    Extern, ///< That anyref externalized (extern.convert_any).
};

/// One function of GC statements.
struct GarbageCollectionFunction
{
    GarbageCollectionResult result = GarbageCollectionResult::Folded; ///< What it returns.
    std::vector<binary::ValueType> locals;                            ///< Its declared locals.
    std::vector<uint8_t> body;                                        ///< Its body, without the final end.
};

/// The GC part of a module: its recursion group, as one type-section entry, and its functions.
struct GarbageCollectionProgram
{
    std::vector<uint8_t> group; ///< The recursion group's type-section entry.
    uint32_t groupTypes = 0;    ///< How many types it holds.
    uint32_t firstType = 0;     ///< The type index of its first type.
    uint32_t foldedType = 0;    ///< The type index of [i32] -> [i32], which the module already has.
    std::vector<GarbageCollectionFunction> functions; ///< Its functions.
};

/// The function types appendGarbageCollectionTypes() adds after the recursion group: [i32] -> [anyref] and
/// [i32] -> [externref].
inline constexpr auto GarbageCollectionFunctionTypes = uint32_t { 2 };

/// The most bytes the GC part of a module takes under @p limits, its types, functions and exports counted.
/// @param limits The caps.
/// @return The bytes.
[[nodiscard]] uint64_t maxGarbageCollectionBytes(GeneratorLimits const& limits) noexcept;

/// Draws the GC part of a module from @p entropy.
/// @param entropy The fuzzer's bytes.
/// @param limits The caps (GeneratorLimits::maxGcTypes, maxGcFunctions, maxGcStatements,
///               maxAllocationIterations).
/// @param firstType The type index the recursion group starts at: the module's types before it.
/// @param foldedType The type index of the module's [i32] -> [i32].
/// @param passiveDataBytes The size of the module's passive data segment 1, which array.new_data reads.
/// @return The program.
[[nodiscard]] GarbageCollectionProgram drawGarbageCollectionProgram(Entropy& entropy,
                                                                    GeneratorLimits const& limits,
                                                                    uint32_t firstType,
                                                                    uint32_t foldedType,
                                                                    uint32_t passiveDataBytes);

/// Appends @p program's types: its recursion group, then [i32] -> [anyref] and [i32] -> [externref], at
/// program.firstType on. Precondition: the builder holds exactly program.firstType types.
/// @param builder The module.
/// @param program The program.
void appendGarbageCollectionTypes(binary::testing::ModuleBuilder& builder,
                                  GarbageCollectionProgram const& program);

/// Appends @p program's functions, from function index @p firstFunction on, each exported as `gc<index>`.
/// @param builder The module.
/// @param program The program.
/// @param firstFunction The index of its first function: the module's functions before it.
void appendGarbageCollectionFunctions(binary::testing::ModuleBuilder& builder,
                                      GarbageCollectionProgram const& program,
                                      uint32_t firstFunction);

} // namespace isoline::fuzz
