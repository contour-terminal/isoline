// SPDX-License-Identifier: Apache-2.0
//
// How the component model's errors become the C API's (plan P17b): one ErrorRow per error type, as
// ErrorRows.hpp holds the core API's, so that every alternative of a reported variant has its row.
#pragma once

#include <format>

#include <isoline/api/Module.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/error.h>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/binary/Decoder.hpp>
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

static_assert(ReportedVariant<component::api::ComponentLoadError>,
              "every alternative of ComponentLoadError has a row");

} // namespace isoline::c::detail
