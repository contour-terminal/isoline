// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Formatter.hpp>

#include <core/Overloaded.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Links.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Rules.hpp>
#include <isoline/symbols/detail/TypedValue.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// How many values may stand for each other, as an optional for its value.
    constexpr auto MostStandIns = 32;

    /// How deeply the values in one text may be nested, and how many there may be.
    constexpr auto MostTextDepth = uint32_t { 8 };
    constexpr auto MostTextValues = uint32_t { 200 };

    /// How long the text of a summary, and one part of it, may get, in bytes.
    constexpr auto LongestSummaryText = std::size_t { 1000 };

    /// How many nodes are counted for a text, where the container does not say.
    constexpr auto MostCounted = uint32_t { 1000 };

    /// How many alternatives ChoiceKind::index may lead past.
    constexpr auto MostAlternatives = uint64_t { 256 };

    /// How many blocks SegmentsKind looks at, to see whether they are as long as the rule says.
    constexpr auto MostBlocksChecked = uint64_t { 64 };

    /// Why a part of a rule gives nothing.
    enum class Miss : uint8_t
    {
        Layout,       ///< The type has no such member: the rule was written for another one.
        NotAvailable, ///< Nobody can tell what is there.
        Damaged,      ///< What is there cannot be right.
    };

    template <typename T>
    using Found = std::expected<T, Miss>;

    class TextWriter;

    /// Whether what a value is shown as is the value, so that to change it changes the value.
    enum class StandInAccess : uint8_t
    {
        ReadOnly,
        ReadWrite,
    };

    /// A value that is shown instead of another.
    struct StandIn
    {
        TypedValuePtr value;  ///< It, never null.
        StandInAccess access; ///< Whether the other may be changed through it.
    };

    /// A page of children, and what of them must not be changed.
    struct ShapePage: TypedChildren
    {
        /// The addresses of the keys within the children that are a key and what it leads to; for no child
        /// or for each.
        std::vector<std::optional<uint64_t>> keys {};
    };

    /// What is in a value that holds another one and is not that: an optional one, a pointer that owns what
    /// it leads to.
    struct Held
    {
        TypedValuePtr
            pointer {}; ///< The pointer it is; null for none, and where it is not to be used as one.
        TypedValuePtr content {}; ///< What is in it or behind the pointer; null for nothing.
    };

    /// What a variant shows of a value.
    class IShape
    {
      public:
        IShape() = default;
        IShape(IShape const&) = delete;
        IShape& operator=(IShape const&) = delete;
        IShape(IShape&&) = delete;
        IShape& operator=(IShape&&) = delete;
        virtual ~IShape() = default;

        /// The text, if the rule has none.
        [[nodiscard]] virtual std::string text(TextWriter& writer) const = 0;

        /// Its children.
        [[nodiscard]] virtual ChildCount count() const { return 0; }

        /// How many children it has, for a text.
        [[nodiscard]] virtual std::string countText() const { return std::to_string(count().value_or(0)); }

        /// Some children.
        /// @param cursors What the pages before have left.
        [[nodiscard]] virtual ShapePage page(uint64_t /*first*/,
                                             uint32_t /*count*/,
                                             Cursors& /*cursors*/) const
        {
            return {};
        }

        /// Value::quoted(), for a string.
        /// @param longest How many characters at most.
        [[nodiscard]] virtual std::optional<QuotedString> quoted(uint32_t longest) const
        {
            static_cast<void>(longest);
            return std::nullopt;
        }

        /// Which child may have a name, if that can be told without a walk.
        /// @param name The name.
        /// @return Its index, to be compared; nothing where only the children tell.
        [[nodiscard]] virtual std::optional<uint64_t> indexOf(std::string_view name) const
        {
            static_cast<void>(name);
            return std::nullopt;
        }

        /// Whether a child may have a name that indexOf() knows nothing of. To look for one is a walk through
        /// thousands of them, so it is worth a word that there can be none. What has no children, as a
        /// string, has none of any name.
        /// @param name The name.
        [[nodiscard]] virtual bool mayHave(std::string_view name) const
        {
            static_cast<void>(name);
            return count() != ChildCount { 0 };
        }

        /// For a value that is not what it is shown as, but holds it.
        [[nodiscard]] virtual std::optional<Held> held() const { return std::nullopt; }

        /// What it is shown as, children included; nothing if that is itself.
        [[nodiscard]] virtual std::optional<StandIn> standIn() const { return std::nullopt; }
    };

    using ShapePtr = std::shared_ptr<IShape const>;

    /// What is shown of a value.
    struct View
    {
        ShapePtr shape {};                ///< Null where the value is shown as the language has it.
        std::string_view refusal {};      ///< Without a shape: the text instead of the language's; or empty.
        Summary const* summary = nullptr; ///< With a shape: the rule's text, if it has one.
        std::vector<std::string> arguments {};         ///< With a shape: what `$N` are.
        ChildAccess children = ChildAccess::ReadWrite; ///< With a shape: whether its children may be changed.

        /// Whether the value is not shown as the language has it.
        [[nodiscard]] bool isByRule() const { return shape != nullptr || !refusal.empty(); }
    };

    /// Follows paths and compares numbers for one value.
    class Evaluator
    {
      public:
        Evaluator(FormatContext& context,
                  ITypedValue& value,
                  std::vector<std::string> const& arguments) noexcept:
            _context { &context }, _value { &value }, _arguments { &arguments }
        {
        }

        /// The value a path leads to from another one.
        [[nodiscard]] static Found<TypedValuePtr> follow(TypedValuePtr value, Path const& path)
        {
            return follow(std::move(value), path.names, path.follow);
        }

        /// The value that members, one in the other, lead to.
        [[nodiscard]] static Found<TypedValuePtr> follow(TypedValuePtr value,
                                                         std::span<std::string const> names,
                                                         Follow end)
        {
            for (auto const& name: names)
            {
                auto next = value->member(name);
                if (next == nullptr && value->isPointer())
                {
                    auto const target = targetOf(*value);
                    if (!target.has_value())
                        return target;
                    next = (*target)->member(name);
                }
                if (next == nullptr)
                    return std::unexpected { Miss::Layout };
                value = std::move(next);
            }
            if (end == Follow::No)
                return value;
            return value->isPointer() ? targetOf(*value) : std::unexpected { Miss::Layout };
        }

        /// The value a path leads to.
        [[nodiscard]] Found<TypedValuePtr> at(Path const& path) const
        {
            if (path.names.empty())
                return follow(_value->named(_value->name()), path);
            // The paths of a rule have few beginnings, and to find a member goes through all of the type.
            auto const& name = path.names.front();
            auto known = std::ranges::find(_members, name, &std::pair<std::string, TypedValuePtr>::first);
            if (known == _members.end())
                known = _members.insert(_members.end(), { name, _value->member(name) });
            if (known->second == nullptr)
                return std::unexpected { Miss::Layout };
            return follow(known->second, std::span { path.names }.subspan(1), path.follow);
        }

        /// The address of what a path leads to.
        [[nodiscard]] Found<uint64_t> addressOf(Path const& path) const
        {
            return at(path).and_then([](TypedValuePtr const& found) -> Found<uint64_t> {
                auto const address = found->address();
                return address.has_value() ? Found<uint64_t> { *address }
                                           : std::unexpected { Miss::NotAvailable };
            });
        }

        /// A pointer, and where it led when it was read.
        struct Pointer
        {
            TypedValuePtr value;  ///< It, never null.
            uint64_t address = 0; ///< Where it led; the guest's other threads may change it since.
        };

        /// The pointer a path leads to. Who needs both the pointer and its address takes them from one
        /// answer: a second look at the path may fail where the first did not.
        [[nodiscard]] Found<Pointer> pointer(Path const& path) const
        {
            return at(path).and_then([](TypedValuePtr const& found) {
                return addressIn(*found).transform(
                    [&](uint64_t address) { return Pointer { .value = found, .address = address }; });
            });
        }

        /// Where a pointer leads.
        [[nodiscard]] Found<uint64_t> pointerAt(Path const& path) const
        {
            return pointer(path).transform([](Pointer const& found) { return found.address; });
        }

        /// Where a value leads that must be a pointer.
        [[nodiscard]] static Found<uint64_t> addressIn(ITypedValue& value)
        {
            if (!value.isPointer())
                return std::unexpected { Miss::Layout };
            auto const address = value.asUnsigned();
            return address.has_value() ? Found<uint64_t> { *address } : missing(value);
        }

        /// The number something is.
        [[nodiscard]] Found<RuleNumber> number(Operand const& operand) const
        {
            return std::visit(core::Overloaded {
                                  [](RuleNumber const& number) -> Found<RuleNumber> { return number; },
                                  [this](ArgumentRef const& argument) { return numberOf(argument); },
                                  [this](Path const& path) { return at(path).and_then(numberIn); },
                              },
                              operand);
        }

        /// How many of something there are.
        [[nodiscard]] Found<uint64_t> size(Operand const& operand) const
        {
            return number(operand).and_then([](RuleNumber const& number) -> Found<uint64_t> {
                return number.isNegative ? std::unexpected { Miss::Damaged }
                                         : Found<uint64_t> { number.bits };
            });
        }

        /// How many of something there are, if the rule can tell.
        [[nodiscard]] Found<std::optional<uint64_t>> size(std::optional<Operand> const& operand) const
        {
            if (!operand.has_value())
                return std::optional<uint64_t> {};
            return size(*operand).transform([](uint64_t count) { return std::optional { count }; });
        }

        /// Whether a condition holds.
        [[nodiscard]] Found<bool> holds(Condition const& condition) const
        {
            auto const compared = [&](auto const& compare) -> Found<bool> {
                auto const left = number(condition.left);
                if (!left.has_value())
                    return std::unexpected { left.error() };
                return number(condition.right).transform([&](RuleNumber const& right) {
                    return compare(*left, right);
                });
            };
            switch (condition.comparison)
            {
                case Comparison::Equal: return compared(std::equal_to {});
                case Comparison::NotEqual: return compared(std::not_equal_to {});
                case Comparison::LessOrEqual: return compared(std::less_equal {});
                case Comparison::Less: return compared(std::less {});
                case Comparison::GreaterOrEqual: return compared(std::greater_equal {});
                case Comparison::Greater: return compared(std::greater {});
                case Comparison::AnyBit:
                    return compared([](RuleNumber const& left, RuleNumber const& right) {
                        return (left.bits & right.bits) != 0;
                    });
                case Comparison::Is:
                    return at(std::get<Path>(condition.left)).transform([&](TypedValuePtr const& found) {
                        return condition.type->match(found->plainTypeName()).has_value();
                    });
                case Comparison::Exists:
                    return _context->exists(*_value, condition, nameWith(condition.typeName));
            }
            return false; // uncovered(exhaustive-switch)
        }

        /// Whether all conditions hold.
        [[nodiscard]] Found<bool> hold(std::span<Condition const> conditions) const
        {
            for (auto const& condition: conditions)
                if (auto const holds = this->holds(condition); holds != true)
                    return holds;
            return true;
        }

        /// Writes the arguments into a type's name.
        [[nodiscard]] std::string nameWith(std::string_view name) const
        {
            auto result = std::string {};
            while (true)
            {
                auto const at = name.find('$');
                result += name.substr(0, at);
                if (at == std::string_view::npos)
                    return result;
                auto const end = std::min(name.find_first_not_of("0123456789", at + 1), name.size());
                // The reader of the rules has checked that there is one.
                auto const index =
                    parseNumber(name.substr(at + 1, end - at - 1)).value_or(RuleNumber {}).bits;
                if (index >= 1 && index <= _arguments->size())
                    result += (*_arguments)[static_cast<std::size_t>(index - 1)];
                name.remove_prefix(end);
            }
        }

        /// The value itself.
        [[nodiscard]] ITypedValue& value() const noexcept { return *_value; }

        /// Why a value that is there does not tell what it is.
        [[nodiscard]] static std::unexpected<Miss> missing(ITypedValue& value)
        {
            auto const kept = value.probe();
            if (kept.has_value())
                return std::unexpected { Miss::Layout };
            return std::unexpected { isUnknown(kept.error()) ? Miss::NotAvailable : Miss::Damaged };
        }

      private:
        /// What a pointer leads to, if that can be read.
        [[nodiscard]] static Found<TypedValuePtr> targetOf(ITypedValue& pointer)
        {
            auto target = pointer.target();
            // Where it leads may be outside of the memory.
            if (target != nullptr)
                return target->probe().has_value() ? Found<TypedValuePtr> { std::move(target) }
                                                   : std::unexpected { Miss::Damaged };
            auto const address = pointer.asUnsigned();
            if (!address.has_value())
                return missing(pointer);
            // One to `void`, or to what nothing describes, may lead to anything.
            return std::unexpected { *address == 0 ? Miss::Damaged : Miss::Layout };
        }

        [[nodiscard]] static Found<RuleNumber> numberIn(TypedValuePtr const& value)
        {
            if (auto const number = value->asUnsigned())
                return RuleNumber { .bits = *number };
            if (auto const number = value->asSigned())
                return RuleNumber { .bits = static_cast<uint64_t>(*number), .isNegative = true };
            return missing(*value);
        }

        [[nodiscard]] Found<RuleNumber> numberOf(ArgumentRef const& argument) const
        {
            auto const number = parseNumber((*_arguments)[argument.index]);
            return number.has_value() ? Found<RuleNumber> { *number } : std::unexpected { Miss::Layout };
        }

        FormatContext* _context;
        ITypedValue* _value;
        std::vector<std::string> const* _arguments;
        /// The members looked for so far, by their names; null where there is none.
        mutable std::vector<std::pair<std::string, TypedValuePtr>> _members;
    };

    /// Finds what the rules show of a value now.
    [[nodiscard]] View viewOf(FormatContext& context, ITypedValue& value);

    /// Writes texts of values that have those of others in them, within bounds on all of them together.
    class TextWriter
    {
      public:
        explicit TextWriter(FormatContext& context):
            _context { &context },
            _parts { .textOf = [this](ITypedValue& part) { return within(part); }, .left = MostFieldsInText }
        {
        }
        TextWriter(TextWriter const&) = delete;
        TextWriter& operator=(TextWriter const&) = delete;
        TextWriter(TextWriter&&) = delete;
        TextWriter& operator=(TextWriter&&) = delete;
        ~TextWriter() = default;

        /// The text of a value: the whole, or a part that a rule puts in. Each has fields of variants of its
        /// own.
        [[nodiscard]] std::string of(ITypedValue& value)
        {
            auto const left = std::exchange(_parts.left, MostFieldsInText);
            auto result = within(value);
            _parts.left = left;
            return result;
        }

        /// The text of a value that is all there is of another one: a field of a variant, or what a value is
        /// shown as. Its fields of variants are among those of the other one.
        [[nodiscard]] std::string within(ITypedValue& value)
        {
            if (_depth == MostTextDepth || _values == MostTextValues)
                return std::string { OmittedText };
            ++_depth;
            ++_values;
            auto result = write(value);
            --_depth;
            return result;
        }

      private:
        /// The beginning of a long text.
        [[nodiscard]] static std::string cut(std::string const& text)
        {
            if (text.size() <= LongestSummaryText)
                return text;
            auto end = LongestSummaryText;
            // Not within a character.
            while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0U) == 0x80U)
                --end;
            return std::format("{}{}", std::string_view { text }.substr(0, end), OmittedText);
        }

        [[nodiscard]] std::string write(ITypedValue& value)
        {
            auto const view = viewOf(*_context, value);
            if (view.shape == nullptr)
                return view.refusal.empty() ? value.textWith(_parts) : std::string { view.refusal };
            if (view.summary == nullptr)
                return view.shape->text(*this);
            auto const evaluator = Evaluator { *_context, value, view.arguments };
            auto result = std::string {};
            // It may take a walk.
            auto count = std::optional<std::string> {};
            for (auto const& piece: view.summary->pieces)
            {
                auto const part = std::visit(
                    core::Overloaded {
                        [](std::string const& text) { return text; },
                        [&](SizeRef const& /*size*/) {
                            if (!count.has_value())
                                count = countText(*view.shape);
                            return *count;
                        },
                        [&](ArgumentRef const& argument) { return view.arguments[argument.index]; },
                        [&](Path const& path) {
                            auto const found = evaluator.at(path);
                            return found.has_value() ? of(**found)
                                                     : std::string { textOf(Missing::NotAvailable) };
                        },
                    },
                    piece);
                result += cut(part);
                if (result.size() > LongestSummaryText)
                {
                    // Once: the last part may have been cut itself.
                    if (!result.ends_with(OmittedText))
                        result += OmittedText;
                    break;
                }
            }
            return result;
        }

        /// How many children a value has that is shown so.
        [[nodiscard]] std::string countText(IShape const& shape) const;

        FormatContext* _context;
        PartTexts _parts; ///< The fields of variants, which rules may be for: how many more there may be.
        uint32_t _depth = 0;
        uint32_t _values = 0;
    };

    /// Which children a page has.
    struct PageRange
    {
        uint64_t first = 0;
        uint64_t last = 0; ///< Behind the last one.
        WalkEnd end = WalkEnd::Complete;
    };

    [[nodiscard]] PageRange rangeOf(uint64_t total, uint64_t first, uint32_t count) noexcept
    {
        auto const begin = std::min(first, total);
        auto const last = begin + std::min<uint64_t>({ count, PageSize, total - begin });
        return { .first = begin, .last = last, .end = last < total ? WalkEnd::PageFull : WalkEnd::Complete };
    }

    /// A word without children.
    class WordShape final: public IShape
    {
      public:
        /// @param word The word.
        /// @param pointer The pointer that is null; null for a value that is none.
        explicit WordShape(std::string word, TypedValuePtr pointer = nullptr) noexcept:
            _word { std::move(word) }, _pointer { std::move(pointer) }
        {
        }

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override { return _word; }
        [[nodiscard]] std::optional<Held> held() const override { return Held { .pointer = _pointer }; }

      private:
        std::string _word;
        TypedValuePtr _pointer;
    };

    /// Another value.
    class StandInShape final: public IShape
    {
      public:
        /// @param value The value.
        /// @param access Whether to change it changes what it stands for.
        /// @param held What a value holds that is not the other one; nothing for one that is.
        StandInShape(TypedValuePtr value, StandInAccess access, std::optional<Held> held = {}) noexcept:
            _standIn { .value = std::move(value), .access = access }, _held { std::move(held) }
        {
        }

        [[nodiscard]] std::string text(TextWriter& writer) const override
        {
            return writer.within(*_standIn.value);
        }
        // Its children are those of the value, which shownOf() goes on to.
        [[nodiscard]] std::optional<StandIn> standIn() const override { return _standIn; }
        [[nodiscard]] std::optional<Held> held() const override { return _held; }

      private:
        StandIn _standIn;
        std::optional<Held> _held;
    };

    /// Values that are known one by one.
    class FieldsShape final: public IShape
    {
      public:
        explicit FieldsShape(std::vector<TypedValuePtr> fields) noexcept: _fields { std::move(fields) } {}

        [[nodiscard]] std::string text(TextWriter& writer) const override
        {
            auto result = std::string { "(" };
            for (auto const& field: _fields)
            {
                if (result.size() > 1)
                    result += ", ";
                if (result.size() > LongestText)
                {
                    result += OmittedText;
                    break;
                }
                result += writer.of(*field);
            }
            return result + ")";
        }
        [[nodiscard]] ChildCount count() const override { return _fields.size(); }
        [[nodiscard]] ShapePage page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_fields.size(), first, count);
            auto const begin = _fields.begin();
            return { { .values = { begin + static_cast<std::ptrdiff_t>(range.first),
                                   begin + static_cast<std::ptrdiff_t>(range.last) },
                       .end = range.end } };
        }

      private:
        std::vector<TypedValuePtr> _fields;
    };

    [[nodiscard]] std::string sizeText(std::string_view count)
    {
        return std::format("size {}", count);
    }

    /// Where elements are, one behind the other.
    struct Row
    {
        TypedValuePtr data {};      ///< A pointer to the first, or their array.
        TypedValuePtr prototype {}; ///< One of their type; null where it is the type that `data` leads to.
        uint64_t bytes = 0;         ///< With a prototype: how large each is.

        /// The element of a number; null if there is none.
        [[nodiscard]] TypedValuePtr element(uint64_t index) const
        {
            if (prototype == nullptr)
                return data->element(index);
            auto const first = data->isPointer() ? data->asUnsigned() : data->address();
            if (first.value_or(0) == 0
                || (bytes != 0 && index > (std::numeric_limits<uint64_t>::max() - *first) / bytes))
                return nullptr;
            return prototype->at(*first + (index * bytes))->named(std::format("[{}]", index));
        }

        /// How many elements the array has room for that `data` is.
        [[nodiscard]] uint64_t bound() const
        {
            // Its own bound counts its own elements, not those of a prototype.
            if (prototype == nullptr)
                return data->childCount().value_or(0);
            return bytes == 0 ? std::numeric_limits<uint64_t>::max() : data->byteSize().value_or(0) / bytes;
        }

        /// Whether there may be elements, but nothing says how large they are, as where their type is just
        /// declared. That tells nothing about the memory.
        [[nodiscard]] bool isOfUnknownSize() const
        {
            if (element(0) != nullptr)
                return false;
            return data->isPointer() ? data->asUnsigned().value_or(0) != 0 : !data->byteSize().has_value();
        }
    };

    /// Elements in one row behind a pointer or in an array.
    class ItemsShape final: public IShape
    {
      public:
        ItemsShape(Row row, uint64_t size) noexcept: _row { std::move(row) }, _size { size } {}

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override
        {
            return sizeText(countText());
        }
        [[nodiscard]] ChildCount count() const override { return _size; }
        [[nodiscard]] std::optional<uint64_t> indexOf(std::string_view name) const override
        {
            return elementIndexIn(name);
        }
        [[nodiscard]] bool mayHave(std::string_view /*name*/) const override { return false; }
        [[nodiscard]] ShapePage page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_size, first, count);
            auto result = ShapePage { { .end = range.end } };
            for (auto const index: std::views::iota(range.first, range.last))
            {
                auto element = _row.element(index);
                // It was there for the rule, but the guest's other threads may have changed the pointer.
                if (element == nullptr)
                {
                    result.end = WalkEnd::OutsideMemory;
                    break;
                }
                result.values.push_back(std::move(element));
            }
            return result;
        }

      private:
        Row _row;
        uint64_t _size;
    };

    /// Elements in blocks.
    class SegmentsShape final: public IShape
    {
      public:
        /// Where the elements are.
        struct Layout
        {
            uint64_t start = 0;    ///< How many places come before the first element.
            uint64_t size = 0;     ///< How many elements there are.
            uint64_t perBlock = 1; ///< How many a block has.
        };

        SegmentsShape(TypedValuePtr blocks, Layout const& layout) noexcept:
            _blocks { std::move(blocks) }, _layout { layout }
        {
        }

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override
        {
            return sizeText(countText());
        }
        [[nodiscard]] ChildCount count() const override { return _layout.size; }
        [[nodiscard]] std::optional<uint64_t> indexOf(std::string_view name) const override
        {
            return elementIndexIn(name);
        }
        [[nodiscard]] bool mayHave(std::string_view /*name*/) const override { return false; }
        [[nodiscard]] ShapePage page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_layout.size, first, count);
            auto result = ShapePage { { .end = range.end } };
            for (auto const index: std::views::iota(range.first, range.last))
            {
                auto const place = _layout.start + index;
                auto const block = _blocks->element(place / _layout.perBlock);
                auto const element = block != nullptr ? block->element(place % _layout.perBlock) : nullptr;
                if (element == nullptr || !element->probe().has_value())
                {
                    result.end = WalkEnd::OutsideMemory;
                    break;
                }
                result.values.push_back(element->named(std::format("[{}]", index)));
            }
            return result;
        }

      private:
        TypedValuePtr _blocks;
        Layout _layout;
    };

    /// The elements of a list or a tree.
    class NodesShape final: public IShape
    {
      public:
        NodesShape(FormatContext& context,
                   NodeKind const& kind,
                   std::unique_ptr<INodes const> nodes,
                   TypedValuePtr node,
                   std::optional<uint64_t> size) noexcept:
            _context { &context },
            _kind { &kind },
            _nodes { std::move(nodes) },
            _node { std::move(node) },
            _size { size }
        {
        }

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override
        {
            return sizeText(countText());
        }
        [[nodiscard]] ChildCount count() const override { return _size; }
        [[nodiscard]] std::string countText() const override
        {
            if (_size.has_value())
                return std::to_string(*_size);
            auto cursors = Cursors {};
            auto const found = pageOf(*_nodes, std::nullopt, 0, MostCounted, cursors);
            return std::format("{}{}", found.nodes.size(), found.end == WalkEnd::Complete ? "" : " or more");
        }
        // add() calls each by its number or, where the nodes have one, by its key.
        [[nodiscard]] bool mayHave(std::string_view name) const override
        {
            return _kind->key.has_value() ? name.starts_with('[') : elementIndexIn(name).has_value();
        }
        [[nodiscard]] ShapePage page(uint64_t first, uint32_t count, Cursors& cursors) const override
        {
            auto const found = pageOf(*_nodes, _size, first, std::min(count, PageSize), cursors);
            auto result = ShapePage { { .end = found.end } };
            for (auto const& [number, address]: core::views::enumerate(found.nodes))
                add(result, address, first + static_cast<uint64_t>(number));
            return result;
        }

      private:
        /// Adds the element of a node to a page.
        void add(ShapePage& page, uint64_t address, uint64_t index) const
        {
            auto const node = _node->at(address);
            auto const element = Evaluator::follow(node, _kind->value).value_or(node);
            auto name = std::format("[{}]", index);
            auto& keyAddress = page.keys.emplace_back();
            if (_kind->key.has_value() && _kind->mapped.has_value())
            {
                auto const key = Evaluator::follow(element, *_kind->key);
                auto const mapped = Evaluator::follow(element, *_kind->mapped);
                if (key.has_value())
                    keyAddress = (*key)->address();
                // The text of a key with children need not tell which one it is: then both are children.
                if (key.has_value() && mapped.has_value() && isToldByText(**key))
                {
                    keyAddress.reset();
                    page.values.push_back(
                        (*mapped)->named(std::format("[{}]", TextWriter { *_context }.of(**key))));
                    return;
                }
            }
            page.values.push_back(element->named(std::move(name)));
        }

        /// Whether the text of a value says all of it.
        [[nodiscard]] bool isToldByText(ITypedValue& value) const;

        FormatContext* _context;
        NodeKind const* _kind;
        std::unique_ptr<INodes const> _nodes;
        TypedValuePtr _node; ///< Some node.
        std::optional<uint64_t> _size;
    };

    /// Makes shapes of what variants say.
    class ShapeMaker
    {
      public:
        ShapeMaker(FormatContext& context, Evaluator const& evaluator) noexcept:
            _context { &context }, _evaluator { &evaluator }
        {
        }

        [[nodiscard]] Found<ShapePtr> operator()(ItemsKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(ListKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(TreeKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(SegmentsKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(FieldsKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(ChoiceKind const& kind) const;
        [[nodiscard]] Found<ShapePtr> operator()(AdapterKind const& kind) const;

      private:
        /// How many elements `items` has.
        [[nodiscard]] Found<uint64_t> sizeOf(ItemsKind const& kind, Row const& row) const;

        /// Where the elements of `items` are.
        [[nodiscard]] Found<Row> rowOf(ItemsKind const& kind, TypedValuePtr data) const;

        /// The value behind as many `next` as the index says.
        [[nodiscard]] Found<TypedValuePtr> alternative(ChoiceKind const& kind, Path const& value) const;

        /// A pointer that each node has.
        [[nodiscard]] static Found<Link> linkOf(ITypedValue& node, Path const& path);
        [[nodiscard]] static Found<std::optional<Link>> linkOf(ITypedValue& node,
                                                               std::optional<Path> const& path);

        /// The shape of nodes, once their beginning is in order.
        [[nodiscard]] Found<ShapePtr> shapeOf(NodeKind const& kind,
                                              std::unique_ptr<INodes const> nodes,
                                              TypedValuePtr node) const;

        FormatContext* _context;
        Evaluator const* _evaluator;
    };

    /// The characters of a string.
    /// @param first The first of them.
    /// @param size How many there may be.
    /// @param kind How to read them.
    /// @param longest How many characters to give at most.
    [[nodiscard]] Found<QuotedString> stringIn(ITypedValue& data,
                                               uint64_t size,
                                               ItemsKind const& kind,
                                               uint32_t longest)
    {
        auto const& encoding = EncodingTable[static_cast<std::size_t>(*kind.text)];
        // A character takes at most 4 bytes in each encoding. One more unit tells whether there are more.
        auto const wanted = std::min<uint64_t>(size, ((longest * uint64_t { 4 }) / encoding.unitBytes) + 1);
        auto bytes = std::vector<std::byte> {};
        auto isAtEnd = wanted == size && kind.textEnd == TextEnd::Size;
        auto const first = wanted > 0 ? data.element(0) : nullptr;
        if (wanted > 0 && (first == nullptr || first->byteSize() != encoding.unitBytes))
            return std::unexpected { Miss::Layout };
        auto const address = first != nullptr ? first->address() : std::nullopt;
        for (auto const index: std::views::iota(uint64_t { 0 }, wanted))
        {
            // Without a search for the array's or the pointer's target each time, where there is an address.
            auto const unit = address.has_value() ? first->at(*address + (index * encoding.unitBytes))
                                                  : data.element(index);
            if (unit == nullptr)
                return std::unexpected { Miss::Damaged }; // uncovered(element-of-array)
            auto const number = unit->asUnsigned();
            auto const negative = number.has_value() ? std::nullopt : unit->asSigned();
            if (!number.has_value() && !negative.has_value())
                return Evaluator::missing(*unit);
            auto const bits = number.has_value() ? *number : static_cast<uint64_t>(*negative);
            if (bits == 0 && kind.textEnd == TextEnd::Zero)
            {
                isAtEnd = true;
                break;
            }
            for (auto const byte: std::views::iota(0U, encoding.unitBytes))
                bytes.push_back(static_cast<std::byte>(bits >> (8 * byte)));
        }
        // Without a zero it is no text.
        if (kind.textEnd == TextEnd::Zero && !isAtEnd && wanted == size)
            return std::unexpected { Miss::Layout };
        auto shown = stringText(bytes, encoding.unitBytes, longest);
        auto const isWhole =
            isAtEnd && stringText(bytes, encoding.unitBytes, longest + 1).characters <= longest;
        return QuotedString { .text = std::move(shown.text),
                              .extent = isWhole ? TextExtent::Whole : TextExtent::Cut };
    }

    /// A string, without children.
    class StringShape final: public IShape
    {
      public:
        /// @param data Where the characters are.
        /// @param size How many there may be.
        /// @param kind How to read them, a rule's own.
        /// @param shown What text() shows.
        StringShape(TypedValuePtr data, uint64_t size, ItemsKind const& kind, QuotedString shown) noexcept:
            _data { std::move(data) }, _size { size }, _kind { &kind }, _shown { std::move(shown) }
        {
        }

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override { return inQuotes(_shown); }
        [[nodiscard]] ChildCount count() const override { return 0; }
        [[nodiscard]] ShapePage page(uint64_t /*first*/,
                                     uint32_t /*count*/,
                                     Cursors& /*cursors*/) const override
        {
            return {};
        }
        [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) const override
        {
            auto found = stringIn(*_data, _size, *_kind, longest);
            return found.has_value() ? std::optional { *std::move(found) } : std::nullopt;
        }

      private:
        TypedValuePtr _data;
        uint64_t _size;
        ItemsKind const* _kind;
        QuotedString _shown;
    };

    Found<uint64_t> ShapeMaker::sizeOf(ItemsKind const& kind, Row const& row) const
    {
        auto& data = *row.data;
        if (!kind.end.has_value())
        {
            auto const size = _evaluator->size(kind.size);
            if (!size.has_value())
                return std::unexpected { size.error() };
            // One without elements is empty, whatever they would be.
            if (*size != uint64_t { 0 } && row.isOfUnknownSize())
                return std::unexpected { Miss::Layout };
            if (data.isPointer())
                return size->value_or(0);
            auto const bound = row.bound();
            // An array has no more than it holds.
            return size->value_or(bound) <= bound ? Found<uint64_t> { size->value_or(bound) }
                                                  : std::unexpected { Miss::Damaged };
        }
        auto const begin = Evaluator::addressIn(data);
        auto const end = _evaluator->pointerAt(*kind.end);
        if (!begin.has_value() || !end.has_value())
            return std::unexpected { begin.has_value() ? end.error() : begin.error() };
        if (*begin == *end)
            return 0;
        if (*begin < *end && row.isOfUnknownSize())
            return std::unexpected { Miss::Layout };
        auto const element = row.element(0);
        auto const bytes = element != nullptr ? element->byteSize().value_or(0) : 0;
        if (bytes == 0 || *end < *begin || (*end - *begin) % bytes != 0)
            return std::unexpected { Miss::Damaged };
        return (*end - *begin) / bytes;
    }

    Found<Row> ShapeMaker::rowOf(ItemsKind const& kind, TypedValuePtr data) const
    {
        if (kind.element.empty())
            return Row { .data = std::move(data) };
        auto prototype = _context->prototype(_evaluator->value(), _evaluator->nameWith(kind.element));
        auto const bytes = prototype != nullptr ? prototype->byteSize() : std::nullopt;
        if (!bytes.has_value())
            return std::unexpected { Miss::Layout };
        // An optimised program may keep an array elsewhere than in memory, and only there others lie in it.
        if (!data->isPointer() && !data->address().has_value())
            return std::unexpected { Miss::NotAvailable };
        return Row { .data = std::move(data), .prototype = std::move(prototype), .bytes = *bytes };
    }

    Found<ShapePtr> ShapeMaker::operator()(ItemsKind const& kind) const
    {
        auto const data = _evaluator->at(kind.data.has_value() ? *kind.data : *kind.array);
        if (!data.has_value())
            return std::unexpected { data.error() };
        auto const isArray = !(*data)->isPointer();
        // One without elements is told by its type's name alone.
        if (isArray && (*data)->element(0) == nullptr && !(*data)->plainTypeName().ends_with(']'))
            return std::unexpected { Miss::Layout };
        if (kind.array.has_value() && !isArray)
            return std::unexpected { Miss::Layout };
        // One that cannot be read has no children, but is not empty.
        if (isArray && !(*data)->probe().has_value())
            return Evaluator::missing(**data);
        auto const row = rowOf(kind, *data);
        if (!row.has_value())
            return std::unexpected { row.error() };
        auto const size = sizeOf(kind, *row);
        if (!size.has_value())
            return std::unexpected { size.error() };
        if (kind.capacity.has_value())
        {
            auto const capacity = _evaluator->size(*kind.capacity);
            if (!capacity.has_value())
                return std::unexpected { capacity.error() };
            if (*size > *capacity)
            {
                // Of elements without bytes there may be any number, and nothing is allocated for them.
                auto const first = row->element(0);
                if (first == nullptr || first->byteSize() != uint64_t { 0 })
                    return std::unexpected { Miss::Damaged };
            }
        }
        if (*size > 0)
        {
            if (!isArray && !(*data)->asUnsigned().has_value())
                return Evaluator::missing(**data);
            // Where the last one is in the memory, the others are.
            auto const last = row->element(*size - 1);
            if (last == nullptr)
                return std::unexpected { Miss::Damaged };
            if (auto const kept = last->probe(); !kept.has_value() && !isUnknown(kept.error()))
                return std::unexpected { Miss::Damaged };
        }
        if (kind.text.has_value())
            return stringIn(**data, *size, kind, LongestText).transform([&](QuotedString shown) -> ShapePtr {
                return std::make_shared<StringShape>(*data, *size, kind, std::move(shown));
            });
        return std::make_shared<ItemsShape>(*row, *size);
    }

    Found<Link> ShapeMaker::linkOf(ITypedValue& node, Path const& path)
    {
        // It must be a part of the node, not behind another pointer: then it is at the same place in each.
        auto pointer = node.named(node.name());
        for (auto const& name: path.names)
        {
            pointer = pointer->member(name);
            if (pointer == nullptr)
                return std::unexpected { Miss::Layout };
        }
        auto const begin = node.address();
        auto const address = pointer->address();
        if (path.follow == Follow::Yes || !pointer->isPointer() || !begin.has_value() || !address.has_value()
            || *address < *begin)
            return std::unexpected { Miss::Layout };
        return Link { pointer, *address - *begin };
    }

    Found<std::optional<Link>> ShapeMaker::linkOf(ITypedValue& node, std::optional<Path> const& path)
    {
        if (!path.has_value())
            return std::optional<Link> {};
        return linkOf(node, *path).transform([](Link const& link) { return std::optional { link }; });
    }

    Found<ShapePtr> ShapeMaker::shapeOf(NodeKind const& kind,
                                        std::unique_ptr<INodes const> nodes,
                                        TypedValuePtr node) const
    {
        auto const size = _evaluator->size(kind.size);
        if (!size.has_value())
            return std::unexpected { size.error() };
        auto const first = nodes->first();
        auto const isEmpty = !first.has_value() && first.error() == WalkEnd::Complete;
        if (!first.has_value() && !isEmpty)
            return std::unexpected { Miss::Damaged };
        if (size->has_value() && isEmpty != (*size == uint64_t { 0 }))
            return std::unexpected { Miss::Damaged };
        if (!isEmpty)
        {
            auto const element = Evaluator::follow(node->at(first->node()), kind.value);
            if (!element.has_value())
                return std::unexpected { element.error() };
            for (auto const* const part: { &kind.key, &kind.mapped })
                if (part->has_value())
                    if (auto const found = Evaluator::follow(*element, **part); !found.has_value())
                        return std::unexpected { found.error() };
            // So many nodes, each of its own, must fit in the memory.
            auto const bytes = std::max<uint64_t>(1, node->byteSize().value_or(1));
            auto const count = size->value_or(1);
            if (count > std::numeric_limits<uint64_t>::max() / bytes
                || !node->at((count - 1) * bytes)->probe().has_value())
                return std::unexpected { Miss::Damaged };
        }
        return std::make_shared<NodesShape>(*_context, kind, std::move(nodes), std::move(node), *size);
    }

    Found<ShapePtr> ShapeMaker::operator()(ListKind const& kind) const
    {
        auto const first = _evaluator->pointerAt(kind.first);
        if (!first.has_value())
            return std::unexpected { first.error() };
        auto ends = ListNodes::Ends { .first = *first };
        if (kind.end.has_value())
        {
            auto const end = _evaluator->addressOf(*kind.end);
            if (!end.has_value())
                return std::unexpected { end.error() };
            ends.end = *end;
        }
        auto node = _context->prototype(_evaluator->value(), _evaluator->nameWith(kind.node.type));
        if (node == nullptr)
            return std::unexpected { Miss::Layout };
        auto const next = linkOf(*node, kind.next);
        auto const previous = linkOf(*node, kind.previous);
        if (!next.has_value() || !previous.has_value())
            return std::unexpected { Miss::Layout };
        return shapeOf(kind.node, std::make_unique<ListNodes>(ends, *next, *previous), std::move(node));
    }

    Found<ShapePtr> ShapeMaker::operator()(TreeKind const& kind) const
    {
        auto const root = _evaluator->pointerAt(kind.root);
        if (!root.has_value())
            return std::unexpected { root.error() };
        auto header = std::optional<uint64_t> {};
        if (kind.header.has_value())
        {
            auto const address = _evaluator->addressOf(*kind.header);
            if (!address.has_value())
                return std::unexpected { address.error() };
            header = *address;
        }
        auto node = _context->prototype(_evaluator->value(), _evaluator->nameWith(kind.node.type));
        if (node == nullptr)
            return std::unexpected { Miss::Layout };
        auto const left = linkOf(*node, kind.left);
        auto const right = linkOf(*node, kind.right);
        auto const parent = linkOf(*node, kind.parent);
        if (!left.has_value() || !right.has_value() || !parent.has_value())
            return std::unexpected { Miss::Layout };
        return shapeOf(
            kind.node,
            std::make_unique<TreeNodes>(
                *root, header, TreeNodes::Links { .left = *left, .right = *right, .parent = *parent }),
            std::move(node));
    }

    Found<ShapePtr> ShapeMaker::operator()(SegmentsKind const& kind) const
    {
        auto const begin = _evaluator->pointer(kind.blocks);
        auto const start = _evaluator->size(kind.start);
        auto const size = _evaluator->size(kind.size);
        if (!begin.has_value())
            return std::unexpected { begin.error() };
        if (!start.has_value())
            return std::unexpected { start.error() };
        if (!size.has_value())
            return std::unexpected { size.error() };
        auto const& blocks = begin->value;
        auto layout = SegmentsShape::Layout { .start = *start, .size = *size };
        if (*size == 0)
            return std::make_shared<SegmentsShape>(blocks, layout);
        if (*size > std::numeric_limits<uint64_t>::max() - *start)
            return std::unexpected { Miss::Damaged };
        auto const pointer = blocks->element(0);
        if (pointer == nullptr || !pointer->probe().has_value())
            return std::unexpected { Miss::Damaged };
        if (!pointer->isPointer())
            return std::unexpected { Miss::Layout };
        if (Row { .data = pointer }.isOfUnknownSize())
            return std::unexpected { Miss::Layout };
        // The pointer may be null, and then its type does not tell; where it is read there must be blocks.
        auto const element = pointer->element(0);
        auto const bytes = element != nullptr ? element->byteSize().value_or(0) : 0;
        if (bytes == 0)
            return std::unexpected { Miss::Damaged };
        layout.perBlock = std::max(kind.blockLeast, kind.blockBytes / bytes);
        auto const used = ((*start + *size - 1) / layout.perBlock) + 1;
        if (kind.end.has_value())
        {
            auto const end = _evaluator->pointerAt(*kind.end);
            if (!end.has_value())
                return std::unexpected { end.error() };
            auto const pointerBytes = pointer->byteSize().value_or(1);
            if (*end < begin->address || used > (*end - begin->address) / pointerBytes)
                return std::unexpected { Miss::Damaged };
        }
        // Blocks closer to each other than one is long: the rule is for another version of the library.
        auto before = std::optional<uint64_t> {};
        for (auto const index: std::views::iota(uint64_t { 0 }, std::min(used, MostBlocksChecked)))
        {
            auto const block = blocks->element(index);
            auto const address = block != nullptr ? block->asUnsigned() : std::nullopt;
            if (!address.has_value() || *address == 0)
                return std::unexpected { Miss::Damaged };
            if (before.has_value()
                && std::max(*before, *address) - std::min(*before, *address) < layout.perBlock * bytes)
                return std::unexpected { Miss::Damaged };
            before = address;
        }
        return std::make_shared<SegmentsShape>(blocks, layout);
    }

    Found<ShapePtr> ShapeMaker::operator()(FieldsKind const& kind) const
    {
        auto fields = std::vector<TypedValuePtr> {};
        for (auto const& member: kind.members)
        {
            auto const found = _evaluator->at(member.path);
            if (!found.has_value())
                return std::unexpected { found.error() };
            fields.push_back((*found)->named(member.name));
        }
        if (kind.basesOf.has_value())
        {
            auto const holder = _evaluator->at(*kind.basesOf);
            if (!holder.has_value())
                return std::unexpected { holder.error() };
            for (auto const& base: (*holder)->bases())
            {
                // An element without anything in it is a base itself, to take no room.
                auto element = Evaluator::follow(base, kind.value);
                auto const own = element.has_value() ? std::vector<TypedValuePtr> {} : base->bases();
                if (!element.has_value())
                    element = own.empty() ? base : own.front();
                fields.push_back((*element)->named(std::format("[{}]", fields.size())));
            }
        }
        return std::make_shared<FieldsShape>(std::move(fields));
    }

    Found<TypedValuePtr> ShapeMaker::alternative(ChoiceKind const& kind, Path const& value) const
    {
        auto const index = _evaluator->size(*kind.index);
        if (!index.has_value())
            return std::unexpected { index.error() };
        auto current = _evaluator->at(kind.first);
        if (!current.has_value())
            return current;
        if (*index > MostAlternatives)
            return std::unexpected { Miss::Damaged };
        for ([[maybe_unused]] auto const step: std::views::iota(uint64_t { 0 }, *index))
        {
            current = Evaluator::follow(*current, kind.next);
            // There is one, but not so many: the index is wrong, not the rule.
            if (!current.has_value())
                return std::unexpected { step == 0 ? current.error() : Miss::Damaged };
        }
        auto found = Evaluator::follow(*current, value);
        if (!found.has_value() && *index > 0)
            return std::unexpected { Miss::Damaged };
        return found;
    }

    Found<ShapePtr> ShapeMaker::operator()(ChoiceKind const& kind) const
    {
        if (kind.value.has_value())
            return (kind.index.has_value() ? alternative(kind, *kind.value) : _evaluator->at(*kind.value))
                .transform([](TypedValuePtr const& found) -> ShapePtr {
                    return std::make_shared<StandInShape>(
                        found, StandInAccess::ReadWrite, Held { .content = found });
                });
        if (!kind.pointer.has_value())
            return std::make_shared<WordShape>(kind.text);
        auto const pointer = _evaluator->pointer(*kind.pointer);
        if (!pointer.has_value())
            return std::unexpected { pointer.error() };
        if (pointer->address == 0)
            return std::make_shared<WordShape>("null", pointer->value);
        // One to `void` or to a function has no target, but says where it leads.
        auto target = pointer->value->target();
        if (target == nullptr)
            return std::make_shared<StandInShape>(
                pointer->value, StandInAccess::ReadOnly, Held { .pointer = pointer->value });
        auto held = Held { .pointer = pointer->value, .content = target };
        return std::make_shared<StandInShape>(std::move(target), StandInAccess::ReadWrite, std::move(held));
    }

    Found<ShapePtr> ShapeMaker::operator()(AdapterKind const& kind) const
    {
        return _evaluator->at(kind.member).transform([](TypedValuePtr const& found) -> ShapePtr {
            // A pointer that is shown is no content: changing it would lead elsewhere.
            return std::make_shared<StandInShape>(
                found, found->isPointer() ? StandInAccess::ReadOnly : StandInAccess::ReadWrite);
        });
    }

    /// Whether the members a text names exist.
    [[nodiscard]] bool fits(Summary const* summary, Evaluator const& evaluator)
    {
        return summary == nullptr || std::ranges::all_of(summary->pieces, [&](auto const& piece) {
                   auto const* const path = std::get_if<Path>(&piece);
                   if (path == nullptr)
                       return true;
                   auto const found = evaluator.at(*path);
                   return found.has_value() || found.error() != Miss::Layout;
               });
    }

    /// Whether a variant shows the same of every value.
    [[nodiscard]] bool readsNothing(VariantRule const& variant)
    {
        auto const* const fields = std::get_if<FieldsKind>(&variant.kind);
        return variant.when.empty() && variant.valid.empty() && fields != nullptr && fields->members.empty()
               && !fields->basesOf.has_value();
    }

    View viewOf(FormatContext& context, ITypedValue& value)
    {
        if (value.isPointer())
            return {};
        auto choice = context.ruleFor(value.plainTypeName(), value.language());
        if (!choice.has_value())
            return {};
        auto* const match = &choice->match;
        // What cannot be read says why itself. A type without anything in it, such as `std::tuple<>`, needs
        // no reading: compilers give its variables no place.
        auto const& variants = match->rule->variants;
        if (!value.probe().has_value() && (variants.empty() || !readsNothing(variants.front())))
            return {};
        auto const evaluator = Evaluator { context, value, match->arguments };
        auto const maker = ShapeMaker { context, evaluator };
        auto const refused = [](Miss miss) {
            return View { .refusal =
                              miss == Miss::NotAvailable ? textOf(Missing::NotAvailable) : DamagedText };
        };
        for (auto const& variant: variants)
        {
            auto const when = evaluator.hold(variant.when);
            if (when == false || (!when.has_value() && when.error() == Miss::Layout))
                continue;
            if (!when.has_value())
                return refused(when.error());
            auto shape = std::visit(maker, variant.kind);
            auto const valid = evaluator.hold(variant.valid);
            auto const& text = variant.summary.has_value() ? variant.summary : match->rule->summary;
            auto const* const summary = text.has_value() ? &*text : nullptr;
            if ((!shape.has_value() && shape.error() == Miss::Layout)
                || (!valid.has_value() && valid.error() == Miss::Layout) || !fits(summary, evaluator))
                continue;
            if (!shape.has_value() || valid != true)
                return refused(!shape.has_value() ? shape.error() : valid.error_or(Miss::Damaged));
            return { .shape = *std::move(shape),
                     .summary = summary,
                     .arguments = std::move(match->arguments),
                     .children = variant.children };
        }
        return {};
    }

    /// Whether a value is shown by a rule, which hides what the language has.
    enum class ShownBy : uint8_t
    {
        Language,
        Rule,
    };

    /// Whose children are shown.
    struct Shown
    {
        TypedValuePtr value;                             ///< Never null.
        ShapePtr shape {};                               ///< Null where they are those that the language has.
        ChildAccess children = ChildAccess::ReadWrite;   ///< Whether they may be changed.
        StandInAccess access = StandInAccess::ReadWrite; ///< Whether changing `value` changes what is shown.
        std::optional<Held> held {};    ///< Of the value itself; nothing where it is no other than `value`.
        ShownBy by = ShownBy::Language; ///< What shows the value that was asked about.
    };

    /// Goes from values that stand for others to the last one.
    [[nodiscard]] Shown shownOf(FormatContext& context, TypedValuePtr const& value)
    {
        auto result = Shown { .value = value };
        for (auto const step: std::views::iota(0, MostStandIns))
        {
            auto const view = viewOf(context, *result.value);
            result.shape = view.shape;
            if (step == 0 && view.isByRule())
                result.by = ShownBy::Rule;
            if (view.children == ChildAccess::ReadOnly)
                result.children = ChildAccess::ReadOnly;
            // With a text of the rule's it says more than what it stands for: that it is an error, say.
            if (result.shape != nullptr && !result.held.has_value())
                result.held = view.summary != nullptr ? Held {} : result.shape->held();
            auto next = result.shape != nullptr ? result.shape->standIn() : std::nullopt;
            if (!next.has_value())
                return result;
            // A text of the rule's is not the text of the value that would be changed.
            if (view.summary != nullptr || next->access == StandInAccess::ReadOnly)
                result.access = StandInAccess::ReadOnly;
            result.value = std::move(next->value);
        }
        // They stand for each other in a circle.
        return { .value = value, .access = StandInAccess::ReadOnly, .by = ShownBy::Rule };
    }

    std::string TextWriter::countText(IShape const& shape) const
    {
        auto const standIn = shape.standIn();
        if (!standIn.has_value())
            return shape.countText();
        // Its children are those of the value that is shown in the end.
        auto const shown = shownOf(*_context, standIn->value);
        return shown.shape != nullptr ? shown.shape->countText()
                                      : std::to_string(shown.value->childCount().value_or(0));
    }

    bool NodesShape::isToldByText(ITypedValue& value) const
    {
        auto const shown = shownOf(*_context, value.named(value.name()));
        return shown.value->isPointer()
               || (shown.shape != nullptr ? shown.shape->count() : shown.value->childCount())
                      == uint64_t { 0 };
    }

    /// Tells a person why a value is shown the way it is.
    class Explainer
    {
      public:
        Explainer(FormatContext& context, ITypedValue& value) noexcept:
            _context { &context }, _value { &value }
        {
        }

        /// The rule for the value and what became of each variant, a line each.
        [[nodiscard]] std::string text()
        {
            auto const missing = _value->probe().error_or(Missing::NotAvailable);
            if (auto const why = explanationOf(missing); !why.empty())
                return std::string { why };
            if (_value->isPointer())
                return "a pointer is shown as such: no rule applies to it";
            auto const typeName = _value->plainTypeName();
            auto const choice = _context->ruleFor(typeName, _value->language());
            if (!choice.has_value())
                return std::format("there is no rule for the type `{}`", typeName);
            auto const& rule = *choice->match.rule;
            auto result =
                std::format("the type `{}` has a rule: line {} of {}", typeName, rule.line, choice->origin);
            if (!_value->probe().has_value())
                return std::format("{}\nthe value cannot be read", result);
            if (rule.variants.empty())
                return std::format("{}\nit has no variants, so that the value is shown as it is", result);
            auto const evaluator = Evaluator { *_context, *_value, choice->match.arguments };
            for (auto const& variant: rule.variants)
            {
                auto const verdict = verdictOn(evaluator, rule, variant);
                result += std::format("\nvariant in line {}: {}", variant.line, verdict.text);
                if (verdict.next == Next::Stop)
                    return result;
            }
            return std::format("{}\nno variant fits, so that the value is shown as it is", result);
        }

      private:
        /// Why a variant did not fit where nothing is wrong when it is asked: another thread of the guest
        /// wrote to the value in between.
        static constexpr auto ChangedText = "the value changed while it was looked at";

        /// Whether the variants behind one count.
        enum class Next : uint8_t
        {
            Stop,
            GoOn,
        };

        /// What became of a variant.
        struct Verdict
        {
            std::string text {};
            Next next = Next::GoOn;
        };

        [[nodiscard]] static std::string describe(Path const& path)
        {
            auto result = std::string { path.follow == Follow::Yes ? "*" : "" };
            for (auto const& name: path.names)
                result += std::format("{}{}", &name == path.names.data() ? "" : ".", name);
            return path.names.empty() ? result + "." : result;
        }

        /// The first thing on a path that leads nowhere; nothing if it leads to a value.
        /// @param at Gives the value that a path leads to.
        [[nodiscard]] static std::optional<std::string> faultOn(
            std::function<Found<TypedValuePtr>(Path const&)> const& at, Path const& path)
        {
            auto way = Path {};
            for (auto const& name: path.names)
            {
                auto const before = describe(way);
                way.names.push_back(name);
                auto const found = at(way);
                if (found.has_value())
                    continue;
                if (found.error() == Miss::Layout)
                    return way.names.size() == 1 ? std::format("there is no member `{}`", name)
                                                 : std::format("`{}` has no member `{}`", before, name);
                return std::format("`{}` leads to nothing that can be read", before);
            }
            if (path.follow == Follow::Yes && !at(path).has_value())
                return std::format("`{}` leads to nothing that can be read", describe(way));
            return std::nullopt;
        }

        [[nodiscard]] static std::optional<std::string> faultOn(Evaluator const& evaluator, Path const& path)
        {
            return faultOn([&](Path const& way) { return evaluator.at(way); }, path);
        }

        /// The first path within the nodes that leads nowhere.
        /// @param node The first node.
        /// @param links The pointers from node to node.
        [[nodiscard]] static std::optional<std::string> faultIn(TypedValuePtr const& node,
                                                                NodeKind const& kind,
                                                                std::span<Path const> links)
        {
            auto const from = [](TypedValuePtr const& value) {
                return [&value](Path const& path) {
                    return Evaluator::follow(value, path);
                };
            };
            for (auto const& link: links)
            {
                if (auto const fault = faultOn(from(node), link))
                    return std::format("in the nodes, `{}`: {}", node->plainTypeName(), *fault);
                if (auto const found = Evaluator::follow(node, link);
                    found.has_value() && !(*found)->isPointer())
                    return std::format(
                        "in the nodes, `{}`: `{}` is no pointer", node->plainTypeName(), describe(link));
            }
            if (auto const fault = faultOn(from(node), kind.value))
                return std::format("in the nodes, `{}`: {}", node->plainTypeName(), *fault);
            auto const element = Evaluator::follow(node, kind.value);
            for (auto const* const part: { &kind.key, &kind.mapped })
                if (part->has_value() && element.has_value())
                    if (auto const fault = faultOn(from(*element), **part))
                        return std::format("in the elements, `{}`: {}", (*element)->plainTypeName(), *fault);
            return std::nullopt;
        }

        /// faultIn() for a list or a tree; nothing for other kinds.
        [[nodiscard]] std::optional<std::string> faultInNodes(Evaluator const& evaluator,
                                                              KindRule const& kind)
        {
            auto links = std::vector<Path> {};
            auto const add = [&](std::optional<Path> const& path) {
                if (path.has_value())
                    links.push_back(*path);
            };
            auto const* const list = std::get_if<ListKind>(&kind);
            auto const* const tree = std::get_if<TreeKind>(&kind);
            if (list == nullptr && tree == nullptr)
                return std::nullopt;
            if (list != nullptr)
            {
                links.push_back(list->next);
                add(list->previous);
            }
            else
            {
                links.insert(links.end(), { tree->left, tree->right });
                add(tree->parent);
            }
            auto const& node = list != nullptr ? list->node : tree->node;
            auto const first = evaluator.pointerAt(list != nullptr ? list->first : tree->root);
            auto const prototype = _context->prototype(*_value, evaluator.nameWith(node.type));
            if (prototype == nullptr)
                return std::format("there is no type `{}`, or it cannot be told which of several is meant",
                                   evaluator.nameWith(node.type));
            return faultIn(prototype->at(first.value_or(0)), node, links);
        }

        /// What a rule needs of types that it names, and that is not there; nothing if it names none.
        [[nodiscard]] std::optional<std::string> faultInTypes(Evaluator const& evaluator,
                                                              KindRule const& kind)
        {
            auto const* const items = std::get_if<ItemsKind>(&kind);
            if (items == nullptr || items->element.empty())
                return faultInNodes(evaluator, kind);
            auto const name = evaluator.nameWith(items->element);
            auto const element = _context->prototype(*_value, name);
            if (element != nullptr && element->byteSize().has_value())
                return std::nullopt;
            return std::format("there is no type `{}`, or it cannot be told which of several is meant", name);
        }

        [[nodiscard]] static std::optional<std::string> faultOn(Evaluator const& evaluator,
                                                                Operand const& operand)
        {
            auto const* const path = std::get_if<Path>(&operand);
            if (path != nullptr)
                if (auto fault = faultOn(evaluator, *path))
                    return fault;
            if (evaluator.number(operand).has_value())
                return std::nullopt;
            return path != nullptr ? std::format("`{}` is no number that can be read", describe(*path))
                                   : std::string { "the argument of the type is no number" };
        }

        /// Why conditions do not hold; nothing if they do.
        [[nodiscard]] static std::optional<std::string> faultOn(Evaluator const& evaluator,
                                                                std::span<Condition const> conditions)
        {
            for (auto const& condition: conditions)
            {
                auto const holds = evaluator.holds(condition);
                if (holds == true)
                    continue;
                if (holds == false)
                    return std::format("`{}` does not hold", condition.text);
                auto fault = faultOn(evaluator, condition.left);
                if (!fault.has_value())
                    fault = faultOn(evaluator, condition.right);
                return std::format(
                    "`{}` cannot be told: {}", condition.text, fault.value_or("a part of it cannot be read"));
            }
            return std::nullopt;
        }

        /// The paths of a kind that begin at the value.
        [[nodiscard]] static std::vector<Path> pathsOf(KindRule const& kind)
        {
            auto result = std::vector<Path> {};
            auto const add = core::Overloaded {
                [&](Path const& path) { result.push_back(path); },
                [&](std::optional<Path> const& path) {
                    if (path.has_value())
                        result.push_back(*path);
                },
                [&](std::optional<Operand> const& operand) {
                    if (operand.has_value())
                        if (auto const* const path = std::get_if<Path>(&*operand))
                            result.push_back(*path);
                },
            };
            std::visit(core::Overloaded {
                           [&](ItemsKind const& items) {
                               add(items.data);
                               add(items.array);
                               add(items.size);
                               add(items.capacity);
                               add(items.end);
                           },
                           [&](ListKind const& list) {
                               add(list.first);
                               add(list.end);
                               add(list.node.size);
                           },
                           [&](TreeKind const& tree) {
                               add(tree.root);
                               add(tree.header);
                               add(tree.node.size);
                           },
                           [&](SegmentsKind const& segments) {
                               add(segments.blocks);
                               add(segments.end);
                               add(std::optional { segments.start });
                               add(std::optional { segments.size });
                           },
                           [&](FieldsKind const& fields) {
                               for (auto const& member: fields.members)
                                   add(member.path);
                               add(fields.basesOf);
                           },
                           [&](ChoiceKind const& choice) {
                               if (choice.index.has_value())
                               {
                                   add(choice.index);
                                   add(choice.first);
                               }
                               else
                                   add(choice.value);
                               add(choice.pointer);
                           },
                           [&](AdapterKind const& adapter) { add(adapter.member); },
                       },
                       kind);
            return result;
        }

        [[nodiscard]] Verdict verdictOn(Evaluator const& evaluator,
                                        Rule const& rule,
                                        VariantRule const& variant)
        {
            auto const when = evaluator.hold(variant.when);
            if (when != true)
                return { .text = faultOn(evaluator, variant.when).value_or(ChangedText),
                         .next = when.has_value() || when.error() == Miss::Layout ? Next::GoOn : Next::Stop };
            for (auto const& path: pathsOf(variant.kind))
                if (auto fault = faultOn(evaluator, path))
                    return { .text = *std::move(fault),
                             .next = evaluator.at(path).error_or(Miss::Damaged) == Miss::Layout
                                         ? Next::GoOn
                                         : Next::Stop };
            auto const& summary = variant.summary.has_value() ? variant.summary : rule.summary;
            if (summary.has_value())
                for (auto const& piece: summary->pieces)
                    if (auto const* const path = std::get_if<Path>(&piece); path != nullptr)
                        if (evaluator.at(*path).error_or(Miss::Damaged) == Miss::Layout)
                            return { .text = std::format("the summary: {}",
                                                         faultOn(evaluator, *path).value_or(ChangedText)) };
            auto const shape = std::visit(ShapeMaker { *_context, evaluator }, variant.kind);
            if (!shape.has_value() && shape.error() == Miss::Layout)
                return { .text = faultInTypes(evaluator, variant.kind)
                                     .value_or("a member is not of the type that the rule needs") };
            auto const valid = evaluator.hold(variant.valid);
            if (valid != true)
                return { .text = faultOn(evaluator, variant.valid).value_or(ChangedText),
                         .next =
                             valid.has_value() || valid.error() != Miss::Layout ? Next::Stop : Next::GoOn };
            if (!shape.has_value())
                return { .text = shape.error() == Miss::NotAvailable
                                     ? "it fits, but the program does not keep all that it needs"
                                     : "it fits, but the sizes and pointers that are there cannot be right",
                         .next = Next::Stop };
            return { .text = "it fits and is shown", .next = Next::Stop };
        }

        FormatContext* _context;
        ITypedValue* _value;
    };

    /// What of a value may be changed.
    struct WriteGuard
    {
        ChildAccess access = ChildAccess::ReadWrite; ///< Of the value and of what is in it.
        std::optional<uint64_t> key {};              ///< Where a child is that must not be changed.
    };

    /// A value as the rules show it.
    class FormattedValue final: public IValue
    {
      public:
        /// Whether the rule for the value itself counts.
        enum class Form : uint8_t
        {
            Raw,
            Formatted,
        };

        FormattedValue(std::shared_ptr<FormatContext> context,
                       TypedValuePtr value,
                       Form form,
                       WriteGuard const& guard = {}) noexcept:
            _context { std::move(context) }, _value { std::move(value) }, _form { form }, _guard { guard }
        {
        }

        [[nodiscard]] std::string name() const override { return _value->name(); }
        [[nodiscard]] std::string typeName() const override { return _value->typeName(); }
        [[nodiscard]] std::string text() override
        {
            return _form == Form::Raw ? _value->text() : TextWriter { *_context }.of(*_value);
        }
        [[nodiscard]] ChildCount childCount() override
        {
            auto const shown = this->shown();
            return shown.shape != nullptr ? shown.shape->count() : shown.value->childCount();
        }
        [[nodiscard]] Children children(uint64_t first, uint32_t count) override
        {
            _value->beginPage();
            return childrenOf(shown(), first, count);
        }
        [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override
        {
            auto const refusal = [](std::string detail) {
                return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable,
                                                       .detail = std::move(detail) } };
            };
            if (_guard.access == ChildAccess::ReadOnly)
                return refusal("to change it would leave its container out of order");
            auto const shown = this->shown();
            if (shown.access == StandInAccess::ReadOnly)
                return refusal("its text is not that of one value");
            return shown.value->write(text);
        }
        [[nodiscard]] std::optional<Value> raw() override
        {
            if (_form == Form::Raw)
                return std::nullopt;
            return viewOf(*_context, *_value).isByRule() ? std::optional { unformatted() } : std::nullopt;
        }
        [[nodiscard]] std::optional<AnyNumber> number() override
        {
            auto const shown = this->shown();
            if (shown.held.has_value())
                return shown.held->pointer != nullptr ? shown.held->pointer->number() : std::nullopt;
            return shown.shape == nullptr ? shown.value->number() : std::nullopt;
        }
        [[nodiscard]] NumberRole numberRole() override
        {
            auto const shown = this->shown();
            if (shown.held.has_value())
                return shown.held->pointer != nullptr ? NumberRole::Held : NumberRole::Plain;
            return shown.shape == nullptr ? shown.value->numberRole() : NumberRole::Plain;
        }
        [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) override
        {
            auto const shown = this->shown();
            // Nothing is in it, or a text of the rule's says more than the string.
            if (shown.held.has_value() && shown.held->content == nullptr)
                return std::nullopt;
            return shown.shape != nullptr ? shown.shape->quoted(longest) : shown.value->quoted(longest);
        }
        [[nodiscard]] Lookup child(std::string_view name, NameWalk& walk) override
        {
            auto const shown = this->shown();
            auto found = Lookup {};
            if (shown.held.has_value() && name == "*")
            {
                if (shown.held->content != nullptr)
                    found.value = guarded(shown.held->content->named("*"), {}, accessOf(shown));
                else if (shown.held->pointer != nullptr)
                    found.detail = shown.held->pointer->child("*", walk).detail;
                return found;
            }
            if (shown.shape == nullptr)
            {
                if (auto direct = shown.value->childNamed(name))
                    return { .value = guarded(std::move(direct), {}, accessOf(shown)) };
                // The children have the same names here, but it knows whether there can be one, and whether
                // it has seen all.
                found = shown.value->child(name, walk);
                if (found.value.has_value())
                    found = IValue::child(name, walk);
            }
            else if (auto const index = shown.shape->indexOf(name))
            {
                // The child itself says its name: a container may have changed, or its element be another's.
                _value->beginPage();
                auto page = childrenOf(shown, *index, 1);
                if (!page.values.empty() && page.values.front().name() == name)
                    return { .value = std::move(page.values.front()) };
            }
            else if (shown.shape->mayHave(name))
                found = IValue::child(name, walk);
            // What the rule hides has names of its own.
            if (!found.value.has_value())
                if (shown.by == ShownBy::Rule)
                    if (auto inside = unformatted().child(name, walk); inside.value.has_value())
                        return inside;
            return found;
        }
        [[nodiscard]] std::optional<Value> elementAt(int64_t index) override
        {
            auto const shown = this->shown();
            auto found = TypedValuePtr {};
            if (shown.held.has_value())
                found = shown.held->pointer != nullptr ? shown.held->pointer->signedElement(index) : nullptr;
            else if (shown.shape == nullptr)
                found = shown.value->signedElement(index);
            if (found == nullptr)
                return std::nullopt;
            return guarded(std::move(found), {}, accessOf(shown));
        }
        [[nodiscard]] std::optional<uint64_t> address() override { return _value->address(); }
        [[nodiscard]] std::optional<ValuePlace> place() override { return shown().value->place(); }
        [[nodiscard]] std::string explanation() override
        {
            return _form == Form::Raw ? std::string { "this is the value as the language has it" }
                                      : Explainer { *_context, *_value }.text();
        }

      private:
        [[nodiscard]] Shown shown() const
        {
            return _form == Form::Raw ? Shown { .value = _value } : shownOf(*_context, _value);
        }

        /// The value as the language has it.
        [[nodiscard]] Value unformatted() const
        {
            return Value { std::make_shared<FormattedValue>(_context, _value, Form::Raw, _guard) };
        }

        /// children() of what shown() gave: to find that out takes longer than to read a child.
        [[nodiscard]] Children childrenOf(Shown const& shown, uint64_t first, uint32_t count)
        {
            auto page = shown.shape != nullptr ? shown.shape->page(first, count, _cursors)
                                               : ShapePage { shown.value->typedChildren(first, count) };
            auto const access = accessOf(shown);
            auto result = Children { .end = page.end };
            result.values.reserve(page.values.size());
            for (auto const& [index, child]: core::views::enumerate(page.values))
            {
                auto const place = static_cast<std::size_t>(index);
                result.values.push_back(
                    guarded(child, place < page.keys.size() ? page.keys[place] : std::nullopt, access));
            }
            return result;
        }

        /// Whether the children may be changed.
        [[nodiscard]] ChildAccess accessOf(Shown const& shown) const
        {
            // What a pointer leads to is no part of the value.
            return shown.children == ChildAccess::ReadOnly
                           || (_guard.access == ChildAccess::ReadOnly && !shown.value->isPointer())
                       ? ChildAccess::ReadOnly
                       : ChildAccess::ReadWrite;
        }

        /// A child, with what of it may be changed.
        /// @param key Where the key is in a child that is a key and what it leads to.
        [[nodiscard]] Value guarded(TypedValuePtr child,
                                    std::optional<uint64_t> key,
                                    ChildAccess access) const
        {
            auto const isKey = _guard.key.has_value() && child->address() == _guard.key;
            return Value { std::make_shared<FormattedValue>(
                _context,
                std::move(child),
                Form::Formatted,
                WriteGuard { .access = isKey ? ChildAccess::ReadOnly : access, .key = key }) };
        }

        std::shared_ptr<FormatContext> _context;
        TypedValuePtr _value;
        Form _form;
        WriteGuard _guard;
        Cursors _cursors;
    };

} // namespace

std::optional<FormatContext::Choice> FormatContext::ruleFor(std::string_view typeName,
                                                            SourceLanguage language) const
{
    auto const findIn = [&](std::vector<FormatterRules> const& files,
                            std::string_view owner) -> std::optional<Choice> {
        for (auto const index: std::views::iota(std::size_t { 0 }, files.size()) | std::views::reverse)
            if (auto match = files[index]._rules->find(typeName, language))
                return Choice { .match = *std::move(match),
                                .origin = std::format("file {} of the {}", index + 1, owner) };
        return std::nullopt;
    };
    if (auto choice = findIn(_formatters.user, "user"))
        return choice;
    if (auto choice = findIn(_formatters.embedder, "embedder"))
        return choice;
    if (_formatters.builtIn == BuiltInRules::Ignored)
        return std::nullopt;
    return FormatterRules::builtIn()._rules->find(typeName, language).transform([](RuleSet::Match&& match) {
        return Choice { .match = std::move(match), .origin = "the built-in rules" };
    });
}

bool FormatContext::exists(ITypedValue& holder, Condition const& condition, std::string const& pattern)
{
    auto const type = holder.typeKey();
    if (!type.has_value())
        return false;
    auto const key = std::pair { *type, &condition };
    if (auto const known = _exists.find(key); known != _exists.end())
        return known->second;
    auto const wanted = TypePattern::parse(pattern);
    auto const isThere =
        wanted.has_value()
        && std::ranges::any_of(holder.instancesOf(wanted->key()),
                               [&](std::string const& name) { return wanted->match(name).has_value(); });
    if (_exists.size() == MostPrototypes)
        _exists.clear();
    _exists.emplace(key, isThere);
    return isThere;
}

TypedValuePtr FormatContext::prototype(ITypedValue& holder, std::string const& name)
{
    auto const type = holder.typeKey();
    if (!type.has_value())
        return nullptr;
    auto key = std::pair { *type, name };
    if (auto const known = _prototypes.find(key); known != _prototypes.end())
        return known->second;
    auto found = holder.objectAt(name, 0);
    // The next page may read on to find what describes it.
    if (found == nullptr || !found->byteSize().has_value())
        return found;
    if (_prototypes.size() == MostPrototypes)
        _prototypes.clear();
    return _prototypes.emplace(std::move(key), std::move(found)).first->second;
}

Value formatted(std::shared_ptr<FormatContext> context, TypedValuePtr value)
{
    return Value { std::make_shared<FormattedValue>(
        std::move(context), std::move(value), FormattedValue::Form::Formatted) };
}

} // namespace isoline::symbols::detail
