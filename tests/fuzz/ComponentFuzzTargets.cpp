// SPDX-License-Identifier: Apache-2.0
#include "ComponentFuzzTargets.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/binary/Encoder.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/canonical/testing/GuestDoubles.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/text/ComponentReader.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/ModuleReader.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::fuzz::component
{

namespace
{

    using isoline::component::ComponentFeatureSet;
    using isoline::component::ComponentLimits;
    using isoline::component::binary::CoreValueKind;
    using isoline::component::binary::decodeComponent;
    using isoline::component::binary::encodeComponent;
    using isoline::component::canonical::computeLayouts;
    using isoline::component::canonical::FlatShape;
    using isoline::component::canonical::LayoutTable;
    using isoline::component::canonical::LiftContext;
    using isoline::component::canonical::liftFlat;
    using isoline::component::canonical::LiveBytesBudget;
    using isoline::component::canonical::lowerFlat;
    using isoline::component::canonical::MaxFlatParams;
    using isoline::component::canonical::PointerType;
    using isoline::component::canonical::pointerTypeRow;
    using isoline::component::canonical::ScratchPool;
    using isoline::component::canonical::StringEncoding;
    using isoline::component::canonical::ValueView;
    using isoline::component::canonical::testing::FakeGuestMemory;
    using isoline::component::canonical::testing::FakeGuestMemoryOptions;
    using isoline::component::canonical::testing::FakeHandleOps;
    using isoline::component::types::DefinedType;
    using isoline::component::types::SharedName;
    using isoline::component::types::TypeArena;
    using isoline::component::types::TypeId;
    using isoline::component::types::ValueKind;

    /// The budget a lifted input is charged to: small, so a length that lies is refused cheaply.
    constexpr auto LiftBudget = uint64_t { 1 } << 20;

    /// The most bytes of an input that become guest memory.
    constexpr auto MaxMemoryBytes = std::size_t { 1 } << 16;

    /// Where the memory a lift lowers into hands out its blocks: past what a seed's pointers name.
    constexpr auto LoweredHeapStart = uint32_t { 1024 };

    /// The bit of an input's second byte that selects a 64-bit memory (🐘); its other bits choose the
    /// encoding.
    constexpr auto Memory64Bit = uint8_t { 0x80 };

    /// The string encodings an input's second byte chooses among.
    constexpr auto Encodings = std::to_array<StringEncoding>({
        StringEncoding::Utf8,
        StringEncoding::Utf16,
        StringEncoding::Latin1Utf16,
    });

    /// The fixed types the lift target lifts, and the signatures it lifts them as: built once, in one arena.
    class LiftTypes
    {
      public:
        LiftTypes(): _arena { ComponentLimits {} }
        {
            auto const u8 = primitive(ValueKind::U8);
            auto const u16 = primitive(ValueKind::U16);
            auto const u32 = primitive(ValueKind::U32);
            auto const s64 = primitive(ValueKind::S64);
            auto const f32 = primitive(ValueKind::F32);
            auto const f64 = primitive(ValueKind::F64);
            auto const character = primitive(ValueKind::Char);
            auto const boolean = primitive(ValueKind::Bool);
            auto const string = primitive(ValueKind::String);
            auto const bytes = compound(ValueKind::List, { u8 });
            auto const strings = compound(ValueKind::List, { string });
            auto const record = labelled(ValueKind::Record, { "a", "b", "c" }, { u32, string, f64 });
            auto const variant =
                labelled(ValueKind::Variant, { "x", "y", "z" }, { u8, string, std::nullopt });
            auto const words = compound(ValueKind::List, { u32 });
            auto const option = compound(ValueKind::Option, { words });
            auto const result = compound(ValueKind::Result, { string, u16 });
            auto const records = compound(ValueKind::List, { record });
            auto const tuple = compound(ValueKind::Tuple, { character, records });
            auto const flags =
                labelled(ValueKind::Flags, { "a", "b", "c", "d", "e", "f", "g", "h", "i" }, {});
            auto const enumeration = labelled(ValueKind::Enum, { "p", "q", "r" }, {});
            auto const variants = compound(ValueKind::List, { variant });
            auto const nested = compound(ValueKind::List, { variants });
            auto const map = compound(ValueKind::Map, { string, option });
            auto const halves = fixedList(u16, 3);
            auto const fixedBytes = fixedList(u8, 2);
            auto const named = compound(ValueKind::Tuple, { string, fixedBytes });
            _signatures = {
                { u8, u16, u32, s64, f32, f64, character, boolean },
                { string },
                { bytes, strings },
                { record, variant },
                { option, result, tuple },
                { flags, enumeration, nested },
                { map },
                // Seventeen core values: the parameters spill to a tuple in memory, one pointer naming it.
                { record, record, record, record, record, record },
                // Fixed-length lists (🔧): flat element by element.
                { halves },
                { named },
            };
            auto layouts = computeLayouts(_arena);
            if (!layouts)
                std::abort(); // the table above has a layout for every type
            _layouts.emplace(std::move(*layouts));
        }

        /// The signature @p selector chooses, modulo their number.
        [[nodiscard]] std::span<TypeId const> signature(uint8_t selector) const noexcept
        {
            return _signatures[selector % _signatures.size()];
        }

        [[nodiscard]] TypeArena const& arena() const noexcept { return _arena; }
        [[nodiscard]] LayoutTable const& layouts() const noexcept { return *_layouts; }

      private:
        [[nodiscard]] TypeId primitive(ValueKind kind) const noexcept { return _arena.primitive(kind); }

        [[nodiscard]] TypeId intern(DefinedType type)
        {
            auto const id = _arena.intern(std::move(type));
            if (!id)
                std::abort(); // the table above is far within every type cap
            return *id;
        }

        [[nodiscard]] TypeId compound(ValueKind kind, std::vector<std::optional<TypeId>> children)
        {
            return intern(DefinedType { .kind = kind, .children = std::move(children) });
        }

        [[nodiscard]] TypeId fixedList(TypeId element, uint32_t length)
        {
            return intern(
                DefinedType { .kind = ValueKind::FixedList, .children = { element }, .length = length });
        }

        [[nodiscard]] TypeId labelled(ValueKind kind,
                                      std::vector<char const*> const& names,
                                      std::vector<std::optional<TypeId>> children)
        {
            auto labels = std::vector<SharedName> {};
            for (auto const* name: names)
                labels.emplace_back(name);
            return intern(
                DefinedType { .kind = kind, .children = std::move(children), .labels = std::move(labels) });
        }

        TypeArena _arena;
        std::optional<LayoutTable> _layouts {};
        std::vector<std::vector<TypeId>> _signatures {};
    };

    /// The lift target's types: built at the first input.
    [[nodiscard]] LiftTypes const& liftTypes()
    {
        static auto const types = LiftTypes {};
        return types;
    }

    /// Reads input bytes in order, giving zeros once they run out.
    class InputReader
    {
      public:
        explicit InputReader(std::span<std::byte const> input) noexcept: _input { input } {}

        /// The next byte.
        [[nodiscard]] uint8_t byte() noexcept
        {
            if (_input.empty())
                return 0;
            auto const value = std::to_integer<uint8_t>(_input.front());
            _input = _input.subspan(1);
            return value;
        }

        /// The next eight bytes, little-endian.
        [[nodiscard]] uint64_t word() noexcept
        {
            auto value = uint64_t { 0 };
            for (auto const shift: std::views::iota(0, 8))
                value |= uint64_t { byte() } << (shift * 8);
            return value;
        }

        /// What is left.
        [[nodiscard]] std::span<std::byte const> rest() const noexcept { return _input; }

      private:
        std::span<std::byte const> _input;
    };

    /// The core value of @p kind @p bits make: cut to its width.
    [[nodiscard]] isoline::runtime::Value coreValue(CoreValueKind kind, uint64_t bits) noexcept
    {
        switch (kind)
        {
            case CoreValueKind::I32: return isoline::runtime::I32 { .bits = static_cast<uint32_t>(bits) };
            case CoreValueKind::I64: return isoline::runtime::I64 { .bits = bits };
            case CoreValueKind::F32: return isoline::runtime::F32 { .bits = static_cast<uint32_t>(bits) };
            case CoreValueKind::F64: return isoline::runtime::F64 { .bits = bits };
        }
        return isoline::runtime::I32 {};
    }

    /// The core value kinds @p types flatten to under @p pointer, as liftFlat() takes them: their
    /// flattenings joined, or one pointer of @p pointer when they pass MaxFlatParams.
    [[nodiscard]] std::vector<CoreValueKind> flatKinds(LayoutTable const& layouts,
                                                       std::span<TypeId const> types,
                                                       PointerType pointer)
    {
        auto kinds = std::vector<CoreValueKind> {};
        for (auto const type: types)
        {
            auto const& layout = layouts[type];
            if (flatShapeOf(layout, pointer) != FlatShape::Fits)
                return { pointerTypeRow(pointer).flat };
            auto const flat = flattening(layout, pointer);
            kinds.insert(kinds.end(), flat.begin(), flat.end());
        }
        if (kinds.size() > MaxFlatParams)
            return { pointerTypeRow(pointer).flat };
        return kinds;
    }

    /// One side of a lift or a lower: a memory, an empty handle table, a scratch pool and a budget.
    struct LiftSide
    {
        explicit LiftSide(FakeGuestMemoryOptions options): memory { std::move(options) } {}

        /// A context over this side, in @p encoding, with a memory of @p pointer.
        [[nodiscard]] LiftContext context(StringEncoding encoding, PointerType pointer)
        {
            auto const& types = liftTypes();
            return LiftContext { .arena = types.arena(),
                                 .layouts = types.layouts().all(),
                                 .memory = &memory,
                                 .encoding = encoding,
                                 .budget = budget,
                                 .handles = handles,
                                 .scratch = scratch,
                                 .pointer = pointer };
        }

        FakeGuestMemory memory;
        FakeHandleOps handles {};
        ScratchPool scratch {};
        std::shared_ptr<LiveBytesBudget> budget = std::make_shared<LiveBytesBudget>(LiftBudget);
    };

    /// Whether @p lhs and @p rhs hold equal roots.
    [[nodiscard]] bool equalRoots(isoline::component::canonical::Values const& lhs,
                                  isoline::component::canonical::Values const& rhs)
    {
        if (lhs.rootCount() != rhs.rootCount())
            return false;
        return std::ranges::all_of(
            std::views::iota(std::size_t { 0 }, lhs.rootCount()), [&](std::size_t index) {
                return isoline::component::canonical::equal(lhs.root(index), rhs.root(index));
            });
    }

    /// Every root of @p values.
    [[nodiscard]] std::vector<ValueView> rootsOf(isoline::component::canonical::Values const& values)
    {
        auto roots = std::vector<ValueView> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, values.rootCount()))
            roots.push_back(values.root(index));
        return roots;
    }

    /// Lifts @p signature from @p flat on @p source; when it lifts, checks its charge, lowers it into
    /// @p destination's memory and lifts it back, which must give equal values. The values are destroyed when
    /// it returns, so their sides' budgets can be checked to be empty.
    /// @return Nothing, or the oracle it broke.
    [[nodiscard]] std::expected<void, std::string> liftRoundTrip(
        LiftSide& source,
        LiftSide& destination,
        std::span<TypeId const> signature,
        std::span<isoline::runtime::Value const> flat,
        StringEncoding encoding,
        PointerType pointer)
    {
        auto sourceContext = source.context(encoding, pointer);
        auto const values = liftFlat(sourceContext, signature, flat, MaxFlatParams);
        if (!values)
            return {};
        if (values->hostBytes() != source.budget->live())
            return std::unexpected { std::format("the values hold {} bytes, the budget charged {}",
                                                 values->hostBytes(),
                                                 source.budget->live()) };
        auto destinationContext = destination.context(encoding, pointer);
        auto const roots = rootsOf(*values);
        auto const lowered = lowerFlat(destinationContext, signature, roots, MaxFlatParams, std::nullopt);
        if (!lowered)
            return std::unexpected { std::format("lifted values do not lower: {}",
                                                 lowered.error().message()) };
        auto const relifted = liftFlat(destinationContext, signature, *lowered, MaxFlatParams);
        if (!relifted)
            return std::unexpected { std::format("lowered values do not lift back: {}",
                                                 relifted.error().message()) };
        if (!equalRoots(*values, *relifted))
            return std::unexpected { std::string { "values lowered and lifted back differ" } };
        return {};
    }

    /// Whether @p source is one component's binary form, `(component binary "…"*)`: which compiles to its
    /// bytes as they are, decoded by no one, as wasm-tools compiles it (component::text::compileComponent),
    /// so that the decoder, not the text, reports what is wrong with them. The decode target covers such
    /// bytes.
    [[nodiscard]] bool isBinaryForm(std::string_view source)
    {
        auto const tree = isoline::text::parseSExpressions(source, isoline::text::TextLimits {});
        if (!tree)
            return false;
        auto const form = isoline::text::firstTopLevelNode(*tree);
        return form != isoline::text::NoNode
               && isoline::component::text::binaryKeywordOf(*tree, form).has_value();
    }

    /// Whether @p bytes are a component's preamble rather than a core module's: its layer field is 1.
    [[nodiscard]] bool isComponent(std::span<std::byte const> bytes) noexcept
    {
        return bytes.size() >= 8 && bytes[6] == std::byte { 0x01 } && bytes[7] == std::byte { 0x00 };
    }

    /// Decodes @p bytes and encodes them back, the oracle both decode and text hold: the encoding must
    /// decode, to an encoding equal to it.
    /// @return The first encoding, or the finding.
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> encodedFixedPoint(
        isoline::component::binary::ComponentPool const& pool, ComponentFeatureSet features)
    {
        auto encoded = encodeComponent(pool);
        auto const again = decodeComponent(encoded, features, ComponentLimits {});
        if (!again)
            return std::unexpected { std::format("the encoding of a decoded component does not decode: {}",
                                                 isoline::component::binary::specMessage(again.error())) };
        if (encodeComponent(*again) != encoded)
            return std::unexpected { std::string {
                "the encoding of a decoded component is not a fixed point" } };
        return encoded;
    }

} // namespace

