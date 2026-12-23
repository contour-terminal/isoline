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

    /// How many nodes are counted for a text, where the container does not say.
    constexpr auto MostCounted = uint32_t { 1000 };

    /// How many alternatives ChoiceKind::index may lead past.
    constexpr auto MostAlternatives = uint64_t { 256 };

    /// How many blocks SegmentsKind looks at, to see whether they are as long as the rule says.
    constexpr auto MostBlocksChecked = uint64_t { 64 };

    /// The text of a structure that has no better one.
    constexpr auto OpaqueText = std::string_view { "{\u2026}" };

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
        [[nodiscard]] virtual ChildCount count() const = 0;

        /// How many children it has, for a text.
        [[nodiscard]] virtual std::string countText() const { return std::to_string(count().value_or(0)); }

        /// Some children.
        /// @param cursors What the pages before have left.
        [[nodiscard]] virtual TypedChildren page(uint64_t first, uint32_t count, Cursors& cursors) const = 0;

        /// What it is shown as, children included; null if that is itself.
        [[nodiscard]] virtual TypedValuePtr standIn() const { return nullptr; }
    };

    using ShapePtr = std::shared_ptr<IShape const>;

    /// What is shown of a value.
    struct View
    {
        ShapePtr shape {};                ///< Null where the value is shown as the language has it.
        std::string_view refusal {};      ///< Without a shape: the text instead of the language's; or empty.
        Summary const* summary = nullptr; ///< With a shape: the rule's text, if it has one.
        std::vector<std::string> arguments {}; ///< With a shape: what `$N` are.
    };

    /// Follows paths and compares numbers for one value.
    class Evaluator
    {
      public:
        Evaluator(ITypedValue& value, std::vector<std::string> const& arguments) noexcept:
            _value { &value }, _arguments { &arguments }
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
            auto known =
                std::ranges::find(_members, name, &std::pair<std::string_view, TypedValuePtr>::first);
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

        /// Where a pointer leads.
        [[nodiscard]] Found<uint64_t> pointerAt(Path const& path) const
        {
            return at(path).and_then([](TypedValuePtr const& found) -> Found<uint64_t> {
                if (!found->isPointer())
                    return std::unexpected { Miss::Layout };
                auto const address = found->asUnsigned();
                return address.has_value() ? Found<uint64_t> { *address } : missing(*found);
            });
        }

        /// The number something is.
        [[nodiscard]] Found<Number> number(Operand const& operand) const
        {
            return std::visit(core::Overloaded {
                                  [](Number const& number) -> Found<Number> { return number; },
                                  [this](ArgumentRef const& argument) { return numberOf(argument); },
                                  [this](Path const& path) { return at(path).and_then(numberIn); },
                              },
                              operand);
        }

        /// How many of something there are.
        [[nodiscard]] Found<uint64_t> size(Operand const& operand) const
        {
            return number(operand).and_then([](Number const& number) -> Found<uint64_t> {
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
                auto const index = parseNumber(name.substr(at + 1, end - at - 1)).value_or(Number {}).bits;
                if (index >= 1 && index <= _arguments->size())
                    result += (*_arguments)[static_cast<std::size_t>(index - 1)];
                name.remove_prefix(end);
            }
        }

        /// The value itself.
        [[nodiscard]] ITypedValue& value() const noexcept { return *_value; }

      private:
        /// Why a value that is there does not tell what it is.
        [[nodiscard]] static std::unexpected<Miss> missing(ITypedValue& value)
        {
            auto const kept = value.probe();
            if (kept.has_value())
                return std::unexpected { Miss::Layout };
            return std::unexpected { kept.error() == Missing::NotAvailable ? Miss::NotAvailable
                                                                           : Miss::Damaged };
        }

        /// What a pointer leads to, if that can be read.
        [[nodiscard]] static Found<TypedValuePtr> targetOf(ITypedValue& pointer)
        {
            if (!pointer.asUnsigned().has_value())
                return missing(pointer);
            auto target = pointer.target();
            // One that is null, or leads outside of the memory.
            if (target == nullptr || !target->probe().has_value())
                return std::unexpected { Miss::Damaged };
            return target;
        }

        [[nodiscard]] static Found<Number> numberIn(TypedValuePtr const& value)
        {
            if (auto const number = value->asUnsigned())
                return Number { .bits = *number };
            if (auto const number = value->asSigned())
                return Number { .bits = static_cast<uint64_t>(*number), .isNegative = true };
            return missing(*value);
        }

        [[nodiscard]] Found<Number> numberOf(ArgumentRef const& argument) const
        {
            auto const number = parseNumber((*_arguments)[argument.index]);
            return number.has_value() ? Found<Number> { *number } : std::unexpected { Miss::Layout };
        }

        [[nodiscard]] Found<bool> holds(Condition const& condition) const
        {
            if (condition.comparison == Comparison::Is)
                return at(std::get<Path>(condition.left)).transform([&](TypedValuePtr const& found) {
                    return condition.type->match(found->plainTypeName()).has_value();
                });
            auto const left = number(condition.left);
            if (!left.has_value())
                return std::unexpected { left.error() };
            auto const right = number(condition.right);
            if (!right.has_value())
                return std::unexpected { right.error() };
            switch (condition.comparison)
            {
                case Comparison::Equal: return *left == *right;
                case Comparison::NotEqual: return *left != *right;
                case Comparison::LessOrEqual: return *left <= *right;
                case Comparison::Less: return *left < *right;
                case Comparison::GreaterOrEqual: return *left >= *right;
                case Comparison::Greater: return *left > *right;
                case Comparison::AnyBit: return (left->bits & right->bits) != 0;
                case Comparison::Is: break;
            }
            return false;
        }

        ITypedValue* _value;
        std::vector<std::string> const* _arguments;
        /// The members looked for so far, by names that the rules have; null where there is none.
        mutable std::vector<std::pair<std::string_view, TypedValuePtr>> _members;
    };

    /// Finds what the rules show of a value now.
    [[nodiscard]] View viewOf(FormatContext& context, ITypedValue& value);

    /// Writes texts of values that have those of others in them, within bounds on all of them together.
    class TextWriter
    {
      public:
        explicit TextWriter(FormatContext& context) noexcept: _context { &context } {}

        /// The text of a value.
        [[nodiscard]] std::string of(ITypedValue& value)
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
        [[nodiscard]] std::string write(ITypedValue& value)
        {
            auto const view = viewOf(*_context, value);
            if (view.shape == nullptr)
                return view.refusal.empty() ? value.text() : std::string { view.refusal };
            if (view.summary == nullptr)
                return view.shape->text(*this);
            auto const evaluator = Evaluator { value, view.arguments };
            auto result = std::string {};
            for (auto const& piece: view.summary->pieces)
                result += std::visit(
                    core::Overloaded {
                        [](std::string const& text) { return text; },
                        [&](SizeRef const& /*size*/) { return view.shape->countText(); },
                        [&](ArgumentRef const& argument) { return view.arguments[argument.index]; },
                        [&](Path const& path) {
                            auto const found = evaluator.at(path);
                            return found.has_value() ? of(**found)
                                                     : std::string { textOf(Missing::NotAvailable) };
                        },
                    },
                    piece);
            return result;
        }

        FormatContext* _context;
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
        explicit WordShape(std::string word) noexcept: _word { std::move(word) } {}

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override { return _word; }
        [[nodiscard]] ChildCount count() const override { return 0; }
        [[nodiscard]] TypedChildren page(uint64_t /*first*/,
                                         uint32_t /*count*/,
                                         Cursors& /*cursors*/) const override
        {
            return {};
        }

      private:
        std::string _word;
    };

    /// Another value.
    class StandInShape final: public IShape
    {
      public:
        explicit StandInShape(TypedValuePtr value) noexcept: _value { std::move(value) } {}

        [[nodiscard]] std::string text(TextWriter& writer) const override { return writer.of(*_value); }
        [[nodiscard]] ChildCount count() const override { return _value->childCount(); }
        [[nodiscard]] TypedChildren page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            return _value->typedChildren(first, count);
        }
        [[nodiscard]] TypedValuePtr standIn() const override { return _value; }

      private:
        TypedValuePtr _value;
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
        [[nodiscard]] TypedChildren page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_fields.size(), first, count);
            auto const begin = _fields.begin();
            return { .values = { begin + static_cast<std::ptrdiff_t>(range.first),
                                 begin + static_cast<std::ptrdiff_t>(range.last) },
                     .end = range.end };
        }

      private:
        std::vector<TypedValuePtr> _fields;
    };

    [[nodiscard]] std::string sizeText(std::string_view count)
    {
        return std::format("size {}", count);
    }

    /// Elements in one row behind a pointer or in an array.
    class ItemsShape final: public IShape
    {
      public:
        ItemsShape(TypedValuePtr data, uint64_t size) noexcept: _data { std::move(data) }, _size { size } {}

        [[nodiscard]] std::string text(TextWriter& /*writer*/) const override
        {
            return sizeText(countText());
        }
        [[nodiscard]] ChildCount count() const override { return _size; }
        [[nodiscard]] TypedChildren page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_size, first, count);
            auto result = TypedChildren { .end = range.end };
            for (auto const index: std::views::iota(range.first, range.last))
            {
                auto element = _data->element(index);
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
        TypedValuePtr _data;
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
        [[nodiscard]] TypedChildren page(uint64_t first, uint32_t count, Cursors& /*cursors*/) const override
        {
            auto const range = rangeOf(_layout.size, first, count);
            auto result = TypedChildren { .end = range.end };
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
        [[nodiscard]] TypedChildren page(uint64_t first, uint32_t count, Cursors& cursors) const override
        {
            auto const found = pageOf(*_nodes, _size, first, std::min(count, PageSize), cursors);
            auto result = TypedChildren { .end = found.end };
            for (auto const& [number, address]: core::views::enumerate(found.nodes))
                result.values.push_back(childAt(address, first + static_cast<uint64_t>(number)));
            return result;
        }

      private:
        [[nodiscard]] TypedValuePtr childAt(uint64_t address, uint64_t index) const
        {
            auto const node = _node->at(address);
            auto const element = Evaluator::follow(node, _kind->value).value_or(node);
            auto const named = std::format("[{}]", index);
            if (!_kind->key.has_value() || !_kind->mapped.has_value())
                return element->named(named);
            auto const key = Evaluator::follow(element, *_kind->key);
            auto const mapped = Evaluator::follow(element, *_kind->mapped);
            if (!key.has_value() || !mapped.has_value())
                return element->named(named);
            auto const keyText = TextWriter { *_context }.of(**key);
            // Behind a key without a text of its own nobody would find it: then both are children.
            return keyText == OpaqueText ? element->named(named)
                                         : (*mapped)->named(std::format("[{}]", keyText));
        }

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
        ShapeMaker(FormatContext& context, Evaluator const& evaluator, std::string_view typeName) noexcept:
            _context { &context }, _evaluator { &evaluator }, _typeName { typeName }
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
        [[nodiscard]] Found<uint64_t> sizeOf(ItemsKind const& kind, ITypedValue& data) const;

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
        std::string_view _typeName;
    };

    /// The characters of a text, in quotes.
    /// @param first The first of them.
    /// @param size How many there may be.
    /// @param kind How to read them.
    [[nodiscard]] Found<ShapePtr> textShape(ITypedValue& data, uint64_t size, ItemsKind const& kind)
    {
        auto const& encoding = EncodingTable[static_cast<std::size_t>(*kind.text)];
        // A character takes at most 4 bytes in each encoding. One more unit tells whether there are more.
        auto const wanted =
            std::min<uint64_t>(size, ((LongestText * uint64_t { 4 }) / encoding.unitBytes) + 1);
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
            auto const number = unit != nullptr ? unit->asUnsigned() : std::nullopt;
            auto const negative = unit != nullptr && !number.has_value() ? unit->asSigned() : std::nullopt;
            if (!number.has_value() && !negative.has_value())
                return std::unexpected { Miss::Damaged };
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
        auto const shown = stringText(bytes, encoding.unitBytes, LongestText);
        auto const isWhole =
            isAtEnd && stringText(bytes, encoding.unitBytes, LongestText + 1).characters <= LongestText;
        return std::make_shared<WordShape>(std::format("\"{}\"{}", shown.text, isWhole ? "" : "..."));
    }

    Found<uint64_t> ShapeMaker::sizeOf(ItemsKind const& kind, ITypedValue& data) const
    {
        if (!kind.end.has_value())
        {
            auto const size = _evaluator->size(kind.size);
            if (!size.has_value())
                return std::unexpected { size.error() };
            if (data.isPointer())
                return size->value_or(0);
            auto const bound = data.childCount().value_or(0);
            // An array has no more than it holds.
            return size->value_or(bound) <= bound ? Found<uint64_t> { size->value_or(bound) }
                                                  : std::unexpected { Miss::Damaged };
        }
        auto const begin = _evaluator->pointerAt(*kind.data);
        auto const end = _evaluator->pointerAt(*kind.end);
        if (!begin.has_value() || !end.has_value())
            return std::unexpected { begin.has_value() ? end.error() : begin.error() };
        if (*begin == *end)
            return 0;
        auto const element = data.element(0);
        auto const bytes = element != nullptr ? element->byteSize().value_or(0) : 0;
        if (bytes == 0 || *end < *begin || (*end - *begin) % bytes != 0)
            return std::unexpected { Miss::Damaged };
        return (*end - *begin) / bytes;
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
        auto const size = sizeOf(kind, **data);
        if (!size.has_value())
            return std::unexpected { size.error() };
        if (*size > 0)
        {
            // Where the last one is in the memory, the others are.
            auto const last = (*data)->element(*size - 1);
            if (last == nullptr)
                return std::unexpected { Miss::Damaged };
            if (auto const kept = last->probe(); !kept.has_value() && kept.error() != Missing::NotAvailable)
                return std::unexpected { Miss::Damaged };
        }
        if (kind.text.has_value())
            return textShape(**data, *size, kind);
        return std::make_shared<ItemsShape>(*data, *size);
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
        auto node = _context->prototype(_evaluator->value(), _typeName, _evaluator->nameWith(kind.node.type));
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
        auto node = _context->prototype(_evaluator->value(), _typeName, _evaluator->nameWith(kind.node.type));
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
        auto const begin = _evaluator->pointerAt(kind.blocks);
        auto const start = _evaluator->size(kind.start);
        auto const size = _evaluator->size(kind.size);
        for (auto const& miss:
             { begin.transform([](auto) {}), start.transform([](auto) {}), size.transform([](auto) {}) })
            if (!miss.has_value())
                return std::unexpected { miss.error() };
        auto const blocks = *_evaluator->at(kind.blocks);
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
            if (*end < *begin || used > (*end - *begin) / pointerBytes)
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
                fields.push_back(Evaluator::follow(base, kind.value)
                                     .value_or(base)
                                     ->named(std::format("[{}]", fields.size())));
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
                    return std::make_shared<StandInShape>(found);
                });
        if (!kind.pointer.has_value())
            return std::make_shared<WordShape>(kind.text);
        auto const address = _evaluator->pointerAt(*kind.pointer);
        if (!address.has_value())
            return std::unexpected { address.error() };
        if (*address == 0)
            return std::make_shared<WordShape>("null");
        auto const pointer = *_evaluator->at(*kind.pointer);
        // One to `void` or to a function has no target, but says where it leads.
        auto target = pointer->target();
        if (target == nullptr)
            target = pointer;
        return std::make_shared<StandInShape>(std::move(target));
    }

    Found<ShapePtr> ShapeMaker::operator()(AdapterKind const& kind) const
    {
        return _evaluator->at(kind.member).transform([](TypedValuePtr const& found) -> ShapePtr {
            return std::make_shared<StandInShape>(found);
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
        auto const typeName = value.plainTypeName();
        auto match = context.ruleFor(typeName);
        if (!match.has_value())
            return {};
        // What cannot be read says why itself. A type without anything in it, such as `std::tuple<>`, needs
        // no reading: compilers give its variables no place.
        auto const& variants = match->rule->variants;
        if (!value.probe().has_value() && (variants.empty() || !readsNothing(variants.front())))
            return {};
        auto const evaluator = Evaluator { value, match->arguments };
        auto const maker = ShapeMaker { context, evaluator, typeName };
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
                     .arguments = std::move(match->arguments) };
        }
        return {};
    }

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

        FormattedValue(std::shared_ptr<FormatContext> context, TypedValuePtr value, Form form) noexcept:
            _context { std::move(context) }, _value { std::move(value) }, _form { form }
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
            auto const shown = this->shown();
            auto page = shown.shape != nullptr ? shown.shape->page(first, count, _cursors)
                                               : shown.value->typedChildren(first, count);
            auto result = Children { .end = page.end };
            result.values.reserve(page.values.size());
            for (auto& child: page.values)
                result.values.push_back(formatted(_context, std::move(child)));
            return result;
        }
        [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override
        {
            return _value->write(text);
        }
        [[nodiscard]] std::optional<Value> raw() override
        {
            if (_form == Form::Raw)
                return std::nullopt;
            auto const view = viewOf(*_context, *_value);
            if (view.shape == nullptr && view.refusal.empty())
                return std::nullopt;
            return Value { std::make_shared<FormattedValue>(_context, _value, Form::Raw) };
        }

      private:
        /// Whose children are shown.
        struct Shown
        {
            TypedValuePtr value; ///< Never null.
            ShapePtr shape {};   ///< Null where they are those that the language has.
        };

        /// Goes from values that stand for others to the last one.
        [[nodiscard]] Shown shown() const
        {
            auto result = Shown { .value = _value };
            if (_form == Form::Raw)
                return result;
            for ([[maybe_unused]] auto const step: std::views::iota(0, MostStandIns))
            {
                result.shape = viewOf(*_context, *result.value).shape;
                auto next = result.shape != nullptr ? result.shape->standIn() : nullptr;
                if (next == nullptr)
                    return result;
                result.value = std::move(next);
            }
            // They stand for each other in a circle.
            return { .value = _value };
        }

        std::shared_ptr<FormatContext> _context;
        TypedValuePtr _value;
        Form _form;
        Cursors _cursors;
    };

} // namespace

std::optional<RuleSet::Match> FormatContext::ruleFor(std::string_view typeName) const
{
    auto const findIn = [&](std::vector<FormatterRules> const& files) -> std::optional<RuleSet::Match> {
        for (auto const& file: files | std::views::reverse)
            if (auto match = file.rules().find(typeName))
                return match;
        return std::nullopt;
    };
    if (auto match = findIn(_formatters.user))
        return match;
    if (auto match = findIn(_formatters.embedder))
        return match;
    return FormatterRules::builtIn().rules().find(typeName);
}

TypedValuePtr FormatContext::prototype(ITypedValue& holder,
                                       std::string_view holderType,
                                       std::string const& name)
{
    auto key = std::format("{}|{}", holderType, name);
    if (auto const known = _prototypes.find(key); known != _prototypes.end())
        return known->second;
    auto found = holder.objectAt(name, 0);
    if (found == nullptr)
        return nullptr;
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
