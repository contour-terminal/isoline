// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ConstantExpression.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

namespace
{
    using binary::Opcode;

    /// The width of an extended-const operation's integers.
    enum class IntegerWidth : uint8_t
    {
        Bits32, ///< i32: computed in 64 bits and truncated, which wraps as i32 arithmetic does.
        Bits64, ///< i64.
    };

    /// One of extended-const's operations: its opcode, its operands' width, and what it computes on
    /// their bits, wrapping (unsigned arithmetic, so no operand traps or overflows).
    struct ArithmeticRow
    {
        Opcode opcode;                         ///< The instruction.
        IntegerWidth width;                    ///< Its operands' and result's width.
        uint64_t (*apply)(uint64_t, uint64_t); ///< Its result's bits from its operands' bits.
    };

    /// Extended-const's six operations: i32 and i64 add, sub and mul.
    constexpr auto ArithmeticTable = std::to_array<ArithmeticRow>({
        { .opcode = Opcode::I32Add,
          .width = IntegerWidth::Bits32,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs + rhs; } },
        { .opcode = Opcode::I32Sub,
          .width = IntegerWidth::Bits32,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs - rhs; } },
        { .opcode = Opcode::I32Mul,
          .width = IntegerWidth::Bits32,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs * rhs; } },
        { .opcode = Opcode::I64Add,
          .width = IntegerWidth::Bits64,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs + rhs; } },
        { .opcode = Opcode::I64Sub,
          .width = IntegerWidth::Bits64,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs - rhs; } },
        { .opcode = Opcode::I64Mul,
          .width = IntegerWidth::Bits64,
          .apply = [](uint64_t lhs, uint64_t rhs) { return lhs * rhs; } },
    });

    /// The bits of an integer operand of @p width. Precondition (checked): @p value is of that width.
    [[nodiscard]] uint64_t bitsOf(Value const& value, IntegerWidth width)
    {
        switch (width)
        {
            case IntegerWidth::Bits32:
                Require(std::holds_alternative<I32>(value));
                return std::get<I32>(value).bits;
            case IntegerWidth::Bits64:
                Require(std::holds_alternative<I64>(value));
                return std::get<I64>(value).bits;
        }
        // uncovered-begin(integer-width-exhausted)
        core::unreachable(); // every IntegerWidth is a case above
    }
    // uncovered-end(integer-width-exhausted)

    /// The value of @p width whose bits are @p bits, truncated to the width.
    [[nodiscard]] Value valueOf(uint64_t bits, IntegerWidth width)
    {
        switch (width)
        {
            case IntegerWidth::Bits32: return I32 { .bits = static_cast<uint32_t>(bits) };
            case IntegerWidth::Bits64: return I64 { .bits = bits };
        }
        // uncovered-begin(integer-width-exhausted)
        core::unreachable(); // every IntegerWidth is a case above
    }
    // uncovered-end(integer-width-exhausted)

    /// Applies the extended-const operation @p opcode to the two operands on top of @p stack, replacing
    /// them by its result. Precondition (checked): @p opcode is a row of ArithmeticTable, and the top
    /// two operands are of its width.
    void applyArithmetic(Opcode opcode, std::vector<Value>& stack)
    {
        auto const row = std::ranges::find(ArithmeticTable, opcode, &ArithmeticRow::opcode);
        Require(row != ArithmeticTable.end() && stack.size() >= 2);
        auto const rhs = bitsOf(stack.back(), row->width);
        stack.pop_back();
        auto const lhs = bitsOf(stack.back(), row->width);
        stack.back() = valueOf(row->apply(lhs, rhs), row->width);
    }

    /// Whether @p opcode is one of extended-const's operations (ArithmeticTable).
    [[nodiscard]] bool isArithmetic(Opcode opcode) noexcept
    {
        return std::ranges::contains(ArithmeticTable, opcode, &ArithmeticRow::opcode);
    }

    /// The largest payload an i31 holds: ref.i31 keeps an i32's low 31 bits.
    constexpr auto MaxI31Payload = (uint32_t { 1 } << 31) - 1;
} // namespace

std::optional<Value> constantOf(binary::Module const& module, binary::Instruction const& instruction)
{
    switch (instruction.opcode)
    {
        case Opcode::I32Const: return I32 { static_cast<uint32_t>(instruction.c) };
        case Opcode::I64Const: return I64 { instruction.c };
        case Opcode::F32Const: return F32 { static_cast<uint32_t>(instruction.c) };
        case Opcode::F64Const: return F64 { instruction.c };
        case Opcode::V128Const: return v128FromBytes(binary::v128LiteralOf(module, instruction));
        default: return std::nullopt;
    }
}

