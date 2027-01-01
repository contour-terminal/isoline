// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/Variables.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dwarf/Attribute.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/Error.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/dwarf/Unavailable.hpp>
#include <isoline/dwarf/Unit.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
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

    /// A paused function as the expressions of its variables read it: without the locals that have another
    /// value by now.
    class FrameTarget final: public dwarf::ITarget
    {
      public:
        /// @param guest The guest, which must outlive this.
        /// @param stateOf Tells of a local, for the piece that begins at a bit.
        FrameTarget(IGuest& guest, std::function<LocalState(uint32_t, uint64_t)> stateOf):
            _guest { guest }, _stateOf { std::move(stateOf) }
        {
        }

        [[nodiscard]] std::expected<void, dwarf::ReadError> readMemory(uint64_t address,
                                                                       std::span<std::byte> into) override
        {
            return _guest.readMemory(address, into);
        }

        [[nodiscard]] std::optional<dwarf::WasmBits> readWasm(dwarf::WasmSpace space, uint32_t index) override
        {
            auto const state =
                space == dwarf::WasmSpace::Local ? _stateOf(index, _bit) : LocalState::Unchanged;
            // Without a default: the compiler names a state that is new.
            auto why = Missing::NotAvailable;
            switch (state)
            {
                case LocalState::Unchanged: return _guest.readWasm(space, index);
                case LocalState::MaybeOverwritten: why = Missing::MaybeOverwritten; break;
                case LocalState::Overwritten: why = Missing::Overwritten; break;
                case LocalState::Unjudged: why = Missing::Unjudged; break;
                case LocalState::Untraced: why = Missing::Untraced; break;
            }
            // The first of a piece ends it.
            if (_unread.empty() || _unread.back().bit != _bit)
                _unread.push_back({ .bit = _bit, .why = why });
            return std::nullopt;
        }

        void beginPiece(uint64_t bit) override { _bit = bit; }

        /// The pieces with a local that was not read.
        [[nodiscard]] std::vector<UnreadPiece> const& unread() const noexcept { return _unread; }

      private:
        DwarfTarget _guest;
        std::function<LocalState(uint32_t, uint64_t)> _stateOf;
        uint64_t _bit = 0; ///< Where the piece begins that is read.
        std::vector<UnreadPiece> _unread {};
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

    /// What an entry of a function means for the names in it.
    enum class NameRole : uint8_t
    {
        Unknown, ///< It is of a kind that is not known here, and may have names in it.
        None,    ///< It gives none, or one that hides no other.
        Name,
    };

    /// A new kind of entry is Unknown until someone has looked at what it means: the tags told here are
    /// those that are known.
    [[nodiscard]] NameRole roleOf(dwarf::Entry const& entry)
    {
        // An argument is told by itself; the name of a label is one of its own kind.
        constexpr auto WithoutName = std::to_array<Tag>({ Tag::FormalParameter, Tag::UnspecifiedParameters,
                                                          Tag::Label,           Tag::InlinedSubroutine,
                                                          Tag::CallSite,        Tag::CallSiteParameter,
                                                          Tag::GNUCallSite,     Tag::GNUCallSiteParameter,
                                                          Tag::BaseType,        Tag::PointerType,
                                                          Tag::ReferenceType,   Tag::RvalueReferenceType,
                                                          Tag::PtrToMemberType, Tag::ArrayType,
                                                          Tag::SubroutineType,  Tag::ConstType,
                                                          Tag::VolatileType,    Tag::RestrictType,
                                                          Tag::AtomicType,      Tag::UnspecifiedType,
                                                          Tag::LLVMAnnotation,  Tag::DwarfProcedure });
        // What has none itself may bring others.
        constexpr auto WithOthers = std::to_array<Tag>({ Tag::EnumerationType,
                                                         Tag::StructureType,
                                                         Tag::ClassType,
                                                         Tag::UnionType,
                                                         Tag::ImportedDeclaration,
                                                         Tag::ImportedModule });
        constexpr auto WithTheirOwn = std::to_array<Tag>({ Tag::Variable,
                                                           Tag::Typedef,
                                                           Tag::Subprogram,
                                                           Tag::TemplateTypeParameter,
                                                           Tag::TemplateValueParameter,
                                                           Tag::GNUTemplateTemplateParam,
                                                           Tag::GNUTemplateParameterPack,
                                                           Tag::GNUFormalParameterPack });
        auto const tag = entry.tag();
        if (std::ranges::contains(WithoutName, tag))
            return NameRole::None;
        if (std::ranges::contains(WithOthers, tag) || !nameOf(declarationOf(entry)).empty())
            return NameRole::Name;
        return std::ranges::contains(WithTheirOwn, tag) ? NameRole::None : NameRole::Unknown;
    }

    /// Whether the block of such an entry is the one it is written in. Clang puts the types of every block
    /// into the function itself.
    [[nodiscard]] InBlock blockOf(dwarf::Entry const& entry, uint16_t depth)
    {
        auto const isMoved = depth <= FunctionDepth && isScope(entry.tag()) && entry.tag() != Tag::Subprogram;
        return isMoved || entry.tag() == Tag::Typedef ? InBlock::Unknown : InBlock::Known;
    }

    /// Calls @p visit with each entry of a function that is in it itself or in a block it accepts.
    /// @param visit Gets the entry, whose depth() is FunctionDepth for those of the function itself, and says
    ///              whether to go into it.
    /// @param meter Where to end early; null for no such place.
    /// @return Whether it went to the function's end.
    SearchExtent visitBlocks(dwarf::Entry const& function,
                             std::function<bool(dwarf::Entry const&)> const& visit,
                             ReadMeter const* meter = nullptr)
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
            if (meter != nullptr && meter->left() == 0)
                return SearchExtent::Partly;
            auto const& current = **entry;
            // What is deeper lies in something that is not gone into.
            if (current.depth() <= open)
                open = static_cast<uint16_t>(current.depth() + (visit(current) ? 1 : 0));
            entry = current.next();
        }
        return SearchExtent::Partly;
    }

    /// How deep the block is that something in a function counts as in: the parameters of a template are
    /// further out than its arguments.
    [[nodiscard]] uint16_t depthOf(dwarf::Entry const& entry)
    {
        return isTemplateParameter(entry.tag()) ? 0 : entry.depth();
    }

    /// Adds the parameters of a template that only the declaration of a function has: a member of a class.
    void addTemplateParameters(dwarf::Entry const& function, FrameVariables& to)
    {
        auto const isParameter = [](OtherName const& other) {
            return isTemplateParameter(other.entry.tag());
        };
        auto const declaration = declarationOf(function);
        if (!hasFlag(declaration, At::Declaration) || std::ranges::any_of(to.others, isParameter))
            return;
        auto const declared = templateParametersOf(declaration);
        if (declared.extent == SearchExtent::Partly)
            to.extent = SearchExtent::Partly;
        for (auto const& parameter: declared.entries)
            to.others.emplace_back(parameter, 0, InBlock::Known);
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
        FrameWalk(FrameView const& frame, ReadMeter const* meter):
            _frame { &frame }, _meter { meter }, _origin { originOf(frame.scope) }
        {
        }

        [[nodiscard]] FrameVariables variables() &&
        {
            _result.extent = visitBlocks(
                _frame->scope, [this](dwarf::Entry const& entry) { return visitInCode(entry); }, _meter);
            if (_origin.has_value())
                addOrigin();
            if (_hasUnknown)
                _result.extent = SearchExtent::Partly;
            addTemplateParameters(_frame->scope, _result);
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
            auto const isInPlace = isHere || _withoutCode.has_value();
            auto const role = isInPlace ? roleOf(entry) : NameRole::None;
            _hasUnknown = _hasUnknown || role == NameRole::Unknown;
            if (role == NameRole::Name && !(isHere && isVariable))
                _result.others.emplace_back(
                    entry, depthOf(entry), isHere ? blockOf(entry, entry.depth()) : InBlock::Unknown);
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
                auto const role = roleOf(entry);
                _hasUnknown = _hasUnknown || role == NameRole::Unknown;
                if (role == NameRole::Name && copy == _copies.end())
                    _result.others.emplace_back(entry,
                                                depthOf(entry),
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
            auto const extent = visitBlocks(
                *_origin, [this](dwarf::Entry const& entry) { return visitInOrigin(entry); }, _meter);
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
        ReadMeter const* _meter;             ///< Null if there is none.
        bool _hasUnknown = false;            ///< Whether something is NameRole::Unknown.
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

    /// Where a piece ends in its variable.
    [[nodiscard]] uint64_t endOf(dwarf::ExpressionPiece const& piece) noexcept
    {
        constexpr auto Most = std::numeric_limits<uint64_t>::max();
        return piece.size > Most - piece.bit ? Most : piece.bit + piece.size;
    }

    /// Since when a piece has been where it is.
    /// @param piece The piece.
    /// @param older The claims of the entry before that reach behind its beginning, in their order.
    /// @param entry Where the piece's own entry begins.
    /// @return The first beginning among the claims for the same bits of the same place, whatever cuts them.
    [[nodiscard]] uint64_t beginOf(dwarf::ExpressionPiece const& piece,
                                   std::span<LocationLists::Claim const> older,
                                   uint64_t entry)
    {
        auto result = entry;
        auto const overlaps = [&](LocationLists::Claim const& claim) {
            return claim.piece.bit < endOf(piece);
        };
        for (auto const& claim: older | std::views::take_while(overlaps))
            if (claim.piece.bit - claim.piece.from == piece.bit - piece.from
                && std::ranges::equal(claim.piece.operators, piece.operators))
                result = std::min(result, claim.begin);
        return result;
    }

} // namespace

uint64_t LocationLists::bytesRead() const noexcept
{
    return (*_counters)[dwarf::SectionId::Loc] + (*_counters)[dwarf::SectionId::LocLists];
}

dwarf::Expected<std::optional<dwarf::LocationAt>> LocationLists::at(dwarf::Attribute const& location,
                                                                    uint64_t pc)
{
    if (_budget == 0)
        return std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                .section = dwarf::SectionId::LocLists } };
    auto const before = bytesRead();
    auto result = dwarf::locationAt(location, pc);
    _budget -= std::min(_budget, bytesRead() - before);
    return result;
}

