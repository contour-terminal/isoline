// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/testing/ExecuteOne.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <span>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>

namespace isoline::compiler::machine::testing
{

namespace
{
    /// The bytes before the entry: UBSan's function check reads some there.
    constexpr auto EntryOffset = std::size_t { 16 };

    /// arm64's harness, as words: x9 holds the MachineState, x10 carries NZCV; v0 to v3 are caller-saved.
    constexpr auto Arm64Prologue = std::to_array<uint32_t>({
        0xAA00'03E9, // mov x9, x0
        0xF940'112A, // ldr x10, [x9, #32]
        0xD51B'420A, // msr nzcv, x10
        0xA940'0520, // ldp x0, x1, [x9]
        0xA941'0D22, // ldp x2, x3, [x9, #16]
        0xAD41'8520, // ldp q0, q1, [x9, #48]
        0xAD42'8D22, // ldp q2, q3, [x9, #80]
    });
    constexpr auto Arm64Epilogue = std::to_array<uint32_t>({
        0xA900'0520, // stp x0, x1, [x9]
        0xA901'0D22, // stp x2, x3, [x9, #16]
        0xAD01'8520, // stp q0, q1, [x9, #48]
        0xAD02'8D22, // stp q2, q3, [x9, #80]
        0xD53B'420A, // mrs x10, nzcv
        0xF900'112A, // str x10, [x9, #32]
        0xD65F'03C0, // ret
    });

    /// x86-64's harness: r11 holds the MachineState, which the entry takes as its every argument, so that it
    /// is in rcx under both System V (the fourth) and Windows x64 (the first). rbx, rsi and rdi are saved,
    /// callee-saved under one convention or the other; xmm0 to xmm3 are caller-saved under both.
    constexpr auto X64Prologue = std::to_array<uint8_t>({
        0x53,                               // push rbx
        0x56,                               // push rsi
        0x57,                               // push rdi
        0x49, 0x89, 0xCB,                   // mov r11, rcx
        0x49, 0x8B, 0x03,                   // mov rax, [r11]
        0x49, 0x8B, 0x4B, 0x08,             // mov rcx, [r11 + 8]
        0x49, 0x8B, 0x53, 0x10,             // mov rdx, [r11 + 16]
        0x49, 0x8B, 0x5B, 0x18,             // mov rbx, [r11 + 24]
        0xF3, 0x41, 0x0F, 0x6F, 0x43, 0x30, // movdqu xmm0, [r11 + 48]
        0xF3, 0x41, 0x0F, 0x6F, 0x4B, 0x40, // movdqu xmm1, [r11 + 64]
        0xF3, 0x41, 0x0F, 0x6F, 0x53, 0x50, // movdqu xmm2, [r11 + 80]
        0xF3, 0x41, 0x0F, 0x6F, 0x5B, 0x60, // movdqu xmm3, [r11 + 96]
        0x41, 0xFF, 0x73, 0x20,             // push qword [r11 + 32]
        0x9D,                               // popfq
    });
    constexpr auto X64Epilogue = std::to_array<uint8_t>({
        0x49, 0x89, 0x03,                   // mov [r11], rax
        0x49, 0x89, 0x4B, 0x08,             // mov [r11 + 8], rcx
        0x49, 0x89, 0x53, 0x10,             // mov [r11 + 16], rdx
        0x49, 0x89, 0x5B, 0x18,             // mov [r11 + 24], rbx
        0xF3, 0x41, 0x0F, 0x7F, 0x43, 0x30, // movdqu [r11 + 48], xmm0
        0xF3, 0x41, 0x0F, 0x7F, 0x4B, 0x40, // movdqu [r11 + 64], xmm1
        0xF3, 0x41, 0x0F, 0x7F, 0x53, 0x50, // movdqu [r11 + 80], xmm2
        0xF3, 0x41, 0x0F, 0x7F, 0x5B, 0x60, // movdqu [r11 + 96], xmm3
        0x9C,                               // pushfq
        0x41, 0x8F, 0x43, 0x20,             // pop qword [r11 + 32]
        0x5F,                               // pop rdi
        0x5E,                               // pop rsi
        0x5B,                               // pop rbx
        0xC3,                               // ret
    });

    /// RFLAGS' bit 1, which is always set.
    constexpr auto X64ReservedFlag = uint64_t { 0x2 };

    /// Appends @p words, little-endian, to @p code.
    void appendWords(std::span<uint32_t const> words, std::vector<std::byte>& code)
    {
        for (auto const word: words)
            for (auto const shift: { 0U, 8U, 16U, 24U })
                code.push_back(static_cast<std::byte>((word >> shift) & 0xFFU));
    }

    /// Appends @p bytes to @p code.
    void appendBytes(std::span<uint8_t const> bytes, std::vector<std::byte>& code)
    {
        std::ranges::transform(
            bytes, std::back_inserter(code), [](uint8_t byte) { return std::byte { byte }; });
    }
} // namespace

std::expected<MachineState, ExecuteOneError> executeOne(Architecture architecture,
                                                        std::span<uint8_t const> instruction,
                                                        MachineState const& input)
{
    if (HostArchitecture != architecture)
        return std::unexpected { ExecuteOneError::AnotherArchitecture };
    auto code = std::vector<std::byte>(EntryOffset, std::byte { 0 });
    auto state = input;
    if (architecture == Architecture::Arm64)
    {
        appendWords(Arm64Prologue, code);
        appendBytes(instruction, code);
        appendWords(Arm64Epilogue, code);
    }
    else
    {
        state.flags = (input.flags & X64ArithmeticFlags) | X64ReservedFlag;
        appendBytes(X64Prologue, code);
        appendBytes(instruction, code);
        appendBytes(X64Epilogue, code);
    }
    auto const sealed = execution::testing::systemCodeMemory().seal({ .code = code });
    if (!sealed)
        return std::unexpected { ExecuteOneError::CodeMemoryRefused };
    (*sealed)->synchronizeThisThread();
    using Entry = void (*)(MachineState*, MachineState*, MachineState*, MachineState*) noexcept;
    auto const entry = reinterpret_cast<Entry>(
        reinterpret_cast<std::uintptr_t>((*sealed)->code().subspan(EntryOffset).data()));
    entry(&state, &state, &state, &state);
    if (architecture == Architecture::X64)
        state.flags &= X64ArithmeticFlags;
    return state;
}

} // namespace isoline::compiler::machine::testing
