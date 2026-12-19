// SPDX-License-Identifier: Apache-2.0
#pragma once

// Windows' unwind tables from the frame descriptions (FrameDescription.hpp): the RUNTIME_FUNCTION entries and
// UNWIND_INFO blobs RtlAddFunctionTable registers, so that RtlVirtualUnwind (exception dispatch, debuggers,
// profilers) walks through generated frames. Pure: bytes from descriptions, deterministic, position
// independent (every address an RVA from the code's start). Each UnwindOperation's code per format is a row
// of UnwindOperationTable: the x64 column from the "x64 exception handling" ABI document, the arm64 one from
// "ARM64 exception handling" (full .xdata records, never packed .pdata).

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

/// Whether an arm64 unwind code's form encodes the record's register.
enum class Arm64RegisterUse : uint8_t
{
    Ignored, ///< It does not: the record's register is not looked at.
    /// It does: registerNumber − registerBase in registerBits bits (0 bits: the register must be the base).
    Field,
};

/// One form of an arm64 unwind code: a big-endian pattern of 1 to 4 bytes, the register and the scaled size
/// or-ed into it (the "ARM64 exception handling" unwind code table).
struct Arm64UnwindForm
{
    uint32_t pattern = 0; ///< Its fixed bits, as the code's bytes read big-endian.
    uint8_t bytes = 1;    ///< Its length: 1 to 4.
    Arm64RegisterUse registerUse = Arm64RegisterUse::Ignored; ///< Whether it encodes the register.
    uint8_t registerBase = 0;  ///< The register its register field counts from (x19, d8, x29).
    uint8_t registerBits = 0;  ///< The register field's width.
    uint8_t registerShift = 0; ///< The register field's lowest bit.
    uint8_t sizeBits = 0;      ///< The size field's width; 0 for a form whose size must be 0.
    uint8_t sizeShift = 0;     ///< The size field's lowest bit.
    uint32_t scale = 1;        ///< What the record's size is divided by.
    uint32_t bias = 0;         ///< What is subtracted from the scaled size (save_fplr_x's −(Z+1)·8: 1).
};

/// The most forms an arm64 code has: alloc_s, alloc_m and alloc_l.
inline constexpr auto MaximumArm64UnwindForms = std::size_t { 3 };

/// An operation's arm64 code: its forms, narrowest first; the first one the record fits is written.
struct WindowsArm64UnwindCode
{
    std::array<Arm64UnwindForm, MaximumArm64UnwindForms> forms {}; ///< The forms; formCount of them used.
    uint8_t formCount = 1;                                         ///< How many forms it has.
};

/// One UnwindOperation: its code in each Windows format, none for the other architecture's operations.
struct UnwindOperationRow
{
    UnwindOperation operation = UnwindOperation::PushNonvolatile; ///< The operation; equal to its index.
    std::string_view name;                                        ///< Its name, for diagnostics.
    std::optional<WindowsUnwindCode> windowsX64 {};               ///< Its x64 UNWIND_CODE.
    std::optional<WindowsArm64UnwindCode> windowsArm64 {};        ///< Its arm64 unwind code.
};

/// arm64's fixed unwind codes: end, end_c (a phantom prologue follows: the frame was built before the range)
/// and nop (a prologue instruction without an effect on the frame; also the code array's padding).
inline constexpr auto Arm64UnwindEnd = std::byte { 0xe4 };
inline constexpr auto Arm64UnwindEndChained = std::byte { 0xe5 };
inline constexpr auto Arm64UnwindNop = std::byte { 0xe3 };