dwarf::Expected<LocationLists::Claims> LocationLists::claimsAt(dwarf::Attribute const& location, uint64_t pc)
{
    if (_budget == 0)
        return std::unexpected { dwarf::Error { .code = dwarf::ErrorCode::LimitReached,
                                                .section = dwarf::SectionId::LocLists } };
    auto const before = bytesRead();
    auto result = Claims {}; // Up to the entry read last.
    auto isFound = false;
    auto const read = dwarf::visitLocations(location, [&](dwarf::LocationAt const& entry) {
        if (!entry.range.has_value())
            return dwarf::Walk::GoOn;
        if (result.end != entry.range->begin)
            result = {};
        result.entries.push_back(entry.range->begin);
        result.end = entry.range->end;
        auto const older = std::exchange(result.pieces, {});
        auto from = older.begin();
        for (auto const& piece: dwarf::piecesOf(entry.expression, location.unit()))
        {
            from = std::ranges::find_if(
                from, older.end(), [&](Claim const& claim) { return endOf(claim.piece) > piece.bit; });
            result.pieces.push_back(
                { .piece = piece,
                  .begin = beginOf(piece, std::ranges::subrange(from, older.end()), entry.range->begin) });
        }
        isFound = entry.range->contains(pc);
        return isFound ? dwarf::Walk::Stop : dwarf::Walk::GoOn;
    });
    _budget -= std::min(_budget, bytesRead() - before);
    if (!read.has_value())
        return std::unexpected { read.error() };
    return isFound ? std::move(result) : Claims {};
}

