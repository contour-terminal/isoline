// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextError.hpp>

namespace isoline::spectest
{

/// What one command of a script asks for.
enum class CommandKind : uint8_t
{
    Module,               ///< Instantiate a module and make it the current one.
    ModuleDefinition,     ///< Decode and validate a module, and name it for ModuleInstance.
    ModuleInstance,       ///< Instantiate a named definition and make it the current module.
    Register,             ///< Make a module's exports importable under a name.
    Invoke,               ///< Perform an action; its results are not checked.
    AssertReturn,         ///< An action must return the expected values.
    AssertTrap,           ///< An invocation must trap with the expected message.
    AssertTrapModule,     ///< Instantiating a module must trap with the expected message.
    AssertExhaustion,     ///< An invocation must exhaust the call stack.
    AssertInvalid,        ///< A module must decode and then fail validation.
    AssertMalformed,      ///< A module must fail to decode.
    AssertUnlinkable,     ///< A module must fail to link its imports.
    AssertUninstantiable, ///< A module must trap while it is instantiated.
    AssertException,      ///< An invocation must throw an exception out of the function.
    AssertInvalidCustom,  ///< A module must load, and one of its custom sections be invalid.
    /// A module's text must fail to compile with a malformed custom annotation (a `.wast` script's
    /// `assert_malformed_custom`).
    AssertMalformedCustom,
    /// A command its oracle names a skip for, with its reason: a module the GC cut removes, or a command
    /// using a module, definition, instance or registration a skip poisoned. Counted against the pinned
    /// count, not run.
    Skip,
    /// A `.wast` script's `(thread $T (shared (module $M))… cmd…)`: its commands run as another agent, on
    /// a thread and a store of their own, beside the commands after it (the threads proposal's script
    /// grammar). They are the Command::thread.commands commands that follow it.
    Thread,
    /// A `.wast` script's `(wait $T)`: joins a thread, which must end within the runner's deadline.
    Wait,
};

/// What an action does with an export.
enum class ActionKind : uint8_t
{
    Invoke, ///< Call an exported function.
    Get,    ///< Read an exported global.
};

/// An invocation of an exported function, or a read of an exported global.
struct Action
{
    ActionKind kind = ActionKind::Invoke; ///< Invoke or get.
    std::string field;                    ///< The export's name.
    std::optional<std::string> module;    ///< The named module it belongs to; the current one if empty.
    std::vector<runtime::Value> args;     ///< Invoke: the arguments that read as core values.
    /// Invoke: how many arguments the script gives, whichever layer they read as. A core function takes
    /// them when args holds them all, a component function when Command::componentArgs does.
    std::size_t arity = 0;
};

/// How a v128 of Pattern::Lanes is split into the lanes its patterns apply to.
enum class LaneShape : uint8_t
{
    F32x4, ///< Four f32 lanes, lane 0 the lowest 32 bits.
    F64x2, ///< Two f64 lanes, lane 0 the lowest 64 bits.
};

/// A value an assertion expects: exactly a value, or one of the patterns the spec suite allows.
struct ExpectedValue
{
    /// How the actual value is compared.
    enum class Pattern : uint8_t
    {
        Exact,           ///< Equal to value, bit for bit; a reference by kind, heap and address.
        CanonicalNan32,  ///< An f32 canonical NaN, of either sign.
        ArithmeticNan32, ///< An f32 NaN with the quiet bit set, of either sign.
        CanonicalNan64,  ///< An f64 canonical NaN, of either sign.
        ArithmeticNan64, ///< An f64 NaN with the quiet bit set, of either sign.
        AnyFunctionRef,  ///< Any non-null funcref.
        AnyExternRef,    ///< Any non-null externref.
        AnyExceptionRef, ///< Any non-null exnref.
        AnyNullRef,      ///< The null reference of any heap.
        Lanes,           ///< A v128 whose float lanes each match their own pattern of lanes.
        Either,          ///< Any one of alternatives.
        AnyRef,          ///< Any non-null reference but a function's: the script's `(ref)`.
        AnyEqRef,        ///< Any non-null eqref.
        AnyI31Ref,       ///< Any non-null i31ref.
        AnyStructRef,    ///< Any non-null structref.
        AnyArrayRef,     ///< Any non-null arrayref.
    };

    Pattern pattern = Pattern::Exact; ///< How to compare.
    /// Exact: the value expected. Lanes: a V128 holding the bits of each Exact lane, zero elsewhere.
    runtime::Value value;
    /// Lanes: each lane's pattern, Exact or a NaN pattern of the shape's width (F64x2 uses two).
    std::array<Pattern, 4> lanes {};
    LaneShape laneShape = LaneShape::F32x4;     ///< Lanes: how the v128 is split.
    std::vector<ExpectedValue> alternatives {}; ///< Either: the values any one of which matches.

