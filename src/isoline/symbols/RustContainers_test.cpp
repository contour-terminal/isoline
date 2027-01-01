// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/symbols/Expression.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/ExpressionEvaluator.hpp>
#include <isoline/symbols/detail/ExpressionParser.hpp>
#include <isoline/symbols/detail/Formatter.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>
#include <isoline/symbols/testing/Description.hpp>
#include <isoline/symbols/testing/Stopped.hpp>

// The strings, vectors, slices, cells and counted pointers of Rust by the built-in rules, with types as rustc
// 1.99.1 describes them for wasm32.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace detail = isoline::symbols::detail;
using isoline::dwarf::At;
using isoline::dwarf::Encoding;
using isoline::dwarf::Tag;

namespace
{

constexpr auto LanguageOfRust = uint64_t { 0x1c };
constexpr auto LanguageOfCpp = uint64_t { 0x21 };

/// A member of a made-up structure.
struct Field
{
    std::string_view name;
    uint32_t type;
    uint64_t offset;
};

/// Debug information as rustc writes it, and a guest with values of its types.
class Crate
{
  public:
    explicit Crate(uint64_t language = LanguageOfRust):
        made { { .addressSize = 4 }, { number(At::Language, language) } },
        byte { made.base("u8", Encoding::Unsigned, 1) },
        integer { made.base("i32", Encoding::Signed, 4) },
        size { made.base("usize", Encoding::Unsigned, 4) },
        unit { made.base("()", Encoding::Unsigned, 0) },
        bytePointer { pointer("*const u8", byte) }
    {
        global = within({ "alloc", "alloc" }, [&] { return structure("Global", 0, {}); });
        auto const nonNull = within({ "core", "ptr" }, [&] {
            return structure("NonNull<u8>", 4, { { "pointer", bytePointer, 0 } }, { byte });
        });
        auto const unique = within({ "core", "ptr" }, [&] {
            return structure("Unique<u8>", 4, { { "pointer", nonNull, 0 } }, { byte });
        });
        auto const capacity =
            within({ "core", "num" }, [&] { return structure("UsizeNoHighBit", 4, { { "__0", size, 0 } }); });
        buffer = within({ "alloc", "raw_vec" }, [&] {
            return structure("RawVecInner<alloc::alloc::Global>",
                             8,
                             { { "ptr", unique, 4 }, { "cap", capacity, 0 } },
                             { global });
        });
    }

    /// Adds something in namespaces.
    template <typename Add>
    uint32_t within(std::vector<std::string_view> const& namespaces, Add const& add)
    {
        for (auto const name: namespaces)
            made.begin(Tag::Namespace, { named(name) });
        auto const result = add();
        for ([[maybe_unused]] auto const name: namespaces)
            made.end();
        return result;
    }

    /// Adds a structure.
    /// @param arguments The types of its template parameters.
    uint32_t structure(std::string_view name,
                       uint64_t bytes,
                       std::vector<Field> const& fields,
                       std::vector<uint32_t> const& arguments = {})
    {
        auto const type = made.begin(Tag::StructureType, { named(name), number(At::ByteSize, bytes) });
        for (auto const argument: arguments)
            made.add(Tag::TemplateTypeParameter, { ofType(argument), named("T") });
        for (auto const& field: fields)
            made.member(field.name, field.type, field.offset);
        made.end();
        return type;
    }

    /// Adds a pointer or a reference, which has a name.
    uint32_t pointer(std::string_view name, uint32_t target)
    {
        return made.add(Tag::PointerType, { named(name), ofType(target) });
    }

    /// Adds `Vec<T>` with its buffer.
    /// @param name The name of T.
    uint32_t vectorOf(std::string_view name, uint32_t element)
    {
        return vectorWith(name, { element, global });
    }

    /// Adds a `Vec` with other template parameters than its name says.
    uint32_t vectorWith(std::string_view name, std::vector<uint32_t> const& arguments)
    {
        auto const raw = within({ "alloc", "raw_vec" }, [&] {
            return structure(std::format("RawVec<{}, alloc::alloc::Global>", name),
                             8,
                             { { "inner", buffer, 0 } },
                             arguments);
        });
        return within({ "alloc", "vec" }, [&] {
            return structure(std::format("Vec<{}, alloc::alloc::Global>", name),
                             12,
                             { { "buf", raw, 0 }, { "len", size, 8 } },
                             arguments);
        });
    }

    /// Adds `String`.
    uint32_t string()
    {
        auto const bytes = vectorOf("u8", byte);
        return within({ "alloc", "string" },
                      [&] { return structure("String", 12, { { "vec", bytes, 0 } }); });
    }

    /// Adds a pointer with a length: a slice or a text.
    uint32_t slice(std::string_view name, uint32_t element)
    {
        auto const data = made.leading(Tag::PointerType, element);
        return structure(name, 8, { { "data_ptr", data, 0 }, { "length", size, 4 } });
    }

    /// Adds `Cell<T>` or `RefCell<T>`.
    /// @param at Where the value is in it.
    uint32_t cell(std::string_view name, uint32_t type, uint64_t at = 0)
    {
        return within({ "core", "cell" }, [&] {
            auto const inner = structure("UnsafeCell<T>", 4, { { "value", type, 0 } });
            return structure(name, 4 + at, { { "value", inner, at } });
        });
    }

    /// Adds `Rc<T>`.
    uint32_t counted(std::string_view name, uint32_t type)
    {
        auto const count = cell("Cell<usize>", size);
        return within({ "alloc", "rc" }, [&] {
            auto const inner =
                structure(std::format("RcInner<{}>", name),
                          12,
                          { { "strong", count, 0 }, { "weak", count, 4 }, { "value", type, 8 } });
            auto const nonNull = structure("NonNull<T>", 4, { { "pointer", pointer("*const T", inner), 0 } });
            return structure(std::format("Rc<{}, alloc::alloc::Global>", name), 4, { { "ptr", nonNull, 0 } });
        });
    }