Value nullOf(binary::Instruction const& instruction, std::span<binary::SubType const> types) noexcept
{
    return nullReference(instruction.type.heap, SectionKinds { types });
}

Value functionReference(ModuleInstance const& instance, uint32_t index)
{
    return Ref { .kind = RefKind::Func,
                 .heap = { .kind = binary::AbstractHeapType::Func },
                 .address = instance.functions.at(index) };
}

namespace
{
    /// Moves the top @p count operands of @p stack, the deepest first, into a vector of their own: the
    /// pending values an allocation roots itself, so that they alias no cell the stack's source reports.
    /// Precondition (checked): the stack holds them.
    [[nodiscard]] std::vector<Value> popOperands(std::vector<Value>& stack, std::size_t count)
    {
        Require(stack.size() >= count);
        auto const first = stack.end() - static_cast<std::ptrdiff_t>(count);
        auto operands = std::vector<Value>(first, stack.end());
        stack.erase(first, stack.end());
        return operands;
    }

    /// The i32 operand on top of @p stack, popped. Precondition (checked): it is one.
    [[nodiscard]] uint32_t popI32(std::vector<Value>& stack)
    {
        Require(!stack.empty() && std::holds_alternative<I32>(stack.back()));
        auto const bits = std::get<I32>(stack.back()).bits;
        stack.pop_back();
        return bits;
    }

    /// @p reference viewed by the hierarchy of @p view's top (D2): any.convert_extern and extern.convert_any,
    /// which rewrite its heap and never its referent; a null becomes the bottom of that hierarchy.
    /// @param reference The reference.
    /// @param view Any or Extern.
    /// @return It, so viewed.
    [[nodiscard]] Ref viewedBy(Ref const& reference, binary::AbstractHeapType view) noexcept
    {
        if (reference.kind == RefKind::Null)
            return nullReference(binary::HeapType { .kind = view });
        return Ref { .kind = reference.kind, .heap = { .kind = view }, .address = reference.address };
    }

    /// A GC instruction of a constant expression: the reference it makes, in @p store, of the instruction
    /// @p instruction of @p instance from the operands on top of @p stack, which it pops; an allocation's
    /// type is its first immediate, array.new_fixed's count its second.
    using Allocation = std::expected<Ref, Trap> (*)(Store& store,
                                                    ModuleInstance const& instance,
                                                    binary::Instruction const& instruction,
                                                    std::vector<Value>& stack);

    /// One GC instruction a constant expression may hold.
    struct AllocationRow
    {
        Opcode opcode;         ///< The instruction.
        Allocation allocation; ///< The reference it makes.
    };

    /// Converts the reference on top of @p stack, popped, to the hierarchy of View's top (viewedBy()).
    /// Precondition (checked): it is a reference.
    template <binary::AbstractHeapType View>
    [[nodiscard]] std::expected<Ref, Trap> convertTo(Store& /*store*/,
                                                     ModuleInstance const& /*instance*/,
                                                     binary::Instruction const& /*instruction*/,
                                                     std::vector<Value>& stack)
    {
        Require(!stack.empty() && std::holds_alternative<Ref>(stack.back()));
        auto const reference = std::get<Ref>(stack.back());
        stack.pop_back();
        return viewedBy(reference, View);
    }

