// SPDX-License-Identifier: Apache-2.0
#include <isoline/dwarf/Expression.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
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
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/dwarf/detail/Number.hpp>
#include <isoline/dwarf/detail/Operators.hpp>
#include <isoline/dwarf/detail/Words.hpp>

namespace isoline::dwarf
{

namespace
{

    using detail::Carry;
    using detail::Extent;
    using detail::Number;
    using detail::NumberKind;
    using detail::NumberResult;
    using detail::Operator;
    using detail::OperatorKind;

    using Outcome = std::expected<void, Unavailable>;

    constexpr auto BitsPerByte = 8U;

    /// A failure for @p why.
    [[nodiscard]] std::unexpected<Unavailable> unavailable(Reason why) noexcept
    {
        return std::unexpected { Unavailable { why } };
    }

    /// The failure to read memory.
    [[nodiscard]] std::unexpected<Unavailable> notReadable(ReadError error) noexcept
    {
        return std::unexpected { Unavailable { .why = Reason::NotReadable, .error = error } };
    }

    /// What a failure to read debug information means for a value.
    [[nodiscard]] Reason reasonOf(ErrorCode code) noexcept
    {
        switch (code)
        {
            case ErrorCode::UnsupportedVersion:
            case ErrorCode::UnsupportedForm:
            case ErrorCode::UnsupportedUnit: return Reason::Unsupported;
            case ErrorCode::LimitReached:
            case ErrorCode::TooDeep: return Reason::LimitReached;
            default: return Reason::Malformed;
        }
    }

    /// The version of DWARF that has DW_OP_convert.
    constexpr auto ConvertVersion = uint16_t { 5 };

