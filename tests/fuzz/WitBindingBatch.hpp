// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>

// What the generated batch translation unit of Generator.generatedCodeAlwaysCompiles defines
// (WriteWitBindingBatch.cpp writes it at build time, the test reads it).
namespace isoline::fuzz::wit
{

/// How many fuzz-corpus WIT files the batch holds the generated bindings of.
/// @return Their number.
[[nodiscard]] std::size_t compiledWitFiles() noexcept;

} // namespace isoline::fuzz::wit
