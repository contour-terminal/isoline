// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/WasmSymbols.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>
#include <isoline/symbols/detail/Characters.hpp>
#include <isoline/symbols/detail/Entries.hpp>
#include <isoline/symbols/detail/QualifiedName.hpp>
#include <isoline/symbols/detail/Scalar.hpp>
#include <isoline/symbols/detail/Wide.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::symbols
{

namespace
{
    using detail::Signedness;
    using detail::Wide;

    /// How a value of the machine is shown.
    enum class Form : uint8_t
    {
        Whole,     ///< A whole number.
        Real,      ///< A real number.
        Vector,    ///< 128 bits.
        Reference, ///< A reference, by its text alone.
    };

    /// A row of KindTable.
    struct KindRow
    {
        WasmValueKind kind;    ///< The kind this row describes; equal to the row's index.
        std::string_view type; ///< The type of an operand of that kind, as the text format writes it.
        Form form;             ///< How its value is shown.
        std::string_view text; ///< That of a reference.
    };

    /// Every kind of value, one row per WasmValueKind enumerator, in enumerator order.
    constexpr auto KindTable = std::to_array<KindRow>({
        { .kind = WasmValueKind::I32, .type = "i32", .form = Form::Whole, .text = "" },
        { .kind = WasmValueKind::I64, .type = "i64", .form = Form::Whole, .text = "" },
        { .kind = WasmValueKind::F32, .type = "f32", .form = Form::Real, .text = "" },
        { .kind = WasmValueKind::F64, .type = "f64", .form = Form::Real, .text = "" },
        { .kind = WasmValueKind::V128, .type = "v128", .form = Form::Vector, .text = "" },
        // Of which hierarchy a null operand is, its value does not say.
        { .kind = WasmValueKind::Null, .type = "ref", .form = Form::Reference, .text = "null" },
        { .kind = WasmValueKind::Function,
          .type = "(ref func)",
          .form = Form::Reference,
          .text = "function" },
        { .kind = WasmValueKind::Host,
          .type = "(ref extern)",
          .form = Form::Reference,
          .text = "host object" },
        { .kind = WasmValueKind::Exception,
          .type = "(ref exn)",
          .form = Form::Reference,
          .text = "exception" },
        { .kind = WasmValueKind::Struct, .type = "(ref struct)", .form = Form::Reference, .text = "struct" },
        { .kind = WasmValueKind::Array, .type = "(ref array)", .form = Form::Reference, .text = "array" },
        { .kind = WasmValueKind::I31, .type = "(ref i31)", .form = Form::Reference, .text = "i31" },
    });

    static_assert(KindTable.size() == static_cast<std::size_t>(std::to_underlying(LastWasmValueKind)) + 1
                      && std::ranges::adjacent_find(KindTable, std::ranges::greater_equal {}, &KindRow::kind)
                             == KindTable.end(),
                  "KindTable must hold one row per WasmValueKind, at the index of its enumerator");

    [[nodiscard]] KindRow const& rowOf(WasmValueKind kind)
    {
        return KindTable.at(std::to_underlying(kind));
    }

    /// A row of SpaceTable.
    struct SpaceRow
    {
        WasmSpace space;        ///< The space this row describes; equal to the row's index.
        std::string_view name;  ///< What a value there is called, before its number.
        std::string_view scope; ///< The name of its scope.
        ScopeKind kind;         ///< What that is.
    };

    /// The spaces, one row per WasmSpace enumerator, in enumerator order.
    constexpr auto SpaceTable = std::to_array<SpaceRow>({
        { .space = WasmSpace::Local, .name = "local", .scope = "Locals", .kind = ScopeKind::Locals },
        { .space = WasmSpace::Global, .name = "global", .scope = "Globals", .kind = ScopeKind::Statics },
        { .space = WasmSpace::Operand, .name = "operand", .scope = "Operands", .kind = ScopeKind::Other },
    });

    static_assert(std::ranges::adjacent_find(SpaceTable, std::ranges::greater_equal {}, &SpaceRow::space)
                      == SpaceTable.end(),
                  "SpaceTable must hold the spaces in the order of their enumerators");

    /// A row of EndTable.
    struct EndRow
    {
        WasmValuesEnd end; ///< The end this row describes; equal to the row's index.
        WalkEnd shown;     ///< The same of a page of variables.
    };

    /// Why values end, one row per WasmValuesEnd enumerator, in enumerator order.
    constexpr auto EndTable = std::to_array<EndRow>({
        { .end = WasmValuesEnd::NotReadable, .shown = WalkEnd::NotReadable },
        { .end = WasmValuesEnd::Complete, .shown = WalkEnd::Complete },
        { .end = WasmValuesEnd::More, .shown = WalkEnd::PageFull },
    });

    static_assert(std::ranges::adjacent_find(EndTable, std::ranges::greater_equal {}, &EndRow::end)
                      == EndTable.end(),
                  "EndTable must hold the ends in the order of their enumerators");

    /// The most memory that the names of one stack take, about: a recursion may be deep and its name long.
    constexpr auto MostNameBytes = std::size_t { 16 } << 20U;

    /// What a name that the module gives is called by: the function's number.
    [[nodiscard]] std::string numbered(uint32_t function)
    {
        return std::format("function{}", function);
    }

    /// What a NaN is shown as, before its bits.
    constexpr auto NotANumber = std::string_view { "nan" };

    /// Whether the text of a real number is that of a NaN, whatever its sign.
    [[nodiscard]] bool isNotANumber(std::string_view text)
    {
        return text.ends_with(NotANumber);
    }

    /// The text of a real number, of a NaN with its bits, of which the sign is one.
    [[nodiscard]] std::string realText(uint32_t count, Wide const& bits)
    {
        auto text = detail::realNumberText(count, bits).value_or("not available");
        return isNotANumber(text) ? std::format("{} 0x{:x}", NotANumber, bits.low) : text;
    }

    /// Reads what realText() gives, or another way to write a real number.
    [[nodiscard]] std::expected<Wide, SymbolError> parseReal(std::string_view text, uint32_t count)
    {
        auto const prefix = std::format("{} ", NotANumber);
        if (!text.starts_with(prefix))
            return detail::parseRealNumber(text, count);
        return detail::parseWholeNumber(text.substr(prefix.size()), count, Signedness::Unsigned)
            .and_then([count](Wide const& bits) -> std::expected<Wide, SymbolError> {
                if (!isNotANumber(detail::realNumberText(count, bits).value_or("")))
                    return std::unexpected { SymbolError { .code = SymbolErrorCode::OutOfRange } };
                return bits;
            });
    }

    /// The number a value is; nothing for a vector and a reference.
    [[nodiscard]] std::optional<AnyNumber> numberOf(WasmValue const& value)
    {
        auto const bits = Wide::of(value.bits.bytes).low;
        switch (value.kind)
        {
            case WasmValueKind::I32: return static_cast<int32_t>(static_cast<uint32_t>(bits));
            case WasmValueKind::I64: return static_cast<int64_t>(bits);
            case WasmValueKind::F32: return std::bit_cast<float>(static_cast<uint32_t>(bits));
            case WasmValueKind::F64: return std::bit_cast<double>(bits);
            default: return std::nullopt;
        }
    }

    /// The number in a name such as `local12`.
    /// @param prefix What stands before it.
    /// @return It; nothing for another name, also one that writes the number in another way.
    [[nodiscard]] std::optional<uint32_t> numberIn(std::string_view name, std::string_view prefix)
    {
        if (!name.starts_with(prefix))
            return std::nullopt;
        auto const number = Wide::parse(name.substr(prefix.size()), 10);
        if (!number.has_value() || number->high != 0 || number->low > std::numeric_limits<uint32_t>::max()
            || name != std::format("{}{}", prefix, number->low))
            return std::nullopt;
        return static_cast<uint32_t>(number->low);
    }

    [[nodiscard]] std::string textOf(WasmValue const& value)
    {
        auto const& row = rowOf(value.kind);
        auto const bits = Wide::of(value.bits.bytes);
        auto const count = uint32_t { value.bits.size } * 8;
        switch (row.form)
        {
            case Form::Whole: return bits.extended(count, Signedness::Signed).decimal(Signedness::Signed);
            case Form::Real: return realText(count, bits);
            case Form::Vector: return std::format("0x{:016x}{:016x}", bits.high, bits.low);
            case Form::Reference: break;
        }
        return std::string { row.text };
    }

    /// The bits of a text for a value.
    /// @param old The value it is to be written to.
    [[nodiscard]] std::expected<Wide, SymbolError> parse(WasmValue const& old, std::string_view text)
    {
        auto const count = uint32_t { old.bits.size } * 8;
        switch (rowOf(old.kind).form)
        {
            case Form::Whole:
                // The machine does not say whether there is a sign.
                return detail::parseWholeNumber(text, count, Signedness::Signed).or_else([&](auto const&) {
                    return detail::parseWholeNumber(text, count, Signedness::Unsigned);
                });
            case Form::Real: return parseReal(text, count);
            case Form::Vector: return detail::parseWholeNumber(text, count, Signedness::Unsigned);
            case Form::Reference: break;
        }
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable } };
    }

    /// Values that were read together, one behind the other.
    struct Page
    {
        IGuest* guest = nullptr;          ///< What they are of.
        WasmSpace space {};               ///< Where they are.
        uint32_t first = 0;               ///< The number of the first one.
        std::vector<WasmValue> values {}; ///< Those that could be read.
    };

    /// A local, an operand or a global.
    class MachineValue final: public IValue
    {
      public:
        /// @param page What it was read with.
        /// @param index Its number, from Page::first on.
        /// @param type Its declared type; empty for an operand.
        MachineValue(std::shared_ptr<Page> page, uint32_t index, std::string type):
            _page { std::move(page) }, _index { index }, _type { std::move(type) }
        {
        }

        [[nodiscard]] std::string name() const override
        {
            return std::format("{}{}", SpaceTable.at(std::to_underlying(_page->space)).name, _index);
        }

        [[nodiscard]] std::string typeName() const override
        {
            if (!_type.empty())
                return _type;
            auto const value = read();
            return value.has_value() ? std::string { rowOf(value->kind).type } : std::string {};
        }

        [[nodiscard]] std::string text() override
        {
            return read().transform(textOf).value_or("not available");
        }

        [[nodiscard]] std::optional<AnyNumber> number() override { return read().and_then(numberOf); }

        [[nodiscard]] ChildCount childCount() override { return 0; }
        [[nodiscard]] Children children(uint64_t /*first*/, uint32_t /*count*/) override { return {}; }
        [[nodiscard]] std::optional<Value> raw() override { return std::nullopt; }

        [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) override
        {
            auto const notWritable = std::unexpected { SymbolError { .code = SymbolErrorCode::NotWritable } };
            auto const old = read();
            // An operand is refused whatever the text is.
            if (!old.has_value() || _page->space == WasmSpace::Operand)
                return notWritable;
            return parse(*old, text).and_then([&](Wide const& bits) -> std::expected<void, SymbolError> {
                auto const changed = WasmBits { .bytes = bits.bytes(), .size = old->bits.size };
                if (!_page->guest->writeWasm(_page->space, _index, changed).has_value())
                    return notWritable;
                readAgain();
                return {};
            });
        }

      private:
        /// Its value; nothing where it could not be read.
        [[nodiscard]] std::optional<WasmValue> read() const
        {
            auto const at = _index - _page->first;
            return at < _page->values.size() ? std::optional { _page->values[at] } : std::nullopt;
        }

        /// Brings its value in the page up to date. It has one there.
        void readAgain()
        {
            auto const now = _page->guest->wasmValues(_page->space, _index, 1);
            if (!now.values.empty())
                _page->values[_index - _page->first] = now.values.front();
        }

        std::shared_ptr<Page> _page;
        uint32_t _index;
        std::string _type;
    };

    /// The function a frame of this source is in; nothing for one without.
    [[nodiscard]] std::optional<uint32_t> functionOf(LogicalFrame const& frame)
    {
        // The token counts from 1, so that one of no function is none of the first.
        return frame.token.first == 0 || frame.token.first > std::numeric_limits<uint32_t>::max()
                   ? std::nullopt
                   : std::optional { static_cast<uint32_t>(frame.token.first - 1) };
    }

} // namespace

