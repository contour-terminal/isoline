// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Variables.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/DwarfTarget.hpp>
#include <isoline/symbols/detail/DwarfValue.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/Formatter.hpp>
#include <isoline/symbols/detail/Names.hpp>
#include <isoline/symbols/detail/Place.hpp>
#include <isoline/symbols/detail/Type.hpp>

namespace isoline::symbols::detail
{

namespace
{

    using dwarf::At;
    using dwarf::Tag;

    /// The depth of what is in a function itself, in a walk that begins with the function.
    constexpr auto FunctionDepth = uint16_t { 2 };

    /// A variable that has a text in place of a value.
    class NotedValue final: public IValue
    {
      public:
        NotedValue(std::string name, std::string typeName, std::string_view text):
            _name { std::move(name) }, _typeName { std::move(typeName) }, _text { text }
        {
        }

        [[nodiscard]] std::string name() const override { return _name; }
        [[nodiscard]] std::string typeName() const override { return _typeName; }
        [[nodiscard]] std::string text() override { return _text; }
        [[nodiscard]] ChildCount childCount() override { return 0; }
        [[nodiscard]] Children children(uint64_t /*first*/, uint32_t /*count*/) override { return {}; }
        [[nodiscard]] std::expected<void, SymbolError> write(std::string_view /*text*/) override
        {
            return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable, .detail = _text } };
        }
        [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }

      private:
        std::string _name;
        std::string _typeName;
        std::string _text;
    };

    /// Whether the source has a variable: it has a name, and is not the compiler's own, but for `this`.
    [[nodiscard]] bool isOfTheSource(dwarf::Entry const& entry)
    {
        auto const declaration = declarationOf(entry);
        return !nameOf(declaration).empty()
               && (entry.tag() == Tag::FormalParameter
                   || (!hasFlag(entry, At::Artificial) && !hasFlag(declaration, At::Artificial)));
    }

    [[nodiscard]] bool containsPc(dwarf::Entry const& block, uint64_t pc)
    {
        auto const ranges = dwarf::rangesOf(block);
        return ranges.has_value() && std::ranges::any_of(*ranges, [pc](dwarf::AddressRange const& range) {
                   return range.contains(pc);
               });
    }

    /// Whether a block has no code any more. What the optimiser left of it may be anywhere.
    [[nodiscard]] bool hasNoCode(dwarf::Entry const& block)
    {
        auto const ranges = dwarf::rangesOf(block);
        return !ranges.has_value() || ranges->empty();
    }

    /// Whether an entry gives a name to something, and is no variable that the source has.
    [[nodiscard]] bool isOtherName(dwarf::Entry const& entry)
    {
        constexpr auto Tags = std::to_array<Tag>({ Tag::EnumerationType,
                                                   Tag::StructureType,
                                                   Tag::ClassType,
                                                   Tag::UnionType,
                                                   Tag::Typedef,
                                                   Tag::ImportedDeclaration,
                                                   Tag::ImportedModule,
                                                   Tag::Variable });
        return std::ranges::contains(Tags, entry.tag())
               && (entry.tag() != Tag::Variable || !nameOf(declarationOf(entry)).empty());
    }

    /// Whether the block of such an entry is the one it is written in. Clang puts the types of every block
    /// into the function itself.
    [[nodiscard]] InBlock blockOf(dwarf::Entry const& entry, uint16_t depth)
    {
        auto const isMoved = depth <= FunctionDepth && isScope(entry.tag());
        return isMoved || entry.tag() == Tag::Typedef ? InBlock::Unknown : InBlock::Known;
    }

    /// Calls @p visit with each entry of a function that is in it itself or in a block it accepts.
    /// @param visit Gets the entry, whose depth() is FunctionDepth for those of the function itself, and says
    ///              whether to go into it.
    /// @return Whether it went to the function's end.
    SearchExtent visitBlocks(dwarf::Entry const& function,
                             std::function<bool(dwarf::Entry const&)> const& visit)
    {
        // From its place, so that the walk ends where the function does.
        auto const root = function.unit().entryAt(function.offset());
        auto entry = root.and_then([](dwarf::Entry const& found) { return found.next(); });
        auto open = FunctionDepth; // The depth of the entries of the innermost block that is open.
        for ([[maybe_unused]] auto const step: std::views::iota(0U, Types::MostEntries))
        {
            if (!entry.has_value())
                return SearchExtent::Partly;
            if (!entry->has_value())
                return SearchExtent::Whole;
            auto const& current = **entry;
            // What is deeper lies in something that is not gone into.
            if (current.depth() <= open)
                open = static_cast<uint16_t>(current.depth() + (visit(current) ? 1 : 0));
            entry = current.next();
        }
        return SearchExtent::Partly;
    }

    [[nodiscard]] std::optional<dwarf::Entry> originOf(dwarf::Entry const& entry)
    {
        auto const attribute = entry.attribute(At::AbstractOrigin);
        if (!attribute.has_value() || !attribute->has_value())
            return std::nullopt;
        auto const origin = (*attribute)->asReference();
        return origin.has_value() ? std::optional { *origin } : std::nullopt;
    }

    /// The walk of variablesOf(): over the entries of a function, and over those of its origin if it is a
    /// copy.
    class FrameWalk
    {
      public:
        explicit FrameWalk(FrameView const& frame): _frame { &frame }, _origin { originOf(frame.scope) } {}

        [[nodiscard]] FrameVariables variables() &&
        {
            _result.extent =
                visitBlocks(_frame->scope, [this](dwarf::Entry const& entry) { return visitInCode(entry); });
            if (_origin.has_value())
                addOrigin();
            // Nobody can tell whether the frame stands in the block of one that is left out. So these come
            // last, and hide none of their name that the copy has.
            for (auto* const list: { &_locals, &_leftOut })
            {
                std::ranges::stable_sort(*list, std::ranges::greater {}, &Local::depth);
                for (auto const& local: *list)
                {
                    _result.locals.push_back(local.entry);
                    _result.depths.push_back(local.depth);
                }
            }
            _result.leftOut = _leftOut.size();
            return std::move(_result);
        }

      private:
        /// A variable and how deep the block is that it is in.
        struct Local
        {
            uint16_t depth = 0;
            dwarf::Entry entry;
        };

        /// Looks at an entry of the function, or of the copy.
        /// @return Whether to go into it.
        bool visitInCode(dwarf::Entry const& entry)
        {
            for (auto* const depth: { &_outside, &_withoutCode })
                if (depth->has_value() && entry.depth() <= **depth)
                    depth->reset();
            auto const tag = entry.tag();
            if (tag == Tag::LexicalBlock)
            {
                if (!_outside.has_value() && !containsPc(entry, _frame->pc))
                {
                    _outside = entry.depth();
                    if (hasNoCode(entry))
                        _withoutCode = _outside;
                }
                return !_outside.has_value() || _withoutCode.has_value() || _origin.has_value();
            }
            auto const isHere = !_outside.has_value();
            auto const isVariable = tag == Tag::Variable && isOfTheSource(entry);
            if (isOtherName(entry) && (isHere ? !isVariable : _withoutCode.has_value()))
                _result.others.emplace_back(
                    entry, entry.depth(), isHere ? blockOf(entry, entry.depth()) : InBlock::Unknown);
            if (tag != Tag::FormalParameter && tag != Tag::Variable)
                return false;
            if (auto const origin = originOf(entry))
                _copies.emplace(origin->offset(), entry);
            if (!isHere || !isOfTheSource(entry))
                return false;
            if (tag == Tag::FormalParameter)
                _result.arguments.push_back(entry);
            else
                _locals.push_back({ .depth = entry.depth(), .entry = entry });
            return false;
        }

        /// Looks at an entry of the function that is copied.
        /// @return Whether to go into it.
        bool visitInOrigin(dwarf::Entry const& entry)
        {
            auto const tag = entry.tag();
            // The copy does not say of its blocks which ones of the origin they are, so a variable it leaves
            // out may be of any.
            if (tag == Tag::LexicalBlock)
                return true;
            auto const copy = _copies.find(entry.offset());
            auto const isVariable =
                (tag == Tag::FormalParameter || tag == Tag::Variable) && isOfTheSource(entry);
            if (!isVariable)
            {
                // Of a variable the copy tells the block, by having it or not.
                if (isOtherName(entry) && copy == _copies.end())
                    _result.others.emplace_back(entry,
                                                entry.depth(),
                                                entry.depth() <= FunctionDepth ? blockOf(entry, entry.depth())
                                                                               : InBlock::Unknown);
                return false;
            }
            if (tag == Tag::FormalParameter)
                _arguments.push_back(copy != _copies.end() ? copy->second : entry);
            else if (copy == _copies.end())
                _leftOut.push_back({ .depth = entry.depth(), .entry = entry });
            else
                _depths.emplace(copy->second.offset(), entry.depth());
            return false;
        }

        void addOrigin()
        {
            auto const extent =
                visitBlocks(*_origin, [this](dwarf::Entry const& entry) { return visitInOrigin(entry); });
            if (extent == SearchExtent::Partly)
                _result.extent = extent;
            // The copy leaves out blocks that have nothing but blocks in them.
            for (auto& local: _locals)
                if (auto const depth = _depths.find(local.entry.offset()); depth != _depths.end())
                    local.depth = depth->second;
            // The arguments keep the order of the origin, whichever of them the copy has.
            if (_arguments.size() >= _result.arguments.size())
                _result.arguments = std::move(_arguments);
        }

        FrameView const* _frame;
        std::optional<dwarf::Entry> _origin; ///< The function that is copied; nothing if there is none.
        FrameVariables _result {};
        std::vector<Local> _locals {};
        std::vector<Local> _leftOut {};          ///< Those of the origin that the copy says nothing about.
        std::vector<dwarf::Entry> _arguments {}; ///< In the order of the origin.
        /// What the copy says of the variables of its origin, by their places there: also of those in blocks
        /// the frame does not stand in, which are not optimised out.
        std::map<uint64_t, dwarf::Entry> _copies {};
        std::map<uint64_t, uint16_t> _depths {}; ///< In the origin, of the variables that the copy has.
        /// The depth of the block around the entry that the frame does not stand in.
        std::optional<uint16_t> _outside {};
        std::optional<uint16_t> _withoutCode {}; ///< That of an outermost block without code, likewise.
    };

    /// Calls @p make for the elements of a page.
    [[nodiscard]] Children pageOf(uint64_t total,
                                  uint64_t first,
                                  uint32_t count,
                                  std::function<std::optional<Value>(std::size_t)> const& make)
    {
        auto result = Children {};
        if (first >= total)
            return result;
        auto const end = first + std::min<uint64_t>({ count, PageSize, total - first });
        for (auto const index: std::views::iota(first, end))
            if (auto value = make(static_cast<std::size_t>(index)))
                result.values.push_back(*std::move(value));
        result.end = end < total ? WalkEnd::PageFull : WalkEnd::Complete;
        return result;
    }

} // namespace

