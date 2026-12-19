// SPDX-License-Identifier: Apache-2.0
#pragma once

// A faulting thread's native register context, as the fault interception sees it: an opaque pointer (a
// ucontext_t on POSIX, a CONTEXT on Windows) read and written through one file per (operating system,
// architecture), FaultContext<System><Architecture>.cpp, chosen by the platform row. Each file's
// RegisterSlotTable maps the target's register numbers (x86-64's RegisterTable: rax 0 … r15 15; arm64:
// x0 … x30 and sp 31) to where the native context holds them, so the numbering is data the test checks.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include <isoline/platform/FaultContext.hpp>

namespace isoline::platform
{

/// Where a native context holds one general register.
struct RegisterSlotRow
{
    uint8_t number = 0; ///< The register's number in the target's register file; equal to the row's index.
    std::size_t offset = 0; ///< Its byte offset in the context's register block (a 64-bit field).
};

/// This platform's register slots, in number order: 16 on x86-64, 32 on arm64, none elsewhere.
[[nodiscard]] std::span<RegisterSlotRow const> registerSlotRows() noexcept;

/// The program counter of native context @p context.
[[nodiscard]] std::uintptr_t nativeProgramCounter(void const* context) noexcept;

/// Makes native context @p context resume at @p programCounter.
void setNativeProgramCounter(void* context, std::uintptr_t programCounter) noexcept;

/// General register @p number of native context @p context; 0 for a number without a slot.
[[nodiscard]] std::uintptr_t nativeGeneralRegister(void const* context, uint8_t number) noexcept;

/// The 64-bit field at @p offset of @p block.
[[nodiscard]] inline std::uintptr_t registerAt(void const* block, std::size_t offset) noexcept
{
    auto value = uint64_t { 0 };
    std::memcpy(&value, static_cast<std::byte const*>(block) + offset, sizeof(value));
    return static_cast<std::uintptr_t>(value);
}

/// Register @p number of @p block by @p rows; 0 for a number without a row.
[[nodiscard]] inline std::uintptr_t registerOf(void const* block,
                                               std::span<RegisterSlotRow const> rows,
                                               uint8_t number) noexcept
{
    return number < rows.size() ? registerAt(block, rows[number].offset) : 0;
}

/// A fault as the interception received it: what the system's codes say (FaultCodeTable), the accessed
/// address, and the native context, read and redirected through this platform's slots.
class NativeFaultContext final: public IFaultContext
{
  public:
    /// @param kind The fault's kind.
    /// @param origin Who raised it.
    /// @param faultAddress The address it accessed.
    /// @param context The native context; must outlive this.
    NativeFaultContext(FaultKind kind,
                       FaultOrigin origin,
                       std::uintptr_t faultAddress,
                       void* context) noexcept:
        _kind { kind }, _origin { origin }, _faultAddress { faultAddress }, _context { context }
    {
    }

    [[nodiscard]] FaultKind kind() const noexcept override { return _kind; }
    [[nodiscard]] FaultOrigin origin() const noexcept override { return _origin; }
    [[nodiscard]] std::uintptr_t programCounter() const noexcept override
    {
        return nativeProgramCounter(_context);
    }
    [[nodiscard]] std::uintptr_t faultAddress() const noexcept override { return _faultAddress; }

    [[nodiscard]] std::uintptr_t generalRegister(uint8_t number) const noexcept override
    {
        return nativeGeneralRegister(_context, number);
    }

    void redirect(std::uintptr_t programCounter) noexcept override
    {
        setNativeProgramCounter(_context, programCounter);
    }

  private:
    FaultKind _kind;
    FaultOrigin _origin;
    std::uintptr_t _faultAddress;
    void* _context;
};

} // namespace isoline::platform
