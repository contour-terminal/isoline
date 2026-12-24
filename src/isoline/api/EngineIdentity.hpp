// SPDX-License-Identifier: Apache-2.0
#pragma once

// Standard-library only, and every Isoline header it reaches is isoline_identity's (P8 D1): an embedder that
// never links the engine, Contour's main process or the cache, names the same identity the engine does. The
// lint identity-headers-std-only (src/isoline/IdentityHeaders_test.cmake) holds it to that.

#include <optional>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::api
{

/// Which engine runs a module's code: the runtime's own vocabulary (runtime/ExecutionEngine.hpp), which the
/// executors and the instances share.
using runtime::ExecutionEngine;

/// How an engine computes what the WebAssembly specification leaves nondeterministic
/// (runtime/ExecutionMode.hpp).
using runtime::ExecutionMode;

/// What a loaded module's code depends on, completely (spec §14 rule 4): the engine that runs it, its mode,
/// the features it was decoded and validated with, and what that engine's code is made for: for the
/// interpreter the dispatch its code was lowered for and whether it is debug code; for the compiled engine
/// the target (architecture, operating-system ABI and the CPU features its code may use), the Spectre guard,
/// the compile limits and how its code bounds-checks. The limits of loading (LoadLimits,
/// LoadLimits::maxCompileBytes among them) and of the stores (StoreLimits) never enter it: they decide
/// whether a module loads, not what its code is.
///
/// Built only by identityOf() (api/IdentityOf.hpp), which EngineConfig::identity() calls too, and which
/// leaves every field an engine's code does not depend on at its default here, so that two engines differing
/// only in such a field share their modules.
///
/// An api::Module carries the identity of the engine that loaded it, and only a store of an engine
/// of the same identity may instantiate it. The identity is compared by value: two engines that agree
/// on it may share modules.
struct EngineIdentity
{
    ExecutionEngine engine = ExecutionEngine::Reference; ///< The engine that runs the code.
    ExecutionMode mode = ExecutionMode::Production;      ///< How it computes what the spec leaves open.
    FeatureSet features {}; ///< The proposals the module was decoded and validated with.
    /// Whether the compiled engine's code clamps checked addresses (EngineConfig::spectre); Enabled for the
    /// interpreters.
    compiler::SpectreGuard spectre = compiler::SpectreGuard::Enabled;
    /// The caps the compiled engine compiled the code within (EngineConfig::compile), which decide where
    /// a function is refused; the defaults for the interpreters.
    compiler::CompileLimits compileLimits {};
    /// What the compiled engine's code is made for: the embedder's architecture and ABI, and of the CPU
    /// features it named (EngineConfig::cpuFeatures) those a lowering reads (machine::readByLowering(): a
    /// feature that changes no generated code, AVX-512 say, neither keys an artifact nor keeps it from a host
    /// without it); InterpretedTarget for the interpreters. Naming no CPU features
    /// (cpuFeatures unset) and naming the empty set (the baseline only) both give the empty set here, and
    /// never collide: an engine that names none refuses every load before it compiles
    /// (EngineUnavailable{CpuFeaturesNotGiven}), so no module ever carries its identity.
    compiler::machine::TargetDescription target {};
    /// How the compiled engine's code bounds-checks: the guard-page layout it relies on
    /// (EngineConfig::guardPages), which every memory of a store instantiating it is laid out with; none for
    /// explicit checks, and for the interpreters. One representation: no bounds mode beside it.
    std::optional<runtime::MemoryLayout> guardLayout {};
    /// The dispatch the interpreter lowered the code for, whose header words depend on it; none for the
    /// other engines, so two reference engines differing in EngineConfig::dispatch share their modules.
    std::optional<interpreter::Dispatch> dispatch {};
    /// Whether the compiled engine's code has the observer-only poll sites (EngineConfig::observerPolls),
    /// which a store with a poll observer needs (InstantiateError's ObserverPollsMissing); Omitted for the
    /// interpreters, which lower both bodies whatever it says.
    compiler::ObserverPolls observerPolls = compiler::ObserverPolls::Omitted;
    /// Whether the compiled engine's Spectre clamps are followed by a speculation barrier
    /// (EngineConfig::speculationBarrier), which changes the code; None for the interpreters.
    compiler::SpeculationBarrier speculationBarrier = compiler::SpeculationBarrier::None;
    /// How the compiled engine's calls through a dispatch row enter the row's context
    /// (EngineConfig::rowContextEntry), which changes the code; SameInstanceKept for the interpreters.
    compiler::RowContextEntry rowContextEntry = compiler::RowContextEntry::SameInstanceKept;
    /// Which references the compiled engine's stack maps keep where a collection may move objects (P20 D6):
    /// its mode's (compiler::rootPolicyOf()), which decides its spills and its maps; AbstractStack, the
    /// interpreters' root set, for the interpreters.
    compiler::RootPolicy rootPolicy = compiler::RootPolicy::AbstractStack;
    /// Whether the collectors the compiled engine's code runs under may move objects (P20 D4): Yes, its roots
    /// reloaded from their cells after every safepoint; No for the interpreters, whose code holds no root.
    garbagecollection::MovesObjects collectorMoves = garbagecollection::MovesObjects::No;
    /// The write barrier the compiled engine's code performs at a reference store (P20 D4): None, the only
    /// one it lowers; None for the interpreters, which call the store's own.
    garbagecollection::BarrierKind collectorBarrier = garbagecollection::BarrierKind::None;
    /// The object layout the compiled engine's code bakes its field offsets and inline allocations by
    /// (garbagecollection::ObjectLayoutVersion, P20 D3); 0 for the interpreters, which read the store's.
    uint32_t objectLayoutVersion = 0;
    /// Whether the interpreter lowered debug code (EngineConfig::debugCode), which only debug code's own
    /// dispatch runs; Omitted for the other engines, which have none.
    runtime::DebugCode debugCode = runtime::DebugCode::Omitted;

    /// Two identities are equal when every field is.
    bool operator==(EngineIdentity const&) const = default;
};

} // namespace isoline::api