WasmSymbols::WasmSymbols(debug::CodeMap map): _map { std::move(map) }
{
    auto const& module = _map.module();
    for (auto const& import: module.imports)
        if (import.kind == binary::ExternKind::Global)
            _globals.push_back(import.global);
    for (auto const& global: module.globals)
        _globals.push_back(global.type);
    auto const imported =
        std::ranges::find(module.imports, binary::ExternKind::Memory, &binary::Import::kind);
    auto memory = std::optional<binary::MemoryType> {};
    if (imported != module.imports.end())
        memory = imported->memory;
    else if (!module.memories.empty())
        memory = module.memories.front();
    if (memory.has_value() && memory->limits.addressType == binary::AddressType::I64)
        _addressBits = 64;
}

WasmSymbols::~WasmSymbols() = default;

std::string WasmSymbols::nameOf(uint32_t function) const
{
    auto const name = _map.functionName(function);
    return name.has_value() && name->size() <= detail::LongestName ? detail::shownName(*name)
                                                                   : numbered(function);
}

uint32_t WasmSymbols::localCount(uint32_t function) const
{
    auto const code = _map.codeOf(function);
    if (!code.has_value())
        return 0;
    auto const& body = code->get();
    return static_cast<uint32_t>(_map.module().funcType(body.typeIndex).params.size()) + body.localCount;
}

