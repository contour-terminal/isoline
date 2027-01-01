// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Module.hpp>

#include <core/Assert.hpp>
#include <core/Overloaded.hpp>
#include <core/Utils.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::api
{

using binary::ExternKind;
using binary::ExternKindCount;

/// What every copy of a Module shares: the validated module, the identity of the engine that loaded
/// it, the code that engine made of it, and the descriptions, which point into the validated module.
struct Module::Contents
{
    std::shared_ptr<validate::ValidatedModule const> validated; ///< Never null.
    EngineIdentity engine;                                      ///< The loading engine's identity.
    std::shared_ptr<runtime::ModuleCode const> code;            ///< Null for the reference engine.
    std::vector<ImportDescription> imports;                     ///< One per import, in order.
    std::vector<ExportDescription> exports;                     ///< One per export, in order.
    std::vector<runtime::ContextSlotImport> contextSlots;       ///< The list it was loaded with.
};

namespace
{
    /// The type @p import requires, pointing into @p module.
    ExternType importType(binary::Module const& module, binary::Import const& import) noexcept
    {
        switch (import.kind)
        {
            case ExternKind::Func: return &module.funcType(import.typeIndex);
            case ExternKind::Table: return &import.table;
            case ExternKind::Memory: return &import.memory;
            case ExternKind::Global: return &import.global;
            case ExternKind::Tag: break; // described below the switch
        }
        return TagType { .type = &module.funcType(import.typeIndex) };
    }

    /// The type of the entity @p index of @p kind that @p module defines, imports not counted,
    /// pointing into @p module.
    ExternType definedType(binary::Module const& module, ExternKind kind, std::size_t index) noexcept
    {
        switch (kind)
        {
            case ExternKind::Func: return &module.funcType(module.functions[index]);
            case ExternKind::Table: return &module.tables[index].type;
            case ExternKind::Memory: return &module.memories[index];
            case ExternKind::Global: return &module.globals[index].type;
            case ExternKind::Tag: break; // described below the switch
        }
        return TagType { .type = &module.funcType(module.tags[index].typeIndex) };
    }

    /// One description per import of @p module.
    std::vector<ImportDescription> describeImports(binary::Module const& module)
    {
        auto descriptions = std::vector<ImportDescription> {};
        descriptions.reserve(module.imports.size());
        for (auto const& import: module.imports)
            descriptions.push_back(ImportDescription { .module = binary::importModuleOf(module, import),
                                                       .name = import.name,
                                                       .type = importType(module, import) });
        return descriptions;
    }

    /// One description per export of @p module, whose imports @p imports describes.
    ///
    /// An export's index counts the imports of its kind first, so each kind's imports are listed by
    /// position once, and every export is then resolved in constant time.
    std::vector<ExportDescription> describeExports(binary::Module const& module,
                                                   std::span<ImportDescription const> imports)
    {
        auto importsByKind = std::array<std::vector<std::size_t>, ExternKindCount> {};
        for (auto const [position, import]: core::views::enumerate(module.imports))
            importsByKind[static_cast<std::size_t>(import.kind)].push_back(position);

        auto descriptions = std::vector<ExportDescription> {};
        descriptions.reserve(module.exports.size());
        for (auto const& entry: module.exports)
        {
            auto const& imported = importsByKind[static_cast<std::size_t>(entry.kind)];
            auto const type = entry.index < imported.size()
                                  ? imports[imported[entry.index]].type
                                  : definedType(module, entry.kind, entry.index - imported.size());
            descriptions.push_back(ExportDescription { .name = entry.name, .type = type });
        }
        return descriptions;
    }

    /// The names of the CPU features in @p features, comma separated, in enumerator order.
    [[nodiscard]] std::string namesOf(compiler::machine::CpuFeatures features)
    {
        auto names = std::string {};
        for (auto const& row: compiler::machine::CpuFeatureTable)
            if (features.contains(row.feature))
                names += std::format("{}{}", names.empty() ? "" : ", ", row.name);
        return names;
    }
} // namespace

std::shared_ptr<Module::Contents const> Module::describe(
    std::shared_ptr<validate::ValidatedModule const> validated,
    EngineIdentity const& engine,
    std::shared_ptr<runtime::ModuleCode const> code,
    std::vector<runtime::ContextSlotImport> contextSlots)
{
    Require(validated != nullptr);
    auto const& module = validated->module();
    auto imports = describeImports(module);
    auto exports = describeExports(module, imports);
    return std::make_shared<Contents const>(Contents { .validated = std::move(validated),
                                                       .engine = engine,
                                                       .code = std::move(code),
                                                       .imports = std::move(imports),
                                                       .exports = std::move(exports),
                                                       .contextSlots = std::move(contextSlots) });
}

bool isImplementationLimit(LoadError const& error) noexcept
{
    struct Visitor
    {
        bool operator()(ModuleTooLarge const&) const noexcept { return true; }
        bool operator()(HostMemoryExhausted const&) const noexcept { return false; }
        bool operator()(CompileLimitExceeded const&) const noexcept { return true; }
        bool operator()(CompileRefused const& refused) const noexcept
        {
            return compiler::compileErrorRow(refused.error.code).limit == compiler::ImplementationLimit::Yes;
        }
        bool operator()(EngineUnavailable const&) const noexcept { return false; }
        bool operator()(PrecompiledRefused const&) const noexcept { return false; }
        bool operator()(ContextSlotImportsRefused const&) const noexcept { return false; }
        bool operator()(binary::DecodeError const& decode) const noexcept
        {
            return binary::isImplementationLimit(decode.code);
        }
        bool operator()(validate::ValidationError const& validation) const noexcept
        {
            return validate::isImplementationLimit(validation.code);
        }
    };
    return std::visit(Visitor {}, error);
}

bool isUnsupported(LoadError const& error) noexcept
{
    auto const* validation = std::get_if<validate::ValidationError>(&error);
    return validation != nullptr && validate::isUnsupported(validation->code);
}

std::optional<Feature> requiredFeature(LoadError const& error) noexcept
{
    return std::visit(core::Overloaded {
                          [](binary::DecodeError const& decode) { return decode.disabled; },
                          [](validate::ValidationError const& validation) { return validation.disabled; },
                          [](auto const&) { return std::optional<Feature> {}; },
                      },
                      error);
}

std::string describe(LoadError const& error)
{
    return std::visit(
        core::Overloaded {
            [](ModuleTooLarge const& tooLarge) {
                return std::format(
                    "the module is {} bytes, above the limit of {} (LoadLimits::maxModuleBytes)",
                    tooLarge.bytes,
                    tooLarge.limit);
            },
            [](HostMemoryExhausted const&) {
                return std::string { "the host ran out of memory loading it" };
            },
            [](binary::DecodeError const& decode) {
                return std::format("malformed module: {}", specMessage(decode));
            },
            [](validate::ValidationError const& validation) {
                return std::format("invalid module: {}", specMessage(validation));
            },
            [](CompileLimitExceeded const& exceeded) {
                auto const& row = compileLimitRow(exceeded.kind);
                return std::format("the module exceeds the {} limit: it needs {} {}, at most {} are allowed",
                                   row.name,
                                   exceeded.requested,
                                   row.unit,
                                   exceeded.limit);
            },
            [](CompileRefused const& refused) {
                return std::format("the compiler refused it: {}", compiler::describe(refused.error));
            },
            [](EngineUnavailable const& unavailable) {
                return std::format("the engine cannot run here: {}",
                                   engineUnavailableRow(unavailable.reason).text);
            },
            [](PrecompiledRefused const& refused) {
                auto const& text = precompiledRefusalRow(refused.reason).text;
                if (refused.missing != compiler::machine::CpuFeatures {})
                    return std::format("precompiled code refused: {} ({})", text, namesOf(refused.missing));
                if (refused.payload)
                    return std::format(
                        "precompiled code refused: {} ({})", text, object::toString(*refused.payload));
                return std::format("precompiled code refused: {}", text);
            },
            [](ContextSlotImportsRefused const&) {
                return std::string { "the context slot imports it was given with do not fit it" };
            },
        },
        error);
}

Module::Module(Key /*key*/,
               std::shared_ptr<validate::ValidatedModule const> validated,
               EngineIdentity const& engine,
               std::shared_ptr<runtime::ModuleCode const> code,
               std::vector<runtime::ContextSlotImport> contextSlots):
    _contents { describe(std::move(validated), engine, std::move(code), std::move(contextSlots)) }
{
}

std::span<ImportDescription const> Module::imports() const& noexcept
{
    return _contents->imports;
}

std::span<ExportDescription const> Module::exports() const& noexcept
{
    return _contents->exports;
}

std::span<SubType const> Module::types() const& noexcept
{
    return _contents->validated->module().types;
}

std::span<binary::RecursionGroup const> Module::recursionGroups() const& noexcept
{
    return _contents->validated->module().recursionGroups;
}

FeatureSet Module::features() const noexcept
{
    return _contents->validated->features();
}

EngineIdentity const& Module::engine() const& noexcept
{
    return _contents->engine;
}

std::span<runtime::ContextSlotImport const> Module::contextSlots() const& noexcept
{
    return _contents->contextSlots;
}

std::shared_ptr<runtime::ModuleCode const> const& Module::code() const noexcept
{
    return _contents->code;
}

execution::BranchTargetState Module::branchTargets() const noexcept
{
    auto const* const compiled = dynamic_cast<execution::CompiledModuleCode const*>(_contents->code.get());
    return compiled != nullptr ? compiled->branchTargets() : execution::BranchTargetState::NotRequested;
}

std::shared_ptr<validate::ValidatedModule const> const& Module::validated() const noexcept
{
    return _contents->validated;
}

} // namespace isoline::api
