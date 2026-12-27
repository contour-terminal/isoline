// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>

namespace isoline::symbols
{

/// The largest value of WebAssembly, a vector, in bytes.
inline constexpr auto WasmValueSize = std::size_t { 16 };

/// Where a paused function keeps a value outside of memory.
enum class WasmSpace : uint8_t
{
    Local,   ///< A local, parameters first.
    Global,  ///< A global of the module.
    Operand, ///< A value on the operand stack of the function, counted from the bottom.
};

/// A Wasm value.
struct WasmBits
{
    std::array<std::byte, WasmValueSize> bytes {}; ///< The value, little endian, from the first byte on.
    uint8_t size = 0;                              ///< How many bytes it has: those of its type.
};

/// What a value of the machine is: a number or a vector by its type, a reference by what it refers to.
enum class WasmValueKind : uint8_t
{
    I32,
    I64,
    F32,
    F64,
    V128,
    Null,      ///< A reference to nothing.
    Function,  ///< A reference to a function.
    Host,      ///< A reference to something of the embedder's (externref).
    Exception, ///< A reference to an exception.
    Struct,    ///< A reference to a struct.
    Array,     ///< A reference to an array.
    I31,       ///< A reference that is a number of 31 bits itself.
};

/// The last WasmValueKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastWasmValueKind = WasmValueKind::I31;

/// A value as the machine has it, copied: nothing in it leads to the guest's object, so that it may be kept
/// when the guest goes on.
struct WasmValue
{
    WasmValueKind kind = WasmValueKind::Null; ///< What it is.
    WasmBits bits {};                         ///< That of a number or a vector; of size 0 for a reference.
};

/// Why the values that IGuest::wasmValues() gives end.
enum class WasmValuesEnd : uint8_t
{
    NotReadable, ///< Those behind them are there, or may be, but cannot be read.
    Complete,    ///< There are no more.
    More,        ///< There are more: ask for those behind these.
};

/// Some values of a space, one behind the other.
struct WasmValues
{
    std::vector<WasmValue> values {};               ///< The values.
    WasmValuesEnd end = WasmValuesEnd::NotReadable; ///< Why there are no more of them.
};

/// The most values that IGuest::wasmValues() gives at once.
inline constexpr auto MostWasmValues = uint32_t { 1000 };

/// Why memory cannot be read.
enum class ReadError : uint8_t
{
    OutsideMemory, ///< The memory has not all of the bytes.
    NoMemory,      ///< The module has no memory.
};

/// Why a paused guest was not written to; nothing was changed.
enum class WriteError : uint8_t
{
    OutsideMemory, ///< The memory has not all of the bytes.
    NoMemory,      ///< The module has no memory.
    NoSuchValue,   ///< There is no such local, global or operand.
    NotWritable,   ///< It cannot be changed: a constant global, or an operand, which a debugger only reads.
    WrongSize,     ///< The bytes given are not as many as the value's type has.
    ReadOnly,      ///< Nothing can be changed here, whatever it is: the thread waits, and is only read.
};

/// One frame of a paused guest, as a symbol source reads and writes it: the memory and the globals of the
/// frame's instance, and the locals and operands of the frame.
///
/// It is good for as long as the guest stays paused: until debug::IDebugHandler::onStop() returns.
class IGuest
{
  public:
    IGuest() = default;
    IGuest(IGuest const&) = delete;
    IGuest& operator=(IGuest const&) = delete;
    IGuest(IGuest&&) = delete;
    IGuest& operator=(IGuest&&) = delete;
    virtual ~IGuest() = default;

    /// Reads memory.
    /// @param address The first byte.
    /// @param into What to fill.
    /// @return Nothing, or why not all of it can be read.
    [[nodiscard]] virtual std::expected<void, ReadError> readMemory(uint64_t address,
                                                                    std::span<std::byte> into) = 0;

    /// Reads a local, a global or an operand.
    /// @param space Which of them.
    /// @param index Its number.
    /// @return The value; nothing where there is none.
    [[nodiscard]] virtual std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) = 0;

    /// Some of the values of a space as the machine has them: with references, which readWasm() has not, and
    /// with operands, which it refuses.
    ///
    /// It is for a source that shows the machine (WasmSymbols). A source for a language must not call it: a
    /// variable may be described by an operand that the code has used up, and nobody can say whether the
    /// value that lies there now is still the variable's. It would be shown as if it were, and be wrong.
    ///
    /// The default can read none.
    /// @param space Which of them.
    /// @param first The number of the first one.
    /// @param count How many at most; no more than MostWasmValues are given at once.
    /// @return The values, in their order, and why they end.
    [[nodiscard]] virtual WasmValues wasmValues(WasmSpace space, uint32_t first, uint32_t count);

    /// Writes memory.
    /// @param address The first byte.
    /// @param from The bytes.
    /// @return Nothing; OutsideMemory, NoMemory or ReadOnly.
    [[nodiscard]] virtual std::expected<void, WriteError> writeMemory(uint64_t address,
                                                                      std::span<std::byte const> from) = 0;

    /// Writes a whole local or global. To change a part of one, read it first.
    /// @param space Which of them.
    /// @param index Its number, as for readWasm().
    /// @param value The value, of as many bytes as readWasm() gives for it.
    /// @return Nothing; NoSuchValue, NotWritable, WrongSize or ReadOnly.
    [[nodiscard]] virtual std::expected<void, WriteError> writeWasm(WasmSpace space,
                                                                    uint32_t index,
                                                                    WasmBits const& value) = 0;

    /// The function a pointer to a function leads to. Such a pointer is an index into the table that indirect
    /// calls go through.
    /// @param tableIndex The value of the pointer.
    /// @return Where the function's first instruction is, in bytes from the start of the code section's
    ///         contents (debug::CodeMap::codeSectionOffset()). Nothing for a null element, one outside the
    ///         table, and a function that is not of the frame's module.
    [[nodiscard]] virtual std::optional<uint64_t> functionAt(uint64_t tableIndex) = 0;
};

inline WasmValues IGuest::wasmValues(WasmSpace /*space*/, uint32_t /*first*/, uint32_t /*count*/)
{
    return {};
}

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
