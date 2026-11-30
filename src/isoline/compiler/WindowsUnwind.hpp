// SPDX-License-Identifier: Apache-2.0
#pragma once

// Windows' unwind tables from the frame descriptions (FrameDescription.hpp): the RUNTIME_FUNCTION entries and
// UNWIND_INFO blobs RtlAddFunctionTable registers, so that RtlVirtualUnwind (exception dispatch, debuggers,
// profilers) walks through generated frames. Pure: bytes from descriptions, deterministic, position
// independent (every address an RVA from the code's start). Each UnwindOperation's code per format is a row
// of UnwindOperationTable; this file fills the x86-64 column (the "x64 exception handling" ABI document),
// P7 Task 5 the arm64 one.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/platform/Platform.hpp>

namespace isoline::compiler
{

/// What an x64 UNWIND_CODE's OpInfo nibble carries.
enum class UnwindCodeInfo : uint8_t
{
    Register,        ///< The record's register number.
    SmallAllocation, ///< size / 8 − 1 (UWOP_ALLOC_SMALL).
    Zero,            ///< 0.
    One,             ///< 1 (UWOP_ALLOC_LARGE's 32-bit form).
};

/// One form of an operation's x64 UNWIND_CODE: its opcode, what its OpInfo carries, and the operand after it.
struct WindowsUnwindForm
{
    uint8_t opcode = 0;                         ///< The UWOP_* opcode.
    UnwindCodeInfo info = UnwindCodeInfo::Zero; ///< What OpInfo carries.
    uint8_t slots = 1;                          ///< The slots it takes: 1, 2 (a 16-bit operand) or 3 (32).
    uint32_t scale = 1;                         ///< What the record's size is divided by into the operand.
};

/// An operation's x64 code: its narrow form, and the form it takes when the scaled size does not fit 16 bits.
struct WindowsUnwindCode
{
    WindowsUnwindForm narrow {};              ///< The form while the scaled size fits.
    std::optional<WindowsUnwindForm> wide {}; ///< The form past it; none for an operation without one.
};

/// One UnwindOperation: the architecture whose prologues it describes, and its code in each Windows format.
struct UnwindOperationRow
{
    UnwindOperation operation = UnwindOperation::PushNonvolatile;      ///< The operation; equal to its index.
    std::string_view name;                                             ///< Its name, for diagnostics.
    platform::Architecture architecture = platform::Architecture::X64; ///< Whose prologues it describes.
    std::optional<WindowsUnwindCode> windowsX64 {};   ///< Its x64 UNWIND_CODE; none for arm64's.
    std::optional<WindowsUnwindCode> windowsArm64 {}; ///< Its arm64 unwind code (P7 Task 5).
};

/// Every UnwindOperation, at its enumerator's index. x64 opcodes: UWOP_PUSH_NONVOL 0, UWOP_ALLOC_LARGE 1,
/// UWOP_ALLOC_SMALL 2, UWOP_SET_FPREG 3, UWOP_SAVE_XMM128 8, UWOP_SAVE_XMM128_FAR 9.
inline constexpr auto UnwindOperationTable = std::to_array<UnwindOperationRow>({
    { .operation = UnwindOperation::PushNonvolatile,
      .name = "push-nonvolatile",
      .architecture = platform::Architecture::X64,
      .windowsX64 = WindowsUnwindCode { .narrow = { .opcode = 0, .info = UnwindCodeInfo::Register } } },
    { .operation = UnwindOperation::SetFramePointer,
      .name = "set-frame-pointer",
      .architecture = platform::Architecture::X64,
      .windowsX64 = WindowsUnwindCode { .narrow = { .opcode = 3, .info = UnwindCodeInfo::Zero } } },
    { .operation = UnwindOperation::AllocateSmall,
      .name = "allocate-small",
      .architecture = platform::Architecture::X64,
      .windowsX64 =
          WindowsUnwindCode { .narrow = { .opcode = 2, .info = UnwindCodeInfo::SmallAllocation } } },
    { .operation = UnwindOperation::AllocateLarge,
      .name = "allocate-large",
      .architecture = platform::Architecture::X64,
      .windowsX64 =
          WindowsUnwindCode {
              .narrow = { .opcode = 1, .info = UnwindCodeInfo::Zero, .slots = 2, .scale = 8 },
              .wide =
                  WindowsUnwindForm { .opcode = 1, .info = UnwindCodeInfo::One, .slots = 3, .scale = 1 } } },
    { .operation = UnwindOperation::SaveXmm128,
      .name = "save-xmm128",
      .architecture = platform::Architecture::X64,
      .windowsX64 =
          WindowsUnwindCode {
              .narrow = { .opcode = 8, .info = UnwindCodeInfo::Register, .slots = 2, .scale = 16 },
              .wide = WindowsUnwindForm { .opcode = 9,
                                          .info = UnwindCodeInfo::Register,
                                          .slots = 3,
                                          .scale = 1 } } },
    { .operation = UnwindOperation::SaveFramePointerPair,
      .name = "save-frame-pointer-pair",
      .architecture = platform::Architecture::Arm64 },
    { .operation = UnwindOperation::SaveRegisterPair,
      .name = "save-register-pair",
      .architecture = platform::Architecture::Arm64 },
    { .operation = UnwindOperation::SaveFloatPair,
      .name = "save-float-pair",
      .architecture = platform::Architecture::Arm64 },
    { .operation = UnwindOperation::AllocateStack,
      .name = "allocate-stack",
      .architecture = platform::Architecture::Arm64 },
    { .operation = UnwindOperation::SignReturnAddress,
      .name = "sign-return-address",
      .architecture = platform::Architecture::Arm64 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: UnwindOperationTable)
            if (std::to_underlying(row.operation) != index++)
                return false;
        return index == UnwindOperationCount;
    }(),
    "UnwindOperationTable holds one row per UnwindOperation, at its enumerator's index");

/// The row of @p operation.
[[nodiscard]] constexpr UnwindOperationRow const& unwindOperationRow(UnwindOperation operation) noexcept
{
    return UnwindOperationTable[std::to_underlying(operation)];
}

/// The bytes of one RUNTIME_FUNCTION entry: BeginAddress, EndAddress, UnwindData, each a 32-bit RVA.
inline constexpr auto RuntimeFunctionBytes = uint32_t { 12 };

/// The alignment of an unwind table and of each unwind blob in it (DWORD).
inline constexpr auto UnwindTableAlignment = uint32_t { 4 };

/// The largest frame-pointer offset an x64 UNWIND_INFO holds: FrameOffset × 16, a 4-bit field.
inline constexpr auto MaximumFramePointerOffset = uint32_t { 240 };

/// Which unwind table a target's code carries.
enum class UnwindTableFormat : uint8_t
{
    None,        ///< None: the frame-pointer chain serves every walker (System V, Apple).
    Windows,     ///< RUNTIME_FUNCTIONs and unwind blobs, registered through RtlAddFunctionTable.
    Unsupported, ///< One it needs and the encoder cannot write yet: the compile is refused
                 ///< (UnsupportedTarget).
};

/// The unwind table one (OperatingSystemAbi, Architecture) carries: one row of UnwindTableFormatTable.
struct UnwindTableFormatRow
{
    machine::OperatingSystemAbi abi = machine::OperatingSystemAbi::SystemV; ///< The ABI.
    machine::Architecture architecture = machine::Architecture::X64;        ///< The architecture.
    UnwindTableFormat format = UnwindTableFormat::None;                     ///< Its table.
};

/// The index of (@p abi, @p architecture) in UnwindTableFormatTable: ABIs, then architectures, in enumerator
/// order.
[[nodiscard]] constexpr std::size_t unwindTableFormatIndex(machine::OperatingSystemAbi abi,
                                                           machine::Architecture architecture) noexcept
{
    return (std::size_t { std::to_underlying(abi) } * machine::ArchitectureTable.size())
           + std::to_underlying(architecture);
}

/// Every (OperatingSystemAbi, Architecture), at unwindTableFormatIndex(): Windows x64's table is the one this
/// file writes; Windows arm64's (P7 Task 5) is not written yet, so its code is refused rather than sealed
/// without a table the system's unwinder needs.
inline constexpr auto UnwindTableFormatTable = std::to_array<UnwindTableFormatRow>({
    { .abi = machine::OperatingSystemAbi::SystemV,
      .architecture = machine::Architecture::X64,
      .format = UnwindTableFormat::None },
    { .abi = machine::OperatingSystemAbi::SystemV,
      .architecture = machine::Architecture::Arm64,
      .format = UnwindTableFormat::None },
    { .abi = machine::OperatingSystemAbi::Windows,
      .architecture = machine::Architecture::X64,
      .format = UnwindTableFormat::Windows },
    { .abi = machine::OperatingSystemAbi::Windows,
      .architecture = machine::Architecture::Arm64,
      .format = UnwindTableFormat::Unsupported },
    { .abi = machine::OperatingSystemAbi::Apple,
      .architecture = machine::Architecture::X64,
      .format = UnwindTableFormat::None },
    { .abi = machine::OperatingSystemAbi::Apple,
      .architecture = machine::Architecture::Arm64,
      .format = UnwindTableFormat::None },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: UnwindTableFormatTable)
            if (unwindTableFormatIndex(row.abi, row.architecture) != index++)
                return false;
        return index
               == unwindTableFormatIndex(machine::OperatingSystemAbi::Apple, machine::Architecture::Arm64)
                      + 1;
    }(),
    "UnwindTableFormatTable holds one row per (OperatingSystemAbi, Architecture), at its index");

