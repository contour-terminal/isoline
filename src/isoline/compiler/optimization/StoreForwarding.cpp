// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

namespace isoline::compiler::optimization
{

using intermediate::BlockId;
using intermediate::Effect;
using intermediate::Function;
using intermediate::Operation;
using intermediate::Type;
using intermediate::ValueId;

namespace
{
    /// What an instruction of an effect does to the bytes a block's walk knows: the rows of
    /// KnownBytesTable.
    enum class KnownBytes : uint8_t
    {
        Kept,      ///< Leaves guest memory alone: what is known stays known.
        Forgotten, ///< May write guest memory, or lets the host run: nothing stays known.
    };

    /// Per Effect, in Effect order: what an instruction of it does to the known bytes, unless
    /// KnownBytesExceptions names its operation. A store and a load also make their own bytes known; a trap
    /// check's trap ends the run, so it keeps what is known on the path that goes on.
    inline constexpr auto KnownBytesTable = std::to_array<std::pair<Effect, KnownBytes>>({
        { Effect::Pure, KnownBytes::Kept },
        { Effect::MayTrap, KnownBytes::Kept },
        { Effect::ReadsMemory, KnownBytes::Kept },
        { Effect::WritesMemory, KnownBytes::Forgotten },
        { Effect::ReadsContext, KnownBytes::Kept },
        { Effect::Call, KnownBytes::Forgotten },
        { Effect::Atomic, KnownBytes::Forgotten },
        { Effect::Poll, KnownBytes::Forgotten },
        { Effect::Control, KnownBytes::Forgotten },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& [effect, known]: KnownBytesTable)
                if (std::to_underlying(effect) != index++)
                    return false;
            return index == std::to_underlying(Effect::Control) + 1U;
        }(),
        "KnownBytesTable must hold one row per Effect, in Effect order");

    /// The operations whose effect's row does not say what they do to the known bytes, besides the Poll ones
    /// that run no code (intermediate::MemoryMotionTable's, which write only the execution state): a global's
    /// store, which writes its cell, and a context slot's set, which writes the execution state, never linear
    /// memory.
    inline constexpr auto KnownBytesExceptions = std::to_array<std::pair<Operation, KnownBytes>>({
        { Operation::StoreGlobal, KnownBytes::Kept },
        { Operation::ContextSlotSet32, KnownBytes::Kept },
        { Operation::ContextSlotSet64, KnownBytes::Kept },
    });

    static_assert(intermediate::isInOperationOrder(KnownBytesExceptions,
                                                   &std::pair<Operation, KnownBytes>::first),
                  "KnownBytesExceptions must name each operation once, in Operation order");

    /// What an instruction of @p operation does to the known bytes.
    [[nodiscard]] constexpr KnownBytes knownBytesAfter(Operation operation) noexcept
    {
        auto const exception =
            std::ranges::find(KnownBytesExceptions, operation, &std::pair<Operation, KnownBytes>::first);
        if (exception != KnownBytesExceptions.end())
            return exception->second;
        // A Poll operation that runs no code (it moves no memory) writes none either.
        if (intermediate::effectOf(operation) == Effect::Poll
            && intermediate::memoryMotionOf(operation) == intermediate::MemoryMotion::None)
            return KnownBytes::Kept;
        return KnownBytesTable[std::to_underlying(intermediate::effectOf(operation))].second;
    }

    /// How many values a walk knows at most: past it, the oldest is forgotten, so that a block of millions of
    /// loads and no store is walked in linear time.
    inline constexpr auto KnownCapacity = std::size_t { 8 };

    /// Bytes of guest memory a walk knows the value of: at a guarded address of a memory, a whole value of
    /// a type, written there by a store or read from there by a load.
    struct Known
    {
        ValueId address; ///< The guarded address (the access's checkMemory, guardAddress or inBoundsAddress).
        uint64_t memory; ///< The memory.
        Type type;       ///< The value's type; its width is the bytes'.
        ValueId value;   ///< The value the bytes hold.
    };

    /// The pass over one function: each block walked on its own, from nothing known.
    class StoreForwarding
    {
      public:
        StoreForwarding(Function& function, PassContext& context):
            _function { function },
            _context { context },
            _substitution { function.valueCount(), context.memory }
        {
        }

        [[nodiscard]] PassOutcome run()
        {
            auto poll = CancellationPoll { _context };
            auto known = std::pmr::vector<Known> { &_context.memory };
            auto forwarded = uint64_t { 0 };
            for (auto const blockIndex: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                known.clear();
                // Counted per instruction and known value looked through: one block may hold millions.
                for (auto const index: _function.block(BlockId { blockIndex }).instructions)
                {
                    if (auto polled = poll.step(1 + known.size()); !polled)
                        return polled;
                    auto const& instruction = _function.instruction(index);
                    switch (instruction.operation)
                    {
                        case Operation::Removed: break;
                        case Operation::Load:
                            if (auto const access = loadOf(index); access)
                            {
                                if (auto const found = std::ranges::find_if(
                                        known, [&](Known const& entry) { return sameBytes(entry, *access); });
                                    found != known.end())
                                {
                                    _substitution.replace(access->value, _substitution.resolve(found->value));
                                    _function.remove(index);
                                    ++forwarded;
                                }
                                else
                                {
                                    if (known.size() == KnownCapacity)
                                        known.erase(known.begin());
                                    known.push_back(*access);
                                }
                            }
                            break;
                        case Operation::Store:
                            // Any address may alias the stored one: only the store's own bytes stay known.
                            known.clear();
                            if (auto const access = storeOf(index); access)
                                known.push_back(*access);
                            break;
                        default:
                            if (knownBytesAfter(instruction.operation) == KnownBytes::Forgotten)
                                known.clear();
                            break;
                    }
                }
            }
            if (!_substitution.isEmpty())
                _substitution.applyTo(_function);
            _context.statistics.add(PassStatistic::LoadsForwarded, forwarded);
            return {};
        }

      private:
        /// Whether @p entry's bytes are @p access's.
        [[nodiscard]] static bool sameBytes(Known const& entry, Known const& access) noexcept
        {
            return entry.address == access.address && entry.memory == access.memory
                   && entry.type == access.type;
        }

        /// The bytes the load at @p index reads, when it reads a whole value of its type (no narrower access,
        /// which extends); its result is the value.
        [[nodiscard]] std::optional<Known> loadOf(uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            auto const immediates =
                _function.immediates(instruction.immediates); // memory, size, extension, type
            auto const type = static_cast<Type>(immediates[3]);
            if (immediates[1] != intermediate::TypeTable[std::to_underlying(type)].bytes)
                return std::nullopt;
            return Known { .address = _function.operands(instruction.operands)[0],
                           .memory = immediates[0],
                           .type = type,
                           .value = _function.operands(instruction.results)[0] };
        }

        /// The bytes the store at @p index writes, when it writes the whole of its value (no narrower store,
        /// which wraps).
        [[nodiscard]] std::optional<Known> storeOf(uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            auto const immediates = _function.immediates(instruction.immediates); // memory, size
            auto const operands = _function.operands(instruction.operands);       // address, value
            auto const type = _function.typeOf(operands[1]);
            if (immediates[1] != intermediate::TypeTable[std::to_underlying(type)].bytes)
                return std::nullopt;
            return Known {
                .address = operands[0], .memory = immediates[0], .type = type, .value = operands[1]
            };
        }

        Function& _function;
        PassContext& _context;
        Substitution _substitution;
    };
} // namespace

PassOutcome forwardStoredValues(Function& function, PassContext& context)
{
    return StoreForwarding { function, context }.run();
}

} // namespace isoline::compiler::optimization