    /// Adds `Option<T>` that has nothing where its first 4 bytes are 0.
    /// @param at Where the value is in it.
    uint32_t optional(std::string_view name, uint32_t type, uint64_t at)
    {
        return within({ "core", "option" }, [&] {
            auto const none = structure("None", 16, {});
            auto const some = structure("Some", 16, { { "__0", type, at } });
            auto const result =
                made.begin(Tag::StructureType,
                           { named(std::format("Option<{}>", name)), number(At::ByteSize, at + 12) });
            auto const part = made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
            made.retarget(
                part,
                made.add(Tag::Member,
                         { ofType(size), number(At::DataMemberLocation, 0), flag(At::Artificial) }));
            made.begin(Tag::Variant, { number(At::DiscrValue, 0) });
            made.member("None", none, 0);
            made.end();
            made.begin(Tag::Variant, {});
            made.member("Some", some, 0);
            made.end();
            made.end();
            made.end();
            return result;
        });
    }

    /// Opens the types.
    void open(Formatters formatters = {}, Stopped::OtherUnits others = Stopped::OtherUnits::Unread)
    {
        stopped = std::make_unique<Stopped>(made, others);
        formats = std::make_shared<detail::FormatContext>(std::move(formatters));
    }

    /// A value as the rules show it.
    [[nodiscard]] Value at(uint32_t type, uint64_t address) const
    {
        return detail::formatted(formats, stopped->at(type, address));
    }

    /// Writes numbers of 4 bytes.
    void put(uint64_t address, std::vector<uint64_t> const& words) const
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
            stopped->guest.put(address + (4 * index), words[index], 4);
    }

    /// Writes a text.
    void putText(uint64_t address, std::string_view text) const
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
            stopped->guest.put(address + index, static_cast<unsigned char>(text[index]), 1);
    }

    Description made;
    uint32_t byte;
    uint32_t integer;
    uint32_t size;
    uint32_t unit;
    uint32_t bytePointer;
    uint32_t global = 0;
    uint32_t buffer = 0;
    std::unique_ptr<Stopped> stopped;
    std::shared_ptr<detail::FormatContext> formats;
};

/// The text of a value and those of its children: `size 2 [0]=1 [1]=2`.
[[nodiscard]] std::string withChildren(Value const& value)
{
    auto result = value.text();
    for (auto const& child: value.children(0, 100).values)
        result += std::format(" {}={}", child.name(), child.text());
    return result;
}

constexpr auto Damaged = std::string_view { "damaged, or not constructed" };

} // namespace