bool isTemplateParameter(Tag tag) noexcept
{
    return tag == Tag::TemplateTypeParameter || tag == Tag::TemplateValueParameter
           || tag == Tag::GNUTemplateTemplateParam || tag == Tag::GNUTemplateParameterPack;
}

TemplateParameters templateParametersOf(dwarf::Entry const& holder, ReadMeter const* meter)
{
    auto result = TemplateParameters {};
    result.extent = visitBlocks(
        holder,
        [&result](dwarf::Entry const& entry) {
            if (!isTemplateParameter(entry.tag()))
                return false;
            if (nameOf(entry).empty())
                ++result.nameless;
            else
                result.entries.push_back(entry);
            return false;
        },
        meter);
    return result;
}

FrameVariables variablesOf(FrameView const& frame, ReadMeter const* meter)
{
    return FrameWalk { frame, meter }.variables();
}

FrameVariables everythingIn(dwarf::Entry const& function, ReadMeter const* meter)
{
    auto result = FrameVariables {};
    auto hasUnknown = false;
    result.extent = visitBlocks(
        function,
        [&](dwarf::Entry const& entry) {
            if (entry.tag() == Tag::LexicalBlock)
                return true;
            auto const role = roleOf(entry);
            hasUnknown = hasUnknown || role == NameRole::Unknown;
            if (entry.tag() == Tag::FormalParameter)
                result.arguments.push_back(entry);
            else if (entry.tag() == Tag::Variable && isOfTheSource(entry))
            {
                result.locals.push_back(entry);
                result.depths.push_back(entry.depth());
            }
            else if (role == NameRole::Name)
                result.others.emplace_back(entry, depthOf(entry));
            return false;
        },
        meter);
    if (hasUnknown)
        result.extent = SearchExtent::Partly;
    addTemplateParameters(function, result);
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
        auto target = FrameTarget { _context->guest, [this](uint32_t local, uint64_t /*bit*/) {
                                       return _frame->frameBaseLocal != nullptr
                                                  ? _frame->frameBaseLocal(local)
                                                  : LocalState::Unchanged;
                                   } };
        *_frameBase = dwarf::evaluate((*expression)->expression,
                                      unit,
                                      std::nullopt,
                                      target,
                                      std::nullopt,
                                      { .bytes = unit.addressSize() });
        // Nothing is counted from what the local has now: a variable would be shown from another address, and
        // be written there.
        if (!target.unread().empty())
            *_frameBase = dwarf::Location { { dwarf::Piece {
                .where = dwarf::Unavailable { .why = dwarf::Reason::FrameBaseLost } } } };
        // Its content, so that nobody takes the local it is in for one of a variable: that one is judged by
        // where the variable's place begins, and this one was judged here.
        if (auto const* const wasm = std::get_if<dwarf::InWasm>(&(*_frameBase)->pieces.front().where))
            if (auto const value = DwarfTarget { _context->guest }.readWasm(wasm->space, wasm->index))
                (*_frameBase)->pieces.front().where =
                    dwarf::Constant { .bytes = value->bytes, .size = value->size };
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
    auto const& found = **expression;
    auto claims = std::optional<LocationLists::Claims> {};
    auto target = FrameTarget { _context->guest, [&](uint32_t local, uint64_t bit) {
                                   return stateOf(variable, claims, local, bit);
                               } };
    auto whereItIs = dwarf::evaluate(found.expression,
                                     variable.unit(),
                                     frameBase(),
                                     target,
                                     std::nullopt,
                                     { .bytes = type.bytes.value_or(0) });
    return Place::of(std::move(whereItIs), target.unread());
}