/// Every UnwindOperation, at its enumerator's index. x64 opcodes: UWOP_PUSH_NONVOL 0, UWOP_ALLOC_LARGE 1,
/// UWOP_ALLOC_SMALL 2, UWOP_SET_FPREG 3, UWOP_SAVE_XMM128 8, UWOP_SAVE_XMM128_FAR 9. arm64 codes: save_fplr_x
/// 10zzzzzz, set_fp 11100001, add_fp 11100010'xxxxxxxx, save_regp 110010xx'xxzzzzzz, save_fregp
/// 1101100x'xxzzzzzz, save_reg 110100xx'xxzzzzzz, save_freg
/// 1101110x'xxzzzzzz, alloc_s 000xxxxx, alloc_m 11000xxx'xxxxxxxx, alloc_l 11100000'x·24, pac_sign_lr
/// 11111100.
inline constexpr auto UnwindOperationTable = std::to_array<UnwindOperationRow>({
    { .operation = UnwindOperation::PushNonvolatile,
      .name = "push-nonvolatile",
      .windowsX64 = WindowsUnwindCode { .narrow = { .opcode = 0, .info = UnwindCodeInfo::Register } } },
    { .operation = UnwindOperation::SetFramePointer,
      .name = "set-frame-pointer",
      .windowsX64 = WindowsUnwindCode { .narrow = { .opcode = 3, .info = UnwindCodeInfo::Zero } },
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xe1,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 29 },
                                              Arm64UnwindForm { .pattern = 0xe200,
                                                                .bytes = 2,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 29,
                                                                .sizeBits = 8,
                                                                .scale = 8 } },
                                   .formCount = 2 } },
    { .operation = UnwindOperation::AllocateSmall,
      .name = "allocate-small",
      .windowsX64 =
          WindowsUnwindCode { .narrow = { .opcode = 2, .info = UnwindCodeInfo::SmallAllocation } } },
    { .operation = UnwindOperation::AllocateLarge,
      .name = "allocate-large",
      .windowsX64 =
          WindowsUnwindCode { .narrow = { .opcode = 1, .info = UnwindCodeInfo::Zero, .slots = 2, .scale = 8 },
                              .wide =
                                  WindowsUnwindForm {
                                      .opcode = 1, .info = UnwindCodeInfo::One, .slots = 3, .scale = 1 } } },
    { .operation = UnwindOperation::SaveXmm128,
      .name = "save-xmm128",
      .windowsX64 =
          WindowsUnwindCode {
              .narrow = { .opcode = 8, .info = UnwindCodeInfo::Register, .slots = 2, .scale = 16 },
              .wide = WindowsUnwindForm { .opcode = 9,
                                          .info = UnwindCodeInfo::Register,
                                          .slots = 3,
                                          .scale = 1 } } },
    { .operation = UnwindOperation::SaveFramePointerPair,
      .name = "save-frame-pointer-pair",
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0x80,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 29,
                                                                .sizeBits = 6,
                                                                .scale = 8,
                                                                .bias = 1 } } } },
    { .operation = UnwindOperation::SaveRegisterPair,
      .name = "save-register-pair",
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xc800,
                                                                .bytes = 2,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 19,
                                                                .registerBits = 4,
                                                                .registerShift = 6,
                                                                .sizeBits = 6,
                                                                .scale = 8 } } } },
    { .operation = UnwindOperation::SaveFloatPair,
      .name = "save-float-pair",
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xd800,
                                                                .bytes = 2,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 8,
                                                                .registerBits = 3,
                                                                .registerShift = 6,
                                                                .sizeBits = 6,
                                                                .scale = 8 } } } },
    { .operation = UnwindOperation::AllocateStack,
      .name = "allocate-stack",
      .windowsArm64 =
          WindowsArm64UnwindCode {
              .forms = { Arm64UnwindForm { .pattern = 0x00, .sizeBits = 5, .scale = 16 },
                         Arm64UnwindForm { .pattern = 0xc000, .bytes = 2, .sizeBits = 11, .scale = 16 },
                         Arm64UnwindForm {
                             .pattern = 0xe000'0000, .bytes = 4, .sizeBits = 24, .scale = 16 } },
              .formCount = 3 } },
    { .operation = UnwindOperation::SignReturnAddress,
      .name = "sign-return-address",
      .windowsArm64 = WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xfc } } } },
    { .operation = UnwindOperation::SaveRegister,
      .name = "save-register",
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xd000,
                                                                .bytes = 2,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 19,
                                                                .registerBits = 4,
                                                                .registerShift = 6,
                                                                .sizeBits = 6,
                                                                .scale = 8 } } } },
    { .operation = UnwindOperation::SaveFloat,
      .name = "save-float",
      .windowsArm64 =
          WindowsArm64UnwindCode { .forms = { Arm64UnwindForm { .pattern = 0xdc00,
                                                                .bytes = 2,
                                                                .registerUse = Arm64RegisterUse::Field,
                                                                .registerBase = 8,
                                                                .registerBits = 3,
                                                                .registerShift = 6,
                                                                .sizeBits = 6,
                                                                .scale = 8 } } } },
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

