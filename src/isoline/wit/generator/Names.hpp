// SPDX-License-Identifier: Apache-2.0
#pragma once
// WIT names as C++ names (P14a D5): kebab-case to CamelCase for types and enumerators, camelBack for
// functions, fields, parameters and namespaces; reserved words escaped by a position word; collisions
// refused.

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/WitError.hpp>

namespace isoline::wit::generator
{

/// Where a C++ name stands, which decides its case and the word that escapes a reserved one.
enum class NamePosition : uint8_t
{
    Type,       ///< A type: CamelCase.
    Enumerator, ///< An enumerator: CamelCase.
    Function,   ///< A function: camelBack.
    Field,      ///< A record's field: camelBack.
    Parameter,  ///< A function's parameter: camelBack.
    Namespace,  ///< A package's or an interface's namespace: camelBack.
    Export,     ///< A function the world exports, a member of its Exports: camelBack.
};

/// The last NamePosition enumerator.
inline constexpr auto LastNamePosition = NamePosition::Export;

/// A set of NamePositions, one bit per enumerator.
using NamePositionSet = uint8_t;

/// The set holding @p position alone.
[[nodiscard]] constexpr NamePositionSet positionSetOf(NamePosition position) noexcept
{
    return static_cast<NamePositionSet>(1U << static_cast<unsigned>(position));
}

/// Every NamePosition.
inline constexpr auto EveryNamePosition =
    static_cast<NamePositionSet>((1U << (static_cast<unsigned>(LastNamePosition) + 1)) - 1);

/// Why a word is reserved.
enum class ReservedWordSource : uint8_t
{
    CppKeyword,         ///< A C++23 keyword or alternative token.
    CLibraryMacro,      ///< A macro the C library may define.
    WindowsSdkMacro,    ///< A macro the Windows SDK defines.
    GeneratorParameter, ///< A name the generated code itself declares in a function's scope.
    GeneratorName,      ///< A name the generated code itself uses where a generated name may stand.
};

/// One reserved word.
struct ReservedWordRow
{
    std::string_view word;                         ///< The word, as C++ spells it.
    ReservedWordSource source;                     ///< Why it is reserved.
    NamePositionSet positions = EveryNamePosition; ///< Where it is: everywhere, unless the generated code
                                                   ///< declares it in some scopes only.
};

/// The positions of a function's parameters, whose scope a generated import's glue shares.
inline constexpr auto ParameterPositions = positionSetOf(NamePosition::Parameter);

/// The positions of an exported function, which names a member, a constructor parameter and a local of its
/// Exports.
inline constexpr auto ExportPositions = positionSetOf(NamePosition::Export);

// clang-format off
/// Every word a generated name must not be (D5).
inline constexpr auto ReservedWordRows = std::to_array<ReservedWordRow>({
    { "alignas", ReservedWordSource::CppKeyword }, { "alignof", ReservedWordSource::CppKeyword },
    { "and", ReservedWordSource::CppKeyword }, { "and_eq", ReservedWordSource::CppKeyword },
    { "asm", ReservedWordSource::CppKeyword }, { "auto", ReservedWordSource::CppKeyword },
    { "bitand", ReservedWordSource::CppKeyword }, { "bitor", ReservedWordSource::CppKeyword },
    { "bool", ReservedWordSource::CppKeyword }, { "break", ReservedWordSource::CppKeyword },
    { "case", ReservedWordSource::CppKeyword }, { "catch", ReservedWordSource::CppKeyword },
    { "char", ReservedWordSource::CppKeyword }, { "char8_t", ReservedWordSource::CppKeyword },
    { "char16_t", ReservedWordSource::CppKeyword }, { "char32_t", ReservedWordSource::CppKeyword },
    { "class", ReservedWordSource::CppKeyword }, { "compl", ReservedWordSource::CppKeyword },
    { "concept", ReservedWordSource::CppKeyword }, { "const", ReservedWordSource::CppKeyword },
    { "consteval", ReservedWordSource::CppKeyword }, { "constexpr", ReservedWordSource::CppKeyword },
    { "constinit", ReservedWordSource::CppKeyword }, { "const_cast", ReservedWordSource::CppKeyword },
    { "continue", ReservedWordSource::CppKeyword }, { "co_await", ReservedWordSource::CppKeyword },
    { "co_return", ReservedWordSource::CppKeyword }, { "co_yield", ReservedWordSource::CppKeyword },
    { "decltype", ReservedWordSource::CppKeyword }, { "default", ReservedWordSource::CppKeyword },
    { "delete", ReservedWordSource::CppKeyword }, { "do", ReservedWordSource::CppKeyword },
    { "double", ReservedWordSource::CppKeyword }, { "dynamic_cast", ReservedWordSource::CppKeyword },
    { "else", ReservedWordSource::CppKeyword }, { "enum", ReservedWordSource::CppKeyword },
    { "explicit", ReservedWordSource::CppKeyword }, { "export", ReservedWordSource::CppKeyword },
    { "extern", ReservedWordSource::CppKeyword }, { "false", ReservedWordSource::CppKeyword },
    { "float", ReservedWordSource::CppKeyword }, { "for", ReservedWordSource::CppKeyword },
    { "friend", ReservedWordSource::CppKeyword }, { "goto", ReservedWordSource::CppKeyword },
    { "if", ReservedWordSource::CppKeyword }, { "import", ReservedWordSource::CppKeyword },
    { "inline", ReservedWordSource::CppKeyword }, { "int", ReservedWordSource::CppKeyword },
    { "long", ReservedWordSource::CppKeyword }, { "module", ReservedWordSource::CppKeyword },
    { "mutable", ReservedWordSource::CppKeyword }, { "namespace", ReservedWordSource::CppKeyword },
    { "new", ReservedWordSource::CppKeyword }, { "noexcept", ReservedWordSource::CppKeyword },
    { "not", ReservedWordSource::CppKeyword }, { "not_eq", ReservedWordSource::CppKeyword },
    { "nullptr", ReservedWordSource::CppKeyword }, { "operator", ReservedWordSource::CppKeyword },
    { "or", ReservedWordSource::CppKeyword }, { "or_eq", ReservedWordSource::CppKeyword },
    { "private", ReservedWordSource::CppKeyword }, { "protected", ReservedWordSource::CppKeyword },
    { "public", ReservedWordSource::CppKeyword }, { "register", ReservedWordSource::CppKeyword },
    { "reinterpret_cast", ReservedWordSource::CppKeyword }, { "requires", ReservedWordSource::CppKeyword },
    { "return", ReservedWordSource::CppKeyword }, { "short", ReservedWordSource::CppKeyword },
    { "signed", ReservedWordSource::CppKeyword }, { "sizeof", ReservedWordSource::CppKeyword },
    { "static", ReservedWordSource::CppKeyword }, { "static_assert", ReservedWordSource::CppKeyword },
    { "static_cast", ReservedWordSource::CppKeyword }, { "struct", ReservedWordSource::CppKeyword },
    { "switch", ReservedWordSource::CppKeyword }, { "template", ReservedWordSource::CppKeyword },
    { "this", ReservedWordSource::CppKeyword }, { "thread_local", ReservedWordSource::CppKeyword },
    { "throw", ReservedWordSource::CppKeyword }, { "true", ReservedWordSource::CppKeyword },
    { "try", ReservedWordSource::CppKeyword }, { "typedef", ReservedWordSource::CppKeyword },
    { "typeid", ReservedWordSource::CppKeyword }, { "typename", ReservedWordSource::CppKeyword },
    { "union", ReservedWordSource::CppKeyword }, { "unsigned", ReservedWordSource::CppKeyword },
    { "using", ReservedWordSource::CppKeyword }, { "virtual", ReservedWordSource::CppKeyword },
    { "void", ReservedWordSource::CppKeyword }, { "volatile", ReservedWordSource::CppKeyword },
    { "wchar_t", ReservedWordSource::CppKeyword }, { "while", ReservedWordSource::CppKeyword },
    { "xor", ReservedWordSource::CppKeyword }, { "xor_eq", ReservedWordSource::CppKeyword },
    { "stdin", ReservedWordSource::CLibraryMacro }, { "stdout", ReservedWordSource::CLibraryMacro },
    { "stderr", ReservedWordSource::CLibraryMacro }, { "errno", ReservedWordSource::CLibraryMacro },
    { "assert", ReservedWordSource::CLibraryMacro }, { "offsetof", ReservedWordSource::CLibraryMacro },
    { "setjmp", ReservedWordSource::CLibraryMacro }, { "unix", ReservedWordSource::CLibraryMacro },
    { "linux", ReservedWordSource::CLibraryMacro },
    { "interface", ReservedWordSource::WindowsSdkMacro }, { "min", ReservedWordSource::WindowsSdkMacro },
    { "max", ReservedWordSource::WindowsSdkMacro }, { "near", ReservedWordSource::WindowsSdkMacro },
    { "far", ReservedWordSource::WindowsSdkMacro }, { "small", ReservedWordSource::WindowsSdkMacro },
    { "call", ReservedWordSource::GeneratorParameter }, { "context", ReservedWordSource::GeneratorParameter },
    // The namespaces every generated scope names unqualified.
    { "std", ReservedWordSource::GeneratorName }, { "typed", ReservedWordSource::GeneratorName },
    // An import's glue: its definer's parameters and locals, its lambda's captures, parameters and locals.
    { "linker", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "types", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "host", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "observer", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "names", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "spec", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "defined", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "type", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "self", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "object", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "made", ReservedWordSource::GeneratorParameter, ParameterPositions },
    { "adopted", ReservedWordSource::GeneratorParameter, ParameterPositions },
    // Exports: its bind() and that one's parameters, and the member its observer is kept in.
    { "bind", ReservedWordSource::GeneratorName, ExportPositions },
    { "instance", ReservedWordSource::GeneratorName, ExportPositions },
    { "types", ReservedWordSource::GeneratorName, ExportPositions },
    { "observer", ReservedWordSource::GeneratorName, ExportPositions },
});
// clang-format on

/// The word that escapes a reserved name in one position.
struct NamePositionRow
{
    NamePosition position;         ///< The position; equal to the row's index.
    std::string_view escapeSuffix; ///< What a reserved name gets appended: `new` -> `newFunction`.
};

/// One row per NamePosition, in enumerator order.
inline constexpr auto NamePositionRows = std::to_array<NamePositionRow>({
    { .position = NamePosition::Type, .escapeSuffix = "Type" },
    { .position = NamePosition::Enumerator, .escapeSuffix = "Value" },
    { .position = NamePosition::Function, .escapeSuffix = "Function" },
    { .position = NamePosition::Field, .escapeSuffix = "Field" },
    { .position = NamePosition::Parameter, .escapeSuffix = "Parameter" },
    { .position = NamePosition::Namespace, .escapeSuffix = "Interface" },
    { .position = NamePosition::Export, .escapeSuffix = "Function" },
});

/// The C++ name of the WIT name @p witName in @p position: its words joined, each capitalized but the first
/// of a camelBack name, an all-capital word (an acronym) capitalizing its first letter only; a reserved word
/// gets its position's escape suffix. `read-via-stream` (Function) -> `readViaStream`,
/// `HTTP-request-URI-too-long` (Enumerator) -> `HttpRequestUriTooLong`, `new` (Function) -> `newFunction`.
[[nodiscard]] std::string cppName(std::string_view witName, NamePosition position);

/// The names one C++ scope declares: two WIT names mapping to one C++ name are refused (D5).
class NameScope
{
  public:
    /// The C++ name of @p witName, claimed in the scope.
    /// @param where Where @p witName is declared, for the error.
    /// @return It; or NameCollision naming both WIT names.
    [[nodiscard]] WitResult<std::string> claim(std::string_view witName,
                                               NamePosition position,
                                               text::SourcePosition where);

    /// The C++ name of the descriptor of the type @p typeName (`<Type>Fields`, the names of its members in
    /// WIT order, which reflection checks the type against), claimed in the scope. A name another claim holds
    /// is a collision, whichever WIT name holds it.
    /// @param typeName The type's C++ name, claimed in the scope.
    /// @param witName The type's WIT name, for the error.
    /// @param where Where the type is declared, for the error.
    /// @return It; or NameCollision naming both.
    [[nodiscard]] WitResult<std::string> claimDescriptor(std::string_view typeName,
                                                         std::string_view witName,
                                                         text::SourcePosition where);

  private:
    std::map<std::string, std::string, std::less<>>
        _claimed {}; ///< C++ name -> the WIT name that claimed it.
};

} // namespace isoline::wit::generator
