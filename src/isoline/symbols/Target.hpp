// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/dwarf/Expression.hpp>

namespace isoline::symbols
{

/// Why a paused guest was not written to; nothing was changed.
enum class WriteError : uint8_t
{
    OutsideMemory, ///< The memory has not all of the bytes.
    NoMemory,      ///< The module has no memory.
    NoSuchValue,   ///< There is no such local, global or operand.
    NotWritable,   ///< It cannot be changed: a constant global, or an operand, which a debugger only reads.
    WrongSize,     ///< The bytes given are not as many as the value's type has.
};

/// One frame of a paused guest, as a symbol source reads and writes it: the memory and the globals of the
/// frame's instance, and the locals and operands of the frame.
///
/// It is good for as long as the guest stays paused: until debug::IDebugHandler::onStop() returns.
class IGuest: public dwarf::ITarget
{
  public:
    /// Writes memory.
    /// @param address The first byte.
    /// @param from The bytes.
    /// @return Nothing; OutsideMemory or NoMemory.
    [[nodiscard]] virtual std::expected<void, WriteError> writeMemory(uint64_t address,
                                                                      std::span<std::byte const> from) = 0;

    /// Writes a whole local or global. To change a part of one, read it first.
    /// @param space Which of them.
    /// @param index Its number, as for readWasm().
    /// @param value The value, of as many bytes as readWasm() gives for it.
    /// @return Nothing; NoSuchValue, NotWritable or WrongSize.
    [[nodiscard]] virtual std::expected<void, WriteError> writeWasm(dwarf::WasmSpace space,
                                                                    uint32_t index,
                                                                    dwarf::WasmBits const& value) = 0;

    /// The function a pointer to a function leads to. Such a pointer is an index into the table that indirect
    /// calls go through.
    /// @param tableIndex The value of the pointer.
    /// @return The address of the function's first instruction, counted as DWARF does from the start of the
    ///         code section's contents; it lies in the function, but is not its DW_AT_low_pc. Nothing for a
    ///         null element, one outside the table, and a function that is not of the frame's module.
    [[nodiscard]] virtual std::optional<uint64_t> functionAt(uint64_t tableIndex) = 0;
};

/// The physical call stack of a paused guest, as a symbol source for one module sees it: the frames the
/// engine has, the newest first, numbered as debug::PausedGuest::frames().
///
/// Several modules may share a stack, and a code location names no module. So the frames of every module but
/// the source's are here what host frames are: there, but without a location. A client with a source for each
/// module asks each one and takes a frame from the source that knows its module.
class IStack
{
  public:
    IStack() = default;
    IStack(IStack const&) = delete;
    IStack& operator=(IStack const&) = delete;
    IStack(IStack&&) = delete;
    IStack& operator=(IStack&&) = delete;
    virtual ~IStack() = default;

    /// How many frames there are.
    /// @return Their count.
    [[nodiscard]] virtual uint32_t count() const = 0;

    /// Where a frame stands.
    /// @param frame The frame. It need not be there: a guest may be paused without any
    ///              (debug::StopReason::Trap), and a client asks for the newest one, 0, all the same.
    /// @return In the newest frame the instruction it stopped before, in any other the call it is in (not the
    ///         instruction behind it); nothing for a host function's frame, for one of another module, and
    ///         from count() on.
    [[nodiscard]] virtual std::optional<debug::CodeLocation> locationOf(uint32_t frame) const = 0;

    /// What a frame's variables are read through.
    ///
    /// Precondition: locationOf() gives a location for the frame.
    /// @param frame The frame.
    /// @return The guest as that frame sees it, as long as this object lives.
    [[nodiscard]] virtual IGuest& guest(uint32_t frame) = 0;
};

} // namespace isoline::symbols