LocalState VariableReader::stateOf(dwarf::Entry const& variable,
                                   std::optional<LocationLists::Claims>& claims,
                                   uint32_t local,
                                   uint64_t bit)
{
    if (!_locals.has_value())
    {
        _locals.emplace();
        if (_frame.has_value() && _frame->writes != nullptr)
            if (auto writes = _frame->writes())
                _locals->emplace(std::move(writes), _frame->pc);
    }
    if (!_locals->has_value())
        return LocalState::Unchanged;
    if (!claims.has_value())
    {
        auto found = _lists->claimsAt(**variable.attribute(At::Location), _frame->pc);
        if (!found.has_value())
            return LocalState::Untraced;
        claims = *std::move(found);
    }
    // One place for all of a block, or a list's default.
    if (claims->pieces.empty())
        return (*_locals)->of(local, { .code = codeOf(variable) });
    // The pieces are in their order, and the first begins at 0.
    auto const behind = std::ranges::upper_bound(
        claims->pieces, bit, {}, [](LocationLists::Claim const& claim) { return claim.piece.bit; });
    return (*_locals)->of(
        local,
        { .code = { .begin = std::prev(behind)->begin, .end = claims->end }, .entries = claims->entries });
}

dwarf::AddressRange VariableReader::codeOf(dwarf::Entry const& variable)
{
    /// A block that is open, and its code.
    struct Block
    {
        uint16_t depth = 0;
        dwarf::AddressRange code {};
    };
    constexpr auto Everything =
        dwarf::AddressRange { .begin = 0, .end = std::numeric_limits<uint64_t>::max() };
    // One in several parts counts from the first to the last: what lies between them may run in between.
    auto const hullOf = [](dwarf::Entry const& entry, dwarf::AddressRange const& around) {
        auto const ranges = dwarf::rangesOf(entry);
        if (!ranges.has_value() || ranges->empty())
            return around;
        return dwarf::AddressRange { .begin =
                                         std::ranges::min(*ranges, {}, &dwarf::AddressRange::begin).begin,
                                     .end = std::ranges::max(*ranges, {}, &dwarf::AddressRange::end).end };
    };
    if (!_blocks.has_value())
    {
        _blocks.emplace();
        auto open = std::vector<Block> { { .depth = 0, .code = hullOf(_frame->scope, Everything) } };
        visitBlocks(_frame->scope, [&](dwarf::Entry const& entry) {
            while (open.size() > 1 && open.back().depth >= entry.depth())
                open.pop_back();
            if (entry.tag() == Tag::Variable || entry.tag() == Tag::FormalParameter)
                _blocks->emplace(entry.offset(), open.back().code);
            if (entry.tag() != Tag::LexicalBlock)
                return false;
            open.push_back({ .depth = entry.depth(), .code = hullOf(entry, open.back().code) });
            return true;
        });
    }
    auto const found = _blocks->find(variable.offset());
    return found != _blocks->end() ? found->second : hullOf(_frame->scope, Everything);
}

Value VariableReader::valueOf(dwarf::Entry const& variable, Origin origin)
{
    auto const& types = _context->types;
    auto name = _frame.has_value() ? shownName(nameOf(declarationOf(variable)))
                                   : types.names().variableName(variable);
    auto const type = types.typeOf(variable, origin);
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

Value VariableReader::enumeratorOf(dwarf::Entry const& enumerator, ReachedType const& enumeration) const
{
    auto const type = _context->types.of(enumeration.entry, enumeration.origin);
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
