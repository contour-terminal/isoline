// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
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
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/Translator.hpp>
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
    StubCall,     ///< An instruction a runtime stub carries out: memory.grow/fill/copy/init, data.drop and
                  ///< the table instructions.
    Call,         ///< call: the internal convention's argument and result positions, a call site.
    CallIndirect, ///< call_indirect: the bounds and signature checks, the dispatch row, the host-call path.
};

/// The last CompileWeightClass enumerator.
inline constexpr auto LastCompileWeightClass = CompileWeightClass::CallIndirect;

/// One row of the weight column: the compile memory one unit of its class reserves (published).
struct CompileWeightRow
{
    CompileWeightClass weightClass; ///< The class; equal to the row's index.
    std::string_view name;          ///< Its name, as docs/compiler.md publishes it.
    uint64_t bytesPerUnit;          ///< The bytes a unit of it reserves.
    std::string_view measuredBy; ///< What it was measured on (Hostile.eachWeightClassStaysWithinItsWeight).
};

/// The weight column, in CompileWeightClass order: each the most bytes per unit of its class any of its
/// probes was measured to allocate on its function's arena (FunctionArena), its share of the code buffer
/// included and its other units' weights taken off, with half again of headroom (docs/compiler.md, "How the
/// weights were measured"). Measuring a new opcode class is adding a row here, its opcodes to
/// CompileWeightOpcodes, and a probe to Hostile_test.cpp's weightProbes().
inline constexpr auto CompileWeights = std::to_array<CompileWeightRow>({
    { .weightClass = CompileWeightClass::Plain,
      .name = "plain",
      .bytesPerUnit = 927,
      .measuredBy = "chains of arithmetic, branches, ifs, loops, selects and global accesses" },
    { .weightClass = CompileWeightClass::SwitchLabel,
      .name = "br_table label",
      .bytesPerUnit = 192,
      .measuredBy = "br_tables of 1'000 labels" },
    { .weightClass = CompileWeightClass::Local,
      .name = "declared local",
      .bytesPerUnit = 26,
      .measuredBy = "49'000 declared locals" },
    { .weightClass = CompileWeightClass::MemoryAccess,
      .name = "memory access",
      .bytesPerUnit = 1'092,
      .measuredBy = "loads and stores of a 32-bit memory" },
    { .weightClass = CompileWeightClass::CheckedArithmetic,
      .name = "checked arithmetic",
      .bytesPerUnit = 8'123,
      .measuredBy = "trapping and saturating conversions, divisions and remainders" },
    { .weightClass = CompileWeightClass::StubCall,
      .name = "runtime stub call",
      .bytesPerUnit = 6'716,
      .measuredBy =
          "data.drop, memory.fill, memory.copy, memory.init, memory.grow, table.grow and table.get of an "
          "import" },
    { .weightClass = CompileWeightClass::Call,
      .name = "call",
      .bytesPerUnit = 4'709,
      .measuredBy = "calls of none, two and twenty arguments" },
    { .weightClass = CompileWeightClass::CallIndirect,
      .name = "call_indirect",
      .bytesPerUnit = 31'770,
      .measuredBy = "call_indirects of none and two arguments" },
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

/// An opcode whose instructions are neither Plain nor memory accesses, and their class.
struct CompileWeightOpcode
{
    binary::Opcode opcode;          ///< The opcode.
    CompileWeightClass weightClass; ///< Its class.
};

/// The opcodes of every class but Plain and MemoryAccess, which classOf() derives from the opcode table. An
/// opcode the compiler does not compile yet (FeatureSupport.hpp's deferred rows) is refused before its
/// function's reservation, so it needs no row until it is compiled.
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
    { .opcode = binary::Opcode::Call, .weightClass = CompileWeightClass::Call },
    { .opcode = binary::Opcode::CallIndirect, .weightClass = CompileWeightClass::CallIndirect },
});

/// The weight class of @p opcode's instructions: its CompileWeightOpcodes row's; MemoryAccess for a load or a
/// store (its immediate a memory argument, binary::ImmediateKind::MemArg or MemArgLane); Plain otherwise.
/// @param opcode The opcode.
/// @return Its class.
[[nodiscard]] CompileWeightClass classOf(binary::Opcode opcode) noexcept;