    /// The index a linker writes for a global that it dropped.
    constexpr auto DroppedGlobal = uint32_t { 0xffff'ffff };

    /// Where a variable or a piece of it is.
    struct Place
    {
        decltype(Piece::where) where;
        uint32_t width = 0;      ///< The bits that are there: of a Wasm value or a constant.
        uint32_t leastWidth = 0; ///< The bits a variable must have there for this to be its value; 0: any.
    };

    /// A value on the stack: a number, or a Wasm value too wide to compute with, which has no bits here.
    struct StackValue
    {
        std::optional<Number> number;

        /// The number to compute with.
        [[nodiscard]] NumberResult usable() const
        {
            if (!number.has_value())
                return unavailable(Reason::Unsupported);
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
        return Place { .where = constant,
                       .width = constant.size * BitsPerByte,
                       .leastWidth = number.leastWidth };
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

    /// A type of integers.
    struct IntegerType
    {
        uint8_t width;   ///< Its bits.
        NumberKind kind; ///< Its sign.
    };

    /// What DW_OP_convert named, by its operand.
    struct KnownType
    {
        uint64_t offset;                              ///< The operand.
        std::expected<IntegerType, Unavailable> type; ///< The type, or why there is none.
    };

    /// The types one expression may name. There are not so many of integers, and reading one costs as much as
    /// its entry is long.
    constexpr auto MaxTypes = std::size_t { 16 };

    /// What a base type says, as far as it can be read.
    struct BaseType
    {
        std::optional<uint64_t> encoding {};
        std::optional<uint64_t> byteSize {};
        std::optional<uint64_t> bitSize {};
        std::optional<uint64_t> bitsInName {};
    };

    /// Reads the attributes of @p entry, each once.
    [[nodiscard]] BaseType readBaseType(Entry const& entry)
    {
        auto type = BaseType {};
        auto cursor = entry.attributes();
        auto const numberOf = [](Attribute const& attribute) {
            auto const value = attribute.asUnsigned();
            return value.has_value() ? std::optional { *value } : std::nullopt;
        };
        while (true)
        {
            auto const attribute = cursor.next();
            if (!attribute.has_value() || !attribute->has_value())
                return type;
            switch ((*attribute)->name())
            {
                case At::Encoding: type.encoding = numberOf(**attribute); break;
                case At::ByteSize: type.byteSize = numberOf(**attribute); break;
                case At::BitSize: type.bitSize = numberOf(**attribute); break;
                case At::Name:
                    if (auto const text = (*attribute)->asString(); text.has_value())
                        type.bitsInName = bitsInName(*text);
                    break;
                default: break;
            }
        }
    }

    /// The bits of the values of @p type; nothing if it does not say.
    [[nodiscard]] std::optional<uint64_t> widthOf(BaseType const& type)
    {
        if (type.bitSize.has_value())
            return type.bitSize;
        if (!type.byteSize.has_value() || *type.byteSize > WasmValueSize)
            return std::nullopt;
        auto const bits = *type.byteSize * BitsPerByte;
        auto const isNamed =
            type.bitsInName.has_value() && *type.bitsInName <= bits && *type.bitsInName + BitsPerByte > bits;
        return isNamed ? type.bitsInName : bits;
    }

    /// Reads the type of integers @p offset bytes into @p unit.
    [[nodiscard]] std::expected<IntegerType, Unavailable> readIntegerType(Unit const& unit, uint64_t offset)
    {
        if (offset >= unit.endOffset() - unit.offset())
            return unavailable(Reason::Malformed);
        auto const entry = unit.entryAt(unit.offset() + offset);
        if (!entry.has_value())
            return unavailable(reasonOf(entry.error().code));
        if (entry->tag() != Tag::BaseType)
            return unavailable(Reason::Malformed);
        auto const type = readBaseType(*entry);
        auto const row = std::ranges::find_if(Convertibles, [&](ConvertibleRow const& each) {
            return type.encoding == std::to_underlying(each.encoding);
        });
        auto const width = widthOf(type);
        if (row == Convertibles.end() || !width.has_value() || *width == 0 || *width > detail::MaxNumberWidth)
            return unavailable(Reason::Unsupported);
        return IntegerType { .width = static_cast<uint8_t>(*width), .kind = row->kind };
    }

    /// One evaluation of an expression.
    class Evaluator
    {
      public:
        Evaluator(std::span<std::byte const> expression,
                  Unit const& unit,
                  std::optional<Location> const& frameBase,
                  ITarget& target):
            _expression { expression },
            _unit { unit },
            _frameBase { frameBase },
            _target { target },
            _limits { unit.limits() },
            _addressWidth { static_cast<uint8_t>(unit.addressSize() * BitsPerByte) },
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
                return Location { { Piece { .where = failure.error() } } };
            if (_pieces.empty())
                return Location { { Piece {
                    .where = placeOf(std::min(variable.bytes, uint64_t { WasmValueSize }) * BitsPerByte)
                                 .where } } };
            return Location { std::move(_pieces) };
        }

      private:
        /// The operators since the last piece, which describe one place.
        struct Group
        {
            uint32_t operators = 0;                ///< How many there were.
            std::optional<Place> wasm {};          ///< Where the first of them read a Wasm value, if it did.
            std::optional<Unavailable> failure {}; ///< Why the place is not known.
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
                    return unavailable(Reason::LimitReached);
                ++steps;
                auto const next = detail::readOperator(_reader, _unit.addressSize());
                if (!next.has_value())
                    return unavailable(reasonOf(next.error().code));
                if (auto const done = step(*next); !done.has_value())
                    return done;
            }
            // Behind the last piece nothing says how large another one is.
            if (!_pieces.empty() && _group.operators != 0)
                return unavailable(Reason::Malformed);
            return {};
        }

        /// Runs one operator.
        /// @return Why nothing at all is known, not even the pieces before or behind.
        [[nodiscard]] Outcome step(Operator const& next)
        {
            if (next.kind == OperatorKind::Piece)
            {
                if (next.operands[0] > std::numeric_limits<uint32_t>::max() / BitsPerByte)
                    return unavailable(Reason::LimitReached);
                return endPiece(next.operands[0] * BitsPerByte, 0);
            }
            if (next.kind == OperatorKind::BitPiece)
                return endPiece(next.operands[0], next.operands[1]);
            if (_group.place.has_value())
                return unavailable(Reason::Malformed);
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
                if (done.error().why == Reason::LimitReached)
                    return done;
                _group.failure = done.error();
            }
            return {};
        }

        /// The place that the operators since the last piece describe.
        [[nodiscard]] Place place() const
        {
            if (_group.failure.has_value())
                return Place { .where = *_group.failure };
            if (_group.place.has_value())
                return *_group.place;
            if (_group.operators == 0)
                return Place { .where = Unavailable { Reason::OptimizedAway } };
            if (_stack.empty())
                return Place { .where = Unavailable { Reason::Malformed } };
            auto const address =
                _stack.back().usable().and_then([this](Number const& top) { return toAddress(top); });
            if (!address.has_value())
                return Place { .where = address.error() };
            return Place { .where = InMemory { *address } };
        }

        /// The place, for a variable or a piece of @p size bits, 0 if that is not known.
        [[nodiscard]] Place placeOf(uint64_t size) const
        {
            auto const found = place();
            if (found.leastWidth > size)
                return Place { .where = Unavailable { Reason::Uncertain } };
            return found;
        }

        /// Ends a piece of @p size bits, which begin @p offset bits into the place described.
        [[nodiscard]] Outcome endPiece(uint64_t size, uint64_t offset)
        {
            constexpr auto Most = uint64_t { std::numeric_limits<uint32_t>::max() };
            if (size > Most || offset > Most)
                return unavailable(Reason::LimitReached);
            auto const found = placeOf(offset == 0 ? size : 0);
            _group = {};
            _stack.clear();
            _bit += size;
            _target.beginPiece(_bit);
            // A size of 0 in a Piece would mean the whole variable.
            if (size == 0)
                return {};
            auto const bits = static_cast<uint32_t>(size);
            auto const first = static_cast<uint32_t>(offset);
            auto const isBounded = std::holds_alternative<InWasm>(found.where)
                                   || std::holds_alternative<InRegister>(found.where)
                                   || std::holds_alternative<Constant>(found.where);
            // How many of the bits are there.
            auto const known = isBounded ? std::min(bits, found.width - std::min(first, found.width)) : bits;
            if (known != 0)
                _pieces.push_back(Piece { .where = found.where, .bitSize = known, .bitOffset = first });
            if (known != bits)
                _pieces.push_back(
                    Piece { .where = Unavailable { Reason::Uncertain }, .bitSize = bits - known });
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
                case OperatorKind::PushAddress: return pushWrittenAddress(operand);
                case OperatorKind::PushAddressIndex:
                    return _unit.addressAt(operand)
                        .transform_error(
                            [](Error const& error) { return Unavailable { reasonOf(error.code) }; })
                        .and_then([this](uint64_t address) { return pushWrittenAddress(address); });
                case OperatorKind::PushCallFrameAddress: return pushCallFrameAddress();
                case OperatorKind::NameRegister:
                    return nameRegister(next.op == Op::Regx
                                            ? operand
                                            : std::to_underlying(next.op) - std::to_underlying(Op::Reg0));
                case OperatorKind::PushRegister:
                    return next.op == Op::Bregx
                               ? pushRegister(operand, next.operands[1])
                               : pushRegister(std::to_underlying(next.op) - std::to_underlying(Op::Breg0),
                                              operand);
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
                            return detail::compute(Op::Ne, condition, Number {});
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
            return unavailable(Reason::Unsupported);
        }

        [[nodiscard]] Outcome push(StackValue const& value)
        {
            if (_stack.size() >= _limits.expressionStack)
                return unavailable(Reason::LimitReached);
            _stack.push_back(value);
            return {};
        }

        [[nodiscard]] Outcome pushLiteral(uint64_t bits) { return push({ Number { .bits = bits } }); }

        /// Pushes an address, or a number of its width.
        [[nodiscard]] Outcome pushAddress(uint64_t address)
        {
            auto const number = detail::numberOf(address, _addressWidth);
            if (number.bits != address)
                return notReadable(ReadError::OutsideMemory);
            return push({ number });
        }

        /// Pushes an address of the debug information, which is dead where a linker dropped what was there.
        [[nodiscard]] Outcome pushWrittenAddress(uint64_t address)
        {
            if (isDeadAddress(address, _unit.addressSize()))
                return unavailable(Reason::OptimizedAway);
            return pushAddress(address);
        }

        [[nodiscard]] Outcome pushCallFrameAddress()
        {
            auto const address = _target.callFrameAddress();
            return address.has_value() ? pushAddress(*address) : unavailable(Reason::NotReadable);
        }

        /// What a register holds.
        [[nodiscard]] std::expected<RegisterBits, Unavailable> readRegister(uint64_t number)
        {
            auto const value = _target.readRegister(number);
            if (!value.has_value() || value->size == 0 || value->size > WasmValueSize)
                return unavailable(Reason::NotReadable);
            return *value;
        }

        [[nodiscard]] Outcome nameRegister(uint64_t number)
        {
            // It is all of a description, of the variable or of a piece.
            if (_group.operators != 1 || !_stack.empty())
                return unavailable(Reason::Malformed);
            return readRegister(number).transform([&](RegisterBits const& value) {
                _group.place = Place { .where = InRegister { number }, .width = value.size * BitsPerByte };
            });
        }

        /// Pushes what a register holds and @p offset, a number with a sign.
        ///
        /// The sum may be an address or a number of the program, `x - 8` too: so it wraps, but one that an
        /// offset above 0 carried around is no address.
        [[nodiscard]] Outcome pushRegister(uint64_t number, uint64_t offset)
        {
            return readRegister(number)
                .and_then([this](RegisterBits const& value) {
                    // An int is in the low half of a register, and nobody says that it is one.
                    auto content = valueIn(value.bytes, value.size);
                    if (content.number.has_value() && content.number->width == detail::MaxNumberWidth)
                        content.number->extent = Extent::Either;
                    return content.usable();
                })
                .and_then([&](Number const& content) {
                    return static_cast<int64_t>(offset) < 0
                               ? detail::compute(Op::Plus, content, Number { .bits = offset })
                               : detail::addOffset(content, offset);
                })
                .and_then([this](Number const& sum) { return push({ sum }); });
        }

        [[nodiscard]] Outcome pushResult(Op op, Number const& left, Number const& right)
        {
            return detail::compute(op, left, right).and_then([this](Number const& result) {
                return push({ result });
            });
        }

        [[nodiscard]] std::expected<StackValue, Unavailable> pop()
        {
            if (_stack.empty())
                return unavailable(Reason::Malformed);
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
                return unavailable(Reason::Malformed);
            auto const value = _stack[_stack.size() - 1 - static_cast<std::size_t>(depth)];
            return push(value);
        }

        /// Moves the topmost value below the @p count - 1 values under it.
        [[nodiscard]] Outcome rotate(std::size_t count)
        {
            if (_stack.size() < count)
                return unavailable(Reason::Malformed);
            auto const part = std::span { _stack }.last(count);
            std::ranges::rotate(part, part.end() - 1);
            return {};
        }

        /// The address that @p number is.
        [[nodiscard]] std::expected<uint64_t, Unavailable> toAddress(Number const& number) const
        {
            // One that is narrower does not tell all of the address, nor does one that is meant wider.
            if (number.width < _addressWidth || number.extent == Extent::Lost
                || number.leastWidth > _addressWidth)
                return unavailable(Reason::Uncertain);
            if (number.carry == Carry::Yes
                || detail::numberOf(number.bits, _addressWidth).bits != number.bits)
                return notReadable(ReadError::OutsideMemory);
            return number.bits;
        }

        /// What a Wasm value holds.
        [[nodiscard]] std::expected<WasmBits, Unavailable> readWasm(InWasm const& where)
        {
            if (where.space == WasmSpace::Global && where.index == DroppedGlobal)
                return unavailable(Reason::OptimizedAway);
            auto const value = _target.readWasm(where.space, where.index);
            if (!value.has_value() || value->size == 0 || value->size > WasmValueSize)
                return unavailable(Reason::NotReadable);
            return *value;
        }

        /// The number in the first @p size of @p bytes, those of a Wasm value or a constant, if it can be
        /// computed with.
        [[nodiscard]] StackValue valueIn(std::span<std::byte const> bytes, uint8_t size) const
        {
            if (size > sizeof(uint64_t))
                return {};
            auto const isWidthStated = size != sizeof(uint64_t) || _unit.version() >= ConvertVersion;
            return { detail::numberOf(detail::wordOf(bytes.first(size)),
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
                return unavailable(Reason::Malformed);
            auto const where = InWasm { .space = Spaces[static_cast<std::size_t>(kind)],
                                        .index = static_cast<uint32_t>(index) };
            return readWasm(where).and_then([&](WasmBits const& value) {
                if (_group.operators == 1)
                {
                    _group.wasm = Place { .where = where, .width = value.size * BitsPerByte };
                }
                return push(valueIn(value.bytes, value.size));
            });
        }

        /// The frame base's value: the content of a Wasm value, the bytes of a constant, or an address.
        [[nodiscard]] std::expected<uint64_t, Unavailable> frameBase()
        {
            // Without one the function has no DW_AT_frame_base, and no use for the operator.
            if (!_frameBase.has_value())
                return unavailable(Reason::Malformed);
            if (_frameBase->pieces.size() != 1 || _frameBase->pieces.front().bitSize != 0)
                return unavailable(Reason::Unsupported);
            auto const& where = _frameBase->pieces.front().where;
            if (auto const* const missing = std::get_if<Unavailable>(&where))
                return std::unexpected { *missing };
            if (auto const* const memory = std::get_if<InMemory>(&where))
                return memory->address;
            auto value = std::expected<StackValue, Unavailable> {};
            if (auto const* const wasm = std::get_if<InWasm>(&where))
                value = readWasm(*wasm).transform(
                    [this](WasmBits const& bits) { return valueIn(bits.bytes, bits.size); });
            else if (auto const* const named = std::get_if<InRegister>(&where))
                value = readRegister(named->number).transform([this](RegisterBits const& bits) {
                    return valueIn(bits.bytes, bits.size);
                });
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
                    return notReadable(ReadError::OutsideMemory);
                return pushAddress(base + offset);
            });
        }

        /// Replaces the address on top by the @p size bytes there.
        [[nodiscard]] Outcome dereference(uint64_t size)
        {
            if (size == 0 || size > _unit.addressSize())
                return unavailable(Reason::Malformed);
            return popNumber()
                .and_then([this](Number const& number) { return toAddress(number); })
                .and_then([&](uint64_t address) -> Outcome {
                    auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
                    auto const into = std::span { bytes }.first(static_cast<std::size_t>(size));
                    if (auto const read = _target.readMemory(address, into); !read.has_value())
                        return notReadable(read.error());
                    return push({ detail::numberOf(
                        detail::wordOf(into), _addressWidth, NumberKind::Plain, Extent::Unstated) });
                });
        }

        /// Converts the number on top to the base type @p offset bytes into the unit, or to the type
        /// without a name.
        [[nodiscard]] Outcome convert(uint64_t offset)
        {
            return integerTypeAt(offset).and_then([this](IntegerType const& type) {
                return popNumber()
                    .and_then(
                        [&](Number const& number) { return detail::convert(number, type.width, type.kind); })
                    .and_then([this](Number const& result) { return push({ result }); });
            });
        }

        /// The type @p offset bytes into the unit, which is read once however often the expression names it.
        [[nodiscard]] std::expected<IntegerType, Unavailable> integerTypeAt(uint64_t offset)
        {
            if (offset == 0)
                return IntegerType { .width = _addressWidth, .kind = NumberKind::Plain };
            auto const known = std::ranges::find(_types, offset, &KnownType::offset);
            if (known != _types.end())
                return known->type;
            if (_types.size() == MaxTypes)
                return unavailable(Reason::LimitReached);
            return _types.emplace_back(offset, readIntegerType(_unit, offset)).type;
        }

        /// Goes on @p distance bytes from here, a number with a sign.
        [[nodiscard]] Outcome jump(uint64_t distance)
        {
            // Below 0 this wraps, far past the end.
            auto const target = _reader.offset() + distance;
            if (target > _expression.size())
                return unavailable(Reason::Malformed);
            _reader = ByteReader { _expression, SectionId::Info, _counters, target };
            return {};
        }

        [[nodiscard]] Outcome setConstant(std::span<std::byte const> bytes)
        {
            if (bytes.empty())
                return unavailable(Reason::Malformed);
            if (bytes.size() > WasmValueSize)
                return unavailable(Reason::Unsupported);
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
                _group.place = _group.wasm;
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
        /// Not the unit's: the bytes were counted when the expression was taken from its section.
        ReadCounters _counters {};
        ByteReader _reader;
        std::vector<StackValue> _stack {};
        std::vector<Piece> _pieces {};
        uint64_t _bit = 0;                ///< Where the current piece begins in the variable.
        std::vector<KnownType> _types {}; ///< Those the expression named so far.
        Group _group {};
    };

} // namespace

std::optional<RegisterBits> ITarget::readRegister(uint64_t /*number*/)
{
    return std::nullopt;
}

std::optional<uint64_t> ITarget::callFrameAddress()
{
    return std::nullopt;
}

void ITarget::beginPiece(uint64_t /*bit*/)
{
}

std::vector<ExpressionPiece> piecesOf(std::span<std::byte const> expression, Unit const& unit)
{
    using detail::OperatorKind;
    auto whole = std::vector<ExpressionPiece> { { .operators = expression } };
    auto result = std::vector<ExpressionPiece> {};
    auto counters = ReadCounters {};
    auto reader = ByteReader { expression, SectionId::Info, counters };
    auto begin = std::size_t { 0 };
    auto bit = uint64_t { 0 };
    auto steps = uint32_t { 0 };
    while (!reader.atEnd())
    {
        // evaluate() gives up here, too.
        if (steps == unit.limits().expressionSteps)
            return whole;
        ++steps;
        auto const before = static_cast<std::size_t>(reader.offset());
        auto const next = detail::readOperator(reader, unit.addressSize());
        if (!next.has_value() || next->kind == OperatorKind::Skip || next->kind == OperatorKind::Branch)
            return whole;
        if (next->kind != OperatorKind::Piece && next->kind != OperatorKind::BitPiece)
            continue;
        auto const unitBits = next->kind == OperatorKind::Piece ? uint64_t { BitsPerByte } : uint64_t { 1 };
        if (next->operands[0] > std::numeric_limits<uint32_t>::max() / unitBits)
            return whole;
        auto const size = next->operands[0] * unitBits;
        result.push_back({ .bit = bit,
                           .size = size,
                           .from = next->kind == OperatorKind::BitPiece ? next->operands[1] : 0,
                           .operators = expression.subspan(begin, before - begin) });
        bit += size;
        begin = static_cast<std::size_t>(reader.offset());
    }
    if (result.empty() || begin != expression.size())
        return whole;
    return result;
}

Location evaluate(std::span<std::byte const> expression,
                  Unit const& unit,
                  std::optional<Location> const& frameBase,
                  ITarget& target,
                  std::optional<uint64_t> firstOnStack,
                  VariableSize variable)
{
    if (unit.problem().has_value())
        return Location { { Piece { .where = Unavailable { reasonOf(unit.problem()->code) } } } };
    return Evaluator { expression, unit, frameBase, target }.run(firstOnStack, variable);
}

} // namespace isoline::dwarf
