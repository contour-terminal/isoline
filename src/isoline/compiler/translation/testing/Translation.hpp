// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <isoline/validate/Validator.hpp>

/// What the translation tests share: modules translated and verified, and searches of their text.
namespace isoline::compiler::translation::testing
{

using binary::FuncType;
using binary::ValueType;
using binary::testing::Bytes;
using binary::testing::ModuleBuilder;
using intermediate::Function;
using intermediate::Operation;
using intermediate::print;
using intermediate::verify;
using runtime::ExecutionMode;
using validate::ValidatedModule;

/// Whether a test's compile is cancelled before it starts.
enum class Cancellation : uint8_t
{
    Running,   ///< Not cancelled.
    Cancelled, ///< Cancelled.
};

/// How a test translates.
struct Options
{
    ExecutionMode mode = ExecutionMode::Production;    ///< The mode.
    CompileLimits limits {};                           ///< The caps.
    uint32_t codeIndex = 0;                            ///< The function.
    Cancellation cancellation = Cancellation::Running; ///< Whether it is cancelled.
    /// The guard layout accesses rely on; none checks every access explicitly.
    std::optional<runtime::MemoryLayout> guardLayout = std::nullopt;
    /// What the target's straddling stores do: x86-64's, unless a test asks for arm64's.
    runtime::StoreFaultAtomicity storeAtomicity = runtime::StoreFaultAtomicity::AllOrNothing;
    /// The features translation lowers: a compile's (translatedFeatures()), unless a test lowers one no
    /// target selects yet.
    isoline::FeatureSet features = translatedFeatures();
    /// Whether the observer-only poll sites are emitted.
    ObserverPolls observerPolls = ObserverPolls::Omitted;
    /// The imports that are context slot accesses (TranslationInput::contextSlots).
    std::vector<runtime::ContextSlotImport> contextSlots {};
};

/// One function's translation, with the arena and module it lives on.
struct Translated
{
    std::pmr::monotonic_buffer_resource memory {};
    std::shared_ptr<ValidatedModule const> module {};
    std::optional<Function> function {};
    std::optional<CompileError> error {};

