// SPDX-License-Identifier: Apache-2.0
#pragma once
// C++ host bindings from a WIT world (P14a D4, Tasks 7–9): per interface the world imports or exports, its
// types, an abstract class per resource, an IHost of its functions and a define() that registers them on a
// Linker, and for an exported interface an Exports binder; per world one ResourceTypes and the BoundFunctions
// manifest.

#include <string>
#include <vector>

#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>

namespace isoline::wit::generator
{

/// What to generate a world's bindings as.
struct GeneratorOptions
{
    std::string cppNamespace;  ///< The root namespace, `isoline::wasi::generated`.
    std::string includePrefix; ///< The include path of the output directory, `isoline/wasi/generated`.
    std::string headerComment; ///< The comment every file starts with.
    /// The imported functions of a synchronous type the host implements as a task, which blocks the guest's
    /// thread until it completes: each by its linker path, `ns:package/interface@version#[method]r.f`. A path
    /// no function of the world has is UnknownName.
    std::vector<std::string> blockingFunctions {};
};

/// One generated file.
struct GeneratedFile
{
    std::string path;     ///< Its path below the output directory, with `/`.
    std::string contents; ///< Its text, LF line ends.
};

/// The bindings of @p world: `<package>/<interface>.hpp` and `.cpp` per interface it imports or exports (each
/// once), `ResourceTypes.hpp`/`.cpp` and `BoundFunctions.hpp`/`.cpp`, sorted by path. Deterministic. Of a
/// package present in two versions, the newest is `<package>`, another `<package>V<major><minor><patch>`.
/// A function of an older version's interface is listed in BoundFunctions with its version
/// (`ns:package/interface@version#f`), the newest's without.
/// @return The files; or NameCollision, UnsupportedFeature (a world's own functions or types, an
///         `error-context`), UnknownName (a blocking function the world does not have).
[[nodiscard]] WitResult<std::vector<GeneratedFile>> generate(Resolve const& resolve,
                                                             WorldId world,
                                                             GeneratorOptions const& options);

} // namespace isoline::wit::generator