std::string WasmSymbols::typeOf(WasmSpace space, uint32_t function, uint32_t index) const
{
    auto type = std::optional<binary::ValueType> {};
    if (space == WasmSpace::Global && index < _globals.size())
        type = _globals[index].type;
    if (auto const code = _map.codeOf(function); space == WasmSpace::Local && code.has_value())
    {
        auto const& body = code->get();
        auto const& parameters = _map.module().funcType(body.typeIndex).params;
        type = index < parameters.size()
                   ? std::optional { parameters[index] }
                   : binary::localType(body, index - static_cast<uint32_t>(parameters.size()));
    }
    return type.has_value() ? validate::typeText(type) : std::string {};
}

std::vector<std::expected<BreakpointPlaces, SymbolError>> WasmSymbols::placesOf(
    std::string_view /*path*/, std::span<uint32_t const> lines)
{
    return { lines.size(), std::unexpected { SymbolError { .code = SymbolErrorCode::NoDebugInformation } } };
}

std::expected<std::vector<SourcePosition>, SymbolError> WasmSymbols::linesWithCode(std::string_view /*path*/,
                                                                                   uint32_t /*firstLine*/,
                                                                                   uint32_t /*lastLine*/)
{
    return std::unexpected { SymbolError { .code = SymbolErrorCode::NoDebugInformation } };
}