TEST_CASE("Formatter.rustStrings", "[symbols]")
{
    auto crate = Crate {};
    auto const string = crate.string();
    auto const text = crate.slice("&str", crate.byte);
    auto const mutableText = crate.slice("&mut str", crate.byte);
    auto const boxed = crate.slice("alloc::boxed::Box<str, alloc::alloc::Global>", crate.byte);
    crate.open();
    crate.putText(0x80, "owned\xff");

    // The capacity, the pointer, the length.
    crate.put(0x10, { 5, 0x80, 5 });
    CHECK(withChildren(crate.at(string, 0x10)) == "\"owned\"");
    crate.put(0x10, { 9, 0x80, 3 });
    CHECK(withChildren(crate.at(string, 0x10)) == "\"own\"");
    // What is no UTF-8 is shown as in a string of C++.
    crate.put(0x10, { 9, 0x80, 6 });
    CHECK(withChildren(crate.at(string, 0x10)) == "\"owned\\xff\"");
    // An empty one has a pointer to nowhere.
    crate.put(0x10, { 0, 1, 0 });
    CHECK(withChildren(crate.at(string, 0x10)) == "\"\"");
    for (auto const& words: { std::vector<uint64_t> { 2, 0x80, 3 },
                              std::vector<uint64_t> { 0, 0, 0 },
                              std::vector<uint64_t> { 0xffff'ffff, 0x80, 0xffff'fff0 } })
    {
        crate.put(0x10, words);
        CHECK(crate.at(string, 0x10).text() == Damaged);
    }

    for (auto const type: { text, mutableText, boxed })
    {
        crate.put(0x10, { 0x80, 5 });
        CHECK(withChildren(crate.at(type, 0x10)) == "\"owned\"");
        crate.put(0x10, { 1, 0 });
        CHECK(withChildren(crate.at(type, 0x10)) == "\"\"");
        crate.put(0x10, { 0, 0 });
        CHECK(crate.at(type, 0x10).text() == Damaged);
        crate.put(0x10, { 0x80, 0xffff'fff0 });
        CHECK(crate.at(type, 0x10).text() == Damaged);
    }
}

TEST_CASE("Formatter.rustSlices", "[symbols]")
{
    auto crate = Crate {};
    auto const types = std::vector {
        crate.slice("&[i32]", crate.integer),
        crate.slice("&mut [i32]", crate.integer),
        crate.slice("alloc::boxed::Box<[i32], alloc::alloc::Global>", crate.integer),
    };
    crate.open();
    crate.put(0x80, { 7, 8 });
    for (auto const type: types)
    {
        crate.put(0x10, { 0x80, 2 });
        CHECK(withChildren(crate.at(type, 0x10)) == "size 2 [0]=7 [1]=8");
        crate.put(0x10, { 4, 0 });
        CHECK(withChildren(crate.at(type, 0x10)) == "size 0");
        crate.put(0x10, { 0, 0 });
        CHECK(crate.at(type, 0x10).text() == Damaged);
        crate.put(0x10, { 0x80, 0x4000'0000 });
        CHECK(crate.at(type, 0x10).text() == Damaged);
    }
}

TEST_CASE("Formatter.rustVectors", "[symbols]")
{
    auto crate = Crate {};
    auto const numbers = crate.vectorOf("i32", crate.integer);
    auto const grid = crate.vectorOf("alloc::vec::Vec<i32, alloc::alloc::Global>", numbers);
    auto const string = crate.string();
    auto const texts = crate.vectorOf("alloc::string::String", string);
    auto const units = crate.vectorOf("()", crate.unit);
    // The unit has no name of these for a search to find.
    auto const references = crate.vectorOf("&i32", crate.pointer("&i32", crate.integer));
    auto const arrays = crate.vectorOf("[i32; 2]", crate.made.array(crate.integer, { 2 }));
    crate.open();
    crate.put(0x80, { 7, 8, 9 });

    crate.put(0x10, { 4, 0x80, 3 });
    CHECK(withChildren(crate.at(numbers, 0x10)) == "size 3 [0]=7 [1]=8 [2]=9");
    CHECK(crate.at(numbers, 0x10).children(1, 1).values.at(0).address() == 0x84);
    crate.put(0x10, { 0, 4, 0 });
    CHECK(withChildren(crate.at(numbers, 0x10)) == "size 0");
    for (auto const& words: { std::vector<uint64_t> { 2, 0x80, 3 },
                              std::vector<uint64_t> { 0, 4, 3 },
                              std::vector<uint64_t> { 0, 0, 0 },
                              std::vector<uint64_t> { 0xffff'ffff, 0x80, 0xffff'fff0 } })
    {
        crate.put(0x10, words);
        CHECK(crate.at(numbers, 0x10).text() == Damaged);
    }

    // Nothing is allocated for elements without bytes, of which there may be any number.
    crate.put(0x10, { 0, 1, 3 });
    CHECK(withChildren(crate.at(units, 0x10)) == "size 3 [0]=() [1]=() [2]=()");
    crate.put(0x10, { 0, 1, 0xffff'ffff });
    CHECK(crate.at(units, 0x10).text() == "size 4294967295");

    crate.put(0x10, { 1, 0x80, 1 });
    CHECK(withChildren(crate.at(arrays, 0x10)) == "size 1 [0]={…}");
    crate.put(0x40, { 0x84 });
    crate.put(0x10, { 1, 0x40, 1 });
    CHECK(withChildren(crate.at(references, 0x10)) == "size 1 [0]=0x84");
    CHECK(crate.at(references, 0x10).children(0, 1).values.at(0).children(0, 1).values.at(0).text() == "8");

    crate.put(0x40, { 2, 0x80, 2, 0, 4, 0 });
    crate.put(0x10, { 2, 0x40, 2 });
    CHECK(withChildren(crate.at(grid, 0x10)) == "size 2 [0]=size 2 [1]=size 0");
    crate.putText(0x80, "ab");
    CHECK(withChildren(crate.at(texts, 0x10)) == "size 2 [0]=\"ab\" [1]=\"\"");
}

TEST_CASE("Formatter.aRustVectorWhoseElementsAreNotKnown", "[symbols]")
{
    auto crate = Crate {};
    auto const declared = crate.made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
    auto const rows = std::vector {
        // Nothing says what `Lost` is, and `Far` is described elsewhere.
        crate.vectorWith("Lost", {}),
        crate.vectorOf("Far", declared),
    };
    // It has fewer parameters than its name has arguments, so nobody can tell what this one is for.
    auto const unpaired = crate.vectorWith("Lost", { crate.integer });
    // The parameter is just declared, and what describes it is elsewhere, though in the same unit.
    auto const nearby = crate.made.add(Tag::StructureType, { named("Near"), flag(At::Declaration) });
    crate.structure("Near", 4, { { "n", crate.integer, 0 } });
    auto const near = crate.vectorOf("Near", nearby);
    // One of two types of a name is not enough to tell.
    crate.structure("Twin", 4, { { "a", crate.integer, 0 } });
    crate.structure("Twin", 4, { { "b", crate.integer, 0 } });
    auto const twins = crate.vectorWith("Twin", {});
    // The parameter says which one it is.
    auto const third = crate.structure("Twin", 4, { { "c", crate.integer, 0 } });
    auto const told = crate.vectorOf("Twin", third);
    crate.open({}, Stopped::OtherUnits::Asked);
    crate.put(0x80, { 7 });
    crate.put(0x10, { 1, 0x80, 1 });
    for (auto const type: { rows[0], rows[1], unpaired, twins })
    {
        auto const value = crate.at(type, 0x10);
        CHECK(withChildren(value) == "{…} buf={…} len=1");
        CHECK(value.explanation().contains("there is no type `"));
    }
    CHECK(withChildren(crate.at(near, 0x10).children(0, 1).values.at(0)) == "{…} n=7");
    auto const value = crate.at(told, 0x10);
    CHECK(value.text() == "size 1");
    CHECK(withChildren(value.children(0, 1).values.at(0)) == "{…} c=7");
}

TEST_CASE("Formatter.aRustSliceWhoseElementsAreNotKnown", "[symbols]")
{
    // Its pointer leads to a type that is just declared. That is no damage.
    auto crate = Crate {};
    auto const declared = crate.made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
    auto const slices = std::vector {
        crate.slice("&[Far]", declared),
        crate.slice("&mut [Far]", declared),
        crate.slice("alloc::boxed::Box<[Far], alloc::alloc::Global>", declared),
    };
    auto const optional = crate.optional("&[Far]", slices.front(), 4);
    crate.open();
    for (auto const type: slices)
    {
        crate.put(0x10, { 0x80, 2 });
        auto const value = crate.at(type, 0x10);
        CHECK(value.text() == "{…}");
        CHECK(value.children(0, 9).values.at(1).text() == "2");
        CHECK_FALSE(value.explanation().contains("cannot be right"));
        // An empty one is empty, whatever its elements would be.
        crate.put(0x10, { 0x80, 0 });
        CHECK(withChildren(crate.at(type, 0x10)) == "size 0");
        // No type makes this one right.
        crate.put(0x10, { 0, 2 });
        CHECK(crate.at(type, 0x10).text() == Damaged);
    }
    crate.put(0x10, { 1, 0x80, 2 });
    CHECK(crate.at(optional, 0x10).text() == "Some({…})");
}

TEST_CASE("Formatter.containersWhoseElementsAreNotKnown", "[symbols]")
{
    auto program = Crate { LanguageOfCpp };
    auto const declared = program.made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
    auto const pointer = program.made.leading(Tag::PointerType, declared);
    auto const blocks = program.made.leading(Tag::PointerType, pointer);
    auto const nothing = program.made.add(Tag::PointerType, { number(At::ByteSize, 4) });
    auto const array = program.made.array(declared, { 4 });
    auto const three = [&](std::string_view name, uint32_t first, uint32_t second) {
        return program.structure(
            name, 12, { { "a", first, 0 }, { "b", second, 4 }, { "c", program.size, 8 } });
    };
    auto const span = three("Span", pointer, program.size);
    auto const range = three("Range", pointer, pointer);
    auto const queue = three("Queue", blocks, program.size);
    auto const behind = three("Behind", program.bytePointer, nothing);
    auto const small = program.structure("Small", 20, { { "c", program.size, 0 }, { "a", array, 4 } });
    auto const whole = program.structure("Whole", 16, { { "a", array, 0 } });
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [
        { "type": "Span", "variants": [ { "items": { "data": "a", "size": "b", "capacity": "c" } } ] },
        { "type": "Range", "variants": [ { "items": { "data": "a", "end": "b" } } ] },
        { "type": "Queue", "variants": [ { "segments": {
            "blocks": "a", "start": "b", "size": "c", "blockBytes": 16 } } ] },
        { "type": "Behind", "variants": [ { "items": { "data": "a", "size": "b.count" } } ] },
        { "type": "Small", "variants": [ { "items": { "data": "a", "size": "c" } } ] },
        { "type": "Whole", "variants": [ { "items": { "array": "a" } } ] } ] })");
    REQUIRE(rules.has_value());
    program.open({ .user = { *std::move(rules) } });
    program.put(0x80, { 0xa0, 0xb0 });
    struct Row
    {
        uint32_t type;
        std::vector<uint64_t> words;
        std::string_view text;
    };
    auto const rows = std::vector<Row> {
        { span, { 0x80, 2, 2 }, "{…}" },
        { span, { 0x80, 0, 2 }, "size 0" },
        { span, { 0, 2, 2 }, Damaged },
        { range, { 0x80, 0x90, 0 }, "{…}" },
        { range, { 0x80, 0x80, 0 }, "size 0" },
        { range, { 0, 0x80, 0 }, Damaged },
        { range, { 0x90, 0x80, 0 }, Damaged },
        { queue, { 0x80, 0, 2 }, "{…}" },
        { queue, { 0x80, 0, 0 }, "size 0" },
        // There is no block, or no table.
        { queue, { 0x200, 0, 2 }, Damaged },
        { queue, { 0, 0, 2 }, Damaged },
        // The size is behind a pointer to `void`, which may lead to anything but from null.
        { behind, { 0x80, 0x90, 0 }, "{…}" },
        { behind, { 0x80, 0, 0 }, Damaged },
        { small, { 2 }, "{…}" },
        { small, { 0 }, "size 0" },
        { whole, {}, "{…}" },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.type, row.words);
        program.put(0x10, row.words);
        CHECK(program.at(row.type, 0x10).text() == row.text);
    }
}

TEST_CASE("Formatter.aRuleTakesNoTypeOfAnotherFunction", "[symbols]")
{
    // The unit just declares `Item`, and a function has one of its own.
    auto program = Crate { LanguageOfCpp };
    program.made.add(Tag::StructureType, { named("Item"), flag(At::Declaration) });
    auto const fields =
        std::vector<Field> { { "data", program.bytePointer, 0 }, { "size", program.size, 4 } };
    auto const list = std::vector<Field> { { "first", program.bytePointer, 0 } };
    auto const outer = std::array { program.structure("Buf", 8, fields), program.structure("List", 4, list) };
    program.made.begin(Tag::Subprogram, { named("function") });
    program.structure("Item", 8, { { "next", program.bytePointer, 0 }, { "value", program.integer, 4 } });
    auto const inner = std::array { program.structure("Buf", 8, fields), program.structure("List", 4, list) };
    program.made.end();
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [
        { "type": "Buf", "variants": [ { "items": { "data": "data", "size": "size", "element": "Item" } } ] },
        { "type": "List", "variants": [ { "list": {
            "first": "first", "next": "next", "node": "Item", "value": "value" } } ] } ] })");
    REQUIRE(rules.has_value());
    program.open({ .user = { *std::move(rules) } });
    program.put(0x80, { 0, 7 });
    program.put(0x10, { 0x80, 1 });
    for (auto const type: outer)
        CHECK(program.at(type, 0x10).text() == "{…}");
    CHECK(program.at(inner[0], 0x10).text() == "size 1");
    CHECK(withChildren(program.at(inner[1], 0x10)) == "size 1 [0]=7");
}

TEST_CASE("Formatter.elementsAreOfTheVeryTypeOfTheArgument", "[symbols]")
{
    // `struct Buf<T>` and one with a pack, of types that their file only declares.
    auto program = Crate { LanguageOfCpp };
    auto const declare = [&](std::string_view name) {
        return program.made.add(Tag::StructureType, { named(name), flag(At::Declaration) });
    };
    auto const local = declare("Local");
    auto const far = declare("Far");
    auto const other = declare("Other");
    auto const fields =
        std::vector<Field> { { "data", program.bytePointer, 0 }, { "size", program.size, 4 } };
    auto const bufferOf = [&](std::string_view name, uint32_t element) {
        return program.structure(std::format("Buf<{}>", name), 8, fields, { element });
    };
    auto const packOf = [&](std::string_view name, std::vector<uint32_t> const& elements) {
        auto const type = program.made.begin(Tag::StructureType, { named(name), number(At::ByteSize, 8) });
        for (auto const& field: fields)
            program.made.member(field.name, field.type, field.offset);
        program.made.add(Tag::TemplateTypeParameter, { ofType(elements.front()), named("T") });
        program.made.begin(Tag::GNUTemplateParameterPack, { named("U") });
        for (auto const element: elements | std::views::drop(1))
            program.made.add(Tag::TemplateTypeParameter, { ofType(element) });
        program.made.end();
        program.made.end();
        return type;
    };
    // Nothing describes the type, and another function has one of the name.
    auto const lost = std::vector { bufferOf("Local", local),
                                    packOf("Pack<Local>", { local }),
                                    packOf("Pack<Local, int>", { local, program.integer }) };
    // Another file describes this one, and these are two files that do not agree.
    auto const found = std::vector { bufferOf("Far", far),
                                     packOf("Pack<Far>", { far }),
                                     packOf("Pack<Far, Local>", { far, local }) };
    auto const doubted = bufferOf("Other", other);
    program.made.begin(Tag::Subprogram, { named("other") });
    program.structure("Local", 4, { { "f", program.integer, 0 } });
    program.structure("Far", 4, { { "g", program.integer, 0 } });
    program.made.end();
    for (auto const* const member: { "x", "y" })
    {
        program.made.unit({ number(At::Language, LanguageOfCpp) });
        auto const integer = program.made.base("int", Encoding::Signed, 4);
        program.structure("Far", 4, { { "x", integer, 0 } });
        program.structure("Other", 4, { { member, integer, 0 } });
    }
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [
        { "type": ["Buf<*>", "Pack<*, **>"], "variants": [
            { "items": { "data": "data", "size": "size", "element": "$1" } } ] } ] })");
    REQUIRE(rules.has_value());
    program.open({ .user = { *std::move(rules) } }, Stopped::OtherUnits::Asked);
    program.put(0x80, { 7, 8 });
    program.put(0x10, { 0x80, 2 });
    for (auto const type: lost)
    {
        auto const value = program.at(type, 0x10);
        CHECK(value.text() == "{…}");
        CHECK(value.explanation().contains("there is no type `Local`"));
    }
    for (auto const type: found)
    {
        auto const value = program.at(type, 0x10);
        CHECK(value.text() == "size 2");
        CHECK(withChildren(value.children(1, 1).values.at(0)) == "{…} x=8");
    }
    CHECK(program.at(doubted, 0x10).text() == "{…}");
    // Elements behind a null pointer.
    program.put(0x10, { 0, 2 });
    CHECK(program.at(found.front(), 0x10).text() == Damaged);
}

