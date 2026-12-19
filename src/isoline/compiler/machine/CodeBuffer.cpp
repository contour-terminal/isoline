// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/CodeBuffer.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler::machine
{

namespace
{
    /// The magnitude of @p value, as unsigned (well-defined for the smallest int64_t too).
    [[nodiscard]] uint64_t magnitude(int64_t value) noexcept
    {
        return value < 0 ? uint64_t { 0 } - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
    }

    /// Lays @p displacement into the field of @p row at @p field, part by part, over whatever the field's
    /// bits held (Require: the bits below the row's lowest are zero).
    void patch(FixupKindRow const& row, int64_t displacement, std::span<uint8_t> field) noexcept
    {
        auto const bits = static_cast<uint64_t>(displacement);
        auto const alignment = (uint64_t { 1 } << lowestDisplacementBit(row)) - 1;
        ISOLINE_INVARIANT((bits & alignment) == 0);
        auto word = uint64_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, field.size()))
            word |= uint64_t { field[index] } << (8U * index);
        for (auto const& part: partsOf(row))
        {
            auto const mask = (uint64_t { 1 } << part.width) - 1;
            word &= ~(mask << part.bitOffset);
            word |= ((bits >> part.sourceShift) & mask) << part.bitOffset;
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, field.size()))
            field[index] = static_cast<uint8_t>(word >> (8U * index));
    }
} // namespace

FaultSiteAdmission faultSiteAdmissionOf(uint64_t offset, std::span<FaultSite const> recorded) noexcept
{
    if (offset > std::numeric_limits<uint32_t>::max())
        return FaultSiteAdmission::PastThirtyTwoBits;
    if (!recorded.empty() && recorded.back().codeOffset >= offset)
        return FaultSiteAdmission::NotAfterThePrevious;
    return FaultSiteAdmission::Admitted;
}

CodeBuffer::CodeBuffer(std::pmr::memory_resource& memory):
    _bytes { &memory },
    _labels { &memory },
    _fixups { &memory },
    _data { &memory },
    _faultSites { &memory },
    _frames { &memory },
    _unwindRecords { &memory },
    _returnAddresses { &memory },
    _landingPads { &memory }
{
}

void CodeBuffer::setSpillRange(uint32_t frame, int32_t spillOffset, uint32_t spillBytes)
{
    Require(frame < _frames.size());
    _frames[frame].spillOffset = spillOffset;
    _frames[frame].spillBytes = spillBytes;
}

void CodeBuffer::recordReturnAddress(uint32_t instruction)
{
    _returnAddresses.push_back(ReturnAddress { .instruction = instruction, .offset = offset() });
}

void CodeBuffer::recordLandingPad(uint32_t instruction, uint64_t offset)
{
    _landingPads.push_back(LandingPadOffset { .instruction = instruction, .offset = offset });
}

void CodeBuffer::recordFrame(ReturnAddressSigning signing)
{
    if (_openFrame)
        closeFrame();
    Require(offset() <= std::numeric_limits<uint32_t>::max());
    Require(_frames.size() < std::numeric_limits<uint32_t>::max());
    _openFrame = static_cast<uint32_t>(_frames.size());
    _frames.push_back(FrameDescription { .functionOffset = static_cast<uint32_t>(offset()),
                                         .functionBytes = 0,
                                         .prologueBytes = 0,
                                         .firstRecord = static_cast<uint32_t>(_unwindRecords.size()),
                                         .recordCount = 0,
                                         .signing = signing });
}

void CodeBuffer::recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size)
{
    Require(_openFrame.has_value());
    auto& frame = _frames[*_openFrame];
    auto const prologueOffset = offset() - frame.functionOffset;
    Require(prologueOffset <= std::numeric_limits<uint8_t>::max());
    Require(prologueOffset >= frame.prologueBytes);
    frame.prologueBytes = static_cast<uint32_t>(prologueOffset);
    ++frame.recordCount;
    _unwindRecords.push_back(UnwindRecord { .function = *_openFrame,
                                            .prologueOffset = static_cast<uint8_t>(prologueOffset),
                                            .operation = operation,
                                            .registerNumber = registerNumber,
                                            .size = size });
}

void CodeBuffer::closeFrame()
{
    Require(_openFrame.has_value());
    auto& frame = _frames[*_openFrame];
    Require(offset() - frame.functionOffset <= std::numeric_limits<uint32_t>::max());
    frame.functionBytes = static_cast<uint32_t>(offset() - frame.functionOffset);
    _openFrame = std::nullopt;
}

void CodeBuffer::recordFaultSite(uint32_t memory, runtime::TrapCode trap, FaultSiteLocation countdown)
{
    Require(faultSiteAdmissionOf(offset(), _faultSites) == FaultSiteAdmission::Admitted);
    _faultSites.push_back(FaultSite { .codeOffset = static_cast<uint32_t>(offset()),
                                      .memory = memory,
                                      .trap = trap,
                                      .stepCountdown = countdown });
}

CodeLabel CodeBuffer::createLabel()
{
    Require(_labels.size() < std::numeric_limits<uint32_t>::max());
    auto const label = CodeLabel { static_cast<uint32_t>(_labels.size()) };
    _labels.push_back(Unbound);
    return label;
}