std::expected<BreakpointPlaces, SymbolError> WasmSymbols::placesOfFunction(std::string_view name)
{
    auto const& module = _map.module();
    auto const imported = static_cast<uint32_t>(module.importedCount(binary::ExternKind::Func));
    auto const wanted = detail::QualifiedName { name };
    auto result = BreakpointPlaces {};
    for (auto const function:
         std::views::iota(imported, imported + static_cast<uint32_t>(module.code.size())))
    {
        auto const shown = nameOf(function);
        if (shown != name && !wanted.fits(detail::QualifiedName { shown }))
            continue;
        // Never dead code, so that the debugger can always stop there.
        result.places.push_back({ .location = _map.locationOf(function, 0).value() });
    }
    if (result.places.empty())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFunction } };
    return result;
}

std::optional<SourcePosition> WasmSymbols::positionOf(debug::CodeLocation const& /*where*/)
{
    return std::nullopt;
}

std::vector<LogicalFrame> WasmSymbols::stack(IStack& physical)
{
    auto names = std::map<uint32_t, std::string> {};
    auto bytesLeft = MostNameBytes;
    // Once a name did not fit, no other is made: a module may have more of them than fit into memory.
    auto const nameOnce = [&](uint32_t function) {
        if (bytesLeft == 0)
            return numbered(function);
        auto const [name, isNew] = names.try_emplace(function);
        if (isNew)
            name->second = nameOf(function);
        auto const fits = name->second.size() <= bytesLeft;
        bytesLeft = fits ? bytesLeft - name->second.size() : 0;
        return fits ? name->second : numbered(function);
    };
    auto frames = std::vector<LogicalFrame> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, physical.count()))
    {
        auto& frame = frames.emplace_back();
        frame.physicalFrame = index;
        auto const where = physical.locationOf(index);
        if (!where.has_value())
            continue;
        auto const body = _map.bodyOf(where->function);
        if (!body.has_value())
            continue;
        frame.function = nameOnce(where->function);
        frame.ranges = { *body };
        frame.token = { .first = uint64_t { where->function } + 1, .second = where->offset };
    }
    return frames;
}

