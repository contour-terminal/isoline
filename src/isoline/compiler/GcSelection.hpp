// SPDX-License-Identifier: Apache-2.0
#pragma once

// What both backends' garbage-collection groups read of an allocation, a bulk array operation and a cast
// (P20b Tasks 23 and 24): the instruction each stub executes for an IR immediate, the reference kinds an
// abstract heap's cast passes, and a type's supertype depth. Target-neutral, so that x86-64's and arm64's
// selectors decide alike.

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::compiler
{

/// One ArraySource: the array.new instruction the AllocateObject stub executes for it (P20b).
struct ArraySourceOpcode
{
    intermediate::ArraySource source; ///< The source; equal to the row's index.
    binary::Opcode opcode;            ///< Its instruction.
};

/// Every ArraySource's instruction, in enumerator order.
inline constexpr auto ArraySourceOpcodeTable = std::to_array<ArraySourceOpcode>({
    { intermediate::ArraySource::Default, binary::Opcode::ArrayNewDefault },
    { intermediate::ArraySource::Fill, binary::Opcode::ArrayNew },
    { intermediate::ArraySource::Fixed, binary::Opcode::ArrayNewFixed },
    { intermediate::ArraySource::Data, binary::Opcode::ArrayNewData },
    { intermediate::ArraySource::Element, binary::Opcode::ArrayNewElem },
});

static_assert(meta::firstMisplacedRow<intermediate::LastArraySource>(ArraySourceOpcodeTable,
                                                                     &ArraySourceOpcode::source)
                  == meta::NoMisplacedRow,
              "ArraySourceOpcodeTable has one row per ArraySource, at its enumerator's index");

/// One BulkArrayKind: the instruction the BulkArray stub executes for it (P20b).
struct BulkArrayOpcode
{
    intermediate::BulkArrayKind kind; ///< The kind; equal to the row's index.
    binary::Opcode opcode;            ///< Its instruction.
};

/// Every BulkArrayKind's instruction, in enumerator order.
inline constexpr auto BulkArrayOpcodeTable = std::to_array<BulkArrayOpcode>({
    { intermediate::BulkArrayKind::Fill, binary::Opcode::ArrayFill },
    { intermediate::BulkArrayKind::Copy, binary::Opcode::ArrayCopy },
    { intermediate::BulkArrayKind::InitData, binary::Opcode::ArrayInitData },
    { intermediate::BulkArrayKind::InitElement, binary::Opcode::ArrayInitElem },
});

static_assert(meta::firstMisplacedRow<intermediate::LastBulkArrayKind>(BulkArrayOpcodeTable,
                                                                       &BulkArrayOpcode::kind)
                  == meta::NoMisplacedRow,
              "BulkArrayOpcodeTable has one row per BulkArrayKind, at its enumerator's index");

/// The reference kinds a cast to the abstract heap @p heap passes (a backend's testKinds()): bit k for
/// RefKind k, a null's bit 0 where @p nullable says. Its hierarchy's top passes every non-null reference, a
/// bottom none, an abstract heap between them the kinds runtime::CastTable lists for it (D2).
/// @param heap The cast's abstract heap.
/// @param nullable Whether a null passes.
/// @return The mask.
[[nodiscard]] constexpr uint32_t kindsAcceptedBy(binary::AbstractHeapType heap,
                                                 binary::Nullable nullable) noexcept
{
    auto const bitOf = [](runtime::RefKind kind) {
        return uint32_t { 1 } << std::to_underlying(kind);
    };
    auto kinds = nullable == binary::Nullable::Yes ? bitOf(runtime::RefKind::Null) : uint32_t { 0 };
    switch (validate::HeapTable[static_cast<std::size_t>(heap)].rank)
    {
        case validate::HeapRank::Top:
            return kinds | ((bitOf(runtime::LastRefKind) << 1) - 1 - bitOf(runtime::RefKind::Null));
        case validate::HeapRank::Abstract:
            for (auto const& row: runtime::CastTable)
                if (row.heap == heap)
                    kinds |= bitOf(row.kind);
            return kinds;
        // A bottom passes no kind but a null; a defined heap is never asked for (its casts are
        // testDefinedCast()'s), so it shares their line.
        case validate::HeapRank::Bottom:
        case validate::HeapRank::BelowAll:
        case validate::HeapRank::Defined: break;
    }
    return kinds;
}

static_assert(kindsAcceptedBy(binary::AbstractHeapType::Eq, binary::Nullable::No)
                  == ((1U << std::to_underlying(runtime::RefKind::Struct))
                      | (1U << std::to_underlying(runtime::RefKind::Array))
                      | (1U << std::to_underlying(runtime::RefKind::I31))),
              "eq passes every GC object and i31");

/// The depth of type @p typeIndex of @p module: its declared supertypes, as deep as the display the store
/// interns for its chain (D11).
/// @param module The module.
/// @param typeIndex A type index of it.
/// @return The depth.
[[nodiscard]] inline uint32_t supertypeDepthOf(binary::Module const& module, uint32_t typeIndex)
{
    auto depth = uint32_t { 0 };
    for (auto type = module.types.at(typeIndex).supertype; type; type = module.types.at(*type).supertype)
        ++depth;
    return depth;
}

} // namespace isoline::compiler
