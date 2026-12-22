// SPDX-License-Identifier: Apache-2.0
//
// The checked-in WASI bindings against their descriptors (P19 Task 14), where reflection takes the native
// path: every record, enum, flags and variant isoline-wit-generator wrote under isoline::wasi::generated is
// what the `<Type>Fields` descriptor beside it says, member by member (BindingsReflection.hpp). Every
// generated header is read: WitBindingsHeaders.hpp, which CMake generates from the generated directory,
// includes each. Compile-only: the translation unit defines nothing, and nothing links it.

#include <meta>
#include <string_view>

#include <isoline/meta/reflection/BindingsReflection.hpp>
#include <isoline/meta/reflection/WitBindingsHeaders.hpp>

namespace isoline::meta::reflection
{

namespace
{
    /// The problems of the generated bindings, built once.
    constexpr auto WitBindingsProblems =
        std::string_view { std::define_static_string(generatedBindingsProblem<^^wasi::generated>()) };
    static_assert(WitBindingsProblems.empty(), WitBindingsProblems);
} // namespace

} // namespace isoline::meta::reflection
