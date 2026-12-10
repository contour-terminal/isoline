// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/CallingConvention.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler::machine
{

namespace
{
    /// The row of HostConventionTable for @p target's (architecture, ABI), if any.
    [[nodiscard]] HostConventionRow const* findHostRow(TargetDescription const& target) noexcept
    {
        auto const found = std::ranges::find_if(HostConventionTable, [&target](HostConventionRow const& row) {
            return row.architecture == target.architecture && row.abi == target.abi;
        });
        return found == HostConventionTable.end() ? nullptr : &*found;
    }

    /// @p bytes rounded up to a multiple of @p alignment (a power of two, Require).
    [[nodiscard]] uint32_t alignUp(uint64_t bytes, uint32_t alignment) noexcept
    {
        ISOLINE_PRECONDITION(alignment != 0 && (alignment & (alignment - 1)) == 0);
        auto const aligned = (bytes + alignment - 1) & ~uint64_t { alignment - 1 };
        ISOLINE_INVARIANT(aligned <= UINT32_MAX);
        return static_cast<uint32_t>(aligned);
    }

    /// Memory slots handed out one after another: each value's at the next offset of its own alignment, a
    /// stackSlotBytes slot for a word and a 16-byte one at a 16-byte offset for a V128 (P5b Decision D4), so
    /// that a scalar-only call places its values exactly as P5 does.
    class SlotCursor
    {
      public:
        /// Slots of @p slotBytes from @p base.
        SlotCursor(uint32_t base, uint32_t slotBytes) noexcept: _next { base }, _slotBytes { slotBytes } {}

        /// The offset of the next value of @p type, which takes its slot.
        [[nodiscard]] uint32_t take(intermediate::Type type) noexcept
        {
            auto const bytes = std::max<uint32_t>(_slotBytes, intermediate::typeRow(type).bytes);
            auto const offset = alignUp(_next, bytes);
            _next = static_cast<uint64_t>(offset) + bytes;
            return offset;
        }

        /// The end of the last slot taken.
        [[nodiscard]] uint64_t end() const noexcept { return _next; }

      private:
        uint64_t _next;
        uint32_t _slotBytes;
    };
} // namespace

RegisterClass registerClassOf(intermediate::Type type) noexcept
{
    switch (type)
    {
        case intermediate::Type::F32:
        case intermediate::Type::F64:
        case intermediate::Type::V128: return RegisterClass::Float;
        case intermediate::Type::I32:
        case intermediate::Type::I64:
        case intermediate::Type::Ref:
        case intermediate::Type::Pointer: return RegisterClass::General;
    }
    return RegisterClass::General; // uncovered(type-without-register-class)
}

ValueWidth valueWidthOf(intermediate::Type type) noexcept
{
    return type == intermediate::Type::V128 ? ValueWidth::Vector : ValueWidth::Word;
}

RegisterSet calleeSavedFor(ConventionRow const& row,
                           RegisterClass registerClass,
                           uint32_t valueBytes) noexcept
{
    // A General register is a word, preserved whole.
    constexpr auto WordBytes = uint32_t { 8 };
    auto const preserved = registerClass == RegisterClass::Float
                               ? PreservedWidthTable[std::to_underlying(row.preservedWidth)].bytes
                               : WordBytes;
    if (valueBytes > preserved)
        return {};
    return row.calleeSaved.onlyIn(registerClass);
}

RegisterSet calleeSavedFor(ConventionRow const& row, intermediate::Type type) noexcept
{
    return calleeSavedFor(
        row, registerClassOf(type), intermediate::TypeTable[std::to_underlying(type)].bytes);
}

Assignment assignArguments(ConventionRow const& row,
                           std::span<intermediate::Type const> types,
                           std::pmr::memory_resource& memory)
{
    auto assignment = Assignment { .locations = std::pmr::vector<ValueLocation> { &memory },
                                   .memoryBytes = 0,
                                   .area = ResultArea::None };
    assignment.locations.reserve(types.size());
    auto integers = std::size_t { 0 };
    auto floats = std::size_t { 0 };
    auto stack = SlotCursor { row.shadowSpaceBytes, row.stackSlotBytes };
    for (auto const [position, type]: core::views::enumerate(types))
    {
        auto const isFloat = registerClassOf(type) == RegisterClass::Float;
        auto const& registers = isFloat ? row.floatArguments : row.integerArguments;
        // Independent slots count each class on its own; shared slots count positions.
        auto& counted = isFloat ? floats : integers;
        auto const slot = row.slots == ArgumentSlots::Shared ? static_cast<std::size_t>(position) : counted;
        if (slot < registers.size())
        {
            assignment.locations.emplace_back(registers[slot]);
            ++counted;
        }
        else
            assignment.locations.emplace_back(StackOffset { .bytes = stack.take(type) });
    }
    assignment.memoryBytes = alignUp(stack.end(), row.stackAlignment);
    return assignment;
}

Assignment assignResults(ConventionRow const& row,
                         std::span<intermediate::Type const> types,
                         std::pmr::memory_resource& memory)
{
    auto assignment = Assignment { .locations = std::pmr::vector<ValueLocation> { &memory },
                                   .memoryBytes = 0,
                                   .area = ResultArea::None };
    assignment.locations.reserve(types.size());
    // A host convention returns an aggregate too large for its registers wholly in memory.
    auto aggregate = SlotCursor { 0, row.stackSlotBytes };
    for (auto const type: types)
        std::ignore = aggregate.take(type);
    auto const aggregateBytes = aggregate.end();
    auto const inMemory = row.aggregateResults == AggregateResults::HiddenPointerBeyond
                          && aggregateBytes > row.aggregateRegisterBytes;
    auto integers = std::size_t { 0 };
    auto floats = std::size_t { 0 };
    auto area = SlotCursor { 0, row.stackSlotBytes };
    for (auto const type: types)
    {
        auto const isFloat = registerClassOf(type) == RegisterClass::Float;
        auto const& registers = isFloat ? row.floatResults : row.integerResults;
        auto& counted = isFloat ? floats : integers;
        if (!inMemory && counted < registers.size())
        {
            assignment.locations.emplace_back(registers[counted]);
            ++counted;
        }
        else
            assignment.locations.emplace_back(StackOffset { .bytes = area.take(type) });
    }
    ISOLINE_INVARIANT(area.end() <= UINT32_MAX);
    assignment.memoryBytes = static_cast<uint32_t>(area.end());
    if (inMemory)
        assignment.area = ResultArea::HiddenPointer;
    else if (area.end() != 0)
        assignment.area = ResultArea::CallerArea;
    return assignment;
}

CallAssignment assignCall(ConventionRow const& row,
                          std::span<intermediate::Type const> parameters,
                          std::span<intermediate::Type const> results,
                          std::pmr::memory_resource& memory)
{
    auto call =
        CallAssignment { .arguments = Assignment { .locations = std::pmr::vector<ValueLocation> { &memory },
                                                   .memoryBytes = 0,
                                                   .area = ResultArea::None },
                         .results = assignResults(row, results, memory),
                         .resultPointer = std::nullopt,
                         .returnedPointer = std::nullopt };
    if (call.results.area == ResultArea::None || row.resultAreaPointer)
    {
        call.arguments = assignArguments(row, parameters, memory);
        if (call.results.area != ResultArea::None)
            call.resultPointer = *row.resultAreaPointer;
    }
    else
    {
        // The hidden pointer is the first argument: the others move up by one.
        auto shifted = std::pmr::vector<intermediate::Type> { &memory };
        shifted.reserve(parameters.size() + 1);
        shifted.push_back(intermediate::Type::Pointer);
        shifted.insert(shifted.end(), parameters.begin(), parameters.end());
        call.arguments = assignArguments(row, shifted, memory);
        call.resultPointer = call.arguments.locations.front();
    }
    if (call.results.area == ResultArea::HiddenPointer && row.pointerReturned == PointerReturned::Yes
        && !row.integerResults.empty())
        call.returnedPointer = row.integerResults.front();
    return call;
}

bool hasHostConvention(TargetDescription const& target) noexcept
{
    return findHostRow(target) != nullptr;
}

Convention hostConvention(TargetDescription const& target) noexcept
{
    auto const* row = findHostRow(target);
    ISOLINE_INVARIANT(row != nullptr);
    return row->convention;
}

} // namespace isoline::compiler::machine
