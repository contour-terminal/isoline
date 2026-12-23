// SPDX-License-Identifier: Apache-2.0
#pragma once
// WIT types as C++ types (P14a D4): one row per TypeKind, printed from an explicit post-order stack.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/TypeTable.hpp>
#include <isoline/wit/WitError.hpp>

namespace isoline::wit::generator
{

/// How a type maps to C++: a template of its children's C++ types (`{0}`, `{1}`; `{*}` all of them, joined by
/// `, `), or empty for a kind printed by name only (a named record, variant, enum, flags or resource), and
/// the typed:: row that carries it, for the reader of generated code.
struct TypeMappingRow
{
    TypeKind kind;                ///< The kind; equal to the row's index.
    std::string_view cppTemplate; ///< Its C++ type; empty when only a name prints it.
    std::string_view typedRow;    ///< The row of api/Typed.hpp (or HostStreams.hpp) that carries it.
};

/// One row per TypeKind, in enumerator order.
inline constexpr auto TypeMappingRows = std::to_array<TypeMappingRow>({
    { .kind = TypeKind::Bool, .cppTemplate = "bool", .typedRow = "TypeOf<bool>" },
    { .kind = TypeKind::S8, .cppTemplate = "int8_t", .typedRow = "TypeOf<int8_t>" },
    { .kind = TypeKind::U8, .cppTemplate = "uint8_t", .typedRow = "TypeOf<uint8_t>" },
    { .kind = TypeKind::S16, .cppTemplate = "int16_t", .typedRow = "TypeOf<int16_t>" },
    { .kind = TypeKind::U16, .cppTemplate = "uint16_t", .typedRow = "TypeOf<uint16_t>" },
    { .kind = TypeKind::S32, .cppTemplate = "int32_t", .typedRow = "TypeOf<int32_t>" },
    { .kind = TypeKind::U32, .cppTemplate = "uint32_t", .typedRow = "TypeOf<uint32_t>" },
    { .kind = TypeKind::S64, .cppTemplate = "int64_t", .typedRow = "TypeOf<int64_t>" },
    { .kind = TypeKind::U64, .cppTemplate = "uint64_t", .typedRow = "TypeOf<uint64_t>" },
    { .kind = TypeKind::F32, .cppTemplate = "float", .typedRow = "TypeOf<float>" },
    { .kind = TypeKind::F64, .cppTemplate = "double", .typedRow = "TypeOf<double>" },
    { .kind = TypeKind::Char, .cppTemplate = "char32_t", .typedRow = "TypeOf<char32_t>" },
    { .kind = TypeKind::String, .cppTemplate = "std::string", .typedRow = "TypeOf<std::string>" },
    { .kind = TypeKind::List, .cppTemplate = "std::vector<{0}>", .typedRow = "TypeOf<std::vector<T>>" },
    { .kind = TypeKind::Option, .cppTemplate = "std::optional<{0}>", .typedRow = "TypeOf<std::optional<T>>" },
    { .kind = TypeKind::Result,
      .cppTemplate = "std::expected<{0}, {1}>",
      .typedRow = "TypeOf<std::expected<T, E>>" },
    { .kind = TypeKind::Tuple, .cppTemplate = "std::tuple<{*}>", .typedRow = "TypeOf<std::tuple<Ts...>>" },
    { .kind = TypeKind::Record, .cppTemplate = "", .typedRow = "Record<T>" },
    { .kind = TypeKind::Variant, .cppTemplate = "", .typedRow = "TypeOf<std::variant<Case<…>…>>" },
    { .kind = TypeKind::Enum, .cppTemplate = "", .typedRow = "Enum<E>" },
    { .kind = TypeKind::Flags, .cppTemplate = "", .typedRow = "Flags<F>" },
    { .kind = TypeKind::Resource, .cppTemplate = "typed::Own<{0}>", .typedRow = "TypeOf<Own<R>>" },
    { .kind = TypeKind::Own, .cppTemplate = "typed::Own<{0}>", .typedRow = "TypeOf<Own<R>>" },
    { .kind = TypeKind::Borrow, .cppTemplate = "typed::Borrow<{0}>", .typedRow = "TypeOf<Borrow<R>>" },
    { .kind = TypeKind::Future,
      .cppTemplate = "::isoline::component::api::HostFuture<{0}>",
      .typedRow = "TypeOf<HostFuture<T>>, TypeOf<PassedFuture<T>>" },
    { .kind = TypeKind::Stream,
      .cppTemplate = "::isoline::component::api::HostStream<{0}>",
      .typedRow = "TypeOf<HostStream<T>>, TypeOf<PassedStream<T>>" },
    { .kind = TypeKind::Map, .cppTemplate = "std::map<{0}, {1}>", .typedRow = "TypeOf<std::map<K, V>>" },
    { .kind = TypeKind::ErrorContext, .cppTemplate = "", .typedRow = "(none: unsupported)" },
    { .kind = TypeKind::Alias, .cppTemplate = "{0}", .typedRow = "(its target's)" },
});

/// Where a type is printed: a stream or a future passed to the host is a PassedStream or PassedFuture, one
/// the host gives a HostStream or HostFuture.
enum class TypePosition : uint8_t
{
    Result,    ///< A function's result, or a type's declaration.
    Parameter, ///< A function's parameter.
};

/// Prints types of one Resolve as C++, naming each named type through @p nameOf.
class TypePrinter
{
  public:
    /// @param resolve The graph.
    /// @param nameOf The C++ name of a named type, qualified as the place it is printed needs: a record's,
    ///        an alias's; and of a resource, its class's (`IDescriptor`).
    TypePrinter(Resolve const& resolve, std::function<std::string(TypeId)> nameOf):
        _resolve { &resolve }, _nameOf { std::move(nameOf) }
    {
    }

    /// The C++ type of @p root, from an explicit post-order stack (no recursion over WIT structure).
    /// @return It; or UnsupportedFeature for an `error-context`.
    [[nodiscard]] WitResult<std::string> print(TypeId root, TypePosition position) const;

    /// Follows aliases to the type they name.
    [[nodiscard]] TypeId underlying(TypeId type) const;

  private:
    Resolve const* _resolve;
    std::function<std::string(TypeId)> _nameOf;
};

} // namespace isoline::wit::generator
