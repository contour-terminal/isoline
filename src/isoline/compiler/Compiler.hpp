// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory_resource>
#include <span>
#include <string_view>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler
{

/// What a body unit is to the compile memory it costs: the classes of the weight column a function's
/// reservation is summed from (CompileWeights). An instruction's class is its opcode's (classOf()); the units
/// of a body that are no instruction are classes of their own.
enum class CompileWeightClass : uint8_t
{
    Plain,        ///< An instruction no other row names: numerics, locals, globals, branches, loops (their
                  ///< polls included), selects.
    SwitchLabel,  ///< A br_table label (Function::brTableLabels), the default included.
    Local,        ///< A declared local, counted one by one (Function::localCount), not by run.
    MemoryAccess, ///< A load or a store: its bounds check, its Spectre clamp and its trap site.
    CheckedArithmetic, ///< An integer division or remainder, or a float-to-integer conversion: its checks and
                       ///< trap sites, or its saturation.
    StubCall,       ///< An instruction a runtime stub carries out: memory.grow/fill/copy/init, data.drop and
                    ///< the table instructions.
    Call,           ///< call: the internal convention's argument and result positions, a call site.
    CallIndirect,   ///< call_indirect and call_ref: the checks, the dispatch row, the host-call path.
    BitCount,       ///< popcnt, clz or ctz: its baseline lowering, a sequence of its own on a CPU without
                    ///< POPCNT, LZCNT or BMI1.
    FloatOperation, ///< A float operation that may produce a NaN, or a sign operation: min and max, abs, neg
                    ///< and copysign are sequences of their own, and Deterministic mode follows each that may
                    ///< produce a NaN with its canonicalization.
    FloatRounding,  ///< ceil, floor, trunc or nearest: a sequence of its own on a CPU without SSE4.1, and
                    ///< canonicalized in Deterministic mode.
    Parameter,      ///< A parameter of the function's type, counted one by one: its place in the entry's
                    ///< values, its frame slot, its move in the entry adapter (P5b Task 8: a thousand of them
                    ///< overran a reservation that counted none).
    ReferenceCheck, ///< br_on_null, br_on_non_null or ref.as_non_null: the test of a reference's kind byte,
                    ///< and its branch or its trap site (P5b Task 8: they overran Plain's weight on x86-64).
    CallArgument,   ///< An argument a call of any form passes, counted one by one (callArgumentsOf()): its
                    ///< operand, its liveness up to the call, its outgoing register or stack slot and its
                    ///< move there (#261: a return_call of 1'000 arguments overran a reservation that
                    ///< counted none).
    VectorShuffle,  ///< i8x16.shuffle: its mask's pool constants, or on x86-64 without SSSE3 its word-by-word
                    ///< fallback of up to 64 instructions (#95: 32'768 distinct shuffles overran Plain's
                    ///< weight on x86-64 at every tier).
    // The SIMD operations of more than Plain's cost, in classes of rows of like cost (#303): each SIMD
    // opcode's own probe (Hostile_test.cpp's vectorProbes()) measured at every x86-64 SIMD tier and on arm64.
    VectorOperation, ///< A SIMD operation of a few instructions: v128.const, not, bitselect and laneselect,
                     ///< the 32- and 64-bit lanes' splats and lane moves, the comparisons without an
                     ///< instruction of their own, negations, extensions, extended multiplications, the
                     ///< shifts of wider lanes than bytes.
    VectorSequence,  ///< A SIMD operation of a sequence: the byte and word lanes' splats and lane moves,
                     ///< any_true, all_true, bitmask, abs, the byte shifts, the unsigned comparisons and
                     ///< minima before SSE4.1, multiplications without an instruction of their own, and the
                     ///< float arithmetic, signs and conversions with their canonicalization.
    LongVectorSequence, ///< A SIMD operation of a long sequence: float minima and maxima, the unsigned
                        ///< truncations, popcnt, swizzle before SSSE3, i64x2 comparisons before SSE4.2,
                        ///< unsigned narrowing before SSE4.1, and the relaxed fused multiply-adds without
                        ///< FMA.
    VectorRounding,     ///< f32x4 and f64x2 ceil, floor, trunc and nearest: a sequence of their own on a CPU
                        ///< without SSE4.1, and canonicalized in Deterministic mode.
    VectorMemoryAccess, ///< A load or a store of a vector or of its lane: its bounds check and trap site, and
                        ///< its extension, splat or lane insertion, a sequence of its own on a CPU without
                        ///< SSE4.1 or AVX2.
    // Garbage collection's instructions (P20b Task 26), in classes of like cost.
    GcAllocation, ///< struct.new and array.new of each form: the inline fast path's room, steps and interrupt
                  ///< test and its stores (array.new's fill loop among them), the AllocateObject stub's call
                  ///< and safepoint with its roots, and the join.
    GcAccess, ///< struct.get and struct.set, array.get, array.set and array.len: the null check, the heap's
              ///< base, the object's bound check and, for an element, the index check and its clamp.
    GcCast,   ///< ref.test, ref.cast, br_on_cast and br_on_cast_fail: the kind mask, the supertype display's
              ///< read and its compare, and the trap site or the branch.
};

/// The last CompileWeightClass enumerator.
inline constexpr auto LastCompileWeightClass = CompileWeightClass::GcCast;

/// One value per machine::Architecture, at its enumerator's index: x86-64's, then arm64's; each has a weight
/// column of its own. A target's backend allocates what its own selection, allocation and encoding allocate,
/// so each is measured on its own.
using PerArchitecture = std::array<uint64_t, machine::ArchitectureCount>;

/// Each architecture's name, as docs/compiler.md publishes its columns, at its enumerator's index.
inline constexpr auto CompileArchitectureNames = std::to_array<std::string_view>({ "x86-64", "arm64" });

static_assert(CompileArchitectureNames.size() == machine::ArchitectureCount,
              "CompileArchitectureNames must name every architecture, at the index of its enumerator");

/// One row of the weight column: the compile memory one unit of its class reserves (published).
struct CompileWeightRow
{
    CompileWeightClass weightClass; ///< The class; equal to the row's index.
    std::string_view name;          ///< Its name, as docs/compiler.md publishes it.
    /// The bytes a unit of it reserves, per architecture: x86-64's measured by
    /// Hostile.eachWeightClassStaysWithinItsWeight, arm64's by
    /// Arm64Hostile.eachWeightClassStaysWithinItsWeight.
    PerArchitecture bytesPerUnit;
    std::string_view measuredBy; ///< What it was measured on.
};

/// The weight column, in CompileWeightClass order: each the most bytes per unit of its class any of its
/// probes was measured to allocate on its function's arena (FunctionArena), its share of the code buffer
/// included and its other units' weights taken off, with half again of headroom over Clang's and GCC's
/// builds; MSVC's debug build, which allocates more, stays within each with less to spare (docs/compiler.md,
/// "How the weights were measured", which names the closest). Measuring a new opcode class is adding a row
/// here, its opcodes to CompileWeightOpcodes, and a probe to Hostile_test.cpp's weightProbes().
inline constexpr auto CompileWeights = std::to_array<CompileWeightRow>({
    { .weightClass = CompileWeightClass::Plain,
      .name = "plain",
      .bytesPerUnit = { 992, 1'157 },
      .measuredBy =
          "chains of arithmetic, branches, ifs, loops, selects, global accesses, memory.size, table.size and "
          "ref.func" },
    { .weightClass = CompileWeightClass::SwitchLabel,
      .name = "br_table label",
      .bytesPerUnit = { 309, 291 },
      .measuredBy = "br_tables of 1'000 labels, and one of 16'384" },
    { .weightClass = CompileWeightClass::Local,
      .name = "declared local",
      .bytesPerUnit = { 24, 24 },
      .measuredBy = "49'000 declared locals" },
    { .weightClass = CompileWeightClass::MemoryAccess,
      .name = "memory access",
      .bytesPerUnit = { 3'585, 4'214 },
      .measuredBy = "loads and stores of a 32-bit, a 64-bit and another memory, and chained loads" },
    { .weightClass = CompileWeightClass::CheckedArithmetic,
      .name = "checked arithmetic",
      .bytesPerUnit = { 11'274, 9'825 },
      .measuredBy = "trapping and saturating conversions, divisions and remainders" },
    { .weightClass = CompileWeightClass::StubCall,
      .name = "runtime stub call",
      .bytesPerUnit = { 10'764, 8'016 },
      .measuredBy =
          "data.drop, elem.drop, memory.fill, memory.copy, memory.init, memory.grow, table.get of an import, "
          "table.set, table.fill, table.copy, table.init and table.grow" },
    { .weightClass = CompileWeightClass::Call,
      .name = "call",
      .bytesPerUnit = { 4'707, 5'690 },
      .measuredBy = "calls of none, two and twenty arguments, and return_calls of two" },
    { .weightClass = CompileWeightClass::CallIndirect,
      .name = "call_indirect",
      .bytesPerUnit = { 32'391, 39'975 },
      .measuredBy = "call_indirects of none and two arguments, and call_refs, return_call_indirects and "
                    "return_call_refs of two" },
    { .weightClass = CompileWeightClass::BitCount,
      .name = "bit count",
      .bytesPerUnit = { 1'640, 1'157 },
      .measuredBy = "popcnt, clz and ctz without POPCNT, LZCNT and BMI1" },
    { .weightClass = CompileWeightClass::FloatOperation,
      .name = "float operation",
      .bytesPerUnit = { 3'774, 2'588 },
      .measuredBy = "f32 and f64 arithmetic, minima, maxima and signs, and unsigned conversions to floats" },
    { .weightClass = CompileWeightClass::FloatRounding,
      .name = "float rounding",
      .bytesPerUnit = { 8'712, 2'996 },
      .measuredBy = "f32 and f64 ceil, floor, trunc and nearest without SSE4.1" },
    { .weightClass = CompileWeightClass::Parameter,
      .name = "parameter",
      .bytesPerUnit = { 963, 986 },
      .measuredBy = "functions of 1'000 parameters, with and without a call" },
    { .weightClass = CompileWeightClass::ReferenceCheck,
      .name = "reference check",
      .bytesPerUnit = { 3'359, 1'353 },
      .measuredBy = "br_on_null and ref.as_non_null of a global" },
    { .weightClass = CompileWeightClass::CallArgument,
      .name = "call argument",
      .bytesPerUnit = { 248, 230 },
      .measuredBy = "calls of 1'000 arguments" },
    { .weightClass = CompileWeightClass::VectorShuffle,
      .name = "vector shuffle",
      .bytesPerUnit = { 33'737, 486 },
      .measuredBy = "4'096 distinct i8x16.shuffles of two operands, on x86-64 without SSSE3" },
    // The SIMD classes' weights are twice their most measured, not half again: a margin for the toolchains
    // they were not measured under (docs/compiler.md).
    { .weightClass = CompileWeightClass::VectorOperation,
      .name = "vector operation",
      .bytesPerUnit = { 4'742, 4'328 },
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3" },
    { .weightClass = CompileWeightClass::VectorSequence,
      .name = "vector sequence",
      .bytesPerUnit = { 12'582, 11'906 },
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3" },
    { .weightClass = CompileWeightClass::LongVectorSequence,
      .name = "long vector sequence",
      .bytesPerUnit = { 25'200, 3'736 },
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3" },
    { .weightClass = CompileWeightClass::VectorRounding,
      .name = "vector rounding",
      .bytesPerUnit = { 41'260, 6'034 },
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSE4.1" },
    { .weightClass = CompileWeightClass::VectorMemoryAccess,
      .name = "vector memory access",
      .bytesPerUnit = { 7'794, 5'888 },
      .measuredBy = "chains of 1'024 of each SIMD load and store, on x86-64 without SSSE3" },
    { .weightClass = CompileWeightClass::GcAllocation,
      .name = "gc allocation",
      .bytesPerUnit = { 63'107, 70'728 },
      .measuredBy = "chains of 5'000 struct.new, 5'000 array.new and array.new_default of a run-time length, "
                    "and 5'000 array.new_fixed of four values" },
    { .weightClass = CompileWeightClass::GcAccess,
      .name = "gc access",
      .bytesPerUnit = { 8'604, 9'578 },
      .measuredBy = "chains of 5'000 struct.get and struct.set, and of 5'000 array.get, array.set and "
                    "array.len, of a global's object" },
    { .weightClass = CompileWeightClass::GcCast,
      .name = "gc cast",
      .bytesPerUnit = { 34'644, 37'070 },
      .measuredBy = "chains of 5'000 ref.test and ref.cast, and of 5'000 br_on_cast and br_on_cast_fail, of "
                    "an anyref global" },
});

namespace detail
{
    /// Whether CompileWeights holds one row per CompileWeightClass, at its enumerator's index.
    [[nodiscard]] consteval bool compileWeightsAreComplete() noexcept
    {
        auto index = std::size_t { 0 };
        for (auto const& row: CompileWeights)
            if (static_cast<std::size_t>(row.weightClass) != index++)
                return false;
        return index == static_cast<std::size_t>(LastCompileWeightClass) + 1;
    }
} // namespace detail

static_assert(detail::compileWeightsAreComplete(),
              "CompileWeights must hold one row per CompileWeightClass, at the index of its enumerator");

/// A weight a class's units reserve in place of their column's on one architecture whose target has a set of
/// CPU features: a class whose lowering takes a sequence of its own without them is measured without them
/// (CompileWeights), and this row is what its units cost with them.
struct CompileWeightWithFeature
{
    CompileWeightClass weightClass;     ///< The class.
    machine::Architecture architecture; ///< The architecture whose column it replaces.
    /// The features the target must have, all of them: an x86-64 SIMD tier's (x86_64::SimdTierTable), each
    /// with what the tiers below it have, as every CPU of the tier does.
    machine::CpuFeatures features;
    std::string_view featuresName; ///< Their name, as docs/compiler.md publishes it: the tier's.
    uint64_t bytesPerUnit;         ///< The bytes a unit of the class reserves there (published).
    std::string_view measuredBy;   ///< What it was measured on.
};

namespace detail
{
    // The x86-64 SIMD tiers CompileWeightsWithFeature's rows name, as x86_64::SimdTierTable holds them
    // (Compiler.featureWeightsAreSimdTiers): each with the features of the tiers below it.
    /// x86-64's SSSE3 tier.
    inline constexpr auto Ssse3Tier = machine::CpuFeatures {}.with(machine::CpuFeature::Ssse3);
    /// x86-64's SSE4.1 tier.
    inline constexpr auto Sse41Tier = Ssse3Tier.with(machine::CpuFeature::Sse41);
    /// x86-64's AVX2 tier, FMA included.
    inline constexpr auto Avx2Tier = Sse41Tier.with(machine::CpuFeature::Sse42)
                                         .with(machine::CpuFeature::Avx)
                                         .with(machine::CpuFeature::Avx2)
                                         .with(machine::CpuFeature::Fma);
    /// x86-64's full AVX-512 tier: F, VL, BW and DQ, VBMI, BITALG and VNNI.
    inline constexpr auto Avx512FullTier = Avx2Tier.with(machine::CpuFeature::Avx512F)
                                               .with(machine::CpuFeature::Avx512Vl)
                                               .with(machine::CpuFeature::Avx512Bw)
                                               .with(machine::CpuFeature::Avx512Dq)
                                               .with(machine::CpuFeature::Avx512Vbmi)
                                               .with(machine::CpuFeature::Avx512Bitalg)
                                               .with(machine::CpuFeature::Avx512Vnni);
} // namespace detail

/// The weights that replace a column's with a set of CPU features, measured by
/// Hostile.eachFeatureWeightStaysWithinItsWeight as CompileWeights are, the class's probes compiled with the
/// features. A class's weight on a target is the least of its column's and those of the rows whose features
/// the target has (compileWeightOf()); Hostile.everyVectorOpcodeStaysWithinItsWeight measures that weight at
/// every x86-64 SIMD tier, so that a tier with more features never costs more than a row of fewer.
inline constexpr auto CompileWeightsWithFeature = std::to_array<CompileWeightWithFeature>({
    { .weightClass = CompileWeightClass::VectorShuffle,
      .architecture = machine::Architecture::X64,
      .features = detail::Ssse3Tier,
      .featuresName = "SSSE3",
      .bytesPerUnit = 3'354,
      .measuredBy = "4'096 distinct i8x16.shuffles of two operands, with SSSE3's pshufb" },
    { .weightClass = CompileWeightClass::LongVectorSequence,
      .architecture = machine::Architecture::X64,
      .features = detail::Avx2Tier,
      .featuresName = "AVX2",
      .bytesPerUnit = 18'678,
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, with AVX2 and FMA" },
    { .weightClass = CompileWeightClass::LongVectorSequence,
      .architecture = machine::Architecture::X64,
      .features = detail::Avx512FullTier,
      .featuresName = "AVX-512 full",
      .bytesPerUnit = 13'654,
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, with AVX-512, VBMI, BITALG and VNNI" },
    { .weightClass = CompileWeightClass::VectorRounding,
      .architecture = machine::Architecture::X64,
      .features = detail::Sse41Tier,
      .featuresName = "SSE4.1",
      .bytesPerUnit = 11'718,
      .measuredBy = "chains of 1'024 of each of its SIMD opcodes, with SSE4.1's roundps and roundpd" },
    { .weightClass = CompileWeightClass::VectorMemoryAccess,
      .architecture = machine::Architecture::X64,
      .features = detail::Avx2Tier,
      .featuresName = "AVX2",
      .bytesPerUnit = 2'304,
      .measuredBy = "chains of 1'024 of each SIMD load and store, with AVX2" },
});

/// The bytes a unit of @p weightClass reserves on @p architecture with @p features: its column's
/// (CompileWeights), or a row of CompileWeightsWithFeature whose features @p features has, the least of them.
/// @param weightClass The class.
/// @param architecture What it is compiled for.
/// @param features The target's CPU features.
/// @return The bytes.
[[nodiscard]] constexpr uint64_t compileWeightOf(CompileWeightClass weightClass,
                                                 machine::Architecture architecture,
                                                 machine::CpuFeatures features) noexcept
{
    auto bytes = CompileWeights[static_cast<std::size_t>(weightClass)]
                     .bytesPerUnit[static_cast<std::size_t>(architecture)];
    for (auto const& row: CompileWeightsWithFeature)
        if (row.weightClass == weightClass && row.architecture == architecture
            && features.containsAll(row.features))
            bytes = std::min(bytes, row.bytesPerUnit);
    return bytes;
}

/// An opcode whose instructions are neither Plain nor memory accesses, and their class.
struct CompileWeightOpcode
{
    binary::Opcode opcode;          ///< The opcode.
    CompileWeightClass weightClass; ///< Its class.
};

/// The opcodes whose class their immediate does not decide (CompileWeightImmediates): every one the compiler
/// compiles has a row, checked at build time, a Plain one included, so that no instruction of a runtime stub,
/// a call or a table reserves as Plain by omission. The other opcodes take their immediate's class: Plain, or
/// MemoryAccess for a load or a store. A SIMD opcode has a row where it costs more than its immediate's class
/// (Hostile.everyVectorOpcodeStaysWithinItsWeight measures each, row or none). An opcode the compiler does
/// not compile yet (FeatureSupport.hpp's deferred rows) is refused before its function's reservation, so it
/// needs no row until it is compiled.
inline constexpr auto CompileWeightOpcodes = std::to_array<CompileWeightOpcode>({
    { .opcode = binary::Opcode::I32DivS, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32DivU, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32RemS, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32RemU, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64DivS, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64DivU, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64RemS, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64RemU, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncF32S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncF32U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncF64S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncF64U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncF32S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncF32U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncF64S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncF64U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncSatF32S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncSatF32U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncSatF64S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I32TruncSatF64U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncSatF32S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncSatF32U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncSatF64S, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::I64TruncSatF64U, .weightClass = CompileWeightClass::CheckedArithmetic },
    { .opcode = binary::Opcode::MemoryGrow, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::MemoryFill, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::MemoryCopy, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::MemoryInit, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::DataDrop, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableGet, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableSet, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableGrow, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableFill, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableCopy, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableInit, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::ElemDrop, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TableSize, .weightClass = CompileWeightClass::Plain },
    { .opcode = binary::Opcode::MemorySize, .weightClass = CompileWeightClass::Plain },
    { .opcode = binary::Opcode::RefFunc, .weightClass = CompileWeightClass::Plain },
    { .opcode = binary::Opcode::Call, .weightClass = CompileWeightClass::Call },
    { .opcode = binary::Opcode::CallIndirect, .weightClass = CompileWeightClass::CallIndirect },
    { .opcode = binary::Opcode::CallRef, .weightClass = CompileWeightClass::CallIndirect },
    // A tail call reserves as its call does: the same arguments, checks and dispatch, a frame's release in
    // place of the result's reload (P5b Decision D7).
    { .opcode = binary::Opcode::ReturnCall, .weightClass = CompileWeightClass::Call },
    { .opcode = binary::Opcode::ReturnCallIndirect, .weightClass = CompileWeightClass::CallIndirect },
    { .opcode = binary::Opcode::ReturnCallRef, .weightClass = CompileWeightClass::CallIndirect },
    { .opcode = binary::Opcode::RefAsNonNull, .weightClass = CompileWeightClass::ReferenceCheck },
    { .opcode = binary::Opcode::BrOnNull, .weightClass = CompileWeightClass::ReferenceCheck },
    { .opcode = binary::Opcode::BrOnNonNull, .weightClass = CompileWeightClass::ReferenceCheck },
    // A throw reserves as a stub call does: its payload stored to the host scratch, then the Throw or
    // ThrowReference stub (P5b Decision D15). A try_table's own code is a block's. The landing pads its
    // clauses give each call inside it, and each safepoint's roots, reserve nothing of their own yet: they
    // draw on the rest of the budget past the function's bound, as any work past it does, bounded by
    // CompileLimits::maxExceptionEdges and maxStackMapSlots (Hostile.tenThousandCallsInDeepHandlers and
    // Hostile.fiftyThousandExnrefLocalsAcrossCalls measure how far past the bound they go).
    { .opcode = binary::Opcode::Throw, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::ThrowRef, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::TryTable, .weightClass = CompileWeightClass::Plain },
    // Garbage collection (P20b Task 26): an allocation, a field's or an element's access and a cast each a
    // class of its own; a bulk array instruction is a stub call through the host scratch, as table.fill is.
    { .opcode = binary::Opcode::StructNew, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::StructNewDefault, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::ArrayNew, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::ArrayNewDefault, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::ArrayNewFixed, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::ArrayNewData, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::ArrayNewElem, .weightClass = CompileWeightClass::GcAllocation },
    { .opcode = binary::Opcode::StructGet, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::StructGetS, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::StructGetU, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::StructSet, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArrayGet, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArrayGetS, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArrayGetU, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArraySet, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArrayLen, .weightClass = CompileWeightClass::GcAccess },
    { .opcode = binary::Opcode::ArrayFill, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::ArrayCopy, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::ArrayInitData, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::ArrayInitElem, .weightClass = CompileWeightClass::StubCall },
    { .opcode = binary::Opcode::RefTest, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::RefTestNull, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::RefCast, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::RefCastNull, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::BrOnCast, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::BrOnCastFail, .weightClass = CompileWeightClass::GcCast },
    { .opcode = binary::Opcode::I32Popcnt, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::I64Popcnt, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::I32Clz, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::I64Clz, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::I32Ctz, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::I64Ctz, .weightClass = CompileWeightClass::BitCount },
    { .opcode = binary::Opcode::F32Add, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Sub, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Mul, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Div, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Sqrt, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Min, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Max, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Abs, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Neg, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Copysign, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Add, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Sub, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Mul, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Div, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Sqrt, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Min, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Max, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Abs, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Neg, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64Copysign, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32DemoteF64, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64PromoteF32, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32ConvertI32U, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32ConvertI64U, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64ConvertI32U, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F64ConvertI64U, .weightClass = CompileWeightClass::FloatOperation },
    { .opcode = binary::Opcode::F32Ceil, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F32Floor, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F32Trunc, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F32Nearest, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F64Ceil, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F64Floor, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F64Trunc, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::F64Nearest, .weightClass = CompileWeightClass::FloatRounding },
    { .opcode = binary::Opcode::I8x16Shuffle, .weightClass = CompileWeightClass::VectorShuffle },
    // The SIMD opcodes of more than Plain's cost, each in the class of the rows of its cost (#303); a SIMD
    // opcode without a row reserves as Plain, which Hostile.everyVectorOpcodeStaysWithinItsWeight measures it
    // within.
    { .opcode = binary::Opcode::I8x16Swizzle, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I8x16Popcnt, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4ExtaddPairwiseI16x8U,
      .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I16x8NarrowI32x4U, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I64x2LeS, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I64x2GeS, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4Min, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4Max, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2Min, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2Max, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4TruncSatF32x4U, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4TruncSatF64x2UZero,
      .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I8x16RelaxedSwizzle, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4U,
      .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2UZero,
      .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4RelaxedMadd, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4RelaxedNmadd, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2RelaxedMadd, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2RelaxedNmadd, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4RelaxedMin, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F32x4RelaxedMax, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2RelaxedMin, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::F64x2RelaxedMax, .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::I32x4RelaxedDotI8x16I7x16AddS,
      .weightClass = CompileWeightClass::LongVectorSequence },
    { .opcode = binary::Opcode::V128Const, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4Splat, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2Splat, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F32x4Splat, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F64x2Splat, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtractLaneU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ReplaceLane, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ReplaceLane, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F32x4ExtractLane, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F32x4ReplaceLane, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F64x2ExtractLane, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16Ne, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16LtU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16GtU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16LeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16LeU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16GeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16GeU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8Ne, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8LeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8LeU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8GeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8GeU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4Ne, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4LeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4GeS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::V128Not, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::V128Bitselect, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16Neg, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16MinS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16MaxS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtaddPairwiseI16x8S,
      .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8Neg, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtendLowI8x16S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtendHighI8x16S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtendLowI8x16U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtendHighI8x16U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8Shl, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ShrS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ShrU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8MinU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8MaxU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtmulLowI8x16U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8ExtmulHighI8x16U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4Neg, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtendLowI16x8S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtendHighI16x8S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtendLowI16x8U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtendHighI16x8U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4Shl, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ShrS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ShrU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4MinS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4MaxS, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4DotI16x8S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtmulLowI16x8S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtmulHighI16x8S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtmulLowI16x8U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4ExtmulHighI16x8U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2Neg, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtendLowI32x4S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtendHighI32x4S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtendLowI32x4U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtendHighI32x4U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2Shl, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ShrU, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2Eq, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtmulLowI32x4U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2ExtmulHighI32x4U, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F32x4ConvertI32x4S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::F64x2ConvertLowI32x4S, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I8x16RelaxedLaneselect, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I16x8RelaxedLaneselect, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I32x4RelaxedLaneselect, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::I64x2RelaxedLaneselect, .weightClass = CompileWeightClass::VectorOperation },
    { .opcode = binary::Opcode::V128Load, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load8x8S, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load8x8U, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load16x4S, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load16x4U, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load32x2S, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load32x2U, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load8Splat, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load16Splat, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load32Splat, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load64Splat, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Store, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load8Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load16Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load32Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load64Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Store8Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Store16Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Store32Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Store64Lane, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load32Zero, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::V128Load64Zero, .weightClass = CompileWeightClass::VectorMemoryAccess },
    { .opcode = binary::Opcode::I8x16Splat, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8Splat, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16ExtractLaneS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16ExtractLaneU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16ReplaceLane, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8ExtractLaneS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4ExtractLane, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2ExtractLane, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8LtU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8GtU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4LtU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4GtU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4LeU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4GeU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::V128AnyTrue, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4DemoteF64x2Zero, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2PromoteLowF32x4, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16AllTrue, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16Bitmask, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16Shl, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16ShrS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I8x16ShrU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8ExtaddPairwiseI8x16S,
      .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8ExtaddPairwiseI8x16U,
      .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8Q15mulrSatS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8AllTrue, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8Bitmask, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8ExtmulLowI8x16S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8ExtmulHighI8x16S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4AllTrue, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4Bitmask, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4Mul, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4MinU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4MaxU, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2AllTrue, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2Bitmask, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2ShrS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2Mul, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2Ne, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2LtS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2GtS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2ExtmulLowI32x4S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I64x2ExtmulHighI32x4S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Neg, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Sqrt, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Add, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Sub, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Mul, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Div, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Abs, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Neg, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Sqrt, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Add, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Sub, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Mul, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2Div, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4TruncSatF32x4S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4ConvertI32x4U, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4TruncSatF64x2SZero, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F64x2ConvertLowI32x4U, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF32x4S, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I32x4RelaxedTruncF64x2SZero,
      .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8RelaxedQ15mulrS, .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::I16x8RelaxedDotI8x16I7x16S,
      .weightClass = CompileWeightClass::VectorSequence },
    { .opcode = binary::Opcode::F32x4Ceil, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F32x4Floor, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F32x4Trunc, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F32x4Nearest, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F64x2Ceil, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F64x2Floor, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F64x2Trunc, .weightClass = CompileWeightClass::VectorRounding },
    { .opcode = binary::Opcode::F64x2Nearest, .weightClass = CompileWeightClass::VectorRounding },
});

/// How an opcode's immediate decides its weight class, when CompileWeightOpcodes has no row for it.
enum class ImmediateWeight : uint8_t
{
    NeedsRow,     ///< It does not: the immediate names a function, a table, a segment, a memory, a type or a
                  ///< tag, whose instructions call, call a stub or read the context, each its own cost.
    Plain,        ///< Plain: numerics, locals, globals, branches, constants.
    MemoryAccess, ///< MemoryAccess: a memory argument, a load or a store.
};

/// One row of CompileWeightImmediates.
struct CompileWeightImmediate
{
    binary::ImmediateKind immediate; ///< The immediate; equal to the row's index.
    ImmediateWeight weight;          ///< How it decides its opcodes' class.
};

/// Every binary::ImmediateKind and how it decides its opcodes' weight class, in enumerator order.
inline constexpr auto CompileWeightImmediates = std::to_array<CompileWeightImmediate>({
    { .immediate = binary::ImmediateKind::None, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::BlockType, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::LabelIndex, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::LabelTable, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::FunctionIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::CallIndirect, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TypeIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TagIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TryTable, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::LocalIndex, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::GlobalIndex, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::TableIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TableCopy, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TableInit, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::ElemIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::MemArg, .weight = ImmediateWeight::MemoryAccess },
    { .immediate = binary::ImmediateKind::MemoryIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::MemoryCopy, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::MemoryInit, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::DataIndex, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::I32Const, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::I64Const, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::F32Const, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::F64Const, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::HeapType, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::SelectTypes, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::V128Const, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::Shuffle, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::LaneIndex, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::MemArgLane, .weight = ImmediateWeight::MemoryAccess },
    { .immediate = binary::ImmediateKind::ReservedByte, .weight = ImmediateWeight::Plain },
    { .immediate = binary::ImmediateKind::TypeField, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TypeLength, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TypeData, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TypeElement, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::TypeType, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::HeapTypeNullable, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::HeapTypeNonNull, .weight = ImmediateWeight::NeedsRow },
    { .immediate = binary::ImmediateKind::CastBranch, .weight = ImmediateWeight::NeedsRow },
});

/// The weight class of @p opcode's instructions: its CompileWeightOpcodes row's; else its immediate's
/// (CompileWeightImmediates): MemoryAccess for a load or a store, Plain otherwise.
/// @param opcode The opcode.
/// @return Its class.
[[nodiscard]] CompileWeightClass classOf(binary::Opcode opcode) noexcept;

/// The compile memory a function reserves beyond its units' weights: what any function takes, however small
/// its body, and what its arena's last chunk may hold unused (published). Per architecture, the most any
/// function of the spec selftests allocated past its units' weights (x86-64: 125'236 bytes, call.0.wasm's
/// function 76; arm64: 107'763 bytes), with half again of headroom (docs/compiler.md).
inline constexpr auto CompileFunctionOverheadBytes = PerArchitecture { 187'854, 161'645 };

/// The compile memory each live-in entry liveness finds reserves past its function's reservation (published):
/// the entry, as found and as stored by block, the ranges and the edge moves it becomes, which a reservation
/// linear in the body cannot bound (ILiveInCharge). The most measured per entry past its function's bound
/// (14 bytes, Hostile.liveInEntriesStayWithinTheReservation.*), with half again of headroom
/// (docs/compiler.md).
inline constexpr uint64_t CompileLiveInEntryBytes = 21;

/// How many arguments @p function's calls pass, over all of them: for each call of any form (call,
/// call_indirect, call_ref and their return_ forms, the opcodes of the Call and CallIndirect classes), its
/// callee type's parameters. Its units of CompileWeightClass::CallArgument.
/// @param index The index of the module that holds @p function.
/// @param function The function, as decoded (and validated: each call names a function or a type).
/// @return The count.
[[nodiscard]] uint64_t callArgumentsOf(translation::ModuleIndex const& index,
                                       binary::Function const& function) noexcept;

/// The bound @p function reserves before any of its work, compiled for @p architecture: the sum of its units'
/// weights (CompileWeights), its type's parameters and its calls' arguments among them, and
/// CompileFunctionOverheadBytes, that architecture's columns. Its liveness reserves more as it finds its
/// live-in entries (CompileLiveInEntryBytes each).
/// @param index The index of the module that holds @p function, whose types name the function's (checked:
///              its type index is one of them).
/// @param function The function, as decoded.
/// @param architecture What it is compiled for.
/// @param features The target's CPU features, which pick a class's weight (compileWeightOf()).
/// @return The bytes.
[[nodiscard]] uint64_t compileReservationOf(translation::ModuleIndex const& index,
                                            binary::Function const& function,
                                            machine::Architecture architecture,
                                            machine::CpuFeatures features) noexcept;

/// compileReservationOf() for a caller without @p module's index (a test): builds one first, from the heap.
/// @param module The module that holds @p function.
/// @param function The function, as decoded.
/// @param architecture What it is compiled for.
/// @param features The target's CPU features.
/// @return The bytes.
[[nodiscard]] uint64_t compileReservationOf(binary::Module const& module,
                                            binary::Function const& function,
                                            machine::Architecture architecture,
                                            machine::CpuFeatures features);

/// One architecture's code expansion: what derives a function's code cap from its shape (artifactCapOf()).
struct ArtifactExpansionRow
{
    machine::Architecture architecture; ///< The architecture; equal to the row's index.
    std::string_view name;              ///< Its name, as docs/compiler.md publishes it.
    uint32_t bytesPerUnit;              ///< The code each body unit (binary::bodyUnits()) is allowed.
    /// The code each parameter, result and declared local is allowed: what an entry adapter moves, the
    /// prologue zeroes and a frame spills per value, which no body unit pays for.
    uint32_t bytesPerLocal;
};

/// Every architecture's expansion. x86-64's is what was measured, by half again: 275 bytes per unit at most
/// over the compile fuzzer's generated functions (P6 Task 14's inputs, tests/fuzz/regressions/compile) and
/// the spec suite, and 23 bytes per value on a function of 1'000 parameters re-entering through a host
/// import, its entry adapter included (docs/compiler.md). arm64's is x86-64's, doubled for its fixed
/// four-byte instructions: over the spec suite arm64's code per body unit stays below x86-64's (at most 336
/// bytes against 532, 2026-12-02), so the doubling bounds it; the compile fuzzer's corpus, which x86-64's
/// was measured on, is yet to be measured for arm64.
inline constexpr auto ArtifactExpansionTable = std::to_array<ArtifactExpansionRow>({
    { .architecture = machine::Architecture::X64,
      .name = "x86-64",
      .bytesPerUnit = 416,
      .bytesPerLocal = 36 },
    { .architecture = machine::Architecture::Arm64,
      .name = "arm64",
      .bytesPerUnit = 832,
      .bytesPerLocal = 72 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ArtifactExpansionTable)
            if (static_cast<std::size_t>(row.architecture) != index++)
                return false;
        return index == static_cast<std::size_t>(machine::Architecture::Arm64) + 1;
    }(),
    "ArtifactExpansionTable must hold one row per Architecture, at the index of its enumerator");

/// What a function's code cap is derived from.
struct ArtifactShape
{
    uint64_t bodyUnits = 0; ///< Its body's units (binary::bodyUnits()).
    uint64_t locals = 0;    ///< Its parameters, its results and its declared locals.
    /// The guest memory accesses translation counted in it (translation::memoryAccessesOf()), each allowed
    /// a fault site past the derived cap; artifactShapeOf() leaves it 0, as only translation counts it.
    uint64_t memoryAccesses = 0;
    /// Its safepoints' stack-map entries and their slots, each record charged to its function and allowed
    /// past the derived cap (P5b Decision D22: StackMapEntryBytes and StackMapSlotBytes each); 0 for a
    /// function without safepoints.
    uint64_t stackMapEntries = 0;
    uint64_t stackMapSlots = 0; ///< The slots of those entries.
};

/// The shape of the function of @p codeIndex in @p module.
/// @param module The module.
/// @param codeIndex The function's index in its code section.
/// @return Its shape.
[[nodiscard]] ArtifactShape artifactShapeOf(binary::Module const& module, uint32_t codeIndex) noexcept;

/// The cap on the code of a function of @p shape and its entry adapter on @p architecture:
/// min(artifactBytesCeiling, max(artifactBytesFloor, bytesPerUnit × body units + bytesPerLocal × locals))
/// (ArtifactExpansionTable), and artifactBytesPerMemoryAccess × its memory accesses past that, for the fault
/// sites they may record (sizeof(FaultSite) each, guard-page mode only): the same in either bounds mode.
/// The empty shape's is the entry trampoline's.
/// @param limits The caps.
/// @param architecture The target's architecture.
/// @param shape The function's shape (artifactShapeOf()).
/// @return The bytes.
[[nodiscard]] uint64_t artifactCapOf(CompileLimits const& limits,
                                     machine::Architecture architecture,
                                     ArtifactShape shape) noexcept;

/// The most code a module may take: what CompiledCode's 32-bit offsets address, refused ArtifactTooLarge
/// with no function named past it.
inline constexpr auto MaxModuleCodeBytes = uint64_t { std::numeric_limits<uint32_t>::max() };

/// The padding no compile counts that checkArtifactCaps() allows each function and the trampoline beyond its
/// cap: the zeros and the alignment pad before the trampoline (EntryPrefixBytes, CallTargetAlignment), after
/// the vector constant pool's alignment pad, and the unwind table's alignment pad after the last adapter.
inline constexpr auto ArtifactPaddingBytes = (uint64_t { 2 } * CallTargetAlignment) + EntryPrefixBytes;

/// Nothing while the code of every function of @p code, as P5's compile held it, is within that function's
/// own cap (artifactCapOf()): what a load of precompiled code (P8) holds decoded code to. A function's bytes
/// are its code and its entry adapter's, plus its fault sites (sizeof(FaultSite) each); its cap is derived
/// from its shape in @p module, each body unit allowed a memory access (an upper bound, as only translation
/// counts them), and ArtifactPaddingBytes for the padding no compile counts. The
/// entry trampoline has the empty shape's. The caller has proven the code's structure
/// (object::checkStructure()): the offsets are ordered, one per function of @p module, and within the code,
/// and the fault sites strictly ascending, so that a function's sites are found by binary search (O(F log S),
/// never F × S). The caps are @p code's config's limits.
/// @param code The code, its structure checked.
/// @param module The module it was compiled from.
/// @return Nothing, or ArtifactTooLarge at the first function over its cap, at none for the trampoline.
[[nodiscard]] std::expected<void, CompileError> checkArtifactCaps(CompiledCode const& code,
                                                                  binary::Module const& module) noexcept;

/// What one function of a module is selected with: everything a compile shares across its functions.
struct FunctionInput
{
    validate::ValidatedModule const& module;      ///< The module.
    translation::ModuleIndex const& index;        ///< Its index, built once per module.
    CompileConfig const& config;                  ///< How it is compiled.
    machine::ITarget const& target;               ///< What for.
    CompileCancellation const& cancellation;      ///< Polled throughout.
    std::span<uint64_t const> memoryMinimumBytes; ///< optimization::memoryMinimumBytesOf()'s.
    std::span<uint8_t const> memoryPageSizeLog2s; ///< optimization::memoryPageSizeLog2sOf()'s.
    optimization::Verification verification;      ///< When the passes verify.
    uint32_t importedFunctions = 0;               ///< The functions the module imports.
    uint32_t codeIndex = 0;                       ///< The function, by its code-section index.
    /// The module's translation::contextReloadOf(), computed once per module (P5b Decision D7).
    machine::ContextReload contextReload = machine::ContextReload::None;
    /// The module's translation::contextOnReturnOf(), computed once per module where it reloads its context;
    /// empty otherwise.
    std::span<machine::ContextOnReturn const> contextOnReturn {};
    /// The backend rows whose guard-page offer decides a GuardPages compile (machine::offersGuardPages()):
    /// the compiled backends' own table, or one a test makes (a row withholding guard pages).
    std::span<machine::TargetRow const> targetRows = machine::targetRows();
    /// The imports that are context slot accesses (translation::TranslationInput::contextSlots).
    std::span<runtime::ContextSlotImport const> contextSlots {};
};

/// What selectFunction() yields for one function.
struct SelectedFunction
{
    machine::MachineFunction function; ///< The machine function, selected.
    /// The guest memory accesses translation counted in it (translation::memoryAccessesOf()): what the
    /// artifact cap allows a fault site for.
    uint64_t memoryAccesses = 0;
    /// Its try_tables with clauses and their clauses, as translation recorded them (intermediate::Function's
    /// handlers() and catches()): what its safepoints' handler indices name in the stack maps (P5b Decision
    /// D15). Empty for a function without any.
    std::vector<HandlerRecord> handlers {};
    std::vector<CatchRecord> catches {}; ///< The handlers' clauses, each handler's in a run.
};

/// Takes one function through translation, the passes and instruction selection: what Compiler::compile()
/// runs for it before register allocation, and what a test runs to check an allocation against the function
/// as selected (registerallocation::testing::checkAssignment()).
/// @param input The function and its module's shared state.
/// @param memory What every temporary allocates from.
/// @return The selected machine function and its memory accesses; or the first compile error.
[[nodiscard]] std::expected<SelectedFunction, CompileError> selectFunction(FunctionInput const& input,
                                                                           std::pmr::memory_resource& memory);

/// Whether @p features is a set some CPU has: each of its features with every feature it implies
/// (machine::CpuFeatureImplicationTable, P5b Decision D25). A tier masked to a set without them could select
/// a row its CPU cannot run, so the compiler refuses such a target before it compiles anything.
/// @param features The target's CPU features.
/// @return Nothing; or InconsistentCpuFeatures.
[[nodiscard]] std::expected<void, CompileError> checkConsistent(machine::CpuFeatures features) noexcept;

/// Compiles validated modules into CompiledCode for one target and configuration.
///
/// A compile runs on the calling thread, inside a runtime::FloatEnvironmentScope (constant folding uses host
/// float arithmetic, so the host's rounding mode or flush-to-zero never reaches the code, I9). It refuses a
/// module that uses a feature its target does not lower yet before any function (checkModuleWithin() its
/// target's loweredFeatures(), a backend's checkModule()), then takes each function in code order:
/// cancellation polled, its body size checked (FunctionTooLarge), its bound reserved on the arena
/// (compileReservationOf()), translated, optimized (verified after each pass in a debug build, once at the
/// end in a release one), selected, allocated and encoded; the artifact's cap is checked after each function,
/// so a module whose code is too large is refused at the first function past it, not after the last.
///
/// Every allocation of a compile goes through the injected arena, so its budget bounds the whole compile's
/// peak: one function's temporaries plus the code built so far. A refusal of the arena is a CompileError
/// (BudgetExceeded or HostMemoryExhausted) naming the function it happened in; nothing of the compile stays
/// charged on the arena afterwards, however it ended.
class Compiler
{
  public:
    /// A compiler for @p config's target, which @p target generates code for.
    /// Preconditions (checked): @p target's description is @p config's, and its features are within
    /// plannedFeatures(), the features the compiler's plans compile (P5b Task 5's ruling). The bound is what
    /// is planned, not what is compiled today: a module that uses a feature not compiled yet is refused by
    /// use (checkModule(), UnsupportedFeature), never miscompiled, and an engine's features are narrowed to
    /// compiledFeatures() before it makes a Compiler, so no embedder or guest reaches code the compiler
    /// cannot produce; a configuration naming every planned feature compiles today's modules to today's
    /// bytes (Compiler.p5CorpusIsByteIdenticalAtAll). A feature a later plan adds stays out.
    /// @param config How every module is compiled.
    /// @param target The code generator; must outlive the compiler.
    /// @param arena What every allocation of a compile draws on; must outlive the compiler.
    /// @param cancellation Polled throughout a compile; must outlive the compiler.
    Compiler(CompileConfig config,
             machine::ITarget const& target,
             runtime::ICountingArena& arena,
             CompileCancellation const& cancellation);

    /// Compiles @p module, its code held in the result (a copy of the code buffer, outside the budget).
    /// @param module The module.
    /// @param contextSlots Its function imports that every instance binds to a context slot access, whose
    ///                     direct calls become that access; empty for none (Require:
    ///                     translation::areContextSlotImports()).
    /// @return Its code; or the first compile error.
    [[nodiscard]] std::expected<CompiledCode, CompileError> compile(
        validate::ValidatedModule const& module,
        std::span<runtime::ContextSlotImport const> contextSlots) const;

    /// Compiles @p module and seals its code through @p sealer straight from the code buffer, before the
    /// buffer is freed: the compile's peak stays within the budget, and the result holds no code (its
    /// CompiledCode::code is empty, codeBytes its size). @p sealer is told nothing when the compile fails.
    /// @param module The module.
    /// @param contextSlots Its imports that are context slot accesses, as compile() above takes them.
    /// @param sealer Where the code is sealed.
    /// @return Its metadata; or the first compile error.
    [[nodiscard]] std::expected<CompiledCode, CompileError> compile(
        validate::ValidatedModule const& module,
        std::span<runtime::ContextSlotImport const> contextSlots,
        ICodeSealer& sealer) const;

    /// How it compiles.
    [[nodiscard]] CompileConfig const& config() const noexcept { return _config; }

  private:
    /// Compiles @p module, sealed through @p sealer when given, else held.
    [[nodiscard]] std::expected<CompiledCode, CompileError> compileWith(
        validate::ValidatedModule const& module,
        std::span<runtime::ContextSlotImport const> contextSlots,
        ICodeSealer* sealer) const;

    CompileConfig _config;
    machine::ITarget const* _target;
    runtime::ICountingArena* _arena;
    CompileCancellation const* _cancellation;
};

} // namespace isoline::compiler
