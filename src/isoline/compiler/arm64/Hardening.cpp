// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/Hardening.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <vector>

namespace isoline::compiler::arm64
{

namespace
{
    /// The branch that reaches a target of @p kind: a blr for every frame's entry, a br for a jump-table
    /// target.
    [[nodiscard]] constexpr PadAccepts branchOf(IndirectTarget kind) noexcept
    {
        switch (kind)
        {
            case IndirectTarget::FunctionEntry:
            case IndirectTarget::EntryAdapter:
            case IndirectTarget::Trampoline: return PadAccepts::Calls;
            case IndirectTarget::JumpTableTarget:
            case IndirectTarget::LandingPad: return PadAccepts::Jumps;
        }
        return PadAccepts::Calls; // uncovered(target-without-case)
    }

    /// The instruction signing scheme @p signing places at @p site; none where it places nothing.
    [[nodiscard]] std::optional<Mnemonic> signingFormAt(ReturnAddressSigning signing,
                                                        HardeningSite site) noexcept
    {
        for (auto const& placement: SigningPlacementTable)
            if (placement.signing == signing && placement.site == site)
                return placement.form;
        return std::nullopt;
    }

    /// The word of @p form, whose every field is fixed.
    [[nodiscard]] constexpr uint32_t wordOf(Mnemonic form) noexcept
    {
        return patternOf(encodingRow(form)).value;
    }

    /// The register fields of a word, and sp's number in them.
    constexpr auto RegisterMask = uint32_t { 0x1F };
    constexpr auto StackPointerNumber = uint32_t { 31 };
    constexpr auto ScratchNumber = uint32_t { 16 };       ///< x16: the tail branch's register.
    constexpr auto SecondScratchNumber = uint32_t { 17 }; ///< x17: a large sp move's constant.

    /// The destination field (bits 0–4) of @p word.
    [[nodiscard]] constexpr uint32_t destinationOf(uint32_t word) noexcept
    {
        return word & RegisterMask;
    }

    /// The first source field (bits 5–9) of @p word.
    [[nodiscard]] constexpr uint32_t firstSourceOf(uint32_t word) noexcept
    {
        return (word >> 5) & RegisterMask;
    }

    /// The second source field (bits 16–20) of @p word.
    [[nodiscard]] constexpr uint32_t secondSourceOf(uint32_t word) noexcept
    {
        return (word >> 16) & RegisterMask;
    }

    /// Whether @p word is of @p form, its operand fields aside.
    [[nodiscard]] constexpr bool isForm(uint32_t word, Mnemonic form) noexcept
    {
        auto const pattern = patternOf(encodingRow(form));
        return (word & pattern.mask) == pattern.value;
    }

    /// Whether @p word is part of a callee's pop of its stack arguments (a return's, ExpansionRows.def): add
    /// sp, sp, #imm (either shift); past 2^24 bytes movz or movk of w17, then add sp, sp, w17, uxtw.
    [[nodiscard]] constexpr bool isStackPop(uint32_t word) noexcept
    {
        auto const onStack =
            destinationOf(word) == StackPointerNumber && firstSourceOf(word) == StackPointerNumber;
        if (isForm(word, Mnemonic::AddImmediateX))
            return onStack;
        if (isForm(word, Mnemonic::AddExtendedX))
            return onStack && secondSourceOf(word) == SecondScratchNumber;
        return (isForm(word, Mnemonic::MovzW) || isForm(word, Mnemonic::MovkW))
               && destinationOf(word) == SecondScratchNumber;
    }

    /// Whether @p word helps put the entry's sp into x16 (a tail call's EntryStack, ExpansionRows.def): add
    /// x16, sp or x16, #imm; add x16, sp, w17, uxtw; movz or movk of w17.
    [[nodiscard]] constexpr bool computesTheEntryIntoX16(uint32_t word) noexcept
    {
        auto const intoScratch = destinationOf(word) == ScratchNumber;
        if (isForm(word, Mnemonic::AddImmediateX))
            return intoScratch
                   && (firstSourceOf(word) == StackPointerNumber || firstSourceOf(word) == ScratchNumber);
        if (isForm(word, Mnemonic::AddExtendedX))
            return intoScratch && firstSourceOf(word) == StackPointerNumber
                   && secondSourceOf(word) == SecondScratchNumber;
        return (isForm(word, Mnemonic::MovzW) || isForm(word, Mnemonic::MovkW))
               && destinationOf(word) == SecondScratchNumber;
    }

    /// mov xD, xS (orr xD, xzr, xS).
    [[nodiscard]] constexpr uint32_t moveWord(uint32_t destination, uint32_t source) noexcept
    {
        return patternOf(encodingRow(Mnemonic::OrrX)).value | (source << 16) | (StackPointerNumber << 5)
               | destination;
    }

    /// The x30 register's number.
    constexpr auto LinkNumber = uint32_t { 30 };