    /// Member-wise equality. Defaulted out of line: inlined, its recursion through alternatives
    /// reads to GCC's optimizer as a potential null dereference of an empty vector's data.
    /// @param other The value to compare with.
    /// @return Whether every member is equal.
    [[nodiscard]] bool operator==(ExpectedValue const& other) const;
};

/// One pattern of a non-null reference result: how a script spells it, and the abstract heap the reference
/// must belong to (the reference interpreter's RefTypePat).
struct ReferencePattern
{
    ExpectedValue::Pattern pattern; ///< The pattern.
    std::string_view keyword;       ///< Its list's keyword: `(ref.func)` and so on.
    binary::AbstractHeapType heap;  ///< The heap a matching reference belongs to.
};

/// Every pattern of a non-null reference, by heap. The reader reads one by its keyword, the checker spells
/// one by it and matches it by its heap. Adding one is adding a row.
constexpr auto ReferencePatterns = std::to_array<ReferencePattern>({
    { .pattern = ExpectedValue::Pattern::AnyFunctionRef,
      .keyword = "ref.func",
      .heap = binary::AbstractHeapType::Func },
    { .pattern = ExpectedValue::Pattern::AnyExternRef,
      .keyword = "ref.extern",
      .heap = binary::AbstractHeapType::Extern },
    { .pattern = ExpectedValue::Pattern::AnyExceptionRef,
      .keyword = "ref.exn",
      .heap = binary::AbstractHeapType::Exn },
    { .pattern = ExpectedValue::Pattern::AnyRef, .keyword = "ref", .heap = binary::AbstractHeapType::Any },
    { .pattern = ExpectedValue::Pattern::AnyEqRef,
      .keyword = "ref.eq",
      .heap = binary::AbstractHeapType::Eq },
    { .pattern = ExpectedValue::Pattern::AnyI31Ref,
      .keyword = "ref.i31",
      .heap = binary::AbstractHeapType::I31 },
    { .pattern = ExpectedValue::Pattern::AnyStructRef,
      .keyword = "ref.struct",
      .heap = binary::AbstractHeapType::Struct },
    { .pattern = ExpectedValue::Pattern::AnyArrayRef,
      .keyword = "ref.array",
      .heap = binary::AbstractHeapType::Array },
});

/// The ReferencePatterns row of @p pattern.
/// @param pattern Any pattern.
/// @return Its row, or nullptr when it is no pattern of a non-null reference.
[[nodiscard]] constexpr ReferencePattern const* referencePatternOf(ExpectedValue::Pattern pattern) noexcept
{
    auto const found = std::ranges::find(ReferencePatterns, pattern, &ReferencePattern::pattern);
    return found == ReferencePatterns.end() ? nullptr : &*found;
}

/// The facts of one LaneShape: how its lane pattern token is spelled and what its lanes are.
struct LaneFormat
{
    std::string_view prefix;           ///< The token's prefix, `v128:<shape>:`.
    LaneShape shape;                   ///< The shape it describes.
    std::size_t count;                 ///< How many lanes the token lists.
    unsigned width;                    ///< The bits of each lane.
    ExpectedValue::Pattern canonical;  ///< What `nan:canonical` means in a lane.
    ExpectedValue::Pattern arithmetic; ///< What `nan:arithmetic` means in a lane.
};

/// Every LaneShape's facts, indexed by the shape: the reader parses lane tokens by them, and the
/// checker splits and spells the lanes by them.
constexpr auto LaneFormats = std::to_array<LaneFormat>({
    { .prefix = "v128:f32x4:",
      .shape = LaneShape::F32x4,
      .count = 4,
      .width = 32,
      .canonical = ExpectedValue::Pattern::CanonicalNan32,
      .arithmetic = ExpectedValue::Pattern::ArithmeticNan32 },
    { .prefix = "v128:f64x2:",
      .shape = LaneShape::F64x2,
      .count = 2,
      .width = 64,
      .canonical = ExpectedValue::Pattern::CanonicalNan64,
      .arithmetic = ExpectedValue::Pattern::ArithmeticNan64 },
});

static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, LaneFormats.size()),
                                  [](std::size_t index) {
                                      return static_cast<std::size_t>(LaneFormats.at(index).shape) == index;
                                  }),
              "LaneFormats is indexed by LaneShape");

/// The facts of @p shape.
/// @param shape A lane shape.
/// @return Its row of LaneFormats.
[[nodiscard]] constexpr LaneFormat const& laneFormat(LaneShape shape)
{
    return LaneFormats.at(static_cast<std::size_t>(shape));
}

/// How a command gives its module or component.
enum class ModuleForm : uint8_t
{
    Text,            ///< A `.wast` script's `(module …)`, in the text format.
    Binary,          ///< A `.wast` script's `(module binary "…")`: the bytes of its strings.
    Quote,           ///< A `.wast` script's `(module quote "…")`: the text of its strings.
    ComponentText,   ///< A `(component …)`, in the component text format.
    ComponentBinary, ///< A `(component binary "…")`: the bytes of its strings.
    ComponentQuote,  ///< A `(component quote "…")`: the text of its strings, a component's fields.
};

