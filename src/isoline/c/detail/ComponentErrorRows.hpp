// SPDX-License-Identifier: Apache-2.0
//
// How the component model's errors become the C API's (plan P17b): one ErrorRow per error type, as
// ErrorRows.hpp holds the core API's, so that every alternative of a reported variant has its row.
#pragma once

#include <array>
#include <format>
#include <string_view>
#include <variant>

#include <isoline/api/Module.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/error.h>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/validate/Validator.hpp>

namespace isoline::c::detail
{

/// A malformed component, in the decoder's words and at its offset.
template <>
struct ErrorRow<component::binary::DecodeError>
{
    static auto report(component::binary::DecodeError const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_COMPONENT_DECODE,
                 .message =
                     std::format("{} at offset {}", component::binary::specMessage(error), error.offset) };
    }
};

/// An invalid component, in the validator's words.
template <>
struct ErrorRow<component::validate::ValidationError>
{
    static auto report(component::validate::ValidationError const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_COMPONENT_VALIDATION,
                 .message = component::validate::specMessage(error) };
    }
};

/// An embedded core module its loader refused: the ordinal, then the refusal, which loadComponent() also
/// attaches as the error's cause.
template <>
struct ErrorRow<component::api::CoreModuleLoadError>
{
    static auto report(component::api::CoreModuleLoadError const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_CORE_MODULE_LOAD,
                 .message = std::format("core module {}: {}", error.ordinal, api::describe(error.error)) };
    }
};

/// A core module loaded for another engine than the component's (a cache keyed wrongly).
template <>
struct ErrorRow<component::api::CoreModuleEngineMismatch>
{
    static auto report(component::api::CoreModuleEngineMismatch const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_CORE_MODULE_LOAD,
                 .message =
                     std::format("core module {}: loaded for an engine of another identity", error.ordinal) };
    }
};

/// A core module loaded with other imports or exports than validation found (a cache keyed wrongly).
template <>
struct ErrorRow<component::api::CoreModuleShapeMismatch>
{
    static auto report(component::api::CoreModuleShapeMismatch const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_CORE_MODULE_LOAD,
                 .message = std::format(
                     "core module {}: not of the imports and exports it was validated with", error.ordinal) };
    }
};

/// A core module loaded with other context slot imports than the component's wiring gives it (a cache keyed
/// wrongly, or a loader that drops the list).
template <>
struct ErrorRow<component::api::CoreModuleContextSlotsMismatch>
{
    static auto report(component::api::CoreModuleContextSlotsMismatch const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_CORE_MODULE_LOAD,
                 .message = std::format("core module {}: loaded with other context slot imports than the "
                                        "component binds",
                                        error.ordinal) };
    }
};

/// A validator of other core features than the engine's: the C layer validates with the engine's own, so it
/// is reported as the engine mismatch it would be.
template <>
struct ErrorRow<component::api::CoreFeaturesMismatch>
{
    static auto report(component::api::CoreFeaturesMismatch const& /*error*/) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_ENGINE_MISMATCH,
                 .message =
                     "the component's core modules were validated under other proposals than the engine's" };
    }
};

/// An import the linker defines nothing for, by its name.
template <>
struct ErrorRow<component::api::UnsatisfiedImport>
{
    static auto report(component::api::UnsatisfiedImport const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_UNSATISFIED_IMPORT,
                 .message = std::format("the linker defines nothing for the import {}", error.name) };
    }
};

/// An import the linker defines with something of another type: its name, then why, in wasm-tools' words.
template <>
struct ErrorRow<component::api::ImportTypeMismatch>
{
    static auto report(component::api::ImportTypeMismatch const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_IMPORT_TYPE_MISMATCH,
                 .message = std::format(
                     "the import {} is defined with another type: {}", error.name, error.detail) };
    }
};

/// An import the linker defines with an instance of another store.
template <>
struct ErrorRow<component::api::ForeignInstance>
{
    static auto report(component::api::ForeignInstance const& error) -> ErrorReport
    {
        return { .code = ISOLINE_ERROR_FOREIGN_INSTANCE,
                 .message =
                     std::format("the import {} is defined with an instance of another store", error.name) };
    }
};

/// Each kind of a failed instantiation: its code and its words, in InstantiationFailureKind's order.
struct InstantiationFailureRow
{
    component::runtime::InstantiationFailureKind kind; ///< The kind; equal to the row's index.
    isoline_error_code_t code;                         ///< What it is reported with.
    std::string_view text;                             ///< Its words.
};

inline constexpr auto InstantiationFailureRows = std::to_array<InstantiationFailureRow>({
    { component::runtime::InstantiationFailureKind::Reentrant,
      ISOLINE_ERROR_REENTRANT_CALL,
      "the store was instantiating from inside one of its calls" },
    { component::runtime::InstantiationFailureKind::LockedDown,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "the store is locked down" },
    { component::runtime::InstantiationFailureKind::EngineMismatch,
      ISOLINE_ERROR_ENGINE_MISMATCH,
      "the component is of another engine than the store's" },
    { component::runtime::InstantiationFailureKind::ImportMismatch,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "a value an import supplied lacks what the component reads of it" },
    { component::runtime::InstantiationFailureKind::LimitExceeded,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "a component cap was exceeded" },
    { component::runtime::InstantiationFailureKind::CoreInstantiation,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "a core instantiation failed" },
    { component::runtime::InstantiationFailureKind::CoreDefinition,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "a lowered function or built-in could not be added" },
    { component::runtime::InstantiationFailureKind::Trap, ISOLINE_ERROR_INSTANTIATION_FAILURE, "it trapped" },
    { component::runtime::InstantiationFailureKind::HostFailure,
      ISOLINE_ERROR_INSTANTIATION_FAILURE,
      "a host function a start function called failed" },
    { component::runtime::InstantiationFailureKind::HostMemoryExhausted,
      ISOLINE_ERROR_HOST_MEMORY_EXHAUSTED,
      "the host ran out of memory" },
});
static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: InstantiationFailureRows)
            if (static_cast<std::size_t>(row.kind) != index++)
                return false;
        return index
               == static_cast<std::size_t>(component::runtime::InstantiationFailureKind::HostMemoryExhausted)
                      + 1;
    }(),
    "InstantiationFailureRows: one row per InstantiationFailureKind, in enumerator order");

/// A failed instantiation, by its kind's row; a trap's message follows.
template <>
struct ErrorRow<component::runtime::InstantiationFailure>
{
    static auto report(component::runtime::InstantiationFailure const& error) -> ErrorReport
    {
        auto const& row = InstantiationFailureRows[static_cast<std::size_t>(error.kind)];
        if (auto const* const trap = std::get_if<component::canonical::Trap>(&error.detail))
            return { .code = row.code,
                     .message = std::format("instantiation failed: {}: {}", row.text, trap->message()) };
        return { .code = row.code, .message = std::format("instantiation failed: {}", row.text) };
    }
};

static_assert(ReportedVariant<component::api::InstantiateComponentError>,
              "every alternative of InstantiateComponentError has a row");

static_assert(ReportedVariant<component::api::ComponentLoadError>,
              "every alternative of ComponentLoadError has a row");

} // namespace isoline::c::detail