uint64_t LocationLists::bytesRead() const noexcept
{
    return (*_counters)[dwarf::SectionId::Loc] + (*_counters)[dwarf::SectionId::LocLists];
}

dwarf::Expected<std::optional<std::span<std::byte const>>> LocationLists::at(dwarf::Attribute const& location,
                                                                             uint64_t pc)
{
    if (_budget == 0)
        return std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                .section = dwarf::SectionId::LocLists } };
    auto const before = bytesRead();
    auto result = dwarf::expressionAt(location, pc);
    _budget -= std::min(_budget, bytesRead() - before);
    return result;
}

FrameVariables variablesOf(FrameView const& frame)
{
    return FrameWalk { frame }.variables();
}

FrameVariables everythingIn(dwarf::Entry const& function)
{
    auto result = FrameVariables {};
    result.extent = visitBlocks(function, [&result](dwarf::Entry const& entry) {
        if (entry.tag() == Tag::LexicalBlock)
            return true;
        if (entry.tag() == Tag::FormalParameter)
            result.arguments.push_back(entry);
        else if (entry.tag() == Tag::Variable && isOfTheSource(entry))
        {
            result.locals.push_back(entry);
            result.depths.push_back(entry.depth());
        }
        else if (isOtherName(entry))
            result.others.emplace_back(entry, entry.depth());
        return false;
    });
    return result;
}

DeclaredWhere declaredWhere(FrameView const& frame, dwarf::Entry const& declaration)
{
    // The numbers of files are those of the unit of the declaration.
    if (frame.line == 0 || &declarationOf(declaration).unit() != &frame.scope.unit())
        return DeclaredWhere::Unknown;
    auto const line = attributeOf(declaration, At::DeclLine);
    auto const file = attributeOf(declaration, At::DeclFile);
    if (!line.has_value() || !file.has_value())
        return DeclaredWhere::Unknown;
    auto const number = file->asUnsigned();
    auto const at = line->asUnsigned();
    if (!number.has_value() || !at.has_value() || !std::ranges::contains(frame.files, *number))
        return DeclaredWhere::Unknown;
    if (*at == frame.line)
        return DeclaredWhere::OnTheLine;
    return *at > frame.line ? DeclaredWhere::Behind : DeclaredWhere::Before;
}

VariableReader::VariableReader(std::shared_ptr<ValueContext const> context,
                               LocationLists& lists,
                               std::optional<FrameView> frame,
                               std::shared_ptr<FormatContext> formats):
    _context { std::move(context) },
    _lists { &lists },
    _frame { std::move(frame) },
    _formats { std::move(formats) }
{
}