std::optional<debug::OffsetRange> WasmSymbols::prologueAt(debug::CodeLocation const& /*where*/)
{
    return std::nullopt;
}

StepPlan WasmSymbols::stepPlan(LogicalFrame const& /*frame*/,
                               debug::CodeLocation const& /*where*/,
                               debug::ResumeKind kind)
{
    return { .kind = kind };
}

std::optional<StepPlan> WasmSymbols::finishStep(debug::CodeLocation const& where, debug::ResumeKind kind)
{
    // A step in from code with a source goes on until this function calls another or returns.
    auto const body = _map.bodyOf(where.function);
    if (kind != debug::ResumeKind::StepIn || !body.has_value())
        return std::nullopt;
    return StepPlan { .kind = kind, .within = { *body } };
}

std::vector<Scope> WasmSymbols::scopes(LogicalFrame const& frame)
{
    auto const function = functionOf(frame);
    if (!function.has_value() || !_map.bodyOf(*function).has_value())
        return {};
    auto scopes = std::vector<Scope> {};
    auto const add = [&](WasmSpace space) {
        auto const& row = SpaceTable.at(std::to_underlying(space));
        scopes.push_back({ .name = std::string { row.scope },
                           .kind = row.kind,
                           .token = { .first = std::to_underlying(space), .second = *function } });
    };
    if (localCount(*function) > 0)
        add(WasmSpace::Local);
    add(WasmSpace::Operand);
    if (!_globals.empty())
        add(WasmSpace::Global);
    return scopes;
}

Children WasmSymbols::variables(
    LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count)
{
    auto const function = functionOf(frame);
    if (!function.has_value() || scope.token.first >= SpaceTable.size())
        return {};
    auto const space = SpaceTable.at(static_cast<std::size_t>(scope.token.first)).space;
    auto const wanted = std::min(count, MostWasmValues);
    if (first > std::numeric_limits<uint32_t>::max())
        return {};
    auto const begin = static_cast<uint32_t>(first);
    auto read = guest.wasmValues(space, begin, wanted);
    // How many there are of them: the module tells, also where they cannot be read, but of operands the
    // guest.
    auto there = uint64_t { read.values.size() };
    auto result = Children { .values = {}, .end = EndTable.at(std::to_underlying(read.end)).shown };
    if (space != WasmSpace::Operand)
    {
        auto const all = space == WasmSpace::Local ? uint64_t { localCount(*function) } : _globals.size();
        auto const behind = all - std::min(all, first);
        there = std::min<uint64_t>(behind, wanted);
        result.end = behind > wanted ? WalkEnd::PageFull : WalkEnd::Complete;
    }
    auto const page = std::make_shared<Page>(
        Page { .guest = &guest, .space = space, .first = begin, .values = std::move(read.values) });
    for (auto const index: std::views::iota(first, first + there))
    {
        auto const number = static_cast<uint32_t>(index);
        result.values.emplace_back(
            std::make_shared<MachineValue>(page, number, typeOf(space, *function, number)));
    }
    return result;
}

Lookup WasmSymbols::lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest)
{
    for (auto const& scope: scopes(frame))
    {
        auto const number = numberIn(name, SpaceTable.at(static_cast<std::size_t>(scope.token.first)).name);
        if (!number.has_value())
            continue;
        auto const page = variables(frame, scope, guest, *number, 1);
        if (!page.values.empty())
            return { .value = page.values.front() };
        if (page.end == WalkEnd::NotReadable)
            return { .certainty = Certainty::Uncertain,
                     .detail = std::string { WalkEndTable[std::to_underlying(page.end)].message } };
    }
    return {};
}

} // namespace isoline::symbols
