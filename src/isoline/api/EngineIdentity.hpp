// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>

namespace isoline::api
{

/// Which engine runs a module's code: the runtime's own vocabulary (runtime/ModuleCode.hpp), which the
/// executors and the instances share.
using runtime::ExecutionEngine;

/// How an engine computes what the WebAssembly specification leaves nondeterministic
/// (runtime/ExecutionMode.hpp).
using runtime::ExecutionMode;

/// What a loaded module's code depends on: the engine that runs it, its mode, the features it was
/// decoded and validated with, and what that engine's code is made for: for the interpreter the dispatch
/// its code was lowered for, for the compiled engine the CPU features its code may use, the Spectre guard
/// and the compile limits, and how its code bounds-checks (P8 D1's dimensions; the target's architecture and
/// ABI are this host's, and enter with P8). The limits of loading (LoadLimits, LoadLimits::maxCompileBytes
/// among them) and of the stores (StoreLimits) never enter it: they decide whether a module loads, not what
/// its code is.
///
/// An api::Module carries the identity of the engine that loaded it, and only a store of an engine
/// of the same identity may instantiate it. The identity is compared by value: two engines that agree
/// on it may share modules.
struct EngineIdentity
{
    ExecutionEngine engine = ExecutionEngine::Reference; ///< The engine that runs the code.
    ExecutionMode mode = ExecutionMode::Production;      ///< How it computes what the spec leaves open.
    FeatureSet features; ///< The proposals the module was decoded and validated with.
    /// The dispatch the interpreter lowered the code for, whose header words depend on it; none for the
    /// other engines, so two reference engines differing in EngineConfig::dispatch share their modules.
    std::optional<interpreter::Dispatch> dispatch;
    /// The CPU features the compiled engine's code may use (EngineConfig::cpuFeatures); none for the
    /// interpreters, and for a compiled engine given none.
    std::optional<compiler::machine::CpuFeatures> cpuFeatures {};
    /// Whether the compiled engine's code clamps checked addresses (EngineConfig::spectre); none for the
    /// interpreters.
    std::optional<compiler::SpectreGuard> spectre {};
    /// The caps the compiled engine compiled the code within (EngineConfig::compile), which decide where
    /// a function is refused; none for the interpreters.
    std::optional<compiler::CompileLimits> compileLimits {};
    /// How the compiled engine's code bounds-checks: the guard-page layout it relies on
    /// (EngineConfig::guardPages), which every memory of a store instantiating it is laid out with; none for
    /// explicit checks, and for the interpreters.
    std::optional<runtime::MemoryLayout> guardPageLayout {};

    /// Two identities are equal when engine, mode, features, dispatch, the compile configuration and the
    /// bounds mode are.
    bool operator==(EngineIdentity const&) const = default;
};

} // namespace isoline::api
