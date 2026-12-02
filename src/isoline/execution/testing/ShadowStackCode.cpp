// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/testing/ShadowStackCode.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <utility>

#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>

namespace isoline::execution::testing
{

namespace
{
    /// arm64 instruction words (the Arm ARM's encodings); x1 holds the ShadowStackRunState throughout.
    namespace a64
    {
        constexpr auto StpFrame = uint32_t { 0xa9bf'7bfd };     ///< stp x29, x30, [sp, #-16]!
        constexpr auto LdpFrame = uint32_t { 0xa8c1'7bfd };     ///< ldp x29, x30, [sp], #16
        constexpr auto MovX29Sp = uint32_t { 0x9100'03fd };     ///< mov x29, sp
        constexpr auto SubSp16 = uint32_t { 0xd100'43ff };      ///< sub sp, sp, #16
        constexpr auto AddSp16 = uint32_t { 0x9100'43ff };      ///< add sp, sp, #16
        constexpr auto MovX9Sp = uint32_t { 0x9100'03e9 };      ///< mov x9, sp
        constexpr auto MovSpX9 = uint32_t { 0x9100'013f };      ///< mov sp, x9
        constexpr auto StrX9EntrySp = uint32_t { 0xf900'0029 }; ///< str x9, [x1]
        constexpr auto LdrX9EntrySp = uint32_t { 0xf940'0029 }; ///< ldr x9, [x1]
        constexpr auto StrX9Deepest = uint32_t { 0xf900'0c29 }; ///< str x9, [x1, #24]
        constexpr auto StrX9Slot = uint32_t { 0xf900'03e9 };    ///< str x9, [sp]
        constexpr auto LdrX0Slot = uint32_t { 0xf940'03e0 };    ///< ldr x0, [sp]
        constexpr auto StrX0Saved = uint32_t { 0xf900'0420 };   ///< str x0, [x1, #8]
        constexpr auto StrX0After = uint32_t { 0xf900'0820 };   ///< str x0, [x1, #16]
        constexpr auto CbzX0Skip1 = uint32_t { 0xb400'0040 };   ///< cbz x0, .+8
        constexpr auto CbzX0Skip3 = uint32_t { 0xb400'0080 };   ///< cbz x0, .+16
        constexpr auto MrsX0Gcspr = uint32_t { 0xd53b'2520 };   ///< mrs x0, gcspr_el0
        constexpr auto SubX0One = uint32_t { 0xd100'0400 };     ///< sub x0, x0, #1
        constexpr auto Brk = uint32_t { 0xd420'0000 };          ///< brk #0
        constexpr auto Ret = uint32_t { 0xd65f'03c0 };          ///< ret

        /// bl .+@p distance (a multiple of 4).
        [[nodiscard]] constexpr uint32_t bl(int64_t distance) noexcept
        {
            return 0x9400'0000 | (static_cast<uint32_t>(distance / 4) & 0x03ff'ffffU);
        }

        /// b .+@p distance (a multiple of 4).
        [[nodiscard]] constexpr uint32_t b(int64_t distance) noexcept
        {
            return 0x1400'0000 | (static_cast<uint32_t>(distance / 4) & 0x03ff'ffffU);
        }
    } // namespace a64

    /// ShadowStackRunState's fields at the offsets the stores above name.
    static_assert(offsetof(ShadowStackRunState, entryStackPointer) == 0
                  && offsetof(ShadowStackRunState, savedSlot) == 8
                  && offsetof(ShadowStackRunState, pointerAfterUnwind) == 16
                  && offsetof(ShadowStackRunState, deepestStackPointer) == 24);

    /// Appends @p words to @p code.
    void emit(std::vector<std::byte>& code, std::initializer_list<uint32_t> words)
    {
        for (auto const word: words)
            for (auto const shift: { 0U, 8U, 16U, 24U })
                code.push_back(static_cast<std::byte>((word >> shift) & 0xffU));
    }

    /// Where the next instruction of @p code lies.
    [[nodiscard]] int64_t here(std::vector<std::byte> const& code) noexcept
    {
        return static_cast<int64_t>(code.size());
    }
} // namespace

ShadowStackCode shadowStackCodeOf(SlotAtExit slot)
{
    constexpr auto const& Gcs = compiler::machine::shadowStackRow(compiler::machine::Architecture::Arm64);
    auto result = ShadowStackCode {};
    auto& code = result.code;
    // run: the frame record, the slot at [sp], the save, the entry stack pointer; then the call.
    result.runOffset = 0;
    emit(code, { a64::StpFrame, a64::MovX29Sp, a64::SubSp16 });
    code.insert(code.end(), Gcs.saveCode.begin(), Gcs.saveCode.end());
    emit(code, { a64::MovX9Sp, a64::StrX9EntrySp });
    auto const call = here(code);
    emit(code, { 0, a64::Brk }); // bl recurse, patched below; recurse never returns here
    // recurse: a frame record each level; the bottom records sp and jumps to the exit.
    auto const recurse = here(code);
    emit(code, { a64::StpFrame, a64::CbzX0Skip3, a64::SubX0One, a64::bl(-12), a64::Brk });
    emit(code, { a64::MovX9Sp, a64::StrX9Deepest });
    auto const jump = here(code);
    emit(code, { 0 }); // b exit, patched below
    // exit: back to the entry stack pointer, the unwind, the records, run's epilogue.
    auto const exit = here(code);
    emit(code, { a64::LdrX9EntrySp, a64::MovSpX9 });
    if (slot == SlotAtExit::Forged)
        emit(code, { a64::StrX9Slot }); // the slot's own address: not 0, and no pointer of a shadow stack
    code.insert(code.end(), Gcs.unwindCode.begin(), Gcs.unwindCode.end());
    emit(code, { a64::LdrX0Slot, a64::StrX0Saved });
    if (slot == SlotAtExit::AsSaved)
        emit(code, { a64::CbzX0Skip1, a64::MrsX0Gcspr, a64::StrX0After });
    emit(code, { a64::AddSp16, a64::LdpFrame, a64::Ret });
    auto const patch = [&code](int64_t at, uint32_t word) {
        for (auto const& [index, shift]: { std::pair { 0, 0U }, { 1, 8U }, { 2, 16U }, { 3, 24U } })
            code[static_cast<std::size_t>(at + index)] = static_cast<std::byte>((word >> shift) & 0xffU);
    };
    patch(call, a64::bl(recurse - call));
    patch(jump, a64::b(exit - jump));
    return result;
}

SealedShadowStackCode::SealedShadowStackCode(ShadowStackCode code): _code { std::move(code) }
{
    auto const callTargets = std::array { _code.runOffset };
    auto sealed = systemCodeMemory().seal(
        SealRequest { .code = std::span<std::byte const> { _code.code }, .callTargets = callTargets });
    Require(sealed.has_value());
    _sealed = std::move(*sealed);
}

ShadowStackRunState SealedShadowStackCode::run(uint64_t depth) const
{
    auto state = ShadowStackRunState {};
    auto const entry = reinterpret_cast<ShadowStackRun>(
        reinterpret_cast<std::uintptr_t>(_sealed->code().data()) + _code.runOffset);
    entry(depth, &state);
    return state;
}

} // namespace isoline::execution::testing