bool VariableReader::isDeclaredLater(dwarf::Entry const& variable) const
{
    return _frame.has_value() && variable.tag() == Tag::Variable
           && declaredWhere(*_frame, variable) == DeclaredWhere::Behind;
}

std::optional<dwarf::Location> const& VariableReader::frameBase()
{
    if (_frameBase.has_value())
        return *_frameBase;
    _frameBase.emplace();
    if (!_frame.has_value() || _frame->frameBase == FrameBase::NotSet)
        return *_frameBase;
    auto const attribute = _frame->function.attribute(At::FrameBase);
    if (!attribute.has_value() || !attribute->has_value())
        return *_frameBase;
    auto const& unit = _frame->function.unit();
    auto const expression = _lists->at(**attribute, _frame->pc);
    if (expression.has_value() && expression->has_value())
    {
        auto target = DwarfTarget { _context->guest };
        *_frameBase = dwarf::evaluate(
            **expression, unit, std::nullopt, target, std::nullopt, { .bytes = unit.addressSize() });
    }
    return *_frameBase;
}

Place VariableReader::placeOf(dwarf::Entry const& variable, Type const& type)
{
    auto const location = variable.attribute(At::Location);
    if (!location.has_value())
        return {};
    if (!location->has_value())
    {
        auto const constant = attributeOf(variable, At::ConstValue);
        return constant.has_value() ? constantPlace(*constant, type) : Place {};
    }
    // A variable outside of functions has one place, wherever the guest stands.
    auto const expression = _lists->at(**location, _frame.has_value() ? _frame->pc : 0);
    if (!expression.has_value() || !expression->has_value())
        return {};
    auto target = DwarfTarget { _context->guest };
    return Place::of(dwarf::evaluate(**expression,
                                     variable.unit(),
                                     frameBase(),
                                     target,
                                     std::nullopt,
                                     { .bytes = type.bytes.value_or(0) }));
}

Value VariableReader::valueOf(dwarf::Entry const& variable)
{
    auto const& types = _context->types;
    auto name = _frame.has_value() ? shownName(nameOf(declarationOf(variable)))
                                   : types.names().variableName(variable);
    auto const type = types.typeOf(variable);
    auto const location = variable.attribute(At::Location);
    // One with a list of places says itself where it has none yet.
    auto const hasOnePlace =
        location.has_value() && location->has_value() && (*location)->asExpression().has_value();
    if (hasOnePlace && isDeclaredLater(variable))
        return Value { std::make_shared<NotedValue>(
            std::move(name), types.nameOf(type), NotYetDeclaredText) };
    auto value = std::make_shared<DwarfValue>(_context, std::move(name), type, placeOf(variable, type));
    return _formats != nullptr ? formatted(_formats, std::move(value)) : Value { std::move(value) };
}

Value VariableReader::enumeratorOf(dwarf::Entry const& enumerator, dwarf::Entry const& enumeration) const
{
    auto const type = _context->types.of(enumeration);
    auto const constant = attributeOf(enumerator, At::ConstValue);
    return Value { std::make_shared<DwarfValue>(_context,
                                                shownName(nameOf(enumerator)),
                                                type,
                                                constant.has_value() ? constantPlace(*constant, type)
                                                                     : Place {}) };
}

Value VariableReader::withoutValue(dwarf::Entry const& variable) const
{
    return Value { std::make_shared<DwarfValue>(
        _context, shownName(nameOf(declarationOf(variable))), _context->types.typeOf(variable), Place {}) };
}

Lookup VariableReader::memberBehind(dwarf::Entry const& pointer, std::string_view name) const
{
    auto const& types = _context->types;
    auto const type = types.targetOf(types.typeOf(pointer));
    if (type.kind != TypeKind::Structure)
        return { .certainty = Certainty::Uncertain, .detail = "the members of its type are not known" };
    auto member = DwarfValue { _context, "*", type, Place {} }.member(name);
    return { .value = member != nullptr ? std::optional { Value { std::move(member) } } : std::nullopt };
}

Children VariableReader::page(std::span<dwarf::Entry const> variables, uint64_t first, uint32_t count)
{
    _context->types.beginPage();
    return pageOf(variables.size(), first, count, [&](std::size_t index) {
        return std::optional { valueOf(variables[index]) };
    });
}

Children VariableReader::page(dwarf::Unit const& unit,
                              std::span<uint32_t const> places,
                              uint64_t first,
                              uint32_t count)
{
    _context->types.beginPage();
    return pageOf(places.size(), first, count, [&](std::size_t index) {
        auto const entry = unit.entryAt(places[index]);
        return entry.has_value() ? std::optional { valueOf(*entry) } : std::nullopt;
    });
}

} // namespace isoline::symbols::detail