TEST_CASE("Formatter.elementsNeedWhatPointsToThem", "[symbols]")
{
    // The type of the elements is known, but where they are is a number.
    auto program = Crate { LanguageOfCpp };
    auto const buffer = program.structure(
        "Buf<i32>", 8, { { "data", program.size, 0 }, { "size", program.size, 4 } }, { program.integer });
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [ { "type": "Buf<*>", "variants": [
        { "items": { "data": "data", "size": "size", "element": "$1" } } ] } ] })");
    REQUIRE(rules.has_value());
    program.open({ .user = { *std::move(rules) } });
    CHECK(program.at(buffer, 0x10).text() == "{…}");
    CHECK(program.at(buffer, 0x10).explanation().contains("a member is not of the type that the rule needs"));
}

TEST_CASE("Formatter.elementsMayBeDescribedForTheNextPage", "[symbols]")
{
    // What a page may read is spent, and the next page may read on.
    auto program = Crate { LanguageOfCpp };
    auto const far = program.made.add(Tag::StructureType, { named("Far"), flag(At::Declaration) });
    auto const buffer = program.structure(
        "Buf<Far>", 8, { { "data", program.bytePointer, 0 }, { "size", program.size, 4 } }, { far });
    program.made.unit({ number(At::Language, LanguageOfCpp) });
    program.structure("Far", 4, { { "x", program.made.base("int", Encoding::Signed, 4), 0 } });
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [ { "type": "Buf<*>", "variants": [
        { "items": { "data": "data", "size": "size", "element": "$1" } } ] } ] })");
    REQUIRE(rules.has_value());
    program.open({ .user = { *std::move(rules) } }, Stopped::OtherUnits::Asked);
    auto& stopped = *program.stopped;
    auto context = *stopped.context;
    context.types = detail::Types { stopped.names, &*stopped.complete, 1 };
    auto const shared = std::make_shared<detail::ValueContext const>(std::move(context));
    program.put(0x10, { 0x80, 1 });
    auto const text = [&] {
        return detail::formatted(program.formats,
                                 std::make_shared<detail::DwarfValue>(
                                     shared, "value", stopped.type(buffer), detail::Place::at(0x10)))
            .text();
    };
    CHECK(text() == "{…}");
    // The same rules, asked with a page that has all it needs.
    CHECK(program.at(buffer, 0x10).text() == "size 1");
}