/// The unwind table code for @p target carries.
[[nodiscard]] constexpr UnwindTableFormat unwindTableFormatOf(
    machine::TargetDescription const& target) noexcept
{
    return UnwindTableFormatTable[unwindTableFormatIndex(target.abi, target.architecture)].format;
}

/// The Windows unwind table of @p frames: one RUNTIME_FUNCTION per frame, in its order (Require: ascending,
/// none empty, none overlapping), then each frame's unwind blob, DWORD-aligned, the first right after the
/// last entry. Every address an RVA from the code's start, the table itself at @p tableOffset of it.
/// Require: every record's operation has a code in @p architecture's column; a frame's prologue and its
/// code count fit their bytes; at most one SetFramePointer per frame, its offset at most
/// MaximumFramePointerOffset and a multiple of 16; sizes the forms' scales divide.
/// @param architecture The format's architecture (x86-64's column; arm64's is P7 Task 5's).
/// @param frames The frame descriptions.
/// @param records Their records (FrameDescription::firstRecord, ::recordCount).
/// @param tableOffset Where the table will lie in the code (Require: a multiple of UnwindTableAlignment).
/// @return The table's bytes.
[[nodiscard]] std::vector<std::byte> encodeWindowsUnwindInfo(platform::Architecture architecture,
                                                             std::span<FrameDescription const> frames,
                                                             std::span<UnwindRecord const> records,
                                                             uint32_t tableOffset);

} // namespace isoline::compiler
