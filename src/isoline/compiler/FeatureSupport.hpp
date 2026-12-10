// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/machine/WideValues.hpp>

namespace isoline::validate
{
class ValidatedModule;
} // namespace isoline::validate

namespace isoline::compiler
{

/// Whether the compiler translates @p opcode: whether every feature it needs to decode
/// (binary::OpcodeInfo::required) is compiled, staged or intermediate (CompilerSupport). What translate()
/// checks each instruction by; checkModule() also refuses an intermediate one, which no target lowers yet.
/// @param opcode The instruction.
/// @param function The code index of the function it is in, for the error.
/// @return Nothing; or UnsupportedFeature naming the first deferred feature it needs, in Feature order.
[[nodiscard]] std::expected<void, CompileError> checkOpcode(binary::Opcode opcode,
                                                            uint32_t function) noexcept;

/// Whether translation lowers @p opcode: whether every feature it needs to decode is in @p lowered.
/// checkOpcode() is this with translatedFeatures(); a translation test of a feature no target selects yet
/// passes a wider set.
/// @param opcode The instruction.
/// @param function The code index of the function it is in, for the error.
/// @param lowered The features whose instructions translation lowers.
/// @return Nothing; or UnsupportedFeature naming the first feature it needs outside @p lowered, in Feature
///         order.
[[nodiscard]] std::expected<void, CompileError> checkOpcodeWithin(binary::Opcode opcode,
                                                                  uint32_t function,
                                                                  FeatureSet lowered) noexcept;

/// Whether the compiler compiles values of @p type: a v128 needs Simd; a reference to a concrete type
/// needs typed function references (a Ref travels as one word, which stays exact for them: a reference's
/// head depends only on its kind, or a null's on its hierarchy, so its heap's type index is always 0; P5b
/// Decision D3); a reference into the exception hierarchy needs exception handling.
/// @param type The value type, at any position: a parameter, a result, a local, a global, a table's
/// element, a segment's, a block's, a typed select's, ref.null's heap.
/// @param function The code index of the function it is in, for the error; none outside a body.
/// @return Nothing; or UnsupportedFeature naming the feature it needs.
[[nodiscard]] std::expected<void, CompileError> checkValueType(binary::ValueType const& type,
                                                               std::optional<uint32_t> function) noexcept;

/// Whether the compiler compiles @p module: refuses by use, not by the FeatureSet it was validated
/// with, every feature refusesModules() names (Deferred and Intermediate). It walks every type position once
/// (the function types, imports included, tables, globals, tags, element segments, every constant expression,
/// and in each body the locals, the block types, typed selects and ref.null's heap) and every body opcode,
/// dead code included, iteratively.
/// @param module The validated module.
/// @return Nothing; or the first UnsupportedFeature in that order: the types, the imports, the tables,
///         the tags, the globals, the element segments, the data segments, then the bodies.
[[nodiscard]] std::expected<void, CompileError> checkModule(validate::ValidatedModule const& module);

/// Whether @p module involves a v128 anywhere (P5b Decision D5): a function type's parameter or result (which
/// every function, call, block of the type-index form and tag names), a global's type, a body's local, an
/// instruction of SIMD or relaxed SIMD, or a block's or typed select's value type. Every v128 a frame holds
/// comes from one of these, so a module without any keeps P5's narrow frames and native grant.
/// @param module The validated module.
/// @return Yes when it does.
[[nodiscard]] machine::WideValues wideValuesOf(validate::ValidatedModule const& module);

} // namespace isoline::compiler