TEST_CASE("Formatter.aRustVectorInATypeOfAnotherUnit", "[symbols]")
{
    // A unit declares `Holder`, another one describes it with a `Vec<T>` in it, and a third one describes
    // `T`.
    for (auto const isAlike: { false, true })
    {
        CAPTURE(isAlike);
        auto crate = Crate {};
        auto const element = crate.structure("T", 4, { { "n", crate.integer, 0 } });
        auto const vector = crate.vectorOf("T", element);
        auto const numbers = crate.vectorOf("i32", crate.integer);
        auto const holder = crate.structure("Holder", 24, { { "v", vector, 0 }, { "w", numbers, 12 } });
        crate.made.unit({ number(At::Language, LanguageOfRust) });
        auto const integer = crate.made.base("i32", Encoding::Signed, 4);
        crate.structure("T", 4, { { isAlike ? "n" : "m", integer, 0 } });
        crate.made.unit({ number(At::Language, LanguageOfRust) });
        auto const declared = crate.made.add(Tag::StructureType, { named("Holder"), flag(At::Declaration) });
        crate.open({}, Stopped::OtherUnits::Asked);
        crate.put(0x80, { 7 });
        crate.put(0x10, { 1, 0x80, 1, 1, 0x80, 1 });
        auto const shownOf = [&](uint32_t type, std::string_view name) {
            return crate.at(type, 0x10).child(name).value.value();
        };
        CHECK(withChildren(shownOf(declared, "w")) == "size 1 [0]=7");
        CHECK(shownOf(declared, "v").text() == (isAlike ? "size 1" : "{…}"));
        // The unit that describes the elements itself knows what they are.
        CHECK(shownOf(holder, "v").text() == "size 1");
        CHECK(shownOf(declared, "v").text() == (isAlike ? "size 1" : "{…}"));
    }
}