/// Whether @p form gives a component rather than a core module.
/// @param form A form.
/// @return true for the three component forms.
[[nodiscard]] constexpr bool isComponentForm(ModuleForm form) noexcept
{
    return form == ModuleForm::ComponentText || form == ModuleForm::ComponentBinary
           || form == ModuleForm::ComponentQuote;
}

/// Whether @p form gives its module as text the runner compiles: `(module …)`, `(module quote …)` and
/// their component siblings.
/// @param form A form.
/// @return true unless the form is one of the two binary ones.
[[nodiscard]] constexpr bool isTextForm(ModuleForm form) noexcept
{
    return form != ModuleForm::Binary && form != ModuleForm::ComponentBinary;
}

/// One value of a component value literal (ComponentLiteral), in pre-order: a node and its descendants
/// are subtreeSize consecutive nodes. Untyped: the runner converts it against the type a function
/// declares (ComponentValues.hpp).
struct LiteralNode
{
    /// Its form: the index of its ComponentValueForms row (ComponentValues.hpp).
    uint8_t form = 0;
    uint64_t bits = 0;   ///< A number's bits at its form's width, a bool's 0 or 1, a char's code point.
    std::string text {}; ///< A string's UTF-8 text.
    std::vector<std::string>
        labels {};            ///< A record's field labels, a variant's or an enum's case, the flags set.
    uint32_t childCount = 0;  ///< Its children: elements, fields, a payload, a map's keys and values.
    uint32_t subtreeSize = 1; ///< It and its descendants.

    bool operator==(LiteralNode const&) const = default;
};

/// A component value as a script gives it, `(u32.const 7)` or `(record.const (field "a" …))`: a flat
/// tree, root first.
struct ComponentLiteral
{
    std::size_t line = 0;              ///< Its 1-based line in the script.
    std::vector<LiteralNode> nodes {}; ///< Its nodes in pre-order; the root is nodes[0].

    bool operator==(ComponentLiteral const&) const = default;
};

/// The module or component a command loads, in the form the script gives it.
struct ModuleSource
{
    ModuleForm form = ModuleForm::Text; ///< How the module is given.
    /// Text and ComponentText: the verbatim `(module …)` or `(component …)` source. Binary and
    /// ComponentBinary: the bytes. Quote and ComponentQuote: its strings, concatenated.
    std::string text;
    /// Text and Quote: where the module's `(` is in the script. A text error's position in the module's
    /// text is shifted by it for Text, whose text is the script's own; Binary: unused.
    text::SourcePosition position {};
};

/// What a Thread command starts: an agent of its own, which sees only the modules it shares.
struct ThreadCommand
{
    /// The thread's name, as a later Wait names it; nullopt for an unnamed one, which only a Wait that names
    /// none can join: such a Wait joins the latest thread its agent started, named or not.
    std::optional<std::string> name;
    /// The named modules of the script it shares (`(shared (module $M))`): the thread may use them by name,
    /// as its own; it sees no other module, definition or registration of the script.
    std::vector<std::string> sharedModules;
    /// How many of the commands after the Thread command are its own, nested threads' commands included:
    /// a script is read as one sequence, in source order, so that a command's index in it is its ordinal.
    std::size_t commands = 0;

    bool operator==(ThreadCommand const&) const = default;
};

/// One command of a script.
struct Command
{
    CommandKind kind = CommandKind::Skip; ///< What it asks for.
    /// Its 1-based line in the script, that of its `(`. For diagnostics only.
    std::size_t line = 0;

    /// Module, ModuleDefinition and the module assertions: the module.
    ModuleSource source;

    /// Module, ModuleDefinition and ModuleInstance: the name it is given, if any. Register: the
    /// module to register; the current one if empty. Wait: the thread to join; if empty, the latest thread
    /// its agent started, named or not.
    std::optional<std::string> name;

    /// ModuleInstance: the name of the ModuleDefinition to instantiate.
    std::string definition;

    /// Register: the name to register under. The assertions with a message: the message the actual
    /// one must start with. Skip: why it is skipped.
    std::string text;

    Action action;                       ///< Invoke, AssertException and the action assertions: the action.
    std::vector<ExpectedValue> expected; ///< AssertReturn: the values expected that read as core values.

    /// The action's arguments that read as component values: a component function takes them when
    /// there are Action::arity of them. `(f32.const …)` and `(f64.const …)` read as both.
    std::vector<ComponentLiteral> componentArgs;
    /// AssertReturn: the values expected that read as component values, as componentArgs reads them.
    std::vector<ComponentLiteral> componentExpected;
    /// AssertReturn: how many values the script expects, whichever layer they read as.
    std::size_t expectedCount = 0;
    ThreadCommand thread; ///< Thread: the agent it starts.
};

/// Why a script could not be parsed.
struct ParseError
{
    std::size_t line;    ///< The 1-based line it is on.
    std::string message; ///< What is wrong with it.

    bool operator==(ParseError const&) const = default;
};

} // namespace isoline::spectest
