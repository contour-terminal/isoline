// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/Atomics.hpp>

#include <core/Assert.hpp>

namespace isoline::compiler::translation
{

namespace
{
    /// One read-modify-write's plain operation on an unshared memory, per value type.
    struct PlainOperationRow
    {
        binary::AtomicOperation operation; ///< The read-modify-write.
        intermediate::Operation i32;       ///< Its operation on an I32.
        intermediate::Operation i64;       ///< Its operation on an I64.
    };

    /// Every read-modify-write that computes what it writes (an exchange writes its operand as it is).
    constexpr auto PlainOperationTable = std::to_array<PlainOperationRow>({
        { binary::AtomicOperation::Add, intermediate::Operation::I32Add, intermediate::Operation::I64Add },
        { binary::AtomicOperation::Sub, intermediate::Operation::I32Sub, intermediate::Operation::I64Sub },
        { binary::AtomicOperation::And, intermediate::Operation::I32And, intermediate::Operation::I64And },
        { binary::AtomicOperation::Or, intermediate::Operation::I32Or, intermediate::Operation::I64Or },
        { binary::AtomicOperation::Xor, intermediate::Operation::I32Xor, intermediate::Operation::I64Xor },
    });
} // namespace

std::optional<intermediate::Operation> plainOperationOf(binary::AtomicOperation operation,
                                                        intermediate::Type type) noexcept
{
    for (auto const& row: PlainOperationTable)
        if (row.operation == operation)
            return type == intermediate::Type::I64 ? row.i64 : row.i32;
    return std::nullopt;
}

} // namespace isoline::compiler::translation