/// The alignment of an unwind table and of each unwind blob in it (DWORD).
inline constexpr auto UnwindTableAlignment = uint32_t { 4 };

/// The largest frame-pointer offset an x64 UNWIND_INFO holds: FrameOffset × 16, a 4-bit field.
inline constexpr auto MaximumFramePointerOffset = uint32_t { 240 };

/// Which unwind table a target's code carries.
enum class UnwindTableFormat : uint8_t
{
    None,    ///< None: the frame-pointer chain serves every walker (System V, Apple).
    Windows, ///< RUNTIME_FUNCTIONs and unwind blobs, registered through RtlAddFunctionTable.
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

/// Every (OperatingSystemAbi, Architecture), at unwindTableFormatIndex(): Windows carries a table on both
/// architectures, the others none.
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
      .format = UnwindTableFormat::Windows },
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

/// The arm64 code @p record takes in @p form: its pattern with the record's scaled size (and register, where
/// the form encodes one) or-ed into their fields.
/// @param form One of the record's operation's forms (WindowsArm64UnwindCode::forms).
/// @param record The record.
/// @return The code, its bytes as read big-endian; none where the record does not fit the form (a size that
/// is
///         not a whole number of its scale, below its bias or past its field; a register outside its field).
[[nodiscard]] std::optional<uint32_t> arm64UnwindCodeOf(Arm64UnwindForm const& form,
                                                        UnwindRecord const& record);

/// The Windows unwind table of @p frames: one RUNTIME_FUNCTION per frame, in its order (Require: ascending,
/// none empty, none overlapping), laid out as @p architecture's (platform::functionEntryLayoutOf()), then
/// each frame's unwind blob, DWORD-aligned, the first right after the last entry. Every address an RVA from
/// the code's start, the table itself at @p tableOffset of it. Require: every record's operation has a code
/// in @p architecture's column, in a form its register and size fit. x64: a frame's prologue and its code
/// count fit their bytes; at most one SetFramePointer per frame, its offset at most MaximumFramePointerOffset
/// and a multiple of 16. arm64: an .xdata record with no epilogue scopes (the prologue's codes undo the
/// frame from anywhere past it); each 4-byte prologue instruction maps to one code, a nop for one no record
/// names (so a record's prologueOffset is a multiple of 4); a frame whose prologue is empty (built before the
/// range) describes it as a phantom prologue after an end_c; a frame and its code fit their fields (lengths a
/// multiple of 4, at most 2^18 words; at most 255 code words).
/// @param architecture The format's architecture.
/// @param frames The frame descriptions.
/// @param records Their records (FrameDescription::firstRecord, ::recordCount).
/// @param tableOffset Where the table will lie in the code (Require: a multiple of UnwindTableAlignment).
/// @return The table's bytes.
[[nodiscard]] std::vector<std::byte> encodeWindowsUnwindInfo(platform::Architecture architecture,
                                                             std::span<FrameDescription const> frames,
                                                             std::span<UnwindRecord const> records,
                                                             uint32_t tableOffset);

} // namespace isoline::compiler