    /// Whether @p word moves sp toward a tail callee's entry, or builds that move's constant in w17: add or
    /// sub sp, sp of an immediate or of w17, movz or movk of w17.
    [[nodiscard]] constexpr bool movesStackToTheCallee(uint32_t word) noexcept
    {
        auto const onStack =
            destinationOf(word) == StackPointerNumber && firstSourceOf(word) == StackPointerNumber;
        if ((isForm(word, Mnemonic::AddImmediateX) || isForm(word, Mnemonic::SubImmediateX)) && onStack)
            return true;
        if ((isForm(word, Mnemonic::AddExtendedX) || isForm(word, Mnemonic::SubExtendedX)) && onStack)
            return secondSourceOf(word) == SecondScratchNumber;
        return (isForm(word, Mnemonic::MovzW) || isForm(word, Mnemonic::MovkW))
               && destinationOf(word) == SecondScratchNumber;
    }

    /// `br x16`: a tail call's branch.
    constexpr auto TailBranchWord = wordOf(Mnemonic::Br) | (ScratchNumber << 5);
} // namespace

std::optional<Mnemonic> returnAddressSigningOf(OsHardeningRow const& row) noexcept
{
    return signingFormAt(row.signing, HardeningSite::CallTarget);
}

std::optional<Mnemonic> placementOf(OsHardeningRow const& row, HardeningSite site) noexcept
{
    if (auto const signedForm = signingFormAt(row.signing, site))
        return signedForm;
    for (auto const& placement: PadPlacementTable)
        if (placement.pads == row.pads && placement.site == site)
            return placement.form;
    return std::nullopt;
}

std::expected<void, HardeningFailure> verifyLandingPads(
    std::span<std::byte const> code,
    std::span<std::pair<uint32_t, IndirectTarget> const> targets,
    std::span<uint32_t const> labels,
    OsHardeningRow const& row)
{
    auto const fail = [](HardeningError error, std::size_t offset) {
        return std::unexpected { HardeningFailure { .error = error,
                                                    .offset = static_cast<uint32_t>(offset) } };
    };
    auto const sign = signingFormAt(row.signing, HardeningSite::CallTarget);
    for (auto const& [offset, kind]: targets)
    {
        auto const word = codeWordAt(code, offset);
        auto const branch = branchOf(kind);
        if (row.pads == LandingPads::Bti)
        {
            auto const pad = std::ranges::find_if(LandingPadTable, [word](LandingPadRow const& candidate) {
                return wordOf(candidate.form) == word;
            });
            if (pad == LandingPadTable.end())
                return fail(HardeningError::MissingLandingPad, offset);
            if (pad->accepts != branch)
                return fail(HardeningError::WrongLandingPadKind, offset);
        }
        // Every call target is a frame's entry, which signs its return address first.
        if (sign && branch == PadAccepts::Calls && word != wordOf(*sign))
            return fail(HardeningError::UnsignedReturn, offset);
    }
    auto const authenticate = signingFormAt(row.signing, HardeningSite::BeforeReturn);
    if (!authenticate)
        return verifyTailBranches(code, {}, labels, row);
    // A ret follows autiasp, or the pop of the stack arguments that follows it: at most three words.
    constexpr auto MostPopWords = std::size_t { 3 };
    auto const popWordsBefore = [&](std::size_t offset) {
        auto count = std::size_t { 0 };
        while (count < MostPopWords && offset >= 4 * (count + 1)
               && isStackPop(codeWordAt(code, offset - (4 * (count + 1)))))
            ++count;
        return count;
    };
    for (auto const word: std::views::iota(std::size_t { 0 }, code.size() / 4))
    {
        auto const offset = word * 4;
        if (codeWordAt(code, offset) != wordOf(Mnemonic::Ret))
            continue;
        auto const authenticated = offset - (4 * popWordsBefore(offset));
        if (authenticated == 0 || codeWordAt(code, authenticated - 4) != wordOf(*authenticate))
            return fail(HardeningError::UnsignedReturn, offset);
    }
    // A label at a ret, or at a pop before it: the branch to it skips the autiasp before it. A label at the
    // code's end binds no word.
    for (auto const label: labels)
    {
        if (label >= code.size())
            continue;
        auto ret = std::size_t { label };
        while (ret < code.size() && ret - label < 4 * MostPopWords && isStackPop(codeWordAt(code, ret)))
            ret += 4;
        if (ret < code.size() && codeWordAt(code, ret) == wordOf(Mnemonic::Ret))
            return fail(HardeningError::UnsignedReturn, label);
    }
    return verifyTailBranches(code, {}, labels, row);
}

std::expected<void, HardeningFailure> verifyTailBranches(std::span<std::byte const> code,
                                                         std::span<uint32_t const> directBranches,
                                                         std::span<uint32_t const> labels,
                                                         OsHardeningRow const& row)
{
    auto const fail = [](HardeningError error, std::size_t offset) {
        return std::unexpected { HardeningFailure { .error = error,
                                                    .offset = static_cast<uint32_t>(offset) } };
    };
    auto const authenticate = signingFormAt(row.signing, HardeningSite::BeforeReturn);
    auto const awayFromEntry = tailAuthenticationOf(row.signing);
    // Where the authentication of a tail branch begins whose last word before the sp moves (and the move into
    // x16) is at @p end: autiasp's word; or the first word computing the entry's sp into x16 before mov x17,
    // x30; autia1716; mov x30, x17. None where neither is there.
    auto const authenticationBefore = [&](std::size_t end) -> std::optional<std::size_t> {
        auto at = end;
        while (at >= 4 && movesStackToTheCallee(codeWordAt(code, at - 4)))
            at -= 4;
        if (at >= 4 && codeWordAt(code, at - 4) == wordOf(*authenticate))
            return at - 4;
        if (!awayFromEntry || at < 16 || codeWordAt(code, at - 4) != moveWord(LinkNumber, SecondScratchNumber)
            || codeWordAt(code, at - 8) != wordOf(*awayFromEntry)
            || codeWordAt(code, at - 12) != moveWord(SecondScratchNumber, LinkNumber))
            return std::nullopt;
        // The entry's sp into x16: one to three words, the first from sp.
        constexpr auto MostWords = std::size_t { 3 };
        auto first = at - 12;
        while (first >= 4 && at - 12 - first < 4 * MostWords
               && computesTheEntryIntoX16(codeWordAt(code, first - 4)))
            first -= 4;
        auto const fromStack =
            std::ranges::any_of(std::views::iota(first / 4, (at - 12) / 4), [&](std::size_t word) {
                auto const computing = codeWordAt(code, word * 4);
                return destinationOf(computing) == ScratchNumber
                       && firstSourceOf(computing) == StackPointerNumber;
            });
        if (first == at - 12 || !fromStack)
            return std::nullopt;
        return first;
    };
    // Checks the tail branch at @p offset whose authenticated run ends at @p end.
    auto const checkAuthenticated = [&](std::size_t offset,
                                        std::size_t end) -> std::expected<void, HardeningFailure> {
        if (!authenticate)
            return {};
        auto const start = authenticationBefore(end);
        if (!start)
            return fail(HardeningError::UnauthenticatedTailBranch, offset);
        for (auto const label: labels)
            if (label > *start && label <= offset)
                return fail(HardeningError::UnauthenticatedTailBranch, offset);
        return {};
    };
    for (auto const word: std::views::iota(std::size_t { 0 }, code.size() / 4))
    {
        auto const offset = word * 4;
        auto const branch = codeWordAt(code, offset);
        if (isForm(branch, Mnemonic::Br) && firstSourceOf(branch) != ScratchNumber
            && firstSourceOf(branch) != SecondScratchNumber)
            return fail(HardeningError::BranchOutsideTheScratchPair, offset);
        if (branch != TailBranchWord)
            continue;
        // mov x16, xN (orr x16, xzr, xN) of another register than the scratch pair, right before.
        auto const move = offset >= 4 ? codeWordAt(code, offset - 4) : uint32_t { 0 };
        if (offset < 4 || !isForm(move, Mnemonic::OrrX) || destinationOf(move) != ScratchNumber
            || firstSourceOf(move) != StackPointerNumber || secondSourceOf(move) == ScratchNumber
            || secondSourceOf(move) == SecondScratchNumber || ((move >> 10) & 0x3F) != 0
            || ((move >> 22) & 0x3) != 0)
            return fail(HardeningError::ScratchWriteBeforeTailBranch, offset);
        if (auto checked = checkAuthenticated(offset, offset - 4); !checked)
            return checked;
    }
    for (auto const offset: directBranches)
    {
        Require(offset % 4 == 0 && offset < code.size()); // a word of the code
        if (auto checked = checkAuthenticated(offset, offset); !checked)
            return checked;
    }
    return {};
}

std::expected<void, HardeningFailure> verifyEmittedHardening(
    machine::CodeBuffer const& buffer,
    uint64_t start,
    std::span<std::pair<uint64_t, IndirectTarget> const> targets,
    std::span<uint64_t const> labels,
    OsHardeningRow const& row,
    std::pmr::memory_resource& memory)
{
    Require(start <= buffer.offset());
    auto const relative = [start](uint64_t offset) {
        Require(offset >= start);
        return static_cast<uint32_t>(offset - start);
    };
    auto relativeTargets = std::pmr::vector<std::pair<uint32_t, IndirectTarget>> { &memory };
    relativeTargets.reserve(targets.size());
    for (auto const& [offset, kind]: targets)
        relativeTargets.emplace_back(relative(offset), kind);
    auto relativeLabels = std::pmr::vector<uint32_t> { &memory };
    relativeLabels.reserve(labels.size());
    for (auto const offset: labels)
        relativeLabels.push_back(relative(offset));
    return verifyLandingPads(
        std::as_bytes(buffer.bytes()).subspan(start), relativeTargets, relativeLabels, row);
}

} // namespace isoline::compiler::arm64
