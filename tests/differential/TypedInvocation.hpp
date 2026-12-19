// SPDX-License-Identifier: Apache-2.0
#pragma once

// Calls by a typed entry (docs/design/typed-host-calls.md) of functions whose type is known at run time
// alone, as a generated module's are: api::TypedCall, which the embedder has, takes the signature at compile
// time.

#include <atomic>
#include <cstdint>
#include <span>

#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::differential
{

/// Whether this build calls typed entries of types known at run time: where the host's convention counts its
/// integer and float argument registers apart (System V's x86-64, arm64's), so that one C signature reaches
/// every entry. Elsewhere invokeTyped() takes the checked path alone.
/// @return Whether it does.
[[nodiscard]] bool hasTypedInvocation() noexcept;

/// runtime::invokeChecked(), by the function's typed entry through the store's lane where the lane admits the
/// call, as api::TypedCall::call() does: the first call of a store takes the checked path and readies the
/// lane, as does every call the lane does not admit (a nested one, an observed one) and one of a function
/// without a typed entry.
/// @param store The store holding the function.
/// @param executor What executes it.
/// @param function Its address.
/// @param args Its arguments, of its parameter types.
/// @param results Receives its results.
/// @param typedCalls Counts the calls that went through the lane.
/// @return What invokeChecked() returns.
[[nodiscard]] runtime::InvocationResult invokeTyped(runtime::Store& store,
                                                    runtime::ICodeExecutor& executor,
                                                    runtime::FuncAddr function,
                                                    std::span<runtime::Value const> args,
                                                    std::span<runtime::Value> results,
                                                    std::atomic<uint64_t>& typedCalls) noexcept;

} // namespace isoline::differential