    /// Every GC instruction a constant expression may hold, and the reference each makes: an object it
    /// allocates, an i31, or a conversion's view.
    constexpr auto AllocationTable = std::to_array<AllocationRow>({
        { .opcode = Opcode::StructNew,
          .allocation =
              [](Store& store,
                 ModuleInstance const& instance,
                 binary::Instruction const& instruction,
                 std::vector<Value>& stack) {
                  auto const type = instance.types.at(instruction.a);
                  auto const count =
                      std::get<binary::StructType>(store.subType(type).composite).fields.size();
                  auto fields = popOperands(stack, count);
                  return store.allocateStruct(type, fields);
              } },
        { .opcode = Opcode::StructNewDefault,
          .allocation =
              [](Store& store,
                 ModuleInstance const& instance,
                 binary::Instruction const& instruction,
                 std::vector<Value>& /*stack*/) {
                  auto const type = instance.types.at(instruction.a);
                  auto const& structType = std::get<binary::StructType>(store.subType(type).composite);
                  auto fields = std::vector<Value> {};
                  fields.reserve(structType.fields.size());
                  for (auto const& field: structType.fields)
                      fields.push_back(
                          defaultValue(binary::unpackedType(field.storage), StoreKinds { &store }));
                  return store.allocateStruct(type, fields);
              } },
        { .opcode = Opcode::ArrayNew,
          .allocation =
              [](Store& store,
                 ModuleInstance const& instance,
                 binary::Instruction const& instruction,
                 std::vector<Value>& stack) {
                  auto const type = instance.types.at(instruction.a);
                  auto const length = popI32(stack);
                  auto pending = popOperands(stack, 1);
                  return store.allocateArray(type, length, ArrayInit { .fill = ArrayFill::Repeat }, pending);
              } },
        { .opcode = Opcode::ArrayNewDefault,
          .allocation =
              [](Store& store,
                 ModuleInstance const& instance,
                 binary::Instruction const& instruction,
                 std::vector<Value>& stack) {
                  auto const type = instance.types.at(instruction.a);
                  return store.allocateArray(type, popI32(stack), ArrayInit {}, {});
              } },
        { .opcode = Opcode::ArrayNewFixed,
          .allocation =
              [](Store& store,
                 ModuleInstance const& instance,
                 binary::Instruction const& instruction,
                 std::vector<Value>& stack) {
                  auto pending = popOperands(stack, instruction.b);
                  return store.allocateArray(instance.types.at(instruction.a),
                                             instruction.b,
                                             ArrayInit { .fill = ArrayFill::Each },
                                             pending);
              } },
        { .opcode = Opcode::RefI31,
          .allocation = [](Store& /*store*/,
                           ModuleInstance const& /*instance*/,
                           binary::Instruction const& /*instruction*/,
                           std::vector<Value>& stack) -> std::expected<Ref, Trap> {
              return Ref { .kind = RefKind::I31,
                           .heap = { .kind = binary::AbstractHeapType::Any },
                           .address = popI32(stack) & MaxI31Payload };
          } },
        { .opcode = Opcode::AnyConvertExtern, .allocation = convertTo<binary::AbstractHeapType::Any> },
        { .opcode = Opcode::ExternConvertAny, .allocation = convertTo<binary::AbstractHeapType::Extern> },
    });

    /// Evaluates the GC instruction @p instruction of a constant expression of @p instance on @p stack.
    /// Precondition (checked): it is one of AllocationTable's rows, its operands on top of @p stack.
    /// @return Nothing, or the trap of an allocation (AllocationLimitExceeded, or a poll's).
    [[nodiscard]] std::expected<void, Trap> applyGarbageCollection(Store& store,
                                                                   ModuleInstance const& instance,
                                                                   binary::Instruction const& instruction,
                                                                   std::vector<Value>& stack)
    {
        auto const row = std::ranges::find(AllocationTable, instruction.opcode, &AllocationRow::opcode);
        Require(row != AllocationTable.end());
        auto const made = row->allocation(store, instance, instruction, stack);
        if (!made)
            return std::unexpected { made.error() };
        stack.emplace_back(*made);
        return {};
    }
} // namespace

std::expected<Value, Trap> evaluateConstantExpression(Store& store,
                                                      uint32_t moduleInstance,
                                                      binary::ConstExpr const& expression)
{
    // The decoder ends every constant expression with end, and only there.
    Require(!expression.empty() && expression.back().opcode == Opcode::End);
    auto const& instance = store.moduleInstance(moduleInstance);
    auto stack = std::vector<Value> {};
    auto roots = garbagecollection::VectorRoots<Value, garbagecollection::RootEncoding::ValueCell> { stack };
    auto const registration = garbagecollection::RootSourceRegistration { store.rootSources(), roots };
    for (auto const& instruction: std::span { expression }.first(expression.size() - 1))
    {
        if (auto const constant = constantOf(*instance.module, instruction))
        {
            stack.push_back(*constant);
            continue;
        }
        switch (instruction.opcode)
        {
            case Opcode::GlobalGet:
                stack.push_back(store.global(instance.globals.at(instruction.a)).value());
                break;
            case Opcode::RefNull: stack.push_back(nullOf(instruction, instance.module->types)); break;
            case Opcode::RefFunc: stack.push_back(functionReference(instance, instruction.a)); break;
            default:
                if (isArithmetic(instruction.opcode))
                    applyArithmetic(instruction.opcode, stack);
                else if (auto const applied = applyGarbageCollection(store, instance, instruction, stack);
                         !applied)
                    return std::unexpected { applied.error() };
                break;
        }
    }
    Require(stack.size() == 1);
    return stack.back();
}

} // namespace isoline::runtime