    /// The function's text; fails the test unless it translated.
    [[nodiscard]] std::string text() const
    {
        REQUIRE(function.has_value());
        return print(*function);
    }
};

/// Translates function @p options.codeIndex of the module @p bytes encode, which must validate; a translated
/// function must verify.
inline std::unique_ptr<Translated> translateOf(std::vector<std::byte> const& bytes,
                                               Options const& options = {})
{
    auto result = std::make_unique<Translated>();
    // Every proposal is validated, those no engine runs yet (validate::UnrunnableProposals) included: what
    // translation lowers is options.features' to decide, which a compile's own refusal is tested by.
    auto loaded = ValidatedModule::load(bytes,
                                        isoline::FeatureSet::all(),
                                        binary::DecodeLimits {},
                                        validate::BodyOrder::InSectionOrder,
                                        FeatureSet::none());
    if (!loaded.has_value())
        FAIL(std::visit([](auto const& error) { return specMessage(error); }, loaded.error()));
    result->module = std::move(*loaded);
    auto const index = ModuleIndex { result->module->module(), result->memory };
    auto cancellation = CompileCancellation {};
    if (options.cancellation == Cancellation::Cancelled)
        cancellation.cancel();
    auto const layout = options.guardLayout.value_or(runtime::MemoryLayout {});
    auto translated = translate(
        TranslationInput { .module = *result->module,
                           .index = index,
                           .codeIndex = options.codeIndex,
                           .mode = options.mode,
                           .limits = options.limits,
                           .cancellation = cancellation,
                           .boundsMode = options.guardLayout ? BoundsMode::GuardPages : BoundsMode::Explicit,
                           .layout = layout,
                           .storeAtomicity = options.storeAtomicity,
                           .features = options.features,
                           .observerPolls = options.observerPolls,
                           .exceptionSites = isoline::compiler::translation::ExceptionSites::None,
                           .tracedReferences = tracedReferencesFor(options.features, compiledFeatures()),
                           .contextSlots = options.contextSlots },
        result->memory);
    if (!translated)
    {
        result->error = translated.error();
        return result;
    }
    // No minimums (translation proves no constant index), and every page size: what the guard-page guards
    // are held to.
    auto const pageSizes = optimization::memoryPageSizeLog2sOf(*result->module, result->memory);
    auto const verified = verify(*translated, {}, pageSizes);
    INFO((verified ? std::string {} : describe(verified.error())) << "\n" << print(*translated));
    REQUIRE(verified.has_value());
    result->function.emplace(std::move(*translated));
    return result;
}

/// The module @p builder builds, translated as translateOf() of its bytes.
inline std::unique_ptr<Translated> translateOf(ModuleBuilder const& builder, Options const& options = {})
{
    return translateOf(builder.build(), options);
}

/// The refusal of @p translated; fails the test if it translated.
inline CompileError refusalOf(Translated const& translated)
{
    REQUIRE(translated.error.has_value());
    return *translated.error;
}

/// A module of the function type @p type and one function of it with @p locals and @p body.
inline ModuleBuilder oneFunction(FuncType const& type, std::vector<ValueType> locals, Bytes body)
{
    auto builder = ModuleBuilder {};
    builder.type(type).function(0, std::move(locals), std::move(body));
    return builder;
}

/// The list (Options::contextSlots) that makes function 0 of a module the access of @p direction, @p width
/// and
/// @p slot.
inline std::vector<runtime::ContextSlotImport> contextSlotOf(runtime::ContextSlotDirection direction,
                                                             runtime::ContextSlotWidth width,
                                                             uint8_t slot)
{
    return { { .function = 0, .access = { .direction = direction, .width = width, .slot = slot } } };
}

/// A module whose function makes every context slot access, and the list that makes its calls accesses.
struct ContextSlotSample
{
    ModuleBuilder module;                         ///< The module; its function is its code index 0.
    std::vector<runtime::ContextSlotImport> list; ///< Its Options::contextSlots.
};

/// The ContextSlotSample: a get and a set of an i32 in slot 0, then of an i64 in slot 1.
inline ContextSlotSample contextSlotSample()
{
    using enum runtime::ContextSlotDirection;
    using enum runtime::ContextSlotWidth;
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = {}, .results = { binary::I32 } });
    module.type(FuncType { .params = { binary::I32 }, .results = {} });
    module.type(FuncType { .params = {}, .results = { binary::I64 } });
    module.type(FuncType { .params = { binary::I64 }, .results = {} });
    module.type(FuncType { .params = {}, .results = {} });
    for (auto const type: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        module.importFunction("m", "f", type);
    using binary::testing::call;
    module.function(4, {}, binary::testing::code({ call(0), call(1), call(2), call(3) }));
    return ContextSlotSample {
        .module = std::move(module),
        .list = { { .function = 0, .access = { .direction = Get, .width = Bits32, .slot = 0 } },
                  { .function = 1, .access = { .direction = Set, .width = Bits32, .slot = 0 } },
                  { .function = 2, .access = { .direction = Get, .width = Bits64, .slot = 1 } },
                  { .function = 3, .access = { .direction = Set, .width = Bits64, .slot = 1 } } }
    };
}

/// The lines of @p text, as views into it: it must outlive them.
inline std::vector<std::string_view> linesOf(std::string const& text)
{
    auto lines = std::vector<std::string_view> {};
    for (auto const line: std::views::split(text, '\n'))
        lines.emplace_back(line.begin(), line.end());
    return lines;
}

/// linesOf() of a temporary: its views would dangle once the full expression ends.
std::vector<std::string_view> linesOf(std::string&& text) = delete;

/// The index of the first line of @p lines at or after @p from that contains @p needle; none if none.
inline std::optional<std::size_t> lineWith(std::vector<std::string_view> const& lines,
                                           std::string_view needle,
                                           std::size_t from = 0)
{
    for (auto const index: std::views::iota(from, lines.size()))
        if (lines[index].contains(needle))
            return index;
    return std::nullopt;
}

/// How often @p needle occurs in @p text.
inline std::size_t countOf(std::string const& text, std::string_view needle)
{
    auto count = std::size_t { 0 };
    auto position = text.find(needle);
    while (position != std::string::npos)
    {
        ++count;
        position = text.find(needle, position + 1);
    }
    return count;
}

/// The instructions of @p function that are @p operation, by index.
inline std::vector<uint32_t> instructionsOf(Function const& function, Operation operation)
{
    auto found = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (function.instruction(index).operation == operation)
            found.push_back(index);
    return found;
}

} // namespace isoline::compiler::translation::testing
