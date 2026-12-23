// SPDX-License-Identifier: Apache-2.0
#include "SpecCheck.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/Subtyping.hpp>

namespace isoline::spectest
{

namespace
{
    using runtime::Value;
    using Pattern = ExpectedValue::Pattern;

    /// The names of the stages, by Stage.
    constexpr auto StageNames = std::to_array<std::string_view>({
        "harness",
        "decode",
        "validate",
        "link",
        "instantiate",
        "execute",
        "exception",
        "custom",
        "malformed custom",
        "pending",
    });
    static_assert(StageNames.size() == static_cast<std::size_t>(Stage::Pending) + 1,
                  "StageNames names every Stage, in enumerator order");

    // A NaN is canonical when, apart from the sign, only the quiet bit is set, and arithmetic when
    // at least the quiet bit is set.
    constexpr auto Abs32 = uint64_t { 0x7fff'ffff };
    constexpr auto Quiet32 = uint64_t { 0x7fc0'0000 };
    constexpr auto Abs64 = uint64_t { 0x7fff'ffff'ffff'ffff };
    constexpr auto Quiet64 = uint64_t { 0x7ff8'0000'0000'0000 };

    /// Whether @p bits, a float of the NaN pattern's width, are a NaN that @p nan allows.
    [[nodiscard]] bool isNan(Pattern nan, uint64_t bits)
    {
        switch (nan)
        {
            case Pattern::CanonicalNan32: return (bits & Abs32) == Quiet32;
            case Pattern::ArithmeticNan32: return (bits & Quiet32) == Quiet32;
            case Pattern::CanonicalNan64: return (bits & Abs64) == Quiet64;
            case Pattern::ArithmeticNan64: return (bits & Quiet64) == Quiet64;
            default: return false;
        }
    }

    /// Lane @p index of @p value, split into lanes of @p width bits.
    [[nodiscard]] uint64_t laneBits(runtime::V128 const& value, unsigned width, std::size_t index)
    {
        auto const offset = index * width;
        auto const word = value.lanes.at(offset / 64) >> (offset % 64);
        return width == 64 ? word : word & ((uint64_t { 1 } << width) - 1);
    }

    /// Whether each lane of @p actual matches its pattern in @p expected.
    [[nodiscard]] bool lanesMatch(ExpectedValue const& expected, Value const& actual)
    {
        auto const* const vector = std::get_if<runtime::V128>(&actual);
        auto const* const exactBits = std::get_if<runtime::V128>(&expected.value);
        if (!vector || !exactBits)
            return false;
        auto const& format = laneFormat(expected.laneShape);
        return std::ranges::all_of(std::views::iota(std::size_t { 0 }, format.count), [&](std::size_t index) {
            auto const lane = laneBits(*vector, format.width, index);
            auto const lanePattern = expected.lanes.at(index);
            return lanePattern == Pattern::Exact ? lane == laneBits(*exactBits, format.width, index)
                                                 : isNan(lanePattern, lane);
        });
    }

    /// The bits of @p actual when it is a @p Float, else nullopt.
    template <typename Float>
    [[nodiscard]] std::optional<uint64_t> floatBits(Value const& actual)
    {
        auto const* const value = std::get_if<Float>(&actual);
        return value ? std::optional<uint64_t> { value->bits } : std::nullopt;
    }

    [[nodiscard]] std::string describeLanes(ExpectedValue const& expected)
    {
        auto const& format = laneFormat(expected.laneShape);
        auto text = std::string { format.prefix };
        auto const* const exactBits = std::get_if<runtime::V128>(&expected.value);
        for (auto const index: std::views::iota(std::size_t { 0 }, format.count))
        {
            if (index != 0)
                text += ',';
            switch (expected.lanes.at(index))
            {
                case Pattern::CanonicalNan32:
                case Pattern::CanonicalNan64: text += "nan:canonical"; break;
                case Pattern::ArithmeticNan32:
                case Pattern::ArithmeticNan64: text += "nan:arithmetic"; break;
                default:
                    text += std::format("{:x}", exactBits ? laneBits(*exactBits, format.width, index) : 0);
                    break;
            }
        }
        return text;
    }

    /// The tokens of @p values, as @p describeOne spells each, separated by @p separator, or "(none)".
    template <typename T, typename Describe>
    [[nodiscard]] std::string joined(std::span<T const> values,
                                     Describe describeOne,
                                     std::string_view separator)
    {
        auto text = std::string {};
        for (auto const& value: values)
        {
            text += text.empty() ? std::string_view {} : separator;
            text += describeOne(value);
        }
        return text.empty() ? std::string { "(none)" } : text;
    }

    [[nodiscard]] std::string describeExpected(ExpectedValue const& expected);

    /// Which pattern heaps (ReferencePatterns) a non-null reference of one kind matches: `(ref)` any non-null
    /// reference but a function's, `(ref.extern)` an externref only. This is stricter than the reference
    /// interpreter, whose run.ml (assert_ref_pat) takes `(ref)` as a wildcard that excludes only function
    /// references (a null matches it too) and lets `(ref.extern)` match any reference: a null, or a reference
    /// of the wrong kind, where a script asserts a non-null reference of a kind is a defect here rather than
    /// a pass, and no script in tests/spec relies on the looser match. A reference matches by its kind as
    /// viewed by its own hierarchy; one viewed by the other (D2) matches as ViewPatternRows says.
    struct ReferencePatternKind
    {
        runtime::RefKind kind;                           ///< The reference kind; equal to the row's index.
        std::span<binary::AbstractHeapType const> heaps; ///< The heaps whose patterns it matches.
    };

    constexpr auto FunctionPatternHeaps = std::to_array({ binary::AbstractHeapType::Func });
    constexpr auto ExternPatternHeaps =
        std::to_array({ binary::AbstractHeapType::Extern, binary::AbstractHeapType::Any });
    constexpr auto ExceptionPatternHeaps =
        std::to_array({ binary::AbstractHeapType::Exn, binary::AbstractHeapType::Any });
    constexpr auto StructPatternHeaps = std::to_array(
        { binary::AbstractHeapType::Struct, binary::AbstractHeapType::Eq, binary::AbstractHeapType::Any });
    constexpr auto ArrayPatternHeaps = std::to_array(
        { binary::AbstractHeapType::Array, binary::AbstractHeapType::Eq, binary::AbstractHeapType::Any });
    constexpr auto I31PatternHeaps = std::to_array(
        { binary::AbstractHeapType::I31, binary::AbstractHeapType::Eq, binary::AbstractHeapType::Any });

    /// Every RefKind's pattern heaps, in enumerator order: a null matches none; a GC kind matches its own
    /// abstract heap, eq and any.
    constexpr auto ReferencePatternKinds = std::to_array<ReferencePatternKind>({
        { .kind = runtime::RefKind::Null, .heaps = {} },
        { .kind = runtime::RefKind::Func, .heaps = FunctionPatternHeaps },
        { .kind = runtime::RefKind::Extern, .heaps = ExternPatternHeaps },
        { .kind = runtime::RefKind::Exn, .heaps = ExceptionPatternHeaps },
        { .kind = runtime::RefKind::Struct, .heaps = StructPatternHeaps },
        { .kind = runtime::RefKind::Array, .heaps = ArrayPatternHeaps },
        { .kind = runtime::RefKind::I31, .heaps = I31PatternHeaps },
    });

    static_assert(meta::firstMisplacedRow<runtime::LastRefKind>(ReferencePatternKinds,
                                                                &ReferencePatternKind::kind)
                      == meta::NoMisplacedRow,
                  "ReferencePatternKinds must hold one row per RefKind, at the index of its enumerator");

    /// The pattern heaps of a reference viewed by a hierarchy not its kind's own (D2), whatever its kind's
    /// row says.
    struct ViewPatternRow
    {
        runtime::RefKind kind;                           ///< The reference kind.
        binary::AbstractHeapType view;                   ///< The top viewing it (Ref::heap.kind).
        std::span<binary::AbstractHeapType const> heaps; ///< The heaps whose patterns it matches.
    };

    constexpr auto InternalizedPatternHeaps = std::to_array({ binary::AbstractHeapType::Any });

    /// Every view of a kind by the other hierarchy: a GC object or an i31 externalized (extern.convert_any)
    /// is an externref, `(ref.extern)`; a host object internalized (any.convert_extern) is an anyref and
    /// nothing below any.
    constexpr auto ViewPatternRows = std::to_array<ViewPatternRow>({
        { .kind = runtime::RefKind::Struct,
          .view = binary::AbstractHeapType::Extern,
          .heaps = ExternPatternHeaps },
        { .kind = runtime::RefKind::Array,
          .view = binary::AbstractHeapType::Extern,
          .heaps = ExternPatternHeaps },
        { .kind = runtime::RefKind::I31,
          .view = binary::AbstractHeapType::Extern,
          .heaps = ExternPatternHeaps },
        { .kind = runtime::RefKind::Extern,
          .view = binary::AbstractHeapType::Any,
          .heaps = InternalizedPatternHeaps },
    });

    /// The pattern heaps the non-null reference @p reference matches: its view's row, else its kind's.
    [[nodiscard]] std::span<binary::AbstractHeapType const> heapsMatchedBy(
        runtime::Ref const& reference) noexcept
    {
        auto const view = std::ranges::find_if(ViewPatternRows, [&](ViewPatternRow const& row) {
            return row.kind == reference.kind && row.view == reference.heap.kind;
        });
        if (view != ViewPatternRows.end())
            return view->heaps;
        return ReferencePatternKinds.at(static_cast<std::size_t>(reference.kind)).heaps;
    }

    /// The top of the hierarchy a reference's heap belongs to. A concrete heap counts as func's: the
    /// harness holds no store to ask a type's composite kind, and until nulls are stored as their
    /// hierarchy's bottom (P20, D2) the only concrete nulls the imported suites return are function
    /// types', as struct and array types reach no suite before the GC spec import.
    [[nodiscard]] binary::AbstractHeapType hierarchyOf(binary::AbstractHeapType heap) noexcept
    {
        return heap == binary::AbstractHeapType::Concrete ? binary::AbstractHeapType::Func
                                                          : validate::topOf(heap);
    }

    /// The token of the hierarchy whose top is @p top, as a reference's token names it.
    [[nodiscard]] std::string_view heapToken(binary::AbstractHeapType top)
    {
        switch (top)
        {
            case binary::AbstractHeapType::Extern: return "extern";
            case binary::AbstractHeapType::Exn: return "exn";
            case binary::AbstractHeapType::Any: return "any";
            default: return "func";
        }
    }

    [[nodiscard]] std::string describeEither(ExpectedValue const& expected)
    {
        return std::format(
            "either({})",
            joined(std::span<ExpectedValue const> { expected.alternatives }, describeExpected, ";"));
    }

    [[nodiscard]] std::string describeExpected(ExpectedValue const& expected)
    {
        switch (expected.pattern)
        {
            case Pattern::Exact: return spectest::describe(expected.value);
            case Pattern::CanonicalNan32: return "f32:nan:canonical";
            case Pattern::ArithmeticNan32: return "f32:nan:arithmetic";
            case Pattern::CanonicalNan64: return "f64:nan:canonical";
            case Pattern::ArithmeticNan64: return "f64:nan:arithmetic";
            case Pattern::AnyFunctionRef:
            case Pattern::AnyExternRef:
            case Pattern::AnyExceptionRef:
            case Pattern::AnyRef:
            case Pattern::AnyEqRef:
            case Pattern::AnyI31Ref:
            case Pattern::AnyStructRef:
            case Pattern::AnyArrayRef: {
                // Every reference pattern has its row; GCC 14's -O3 inlining sees the lookup's null path, so
                // it is handled rather than dereferenced.
                auto const* const row = referencePatternOf(expected.pattern);
                return row != nullptr ? std::string { row->keyword } : std::string { "ref" };
            }
            case Pattern::AnyNullRef: return "ref.null";
            case Pattern::Lanes: return describeLanes(expected);
            case Pattern::Either: return describeEither(expected);
        }
        return "?";
    }

} // namespace

std::string_view stageName(Stage stage)
{
    return StageNames.at(static_cast<std::size_t>(stage));
}

std::optional<std::string> pendingReason(std::string_view engine)
{
    auto const row = std::ranges::find(PendingRows, engine, &PendingRow::engine);
    if (row == PendingRows.end())
        return std::nullopt;
    return std::format("pending: {} ({})", row->engine, row->task);
}

bool matches(ExpectedValue const& expected, Value const& actual)
{
    auto const* const actualRef = std::get_if<runtime::Ref>(&actual);
    switch (expected.pattern)
    {
        case Pattern::CanonicalNan32:
        case Pattern::ArithmeticNan32: {
            auto const bits = floatBits<runtime::F32>(actual);
            return bits && isNan(expected.pattern, *bits);
        }
        case Pattern::CanonicalNan64:
        case Pattern::ArithmeticNan64: {
            auto const bits = floatBits<runtime::F64>(actual);
            return bits && isNan(expected.pattern, *bits);
        }
        case Pattern::AnyFunctionRef:
        case Pattern::AnyExternRef:
        case Pattern::AnyExceptionRef:
        case Pattern::AnyRef:
        case Pattern::AnyEqRef:
        case Pattern::AnyI31Ref:
        case Pattern::AnyStructRef:
        case Pattern::AnyArrayRef: {
            if (actualRef == nullptr)
                return false;
            auto const* const row = referencePatternOf(expected.pattern);
            if (row == nullptr)
                return false;
            auto const heaps = heapsMatchedBy(*actualRef);
            return std::ranges::find(heaps, row->heap) != heaps.end();
        }
        case Pattern::AnyNullRef: return actualRef && actualRef->kind == runtime::RefKind::Null;
        case Pattern::Lanes: return lanesMatch(expected, actual);
        case Pattern::Either:
            return std::ranges::any_of(expected.alternatives, [&](ExpectedValue const& alternative) {
                return matches(alternative, actual);
            });
        case Pattern::Exact: break;
    }
    auto const* const expectedRef = std::get_if<runtime::Ref>(&expected.value);
    if (!expectedRef || !actualRef)
        return expected.value == actual;
    // A reference is compared by what it refers to; a null one by the hierarchy of the heap it is
    // the null of, as the suite writes the null of a function type (ref null $t) as ref.null func.
    if (expectedRef->kind != actualRef->kind)
        return false;
    if (expectedRef->kind == runtime::RefKind::Null)
        return hierarchyOf(expectedRef->heap.kind) == hierarchyOf(actualRef->heap.kind);
    return expectedRef->address == actualRef->address;
}

CheckResult checkResults(std::span<ExpectedValue const> expected, std::span<Value const> actual)
{
    if (expected.size() == actual.size() && std::ranges::equal(expected, actual, &matches))
        return {};
    return std::unexpected { std::format("expected {}, got {}", describeAll(expected), describeAll(actual)) };
}

std::string_view expectedMessageOf(std::string_view text, ExpectedLocus locus) noexcept
{
    static constexpr auto OffsetSuffixStart = std::string_view { " (at offset 0x" };
    switch (locus)
    {
        case ExpectedLocus::Verbatim: return text;
        case ExpectedLocus::WithoutOffsetSuffix: {
            auto const start = text.rfind(OffsetSuffixStart);
            if (start == std::string_view::npos || !text.ends_with(')'))
                return text;
            auto digits = text.substr(start + OffsetSuffixStart.size());
            digits.remove_suffix(1);
            auto const isHexDigit = [](char digit) {
                return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
            };
            if (digits.empty() || !std::ranges::all_of(digits, isHexDigit))
                return text;
            return text.substr(0, start);
        }
    }
    return text;
}

std::vector<std::string> suiteWordingsOf(Failure const& failure, std::span<WordingRow const> wordings)
{
    auto texts = std::vector<std::string> {};
    for (auto const& row: wordings)
    {
        if (row.stage != failure.stage)
            continue;
        auto const pattern = std::regex { row.pattern.begin(), row.pattern.end(), std::regex::ECMAScript };
        auto match = std::smatch {};
        if (std::regex_search(failure.message, match, pattern))
            texts.push_back(match.format(std::string { row.wording }));
    }
    return texts;
}

CheckResult checkFailure(Stage stage,
                         std::string_view expectedMessage,
                         std::optional<Failure> const& actual,
                         MessageRule rule,
                         std::span<WordingRow const> wordings)
{
    if (!actual)
        return std::unexpected { std::format(
            "expected {} failure '{}', but it succeeded", stageName(stage), expectedMessage) };
    if (actual->stage == Stage::Harness)
        return std::unexpected { actual->message };
    auto const holds = [&](std::string_view text) {
        return rule == MessageRule::Prefix ? text.starts_with(expectedMessage)
                                           : text.contains(expectedMessage);
    };
    auto const found =
        holds(actual->message) || std::ranges::any_of(suiteWordingsOf(*actual, wordings), holds);
    if (actual->stage != stage || !found)
        return std::unexpected { std::format("expected {} failure '{}', got {} failure '{}'",
                                             stageName(stage),
                                             expectedMessage,
                                             stageName(actual->stage),
                                             actual->message) };
    return {};
}

CheckResult checkFailure(Stage stage,
                         std::string_view expectedMessage,
                         std::optional<Failure> const& actual,
                         MessageRule rule)
{
    return checkFailure(stage, expectedMessage, actual, rule, {});
}

CheckResult checkFailure(Stage stage, std::string_view expectedMessage, std::optional<Failure> const& actual)
{
    return checkFailure(stage, expectedMessage, actual, MessageRule::Prefix);
}

SkipReasonRow const* reasonRowOf(std::string_view reason, ReasonUse use) noexcept
{
    auto const argumentFits = [](SkipArgument argument, std::string_view text) {
        switch (argument)
        {
            case SkipArgument::None: return text.empty();
            case SkipArgument::Gate:
                return std::ranges::find(
                           component::ComponentFeatureTable, text, &component::ComponentFeatureRow::gate)
                       != component::ComponentFeatureTable.end();
            case SkipArgument::Name: return !text.empty() && !text.contains(' ');
            case SkipArgument::Line:
                return !text.empty()
                       && std::ranges::all_of(text, [](char digit) { return digit >= '0' && digit <= '9'; });
        }
        return false;
    };
    auto const row = std::ranges::find_if(SkipReasons, [&](SkipReasonRow const& candidate) {
        if (candidate.use != use || !reason.starts_with(candidate.prefix)
            || !reason.ends_with(candidate.suffix)
            || reason.size() < candidate.prefix.size() + candidate.suffix.size())
            return false;
        auto const argument = reason.substr(
            candidate.prefix.size(), reason.size() - candidate.prefix.size() - candidate.suffix.size());
        return argumentFits(candidate.argument, argument);
    });
    return row == SkipReasons.end() ? nullptr : &*row;
}

std::string describe(Value const& value)
{
    struct Describe
    {
        std::string operator()(runtime::I32 v) const { return std::format("i32:{:x}", v.bits); }
        std::string operator()(runtime::I64 v) const { return std::format("i64:{:x}", v.bits); }
        std::string operator()(runtime::F32 v) const { return std::format("f32:{:x}", v.bits); }
        std::string operator()(runtime::F64 v) const { return std::format("f64:{:x}", v.bits); }
        std::string operator()(runtime::V128 v) const
        {
            return std::format("v128:{:016x}{:016x}", v.lanes[1], v.lanes[0]);
        }
        std::string operator()(runtime::Ref const& v) const
        {
            auto const heap = heapToken(hierarchyOf(v.heap.kind));
            if (v.kind == runtime::RefKind::Null)
                return std::format("ref.null:{}", heap);
            return std::format("ref.{}:{}", heap, v.address);
        }
    };
    return std::visit(Describe {}, value);
}

std::string describeAll(std::span<Value const> values)
{
    return joined(values, [](Value const& value) { return describe(value); }, " ");
}

std::string describeAll(std::span<ExpectedValue const> values)
{
    return joined(values, describeExpected, " ");
}

// Script.hpp declares it out of line: inlined, its recursion through alternatives reads to GCC's optimizer
// as a potential null dereference of an empty vector's data.
bool ExpectedValue::operator==(ExpectedValue const& other) const = default;

} // namespace isoline::spectest