std::expected<void, std::string> runDecode(std::span<std::byte const> input)
{
    auto const features = ComponentFeatureSet::wasi03();
    auto pool = decodeComponent(input, features, ComponentLimits {});
    if (!pool)
        return {};
    if (auto const fixed = encodedFixedPoint(*pool, features); !fixed)
        return std::unexpected { fixed.error() };
    auto coreModules = isoline::component::validate::testing::CoreModuleValidator {};
    auto const validated = isoline::component::validate::validateComponent(
        std::move(*pool), features, ComponentLimits {}, coreModules);
    if (!validated)
        return {};
    auto const plans = isoline::component::runtime::buildPlans(**validated);
    if (plans.plans.size() != (*validated)->pool.components.size())
        return std::unexpected { std::format(
            "{} plans for {} components", plans.plans.size(), (*validated)->pool.components.size()) };
    return {};
}

std::expected<void, std::string> runLift(std::span<std::byte const> input)
{
    auto const& types = liftTypes();
    auto reader = InputReader { input };
    auto const signature = types.signature(reader.byte());
    auto const options = reader.byte();
    auto const encoding = Encodings[(options & ~Memory64Bit) % Encodings.size()];
    auto const pointer = (options & Memory64Bit) != 0 ? PointerType::I64 : PointerType::I32;
    auto words = std::array<uint64_t, MaxFlatParams> {};
    for (auto& word: words)
        word = reader.word();
    auto const memoryBytes = reader.rest().first(std::min(reader.rest().size(), MaxMemoryBytes));

    auto source =
        LiftSide { FakeGuestMemoryOptions { .size = std::max(memoryBytes.size(), std::size_t { 64 }) } };
    if (!source.memory.write(0, memoryBytes))
        return std::unexpected { std::string { "the fuzzed memory could not be written" } };
    auto flat = std::vector<isoline::runtime::Value> {};
    auto const kinds = flatKinds(types.layouts(), signature, pointer);
    for (auto const index: std::views::iota(std::size_t { 0 }, kinds.size()))
        flat.push_back(coreValue(kinds[index], words[index]));

    auto destination = LiftSide { FakeGuestMemoryOptions { .size = 64, .heapStart = LoweredHeapStart } };
    if (auto const roundTrip = liftRoundTrip(source, destination, signature, flat, encoding, pointer);
        !roundTrip)
        return roundTrip;
    if (source.budget->live() != 0 || destination.budget->live() != 0)
        return std::unexpected { std::format("destroyed values keep {} and {} bytes charged",
                                             source.budget->live(),
                                             destination.budget->live()) };
    return {};
}

