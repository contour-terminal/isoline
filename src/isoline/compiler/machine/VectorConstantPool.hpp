// SPDX-License-Identifier: Apache-2.0
#pragma once

// A module's pool of vector constants (P5b Decision D11): every v128.const no instruction writes in one
// (arm64's movi, mvni and fmov of a modified immediate; x86-64's pxor and pcmpeqd) kept once, in first-use
// order, 16-byte aligned, after the module's functions as data (CompiledCode::dataRanges). Each constant has
// a label of the module's code buffer, which an instruction reaches it by (arm64's adrp of its page, then ldr
// q of its offset in the page): no literal islands, so no function-size limit and no island placement.

#include <cstdint>
#include <map>
#include <memory_resource>
#include <utility>
#include <vector>

#include <isoline/compiler/machine/CodeBuffer.hpp>

namespace isoline::compiler::machine
{

/// The vector constants of one module's code buffer.
class VectorConstantPool
{
  public:
    /// A pool for the constants of @p buffer's module, its labels @p buffer's.
    /// @param buffer The module's code buffer; must outlive the pool.
    /// @param memory What the pool's list allocates from.
    VectorConstantPool(CodeBuffer& buffer, std::pmr::memory_resource& memory):
        _buffer { &buffer }, _entries { &memory }, _labels { &memory }
    {
    }

    /// The label of the constant of low half @p low and high half @p high: the first use's, which every later
    /// use of the same constant shares.
    /// @return Its label, bound by emit().
    [[nodiscard]] CodeLabel labelOf(uint64_t low, uint64_t high)
    {
        auto const [found, added] = _labels.try_emplace(std::pair { low, high }, CodeLabel {});
        if (added)
        {
            found->second = _buffer->createLabel();
            _entries.push_back(Entry { .low = low, .high = high, .label = found->second });
        }
        return found->second;
    }

    /// How many constants it holds.
    [[nodiscard]] std::size_t size() const noexcept { return _entries.size(); }

    /// Emits every constant into the buffer as data, 16-byte aligned, each at its label: the low half's eight
    /// bytes first, little-endian, as ldr q loads them. Nothing for an empty pool.
    /// @return Where the constants lie in the buffer, past the alignment pad: what an artifact records of the
    ///         pool (CompiledCode::constantPoolOffset), empty for an empty pool.
    DataRange emit()
    {
        if (_entries.empty())
            return {};
        while (_buffer->offset() % EntryBytes != 0)
            _buffer->emitData(0, 1);
        auto const offset = _buffer->offset();
        for (auto const& entry: _entries)
        {
            _buffer->bind(entry.label);
            _buffer->emitData(entry.low, 8);
            _buffer->emitData(entry.high, 8);
        }
        return DataRange { .offset = offset, .size = _buffer->offset() - offset };
    }

    /// The bytes and the alignment of one constant.
    static constexpr auto EntryBytes = uint64_t { 16 };

  private:
    /// One constant and its label.
    struct Entry
    {
        uint64_t low = 0;   ///< Its low 64 bits.
        uint64_t high = 0;  ///< Its high 64 bits.
        CodeLabel label {}; ///< Where it is.
    };

    CodeBuffer* _buffer;
    std::pmr::vector<Entry> _entries;                                ///< In first-use order.
    std::pmr::map<std::pair<uint64_t, uint64_t>, CodeLabel> _labels; ///< Each constant's label.
};

} // namespace isoline::compiler::machine
