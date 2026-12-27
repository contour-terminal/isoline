// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Limits.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/detail/Operators.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>

using namespace isoline::dwarf;
using isoline::dwarf::testing::Bytes;
using isoline::dwarf::testing::SectionBuilder;

/// Says where a variable is, for a test that fails.
template <>
struct Catch::StringMaker<Location>
{
    static std::string convert(Location const& location)
    {
        auto text = std::string {};
        for (auto const& piece: location.pieces)
        {
            if (auto const* const unavailable = std::get_if<Unavailable>(&piece.where))
                text += std::format(
                    "{}{}", messageOf(unavailable->why), unavailable->error.has_value() ? " (memory)" : "");
            else if (auto const* const memory = std::get_if<InMemory>(&piece.where))
                text += std::format("at {:#x}", memory->address);
            else if (auto const* const constant = std::get_if<Constant>(&piece.where))
                for (auto const byte: std::span { constant->bytes }.first(constant->size))
                    text += std::format("{:02x}", std::to_integer<int>(byte));
            else
                text += "in the function";
            text += std::format(" [{} bits from {}] ", piece.bitSize, piece.bitOffset);
        }
        return text;
    }
};

namespace
{

/// A paused function made up by a test.
class FakeTarget final: public ITarget
{
  public:
    /// Puts @p value of @p size bytes in a place; the bytes from the ninth on are 0xee.
    void set(WasmSpace space, uint32_t index, uint64_t value, uint8_t size)
    {
        auto bits = WasmBits { .size = size };
        bits.bytes.fill(std::byte { 0xee });
        for (auto const each: std::views::iota(std::size_t { 0 }, sizeof(value)))
            bits.bytes[each] = static_cast<std::byte>(value >> (8 * each));
        _values[{ space, index }] = bits;
    }

    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t address,
                                                            std::span<std::byte> into) override
    {
        if (address > Memory.size() || into.size() > Memory.size() - address)
            return std::unexpected { ReadError::OutsideMemory };
        std::ranges::copy(std::as_bytes(std::span { Memory }).subspan(address, into.size()), into.begin());
        return {};
    }

    void beginPiece(uint64_t bit) override { _bit = bit; }

    /// The piece that each Wasm value was read for, by where it begins.
    [[nodiscard]] std::vector<uint64_t> const& readFor() const noexcept { return _readFor; }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace space, uint32_t index) override
    {
        _readFor.push_back(_bit);
        auto const found = _values.find({ space, index });
        return found != _values.end() ? std::optional { found->second } : std::nullopt;
    }

    /// Puts @p value of @p size bytes into a register.
    void setRegister(uint64_t number, uint64_t value, uint8_t size)
    {
        auto bits = RegisterBits { .size = size };
        for (auto const each: std::views::iota(std::size_t { 0 }, sizeof(value)))
            bits.bytes[each] = static_cast<std::byte>(value >> (8 * each));
        _registers[number] = bits;
    }

    /// Gives the function a call frame.
    void setCallFrame(uint64_t address) { _callFrame = address; }

    [[nodiscard]] std::optional<RegisterBits> readRegister(uint64_t number) override
    {
        auto const found = _registers.find(number);
        return found != _registers.end() ? std::optional { found->second } : std::nullopt;
    }

    [[nodiscard]] std::optional<uint64_t> callFrameAddress() override { return _callFrame; }

  private:
    /// All of memory, from address 0 on.
    static constexpr auto Memory = std::to_array<uint8_t>({ 0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe });

    std::map<std::pair<WasmSpace, uint32_t>, WasmBits> _values;
    std::map<uint64_t, RegisterBits> _registers;
    std::optional<uint64_t> _callFrame;
    uint64_t _bit = 0;
    std::vector<uint64_t> _readFor;
};

/// A target that says of registers what ITarget does.
class WasmTarget final: public ITarget
{
  public:
    [[nodiscard]] std::expected<void, ReadError> readMemory(uint64_t /*address*/,
                                                            std::span<std::byte> /*into*/) override
    {
        return std::unexpected { ReadError::NoMemory };
    }

    [[nodiscard]] std::optional<WasmBits> readWasm(WasmSpace /*space*/, uint32_t /*index*/) override
    {
        return std::nullopt;
    }
};

/// Units of 4 and 8 byte addresses to evaluate in, with base types for DW_OP_convert.
class Units
{
  public:
    explicit Units(Limits const& limits = {})
    {
        _builder.abbreviation(
            1, Tag::CompileUnit, HasChildren::Yes, { { .name = At::AddrBase, .form = Form::SecOffset } });
        _builder.abbreviation(2,
                              Tag::BaseType,
                              HasChildren::No,
                              { { .name = At::Encoding, .form = Form::Data1 },
                                { .name = At::ByteSize, .form = Form::Data1 },
                                { .name = At::Name, .form = Form::String } });
        _builder.abbreviation(3, Tag::PointerType, HasChildren::No);
        _builder.abbreviation(4,
                              Tag::BaseType,
                              HasChildren::No,
                              { { .name = At::Encoding, .form = Form::Data1 },
                                { .name = At::ByteSize, .form = Form::Data1 },
                                { .name = At::BitSize, .form = Form::Data1 } });
        _builder.abbreviation(
            5, Tag::BaseType, HasChildren::No, { { .name = At::Encoding, .form = Form::Data1 } });
        _builder.abbreviation(
            6,
            Tag::BaseType,
            HasChildren::No,
            { { .name = At::Encoding, .form = Form::Data1 }, { .name = At::ByteSize, .form = Form::Data1 } });
        // Those of version 5 last: _types holds their offsets, which DW_OP_convert is written with there
        // alone.
        for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
            for (auto const addressSize: { uint8_t { 4 }, uint8_t { 8 } })
                addUnit(version, addressSize);
        _info.emplace(DebugInfo::of(_builder.sections(), limits).value());
    }

    /// The unit of @p version whose addresses have @p size bytes.
    [[nodiscard]] Unit const& unitOf(uint8_t size, uint16_t version = 5) const
    {
        return _info->units()[(version == 4 ? 0U : 2U) + (size == 4 ? 0U : 1U)];
    }

    /// The operand of DW_OP_convert for a type of addUnit(), in the units of version 5.
    [[nodiscard]] uint32_t type(std::string_view name) const { return _types.at(name); }

