// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Expression.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Number.hpp>
#include <isoline/dwarf/detail/Operators.hpp>

namespace isoline::dwarf
{

namespace
{

    using detail::Carry;
    using detail::Extent;
    using detail::Narrowing;
    using detail::Number;
    using detail::NumberKind;
    using detail::NumberResult;
    using detail::Operator;
    using detail::OperatorKind;

    using Outcome = std::expected<void, ErrorCode>;

    constexpr auto BitsPerByte = 8U;

    /// The version of DWARF that has DW_OP_convert.
    constexpr auto ConvertVersion = uint16_t { 5 };

    /// The index a linker writes for a global that it dropped.
    constexpr auto DroppedGlobal = uint32_t { 0xffff'ffff };

    /// The little-endian number in @p bytes, at most 8.
    [[nodiscard]] uint64_t numberIn(std::span<std::byte const> bytes) noexcept
    {
        auto value = uint64_t { 0 };
        for (auto const byte: bytes | std::views::reverse)
            value = (value << BitsPerByte) | std::to_integer<uint64_t>(byte);
        return value;
    }

    /// Where a variable or a piece of it is.
    struct Place
    {
        decltype(Piece::where) where;
        uint32_t width = 0;            ///< The bits that are there: of a Wasm value or a constant.
        Extent extent = Extent::Exact; ///< Extent::OnlyWide for a constant that is right for 8 bytes alone.
    };

    /// A value on the stack: a number, or a Wasm value too wide to compute with, which has no bits here.
    struct StackValue
    {
        std::optional<Number> number;

        /// The number to compute with.
        [[nodiscard]] NumberResult usable() const
        {
            if (!number.has_value())
                return std::unexpected { ErrorCode::UnsupportedForm };
            return *number;
        }
    };

    /// The constant that holds @p number.
    [[nodiscard]] Place constantOf(Number const& number)
    {
        auto constant =
            Constant { .size = static_cast<uint8_t>((number.width + BitsPerByte - 1) / BitsPerByte) };
        auto const bits = number.kind == NumberKind::Signed ? detail::signExtended(number) : number.bits;
        for (auto const index: std::views::iota(uint8_t { 0 }, constant.size))
            constant.bytes[index] = static_cast<std::byte>(bits >> (BitsPerByte * index));
        return Place { .where = constant, .width = constant.size * BitsPerByte, .extent = number.extent };
    }

    /// The integer types DW_OP_convert is followed to.
    struct ConvertibleRow
    {
        Encoding encoding;
        NumberKind kind;
    };
    constexpr auto Convertibles = std::to_array<ConvertibleRow>({
        { .encoding = Encoding::Signed, .kind = NumberKind::Signed },
        { .encoding = Encoding::SignedChar, .kind = NumberKind::Signed },
        { .encoding = Encoding::Unsigned, .kind = NumberKind::Unsigned },
        { .encoding = Encoding::UnsignedChar, .kind = NumberKind::Unsigned },
    });

    /// The bits of the type @p name that LLVM makes for DW_OP_convert, such as "DW_ATE_signed_1". LLVM gives
    /// it the byte size alone, 1 for one bit; read as 8 bits, the number would be extended by a wrong sign.
    [[nodiscard]] std::optional<uint64_t> bitsInName(std::string_view name)
    {
        if (!name.starts_with("DW_ATE_"))
            return std::nullopt;
        auto bits = uint64_t { 0 };
        for (auto const digit: name.substr(name.rfind('_') + 1))
        {
            // No type has so many bits, which keeps the number from overflowing.
            if (digit < '0' || digit > '9' || bits > WasmValueSize * BitsPerByte)
                return std::nullopt;
            bits = (bits * 10) + static_cast<uint64_t>(digit - '0');
        }
        return bits;
    }

    /// The number the attribute @p name of @p entry gives; nothing if there is none, or none to read.
    [[nodiscard]] std::optional<uint64_t> unsignedOf(Entry const& entry, At name)
    {
        auto const attribute = entry.attribute(name);
        if (!attribute.has_value() || !attribute->has_value())
            return std::nullopt;
        auto const value = (*attribute)->asUnsigned();
        return value.has_value() ? std::optional { *value } : std::nullopt;
    }

    /// The bits of the values of the base type @p type; nothing if it does not say.
    [[nodiscard]] std::optional<uint64_t> widthOf(Entry const& type)
    {
        if (auto const bits = unsignedOf(type, At::BitSize); bits.has_value())
            return bits;
        auto const bytes = unsignedOf(type, At::ByteSize);
        if (!bytes.has_value() || *bytes > WasmValueSize)
            return std::nullopt;
        auto const name = type.attribute(At::Name);
        if (name.has_value() && name->has_value())
            if (auto const text = (*name)->asString(); text.has_value())
                if (auto const bits = bitsInName(*text);
                    bits.has_value() && *bits <= *bytes * BitsPerByte && *bits > (*bytes - 1) * BitsPerByte)
                    return bits;
        return *bytes * BitsPerByte;
    }

    /// One evaluation of an expression.
    class Evaluator
    {
      public:
        Evaluator(std::span<std::byte const> expression,
                  Unit const& unit,
                  std::optional<Location> const& frameBase,
                  ITarget& target,
                  Limits const& limits):
            _expression { expression },
            _unit { unit },
            _frameBase { frameBase },
            _target { target },
            _limits { limits },
            _addressWidth { static_cast<uint8_t>(unit.addressSize() * BitsPerByte) },
            _narrowing { unit.version() < ConvertVersion ? Narrowing::Unstated : Narrowing::Stated },
            _reader { expression, SectionId::Info, _counters }
        {
        }

        /// Runs the expression.
        [[nodiscard]] Location run(std::optional<uint64_t> firstOnStack, VariableSize variable)
        {
            auto failure = firstOnStack.has_value() ? pushAddress(*firstOnStack) : Outcome {};
            if (failure.has_value())
                failure = runOperators();
            if (!failure.has_value())
                return Location { { Piece { .where = Unavailable { failure.error() } } } };
            if (_pieces.empty())
                return Location { { Piece { .where = placeOf(variable.bytes * BitsPerByte).where } } };
            return Location { std::move(_pieces) };
        }

      private:
        /// The operators since the last piece, which describe one place.
        struct Group
        {
            uint32_t operators = 0;              ///< How many there were.
            std::optional<InWasm> wasm {};       ///< What the first of them pushed, if a Wasm value.
            uint32_t wasmWidth = 0;              ///< The bits of that value.
            std::optional<ErrorCode> failure {}; ///< Why the place is not known.
            std::optional<Place> place {}; ///< The place, once an operator names one that is no address.
        };

        /// Runs up to the end.
        /// @return Why nothing at all is known.
        [[nodiscard]] Outcome runOperators()
        {
            auto steps = uint32_t { 0 };
            while (!_reader.atEnd())
            {
                if (steps == _limits.expressionSteps)
                    return std::unexpected { ErrorCode::LimitReached };
                ++steps;
                auto const next = detail::readOperator(_reader, _unit.addressSize());
                if (!next.has_value())
                    return std::unexpected { next.error().code };
                if (auto const done = step(*next); !done.has_value())
                    return done;
            }
            // Behind the last piece nothing says how large another one is.
            if (!_pieces.empty() && _group.operators != 0)
                return std::unexpected { ErrorCode::BadForm };
            return {};
        }

        /// Runs one operator.
        /// @return Why nothing at all is known, not even the pieces before or behind.
        [[nodiscard]] Outcome step(Operator const& next)
        {
            if (next.kind == OperatorKind::Piece)
            {
                if (next.operands[0] > std::numeric_limits<uint32_t>::max() / BitsPerByte)
                    return std::unexpected { ErrorCode::LimitReached };
                return endPiece(next.operands[0] * BitsPerByte, 0);
            }
            if (next.kind == OperatorKind::BitPiece)
                return endPiece(next.operands[0], next.operands[1]);
            if (_group.place.has_value())
                return std::unexpected { ErrorCode::BadForm };
            ++_group.operators;
            if (_group.failure.has_value())
            {
                // Where the next piece begins depends on a jump, which may depend on what failed.
                if (next.kind == OperatorKind::Skip || next.kind == OperatorKind::Branch)
                    return std::unexpected { *_group.failure };
                return {};
            }
            if (auto const done = execute(next); !done.has_value())
            {
                if (done.error() == ErrorCode::LimitReached)
                    return done;
                _group.failure = done.error();
            }
            return {};
        }

        /// The place that the operators since the last piece describe.
        [[nodiscard]] Place place() const
        {
            if (_group.failure.has_value())
                return Place { .where = Unavailable { *_group.failure } };
            if (_group.place.has_value())
                return *_group.place;
            if (_group.operators == 0)
                return Place { .where = Unavailable { ErrorCode::BadOffset } };
            if (_stack.empty())
                return Place { .where = Unavailable { ErrorCode::BadForm } };
            auto const address =
                _stack.back().usable().and_then(std::bind_front(&Evaluator::toAddress, this));
            if (!address.has_value())
                return Place { .where = Unavailable { address.error() } };
            return Place { .where = InMemory { *address } };
        }

        /// The place, for a variable or a piece of @p size bits, 0 if that is not known.
        [[nodiscard]] Place placeOf(uint64_t size) const
        {
            auto const found = place();
            if (found.extent == Extent::OnlyWide && size != detail::MaxNumberWidth)
                return Place { .where = Unavailable { ErrorCode::BadForm } };
            return found;
        }

        /// Ends a piece of @p size bits, which begin @p offset bits into the place described.
        [[nodiscard]] Outcome endPiece(uint64_t size, uint64_t offset)
        {
            constexpr auto Most = uint64_t { std::numeric_limits<uint32_t>::max() };
            if (size > Most || offset > Most)
                return std::unexpected { ErrorCode::LimitReached };
            auto const found = placeOf(offset == 0 ? size : 0);
            _group = {};
            _stack.clear();
            // A size of 0 in a Piece would mean the whole variable.
            if (size == 0)
                return {};
            auto const bits = static_cast<uint32_t>(size);
            auto const first = static_cast<uint32_t>(offset);
            auto const isBounded =
                std::holds_alternative<InWasm>(found.where) || std::holds_alternative<Constant>(found.where);
            // How many of the bits are there.
            auto const known = isBounded ? std::min(bits, found.width - std::min(first, found.width)) : bits;
            if (known != 0)
                _pieces.push_back(Piece { .where = found.where, .bitSize = known, .bitOffset = first });
            if (known != bits)
                _pieces.push_back(
                    Piece { .where = Unavailable { ErrorCode::BadOffset }, .bitSize = bits - known });
            return {};
        }

        /// Runs an operator that is no piece.
        [[nodiscard]] Outcome execute(Operator const& next)
        {
            auto const operand = next.operands[0];
            switch (next.kind)
            {
                case OperatorKind::Nop: return {};
                case OperatorKind::PushLiteral:
                    return pushLiteral(std::to_underlying(next.op) - std::to_underlying(Op::Lit0));
                case OperatorKind::PushConstant: return pushLiteral(operand);
                case OperatorKind::PushAddress: return pushAddress(operand);
                case OperatorKind::PushAddressIndex:
                    return _unit.addressAt(operand)
                        .transform_error([](Error const& error) { return error.code; })
                        .and_then([this](uint64_t address) { return pushAddress(address); });
                case OperatorKind::PushFrameOffset: return pushFrameOffset(operand);
                case OperatorKind::PushWasm: return pushWasm(operand, next.operands[1]);
                case OperatorKind::Duplicate: return pick(0);
                case OperatorKind::Over: return pick(1);
                case OperatorKind::Pick: return pick(operand);
                case OperatorKind::Drop: return pop().transform([](StackValue const&) {});
                case OperatorKind::Swap: return rotate(2);
                case OperatorKind::Rotate: return rotate(3);
                case OperatorKind::Unary:
                    return popNumber().and_then(
                        [&](Number const& top) { return pushResult(next.op, top, top); });
                case OperatorKind::Binary:
                    return popNumber().and_then([&](Number const& right) {
                        return popNumber().and_then(
                            [&](Number const& left) { return pushResult(next.op, left, right); });
                    });
                case OperatorKind::AddConstant:
                    return popNumber().and_then([&](Number const& left) {
                        return detail::addOffset(left, operand).and_then([this](Number const& sum) {
                            return push({ sum });
                        });
                    });
                case OperatorKind::Dereference: return dereference(_unit.addressSize());
                case OperatorKind::DereferenceSized: return dereference(operand);
                case OperatorKind::Convert: return convert(operand);
                case OperatorKind::Skip: return jump(operand);
                case OperatorKind::Branch:
                    return popNumber()
                        .and_then([](Number const& condition) {
                            return detail::compute(Op::Ne, condition, Number {}, Narrowing::Stated);
                        })
                        .and_then([&](Number const& holds) {
                            return holds.bits != 0 ? jump(operand) : Outcome {};
                        });
                case OperatorKind::ImplicitValue: return setConstant(next.block);
                case OperatorKind::StackValue: return setStackValue();
                case OperatorKind::Unsupported:
                case OperatorKind::Piece:
                case OperatorKind::BitPiece: break;
            }
            return std::unexpected { ErrorCode::UnsupportedForm };
        }

        [[nodiscard]] Outcome push(StackValue const& value)
        {
            if (_stack.size() >= _limits.expressionStack)
                return std::unexpected { ErrorCode::LimitReached };
            _stack.push_back(value);
            return {};
        }

        [[nodiscard]] Outcome pushLiteral(uint64_t bits) { return push({ Number { .bits = bits } }); }

        /// Pushes an address, or a number of its width.
        [[nodiscard]] Outcome pushAddress(uint64_t address)
        {
            auto const number = detail::numberOf(address, _addressWidth);
            if (number.bits != address || isDeadAddress(address, _unit.addressSize()))
                return std::unexpected { ErrorCode::BadOffset };
            return push({ number });
        }

        [[nodiscard]] Outcome pushResult(Op op, Number const& left, Number const& right)
        {
            return detail::compute(op, left, right, _narrowing).and_then([this](Number const& result) {
                return push({ result });
            });
        }

        [[nodiscard]] std::expected<StackValue, ErrorCode> pop()
        {
            if (_stack.empty())
                return std::unexpected { ErrorCode::BadForm };
            auto const top = _stack.back();
            _stack.pop_back();
            return top;
        }

        [[nodiscard]] NumberResult popNumber()
        {
            return pop().and_then([](StackValue const& top) { return top.usable(); });
        }

        /// Pushes the value that lies @p depth values below the topmost.
        [[nodiscard]] Outcome pick(uint64_t depth)
        {
            if (depth >= _stack.size())
                return std::unexpected { ErrorCode::BadForm };
            auto const value = _stack[_stack.size() - 1 - static_cast<std::size_t>(depth)];
            return push(value);
        }

        /// Moves the topmost value below the @p count - 1 values under it.
        [[nodiscard]] Outcome rotate(std::size_t count)
        {
            if (_stack.size() < count)
                return std::unexpected { ErrorCode::BadForm };
            auto const part = std::span { _stack }.last(count);
            std::ranges::rotate(part, part.end() - 1);
            return {};
        }

        /// The address that @p number is.
        [[nodiscard]] std::expected<uint64_t, ErrorCode> toAddress(Number const& number) const
        {
            if (number.carry == Carry::Yes)
                return std::unexpected { ErrorCode::BadOffset };
            // One that is narrower does not tell all of the address; one that does not fit is none, nor is
            // one that is meant wider.
            if (number.width < _addressWidth || number.extent == Extent::Lost
                || number.extent == Extent::OnlyWide
                || detail::numberOf(number.bits, _addressWidth).bits != number.bits)
                return std::unexpected { ErrorCode::BadForm };
            return number.bits;
        }

        /// What a Wasm value holds.
        [[nodiscard]] std::expected<WasmBits, ErrorCode> readWasm(InWasm const& where)
        {
            if (where.space == WasmSpace::Global && where.index == DroppedGlobal)
                return std::unexpected { ErrorCode::BadOffset };
            auto const value = _target.readWasm(where.space, where.index);
            if (!value.has_value() || value->size == 0 || value->size > WasmValueSize)
                return std::unexpected { ErrorCode::BadOffset };
            return *value;
        }

        /// The number in the first @p size of @p bytes, those of a Wasm value or a constant, if it can be
        /// computed with.
        [[nodiscard]] StackValue valueIn(std::span<std::byte const> bytes, uint8_t size) const
        {
            if (size > sizeof(uint64_t))
                return {};
            auto const isWidthStated = size != sizeof(uint64_t) || _narrowing == Narrowing::Stated;
            return { detail::numberOf(numberIn(bytes.first(size)),
                                      static_cast<uint8_t>(size * BitsPerByte),
                                      NumberKind::Plain,
                                      isWidthStated ? Extent::Exact : Extent::Either) };
        }

        [[nodiscard]] Outcome pushWasm(uint64_t kind, uint64_t index)
        {
            // The kinds of place, by number; the last is a global whose index a linker filled in.
            constexpr auto Spaces =
                std::array { WasmSpace::Local, WasmSpace::Global, WasmSpace::Operand, WasmSpace::Global };
            if (kind >= Spaces.size() || index > std::numeric_limits<uint32_t>::max())
                return std::unexpected { ErrorCode::BadForm };
            auto const where = InWasm { .space = Spaces[static_cast<std::size_t>(kind)],
                                        .index = static_cast<uint32_t>(index) };
            return readWasm(where).and_then([&](WasmBits const& value) {
                if (_group.operators == 1)
                {
                    _group.wasm = where;
                    _group.wasmWidth = value.size * BitsPerByte;
                }
                return push(valueIn(value.bytes, value.size));
            });
        }

        /// The frame base's value: the content of a Wasm value, the bytes of a constant, or an address.
        [[nodiscard]] std::expected<uint64_t, ErrorCode> frameBase()
        {
            if (!_frameBase.has_value() || _frameBase->pieces.size() != 1
                || _frameBase->pieces.front().bitSize != 0)
                return std::unexpected { ErrorCode::BadOffset };
            auto const& where = _frameBase->pieces.front().where;
            if (auto const* const unavailable = std::get_if<Unavailable>(&where))
                return std::unexpected { unavailable->why };
            if (auto const* const memory = std::get_if<InMemory>(&where))
                return memory->address;
            auto value = std::expected<StackValue, ErrorCode> {};
            if (auto const* const wasm = std::get_if<InWasm>(&where))
                value = readWasm(*wasm).transform(
                    [this](WasmBits const& bits) { return valueIn(bits.bytes, bits.size); });
            else if (auto const* const constant = std::get_if<Constant>(&where))
                value = valueIn(constant->bytes, constant->size);
            return value.and_then([](StackValue const& read) { return read.usable(); })
                .and_then([this](Number const& number) { return toAddress(number); });
        }

        /// Pushes the frame base and @p offset, a number with a sign, which together never wrap.
        [[nodiscard]] Outcome pushFrameOffset(uint64_t offset)
        {
            return frameBase().and_then([&](uint64_t base) -> Outcome {
                auto const isBelow = static_cast<int64_t>(offset) < 0;
                auto const distance = isBelow ? 0 - offset : offset;
                auto const room = isBelow ? base : std::numeric_limits<uint64_t>::max() - base;
                if (distance > room)
                    return std::unexpected { ErrorCode::BadOffset };
                return pushAddress(base + offset);
            });
        }

        /// Replaces the address on top by the @p size bytes there.
        [[nodiscard]] Outcome dereference(uint64_t size)
        {
            if (size == 0 || size > _unit.addressSize())
                return std::unexpected { ErrorCode::BadForm };
            return popNumber()
                .and_then([this](Number const& number) { return toAddress(number); })
                .and_then([&](uint64_t address) -> Outcome {
                    auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
                    auto const into = std::span { bytes }.first(static_cast<std::size_t>(size));
                    if (!_target.readMemory(address, into).has_value())
                        return std::unexpected { ErrorCode::BadOffset };
                    return push({ detail::numberOf(
                        numberIn(into), _addressWidth, NumberKind::Plain, Extent::Unstated) });
                });
        }

        /// Converts the number on top to the base type @p offset bytes into the unit, or to the type
        /// without a name.
        [[nodiscard]] Outcome convert(uint64_t offset)
        {
            auto const to = [this](uint64_t width, NumberKind kind) -> Outcome {
                if (width == 0 || width > detail::MaxNumberWidth)
                    return std::unexpected { ErrorCode::UnsupportedForm };
                return popNumber()
                    .and_then([&](Number const& number) {
                        return detail::convert(number, static_cast<uint8_t>(width), kind);
                    })
                    .and_then([this](Number const& result) { return push({ result }); });
            };
            if (offset == 0)
                return to(_addressWidth, NumberKind::Plain);
            if (offset >= _unit.endOffset() - _unit.offset())
                return std::unexpected { ErrorCode::BadOffset };
            auto const type = _unit.entryAt(_unit.offset() + offset);
            if (!type.has_value())
                return std::unexpected { type.error().code };
            if (type->tag() != Tag::BaseType)
                return std::unexpected { ErrorCode::BadForm };
            auto const encoding = unsignedOf(*type, At::Encoding);
            auto const row = std::ranges::find_if(Convertibles, [&](ConvertibleRow const& each) {
                return encoding == std::to_underlying(each.encoding);
            });
            auto const width = widthOf(*type);
            if (row == Convertibles.end() || !width.has_value())
                return std::unexpected { ErrorCode::UnsupportedForm };
            return to(*width, row->kind);
        }

        /// Goes on @p distance bytes from here, a number with a sign.
        [[nodiscard]] Outcome jump(uint64_t distance)
        {
            // Below 0 this wraps, far past the end.
            auto const target = _reader.offset() + distance;
            if (target > _expression.size())
                return std::unexpected { ErrorCode::BadOffset };
            _reader = ByteReader { _expression, SectionId::Info, _counters, target };
            return {};
        }

        [[nodiscard]] Outcome setConstant(std::span<std::byte const> bytes)
        {
            if (bytes.empty() || bytes.size() > WasmValueSize)
                return std::unexpected { ErrorCode::UnsupportedForm };
            auto constant = Constant { .size = static_cast<uint8_t>(bytes.size()) };
            std::ranges::copy(bytes, constant.bytes.begin());
            _group.place =
                Place { .where = constant, .width = static_cast<uint32_t>(bytes.size()) * BitsPerByte };
            return {};
        }

        [[nodiscard]] Outcome setStackValue()
        {
            if (_group.wasm.has_value() && _group.operators == 2)
            {
                _group.place = Place { .where = *_group.wasm, .width = _group.wasmWidth };
                return {};
            }
            return popNumber().transform([this](Number const& number) { _group.place = constantOf(number); });
        }

        std::span<std::byte const> _expression;
        Unit const& _unit;
        std::optional<Location> const& _frameBase;
        ITarget& _target;
        Limits const& _limits;
        uint8_t _addressWidth;
        Narrowing _narrowing;
        /// Not the unit's: the bytes were counted when the expression was taken from its section.
        ReadCounters _counters {};
        ByteReader _reader;
        std::vector<StackValue> _stack {};
        std::vector<Piece> _pieces {};
        Group _group {};
    };

} // namespace

Location evaluate(std::span<std::byte const> expression,
                  Unit const& unit,
                  std::optional<Location> const& frameBase,
                  ITarget& target,
                  Limits const& limits,
                  std::optional<uint64_t> firstOnStack,
                  VariableSize variable)
{
    if (unit.problem().has_value())
        return Location { { Piece { .where = Unavailable { unit.problem()->code } } } };
    return Evaluator { expression, unit, frameBase, target, limits }.run(firstOnStack, variable);
}

} // namespace isoline::dwarf
