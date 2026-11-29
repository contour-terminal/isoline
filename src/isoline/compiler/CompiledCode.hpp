// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>

namespace isoline::compiler
{

/// The bytes a module's code starts with before its first entry (CompiledCode's pad): a caller instrumented
/// by UBSan's function check reads the 8 bytes before an indirect call's target, which must lie in the
/// mapping (P7's carry: code memory keeps call targets off a region's first 16 bytes). CompiledModuleCode
/// checks every entry lies past it.
inline constexpr auto LeadingPadBytes = std::size_t { 16 };

/// A run of a module's code, by offset.
struct CodeRange
{
    uint32_t offset = 0; ///< Where it starts.
    uint32_t size = 0;   ///< How many bytes it spans.

    /// Whether both are the same run.
    [[nodiscard]] bool operator==(CodeRange const&) const = default;
};

/// A module's compiled code: the bytes Compiler::compile() generated and the metadata that runs them, made
/// once per module and shared by every instance of it in any store.
///
/// It holds no pointer and no absolute address: the code is position independent (calls within it are
/// rel32, jump tables RIP-relative, runtime addresses come through ExecutionState and InstanceContext), so
/// the same bytes run wherever they are sealed, and P8 serializes the struct as it is. Its layout, in code
/// order: a pad no entry lies in, every function of the code section, the entry trampoline with its trap
/// exit, then one entry adapter per function. Equal input and configuration give an equal CompiledCode, byte
/// for byte (Compiler.isDeterministic).
struct CompiledCode
{
    CompileConfig config;                  ///< How it was compiled: its target, mode, guard and caps.
    std::vector<std::byte> code;           ///< The code.
    std::vector<uint32_t> functionOffsets; ///< Per code index, its function's offset into code.
    std::vector<uint32_t> adapterOffsets;  ///< Per code index, its entry adapter's offset into code.
    uint32_t trampolineOffset = 0;         ///< The entry trampoline's offset into code.
    uint32_t trapExitOffset = 0;           ///< The trap exit's offset into code, within the trampoline.
    std::vector<uint64_t> frameCosts;      ///< Per code index, its frame's cost in stack values (charged).
    /// Per imported function, in import order, the host-call scratch cells a call of it takes:
    /// max(params, results), the RawValue cells a CallHost of it marshals through
    /// (ExecutionState::hostScratch).
    std::vector<uint32_t> hostScratchValues;
    /// Per code index, the stack its entry adapter takes beyond the published entry overhead
    /// (machine::ITarget::entryAdapterAreaBytes()): what an entry into it checks against the native stack
    /// limit before it calls the trampoline.
    std::vector<uint64_t> adapterAreaBytes;
    /// The runs of code that are data, not instructions (the jump tables), in offset order: what a
    /// disassembler of it skips (CodeMap.hpp).
    std::vector<CodeRange> dataRanges;

    /// Whether both are the same code with the same metadata.
    [[nodiscard]] bool operator==(CompiledCode const&) const = default;
};

} // namespace isoline::compiler