TEST_CASE("Formatter.namesThroughRustRules", "[symbols]")
{
    auto crate = Crate {};
    auto const string = crate.string();
    auto const numbers = crate.vectorOf("i32", crate.integer);
    auto const maybeNumbers = crate.optional("Vec", numbers, 4);
    crate.open();
    crate.putText(0x80, "x");
    crate.put(0x90, { 7, 8, 9 });
    crate.put(0x10, { 3, 0x90, 3 });
    crate.put(0x20, { 1, 3, 0x90, 2 });
    crate.put(0x40, { 1, 0x80, 1 });
    auto const variables = std::map<std::string, Value, std::less<>> {
        { "v", crate.at(numbers, 0x10) },
        { "some", crate.at(maybeNumbers, 0x20) },
        { "text", crate.at(string, 0x40) },
    };
    auto const evaluated = [&](std::string_view expression) {
        auto const tree = detail::parseExpression(expression);
        REQUIRE(tree.has_value());
        auto const result =
            detail::evaluateExpression(*tree,
                                       [&](std::string_view name, NameWalk& /*walk*/) {
                                           return Lookup { .value = variables.find(name)->second };
                                       },
                                       { .language = SourceLanguage::Rust });
        return result.has_value() ? result->text() : describe(result.error(), expression);
    };
    CHECK(evaluated("v[2]") == "9");
    CHECK(evaluated("some.0[1]") == "8");
    // The members of the raw view are there, too.
    CHECK(evaluated("v.len") == "3");
    CHECK(evaluated("some.0.len") == "2");
    CHECK(evaluated("text == \"x\"") == "true");
    CHECK(evaluated("text == \"y\"") == "false");
}

TEST_CASE("Formatter.rustCellsAndCountedPointers", "[symbols]")
{
    auto crate = Crate {};
    auto const cell = crate.cell("Cell<i32>", crate.integer);
    auto const guarded = crate.cell("RefCell<i32>", crate.integer, 4);
    auto const counted = crate.counted("i32", crate.integer);
    auto const align = crate.structure("Align4<usize>", 4, { { "__0", crate.size, 0 } });
    auto const unsafe = crate.structure("UnsafeCell<Align4<usize>>", 4, { { "value", align, 0 } });
    auto const atomic = crate.structure("Atomic<usize>", 4, { { "v", unsafe, 0 } });
    auto const shared = crate.within({ "alloc", "sync" }, [&] {
        auto const inner =
            crate.structure("ArcInner<i32>",
                            12,
                            { { "strong", atomic, 0 }, { "weak", atomic, 4 }, { "data", crate.integer, 8 } });
        auto const nonNull =
            crate.structure("NonNull<T>", 4, { { "pointer", crate.pointer("*const T", inner), 0 } });
        return crate.structure("Arc<i32, alloc::alloc::Global>", 4, { { "ptr", nonNull, 0 } });
    });
    crate.open();
    crate.put(0x10, { 0, 6 });
    CHECK(crate.at(cell, 0x14).text() == "6");
    CHECK(crate.at(guarded, 0x10).text() == "6");
    for (auto const type: { counted, shared })
    {
        crate.put(0x10, { 0x80 });
        crate.put(0x80, { 1, 1, 5 });
        auto const value = crate.at(type, 0x10);
        CHECK(value.text() == "5");
        auto const content = value.child("*").value;
        REQUIRE(content.has_value());
        CHECK(content->text() == "5");
        // The value is destroyed with the last owner.
        crate.put(0x80, { 0, 1, 5 });
        CHECK(value.text() == Damaged);
        crate.put(0x10, { 0 });
        CHECK(value.text() == Damaged);
    }
}

TEST_CASE("Formatter.theTextOfARustVariantHasThoseOfItsFields", "[symbols]")
{
    auto crate = Crate {};
    auto const string = crate.string();
    auto const numbers = crate.vectorOf("i32", crate.integer);
    auto const maybeText = crate.optional("alloc::string::String", string, 4);
    auto const maybeNumbers = crate.optional("Vec", numbers, 4);
    auto const nested = crate.optional("Option", maybeText, 4);
    auto const listed = crate.vectorOf("core::option::Option<alloc::string::String>", maybeText);
    crate.open();
    crate.putText(0x80, "x");
    crate.put(0x10, { 1, 1, 1, 0x80, 1 });
    CHECK(crate.at(nested, 0x10).text() == "Some(Some(\"x\"))");
    CHECK(crate.at(maybeText, 0x14).text() == "Some(\"x\")");
    CHECK(withChildren(crate.at(maybeText, 0x14)) == "Some(\"x\") __0=\"x\"");
    crate.put(0x10, { 1, 0 });
    CHECK(crate.at(nested, 0x10).text() == "Some(None)");
    crate.put(0x10, { 1, 3, 0x80, 2 });
    CHECK(crate.at(maybeNumbers, 0x10).text() == "Some(size 2)");
    // What a rule says of a damaged one, too.
    crate.put(0x10, { 1, 1, 0x80, 2 });
    CHECK(crate.at(maybeNumbers, 0x10).text() == std::format("Some({})", Damaged));
    // Without rules it is as the language has it.
    auto const raw = crate.stopped->at(maybeText, 0x10);
    CHECK(raw->text() == "Some({…})");
    crate.put(0x40, { 1, 1, 0x80, 1, 0, 0, 0, 0 });
    crate.put(0x10, { 2, 0x40, 2 });
    CHECK(withChildren(crate.at(listed, 0x10)) == "size 2 [0]=Some(\"x\") [1]=None");
}

