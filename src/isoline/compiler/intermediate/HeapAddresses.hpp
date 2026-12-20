// SPDX-License-Identifier: Apache-2.0
#pragma once

// The GC heap's addresses in the intermediate representation (P20b; Decisions D4, D5, D12), as data: which
// operations define a heap address, which take one, and at which operations a collection may run. A
// collection may move every object and move the heap itself (D4), so the heap base and every address derived
// from it are good only in the stretch of code no collection site interrupts (MemoryStretches with
// StretchBoundary::Collection): the verifier refuses any other use
// (VerifierErrorCode::HeapBaseAcrossSafepoint, DerivedAddressAcrossSafepoint), and translation loads the base
// again after every safepoint.

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>

#include <isoline/compiler/intermediate/Operation.hpp>

namespace isoline::compiler::intermediate
{

/// What a value is of the GC heap's addresses.
enum class HeapAddress : uint8_t
{
    None,    ///< No heap address.
    Base,    ///< The heap's base: heapBase's result, a context value of the safepoint-reload set.
    Derived, ///< An address computed from the base: checkArrayIndex's, an element's.
};

/// One operation whose result is a heap address.
struct HeapAddressRow
{
    Operation operation; ///< The operation.
    HeapAddress address; ///< What its result is.
};

/// The operations whose result is a heap address, in Operation order; every other operation's is none.
inline constexpr auto HeapAddressTable = std::to_array<HeapAddressRow>({
    { .operation = Operation::HeapBase, .address = HeapAddress::Base },
    { .operation = Operation::CheckArrayIndex, .address = HeapAddress::Derived },
});

static_assert(isInOperationOrder(HeapAddressTable, &HeapAddressRow::operation),
              "HeapAddressTable must name each operation once, in Operation order");

/// What the result of @p operation is of the heap's addresses (HeapAddressTable).
[[nodiscard]] constexpr HeapAddress heapAddressOf(Operation operation) noexcept
{
    for (auto const& row: HeapAddressTable)
        if (row.operation == operation)
            return row.address;
    return HeapAddress::None;
}

/// Which heap addresses an access's pointer operand admits.
enum class HeapPointer : uint8_t
{
    BaseOnly,      ///< The base: an access of an object's header (its length, its TypeId).
    BaseOrDerived, ///< The base, for a struct's field, or an element's derived address, for an array's.
};

/// One operation that reaches the heap through a pointer operand.
struct HeapAccessRow
{
    Operation operation; ///< The operation.
    uint8_t operand;     ///< Which of its operands is the pointer.
    HeapPointer admits;  ///< Which heap addresses it takes.
};

/// Every operation that reaches the heap through a pointer, in Operation order: the verifier holds the
/// pointer to a heap address of the kinds its row admits (VerifierErrorCode::UnguardedAddress otherwise).
inline constexpr auto HeapAccessTable = std::to_array<HeapAccessRow>({
    { .operation = Operation::LoadField, .operand = 0, .admits = HeapPointer::BaseOrDerived },
    { .operation = Operation::StoreField, .operand = 0, .admits = HeapPointer::BaseOrDerived },
    { .operation = Operation::ArrayLength, .operand = 0, .admits = HeapPointer::BaseOnly },
    { .operation = Operation::CheckArrayIndex, .operand = 0, .admits = HeapPointer::BaseOnly },
    { .operation = Operation::TestCast, .operand = 0, .admits = HeapPointer::BaseOnly },
    { .operation = Operation::CopyArrayInline, .operand = 0, .admits = HeapPointer::BaseOnly },
});

static_assert(isInOperationOrder(HeapAccessTable, &HeapAccessRow::operation),
              "HeapAccessTable must name each operation once, in Operation order");

/// The row of @p operation in HeapAccessTable; none when it reaches no heap address.
[[nodiscard]] constexpr std::optional<HeapAccessRow> heapAccessOf(Operation operation) noexcept
{
    for (auto const& row: HeapAccessTable)
        if (row.operation == operation)
            return row;
    return std::nullopt;
}

/// Whether @p access admits a pointer that is @p address.
[[nodiscard]] constexpr bool admitsPointer(HeapAccessRow const& access, HeapAddress address) noexcept
{
    switch (access.admits)
    {
        case HeapPointer::BaseOnly: return address == HeapAddress::Base;
        case HeapPointer::BaseOrDerived: return address != HeapAddress::None;
    }
    return false; // uncovered(heap-pointer-without-case)
}

/// The operations at which a collection may run (D5: calls, allocations and throws, never polls), in
/// Operation order: a call of the function index space, whose callee or host function may allocate or
/// collect, whether or not it carries a safepoint's fields; a runtime stub's call, which may suspend the
/// fiber (a wait under WaitPolicy::Suspend) while another fiber's allocation collects; an allocation; and a
/// throw, whose exception is allocated. A bulk array operation only polls, and collects nothing.
inline constexpr auto CollectionSiteTable = std::to_array({
    Operation::Call,
    Operation::CallIndirect,
    Operation::CallReference,
    Operation::CallImport,
    Operation::CallStub,
    Operation::AllocateStruct,
    Operation::AllocateArray,
    Operation::Throw,
    Operation::ThrowReference,
});

static_assert(isInOperationOrder(CollectionSiteTable, std::identity {})
                  && std::ranges::all_of(AllocationTable,
                                         [](Operation operation) {
                                             return std::ranges::contains(CollectionSiteTable, operation);
                                         }),
              "CollectionSiteTable must name each operation once, in Operation order, every allocation among "
              "them");

/// Whether a collection may run at @p operation (CollectionSiteTable).
[[nodiscard]] constexpr bool mayCollect(Operation operation) noexcept
{
    return std::ranges::contains(CollectionSiteTable, operation);
}

} // namespace isoline::compiler::intermediate