std::vector<std::string_view> componentForms(std::string_view script)
{
    auto forms = std::vector<std::string_view> {};
    auto const tree = isoline::text::parseSExpressions(script, isoline::text::TextLimits {});
    if (!tree)
        return forms;
    auto const isComponentForm = [&](isoline::text::NodeId node) {
        return isoline::text::headKeyword(*tree, node) == "component";
    };
    for (auto const command: tree->significantTopLevel())
    {
        if (isComponentForm(command))
            forms.push_back(tree->sourceOf(command));
        else if (tree->nodes()[command].kind == isoline::text::NodeKind::List)
            for (auto const argument: tree->significantChildren(command))
                if (isComponentForm(argument))
                    forms.push_back(tree->sourceOf(argument));
    }
    return forms;
}

std::expected<void, std::string> runText(std::span<std::byte const> input)
{
    auto const source = std::string_view { reinterpret_cast<char const*>(input.data()), input.size() };
    auto const compiled =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!compiled || !isComponent(*compiled) || isBinaryForm(source))
        return {};
    auto const features = isoline::component::text::everyComponentFeature();
    auto const pool = decodeComponent(*compiled, features, ComponentLimits {});
    if (!pool)
        return std::unexpected { std::format("a component the text compiles to does not decode: {}",
                                             isoline::component::binary::specMessage(pool.error())) };
    if (encodeComponent(*pool) != *compiled)
        return std::unexpected { std::string {
            "a component the text compiles to does not encode back to itself" } };
    return {};
}

} // namespace isoline::fuzz::component