  private:
    void addUnit(uint16_t version, uint8_t addressSize)
    {
        struct Row
        {
            std::string_view name;
            Encoding encoding;
            uint8_t bytes;
        };
        constexpr auto Rows = std::to_array<Row>({
            { .name = "DW_ATE_signed_1", .encoding = Encoding::Signed, .bytes = 1 },
            { .name = "DW_ATE_unsigned_1", .encoding = Encoding::Unsigned, .bytes = 1 },
            { .name = "DW_ATE_signed_8", .encoding = Encoding::Signed, .bytes = 1 },
            { .name = "DW_ATE_unsigned_8", .encoding = Encoding::Unsigned, .bytes = 1 },
            { .name = "DW_ATE_signed_16", .encoding = Encoding::Signed, .bytes = 2 },
            { .name = "DW_ATE_unsigned_16", .encoding = Encoding::Unsigned, .bytes = 2 },
            { .name = "DW_ATE_signed_32", .encoding = Encoding::Signed, .bytes = 4 },
            { .name = "DW_ATE_unsigned_32", .encoding = Encoding::Unsigned, .bytes = 4 },
            { .name = "DW_ATE_signed_64", .encoding = Encoding::Signed, .bytes = 8 },
            { .name = "DW_ATE_unsigned_64", .encoding = Encoding::Unsigned, .bytes = 8 },
            { .name = "DW_ATE_signed_128", .encoding = Encoding::Signed, .bytes = 16 },
            { .name = "DW_ATE_signed_x", .encoding = Encoding::Signed, .bytes = 4 },
            { .name = "DW_ATE_signed_99999999999999999999", .encoding = Encoding::Signed, .bytes = 4 },
            { .name = "DW_ATE_signed_8 of 4", .encoding = Encoding::Signed, .bytes = 4 },
            { .name = "DW_ATE_signed_12", .encoding = Encoding::Signed, .bytes = 4 }, // which cannot be
            { .name = "int_24", .encoding = Encoding::Signed, .bytes = 4 },           // no name of LLVM's
            { .name = "float", .encoding = Encoding::Float, .bytes = 4 },
        });
        auto const base =
            _builder.addresses(addressSize, { 0x100, addressSize == 4 ? 0xffff'ffff : ~uint64_t { 0 } });
        auto const unit =
            _builder.unit({ .version = version, .addressSize = addressSize, .abbreviations = 0 });
        _builder.entry(1, Bytes {}.u32(base));
        for (auto const& row: Rows)
            _types[row.name] =
                _builder.entry(2,
                               Bytes {}.u8(std::to_underlying(row.encoding)).u8(row.bytes).string(row.name))
                - unit;
        _types["pointer"] = _builder.entry(3) - unit;
        _types["no size"] = _builder.entry(5, Bytes {}.u8(std::to_underlying(Encoding::Signed))) - unit;
        _types["no name"] = _builder.entry(6, Bytes {}.u8(std::to_underlying(Encoding::Signed)).u8(4)) - unit;
        _types["three bits"] =
            _builder.entry(4, Bytes {}.u8(std::to_underlying(Encoding::Signed)).u8(1).u8(3)) - unit;
        _builder.endChildren();
    }

    SectionBuilder _builder;
    std::map<std::string_view, uint32_t> _types;
    std::optional<DebugInfo> _info;
};

[[nodiscard]] Bytes op(Op which)
{
    return Bytes {}.u8(std::to_underlying(which));
}

[[nodiscard]] Bytes lit(uint8_t number)
{
    return Bytes {}.u8(std::to_underlying(Op::Lit0) + number);
}

[[nodiscard]] Bytes constu(uint64_t number)
{
    return op(Op::Constu).uleb(number);
}

[[nodiscard]] Bytes consts(int64_t number)
{
    return op(Op::Consts).sleb(number);
}

/// DW_OP_WASM_location of kind 0 to 2.
[[nodiscard]] Bytes wasm(WasmSpace space, uint32_t index)
{
    return op(Op::WASMLocation).uleb(std::to_underlying(space)).uleb(index);
}

[[nodiscard]] Bytes local(uint32_t index)
{
    return wasm(WasmSpace::Local, index);
}

/// DW_OP_WASM_location of kind 3.
[[nodiscard]] Bytes relocatedGlobal(uint32_t index)
{
    return op(Op::WASMLocation).uleb(3).u32(index);
}

[[nodiscard]] Bytes piece(uint32_t bytes)
{
    return op(Op::Piece).uleb(bytes);
}

[[nodiscard]] Bytes join(std::initializer_list<Bytes> parts)
{
    auto all = Bytes {};
    for (auto const& part: parts)
        all.append(part);
    return all;
}

/// @p parts and DW_OP_stack_value.
[[nodiscard]] Bytes value(std::initializer_list<Bytes> parts)
{
    return join(parts).append(op(Op::StackValue));
}

[[nodiscard]] Constant constant(uint64_t bits, uint8_t size)
{
    auto result = Constant { .size = size };
    for (auto const index: std::views::iota(std::size_t { 0 }, std::min<std::size_t>(size, sizeof(bits))))
        result.bytes[index] = static_cast<std::byte>(bits >> (8 * index));
    return result;
}

[[nodiscard]] Location whole(decltype(Piece::where) const& where)
{
    return Location { { Piece { .where = where } } };
}

/// Why an address of no memory gives nothing.
constexpr auto OutsideMemory = Unavailable { .why = Reason::NotReadable, .error = ReadError::OutsideMemory };

[[nodiscard]] Location nowhere(Unavailable const& why)
{
    return whole(why);
}

/// A frame base in local 0, as clang writes it.
[[nodiscard]] Location inLocal0()
{
    return whole(InWasm { .space = WasmSpace::Local, .index = 0 });
}

/// The function most tests evaluate in.
void fill(FakeTarget& target)
{
    target.set(WasmSpace::Local, 0, 0x1000, 4);                 // the frame
    target.set(WasmSpace::Local, 1, 0xffff'fff8, 4);            // -8 or a large number
    target.set(WasmSpace::Local, 2, 0x8000'0001'0000'0010, 8);  // an i64
    target.set(WasmSpace::Local, 3, 0x1122'3344'5566'7788, 16); // a v128
    target.set(WasmSpace::Local, 4, 2, 4);                      // an address in memory
    target.set(WasmSpace::Local, 5, 0xff, 4);                   // an i1 with rubbish above it
    target.set(WasmSpace::Local, 6, 0, 0);                      // a value of no size
    target.set(WasmSpace::Global, 0, 0x2000, 4);
    target.set(WasmSpace::Global, 0xffff'ffff, 0x3000, 4); // nobody may ask for it
    target.set(WasmSpace::Global, 1, 0x40, 4);
    target.set(WasmSpace::Operand, 1, 77, 4);
}

/// Evaluates in a unit of 4-byte addresses, with the frame in local 0.
[[nodiscard]] Location run(Bytes const& expression,
                           std::optional<Location> const& frameBase = inLocal0(),
                           Limits const& limits = {},
                           uint8_t addressSize = 4,
                           std::optional<uint64_t> first = {})
{
    auto const units = Units { limits };
    auto target = FakeTarget {};
    fill(target);
    return evaluate(expression.view(), units.unitOf(addressSize), frameBase, target, first);
}

/// An expression and where it leads.
struct Row
{
    std::string_view name;
    Bytes expression;
    Location expected;
};

void check(std::vector<Row> const& rows)
{
    for (auto const& row: rows)
    {
        INFO(row.name);
        CHECK(run(row.expression) == row.expected);
    }
}

} // namespace

TEST_CASE("DwarfExpression.wasmValueIsTheVariableOnlyWithStackValue", "[dwarf]")
{
    auto const in = [](WasmSpace space, uint32_t index) {
        return whole(InWasm { .space = space, .index = index });
    };
    check({
        // The value is the content of the local.
        { "local, stack_value", value({ local(4) }), in(WasmSpace::Local, 4) },
        // The variable is in memory, at the address the local holds.
        { "local", local(4), whole(InMemory { 2 }) },
        { "local, plus_uconst", join({ local(4), op(Op::PlusUconst).uleb(0x30) }), whole(InMemory { 0x32 }) },
        { "global, addr, plus",
          join({ relocatedGlobal(0), op(Op::Addr).u32(0x123), op(Op::Plus) }),
          whole(InMemory { 0x2123 }) },
        // The other kinds of place.
        { "global, stack_value", value({ wasm(WasmSpace::Global, 1) }), in(WasmSpace::Global, 1) },
        { "operand, stack_value", value({ wasm(WasmSpace::Operand, 1) }), in(WasmSpace::Operand, 1) },
        { "relocated, stack_value", value({ relocatedGlobal(1) }), in(WasmSpace::Global, 1) },
        { "v128, stack_value", value({ local(3) }), in(WasmSpace::Local, 3) },
        // Whatever is computed cannot be written back.
        { "local, plus_uconst, stack_value",
          value({ local(4), op(Op::PlusUconst).uleb(0) }),
          whole(constant(2, 4)) },
        { "local, nop, stack_value", value({ local(4), op(Op::Nop) }), whole(constant(2, 4)) },
        // What is not there.
        { "no such local", value({ local(99) }), nowhere({ Reason::NotReadable }) },
        { "a local without a size", value({ local(6) }), nowhere({ Reason::NotReadable }) },
        { "no such operand", value({ wasm(WasmSpace::Operand, 0) }), nowhere({ Reason::NotReadable }) },
        { "a dropped global", value({ relocatedGlobal(0xffff'ffff) }), nowhere({ Reason::OptimizedAway }) },
        { "an unknown kind",
          value({ op(Op::WASMLocation).uleb(4).uleb(0) }),
          nowhere({ Reason::Unsupported }) },
        { "an index of 33 bits",
          value({ op(Op::WASMLocation).uleb(0).uleb(0x1'0000'0004) }),
          nowhere({ Reason::Malformed }) },
        // An i64 is no 4-byte address, nor is a v128.
        { "an i64 as an address", local(2), nowhere(OutsideMemory) },
        { "a v128 as an address", local(3), nowhere({ Reason::Unsupported }) },
        { "computing with a v128",
          value({ local(3), lit(1), op(Op::Plus) }),
          nowhere({ Reason::Unsupported }) },
    });
}

TEST_CASE("DwarfExpression.addresses", "[dwarf]")
{
    check({
        { "addr", op(Op::Addr).u32(0x1234), whole(InMemory { 0x1234 }) },
        { "addrx", op(Op::Addrx).uleb(0), whole(InMemory { 0x100 }) },
        { "addr, stack_value", value({ op(Op::Addr).u32(0x1234) }), whole(constant(0x1234, 4)) },
        { "a dead addr", op(Op::Addr).u32(0xffff'ffff), nowhere({ Reason::OptimizedAway }) },
        { "a dead addrx", op(Op::Addrx).uleb(1), nowhere({ Reason::OptimizedAway }) },
        { "no such addrx", op(Op::Addrx).uleb(2), nowhere({ Reason::Malformed }) },
        // An offset without a sign never goes back; a number below 0 does.
        { "carried around", join({ local(1), op(Op::PlusUconst).uleb(9) }), nowhere(OutsideMemory) },
        { "carried around on the way",
          join({ local(1), op(Op::PlusUconst).uleb(9), lit(4), op(Op::Plus) }),
          nowhere(OutsideMemory) },
        { "carried around as a value",
          value({ local(1), op(Op::PlusUconst).uleb(9) }),
          whole(constant(1, 4)) },
        { "back", join({ local(0), consts(-8), op(Op::Plus) }), whole(InMemory { 0xff8 }) },
        { "a number beyond the addresses", constu(0x1'0000'0000), nowhere(OutsideMemory) },
        { "nothing", {}, nowhere({ Reason::OptimizedAway }) },
    });
    CHECK(run(op(Op::Addr).u64(0x1'0000'0000), {}, {}, 8) == whole(InMemory { 0x1'0000'0000 }));
    // An i32 does not hold an 8-byte address.
    CHECK(run(local(4), {}, {}, 8) == nowhere({ Reason::Uncertain }));
}

TEST_CASE("DwarfExpression.frameBase", "[dwarf]")
{
    auto const fbreg = [](int64_t offset) {
        return op(Op::Fbreg).sleb(offset);
    };
    auto const global = [](uint32_t index) {
        return whole(InWasm { .space = WasmSpace::Global, .index = index });
    };
    struct Case
    {
        std::string_view name;
        std::optional<Location> base;
        int64_t offset;
        Location expected;
    };
    auto const cases = std::vector<Case> {
        { "in a local", inLocal0(), 12, whole(InMemory { 0x100c }) },
        { "below it", inLocal0(), -16, whole(InMemory { 0xff0 }) },
        { "in a global", global(0), 4, whole(InMemory { 0x2004 }) },
        { "in a dropped global", global(0xffff'ffff), 4, nowhere({ Reason::OptimizedAway }) },
        { "constant", whole(constant(0x300, 4)), 4, whole(InMemory { 0x304 }) },
        { "constant of 8 bytes", whole(constant(0x300, 8)), 4, whole(InMemory { 0x304 }) },
        { "constant that is too large", whole(constant(0x1'0000'0300, 8)), 4, nowhere(OutsideMemory) },
        { "constant that is too small", whole(constant(0x3, 2)), 4, nowhere({ Reason::Uncertain }) },
        { "constant of 16 bytes", whole(constant(0x300, 16)), 4, nowhere({ Reason::Unsupported }) },
        { "an address", whole(InMemory { 0x400 }), 4, whole(InMemory { 0x404 }) },
        { "unavailable", nowhere({ Reason::Malformed }), 4, nowhere({ Reason::Malformed }) },
        { "missing", std::nullopt, 4, nowhere({ Reason::Malformed }) },
        { "in pieces",
          Location { { Piece { .where = InMemory { 0 }, .bitSize = 32 } } },
          4,
          nowhere({ Reason::Unsupported }) },
        { "in a v128",
          whole(InWasm { .space = WasmSpace::Local, .index = 3 }),
          4,
          nowhere({ Reason::Unsupported }) },
        // Never around either end of the addresses.
        { "below 0", inLocal0(), -0x1001, nowhere(OutsideMemory) },
        { "beyond the last", inLocal0(), 0xffff'f000, nowhere(OutsideMemory) },
        { "beyond 64 bits", inLocal0(), INT64_MAX, nowhere(OutsideMemory) },
        { "below it by the most", inLocal0(), INT64_MIN, nowhere(OutsideMemory) },
    };
    for (auto const& each: cases)
    {
        INFO(each.name);
        CHECK(run(fbreg(each.offset), each.base) == each.expected);
    }
    // Nor around the end of the 8-byte ones.
    CHECK(run(fbreg(32), whole(constant(~uint64_t { 0 } - 15, 8)), {}, 8) == nowhere(OutsideMemory));
    // The address of a variable, as a value.
    CHECK(run(value({ fbreg(12) })) == whole(constant(0x100c, 4)));
    // What clang writes for the frame base leads to one.
    auto const base = run(value({ relocatedGlobal(0) }), std::nullopt);
    CHECK(base == global(0));
    CHECK(run(fbreg(8), base) == whole(InMemory { 0x2008 }));
    CHECK(run(fbreg(8), run(value({ relocatedGlobal(0xffff'ffff) }))) == nowhere({ Reason::OptimizedAway }));
}

TEST_CASE("DwarfExpression.constants", "[dwarf]")
{
    auto const number = [](std::string_view name, Bytes const& pushed, uint64_t expected) {
        return Row { name, value({ pushed }), whole(constant(expected, 8)) };
    };
    check({
        number("lit0", lit(0), 0),
        number("lit31", lit(31), 31),
        number("const1u", op(Op::Const1u).u8(0xff), 0xff),
        number("const1s", op(Op::Const1s).u8(0xff), ~uint64_t { 0 }),
        number("const2u", op(Op::Const2u).u16(0x8000), 0x8000),
        number("const2s", op(Op::Const2s).u16(0x8000), 0xffff'ffff'ffff'8000),
        number("const4u", op(Op::Const4u).u32(0x8000'0000), 0x8000'0000),
        number("const4s", op(Op::Const4s).u32(0x8000'0000), 0xffff'ffff'8000'0000),
        number("const8u", op(Op::Const8u).u64(0x8000'0000'0000'0001), 0x8000'0000'0000'0001),
        number("const8s", op(Op::Const8s).u64(0x8000'0000'0000'0001), 0x8000'0000'0000'0001),
        number("constu", constu(0x1234'5678'9abc), 0x1234'5678'9abc),
        number("consts", consts(-300), static_cast<uint64_t>(-300)),
        { "constx", value({ op(Op::Constx).uleb(0) }), whole(constant(0x100, 4)) },
        { "implicit_value", op(Op::ImplicitValue).uleb(2).u8(7).u8(8), whole(constant(0x0807, 2)) },
        { "implicit_value of nothing", op(Op::ImplicitValue).uleb(0), nowhere({ Reason::Malformed }) },
        { "implicit_value of 17 bytes",
          op(Op::ImplicitValue).uleb(17).u64(0).u64(0).u8(0),
          nowhere({ Reason::Unsupported }) },
        { "implicit_value of 16 bytes",
          op(Op::ImplicitValue).uleb(16).u64(5).u64(0),
          whole(constant(5, 16)) },
    });
}

TEST_CASE("DwarfExpression.arithmeticIsAsWideAsItsOperands", "[dwarf]")
{
    constexpr auto Wide = uint64_t { 0x8000'0001'0000'0010 }; // local 2
    // An operator between a local and a constant.
    auto const with = [](uint32_t index, Bytes const& right, Op which) {
        return value({ local(index), right, op(which) });
    };
    auto const is4 = [](uint64_t bits) {
        return whole(constant(bits, 4));
    };
    auto const is8 = [](uint64_t bits) {
        return whole(constant(bits, 8));
    };
    check({
        { "i32 +", with(1, lit(9), Op::Plus), is4(1) },
        { "i32 -", with(4, lit(3), Op::Minus), is4(0xffff'ffff) },
        { "i32 *", with(1, lit(2), Op::Mul), is4(0xffff'fff0) },
        { "i32 / has a sign", with(1, lit(2), Op::Div), is4(0xffff'fffc) },
        { "i32 / -1", with(1, consts(-1), Op::Div), is4(8) },
        { "i32 %", with(4, lit(7), Op::Mod), is4(2) },
        { "i32 % that a short has not", with(0, lit(7), Op::Mod), nowhere({ Reason::Uncertain }) },
        // Such a mask may make a number of 8 bytes, whose upper ones are then 0.
        { "i32 &", with(1, constu(0xffff), Op::And), is8(0xfff8) },
        { "i32 & -16", with(1, consts(-16), Op::And), is4(0xffff'fff0) },
        { "i32 |", with(4, constu(0xf0), Op::Or), is4(0xf2) },
        { "i32 ^ ~0", value({ local(4), lit(0), op(Op::Not), op(Op::Xor) }), is4(0xffff'fffd) },
        { "i32 <<", with(1, lit(4), Op::Shl), is4(0xffff'ff80) },
        { "i32 << 32", with(1, constu(32), Op::Shl), is4(0) },
        { "i32 >>", with(0, lit(4), Op::Shl), is4(0x1'0000) },
        { "i32 >> that a short has not", with(1, lit(4), Op::Shr), nowhere({ Reason::Uncertain }) },
        { "i32 >> 16, which no short is", with(1, lit(16), Op::Shr), is4(0xffff) },
        { "i32 >> 32", with(1, constu(32), Op::Shr), nowhere({ Reason::Uncertain }) },
        { "i32 >> with a sign", with(1, lit(1), Op::Shra), is4(0xffff'fffc) },
        { "i32 >> 99 with a sign", with(1, constu(99), Op::Shra), nowhere({ Reason::Uncertain }) },
        { "abs", value({ local(1), op(Op::Abs) }), is4(8) },
        { "neg", value({ local(1), op(Op::Neg) }), is4(8) },
        { "not", value({ local(1), op(Op::Not) }), is4(7) },
        // As clang writes them for a long long, in a module of 4-byte addresses.
        { "i64 +", value({ local(2), op(Op::PlusUconst).uleb(0x1'2345'6789) }), is8(Wide + 0x1'2345'6789) },
        { "i64 >> with a sign", with(2, lit(5), Op::Shra), is8(0xfc00'0000'0800'0000) },
        { "i64 >>", with(2, constu(40), Op::Shr), is8(Wide >> 40U) },
        { "i64 ^ ~0", value({ local(2), lit(0), op(Op::Not), op(Op::Xor) }), is8(~Wide) },
        { "i64 -5", with(2, consts(-5), Op::Plus), is8(Wide - 5) },
        // Numbers written in the expression keep all their bits.
        { "~0", value({ lit(0), op(Op::Not) }), is8(~uint64_t { 0 }) },
        { "large + 1", value({ constu(0x1'0000'0000), lit(1), op(Op::Plus) }), is8(0x1'0000'0001) },
        { "1 >> 31 with a sign", value({ lit(1), lit(31), op(Op::Shra) }), is8(0) },
        // But this differs in 4 and in 8 bytes.
        { "-8 >> 1", value({ consts(-8), lit(1), op(Op::Shr) }), nowhere({ Reason::Uncertain }) },
        { "-8 >> 32", value({ consts(-8), constu(32), op(Op::Shr) }), is8(0xffff'ffff) },
        // An operator between values of different widths is none clang writes.
        { "i32 + i64", value({ local(1), local(2), op(Op::Plus) }), nowhere({ Reason::Uncertain }) },
        { "i32 + address",
          join({ local(4), op(Op::Fbreg).sleb(0), op(Op::Plus) }),
          whole(InMemory { 0x1002 }) },
    });
    // The one division that overflows.
    CHECK(run(value({ consts(INT64_MIN), consts(-1), op(Op::Div) }), {}, {}, 8)
          == whole(constant(uint64_t { 1 } << 63U, 8)));
}

TEST_CASE("DwarfExpression.comparisonsThatNeedASignTheyDoNotHaveAreUnavailable", "[dwarf]")
{
    struct Case
    {
        Op which;
        std::array<uint64_t, 3> expected; ///< For 2 and 3, 3 and 3, 3 and 2.
    };
    constexpr auto Cases = std::to_array<Case>({
        { .which = Op::Eq, .expected = { 0, 1, 0 } },
        { .which = Op::Ge, .expected = { 0, 1, 1 } },
        { .which = Op::Gt, .expected = { 0, 0, 1 } },
        { .which = Op::Le, .expected = { 1, 1, 0 } },
        { .which = Op::Lt, .expected = { 1, 0, 0 } },
        { .which = Op::Ne, .expected = { 1, 0, 1 } },
    });
    for (auto const& each: Cases)
    {
        INFO("operator " << static_cast<int>(each.which));
        auto const compare = [&](uint8_t left, uint8_t right) {
            return run(value({ lit(left), lit(right), op(each.which) }));
        };
        CHECK(compare(2, 3) == whole(constant(each.expected[0], 8)));
        CHECK(compare(3, 3) == whole(constant(each.expected[1], 8)));
        CHECK(compare(3, 2) == whole(constant(each.expected[2], 8)));
    }
    auto const with = [](uint32_t index, Bytes const& right, Op which) {
        return value({ local(index), right, op(which) });
    };
    // A number that 4 bytes do not hold tells that 8 are meant.
    CHECK(run(value({ constu(0x1'0000'0001), lit(1), op(Op::Eq) })) == whole(constant(0, 8)));
    // Local 1 is -8 or 4294967288. clang 23 writes the same for `i > 5` and `u > 5`, and for `i % 7` what
    // DWARF defines without a sign.
    check({
        { "above 5?", with(1, lit(5), Op::Gt), nowhere({ Reason::Uncertain }) },
        { "above -16", with(1, consts(-16), Op::Gt), whole(constant(1, 8)) },
        { "equal", with(1, consts(-8), Op::Eq), whole(constant(1, 8)) },
        { "different", with(1, lit(8), Op::Ne), whole(constant(1, 8)) },
        { "rest", with(1, lit(7), Op::Mod), nowhere({ Reason::Uncertain }) },
        { "rest of 8", with(1, lit(1), Op::Mod), whole(constant(0, 4)) },
    });
    auto const units = Units {};
    auto const typed = [&](std::string_view type) {
        auto const convert = op(Op::Convert).uleb(units.type(type));
        return run(value({ local(1), convert, lit(5), op(Op::Gt) }));
    };
    CHECK(typed("DW_ATE_signed_32") == nowhere({ Reason::Uncertain }));
    CHECK(typed("DW_ATE_unsigned_32") == nowhere({ Reason::Uncertain }));
}

TEST_CASE("DwarfExpression.stackOperators", "[dwarf]")
{
    // The three topmost values, as digits.
    auto const digits = [](Bytes const& operators) {
        return value({ lit(1),
                       lit(2),
                       lit(3),
                       operators,
                       lit(10),
                       op(Op::Mul),
                       op(Op::Plus),
                       lit(10),
                       op(Op::Mul),
                       op(Op::Plus) });
    };
    auto const is = [](uint64_t number) {
        return whole(constant(number, 8));
    };
    check({
        { "none", digits({}), is(321) },
        { "swap", digits(op(Op::Swap)), is(231) },
        { "rot", digits(op(Op::Rot)), is(213) },
        { "dup", digits(op(Op::Dup)), is(332) },
        { "over", digits(op(Op::Over)), is(232) },
        { "pick 0", digits(op(Op::Pick).u8(0)), is(332) },
        { "pick 2", digits(op(Op::Pick).u8(2)), is(132) },
        { "drop", digits(join({ lit(9), op(Op::Drop) })), is(321) },
        { "pick too deep", digits(op(Op::Pick).u8(3)), nowhere({ Reason::Malformed }) },
        { "drop of nothing", value({ op(Op::Drop) }), nowhere({ Reason::Malformed }) },
        { "swap of one", value({ lit(1), op(Op::Swap) }), nowhere({ Reason::Malformed }) },
        { "rot of two", value({ lit(1), lit(1), op(Op::Rot) }), nowhere({ Reason::Malformed }) },
        { "plus of one", value({ lit(1), op(Op::Plus) }), nowhere({ Reason::Malformed }) },
        { "nothing left", join({ lit(1), op(Op::Drop) }), nowhere({ Reason::Malformed }) },
        { "stack_value of nothing", op(Op::StackValue), nowhere({ Reason::Malformed }) },
    });
}

TEST_CASE("DwarfExpression.dereferences", "[dwarf]")
{
    auto const sized = [](uint8_t size) {
        return op(Op::DerefSize).u8(size);
    };
    check({
        { "deref, stack_value", value({ local(4), op(Op::Deref) }), whole(constant(0xba98'7654, 4)) },
        { "deref", join({ lit(0), op(Op::Deref) }), whole(InMemory { 0x7654'3210 }) },
        { "deref_size 1", value({ lit(7), sized(1) }), whole(constant(0xfe, 4)) },
        { "deref_size 2", value({ lit(6), sized(2) }), whole(constant(0xfedc, 4)) },
        { "deref_size 0", value({ lit(6), sized(0) }), nowhere({ Reason::Malformed }) },
        { "deref_size 5", value({ lit(0), sized(5) }), nowhere({ Reason::Malformed }) },
        { "outside of memory", value({ lit(5), op(Op::Deref) }), nowhere(OutsideMemory) },
        // Nobody says whether the program has 4 bytes there or 8.
        { "deref, shra",
          value({ local(4), op(Op::Deref), lit(1), op(Op::Shra) }),
          nowhere({ Reason::Uncertain }) },
        { "deref, plus",
          value({ local(4), op(Op::Deref), lit(1), op(Op::Plus) }),
          whole(constant(0xba98'7655, 4)) },
        { "at an i64", value({ local(2), op(Op::Deref) }), nowhere(OutsideMemory) },
    });
    CHECK(run(value({ lit(0), op(Op::Deref) }), {}, {}, 8) == whole(constant(0xfedc'ba98'7654'3210, 8)));
}

TEST_CASE("DwarfExpression.firstValueIsTheObjectsAddress", "[dwarf]")
{
    auto const with = [](Bytes const& expression, std::optional<uint64_t> first) {
        return run(expression, std::nullopt, {}, 4, first);
    };
    auto const plus = op(Op::PlusUconst).uleb(8);
    CHECK(with(plus, 0x40) == whole(InMemory { 0x48 }));
    CHECK(with(plus, std::nullopt) == nowhere({ Reason::Malformed }));
    CHECK(with(plus, 0x1'0000'0000) == nowhere(OutsideMemory));
    // As clang finds a virtual base: an offset from the table the object points to.
    auto const expression = join({ op(Op::Dup),
                                   op(Op::DerefSize).u8(1),
                                   lit(12),
                                   op(Op::Minus),
                                   op(Op::DerefSize).u8(1),
                                   op(Op::Plus) });
    CHECK(with(expression, 0) == whole(InMemory { 0x98 }));
}

TEST_CASE("DwarfExpression.pieces", "[dwarf]")
{
    auto const inLocal = [](uint32_t index, uint32_t bits, uint32_t offset = 0) {
        return Piece { .where = InWasm { .space = WasmSpace::Local, .index = index },
                       .bitSize = bits,
                       .bitOffset = offset };
    };
    auto const missing = [](uint32_t bits, Reason why = Reason::OptimizedAway) {
        return Piece { .where = Unavailable { why }, .bitSize = bits };
    };
    auto const known = [](uint64_t number, uint8_t size, uint32_t bits) {
        return Piece { .where = constant(number, size), .bitSize = bits };
    };
    auto const bitPiece = [](uint32_t size, uint32_t offset) {
        return op(Op::BitPiece).uleb(size).uleb(offset);
    };
    check({
        { "one missing between two",
          join({ value({ local(1) }), piece(4), piece(8), value({ lit(7) }), piece(2) }),
          Location { { inLocal(1, 32), missing(64), known(7, 8, 16) } } },
        { "missing first",
          join({ piece(4), local(4), piece(4) }),
          Location { { missing(32), Piece { .where = InMemory { 2 }, .bitSize = 32 } } } },
        { "a local wider than the piece",
          join({ value({ local(2) }), piece(4) }),
          Location { { inLocal(2, 32) } } },
        { "a local narrower than the piece",
          join({ value({ local(1) }), piece(8) }),
          Location { { inLocal(1, 32), missing(32, Reason::Uncertain) } } },
        { "a constant narrower than the piece",
          join({ value({ local(4), lit(1), op(Op::Plus) }), piece(8) }),
          Location { { known(3, 4, 32), missing(32, Reason::Uncertain) } } },
        { "bits of a local",
          join({ value({ local(1) }),
                 bitPiece(5, 3),
                 value({ local(1) }),
                 bitPiece(8, 28),
                 value({ local(1) }),
                 bitPiece(1, 32) }),
          Location { { inLocal(1, 5, 3),
                       inLocal(1, 4, 28),
                       missing(4, Reason::Uncertain),
                       missing(1, Reason::Uncertain) } } },
        { "bits of memory",
          join({ local(4), bitPiece(3, 70) }),
          Location { { Piece { .where = InMemory { 2 }, .bitSize = 3, .bitOffset = 70 } } } },
        { "implicit_value",
          join({ op(Op::ImplicitValue).uleb(1).u8(9), piece(1) }),
          Location { { known(9, 1, 8) } } },
        // A size of 0 must not become the whole variable.
        { "an empty piece", join({ value({ local(1) }), piece(0), piece(4) }), Location { { missing(32) } } },
        { "an empty piece alone",
          join({ value({ local(1) }), piece(0) }),
          nowhere({ Reason::OptimizedAway }) },
        // What a piece leaves on the stack is not the next piece.
        { "leftovers",
          join({ lit(1), lit(2), piece(4), piece(4) }),
          Location { { Piece { .where = InMemory { 2 }, .bitSize = 32 }, missing(32) } } },
        // A failure of one piece leaves the others alone.
        { "an unsupported piece",
          join({ value({ local(1) }),
                 piece(4),
                 op(Op::EntryValue).uleb(1).u8(0x50),
                 op(Op::StackValue),
                 piece(4),
                 value({ local(4) }),
                 piece(4) }),
          Location { { inLocal(1, 32), missing(32, Reason::Unsupported), inLocal(4, 32) } } },
        { "a piece in an operand that is gone",
          join({ value({ wasm(WasmSpace::Operand, 9) }), piece(4), value({ local(1) }), piece(4) }),
          Location { { missing(32, Reason::NotReadable), inLocal(1, 32) } } },
        // But not one behind which the next piece cannot be found.
        { "an unknown operator",
          join({ value({ local(1) }), piece(4), Bytes {}.u8(0x02), piece(4) }),
          nowhere({ Reason::Unsupported }) },
        { "a jump after a failure",
          join({ value({ local(1) }), piece(4), op(Op::CallRef).u32(1), op(Op::Skip).u16(0), piece(4) }),
          nowhere({ Reason::Unsupported }) },
        { "no size for the last",
          join({ value({ local(1) }), piece(4), value({ local(1) }) }),
          nowhere({ Reason::Malformed }) },
        { "too large", join({ value({ local(1) }), piece(0x2000'0000) }), nowhere({ Reason::LimitReached }) },
        { "a size that would wrap",
          join({ value({ local(1) }), op(Op::Piece).uleb(uint64_t { 1 } << 61U) }),
          nowhere({ Reason::LimitReached }) },
        { "too many bits",
          join({ value({ local(1) }), op(Op::BitPiece).uleb(0x1'0000'0001).uleb(0) }),
          nowhere({ Reason::LimitReached }) },
        { "too far in",
          join({ value({ local(1) }), op(Op::BitPiece).uleb(1).uleb(0x1'0000'0000) }),
          nowhere({ Reason::LimitReached }) },
        // Division by 0 in one piece leaves the others alone.
        { "a division by 0 in one piece",
          join({ value({ local(1), lit(0), op(Op::Div) }), piece(4), value({ local(1) }), piece(4) }),
          Location { { missing(32, Reason::Uncertain), inLocal(1, 32) } } },
        { "a limit in one piece",
          join({ value({ local(1) }), piece(4), op(Op::Skip).u16(static_cast<uint16_t>(-3)), piece(4) }),
          nowhere({ Reason::LimitReached }) },
        { "operators behind a value", join({ value({ local(1) }), lit(1) }), nowhere({ Reason::Malformed }) },
        { "the value twice",
          join({ value({ local(1) }), op(Op::StackValue) }),
          nowhere({ Reason::Malformed }) },
    });
}

TEST_CASE("DwarfExpression.whichPieceAValueIsReadFor", "[dwarf]")
{
    auto const units = Units {};
    auto const first = join({ value({ local(1) }), piece(4) });
    auto const none = piece(4);
    auto const third = join({ value({ local(2) }), op(Op::BitPiece).uleb(3).uleb(1) });
    auto const last = join({ value({ local(1) }), piece(1) });
    auto const all = join({ first, none, third, last });

    auto target = FakeTarget {};
    target.set(WasmSpace::Local, 1, 1, 4);
    target.set(WasmSpace::Local, 2, 2, 4);
    static_cast<void>(evaluate(all.view(), units.unitOf(4), std::nullopt, target, std::nullopt, {}));
    CHECK(target.readFor() == std::vector<uint64_t> { 0, 64, 67 });

    // piecesOf() counts the same.
    struct Found
    {
        uint64_t bit;
        uint64_t size;
        uint64_t from;
        std::vector<std::byte> operators;
        [[nodiscard]] bool operator==(Found const&) const = default;
    };
    auto const bytesOf = [](std::span<std::byte const> bytes) {
        return std::vector<std::byte> { bytes.begin(), bytes.end() };
    };
    auto const taken = [&](Bytes const& expression) {
        auto result = std::vector<Found> {};
        for (auto const& each: piecesOf(expression.view(), units.unitOf(4)))
            result.push_back({ each.bit, each.size, each.from, bytesOf(each.operators) });
        return result;
    };
    auto const one = bytesOf(value({ local(1) }).view());
    auto const two = bytesOf(value({ local(2) }).view());
    CHECK(
        taken(all)
        == std::vector<Found> { { 0, 32, 0, one }, { 32, 32, 0, {} }, { 64, 3, 1, two }, { 67, 8, 0, one } });
    // What has no pieces, or nobody can take apart, is one.
    for (auto const& whole: { Bytes {},
                              value({ local(1) }),
                              join({ first, local(1) }),
                              join({ op(Op::Skip).u16(0), first }),
                              join({ first, op(Op::Piece) }),
                              op(Op::Piece).uleb(uint64_t { 1 } << 40U) })
        CHECK(
            taken(whole)
            == std::vector<Found> { { 0, std::numeric_limits<uint64_t>::max(), 0, bytesOf(whole.view()) } });
}

TEST_CASE("DwarfExpression.piecesAreBounded", "[dwarf]")
{
    constexpr auto Steps = Limits {}.expressionSteps;
    auto const units = Units {};
    auto const& unit = units.unitOf(4);
    auto const piecesIn = [&](uint32_t operators) {
        auto expression = Bytes {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, operators))
            expression.append(op(Op::Piece).uleb(1));
        auto const pieces = piecesOf(expression.view(), unit);
        // Whatever becomes of it, nothing of the expression is left out.
        CHECK(pieces.front().operators.size() == (pieces.size() == 1 ? expression.size() : 0));
        return pieces.size();
    };
    CHECK(piecesIn(Steps) == Steps);
    CHECK(piecesIn(Steps + 1) == 1);
    CHECK(piecesIn(100 * Steps) == 1);
}

TEST_CASE("DwarfExpression.jumps", "[dwarf]")
{
    auto const skip = [](int16_t distance) {
        return op(Op::Skip).u16(static_cast<uint16_t>(distance));
    };
    auto const bra = [](int16_t distance) {
        return op(Op::Bra).u16(static_cast<uint16_t>(distance));
    };
    auto const is = [](uint64_t number) {
        return whole(constant(number, 8));
    };
    check({
        { "skip forwards", value({ lit(1), skip(1), lit(2) }), is(1) },
        { "skip nothing", value({ lit(1), skip(0), lit(2) }), is(2) },
        { "bra taken", value({ lit(1), lit(5), bra(1), lit(2) }), is(1) },
        { "bra not taken", value({ lit(1), lit(0), bra(1), lit(2) }), is(2) },
        // Counts down from 5 and back over 10 bytes, adding 2 each time.
        { "bra backwards",
          value({ lit(0),
                  lit(5),
                  op(Op::Swap),
                  lit(2),
                  op(Op::Plus),
                  op(Op::Swap),
                  lit(1),
                  op(Op::Minus),
                  op(Op::Dup),
                  bra(-10),
                  op(Op::Drop) }),
          is(10) },
        { "skip backwards", value({ skip(4), lit(7), skip(3), skip(-7) }), is(7) },
        { "to the end", join({ local(4), skip(0) }), whole(InMemory { 2 }) },
        { "past the end", join({ lit(1), skip(1) }), nowhere({ Reason::Malformed }) },
        { "before the start", join({ lit(1), skip(-5) }), nowhere({ Reason::Malformed }) },
        { "bra on nothing", bra(0), nowhere({ Reason::Malformed }) },
    });
}

TEST_CASE("DwarfExpression.limits", "[dwarf]")
{
    auto const repeated = [](Bytes const& what, int times) {
        auto all = Bytes {};
        for ([[maybe_unused]] auto const each: std::views::iota(0, times))
            all.append(what);
        return all;
    };
    auto const limit = nowhere({ Reason::LimitReached });
    check({
        { "division by zero", value({ local(1), lit(0), op(Op::Div) }), nowhere({ Reason::Uncertain }) },
        { "rest by zero", value({ lit(1), lit(0), op(Op::Mod) }), nowhere({ Reason::Uncertain }) },
        { "endless", op(Op::Skip).u16(static_cast<uint16_t>(-3)), limit },
        { "endless in pieces", join({ piece(1), op(Op::Skip).u16(static_cast<uint16_t>(-5)) }), limit },
        { "256 values", value({ repeated(lit(3), 256) }), whole(constant(3, 8)) },
        { "257 values", value({ repeated(lit(3), 257) }), limit },
        { "4096 steps", repeated(op(Op::Nop), 4096), nowhere({ Reason::Malformed }) },
        { "4096 useful steps", join({ lit(5), repeated(op(Op::Nop), 4095) }), whole(InMemory { 5 }) },
        { "4097 steps", join({ lit(5), repeated(op(Op::Nop), 4096) }), limit },
    });
    CHECK(run(value({ lit(1), lit(2) }), {}, Limits { .expressionStack = 1 }) == limit);
    CHECK(run(value({ lit(1) }), {}, Limits { .expressionSteps = 1 }) == limit);
}

TEST_CASE("DwarfExpression.convertsBetweenIntegers", "[dwarf]")
{
    auto const units = Units {};
    auto const convert = [&](std::string_view type) {
        return op(Op::Convert).uleb(units.type(type));
    };
    auto const generic = op(Op::Convert).uleb(0);
    auto const through = [&](uint32_t index, std::string_view from, std::string_view to) {
        return value({ local(index), convert(from), convert(to) });
    };
    check({
        // As clang writes them for `long long x = i`, `x = u`, `i = x`.
        { "i32 to i64",
          through(1, "DW_ATE_signed_32", "DW_ATE_signed_64"),
          whole(constant(0xffff'ffff'ffff'fff8, 8)) },
        { "u32 to u64",
          through(1, "DW_ATE_unsigned_32", "DW_ATE_unsigned_64"),
          whole(constant(0xffff'fff8, 8)) },
        { "i64 to i32", through(2, "DW_ATE_unsigned_64", "DW_ATE_unsigned_32"), whole(constant(0x10, 4)) },
        // One bit, for which LLVM writes a size of one byte: the name alone tells.
        { "i1 to u8", through(5, "DW_ATE_unsigned_1", "DW_ATE_unsigned_8"), nowhere({ Reason::Uncertain }) },
        { "i1 to i8", through(5, "DW_ATE_signed_1", "DW_ATE_signed_8"), nowhere({ Reason::Uncertain }) },
        { "3 bits with a sign",
          value({ local(1), convert("three bits"), op(Op::Not) }),
          whole(constant(0xff, 1)) },
        { "a sign and none, extended",
          value({ local(5),
                  convert("DW_ATE_signed_8"),
                  local(5),
                  convert("DW_ATE_unsigned_8"),
                  op(Op::Or),
                  convert("DW_ATE_signed_32") }),
          nowhere({ Reason::Uncertain }) },
        { "3 bits",
          value({ local(1), convert("three bits"), convert("DW_ATE_signed_8") }),
          whole(constant(0, 1)) },
        { "a name that is not LLVM's",
          value({ local(1), convert("int_24") }),
          whole(constant(0xffff'fff8, 4)) },
        { "no number in the name",
          value({ local(1), convert("DW_ATE_signed_x") }),
          whole(constant(0xffff'fff8, 4)) },
        { "too large a number",
          value({ local(1), convert("DW_ATE_signed_99999999999999999999") }),
          whole(constant(0xffff'fff8, 4)) },
        { "a number and more",
          value({ local(1), convert("DW_ATE_signed_8 of 4") }),
          whole(constant(0xffff'fff8, 4)) },
        { "a number that is not the size",
          value({ local(1), convert("DW_ATE_signed_12") }),
          whole(constant(0xffff'fff8, 4)) },
        { "no name", value({ local(1), convert("no name") }), whole(constant(0xffff'fff8, 4)) },
        { "no size", value({ local(1), convert("no size") }), nowhere({ Reason::Unsupported }) },
        { "of nothing", value({ convert("DW_ATE_signed_32") }), nowhere({ Reason::Malformed }) },
        { "a comparison to bool",
          value({ local(4), lit(1), op(Op::Gt), convert("DW_ATE_unsigned_1"), convert("DW_ATE_unsigned_8") }),
          whole(constant(1, 1)) },
        { "to an address",
          join({ local(5), convert("DW_ATE_unsigned_8"), generic }),
          whole(InMemory { 0xff }) },
        { "a literal",
          value({ consts(-1), convert("DW_ATE_signed_64") }),
          whole(constant(~uint64_t { 0 }, 8)) },
        // Nobody says how to extend it.
        { "i32 to 64 bits at once",
          value({ local(1), convert("DW_ATE_signed_64") }),
          nowhere({ Reason::Uncertain }) },
        { "128 bits", through(2, "DW_ATE_signed_64", "DW_ATE_signed_128"), nowhere({ Reason::Unsupported }) },
        { "float", value({ local(1), convert("float") }), nowhere({ Reason::Unsupported }) },
        { "what is meant wider",
          value({ local(1), constu(32), op(Op::Shl), convert("DW_ATE_signed_32") }),
          nowhere({ Reason::Uncertain }) },
        { "no base type", value({ local(1), convert("pointer") }), nowhere({ Reason::Malformed }) },
        { "outside of the unit",
          value({ local(1), op(Op::Convert).uleb(~uint64_t { 0 }) }),
          nowhere({ Reason::Malformed }) },
        { "in the unit's header",
          value({ local(1), op(Op::Convert).uleb(1) }),
          nowhere({ Reason::Malformed }) },
        // A type narrower than an address is none.
        { "u8 as an address",
          join({ local(5), convert("DW_ATE_unsigned_8") }),
          nowhere({ Reason::Uncertain }) },
    });
}

TEST_CASE("DwarfExpression.registersOfAMachine", "[dwarf]")
{
    // As a program for x86-64 has them, made up by hand.
    auto const units = Units {};
    auto target = FakeTarget {};
    target.setRegister(0, 0x1234, 8);
    target.setRegister(5, 0xffff'ffff'ffff'fff8, 8);
    target.setRegister(6, 0x7000, 8); // the frame pointer
    target.setRegister(31, 0x31, 4);
    target.setRegister(300, 7, 16);
    target.setCallFrame(0x7100);
    auto const at = [&](Bytes const& expression,
                        std::optional<Location> const& frameBase = std::nullopt,
                        uint64_t size = 0,
                        uint8_t addressSize = 8) {
        return evaluate(expression.view(),
                        units.unitOf(addressSize),
                        frameBase,
                        target,
                        std::nullopt,
                        VariableSize { size });
    };
    auto const reg = [](uint8_t number) {
        return Bytes {}.u8(std::to_underlying(Op::Reg0) + number);
    };
    auto const breg = [](uint8_t number, int64_t offset) {
        return Bytes {}.u8(std::to_underlying(Op::Breg0) + number).sleb(offset);
    };
    auto const missing = nowhere({ Reason::NotReadable });

    // The variable is the register.
    CHECK(at(reg(0)) == whole(InRegister { 0 }));
    CHECK(at(reg(31)) == whole(InRegister { 31 }));
    CHECK(at(op(Op::Regx).uleb(300)) == whole(InRegister { 300 }));
    CHECK(at(reg(1)) == missing);
    CHECK(at(join({ reg(0), lit(1) })) == nowhere({ Reason::Malformed }));
    CHECK(at(join({ lit(1), reg(0) })) == nowhere({ Reason::Malformed }));
    CHECK(at(join({ lit(1), piece(4), reg(0), piece(4) }))
          == Location { { Piece { .where = InMemory { 1 }, .bitSize = 32 },
                          Piece { .where = InRegister { 0 }, .bitSize = 32 } } });
    CHECK(at(join({ reg(0), piece(4), reg(31), piece(8) }))
          == Location { { Piece { .where = InRegister { 0 }, .bitSize = 32 },
                          Piece { .where = InRegister { 31 }, .bitSize = 32 },
                          Piece { .where = Unavailable { Reason::Uncertain }, .bitSize = 32 } } });

    // The register holds an address, or a number to compute with.
    CHECK(at(breg(6, -16)) == whole(InMemory { 0x6ff0 }));
    CHECK(at(op(Op::Bregx).uleb(6).sleb(16)) == whole(InMemory { 0x7010 }));
    CHECK(at(breg(5, 16)) == nowhere(OutsideMemory));
    CHECK(at(value({ breg(5, 16) })) == whole(constant(8, 8)));
    CHECK(at(value({ breg(0, 0) })) == whole(constant(0x1234, 8)));
    CHECK(at(value({ breg(31, -0x32) })) == whole(constant(0xffff'ffff, 4)));
    CHECK(at(breg(1, 0)) == missing);
    CHECK(at(op(Op::Bregx).uleb(300).sleb(0)) == nowhere({ Reason::Unsupported }));
    // An address of 8 bytes does not lie in a register of 4.
    CHECK(at(breg(31, 0)) == nowhere({ Reason::Uncertain }));
    // An int in it is not told from a long.
    auto const shifted = value({ breg(5, 0), lit(1), op(Op::Shr) });
    CHECK(at(shifted) == nowhere({ Reason::Uncertain }));
    CHECK(at(shifted, std::nullopt, 8) == whole(constant(0x7fff'ffff'ffff'fffc, 8)));

    // Frame bases: a register, and the canonical frame address.
    auto const local = op(Op::Fbreg).sleb(-8);
    CHECK(at(local, at(reg(6))) == whole(InMemory { 0x6ff8 }));
    CHECK(at(local, at(op(Op::CallFrameCfa))) == whole(InMemory { 0x70f8 }));
    CHECK(at(local, at(reg(1))) == missing);
    CHECK(at(local, at(op(Op::Regx).uleb(300))) == nowhere({ Reason::Unsupported }));
    target.setCallFrame(0x1'0000'0000);
    CHECK(at(op(Op::CallFrameCfa), std::nullopt, 0, 4) == nowhere(OutsideMemory));
    // A program of WebAssembly has none of these.
    auto program = WasmTarget {};
    for (auto const& expression: { reg(0), breg(0, 0), op(Op::CallFrameCfa) })
        CHECK(evaluate(expression.view(), units.unitOf(4), std::nullopt, program) == missing);
    CHECK(evaluate(join({ lit(0), op(Op::Deref) }).view(), units.unitOf(4), std::nullopt, program)
          == nowhere({ .why = Reason::NotReadable, .error = ReadError::NoMemory }));
}

TEST_CASE("DwarfExpression.typeIsReadOnce", "[dwarf]")
{
    // The name of a type may be as long as the section, and an expression may name it at each of its steps.
    constexpr auto Length = 1'000'000U;
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::Yes);
    builder.abbreviation(2,
                         Tag::BaseType,
                         HasChildren::No,
                         { { .name = At::Name, .form = Form::String },
                           { .name = At::Encoding, .form = Form::Data1 },
                           { .name = At::ByteSize, .form = Form::Data1 },
                           { .name = At::Alignment, .form = Form::Data1 } });
    // A type with more attributes than are read.
    builder.abbreviation(3,
                         Tag::BaseType,
                         HasChildren::No,
                         { { .name = At::Encoding, .form = Form::Data1 },
                           { .name = At::ByteSize, .form = Form::Data1 },
                           { .name = At::BitSize, .form = Form::Data1 },
                           { .name = At::Alignment, .form = Form::Data1 },
                           { .name = At::DeclLine, .form = Form::Data1 } });
    builder.unit();
    builder.entry(1);
    auto const name = std::string(Length, 'x');
    auto const type =
        builder.entry(2, Bytes {}.string(name).u8(std::to_underlying(Encoding::Unsigned)).u8(4).u8(4));
    auto others = std::vector<uint32_t> {};
    for ([[maybe_unused]] auto const each: std::views::iota(0, 17))
        others.push_back(
            builder.entry(2, Bytes {}.string("int").u8(std::to_underlying(Encoding::Signed)).u8(4).u8(4)));
    auto const large = builder.entry(3, Bytes {}.u32(0).u8(0));
    builder.endChildren();
    auto const info = DebugInfo::of(builder.sections(), Limits { .entryAttributes = 4 });
    REQUIRE(info.has_value());
    auto const& unit = info->units().front();
    auto target = FakeTarget {};
    auto const at = [&](Bytes const& expression) {
        return evaluate(expression.view(), unit, std::nullopt, target);
    };
    auto const convert = [](uint32_t offset) {
        return op(Op::Convert).uleb(offset);
    };

    auto const once = convert(type);
    auto const back = op(Op::Skip).u16(static_cast<uint16_t>(-3 - static_cast<int>(once.size())));
    auto const before = info->counters()[SectionId::Info];
    CHECK(at(join({ lit(1), once, back })) == nowhere({ Reason::LimitReached }));
    CHECK(info->counters()[SectionId::Info] - before <= 3 * uint64_t { Length });

    CHECK(at(join({ lit(1), convert(large) })) == nowhere({ Reason::LimitReached }));

    // No program has so many types of integers.
    auto many = lit(1);
    for (auto const offset: others | std::views::take(16))
        many.append(convert(offset));
    CHECK(at(value({ many })) == whole(constant(1, 4)));
    CHECK(at(value({ many, convert(others.back()) })) == nowhere({ Reason::LimitReached }));
}

TEST_CASE("DwarfExpression.reasonsHaveWords", "[dwarf]")
{
    CHECK(messageOf(Reason::OptimizedAway) == "optimized away");
    CHECK(messageOf(LastReason) == ReasonTable.back().message);
}

TEST_CASE("DwarfExpression.whatIsNotSupportedIsUnavailable", "[dwarf]")
{
    // Each has a piece behind it, which is found all the same.
    auto const known = std::vector<std::pair<std::string_view, Bytes>> {
        { "xderef", op(Op::Xderef) },
        { "xderef_size", op(Op::XderefSize).u8(1) },
        { "push_object_address", op(Op::PushObjectAddress) },
        { "call2", op(Op::Call2).u16(1) },
        { "call4", op(Op::Call4).u32(1) },
        { "call_ref", op(Op::CallRef).u32(1) },
        { "form_tls_address", op(Op::FormTlsAddress) },
        { "implicit_pointer", op(Op::ImplicitPointer).u32(1).sleb(-300) },
        { "entry_value", op(Op::EntryValue).uleb(3).append(local(1)) },
        { "const_type", op(Op::ConstType).uleb(300).u8(2).u16(1) },
        { "regval_type", op(Op::RegvalType).uleb(300).uleb(300) },
        { "deref_type", op(Op::DerefType).u8(4).uleb(300) },
        { "xderef_type", op(Op::XderefType).u8(4).uleb(300) },
        { "reinterpret", op(Op::Reinterpret).uleb(300) },
        { "GNU_push_tls_address", op(Op::GNUPushTlsAddress) },
        { "GNU_implicit_pointer", op(Op::GNUImplicitPointer).u32(1).sleb(-300) },
        { "GNU_entry_value", op(Op::GNUEntryValue).uleb(1).u8(0x50) },
        { "GNU_addr_index", op(Op::GNUAddrIndex).uleb(300) },
        { "GNU_const_index", op(Op::GNUConstIndex).uleb(300) },
    };
    for (auto const& [name, expression]: known)
    {
        INFO(name);
        CHECK(run(expression) == nowhere({ Reason::Unsupported }));
        CHECK(run(join({ expression, piece(1), value({ lit(1) }), piece(1) }))
              == Location { { Piece { .where = Unavailable { Reason::Unsupported }, .bitSize = 8 },
                              Piece { .where = constant(1, 8), .bitSize = 8 } } });
    }
    for (auto const code: { 0x00, 0x01, 0x02, 0x04, 0x05, 0x07, 0xaa, 0xdf, 0xe1, 0xe9, 0xee, 0xf4, 0xff })
    {
        INFO("operator " << code);
        CHECK(run(join({ lit(1), Bytes {}.u8(static_cast<uint8_t>(code)), lit(1), op(Op::StackValue) }))
              == nowhere({ Reason::Unsupported }));
    }
}

TEST_CASE("DwarfExpression.operandsThatAreCutOffAreUnavailable", "[dwarf]")
{
    for (auto const& whole: { op(Op::Addr).u32(1),
                              op(Op::Const8u).u64(1),
                              constu(300),
                              consts(-300),
                              op(Op::Skip).u16(0),
                              relocatedGlobal(1),
                              local(300),
                              op(Op::BitPiece).uleb(1).uleb(300),
                              op(Op::ImplicitValue).uleb(4).u32(1),
                              op(Op::EntryValue).uleb(2).u16(1),
                              op(Op::ConstType).uleb(1).u8(2).u16(1),
                              op(Op::Convert).uleb(300) })
    {
        INFO("operator " << std::to_integer<int>(whole.view().front()));
        for (auto const size: std::views::iota(uint32_t { 1 }, whole.size()))
        {
            auto part = whole;
            part.truncate(size);
            CHECK(run(part) == nowhere({ Reason::Malformed }));
        }
    }
}

TEST_CASE("DwarfExpression.unitThatCannotBeReadHasNoLocations", "[dwarf]")
{
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::No);
    builder.unit({ .addressSize = 2 });
    builder.entry(1);
    auto const info = DebugInfo::of(builder.sections());
    REQUIRE(info.has_value());
    auto target = FakeTarget {};
    CHECK(evaluate(lit(1).view(), info->units().front(), std::nullopt, target)
          == nowhere({ Reason::Unsupported }));
}

TEST_CASE("DwarfExpression.anyBytesGiveALocation", "[dwarf]")
{
    auto const units = Units {};
    auto target = FakeTarget {};
    fill(target);
    // A fixed-seed xorshift64, so that every run and every platform tries the same bytes.
    auto state = uint64_t { 0x9e37'79b9'7f4a'7c15 };
    auto const random = [&state] {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        return state >> 32U;
    };
    auto wrong = 0;
    for ([[maybe_unused]] auto const round: std::views::iota(0, 20'000))
    {
        auto bytes = Bytes {};
        for ([[maybe_unused]] auto const each: std::views::iota(0U, 1U + (random() % 24U)))
        {
            // Mostly small operands and operators, so that some expressions go far.
            auto const number = static_cast<uint8_t>(random() % 256U);
            bytes.u8(random() % 3U == 0 ? number % 8U : number);
        }
        auto const& unit = units.unitOf(random() % 2U == 0 ? 4 : 8);
        auto const location = evaluate(bytes.view(), unit, inLocal0(), target, random() % 64U);
        auto const isWhole = location.pieces.size() == 1 && location.pieces.front().bitSize == 0;
        auto const isSound = std::ranges::all_of(location.pieces, [&](Piece const& piece) {
            auto const* const constant = std::get_if<Constant>(&piece.where);
            auto const size = constant != nullptr ? constant->size : WasmValueSize;
            return size != 0 && size <= WasmValueSize && (isWhole || piece.bitSize != 0)
                   && (constant == nullptr || uint64_t { piece.bitOffset } + piece.bitSize <= size * 8U);
        });
        if (location.pieces.empty() || !isSound)
            ++wrong;
    }
    CHECK(wrong == 0);
}

TEST_CASE("DwarfExpression.whatIsMeantWiderIsNeverComputedNarrow", "[dwarf]")
{
    // What the pinned clang writes with -O2 -gdwarf-4, which has no DW_OP_convert: a 4-byte number becomes
    // one of 8 bytes by `constu 0xffffffff, and`, or by `dup, constu 31, shr, ~0, mul, constu 32, shl, or`.
    auto const extended = join({ local(0), constu(0xffff'ffff), op(Op::And) });
    auto const signExtended = join({ local(0),
                                     op(Op::Dup),
                                     constu(31),
                                     op(Op::Shr),
                                     lit(0),
                                     op(Op::Not),
                                     op(Op::Mul),
                                     constu(32),
                                     op(Op::Shl),
                                     op(Op::Or) });
    auto const is = [](uint64_t bits) {
        return whole(constant(bits, 8));
    };
    auto const unknown = nowhere({ Reason::Uncertain });
    struct Case
    {
        std::string_view source;
        uint32_t local;
        Bytes expression;
        Location expected; ///< The program's value, or nothing where 4 bytes would give another.
    };
    auto const cases = std::vector<Case> {
        { "uint32_t idx = (uint64_t)x * 100u >> 32",
          0x8000'0000,
          value({ extended, constu(100), op(Op::Mul), constu(32), op(Op::Shr) }),
          is(50) },
        { "uint32_t hi = (uint64_t)a * 1000u >> 32",
          0x1000'0000,
          value({ extended, constu(1000), op(Op::Mul), constu(32), op(Op::Shr) }),
          is(0x3e) },
        { "unsigned r = (uint64_t)u * 3 >> 1",
          0x8000'0000,
          value({ extended, lit(3), op(Op::Mul), lit(1), op(Op::Shr) }),
          unknown },
        { "unsigned r = (unsigned long long)(long long)i >> 3",
          0xffff'fff8,
          value({ signExtended, lit(3), op(Op::Shr) }),
          unknown },
        { "long long q = (long long)u / -3",
          0x8000'0000,
          value({ extended, constu(static_cast<uint64_t>(-3)), op(Op::Div) }),
          unknown },
        { "unsigned long long w = ((unsigned long long)u << 4) >> 2",
          0x1000'0000,
          value({ extended, lit(4), op(Op::Shl), lit(2), op(Op::Shr) }),
          unknown },
        // The extensions themselves, and what keeps the low bytes right.
        { "unsigned long long w = u", 0x8000'0000, value({ extended }), is(0x8000'0000) },
        { "long long w = i", 0xffff'fff8, value({ signExtended }), whole(constant(0xffff'fff8, 4)) },
        { "long long w = i + 9LL",
          0xffff'fff8,
          value({ signExtended, op(Op::PlusUconst).uleb(9) }),
          whole(constant(1, 4)) },
        { "~, twice, turned",
          0xffff'fff8,
          value({ signExtended, op(Op::Not), op(Op::Neg), lit(3), op(Op::Swap), op(Op::Drop) }),
          whole(constant(3, 8)) },
        // What reads the lost bytes.
        { "abs", 0xffff'fff8, value({ signExtended, op(Op::Abs) }), unknown },
        { "a comparison", 1, value({ signExtended, lit(1), op(Op::Eq) }), unknown },
        { "a branch", 1, join({ signExtended, op(Op::Bra).u16(0), lit(1) }), unknown },
        { "an address", 1, signExtended, unknown },
        { "what lies there", 1, value({ signExtended, op(Op::Deref) }), unknown },
        { "a shift by more bits than there are",
          0x1000,
          value({ local(0), constu(32), op(Op::Shr) }),
          unknown },
        { "a number of more bytes", 0x1000, value({ local(0), constu(0x1'0000'0000), op(Op::Lt) }), unknown },
    };
    auto const units = Units {};
    for (auto const& each: cases)
        for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
            for (auto const addressSize: { uint8_t { 4 }, uint8_t { 8 } })
            {
                INFO(each.source << ", version " << version << ", addresses of " << int { addressSize });
                auto target = FakeTarget {};
                target.set(WasmSpace::Local, 0, each.local, 4);
                CHECK(
                    evaluate(each.expression.view(), units.unitOf(addressSize, version), std::nullopt, target)
                    == each.expected);
            }
}

TEST_CASE("DwarfExpression.sizeOfTheVariableTellsItsWidth", "[dwarf]")
{
    // In DWARF 4 clang writes `long long y = x / -3` like `int y = (int) x / -3`.
    constexpr auto Number = uint64_t { 600'000'000'000 };
    constexpr auto Quotient = static_cast<uint64_t>(-200'000'000'000);
    auto const units = Units {};
    auto const quotient = join({ local(0), consts(-3), op(Op::Div) });
    auto const as = [&](Bytes const& expression, uint64_t size) {
        auto target = FakeTarget {};
        target.set(WasmSpace::Local, 0, Number, 8);
        return evaluate(
            expression.view(), units.unitOf(4, 4), std::nullopt, target, std::nullopt, VariableSize { size });
    };
    auto const unknown = nowhere({ Reason::Uncertain });
    CHECK(as(value({ quotient }), 8) == whole(constant(Quotient, 8)));
    CHECK(as(value({ quotient, lit(1), op(Op::Plus) }), 8) == whole(constant(Quotient + 1, 8)));
    CHECK(as(value({ quotient }), 4) == unknown);
    CHECK(as(value({ quotient }), 0) == unknown);
    // The size of a piece tells as much.
    CHECK(as(join({ value({ quotient }), piece(8) }), 16)
          == Location { { Piece { .where = constant(Quotient, 8), .bitSize = 64 } } });
    CHECK(as(join({ value({ quotient }), piece(4) }), 8)
          == Location { { Piece { .where = Unavailable { Reason::Uncertain }, .bitSize = 32 } } });
    // One that begins further in gives no value that depends on the width, but any other.
    auto const bitsFrom8 = op(Op::BitPiece).uleb(56).uleb(8);
    CHECK(as(join({ value({ quotient }), bitsFrom8 }), 8)
          == Location {
              { Piece { .where = Unavailable { Reason::Uncertain }, .bitSize = 56, .bitOffset = 8 } } });
    CHECK(as(join({ value({ local(0), lit(1), op(Op::Plus) }), bitsFrom8 }), 8)
          == Location { { Piece { .where = constant(Number + 1, 8), .bitSize = 56, .bitOffset = 8 } } });
    // The bits of so large a size do not fit 64 bits: they would be those of 4 bytes.
    CHECK(as(value({ quotient }), (uint64_t { 1 } << 61U) + 4) == whole(constant(Quotient, 8)));
    // What may have become one of 8 bytes only then, and what is none of the variable's.
    CHECK(as(value({ quotient, constu(0xffff'ffff), op(Op::And) }), 8) == unknown);
    CHECK(as(value({ quotient, op(Op::Dup), op(Op::Or) }), 8) == unknown);
    CHECK(as(value({ quotient, lit(5), op(Op::Lt) }), 8) == unknown);
    CHECK(as(quotient, 8) == unknown);
    // An address of 4 bytes is no number that takes 8, although this one would fit: 0x55555557, or 1 of 4
    // bytes.
    auto target = FakeTarget {};
    target.set(WasmSpace::Local, 0, 0x1'0000'0005, 8);
    auto const third = join({ local(0), lit(3), op(Op::Div) });
    CHECK(evaluate(third.view(), units.unitOf(4, 4), std::nullopt, target) == unknown);
}

TEST_CASE("DwarfExpression.shortsAreComputedAsSuch", "[dwarf]")
{
    auto const units = Units {};
    auto const as = [&](Bytes const& expression, uint32_t number, uint64_t size, uint16_t version) {
        auto target = FakeTarget {};
        target.set(WasmSpace::Local, 0, number, 4);
        return evaluate(value({ expression }).view(),
                        units.unitOf(4, version),
                        std::nullopt,
                        target,
                        std::nullopt,
                        VariableSize { size });
    };
    auto const convert = [&](std::string_view type) {
        return op(Op::Convert).uleb(units.type(type));
    };
    auto const signExtended = [](uint8_t bits) {
        return join({ op(Op::Dup),
                      lit(static_cast<uint8_t>(bits - 1)),
                      op(Op::Shr),
                      lit(0),
                      op(Op::Not),
                      op(Op::Mul),
                      lit(bits),
                      op(Op::Shl),
                      op(Op::Or) });
    };
    auto const unknown = nowhere({ Reason::Uncertain });

    // The pinned clang writes this of `int16_t r; r >>= 1; int i = r;` in a loop, with 0xfffe on the stack.
    auto const halved = join({ local(0), lit(1), op(Op::Shra) });
    CHECK(as(join({ halved, signExtended(16) }), 0xfffe, 4, 4) == unknown);
    CHECK(as(join({ halved, convert("DW_ATE_signed_16"), convert("DW_ATE_signed_32") }), 0xfffe, 4, 5)
          == unknown);
    // `signed char c; _Bool b = c < 0;`
    CHECK(as(join({ local(0), consts(0), op(Op::Lt) }), 0x80, 1, 5) == unknown);
    // Where the short is right as well.
    CHECK(as(join({ halved, signExtended(16) }), 0x7ffe, 4, 4) == whole(constant(0x3fff, 8)));

    for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
    {
        INFO("version " << version);
        // `int j = i >> 4`: a variable of 4 bytes is no short.
        auto const shifted = join({ local(0), lit(4), op(Op::Shra) });
        CHECK(as(shifted, 0x12345, 4, version) == whole(constant(0x1234, 4)));
        CHECK(as(shifted, 0x12345, 2, version) == unknown);
        CHECK(as(shifted, 0x12345, 0, version) == unknown);
        CHECK(as(shifted, 0x1234, 2, version) == whole(constant(0x123, 4)));
        CHECK(as(shifted, 0x1234, 1, version) == unknown);
        CHECK(as(shifted, 0x12, 1, version) == whole(constant(1, 4)));
        // What only an int is computed with tells as much, for all that was computed before.
        CHECK(as(join({ shifted, constu(100'000), op(Op::Plus) }), 0x12345, 0, version)
              == whole(constant(0x1234 + 100'000, 4)));
        CHECK(as(join({ shifted, constu(0xffff'ffff), op(Op::And) }), 0x12345, 0, version)
              == whole(constant(0x1234, 8)));
        CHECK(as(join({ shifted, constu(0xffff), op(Op::And) }), 0x12345, 4, version) == unknown);
    }
    // `long long w = i >> 4`, which only an int is extended to like this.
    auto const shifted = join({ local(0), lit(4), op(Op::Shra) });
    auto const wide = join({ op(Op::Dup),
                             lit(31),
                             op(Op::Shr),
                             lit(0),
                             op(Op::Not),
                             op(Op::Mul),
                             constu(32),
                             op(Op::Shl),
                             op(Op::Or) });
    CHECK(as(join({ shifted, wide }), 0x12345, 8, 4) == whole(constant(0x1234, 4)));
    CHECK(as(join({ shifted, convert("DW_ATE_signed_32"), convert("DW_ATE_signed_64") }), 0x12345, 8, 5)
          == whole(constant(0x1234, 8)));
    // Of `short b = b == 3;` in a loop clang makes one bit, and of `int v = b;` this, which is 1 in the
    // program.
    CHECK(as(join({ local(0), signExtended(1) }), 1, 4, 4) == unknown);
    CHECK(as(join({ local(0), signExtended(1) }), 0, 4, 4) == whole(constant(0, 8)));
    CHECK(as(join({ local(0), convert("DW_ATE_signed_1"), convert("DW_ATE_signed_32") }), 0, 4, 5)
          == whole(constant(0, 4)));
    CHECK(as(join({ local(0), convert("DW_ATE_signed_1"), convert("DW_ATE_signed_32") }), 1, 4, 5)
          == unknown);
    // `long long w = (signed char) c` is known whole.
    CHECK(as(join({ local(0), signExtended(8) }), 0xfe, 8, 4)
          == whole(constant(static_cast<uint64_t>(-2), 8)));
    // A number computed from literals may have overflowed: it does not tell a width as a written one does.
    CHECK(as(join({ constu(0xffff'ffff), lit(1), op(Op::Plus), local(0), op(Op::Plus) }), 5, 4, 4)
          == whole(constant(5, 4)));
    CHECK(as(join({ constu(0xffff'ffff), lit(1), op(Op::Plus), lit(4), op(Op::Shr) }), 5, 4, 4) == unknown);
}

TEST_CASE("DwarfExpression.comparisonsMayBeNarrower", "[dwarf]")
{
    // The pinned clang writes `_Bool b = (short) i` like `_Bool b = i` with -gdwarf-4, and with either
    // version a comparison of a short, above which its local holds anything, like one of an int.
    auto const units = Units {};
    auto const compare = [&](uint32_t number, Bytes const& with, Op which, uint16_t version) {
        auto target = FakeTarget {};
        target.set(WasmSpace::Local, 0, number, 4);
        return evaluate(
            value({ local(0), with, op(which) }).view(), units.unitOf(4, version), std::nullopt, target);
    };
    CHECK(compare(0x1'0000, lit(0), Op::Ne, 4) == nowhere({ Reason::Uncertain }));
    CHECK(compare(0x100, lit(0), Op::Ne, 4) == nowhere({ Reason::Uncertain }));
    CHECK(compare(0x101, lit(0), Op::Ne, 4) == whole(constant(1, 8)));
    CHECK(compare(0x1'0000, lit(0), Op::Ne, 5) == nowhere({ Reason::Uncertain }));
    // One byte does not hold 1000, nor do two 100000.
    CHECK(compare(1000, constu(1000), Op::Ge, 4) == whole(constant(1, 8)));
    CHECK(compare(0x1'0000, constu(100'000), Op::Lt, 4) == whole(constant(1, 8)));
}

TEST_CASE("DwarfExpression.aTypesSignIsNotTheOperators", "[dwarf]")
{
    // What the pinned clang writes with -O2 -gdwarf-5: the type comes from the last cast, the operator from
    // the instruction, and one operator stands for both signs.
    auto const units = Units {};
    auto const convert = [&](std::string_view type) {
        return op(Op::Convert).uleb(units.type(type));
    };
    auto const isSigned = join({ local(0), convert("DW_ATE_signed_32"), convert("DW_ATE_signed_64") });
    auto const isUnsigned = join({ local(0), convert("DW_ATE_unsigned_32"), convert("DW_ATE_unsigned_64") });
    auto const toBool = join({ convert("DW_ATE_unsigned_1"), convert("DW_ATE_unsigned_8") });
    auto const minus3 = constu(static_cast<uint64_t>(-3));
    struct Case
    {
        std::string_view source;
        uint32_t local;
        Bytes expression;
        Location expected;
    };
    auto const cases = std::vector<Case> {
        { "_Bool small = (unsigned long long)(long long)i < 100ULL",
          0xffff'ffff,
          value({ isSigned, constu(100), op(Op::Lt), toBool }),
          nowhere({ Reason::Uncertain }) },
        { "_Bool b = (unsigned long long)(long long)i > 5ULL",
          0xffff'ffff,
          value({ isSigned, lit(5), op(Op::Gt), toBool }),
          nowhere({ Reason::Uncertain }) },
        { "long long q = (long long)u / -3",
          6,
          value({ isUnsigned, minus3, op(Op::Div) }),
          whole(constant(static_cast<uint64_t>(-2), 8)) },
        { "long long r = (long long)u % -3",
          7,
          value({ isUnsigned, minus3, op(Op::Mod) }),
          nowhere({ Reason::Uncertain }) },
        { "_Bool small = (unsigned long long)(long long)i < 100ULL, for 7",
          7,
          value({ isSigned, constu(100), op(Op::Lt), toBool }),
          whole(constant(1, 1)) },
    };
    for (auto const& each: cases)
        for (auto const addressSize: { uint8_t { 4 }, uint8_t { 8 } })
        {
            INFO(each.source);
            auto target = FakeTarget {};
            target.set(WasmSpace::Local, 0, each.local, 4);
            CHECK(evaluate(each.expression.view(), units.unitOf(addressSize), std::nullopt, target)
                  == each.expected);
        }
}

namespace
{

/// The same numbers on every run and platform: xorshift64 from a fixed seed.
class Random
{
  public:
    /// The next number below @p bound.
    [[nodiscard]] uint32_t below(uint32_t bound)
    {
        _state ^= _state << 13U;
        _state ^= _state >> 7U;
        _state ^= _state << 17U;
        return static_cast<uint32_t>((_state >> 32U) % bound);
    }

    /// A number of any size, often a small one or one at the edge of a type.
    [[nodiscard]] uint64_t number()
    {
        auto const bits = (uint64_t { below(1U << 16U) } << 48U) | (uint64_t { below(1U << 24U) } << 24U)
                          | uint64_t { below(1U << 24U) };
        auto const sized = bits >> below(64);
        switch (below(4))
        {
            case 0: return 0 - sized;
            case 1: return (uint64_t { 1 } << below(64)) + below(5) - 2;
            default: return sized;
        }
    }

  private:
    uint64_t _state = 0x9e37'79b9'7f4a'7c15;
};

/// Whether a number has a sign.
enum class Sign : uint8_t
{
    Unsigned,
    Signed,
};

/// A C integer type.
struct CType
{
    uint8_t bits; ///< Its size.
    Sign sign;    ///< Whether it has a sign.
};

[[nodiscard]] uint64_t lowBits(uint64_t number, unsigned bits)
{
    return bits >= 64 ? number : number & ((uint64_t { 1 } << bits) - 1);
}

[[nodiscard]] int64_t withSign(uint64_t number, unsigned bits)
{
    return static_cast<int64_t>(number << (64 - bits)) >> (64 - bits);
}

/// One sign or the other.
[[nodiscard]] Sign anySign(Random& random)
{
    return random.below(2) == 0 ? Sign::Unsigned : Sign::Signed;
}

/// A C expression over one local, computed as the program does and written as clang describes it to a
/// debugger once the optimiser has dropped it.
class Program
{
  public:
    /// The local itself, of any type. Above a number of 1 or 2 bytes it holds anything.
    Program(Units const& units, uint16_t version, Random& random):
        _units { units },
        _version { version },
        _random { random },
        _type { .bits = Sizes[random.below(4)], .sign = anySign(random) },
        _start { std::max(_type.bits, uint8_t { 32 }) },
        _local { lowBits(random.number(), _start) },
        _number { lowBits(_local, _type.bits) },
        _text { local(0) }
    {
    }

    /// Goes on with a random operation.
    void step()
    {
        auto const choice = _random.below(16);
        if (choice < 5)
            cast();
        else if (choice < 7)
            shift();
        else if (choice < 9)
            divide();
        else if (choice < 11)
            compare();
        else
            combine();
    }

    /// The program's value of the variable.
    [[nodiscard]] uint64_t number() const { return _number; }
    /// The bytes of the variable.
    [[nodiscard]] uint8_t size() const { return _type.bits / 8; }
    /// The location expression, with DW_OP_stack_value.
    [[nodiscard]] Bytes text() const { return value({ _text }); }

    /// Puts the local where the expression looks for it.
    void fill(FakeTarget& target) const { target.set(WasmSpace::Local, 0, _local, _start / 8); }

  private:
    static constexpr auto Sizes =
        std::array { uint8_t { 8 }, uint8_t { 16 }, uint8_t { 32 }, uint8_t { 64 } };

    void add(Bytes const& operators) { _text.append(operators); }

    void addConvert(CType const& type)
    {
        auto const name =
            std::format("DW_ATE_{}_{}", type.sign == Sign::Signed ? "signed" : "unsigned", type.bits);
        add(op(Op::Convert).uleb(_units.type(name)));
    }

    /// Changes the size, as LLVM's trunc, zext and sext do.
    void resize(CType const& from, CType const& to)
    {
        if (from.bits == to.bits)
            return;
        auto const isWider = to.bits > from.bits;
        auto const sign = isWider ? from.sign : Sign::Unsigned;
        if (_version >= 5)
        {
            addConvert({ .bits = from.bits, .sign = sign });
            addConvert({ .bits = to.bits, .sign = sign });
        }
        else if (isWider && sign == Sign::Unsigned)
            add(constu(lowBits(~uint64_t { 0 }, from.bits)).append(op(Op::And)));
        else if (isWider)
            add(join({ op(Op::Dup),
                       constu(from.bits - 1U),
                       op(Op::Shr),
                       lit(0),
                       op(Op::Not),
                       op(Op::Mul),
                       constu(from.bits),
                       op(Op::Shl),
                       op(Op::Or) }));
        // Of what makes a number smaller nothing is written before version 5.
        auto const wide =
            sign == Sign::Signed ? static_cast<uint64_t>(withSign(_number, from.bits)) : _number;
        _number = lowBits(wide, to.bits);
    }

    void cast()
    {
        auto const to = CType { .bits = Sizes[_random.below(4)], .sign = anySign(_random) };
        resize(_type, to);
        _type = to;
        // C computes in an int at least, or the optimiser goes to a long long at once; but where it sees that
        // the result is the same it computes with the short itself, too.
        if (to.bits >= 32 || _random.below(3) == 0)
            return;
        auto const next =
            CType { .bits = static_cast<uint8_t>(_random.below(2) == 0 ? 32 : 64), .sign = Sign::Signed };
        resize(to, next);
        _type = next;
    }

    /// Writes a constant of the type, extended by its sign to 64 bits as LLVM does.
    void addConstant(uint64_t number)
    {
        auto const wide = withSign(number, _type.bits);
        if (wide >= 0 && wide < 32)
            add(lit(static_cast<uint8_t>(wide)));
        else if (wide == -1)
            add(lit(0).append(op(Op::Not)));
        else
            add(_random.below(2) == 0 ? consts(wide) : constu(static_cast<uint64_t>(wide)));
    }

    void shift()
    {
        auto const count = _random.below(_type.bits);
        addConstant(count);
        if (_random.below(2) == 0)
        {
            add(op(Op::Shl));
            _number = lowBits(_number << count, _type.bits);
        }
        else if (_type.sign == Sign::Signed)
        {
            add(op(Op::Shra));
            _number = lowBits(static_cast<uint64_t>(withSign(_number, _type.bits) >> count), _type.bits);
        }
        else
        {
            add(op(Op::Shr));
            _number >>= count;
        }
    }

    void divide()
    {
        // LLVM describes divisions of numbers with a sign alone. By -1 it negates.
        auto const by = withSign(_random.number(), _type.bits);
        if (_type.sign == Sign::Unsigned || by == 0 || by == -1)
            return;
        addConstant(static_cast<uint64_t>(by));
        auto const left = withSign(_number, _type.bits);
        auto const isQuotient = _random.below(2) == 0;
        add(op(isQuotient ? Op::Div : Op::Mod));
        _number = lowBits(static_cast<uint64_t>(isQuotient ? left / by : left % by), _type.bits);
    }

    void compare()
    {
        auto const with = lowBits(_random.number(), _type.bits);
        addConstant(with);
        auto const isLess = _type.sign == Sign::Signed
                                ? withSign(_number, _type.bits) < withSign(with, _type.bits)
                                : _number < with;
        switch (_random.below(3))
        {
            case 0:
                add(op(Op::Lt));
                _number = isLess ? 1 : 0;
                break;
            case 1:
                add(op(Op::Ge));
                _number = isLess ? 0 : 1;
                break;
            default:
                add(op(Op::Eq));
                _number = _number == with ? 1 : 0;
                break;
        }
        // As it is, or negated: then the optimiser extends the bit by its sign.
        resize({ .bits = 1, .sign = anySign(_random) }, { .bits = 32, .sign = Sign::Signed });
        _type = { .bits = 32, .sign = Sign::Signed };
    }

    void combine()
    {
        auto const with = lowBits(_random.number(), _type.bits);
        auto const which = _random.below(6);
        // A product with -1 is a negation to LLVM, which it does not describe.
        if (which == 2 && withSign(with, _type.bits) == -1)
            return;
        if (which == 0 && withSign(with, _type.bits) >= 0)
        {
            add(op(Op::PlusUconst).uleb(with));
            _number = lowBits(_number + with, _type.bits);
            return;
        }
        addConstant(with);
        constexpr auto Which = std::array { Op::Plus, Op::Minus, Op::Mul, Op::And, Op::Or, Op::Xor };
        auto const results = std::array {
            _number + with, _number - with, _number * with, _number & with, _number | with, _number ^ with,
        };
        add(op(Which[which]));
        _number = lowBits(results[which], _type.bits);
    }

    Units const& _units;
    uint16_t _version;
    Random& _random;
    CType _type;
    uint8_t _start;   ///< The bits of the local.
    uint64_t _local;  ///< What it holds.
    uint64_t _number; ///< The value so far, without the bits its type does not have.
    Bytes _text;      ///< The expression so far.
};

} // namespace

TEST_CASE("DwarfExpression.whatClangWritesGivesTheProgramsValueOrNothing", "[dwarf]")
{
    constexpr auto Programs = 100'000;
    auto const units = Units {};
    auto random = Random {};
    for (auto const version: { uint16_t { 4 }, uint16_t { 5 } })
    {
        auto known = 0;
        auto complete = 0;
        for (auto const number: std::views::iota(0, Programs))
        {
            auto program = Program { units, version, random };
            for ([[maybe_unused]] auto const each: std::views::iota(0U, 1U + random.below(6)))
                program.step();
            auto target = FakeTarget {};
            program.fill(target);
            auto const addressSize = random.below(2) == 0 ? uint8_t { 4 } : uint8_t { 8 };
            auto const text = program.text();
            // Every other time as a caller who does not know the size of the variable.
            auto const variable = VariableSize { number % 2 == 0 ? program.size() : uint64_t { 0 } };
            auto const location =
                evaluate(text.view(), units.unitOf(addressSize, version), std::nullopt, target, {}, variable);
            REQUIRE(location.pieces.size() == 1);
            auto const& where = location.pieces.front().where;
            CHECK_FALSE(std::holds_alternative<InMemory>(where));
            auto const* const found = std::get_if<Constant>(&where);
            if (found == nullptr)
                continue;
            ++known;
            auto const size = std::min(found->size, program.size());
            complete += size == program.size() ? 1 : 0;
            auto const expected = constant(program.number(), size);
            if (!std::ranges::equal(std::span { found->bytes }.first(size),
                                    std::span { expected.bytes }.first(size)))
            {
                auto bytes = std::string {};
                for (auto const byte: text.view())
                    bytes += std::format("{:02x} ", std::to_integer<int>(byte));
                FAIL("program " << number << ", version " << version << ", addresses of "
                                << int { addressSize } << ", expected " << program.number() << ": " << bytes);
            }
        }
        // Nothing would be right, too, but of no use.
        INFO("version " << version << ": " << known << " known, " << complete << " of them whole");
        CHECK(known > Programs / 2);
        CHECK(complete > Programs / 3);
    }
}

TEST_CASE("DwarfExpression.ofAUnitThatIsNotReadSaysWhy", "[dwarf]")
{
    // What a unit cannot be read for is what its values are missing for. Neither a version of long ago
    // nor addresses of 2 bytes are supported.
    auto builder = SectionBuilder {};
    builder.abbreviation(1, Tag::CompileUnit, HasChildren::No);
    builder.unit({ .version = 2 });
    builder.entry(1);
    builder.unit({ .version = 5, .addressSize = 2 });
    builder.entry(1);
    auto const info = DebugInfo::of(builder.sections()).value();
    REQUIRE(info.units().size() == 2);
    auto target = FakeTarget {};
    for (auto const& unit: info.units())
        CHECK(evaluate(value({ lit(1) }).view(), unit, std::nullopt, target)
              == nowhere({ Reason::Unsupported }));
}

TEST_CASE("DwarfOperators.behindTheLastByteThereIsNone", "[dwarf]")
{
    auto counters = ReadCounters {};
    auto const bytes = Bytes {}.u8(std::to_underlying(Op::Nop));
    auto reader = ByteReader { bytes.view(), SectionId::Info, counters };
    CHECK(detail::readOperator(reader, 4).value().op == Op::Nop);
    CHECK(detail::readOperator(reader, 4).error()
          == Error { .code = ErrorCode::Truncated, .section = SectionId::Info, .offset = 1 });
}
