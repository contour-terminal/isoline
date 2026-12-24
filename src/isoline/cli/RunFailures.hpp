// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cli/Verbs.hpp>

// How `isoline run` words what the API refuses it once the module has loaded (cli/ModuleRun.cpp): a store
// it cannot make, a call that ends without results, an instantiation that fails. Pure mappings, so each
// alternative is tested here even where no module the tool runs meets it.
namespace isoline::cli
{

/// The failure a store could not be made with.
/// @param error Why Store::create() refused it.
/// @param input The input's path.
/// @return EngineRefused, `<input>: error: the engine cannot run here: <reason>`.
[[nodiscard]] Failure storeFailure(api::StoreError error, std::string_view input);

/// The failure a call into the guest ended with.
/// @param error How it ended.
/// @param input The input's path.
/// @return Trapped, `<input>: trap: <message>`, for a trap and an exception nothing caught; InternalError
///         for what the tool never causes (a host function's failure, values not of their types, a
///         function of another store, a store that is gone).
[[nodiscard]] Failure callFailure(api::CallError const& error, std::string_view input);

/// The failure instantiating a module ended with.
/// @param error Why Store::instantiate() failed.
/// @param input The input's path.
/// @return Trapped for its start function's trap and an exhausted limit; OutOfMemory for the host's
///         memory; InternalError for what a module without imports in its own engine's store never meets
///         (another engine, imports, a link error).
[[nodiscard]] Failure instantiateFailure(api::InstantiateError const& error, std::string_view input);

} // namespace isoline::cli
