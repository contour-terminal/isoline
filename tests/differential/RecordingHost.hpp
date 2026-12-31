// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "Observation.hpp"
#include <isoline/binary/Module.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::differential
{

/// Why a module's imports cannot be bound alike in every store: an import whose type names a concrete
/// heap (a store's TypeId, which the harness does not intern), or a non-nullable reference, which no
/// value the host makes up satisfies. Such a module is not compared.
struct UnsupportedImport
{
    uint32_t importIndex = 0; ///< The import, by its index in the import section.
};

/// Why a store refused an import's instance: past a limit, or an allocation refused.
using ImportRefusal = std::variant<runtime::LimitExceeded, runtime::AllocationFailure>;

/// Whether every import of @p module can be bound by a RecordingHost: one that names an earlier module of the
/// run, to an export of that name and kind, whatever its type; any other, to what the host makes up.
/// @param module The decoded module.
/// @param earlier The modules instantiated before it; none for a module that runs alone.
/// @return Nothing, or the first import that cannot.
[[nodiscard]] std::expected<void, UnsupportedImport> checkImports(binary::Module const& module,
                                                                  std::span<LoadedModule const> earlier = {});

/// An instance whose exports a later module of the run imports.
struct LinkedInstance
{
    std::string_view name; ///< The module name they are imported by (LinkedModule::name).
    uint32_t instance = 0; ///< The instance's address in the store.
};

/// The re-entries the host functions make between two takeTrace()s, at most: a guest that calls a
/// re-entering import k times per entry would otherwise fan out to k^maxNestedInvocations host calls, each
/// costing a guest step or two but microseconds of host work, which under ASan ran a 100'000-step budget
/// past the fuzz smoke's 10-second timeout. Depth-first, a chain of re-entries still reaches the
/// nested-invocation limit (8) long before the budget runs out.
inline constexpr auto MaxReentriesPerCall = uint32_t { 256 };

/// What a RecordingHost's functions share: the trace they append to, and the re-entries they may still
/// make before the next takeTrace() (MaxReentriesPerCall).
struct HostLog
{
    std::vector<std::string> trace;               ///< The calls since the last takeTrace(), in order.
    uint32_t reentriesLeft = MaxReentriesPerCall; ///< The re-entries left; at 0 one is recorded and skipped.
};

/// How a RecordingHost makes the host functions of the imports the fuzz modules take (HostImports): generic,
/// through runtime::makeHostFunction()'s path; or typed (docs/design/typed-host-functions.md), the same
/// recording function wrapped in a typed context callable, which compiled code calls natively.
enum class ImportForm : uint8_t
{
    Generic, ///< Every host function generic.
    Typed,   ///< `[i32 i64] -> [i32]` and `[i32] -> [i32]` typed; every other generic.
};

/// The host every participant's store binds a module's imports to, the same in each, so that what the
/// guest does through its imports compares.
///
/// A function import is a host function whose results are derived from its arguments and the import's
/// index alone, and which records each call (trace()): `<import>(<arguments>) -> <results>`. One call in 64,
/// chosen by its arguments, fails with HostFailureKind::Embedder instead, so that a host failure unwinds
/// the guest too. One in 16 re-enters the guest first, calling an export of the caller instance with
/// derived arguments and swallowing how it ended (`<import> reenters <export>(<arguments>): <outcome>`); an
/// import named `reenter` does so at every call, so that a guest recursing through it reaches the store's
/// nested-invocation limit, and one named `reenterDeep` calls the export `deep` at every call, so that the
/// call depth runs out across nested invocations. One in 4 writes a derived byte into the caller's memory 0
/// (`<import> writes <byte> at <address>`), so that the guest reads what a host wrote. Memory, table, global
/// and tag imports are fresh instances of the import's type, defined once per store: the memory and table at
/// their minimum size, the table full of nulls, the global a value derived from the import's index. An import
/// from an earlier module of the run is that module's export instead.
class RecordingHost
{
  public:
    /// @param form How the fuzz modules' imports are made.
    explicit RecordingHost(ImportForm form = ImportForm::Generic);

    /// Binds @p module's imports in @p store, in import order. Precondition: checkImports() accepts it after
    /// the modules of @p earlier.
    /// @param store The store.
    /// @param module The decoded module.
    /// @param earlier The instances of the run's earlier modules; none for a module that runs alone.
    /// @return The external values, or why the store refused one.
    [[nodiscard]] std::expected<std::vector<runtime::ExternValue>, ImportRefusal> bind(
        runtime::Store& store, binary::Module const& module, std::span<LinkedInstance const> earlier = {});

    /// The calls of its host functions since the last takeTrace(), in order; and empties it.
    /// @return The calls.
    [[nodiscard]] std::vector<std::string> takeTrace();

  private:
    /// The trace the host functions append to and their re-entry budget: shared with each of them, which
    /// the store keeps.
    std::shared_ptr<HostLog> _log;
    ImportForm _form; ///< How the fuzz modules' imports are made.
};

} // namespace isoline::differential