void CodeBuffer::bind(CodeLabel label)
{
    auto const index = std::to_underlying(label);
    Require(index < _labels.size() && _labels[index] == Unbound);
    _labels[index] = offset();
}

std::optional<uint64_t> CodeBuffer::labelOffset(CodeLabel label) const noexcept
{
    auto const index = std::to_underlying(label);
    ISOLINE_INVARIANT(index < _labels.size());
    if (_labels[index] == Unbound)
        return std::nullopt;
    return _labels[index];
}

std::optional<uint64_t> CodeBuffer::fixupTarget(uint64_t site) const noexcept
{
    return fixupLabel(site).and_then([this](CodeLabel label) { return labelOffset(label); });
}

std::optional<CodeLabel> CodeBuffer::fixupLabel(uint64_t site) const noexcept
{
    // Recorded in emission order, so by ascending site.
    auto const fixup = std::ranges::lower_bound(_fixups, site, {}, &Fixup::site);
    if (fixup == _fixups.end() || fixup->site != site)
        return std::nullopt;
    return fixup->request.target;
}

void CodeBuffer::emit(std::span<uint8_t const> bytes)
{
    _bytes.insert(_bytes.end(), bytes.begin(), bytes.end());
}

void CodeBuffer::emitLittleEndian(uint64_t value, uint32_t count)
{
    Require(count <= 8);
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        _bytes.push_back(static_cast<uint8_t>(value >> (8U * index)));
}

void CodeBuffer::emitData(uint64_t value, uint32_t count)
{
    auto const site = offset();
    emitLittleEndian(value, count);
    if (!_data.empty() && _data.back().offset + _data.back().size == site)
        _data.back().size += count;
    else
        _data.push_back(DataRange { .offset = site, .size = count });
}

void CodeBuffer::emitFixup(FixupRequest const& request)
{
    auto const& row = fixupKindRow(request.kind);
    Require(request.anchor.has_value() == (row.anchor == Anchor::Label));
    Require(std::to_underlying(request.target) < _labels.size());
    Require(!request.anchor || std::to_underlying(*request.anchor) < _labels.size());
    _fixups.push_back(Fixup { .request = request, .site = offset() });
}

std::expected<void, CompileError> CodeBuffer::resolve()
{
    for (auto const& fixup: _fixups)
    {
        auto const& row = fixupKindRow(fixup.request.kind);
        auto const target = labelOffset(fixup.request.target);
        auto const anchor = fixup.request.anchor ? labelOffset(*fixup.request.anchor) : fixup.site;
        Require(target.has_value() && anchor.has_value());
        Require(fixup.site + fieldBytes(row) <= _bytes.size());
        // Offsets are below 2^63 (a buffer of that size cannot exist), so the difference cannot overflow; the
        // addend is a small constant of the encoder's, or a test's, and is checked against wrapping.
        auto const addend = fixup.request.addend;
        auto displacement = int64_t { 0 };
        if (row.anchor == Anchor::Page || row.anchor == Anchor::PageOffset)
        {
            // The target's address is the label's plus the addend (an entry of a pool): its page, or its
            // offset within it.
            Require(std::in_range<uint32_t>(addend));
            auto const reached = *target + static_cast<uint64_t>(addend);
            displacement = row.anchor == Anchor::Page ? static_cast<int64_t>(reached & ~(PageBytes - 1))
                                                            - static_cast<int64_t>(*anchor & ~(PageBytes - 1))
                                                      : static_cast<int64_t>(reached & (PageBytes - 1));
        }
        else
        {
            auto const distance = static_cast<int64_t>(*target) - static_cast<int64_t>(*anchor);
            Require(addend <= 0 || distance <= std::numeric_limits<int64_t>::max() - addend);
            Require(addend >= 0 || distance >= std::numeric_limits<int64_t>::min() - addend);
            displacement = distance + addend;
        }
        auto const minimum = minimumDisplacement(row);
        auto const maximum = maximumDisplacement(row);
        if (displacement < minimum || displacement > maximum)
            return std::unexpected { CompileError {
                .code = CompileErrorCode::BranchOutOfRange,
                .requested = magnitude(displacement),
                .limit = magnitude(displacement < 0 ? minimum : maximum),
            } };
        patch(row, displacement, std::span { _bytes }.subspan(fixup.site, fieldBytes(row)));
    }
    return {};
}

std::vector<DataRange> CodeBuffer::dataRanges() const
{
    auto runs = std::vector<DataRange>(_data.begin(), _data.end());
    for (auto const& fixup: _fixups)
        if (auto const& row = fixupKindRow(fixup.request.kind); row.placement == FieldPlacement::Data)
            runs.push_back(DataRange { .offset = fixup.site, .size = uint64_t { fieldBytes(row) } });
    std::ranges::sort(runs, {}, &DataRange::offset);
    // In offset order, a run that starts where the last one ends extends it.
    auto ranges = std::vector<DataRange> {};
    for (auto const& run: runs)
    {
        if (!ranges.empty() && ranges.back().offset + ranges.back().size == run.offset)
            ranges.back().size += run.size;
        else
            ranges.push_back(run);
    }
    return ranges;
}

} // namespace isoline::compiler::machine