TEST_CASE("Formatter.theTextOfARustVariantOfLongTextsEnds", "[symbols]")
{
    auto crate = Crate {};
    auto const string = crate.string();
    auto fields = std::vector<Field> {};
    auto const names = std::array { "__0", "__1", "__2", "__3", "__4", "__5", "__6", "__7" };
    for (auto const index: std::views::iota(std::size_t { 0 }, names.size()))
        fields.push_back({ names.at(index), string, 12 * index });
    auto const variant = crate.structure("V", 96, fields);
    auto const type = crate.made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 96) });
    crate.made.begin(Tag::VariantPart, {});
    crate.made.begin(Tag::Variant, {});
    crate.made.member("V", variant, 0);
    crate.made.end();
    crate.made.end();
    crate.made.end();
    crate.open();
    auto const longText = std::string(150, 'x');
    crate.putText(0x200, longText);
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
        crate.put(0x10 + (12 * index), { 150, 0x200, 150 });
    CHECK(crate.at(type, 0x10).text() == std::format(R"(V("{0}", "{0}", …))", longText));
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
        crate.put(0x10 + (12 * index), { 150, 0x200, 1 });
    CHECK(crate.at(type, 0x10).text() == R"(V("x", "x", "x", "x", "x", "x", "x", "x"))");
}

TEST_CASE("Formatter.eachPartOfARuleHasFieldsOfVariantsOfItsOwn", "[symbols]")
{
    auto crate = Crate {};
    auto const maybe = crate.optional("i32", crate.integer, 4);
    auto fields = std::vector<Field> {};
    auto const names = std::array { "a", "b", "c", "d", "e", "f", "g", "h", "i" };
    for (auto const index: std::views::iota(std::size_t { 0 }, names.size()))
        fields.push_back({ names.at(index), maybe, 16 * index });
    auto const many = crate.structure("Many", 144, fields);
    auto const summed = crate.structure("Summed", 144, fields);
    // A variant whose fields have a rule: what the rule puts in is not one of the variant's eight fields.
    auto const wrapped = crate.structure("Wrapped", 16, { { "a", maybe, 0 } });
    auto const unnamed = std::array { "__0", "__1", "__2", "__3", "__4", "__5", "__6", "__7", "__8" };
    auto nine = std::vector<Field> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, unnamed.size()))
        nine.push_back({ unnamed.at(index), wrapped, 16 * index });
    auto const variant = crate.structure("V", 144, nine);
    auto const outer = crate.made.begin(Tag::StructureType, { named("Enum"), number(At::ByteSize, 144) });
    crate.made.begin(Tag::VariantPart, {});
    crate.made.begin(Tag::Variant, {});
    crate.made.member("V", variant, 0);
    crate.made.end();
    crate.made.end();
    crate.made.end();
    auto members = std::string {};
    auto summary = std::string {};
    for (auto const* const name: names)
    {
        members +=
            std::format(R"({}{{ "name": "{}", "path": "{}" }})", members.empty() ? "" : ", ", name, name);
        summary += std::format("{{{}}}", name);
    }
    auto rules = FormatterRules::read(std::format(R"({{ "version": 1, "rules": [
        {{ "type": "Many", "variants": [ {{ "fields": {{ "members": [{0}] }} }} ] }},
        {{ "type": "Wrapped", "variants": [ {{ "fields": {{ "members": [
            {{ "name": "a", "path": "a" }}] }} }} ] }},
        {{ "type": "Summed", "summary": "{1}", "variants": [ {{ "fields": {{ "members": [{0}] }} }} ] }} ] }})",
                                                  members,
                                                  summary));
    REQUIRE(rules.has_value());
    crate.open({ .user = { *std::move(rules) } });
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 9 }))
        crate.put(0x10 + (16 * index), { 1, index });
    CHECK(crate.at(many, 0x10).text()
          == "(Some(0), Some(1), Some(2), Some(3), Some(4), Some(5), Some(6), Some(7), Some(8))");
    CHECK(crate.at(outer, 0x10).text()
          == "V((Some(0)), (Some(1)), (Some(2)), (Some(3)), (Some(4)), (Some(5)), (Some(6)), (Some(7)), …)");
    CHECK(crate.at(summed, 0x10).text() == "Some(0)Some(1)Some(2)Some(3)Some(4)Some(5)Some(6)Some(7)Some(8)");
}