/// The compile memory a function reserves beyond its units' weights: what any function takes, however small
/// its body, and what its arena's last chunk may hold unused (published). The most any function of the spec
/// selftests allocated past its units' weights (125'236 bytes, call.0.wasm's function 76), with half
/// again of headroom (docs/compiler.md).
inline constexpr uint64_t CompileFunctionOverheadBytes = 187'854;

/// The bound @p function reserves before any of its work: the sum of its units' weights (CompileWeights) and
/// CompileFunctionOverheadBytes.
/// @param function The function, as decoded.
/// @return The bytes.
[[nodiscard]] uint64_t compileReservationOf(binary::Function const& function) noexcept;

/// The cap on a module's code: max(artifactBytesFloor, artifactBytesPerModuleByte × @p sourceBytes +
/// artifactBytesPerFunction × @p functions + artifactBytesPerSwitchTarget × @p switchTargets), and never past
/// what a 32-bit code offset addresses (CompiledCode's offsets).
/// @param limits The caps.
/// @param sourceBytes The module's size (validate::ValidatedModule::sourceBytes()).
/// @param functions The functions of its code section.
/// @param switchTargets The labels of all its br_tables, each one's default included.
/// @return The bytes.
[[nodiscard]] uint64_t artifactCapOf(CompileLimits const& limits,
                                     uint64_t sourceBytes,
                                     uint64_t functions,
                                     uint64_t switchTargets) noexcept;

/// What one function of a module is selected with: everything a compile shares across its functions.
struct FunctionInput
{
    validate::ValidatedModule const& module;      ///< The module.
    translation::ModuleIndex const& index;        ///< Its index, built once per module.
    CompileConfig const& config;                  ///< How it is compiled.
    machine::ITarget const& target;               ///< What for.
    CompileCancellation const& cancellation;      ///< Polled throughout.
    std::span<uint64_t const> memoryMinimumBytes; ///< optimization::memoryMinimumBytesOf()'s.
    optimization::Verification verification;      ///< When the passes verify.
    uint32_t importedFunctions = 0;               ///< The functions the module imports.
    uint32_t codeIndex = 0;                       ///< The function, by its code-section index.
};

/// Takes one function through translation, the passes and instruction selection: what Compiler::compile()
/// runs for it before register allocation, and what a test runs to check an allocation against the function
/// as selected (registerallocation::testing::checkAssignment()).
/// @param input The function and its module's shared state.
/// @param memory What every temporary allocates from.
/// @return The selected machine function; or the first compile error.
[[nodiscard]] std::expected<machine::MachineFunction, CompileError> selectFunction(
    FunctionInput const& input, std::pmr::memory_resource& memory);

/// Compiles validated modules into CompiledCode for one target and configuration.
///
/// A compile runs on the calling thread, inside a runtime::FloatEnvironmentScope (constant folding uses host
/// float arithmetic, so the host's rounding mode or flush-to-zero never reaches the code, I9). It refuses a
/// module that uses a deferred feature before any function (checkModule()), then takes each function in code
/// order: cancellation polled, its body size checked (FunctionTooLarge), its bound reserved on the arena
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
    /// Precondition (checked): @p target's description is @p config's.
    /// @param config How every module is compiled.
    /// @param target The code generator; must outlive the compiler.
    /// @param arena What every allocation of a compile draws on; must outlive the compiler.
    /// @param cancellation Polled throughout a compile; must outlive the compiler.
    Compiler(CompileConfig config,
             machine::ITarget const& target,
             runtime::ICountingArena& arena,
             CompileCancellation const& cancellation);

    /// Compiles @p module.
    /// @param module The module.
    /// @return Its code; or the first compile error.
    [[nodiscard]] std::expected<CompiledCode, CompileError> compile(
        validate::ValidatedModule const& module) const;

    /// How it compiles.
    [[nodiscard]] CompileConfig const& config() const noexcept { return _config; }

  private:
    CompileConfig _config;
    machine::ITarget const* _target;
    runtime::ICountingArena* _arena;
    CompileCancellation const* _cancellation;
};

} // namespace isoline::compiler