TEST_CASE("Formatter.aRustValueInACircleHasABoundedText", "[symbols]")
{
    auto crate = Crate {};
    // `struct Ring(Option<Rc<Ring>>)`, whose owner is itself: `Some(Some(Some(…)))`.
    auto const none = crate.structure("None", 4, {});
    auto const some = crate.made.begin(Tag::StructureType, { named("Some"), number(At::ByteSize, 4) });
    auto const field =
        crate.made.add(Tag::Member, { named("__0"), number(At::DataMemberLocation, 0), ofType(0) });
    auto const second =
        crate.made.add(Tag::Member, { named("__1"), number(At::DataMemberLocation, 0), ofType(0) });
    crate.made.end();
    auto const ring = crate.made.begin(Tag::StructureType, { named("Ring"), number(At::ByteSize, 4) });
    auto const part = crate.made.begin(Tag::VariantPart, { refers(At::Discr, 0) });
    crate.made.retarget(
        part,
        crate.made.add(Tag::Member,
                       { ofType(crate.size), number(At::DataMemberLocation, 0), flag(At::Artificial) }));
    crate.made.begin(Tag::Variant, { number(At::DiscrValue, 0) });
    crate.made.member("None", none, 0);
    crate.made.end();
    crate.made.begin(Tag::Variant, {});
    crate.made.member("Some", some, 0);
    crate.made.end();
    crate.made.end();
    crate.made.end();
    auto const owner = crate.counted("Ring", ring);
    crate.made.retarget(field, owner);
    crate.made.retarget(second, owner);
    crate.open();
    crate.put(0x80, { 1, 1, 0x80 });
    auto const text = crate.at(ring, 0x88).text();
    CHECK(text.starts_with("Some(Some(Some("));
    CHECK(text.contains("…"));
    // Two fields each: without a bound on all of them together there would be 2 to the power of the depth.
    CHECK(text.size() < 200);
    // Whoever owns the value has its text, which begins no bound of its own: 8 fields, and the whole.
    auto variants = std::size_t { 0 };
    for (auto at = text.find("Some("); at != std::string::npos; at = text.find("Some(", at + 1))
        ++variants;
    CHECK(variants <= 9);
}

TEST_CASE("Formatter.rustRulesNeedItsLibraryAndItsLanguage", "[symbols]")
{
    // A library whose string has other members.
    auto crate = Crate {};
    auto const other = crate.within({ "alloc", "string" }, [&] {
        return crate.structure("String", 12, { { "bytes", crate.buffer, 0 }, { "len", crate.size, 8 } });
    });
    crate.open();
    crate.put(0x10, { 1, 0x80, 1 });
    CHECK(withChildren(crate.at(other, 0x10)) == "{…} bytes={…} len=1");

    // The same names in C++.
    auto program = Crate { LanguageOfCpp };
    auto const string = program.string();
    auto const vector = program.vectorOf("i32", program.integer);
    auto const cell = program.cell("Cell<i32>", program.integer);
    program.open();
    program.put(0x10, { 1, 0x80, 1 });
    CHECK(program.at(string, 0x10).text() == "{…}");
    CHECK(program.at(vector, 0x10).text() == "{…}");
    CHECK(program.at(cell, 0x10).text() == "{…}");
}

TEST_CASE("Formatter.theTypeOfElementsOfAUsersRule", "[symbols]")
{
    auto crate = Crate { LanguageOfCpp };
    crate.structure("Pair<i32>", 8, { { "a", crate.integer, 0 }, { "b", crate.integer, 4 } });
    auto const buffer = crate.made.array(crate.byte, { 16 });
    auto const list = crate.structure(
        "List<i32>",
        12,
        { { "begin", crate.bytePointer, 0 }, { "end", crate.bytePointer, 4 }, { "room", crate.size, 8 } },
        { crate.integer });
    auto const small = crate.structure(
        "Small<i32>", 20, { { "bytes", buffer, 0 }, { "size", crate.size, 16 } }, { crate.integer });
    auto const none = crate.structure(
        "Small<()>", 20, { { "bytes", buffer, 0 }, { "size", crate.size, 16 } }, { crate.unit });
    auto rules = FormatterRules::read(R"({ "version": 1, "rules": [
        { "type": "List<*>", "variants": [
            { "when": "room != 0", "items": { "data": "begin", "end": "end", "element": "Pair<$1>" } },
            { "items": { "data": "begin", "end": "end", "element": "$1" } } ] },
        { "type": "Small<*>", "variants": [
            { "when": "size == 9", "items": { "data": "bytes", "size": 1, "capacity": "lost" } },
            { "items": { "data": "bytes", "size": "size", "element": "$1" } } ] } ] })");
    REQUIRE(rules.has_value());
    crate.open({ .user = { *std::move(rules) } });
    crate.put(0x80, { 1, 2, 3, 4 });
    crate.put(0x10, { 0x80, 0x90, 0 });
    CHECK(withChildren(crate.at(list, 0x10)) == "size 4 [0]=1 [1]=2 [2]=3 [3]=4");
    crate.put(0x10, { 0x80, 0x90, 1 });
    CHECK(withChildren(crate.at(list, 0x10)) == "size 2 [0]={…} [1]={…}");
    // No whole number of elements.
    crate.put(0x10, { 0x80, 0x8c, 1 });
    CHECK(crate.at(list, 0x10).text() == Damaged);

    crate.put(0x10, { 5, 6, 7, 8, 2 });
    CHECK(withChildren(crate.at(small, 0x10)) == "size 2 [0]=5 [1]=6");
    // There is no such capacity, so the next variant counts, whose array is too small.
    crate.put(0x20, { 9 });
    CHECK(crate.at(small, 0x10).text() == Damaged);
    // The buffer has room for four of them, and for any number that need none.
    crate.put(0x20, { 5 });
    CHECK(crate.at(small, 0x10).text() == Damaged);
    CHECK(crate.at(none, 0x10).text() == "size 5");

    // An optimised program may keep the buffer in locals or constants.
    auto const elementOf = isoline::dwarf::Constant { .bytes = { std::byte { 5 } }, .size = 16 };
    auto const one = isoline::dwarf::Constant { .bytes = { std::byte { 1 } }, .size = 4 };
    auto const place = detail::Place::of(
        { .pieces = { { .where = elementOf, .bitSize = 128 }, { .where = one, .bitSize = 32 } } });
    auto const elsewhere = detail::formatted(crate.formats, crate.stopped->value(small, place));
    CHECK(elsewhere.text() == "not available");
    CHECK(elsewhere.explanation().contains("the program does not keep all that it needs"));
}
