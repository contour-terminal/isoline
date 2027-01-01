// SPDX-License-Identifier: Apache-2.0
#pragma once

// Typed C++ bindings over the embedding API (P9): component values as C++ values, host functions as
// noexcept callables, exports as typed function objects, and resources as move-only owns and copyable
// borrows, driven by one TypeOf row per C++ type: type() interns its component type in a linker's arena,
// and matches() checks a type of another arena, such as a component's, against it. A signature whose values
// hold no handle takes the direct route (D7's rule, TypedAbi.hpp): shape(), flattening(), lower(), store(),
// lift() and load() move a value straight between C++ and the callee's core values and memory. One holding
// an own or a borrow goes through canonical::Values, whose handle tables track them: write() gives a
// ValueBuilder its steps, and read() takes a ValueView apart (iterating children()).

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Inline.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/TypedAbi.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/LiftLower.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Resources.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::api::typed
{

/// No value: the payload of a result's or a variant's case that has none, or a function's absent result
/// (as void is). It is no component type of its own.
struct Unit
{
    /// All units are equal.
    bool operator==(Unit const&) const = default;
};

/// A string literal as a template argument: a variant case's label (Case).
template <std::size_t Size>
struct FixedString
{
    /// The literal's characters. Implicit, so a literal is the template argument.
    /// @param text A string literal.
    consteval FixedString(char const (&text)[Size]) noexcept { std::ranges::copy(text, characters.begin()); }

    /// The text, without the terminating zero.
    [[nodiscard]] constexpr std::string_view view() const noexcept { return { characters.data(), Size - 1 }; }

    std::array<char, Size> characters {}; ///< The literal, its terminating zero included.
};

/// One case of a variant: `std::variant<Case<"segment", Segment>, Case<"clear", Unit>>` is the variant
/// `(variant (case "segment" segment) (case "clear"))`.
template <FixedString Name, typename T>
struct Case
{
    using Payload = T;                                     ///< Its payload's type; Unit for none.
    static constexpr std::string_view Label = Name.view(); ///< Its label.

    T value {}; ///< Its payload.

    /// Two cases are equal when their payloads are.
    bool operator==(Case const&) const = default;
};

/// The rows of TypeOf: specialized for every C++ type that is a component value type.
template <typename T>
struct TypeOf;

/// A record's fields, for the embedder to specialize:
/// `static constexpr auto Fields = std::tuple { field("name", &T::member), … };`, in the type's order.
/// The record type must be default-constructible; reading assigns each field.
template <typename T>
struct Record;

/// An enum's labels, for the embedder to specialize: `static constexpr auto Labels = std::to_array<
/// std::string_view>({ … })`, the enumerators of E being 0, 1, … in the labels' order.
template <typename E>
struct Enum;

/// A flags type's labels, for the embedder to specialize as Enum's; F wraps the bitmask as its
/// `uint32_t bits` member (bit i for label i), and is built as `F { bits }`.
template <typename F>
struct Flags;

/// A variant's labels: given for every std::variant of Case alternatives.
template <typename V>
struct Variant;

/// Whether @p T is a Case.
template <typename T>
inline constexpr bool IsCase = false;

/// A Case is one.
template <FixedString Name, typename T>
inline constexpr bool IsCase<Case<Name, T>> = true;

/// The labels of a variant of Cases: theirs, in order.
template <typename... Cases>
    requires(IsCase<Cases> && ...)
struct Variant<std::variant<Cases...>>
{
    static constexpr auto Labels = std::array<std::string_view, sizeof...(Cases)> { Cases::Label... };
};

/// One field of a Record: its label and the member holding it.
template <typename Class, typename Member>
struct FieldRow
{
    using Value = Member; ///< The field's type.

    std::string_view name;  ///< Its label.
    Member Class::* member; ///< The member.
};

/// A Record field.
/// @param name Its label, kebab-case.
/// @param member The member holding it.
/// @return The field.
template <typename Class, typename Member>
[[nodiscard]] constexpr FieldRow<Class, Member> field(std::string_view name, Member Class::* member) noexcept
{
    return FieldRow<Class, Member> { .name = name, .member = member };
}

template <typename R>
class Borrow;

namespace detail
{
    struct HandleAccess;
} // namespace detail

/// An own of a resource the host holds (R12): move-only, so one C++ object names it. Dropping it
/// (typed::drop()) or passing it to a call (TypedFunction, a host function's result) consumes it, which
/// leaves the object empty; an empty own is never dropped or passed again, so no own is dropped twice.
/// An own destroyed while not empty is forgotten: the store still holds it, and a host resource's
/// destructor does not run for it.
template <typename R>
class Own
{
  public:
    /// An empty own, naming no resource: what a moved-from own is.
    Own() noexcept = default;

    Own(Own const&) = delete;
    Own& operator=(Own const&) = delete;

    /// Takes @p other's resource; @p other is left empty.
    Own(Own&& other) noexcept: _value { std::exchange(other._value, std::nullopt) } {}

    /// Takes @p other's resource, forgetting the one held (see the class); @p other is left empty.
    Own& operator=(Own&& other) noexcept
    {
        if (this != &other)
            _value = std::exchange(other._value, std::nullopt);
        return *this;
    }

    ~Own() = default;

    /// The resource's representation (checked: not empty): all 64 bits, as a guest's `(rep i64)`
    /// resource may use them. A value the guest chose is data, never narrowed here.
    [[nodiscard]] uint64_t rep() const noexcept
    {
        Require(_value.has_value());
        return _value->rep;
    }

    /// The representation of a host resource type's resource: the uint32_t the host gave it (checked:
    /// not empty, and a host type's, whose representation fits).
    [[nodiscard]] uint32_t hostRep() const noexcept
    {
        Require(_value.has_value());
        return runtime::hostRepresentation(_value->rep);
    }

    /// Whether it names no resource: moved from, consumed, or default-constructed.
    [[nodiscard]] bool isEmpty() const noexcept { return !_value.has_value(); }

    /// A borrow of its resource, to lend to a call (checked: not empty).
    [[nodiscard]] Borrow<R> borrow() const noexcept;

  private:
    friend struct detail::HandleAccess;

    explicit Own(canonical::ResourceValue value) noexcept: _value { value } {}

    std::optional<canonical::ResourceValue> _value {};
};

/// A borrow of a resource, lent for one call: copyable, as a borrow is only a name.
template <typename R>
class Borrow
{
  public:
    /// The resource's representation: all 64 bits, as a guest's `(rep i64)` resource may use them. A
    /// value the guest chose is data, never narrowed here.
    [[nodiscard]] uint64_t rep() const noexcept { return _value.rep; }

    /// The representation of a host resource type's resource: the uint32_t the host gave it (checked: a
    /// host type's, whose representation fits).
    [[nodiscard]] uint32_t hostRep() const noexcept { return runtime::hostRepresentation(_value.rep); }

    /// The handle value.
    [[nodiscard]] canonical::ResourceValue const& value() const noexcept { return _value; }

  private:
    friend struct detail::HandleAccess;

    explicit Borrow(canonical::ResourceValue value) noexcept: _value { value } {}

    canonical::ResourceValue _value;
};

namespace detail
{
    /// Whether @p T is one of the integer types a list packs its elements as (u8 … s64), which a list of T
    /// reads in one copy. Not bool or char, whose elements' values a copy would not check, nor the floats,
    /// whose NaNs a copy would not canonicalize.
    template <typename T>
    inline constexpr bool IsPackedInteger =
        std::is_same_v<T, uint8_t> || std::is_same_v<T, int8_t> || std::is_same_v<T, uint16_t>
        || std::is_same_v<T, int16_t> || std::is_same_v<T, uint32_t> || std::is_same_v<T, int32_t>
        || std::is_same_v<T, uint64_t> || std::is_same_v<T, int64_t>;

    /// What the bindings reach of Own and Borrow; not for embedders.
    struct HandleAccess
    {
        template <typename R>
        [[nodiscard]] static Own<R> own(canonical::ResourceValue value) noexcept
        {
            return Own<R> { value };
        }

        template <typename R>
        [[nodiscard]] static Borrow<R> borrow(canonical::ResourceValue value) noexcept
        {
            return Borrow<R> { value };
        }

        /// The own's handle value (checked: not empty, as writing an empty own is a precondition
        /// violation).
        template <typename R>
        [[nodiscard]] static canonical::ResourceValue const& value(Own<R> const& own) noexcept
        {
            Require(own._value.has_value());
            return *own._value;
        }

        /// Empties @p own, which was consumed.
        template <typename R>
        static void consume(Own<R>& own) noexcept
        {
            own._value.reset();
        }
    };
} // namespace detail

template <typename R>
Borrow<R> Own<R>::borrow() const noexcept
{
    Require(_value.has_value());
    auto lent = *_value;
    lent.ownership = canonical::Ownership::Borrow;
    return detail::HandleAccess::borrow<R>(lent);
}

namespace detail
{
    /// The index of @p R among @p Resources: the first that is it, or their count for none.
    template <typename R, typename... Resources>
    [[nodiscard]] consteval std::size_t indexOfType() noexcept
    {
        auto const matches = std::array<bool, sizeof...(Resources)> { std::is_same_v<R, Resources>... };
        return static_cast<std::size_t>(std::ranges::find(matches, true) - matches.begin());
    }

    /// Whether every type of @p Resources occurs once.
    template <typename... Resources>
    [[nodiscard]] consteval bool areDistinct() noexcept
    {
        auto const firsts =
            std::array<std::size_t, sizeof...(Resources)> { indexOfType<Resources, Resources...>()... };
        auto position = std::size_t { 0 };
        for (auto const first: firsts)
            if (first != position++)
                return false;
        return true;
    }
} // namespace detail

/// The host resource types the bindings name by C++ type: Own<R> and Borrow<R> for each R of
/// @p Resources are handles of the HostResourceType given for it. Unbound types do not compile.
template <typename... Resources>
class ResourceTypes
{
    static_assert(detail::areDistinct<Resources...>(), "a resource type is bound twice");

  public:
    /// No resource types.
    ResourceTypes()
        requires(sizeof...(Resources) == 0)
    = default;

    /// One resource type per R of Resources, in their order.
    /// @param types The types.
    explicit ResourceTypes(std::conditional_t<true, HostResourceType, Resources>... types)
        requires(sizeof...(Resources) > 0)
        : _types { std::move(types)... }
    {
    }

    /// Whether @p R is bound.
    template <typename R>
    [[nodiscard]] static consteval bool contains() noexcept
    {
        return detail::indexOfType<R, Resources...>() < sizeof...(Resources);
    }

    /// The resource type bound to @p R.
    template <typename R>
    [[nodiscard]] HostResourceType const& get() const noexcept
    {
        constexpr auto Index = detail::indexOfType<R, Resources...>();
        static_assert(Index < sizeof...(Resources), "the resource type is not bound");
        return _types[Index];
    }

  private:
    std::array<HostResourceType, sizeof...(Resources)> _types;
};

/// What TypeOf<T>::type() interns a type with: a linker's arena and the host resource types.
template <typename... Resources>
class TypeContext
{
  public:
    /// @param linker The linker whose arena takes the types; outlives the context.
    /// @param resources The host resource types; outlive the context.
    TypeContext(Linker& linker, ResourceTypes<Resources...> const& resources) noexcept:
        _linker { &linker }, _resources { &resources }
    {
    }

    /// The primitive @p kind.
    [[nodiscard]] types::TypeId primitive(types::ValueKind kind) const noexcept
    {
        return _linker->types().primitive(kind);
    }

    /// @p type, interned.
    /// @return Its id; or TypeLimit, naming the cap.
    /// @throws std::bad_alloc When the type cannot be stored.
    [[nodiscard]] std::expected<types::TypeId, LinkerError> intern(types::DefinedType type)
    {
        return _linker->types().intern(std::move(type)).transform_error([](types::TypeLimitError error) {
            return LinkerError { .code = LinkerErrorCode::TypeLimit,
                                 .path = {},
                                 .detail =
                                     std::string { LimitTable[static_cast<std::size_t>(error.limit)].name } };
        });
    }

    /// `own<R>`, of the resource type bound to @p R.
    template <typename R>
    [[nodiscard]] std::expected<types::TypeId, LinkerError> own()
    {
        return _linker->ownType(_resources->template get<R>());
    }

    /// `borrow<R>`, of the resource type bound to @p R.
    template <typename R>
    [[nodiscard]] std::expected<types::TypeId, LinkerError> borrow()
    {
        return _linker->borrowType(_resources->template get<R>());
    }

  private:
    Linker* _linker;
    ResourceTypes<Resources...> const* _resources;
};

/// What TypeOf<T>::matches() checks a type against by structure alone: the types of @p arena, every
/// handle by its kind.
class StructuralMatch
{
  public:
    /// @param arena The types; outlive the match.
    explicit StructuralMatch(types::TypeArena const& arena) noexcept: _arena { &arena } {}

    /// The type @p id.
    [[nodiscard]] types::DefinedType const& operator[](types::TypeId id) const { return (*_arena)[id]; }

    /// Every handle matches by its kind.
    template <typename R>
    [[nodiscard]] static bool resourceMatches(types::TypeId) noexcept
    {
        return true;
    }

  private:
    types::TypeArena const* _arena;
};

/// What TypedFunction::bind() checks a function's types against: their structure, and for Own<R> and
/// Borrow<R> of a host resource type bound in @p Resources, that the handle names that resource type in the
/// instance's store. A resource the guest defines, which no HostResourceType stands for, matches by kind.
template <typename... Resources>
class BoundMatch
{
  public:
    /// @param arena The function's types.
    /// @param instance The instance it was found in.
    /// @param function The function.
    /// @param resources The host resource types; all four outlive the match.
    BoundMatch(types::TypeArena const& arena,
               ComponentInstance const& instance,
               ComponentFunction const& function,
               ResourceTypes<Resources...> const& resources) noexcept:
        _arena { &arena }, _instance { &instance }, _function { &function }, _resources { &resources }
    {
    }

    /// The type @p id.
    [[nodiscard]] types::DefinedType const& operator[](types::TypeId id) const { return (*_arena)[id]; }

    /// Whether the handle type @p handle names @p R's host resource type, when @p R is one.
    template <typename R>
    [[nodiscard]] bool resourceMatches(types::TypeId handle) const
    {
        if constexpr (!ResourceTypes<Resources...>::template contains<R>())
            return true;
        else
        {
            auto const named = _instance->resourceTypeOf(*_function, handle);
            return named.has_value() && named == _instance->hostResourceTypeOf(_resources->template get<R>());
        }
    }

  private:
    types::TypeArena const* _arena;
    ComponentInstance const* _instance;
    ComponentFunction const* _function;
    ResourceTypes<Resources...> const* _resources;
};

namespace detail
{
    using types::TypeId;
    using types::ValueKind;

    /// A list's or a map's count as begin() takes it: one past what fits is refused by the builder, as
    /// too many children follow.
    [[nodiscard]] inline uint32_t countOf(std::size_t size) noexcept
    {
        return static_cast<uint32_t>(std::min<std::size_t>(size, std::numeric_limits<uint32_t>::max()));
    }

    /// A scalar's bits as ValueBuilder::scalar() takes them.
    template <typename T>
    [[nodiscard]] constexpr uint64_t bitsOf(T value) noexcept
    {
        if constexpr (std::is_same_v<T, bool>)
            return value ? 1 : 0;
        else if constexpr (std::is_same_v<T, float>)
            return std::bit_cast<uint32_t>(value);
        else if constexpr (std::is_same_v<T, double>)
            return std::bit_cast<uint64_t>(value);
        else if constexpr (std::is_same_v<T, char32_t>)
            return value;
        else
            return static_cast<uint64_t>(static_cast<std::make_unsigned_t<T>>(value));
    }

    /// Whether @p type's labels are @p labels, in order.
    [[nodiscard]] inline bool labelsAre(types::DefinedType const& type,
                                        std::span<std::string_view const> labels)
    {
        return std::ranges::equal(
            type.labels, labels, std::equal_to {}, [](types::SharedName const& name) -> std::string_view {
                return name.str();
            });
    }

    /// The labels as an arena holds them.
    [[nodiscard]] inline std::vector<types::SharedName> sharedLabels(std::span<std::string_view const> labels)
    {
        auto shared = std::vector<types::SharedName> {};
        shared.reserve(labels.size());
        for (auto const label: labels)
            shared.emplace_back(std::string { label });
        return shared;
    }

    /// The type of a payload: none for Unit.
    template <typename T, typename Context>
    [[nodiscard]] std::expected<std::optional<TypeId>, LinkerError> payloadType(Context& context)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return std::optional<TypeId> {};
        else
            return TypeOf<T>::type(context).transform([](TypeId id) { return std::optional { id }; });
    }

    /// Calls @p visit with every own @p value holds, in order: nothing for a type that holds none.
    template <typename T, typename Held, typename F>
    void forEachOwn(Held& value, F& visit)
    {
        if constexpr (TypeOf<T>::HoldsOwn)
            TypeOf<T>::visitOwns(value, visit);
    }

    /// Whether @p value holds an empty own, which no call or result may pass.
    template <typename T>
    [[nodiscard]] bool holdsEmptyOwn(T const& value)
    {
        auto empty = false;
        auto const visit = [&empty](auto const& own) {
            empty = empty || own.isEmpty();
        };
        forEachOwn<T>(value, visit);
        return empty;
    }

    /// The types of @p Ts, as a DefinedType's children; none for a Unit.
    template <typename... Ts, typename Context>
    [[nodiscard]] std::expected<std::vector<std::optional<TypeId>>, LinkerError> childTypes(Context& context)
    {
        auto children = std::vector<std::optional<TypeId>> {};
        auto failure = std::optional<LinkerError> {};
        [[maybe_unused]] auto const add = [&]<typename T>() {
            if (failure)
                return;
            auto child = payloadType<T>(context);
            if (child)
                children.push_back(*child);
            else
                failure = std::move(child.error());
        };
        (add.template operator()<Ts>(), ...);
        if (failure)
            return std::unexpected { std::move(*failure) };
        return children;
    }

    /// @p type, of @p kind with @p Ts's types as its children and @p labels, interned.
    template <typename... Ts, typename Context>
    [[nodiscard]] std::expected<TypeId, LinkerError> compoundType(
        Context& context, ValueKind kind, std::span<std::string_view const> labels = {})
    {
        return childTypes<Ts...>(context).and_then([&](std::vector<std::optional<TypeId>> children) {
            return context.intern(types::DefinedType {
                .kind = kind, .children = std::move(children), .labels = sharedLabels(labels) });
        });
    }

    /// Whether a payload's type of another arena is @p T's: none for Unit.
    template <typename T, typename Match>
    [[nodiscard]] bool payloadMatches(Match const& arena, std::optional<TypeId> type)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return !type.has_value();
        else
            return type.has_value() && TypeOf<T>::matches(arena, *type);
    }

    /// Whether @p type is of @p kind with @p Ts's types as its children.
    template <typename... Ts, typename Match>
    [[nodiscard]] bool compoundMatches(Match const& arena, TypeId type, ValueKind kind)
    {
        auto const& defined = arena[type];
        if (defined.kind != kind || defined.children.size() != sizeof...(Ts))
            return false;
        [[maybe_unused]] auto child = defined.children.begin();
        return (payloadMatches<Ts>(arena, *child++) && ...);
    }

    /// Writes a payload: nothing for Unit.
    template <typename T>
    void writePayload(canonical::ValueBuilder& builder, T const& value)
    {
        if constexpr (!std::is_same_v<T, Unit>)
            TypeOf<T>::write(builder, value);
    }

    /// Reads the payload of a variant's, an option's or a result's case @p view holds.
    template <typename T>
    [[nodiscard]] std::optional<T> readPayload(canonical::ValueView view)
    {
        auto const payload = view.payload();
        if constexpr (std::is_same_v<T, Unit>)
            return payload ? std::nullopt : std::optional { Unit {} };
        else
            return payload ? TypeOf<T>::read(*payload) : std::nullopt;
    }

    /// Reads @p views' values, one per T of @p Ts, in order; stops at the first that is not of its type.
    template <typename... Ts, typename Views>
    [[nodiscard]] std::optional<std::tuple<Ts...>> readSequence(Views views)
    {
        auto values = std::tuple<std::optional<Ts>...> {};
        auto at = views.begin();
        auto valid = true;
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            // Unused for a function of no parameters, whose fold expands to nothing.
            [[maybe_unused]] auto const readOne = [&]<std::size_t I>() {
                if (!valid)
                    return;
                using T = std::tuple_element_t<I, std::tuple<Ts...>>;
                std::get<I>(values) = TypeOf<T>::read(*at);
                valid = std::get<I>(values).has_value();
                ++at;
            };
            (readOne.template operator()<Index>(), ...);
        }(std::index_sequence_for<Ts...> {});
        if (!valid)
            return std::nullopt;
        return std::apply([](auto&... value) { return std::tuple<Ts...> { std::move(*value)... }; }, values);
    }

    /// The roots of a Values, as a forward range of views.
    class RootRange
    {
      public:
        explicit RootRange(canonical::Values const& values) noexcept: _values { &values } {}

        class Iterator
        {
          public:
            Iterator(canonical::Values const& values, std::size_t index) noexcept:
                _values { &values }, _index { index }
            {
            }
            [[nodiscard]] canonical::ValueView operator*() const { return _values->root(_index); }
            Iterator& operator++() noexcept
            {
                ++_index;
                return *this;
            }

          private:
            canonical::Values const* _values;
            std::size_t _index;
        };

        [[nodiscard]] Iterator begin() const noexcept { return Iterator { *_values, 0 }; }

      private:
        canonical::Values const* _values;
    };

    // ---- the direct route (TypedAbi.hpp): each row's shape, flattening, checks, lowering and lift

    /// Whether @p T's row lowers and lifts directly, without a canonical::Values: every row but the
    /// handles', and every compound of rows that do. A value that crosses a call as a handle takes the
    /// Values route, whose handle tables track it.
    template <typename T>
    concept IsDirectRow = requires { TypeOf<T>::shape(); };

    /// Whether a payload lowers and lifts directly: none (Unit), or a direct row.
    template <typename T>
    concept IsDirectPayload = std::is_same_v<T, Unit> || IsDirectRow<T>;

    /// The footprint of a payload: none for Unit.
    template <typename T>
    [[nodiscard]] consteval Shape payloadShape() noexcept
    {
        if constexpr (std::is_same_v<T, Unit>)
            return Shape {};
        else
            return TypeOf<T>::shape();
    }

    /// The flattening of a payload: none for Unit.
    template <typename T>
    [[nodiscard]] consteval auto payloadFlattening() noexcept
    {
        if constexpr (std::is_same_v<T, Unit>)
            return std::array<CoreValueKind, 0> {};
        else
            return TypeOf<T>::flattening();
    }

    /// The scratch buffers a payload's lowering or lift leases at once at most: none for Unit.
    template <typename T>
    [[nodiscard]] consteval std::size_t payloadScratchDepth() noexcept
    {
        if constexpr (std::is_same_v<T, Unit>)
            return 0;
        else
            return TypeOf<T>::scratchDepth();
    }

    /// Whether @p value may cross a call (a char is a scalar value, a string UTF-8, an enum one of its
    /// cases, a flags value none of its bits past its labels, a list at most 2^32 - 1 long): what the
    /// Values route's builder refuses otherwise, before the call begins.
    template <typename T>
    [[nodiscard]] bool isValidPayload(T const& value) noexcept
    {
        if constexpr (std::is_same_v<T, Unit>)
            return true;
        else
            return TypeOf<T>::isValid(value);
    }

    /// Lowers a payload into flat core values: nothing for Unit.
    template <typename T>
    [[nodiscard]] std::expected<void, Trap> lowerPayload(Lowering& lowering, T const& value, FlatWriter& out)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return {};
        else
            return TypeOf<T>::lower(lowering, value, out);
    }

    /// Stores a payload at @p at, its footprint: nothing for Unit.
    template <typename T>
    [[nodiscard]] std::expected<void, Trap> storePayload(Lowering& lowering,
                                                         T const& value,
                                                         std::span<std::byte> at)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return {};
        else
            return TypeOf<T>::store(lowering, value, at);
    }

    /// Lifts a payload from flat core values, counting its value's bytes: Unit for none.
    template <typename T>
    [[nodiscard]] std::expected<T, Trap> liftPayload(Lifting& lifting, FlatReader& in)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return Unit {};
        else
        {
            lifting.count(TypeOf<T>::valueBytes());
            return TypeOf<T>::lift(lifting, in);
        }
    }

    /// Loads a payload from @p at, its footprint, counting its value's bytes: Unit for none.
    template <typename T>
    [[nodiscard]] std::expected<T, Trap> loadPayload(Lifting& lifting, std::span<std::byte const> at)
    {
        if constexpr (std::is_same_v<T, Unit>)
            return Unit {};
        else
        {
            lifting.count(TypeOf<T>::valueBytes());
            return TypeOf<T>::load(lifting, at);
        }
    }

    /// Lifts one value of each of @p Ts in order, @p liftOne lifting the I-th (called as
    /// `liftOne.template operator()<I, T>()`), and stops at the first trap.
    template <typename... Ts, typename LiftOne>
    [[nodiscard]] std::expected<std::tuple<Ts...>, Trap> liftEach(LiftOne const& liftOne)
    {
        auto values = std::tuple<std::optional<Ts>...> {};
        auto failure = std::optional<Trap> {};
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            // Unused for no values, whose fold expands to nothing.
            [[maybe_unused]] auto const one = [&]<std::size_t I>() {
                if (failure)
                    return;
                using T = std::tuple_element_t<I, std::tuple<Ts...>>;
                auto value = liftOne.template operator()<I, T>();
                if (value)
                    std::get<I>(values).emplace(std::move(*value));
                else
                    failure = std::move(value.error());
            };
            (one.template operator()<Index>(), ...);
        }(std::index_sequence_for<Ts...> {});
        if (failure)
            return std::unexpected { std::move(*failure) };
        return std::apply([](auto&... value) { return std::tuple<Ts...> { std::move(*value)... }; }, values);
    }

    /// Runs @p step for each index from @p First to @p Count in order, and stops at the first trap: a chain
    /// of calls, as CasesRow::withCase(), with no trap held aside and moved (Task 23b: a single step is the
    /// step itself).
    template <std::size_t First, std::size_t Count, typename Step>
    [[nodiscard]] std::expected<void, Trap> forEachIndexFrom(Step const& step)
    {
        if constexpr (First == Count)
            return {};
        else if constexpr (First + 1 == Count)
            return step.template operator()<First>();
        else
        {
            if (auto done = step.template operator()<First>(); !done)
                return done;
            return forEachIndexFrom<First + 1, Count>(step);
        }
    }

    /// Runs @p step for each of @p Count indices in order, and stops at the first trap.
    template <std::size_t Count, typename Step>
    [[nodiscard]] std::expected<void, Trap> forEachIndex(Step const& step)
    {
        return forEachIndexFrom<0, Count>(step);
    }

    /// Lowers a list's @p count elements into a block the side's `realloc` allocates (store_list_into_range),
    /// @p storeOne storing the I-th at the footprint it is given, zeroed first; the elements go through a
    /// scratch buffer, one write per buffer, so no element straddles a write.
    /// @return The block's address and @p count.
    template <typename StoreOne>
    [[nodiscard]] std::expected<std::pair<uint32_t, uint32_t>, Trap> lowerElements(Lowering& lowering,
                                                                                   std::size_t count,
                                                                                   Shape element,
                                                                                   StoreOne const& storeOne)
    {
        auto const block = allocate(lowering, uint64_t { count } * element.size, element.alignment);
        if (!block)
            return std::unexpected { block.error() };
        auto const length = static_cast<uint32_t>(count);
        // No component type is empty: an element takes a byte at least.
        Require(element.size != 0);
        if (count == 0)
            return std::pair { *block, length };
        auto const lease = lowering.context.scratch.lease();
        auto const perBuffer = canonical::ScratchPool::BufferBytes / element.size;
        auto written = std::size_t { 0 };
        while (written < count)
        {
            auto const elements = std::min(perBuffer, count - written);
            auto const buffer = lease.bytes().first(elements * element.size);
            std::ranges::fill(buffer, std::byte {});
            for (auto const index: std::views::iota(std::size_t { 0 }, elements))
            {
                if (auto stored =
                        storeOne(written + index, buffer.subspan(index * element.size, element.size));
                    !stored)
                    return std::unexpected { std::move(stored.error()) };
            }
            auto const address = static_cast<uint32_t>(*block + (written * element.size));
            if (auto flushed = writeBlock(lowering, address, buffer); !flushed)
                return std::unexpected { std::move(flushed.error()) };
            written += elements;
        }
        return std::pair { *block, length };
    }

    /// Lifts a list's @p length elements from @p address (load_list_from_range), checked whole first, then
    /// read a scratch buffer at a time, @p loadOne loading each element from its footprint in order.
    template <typename LoadOne>
    [[nodiscard]] std::expected<void, Trap> liftElements(
        Lifting& lifting, uint32_t address, uint32_t length, Shape element, LoadOne const& loadOne)
    {
        // No component type is empty: an element takes a byte at least.
        Require(element.size != 0);
        auto const lease = lifting.context().scratch.lease();
        auto const perBuffer = canonical::ScratchPool::BufferBytes / element.size;
        auto read = std::size_t { 0 };
        while (read < length)
        {
            auto const elements = std::min<std::size_t>(perBuffer, length - read);
            auto const buffer = lease.bytes().first(elements * element.size);
            if (auto copied =
                    readBlock(lifting, static_cast<uint32_t>(address + (read * element.size)), buffer);
                !copied)
                return copied;
            for (auto const index: std::views::iota(std::size_t { 0 }, elements))
            {
                if (auto loaded = loadOne(
                        std::span<std::byte const> { buffer.subspan(index * element.size, element.size) });
                    !loaded)
                    return loaded;
            }
            read += elements;
        }
        return {};
    }

    /// A string's or a list's pointer and length from flat core values.
    [[nodiscard]] inline std::pair<uint32_t, uint32_t> liftPair(FlatReader& in) noexcept
    {
        auto const pointer = static_cast<uint32_t>(in.next());
        return { pointer, static_cast<uint32_t>(in.next()) };
    }

    /// A string's or a list's pointer and length from memory.
    [[nodiscard]] inline std::pair<uint32_t, uint32_t> loadPair(std::span<std::byte const> at) noexcept
    {
        return { static_cast<uint32_t>(littleEndianBits(at.first(4))),
                 static_cast<uint32_t>(littleEndianBits(at.subspan(4, 4))) };
    }

    /// Writes a pointer and a length as flat core values.
    inline void lowerPair(FlatWriter& out, std::pair<uint32_t, uint32_t> pair) noexcept
    {
        out.push(CoreValueKind::I32, pair.first);
        out.push(CoreValueKind::I32, pair.second);
    }

    /// Writes a pointer and a length into memory.
    inline void storePair(std::span<std::byte> at, std::pair<uint32_t, uint32_t> pair) noexcept
    {
        putLittleEndian(at.first(4), pair.first);
        putLittleEndian(at.subspan(4, 4), pair.second);
    }

    /// The footprint and flattening a string or a list has: a pointer and a length.
    inline constexpr auto PairShape = Shape { .size = 8, .alignment = 4 };
    inline constexpr auto PairFlattening = std::array { CoreValueKind::I32, CoreValueKind::I32 };

    /// The rows of the cases of a variant, an option or a result: the payloads @p Payloads, in order,
    /// with the case index @p index of @p value. Lowered: the discriminant, the case's payload, the slots
    /// joined; stored: the discriminant, the payload at its offset; lifted and loaded in reverse.
    template <typename... Payloads>
    struct CasesRow
    {
        static constexpr auto Count = sizeof...(Payloads);
        static constexpr auto Shapes = std::array<Shape, Count> { payloadShape<Payloads>()... };
        static constexpr auto Flattening = variantFlattening(payloadFlattening<Payloads>()...);
        static constexpr auto Footprint = casesShape(Shapes);
        static constexpr auto PayloadOffset = payloadOffset(Shapes);
        static constexpr auto DiscriminantBytes = discriminantBytes(Count);

        /// Whether case @p Index's payload flattens to the first of the joined slots as they are: then its
        /// slots need no conversion, only the rest of them zero.
        template <std::size_t Index>
        [[nodiscard]] static consteval bool fillsJoinedSlots() noexcept
        {
            constexpr auto Payload =
                payloadFlattening<std::tuple_element_t<Index, std::tuple<Payloads...>>>();
            for (auto const slot: std::views::iota(std::size_t { 0 }, Payload.size()))
            {
                if (Payload[slot] != Flattening[1 + slot])
                    return false;
            }
            return true;
        }

        /// Lowers case @p Index, whose payload @p lowerOne lowers (lower_flat_variant): the discriminant, the
        /// payload, its slots given the joined types where theirs differ, and the rest of them zero.
        template <std::size_t Index, typename LowerOne>
        [[nodiscard]] static std::expected<void, Trap> lowerCase(FlatWriter& out, LowerOne const& lowerOne)
        {
            out.push(CoreValueKind::I32, Index);
            auto const first = out.written();
            if (auto lowered = lowerOne(); !lowered)
                return lowered;
            constexpr auto Joined = std::span { Flattening }.subspan(1);
            if constexpr (fillsJoinedSlots<Index>())
            {
                constexpr auto Filled =
                    payloadFlattening<std::tuple_element_t<Index, std::tuple<Payloads...>>>().size();
                for (auto const kind: Joined.subspan(Filled))
                    out.push(kind, 0);
            }
            else
                out.join(first, Joined);
            return {};
        }

        /// Calls @p perCase for case @p index (checked: one of the cases), as
        /// `perCase.template operator()<Index>()`, and returns what it returns: a chain of comparisons, with
        /// no outcome held aside and moved.
        template <typename PerCase>
        [[nodiscard]] static auto withCase(std::size_t index, PerCase const& perCase)
        {
            Require(index < Count);
            return caseFrom<0>(index, perCase);
        }

      private:
        /// withCase() from case @p First on.
        template <std::size_t First, typename PerCase>
        [[nodiscard]] static auto caseFrom(std::size_t index, PerCase const& perCase)
        {
            if constexpr (First + 1 == Count)
                return perCase.template operator()<First>();
            else
            {
                if (index == First)
                    return perCase.template operator()<First>();
                return caseFrom<First + 1>(index, perCase);
            }
        }

      public:
        /// Stores case @p index, whose payload @p storeOne stores at the footprint it is given.
        template <typename StoreOne>
        [[nodiscard]] static std::expected<void, Trap> store(std::size_t index,
                                                             std::span<std::byte> at,
                                                             StoreOne const& storeOne)
        {
            putLittleEndian(at.first(DiscriminantBytes), index);
            return storeOne(at.subspan(PayloadOffset));
        }

        /// The case index a lift reads, checked against the cases.
        [[nodiscard]] static std::expected<std::size_t, Trap> liftedCase(FlatReader& in)
        {
            auto const discriminant = static_cast<uint32_t>(in.next());
            if (discriminant >= Count)
                return std::unexpected { invalidDiscriminant(discriminant, Count) };
            return discriminant;
        }

        /// The case index a load reads, checked against the cases.
        [[nodiscard]] static std::expected<std::size_t, Trap> loadedCase(std::span<std::byte const> at)
        {
            auto const discriminant = littleEndianBits(at.first(DiscriminantBytes));
            if (discriminant >= Count)
                return std::unexpected { invalidDiscriminant(discriminant, Count) };
            return static_cast<std::size_t>(discriminant);
        }

        /// Lifts the payload of case @p Index from its slots, then skips past the slots it left unused.
        template <std::size_t Index>
        [[nodiscard]] static auto liftCase(Lifting& lifting, FlatReader& in)
        {
            using Payload = std::tuple_element_t<Index, std::tuple<Payloads...>>;
            auto const first = in.position();
            auto payload = liftPayload<Payload>(lifting, in);
            if (payload)
                in.skipTo(first + Flattening.size() - 1);
            return payload;
        }

        /// Loads the payload of case @p Index.
        template <std::size_t Index>
        [[nodiscard]] static auto loadCase(Lifting& lifting, std::span<std::byte const> at)
        {
            using Payload = std::tuple_element_t<Index, std::tuple<Payloads...>>;
            return loadPayload<Payload>(lifting, at.subspan(PayloadOffset, Shapes[Index].size));
        }
    };

    /// The rows of values side by side, a tuple's or a record's: their footprints, offsets and flattening.
    template <typename... Ts>
    struct FieldsRow
    {
        static constexpr auto Shapes = std::array<Shape, sizeof...(Ts)> { TypeOf<Ts>::shape()... };
        static constexpr auto Footprint = fieldsShape(Shapes);
        static constexpr auto Offsets = fieldOffsets(Shapes);
        static constexpr auto Flattening = concatenated(TypeOf<Ts>::flattening()...);

        /// The footprint of field @p Index within @p at, the fields' own.
        template <std::size_t Index, typename Bytes>
        [[nodiscard]] static auto fieldAt(Bytes at) noexcept
        {
            return at.subspan(Offsets[Index], Shapes[Index].size);
        }
    };

    /// The scalar rows: a C++ arithmetic type and its primitive kind.
    template <typename T, ValueKind Kind>
    struct ScalarRow
    {
        static constexpr bool HoldsOwn = false; ///< Whether its values may hold an own.

        template <typename Context>
        [[nodiscard]] static std::expected<TypeId, LinkerError> type(Context& context)
        {
            return context.primitive(Kind);
        }

        /// The core type it flattens to.
        [[nodiscard]] static consteval CoreValueKind coreKind() noexcept
        {
            if constexpr (std::is_same_v<T, float>)
                return CoreValueKind::F32;
            else if constexpr (std::is_same_v<T, double>)
                return CoreValueKind::F64;
            else if constexpr (sizeof(T) == 8)
                return CoreValueKind::I64;
            else
                return CoreValueKind::I32;
        }

        [[nodiscard]] static consteval Shape shape() noexcept
        {
            return Shape { .size = sizeof(T), .alignment = sizeof(T) };
        }

        [[nodiscard]] static consteval auto flattening() noexcept { return std::array { coreKind() }; }

        /// The scratch buffers its lowering or lift leases at once at most.
        [[nodiscard]] static consteval std::size_t scratchDepth() noexcept { return 0; }

        /// The bytes a lift charges for one value besides what it holds: its node (detail::NodeBytes).
        [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return NodeBytes; }

        [[nodiscard]] static bool isValid(T const& value) noexcept
        {
            if constexpr (std::is_same_v<T, char32_t>)
                return isScalarValue(value);
            else
                return true;
        }

        /// Its bits as it is lowered: a bool as 0 or 1, a NaN canonical, a signed integer sign-extended
        /// (lower_flat_signed), of which a core value or memory takes the low bits.
        [[nodiscard]] static uint64_t loweredBits(T value) noexcept
        {
            if constexpr (std::is_same_v<T, bool>)
                return value ? 1 : 0;
            else if constexpr (std::is_floating_point_v<T>)
                return canonicalBits(value);
            else if constexpr (std::is_signed_v<T>)
                return static_cast<uint64_t>(static_cast<int64_t>(value));
            else
                return static_cast<uint64_t>(value);
        }

        /// Its value from the low bits of @p bits: an integer wraps to its width, a bool is any nonzero
        /// value, a NaN is canonicalized, a char traps past U+10FFFF and on surrogates.
        [[nodiscard]] static std::expected<T, Trap> fromBits(uint64_t bits)
        {
            if constexpr (std::is_same_v<T, bool>)
                return static_cast<uint32_t>(bits) != 0;
            else if constexpr (std::is_same_v<T, float>)
                return std::bit_cast<float>(canonicalBits(std::bit_cast<float>(static_cast<uint32_t>(bits))));
            else if constexpr (std::is_same_v<T, double>)
                return std::bit_cast<double>(canonicalBits(std::bit_cast<double>(bits)));
            else if constexpr (std::is_same_v<T, char32_t>)
                return charOf(static_cast<uint32_t>(bits));
            else
                return static_cast<T>(static_cast<std::make_unsigned_t<T>>(bits));
        }

        [[nodiscard]] static std::expected<void, Trap> lower(Lowering&, T const& value, FlatWriter& out)
        {
            out.push(coreKind(), loweredBits(value));
            return {};
        }

        [[nodiscard]] static std::expected<void, Trap> store(Lowering&,
                                                             T const& value,
                                                             std::span<std::byte> at)
        {
            putLittleEndian(at.first(sizeof(T)), loweredBits(value));
            return {};
        }

        [[nodiscard]] static std::expected<T, Trap> lift(Lifting&, FlatReader& in)
        {
            return fromBits(in.next());
        }

        [[nodiscard]] static std::expected<T, Trap> load(Lifting&, std::span<std::byte const> at)
        {
            return fromBits(littleEndianBits(at.first(sizeof(T))));
        }

        static void write(canonical::ValueBuilder& builder, T const& value) { builder.scalar(bitsOf(value)); }

        [[nodiscard]] static std::optional<T> read(canonical::ValueView view)
        {
            if (view.kind() != Kind)
                return std::nullopt;
            return view.template scalar<T>();
        }

        template <typename Match>
        [[nodiscard]] static bool matches(Match const& arena, TypeId type)
        {
            return arena[type].kind == Kind;
        }
    };

    /// Whether @p T is one of the fundamental integer types (signed char … unsigned long long, whatever
    /// the fixed-width aliases and std::size_t name on a platform), not bool or a character type.
    template <typename T>
    concept IsIntegerRow = std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>
                           && !std::is_same_v<T, wchar_t> && !std::is_same_v<T, char8_t>
                           && !std::is_same_v<T, char16_t> && !std::is_same_v<T, char32_t> && sizeof(T) <= 8;

    /// The value kind of an integer type: by its width and signedness.
    template <IsIntegerRow T>
    [[nodiscard]] consteval ValueKind integerKind() noexcept
    {
        constexpr auto Signed = std::is_signed_v<T>;
        if constexpr (sizeof(T) == 1)
            return Signed ? ValueKind::S8 : ValueKind::U8;
        else if constexpr (sizeof(T) == 2)
            return Signed ? ValueKind::S16 : ValueKind::U16;
        else if constexpr (sizeof(T) == 4)
            return Signed ? ValueKind::S32 : ValueKind::U32;
        else
            return Signed ? ValueKind::S64 : ValueKind::U64;
    }

    /// The handle rows: Own<R> and Borrow<R>.
    template <typename Handle, typename R, ValueKind Kind>
    struct HandleRow
    {
        static constexpr bool HoldsOwn = Kind == ValueKind::Own;

        /// Calls @p visit with the own @p value is.
        template <typename Held, typename F>
        static void visitOwns(Held& value, F& visit)
        {
            visit(value);
        }

        template <typename Context>
        [[nodiscard]] static std::expected<TypeId, LinkerError> type(Context& context)
        {
            if constexpr (Kind == ValueKind::Own)
                return context.template own<R>();
            else
                return context.template borrow<R>();
        }

        static void write(canonical::ValueBuilder& builder, Handle const& value)
        {
            if constexpr (Kind == ValueKind::Own)
                builder.resource(HandleAccess::value(value));
            else
                builder.resource(value.value());
        }

        [[nodiscard]] static std::optional<Handle> read(canonical::ValueView view)
        {
            if (view.kind() != Kind)
                return std::nullopt;
            if constexpr (Kind == ValueKind::Own)
                return HandleAccess::own<R>(view.resource());
            else
                return HandleAccess::borrow<R>(view.resource());
        }

        template <typename Match>
        [[nodiscard]] static bool matches(Match const& arena, TypeId type)
        {
            return arena[type].kind == Kind && arena.template resourceMatches<R>(type);
        }
    };
} // namespace detail

// clang-format off
template <> struct TypeOf<bool>: detail::ScalarRow<bool, types::ValueKind::Bool> {};
template <detail::IsIntegerRow T> struct TypeOf<T>: detail::ScalarRow<T, detail::integerKind<T>()> {};
template <> struct TypeOf<float>: detail::ScalarRow<float, types::ValueKind::F32> {};
template <> struct TypeOf<double>: detail::ScalarRow<double, types::ValueKind::F64> {};
template <> struct TypeOf<char32_t>: detail::ScalarRow<char32_t, types::ValueKind::Char> {};
template <typename R> struct TypeOf<Own<R>>: detail::HandleRow<Own<R>, R, types::ValueKind::Own> {};
template <typename R> struct TypeOf<Borrow<R>>: detail::HandleRow<Borrow<R>, R, types::ValueKind::Borrow> {};
// clang-format on

/// `string`, as UTF-8.
template <>
struct TypeOf<std::string>
{
    static constexpr bool HoldsOwn = false;

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return context.primitive(types::ValueKind::String);
    }

    // constexpr, not consteval as the templated rows': a row of no template is emitted whether used or not,
    // so its tests call these at run time.
    [[nodiscard]] static constexpr detail::Shape shape() noexcept { return detail::PairShape; }
    [[nodiscard]] static constexpr auto flattening() noexcept { return detail::PairFlattening; }
    /// One: the buffer its lowering writes through.
    [[nodiscard]] static constexpr std::size_t scratchDepth() noexcept { return 1; }
    /// Its node and range; its bytes are charged as it is lifted.
    [[nodiscard]] static constexpr uint64_t valueBytes() noexcept
    {
        return detail::NodeBytes + detail::RangeBytes;
    }

    [[nodiscard]] static bool isValid(std::string const& value) noexcept
    {
        return detail::isStringValue(value);
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::string const& value,
                                                                 detail::FlatWriter& out)
    {
        return detail::storeText(lowering, value).transform([&](auto pair) { detail::lowerPair(out, pair); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::string const& value,
                                                                 std::span<std::byte> at)
    {
        return detail::storeText(lowering, value).transform([&](auto pair) { detail::storePair(at, pair); });
    }

    [[nodiscard]] static std::expected<std::string, detail::Trap> lift(detail::Lifting& lifting,
                                                                       detail::FlatReader& in)
    {
        auto const [pointer, units] = detail::liftPair(in);
        return detail::loadText(lifting, pointer, units);
    }

    [[nodiscard]] static std::expected<std::string, detail::Trap> load(detail::Lifting& lifting,
                                                                       std::span<std::byte const> at)
    {
        auto const [pointer, units] = detail::loadPair(at);
        return detail::loadText(lifting, pointer, units);
    }

    static void write(canonical::ValueBuilder& builder, std::string const& value) { builder.string(value); }

    [[nodiscard]] static std::optional<std::string> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::String)
            return std::nullopt;
        auto text = view.string().utf8();
        if (!text)
            return std::nullopt;
        return std::move(*text);
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return arena[type].kind == types::ValueKind::String;
    }
};

/// `list<T>`.
template <typename T>
struct TypeOf<std::vector<T>>
{
    static constexpr bool HoldsOwn = TypeOf<T>::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        for (auto& element: value)
            detail::forEachOwn<T>(element, visit);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<T>(context, types::ValueKind::List);
    }

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectRow<T> && TypeOf<T>::shape().size <= canonical::ScratchPool::BufferBytes)
    {
        return detail::PairShape;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return detail::PairFlattening; }

    /// None for integers, copied straight; else one for the elements, and what an element leases.
    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        if constexpr (detail::IsPackedInteger<T>)
            return 0;
        else
            return 1 + TypeOf<T>::scratchDepth();
    }

    /// Its node and range; its elements are charged as it is lifted.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept
    {
        return detail::NodeBytes + detail::RangeBytes;
    }

    [[nodiscard]] static bool isValid(std::vector<T> const& value) noexcept
    {
        return value.size() <= std::numeric_limits<uint32_t>::max()
               && std::ranges::all_of(value, [](T const& element) { return TypeOf<T>::isValid(element); });
    }

    /// Lowers the list into a block (store_list_into_range): a list of integers in host order straight
    /// from its elements, a granule at a time; any other element by element through a scratch buffer.
    [[nodiscard]] ISOLINE_HOT static std::expected<std::pair<uint32_t, uint32_t>, detail::Trap> lowerList(
        detail::Lowering& lowering, std::vector<T> const& value)
    {
        if constexpr (detail::IsPackedInteger<T> && std::endian::native == std::endian::little)
        {
            auto const bytes = std::as_bytes(std::span { value });
            auto const block = detail::allocate(lowering, bytes.size(), sizeof(T));
            if (!block)
                return std::unexpected { block.error() };
            auto written = std::size_t { 0 };
            while (written < bytes.size())
            {
                auto const count = std::min<std::size_t>(bytes.size() - written, isoline::api::BulkPollBytes);
                if (auto copied = detail::writeBlock(
                        lowering, static_cast<uint32_t>(*block + written), bytes.subspan(written, count));
                    !copied)
                    return std::unexpected { std::move(copied.error()) };
                written += count;
            }
            return std::pair { *block, static_cast<uint32_t>(value.size()) };
        }
        else
            return detail::lowerElements(
                lowering, value.size(), TypeOf<T>::shape(), [&](std::size_t index, std::span<std::byte> at) {
                    return TypeOf<T>::store(lowering, value[index], at);
                });
    }

    /// Lifts the list at @p pointer of @p length elements (load_list_from_range): checked whole, then
    /// charged, before a byte of it is allocated; a list of integers read straight into its elements.
    [[nodiscard]] ISOLINE_HOT static std::expected<std::vector<T>, detail::Trap> liftList(
        detail::Lifting& lifting, uint32_t pointer, uint32_t length)
    {
        constexpr auto Element = TypeOf<T>::shape();
        if (auto inRange =
                canonical::checkList(lifting.context(), pointer, length, Element.size, Element.alignment);
            !inRange)
            return std::unexpected { std::move(inRange.error()) };
        // As a Values holds them, integers packed at their width and other elements as values; or the
        // vector's own elements, where those are larger.
        constexpr auto ElementBytes = detail::IsPackedInteger<T>
                                          ? uint64_t { sizeof(T) }
                                          : std::max<uint64_t>(TypeOf<T>::valueBytes(), sizeof(T));
        if (auto charged = lifting.charge(uint64_t { length } * ElementBytes); !charged)
            return std::unexpected { std::move(charged.error()) };
        if constexpr (detail::IsPackedInteger<T>)
        {
            auto elements = std::vector<T>(length);
            auto const bytes = std::as_writable_bytes(std::span { elements });
            auto read = std::size_t { 0 };
            while (read < bytes.size())
            {
                auto const count = std::min<std::size_t>(bytes.size() - read, isoline::api::BulkPollBytes);
                if (auto copied = detail::readBlock(
                        lifting, static_cast<uint32_t>(pointer + read), bytes.subspan(read, count));
                    !copied)
                    return std::unexpected { std::move(copied.error()) };
                read += count;
            }
            if constexpr (std::endian::native != std::endian::little)
                for (auto& element: elements)
                    element = std::byteswap(element);
            return elements;
        }
        else
        {
            auto elements = std::vector<T> {};
            elements.reserve(length);
            auto lifted =
                detail::liftElements(lifting, pointer, length, Element, [&](std::span<std::byte const> at) {
                    return TypeOf<T>::load(lifting, at).transform([&](T element) {
                        elements.push_back(std::move(element));
                    });
                });
            if (!lifted)
                return std::unexpected { std::move(lifted.error()) };
            return elements;
        }
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::vector<T> const& value,
                                                                 detail::FlatWriter& out)
    {
        return lowerList(lowering, value).transform([&](auto pair) { detail::lowerPair(out, pair); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::vector<T> const& value,
                                                                 std::span<std::byte> at)
    {
        return lowerList(lowering, value).transform([&](auto pair) { detail::storePair(at, pair); });
    }

    [[nodiscard]] static std::expected<std::vector<T>, detail::Trap> lift(detail::Lifting& lifting,
                                                                          detail::FlatReader& in)
    {
        auto const [pointer, length] = detail::liftPair(in);
        return liftList(lifting, pointer, length);
    }

    [[nodiscard]] static std::expected<std::vector<T>, detail::Trap> load(detail::Lifting& lifting,
                                                                          std::span<std::byte const> at)
    {
        auto const [pointer, length] = detail::loadPair(at);
        return liftList(lifting, pointer, length);
    }

    static void write(canonical::ValueBuilder& builder, std::vector<T> const& value)
    {
        builder.begin(detail::countOf(value.size()));
        for (auto const& element: value)
            TypeOf<T>::write(builder, element);
        builder.end();
    }

    [[nodiscard]] static std::optional<std::vector<T>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::List)
            return std::nullopt;
        if constexpr (detail::IsPackedInteger<T>)
        {
            // The elements are packed at their width in host order (ValueView::packedElementBytes()): one
            // copy, once the first element proves them of T's type; every element of a list is of one type.
            auto const count = view.childCount();
            if (count == 0)
                return std::vector<T> {};
            if (!TypeOf<T>::read(view.child(0)))
                return std::nullopt;
            auto const packed = view.packedElementBytes();
            Require(packed.size() == count * sizeof(T));
            auto elements = std::vector<T>(count);
            std::memcpy(elements.data(), packed.data(), packed.size());
            return elements;
        }
        else
        {
            auto elements = std::vector<T> {};
            elements.reserve(view.childCount());
            for (auto const element: view.children())
            {
                auto value = TypeOf<T>::read(element);
                if (!value)
                    return std::nullopt;
                elements.push_back(std::move(*value));
            }
            return elements;
        }
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<T>(arena, type, types::ValueKind::List);
    }
};

/// `option<T>`.
template <typename T>
struct TypeOf<std::optional<T>>
{
    static constexpr bool HoldsOwn = TypeOf<T>::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        if (value)
            detail::forEachOwn<T>(*value, visit);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<T>(context, types::ValueKind::Option);
    }

    using Cases = detail::CasesRow<Unit, T>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires detail::IsDirectRow<T>
    {
        return Cases::Footprint;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return Cases::Flattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept { return TypeOf<T>::scratchDepth(); }

    /// Its node; a payload is charged with its case.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    [[nodiscard]] static bool isValid(std::optional<T> const& value) noexcept
    {
        return !value || TypeOf<T>::isValid(*value);
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::optional<T> const& value,
                                                                 detail::FlatWriter& out)
    {
        if (!value)
            return Cases::template lowerCase<0>(out, [] { return std::expected<void, detail::Trap> {}; });
        return Cases::template lowerCase<1>(out, [&] { return TypeOf<T>::lower(lowering, *value, out); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::optional<T> const& value,
                                                                 std::span<std::byte> at)
    {
        return Cases::store(
            value ? 1 : 0, at, [&](std::span<std::byte> payload) -> std::expected<void, detail::Trap> {
                if (!value)
                    return {};
                return TypeOf<T>::store(lowering, *value, payload.first(TypeOf<T>::shape().size));
            });
    }

    [[nodiscard]] static std::expected<std::optional<T>, detail::Trap> lift(detail::Lifting& lifting,
                                                                            detail::FlatReader& in)
    {
        auto const index = Cases::liftedCase(in);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        if (*index == 0)
            return Cases::template liftCase<0>(lifting, in).transform([](Unit) {
                return std::optional<T> {};
            });
        return Cases::template liftCase<1>(lifting, in).transform([](T value) {
            return std::optional<T> { std::move(value) };
        });
    }

    [[nodiscard]] static std::expected<std::optional<T>, detail::Trap> load(detail::Lifting& lifting,
                                                                            std::span<std::byte const> at)
    {
        auto const index = Cases::loadedCase(at);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        if (*index == 0)
            return std::optional<T> {};
        return Cases::template loadCase<1>(lifting, at).transform([](T value) {
            return std::optional<T> { std::move(value) };
        });
    }

    static void write(canonical::ValueBuilder& builder, std::optional<T> const& value)
    {
        builder.begin(value ? 1 : 0);
        if (value)
            TypeOf<T>::write(builder, *value);
        builder.end();
    }

    [[nodiscard]] static std::optional<std::optional<T>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Option)
            return std::nullopt;
        if (view.caseIndex() == 0)
            return std::optional { std::optional<T> {} };
        auto value = detail::readPayload<T>(view);
        if (!value)
            return std::nullopt;
        return std::optional<std::optional<T>> { std::move(value) };
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<T>(arena, type, types::ValueKind::Option);
    }
};

/// `tuple<T…>`.
template <typename... Ts>
struct TypeOf<std::tuple<Ts...>>
{
    static constexpr bool HoldsOwn = (TypeOf<Ts>::HoldsOwn || ...);

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        std::apply([&](auto&... element) { (detail::forEachOwn<Ts>(element, visit), ...); }, value);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<Ts...>(context, types::ValueKind::Tuple);
    }

    using Fields = detail::FieldsRow<Ts...>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectRow<Ts> && ...)
    {
        return Fields::Footprint;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return Fields::Flattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        return std::max({ std::size_t { 0 }, TypeOf<Ts>::scratchDepth()... });
    }

    /// Its node and its fields'.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept
    {
        return (detail::NodeBytes + ... + TypeOf<Ts>::valueBytes());
    }

    [[nodiscard]] static bool isValid(std::tuple<Ts...> const& value) noexcept
    {
        return std::apply([](auto const&... element) { return (TypeOf<Ts>::isValid(element) && ...); },
                          value);
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::tuple<Ts...> const& value,
                                                                 detail::FlatWriter& out)
    {
        return detail::forEachIndex<sizeof...(Ts)>([&]<std::size_t I>() {
            return TypeOf<std::tuple_element_t<I, std::tuple<Ts...>>>::lower(
                lowering, std::get<I>(value), out);
        });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::tuple<Ts...> const& value,
                                                                 std::span<std::byte> at)
    {
        return detail::forEachIndex<sizeof...(Ts)>([&]<std::size_t I>() {
            return TypeOf<std::tuple_element_t<I, std::tuple<Ts...>>>::store(
                lowering, std::get<I>(value), Fields::template fieldAt<I>(at));
        });
    }

    [[nodiscard]] static std::expected<std::tuple<Ts...>, detail::Trap> lift(detail::Lifting& lifting,
                                                                             detail::FlatReader& in)
    {
        return detail::liftEach<Ts...>(
            [&]<std::size_t, typename U>() { return TypeOf<U>::lift(lifting, in); });
    }

    [[nodiscard]] static std::expected<std::tuple<Ts...>, detail::Trap> load(detail::Lifting& lifting,
                                                                             std::span<std::byte const> at)
    {
        return detail::liftEach<Ts...>([&]<std::size_t I, typename U>() {
            return TypeOf<U>::load(lifting, Fields::template fieldAt<I>(at));
        });
    }

    static void write(canonical::ValueBuilder& builder, std::tuple<Ts...> const& value)
    {
        builder.begin(sizeof...(Ts));
        std::apply([&](auto const&... element) { (TypeOf<Ts>::write(builder, element), ...); }, value);
        builder.end();
    }

    [[nodiscard]] static std::optional<std::tuple<Ts...>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Tuple || view.childCount() != sizeof...(Ts))
            return std::nullopt;
        return detail::readSequence<Ts...>(view.children());
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<Ts...>(arena, type, types::ValueKind::Tuple);
    }
};

/// `list<T, N>`, a fixed-length list (🔧): its N elements laid out and flattened side by side, as N
/// fields of T are (definitions.py's elem_size, alignment and flatten_type of a fixed-length list).
template <typename T, std::size_t N>
struct TypeOf<std::array<T, N>>
{
    static_assert(N > 0, "a fixed-length list has at least one element");
    static_assert(N <= std::numeric_limits<uint32_t>::max(), "a fixed-length list's length is a u32");

    static constexpr bool HoldsOwn = TypeOf<T>::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        for (auto& element: value)
            detail::forEachOwn<T>(element, visit);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::childTypes<T>(context).and_then(
            [&](std::vector<std::optional<types::TypeId>> children) {
                return context.intern(types::DefinedType { .kind = types::ValueKind::FixedList,
                                                           .children = std::move(children),
                                                           .length = static_cast<uint32_t>(N) });
            });
    }

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectRow<T>
                 && uint64_t { N } * TypeOf<T>::shape().size <= std::numeric_limits<uint32_t>::max())
    {
        constexpr auto Element = TypeOf<T>::shape();
        return detail::Shape { .size = static_cast<uint32_t>(N) * Element.size,
                               .alignment = Element.alignment };
    }

    [[nodiscard]] static consteval auto flattening() noexcept
    {
        return detail::repeated<N>(TypeOf<T>::flattening());
    }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept { return TypeOf<T>::scratchDepth(); }

    /// Its node and its elements'.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept
    {
        return detail::NodeBytes + (uint64_t { N } * TypeOf<T>::valueBytes());
    }

    [[nodiscard]] static bool isValid(std::array<T, N> const& value) noexcept
    {
        return std::ranges::all_of(value, [](T const& element) { return TypeOf<T>::isValid(element); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::array<T, N> const& value,
                                                                 detail::FlatWriter& out)
    {
        for (auto const& element: value)
            if (auto lowered = TypeOf<T>::lower(lowering, element, out); !lowered)
                return lowered;
        return {};
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::array<T, N> const& value,
                                                                 std::span<std::byte> at)
    {
        constexpr auto Element = TypeOf<T>::shape();
        for (auto const index: std::views::iota(std::size_t { 0 }, N))
            if (auto stored =
                    TypeOf<T>::store(lowering, value[index], at.subspan(index * Element.size, Element.size));
                !stored)
                return stored;
        return {};
    }

    [[nodiscard]] static std::expected<std::array<T, N>, detail::Trap> lift(detail::Lifting& lifting,
                                                                            detail::FlatReader& in)
    {
        return liftElements([&](std::size_t) { return TypeOf<T>::lift(lifting, in); });
    }

    [[nodiscard]] static std::expected<std::array<T, N>, detail::Trap> load(detail::Lifting& lifting,
                                                                            std::span<std::byte const> at)
    {
        constexpr auto Element = TypeOf<T>::shape();
        return liftElements([&](std::size_t index) {
            return TypeOf<T>::load(lifting, at.subspan(index * Element.size, Element.size));
        });
    }

    static void write(canonical::ValueBuilder& builder, std::array<T, N> const& value)
    {
        builder.begin(static_cast<uint32_t>(N));
        for (auto const& element: value)
            TypeOf<T>::write(builder, element);
        builder.end();
    }

    [[nodiscard]] static std::optional<std::array<T, N>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::FixedList || view.childCount() != N)
            return std::nullopt;
        auto elements = std::array<std::optional<T>, N> {};
        auto at = elements.begin();
        for (auto const element: view.children())
        {
            *at = TypeOf<T>::read(element);
            if (!*at)
                return std::nullopt;
            ++at;
        }
        return unwrapped(elements);
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<T>(arena, type, types::ValueKind::FixedList)
               && arena[type].length == N;
    }

  private:
    /// The elements @p liftOne lifts, by index in order; stops at the first trap.
    template <typename LiftOne>
    [[nodiscard]] static std::expected<std::array<T, N>, detail::Trap> liftElements(LiftOne const& liftOne)
    {
        auto elements = std::array<std::optional<T>, N> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, N))
        {
            auto element = liftOne(index);
            if (!element)
                return std::unexpected { std::move(element.error()) };
            elements[index].emplace(std::move(*element));
        }
        return unwrapped(elements);
    }

    /// @p elements, every one of them held, moved out of their optionals.
    [[nodiscard]] static std::array<T, N> unwrapped(std::array<std::optional<T>, N>& elements)
    {
        return [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            return std::array<T, N> { std::move(*elements[Index])... };
        }(std::make_index_sequence<N> {});
    }
};

/// `result<T, E>`; Unit for a case without payload.
template <typename T, typename E>
struct TypeOf<std::expected<T, E>>
{
    static constexpr bool HoldsOwn = TypeOf<T>::HoldsOwn || TypeOf<E>::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        if (value)
            detail::forEachOwn<T>(*value, visit);
        else
            detail::forEachOwn<E>(value.error(), visit);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<T, E>(context, types::ValueKind::Result);
    }

    using Cases = detail::CasesRow<T, E>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectPayload<T> && detail::IsDirectPayload<E>)
    {
        return Cases::Footprint;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return Cases::Flattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        return std::max(detail::payloadScratchDepth<T>(), detail::payloadScratchDepth<E>());
    }

    /// Its node; a payload is charged with its case.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    [[nodiscard]] static bool isValid(std::expected<T, E> const& value) noexcept
    {
        return value ? detail::isValidPayload<T>(*value) : detail::isValidPayload<E>(value.error());
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::expected<T, E> const& value,
                                                                 detail::FlatWriter& out)
    {
        if (value)
            return Cases::template lowerCase<0>(
                out, [&] { return detail::lowerPayload<T>(lowering, *value, out); });
        return Cases::template lowerCase<1>(
            out, [&] { return detail::lowerPayload<E>(lowering, value.error(), out); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::expected<T, E> const& value,
                                                                 std::span<std::byte> at)
    {
        return Cases::store(value ? 0 : 1, at, [&](std::span<std::byte> payload) {
            return value ? detail::storePayload<T>(lowering, *value, payload.first(Cases::Shapes[0].size))
                         : detail::storePayload<E>(
                               lowering, value.error(), payload.first(Cases::Shapes[1].size));
        });
    }

    [[nodiscard]] static std::expected<std::expected<T, E>, detail::Trap> lift(detail::Lifting& lifting,
                                                                               detail::FlatReader& in)
    {
        auto const index = Cases::liftedCase(in);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        if (*index == 0)
            return Cases::template liftCase<0>(lifting, in).transform([](T value) {
                return std::expected<T, E> { std::move(value) };
            });
        return Cases::template liftCase<1>(lifting, in).transform([](E error) {
            return std::expected<T, E> { std::unexpect, std::move(error) };
        });
    }

    [[nodiscard]] static std::expected<std::expected<T, E>, detail::Trap> load(detail::Lifting& lifting,
                                                                               std::span<std::byte const> at)
    {
        auto const index = Cases::loadedCase(at);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        if (*index == 0)
            return Cases::template loadCase<0>(lifting, at).transform([](T value) {
                return std::expected<T, E> { std::move(value) };
            });
        return Cases::template loadCase<1>(lifting, at).transform([](E error) {
            return std::expected<T, E> { std::unexpect, std::move(error) };
        });
    }

    static void write(canonical::ValueBuilder& builder, std::expected<T, E> const& value)
    {
        builder.begin(value ? 0 : 1);
        if (value)
            detail::writePayload(builder, *value);
        else
            detail::writePayload(builder, value.error());
        builder.end();
    }

    [[nodiscard]] static std::optional<std::expected<T, E>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Result)
            return std::nullopt;
        if (view.caseIndex() == 0)
            return detail::readPayload<T>(view).transform(
                [](T value) { return std::expected<T, E> { std::move(value) }; });
        return detail::readPayload<E>(view).transform(
            [](E error) { return std::expected<T, E> { std::unexpect, std::move(error) }; });
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<T, E>(arena, type, types::ValueKind::Result);
    }
};

/// The absent payload's row: no type of its own, only HoldsOwn for the rows that ask.
template <>
struct TypeOf<Unit>
{
    static constexpr bool HoldsOwn = false;
};

/// `map<K, V>`. A read keeps the last value of a key the guest gives twice (Explainer).
template <typename K, typename V>
struct TypeOf<std::map<K, V>>
{
    static constexpr bool HoldsOwn = TypeOf<V>::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        for (auto& entry: value)
            detail::forEachOwn<V>(entry.second, visit);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<K, V>(context, types::ValueKind::Map);
    }

    using Entry = detail::FieldsRow<K, V>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectRow<K> && detail::IsDirectRow<V>
                 && detail::fieldsShape(std::array { TypeOf<K>::shape(), TypeOf<V>::shape() }).size
                        <= canonical::ScratchPool::BufferBytes)
    {
        return detail::PairShape;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return detail::PairFlattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        return 1 + std::max(TypeOf<K>::scratchDepth(), TypeOf<V>::scratchDepth());
    }

    /// Its node; its entries are charged as it is lifted.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    [[nodiscard]] static bool isValid(std::map<K, V> const& value) noexcept
    {
        return value.size() <= std::numeric_limits<uint32_t>::max()
               && std::ranges::all_of(value, [](auto const& entry) {
                      return TypeOf<K>::isValid(entry.first) && TypeOf<V>::isValid(entry.second);
                  });
    }

    /// Lowers the map as the list of its entries' tuples, in key order.
    [[nodiscard]] static std::expected<std::pair<uint32_t, uint32_t>, detail::Trap> lowerMap(
        detail::Lowering& lowering, std::map<K, V> const& value)
    {
        auto entry = value.begin();
        return detail::lowerElements(
            lowering, value.size(), Entry::Footprint, [&](std::size_t, std::span<std::byte> at) {
                auto const& [key, mapped] = *entry++;
                return TypeOf<K>::store(lowering, key, Entry::template fieldAt<0>(at)).and_then([&] {
                    return TypeOf<V>::store(lowering, mapped, Entry::template fieldAt<1>(at));
                });
            });
    }

    /// Lifts the map at @p pointer of @p length entries, a key given twice keeping its last value.
    [[nodiscard]] static std::expected<std::map<K, V>, detail::Trap> liftMap(detail::Lifting& lifting,
                                                                             uint32_t pointer,
                                                                             uint32_t length)
    {
        if (auto inRange = canonical::checkList(
                lifting.context(), pointer, length, Entry::Footprint.size, Entry::Footprint.alignment);
            !inRange)
            return std::unexpected { std::move(inRange.error()) };
        // As a Values holds them, a value per key and per value; or the map's own node per entry, where
        // that is larger.
        constexpr auto EntryBytes =
            std::max<uint64_t>(TypeOf<K>::valueBytes() + TypeOf<V>::valueBytes(),
                               sizeof(typename std::map<K, V>::value_type) + detail::MapNodeOverheadBytes);
        if (auto charged = lifting.charge(uint64_t { length } * EntryBytes); !charged)
            return std::unexpected { std::move(charged.error()) };
        auto entries = std::map<K, V> {};
        auto lifted = detail::liftElements(
            lifting, pointer, length, Entry::Footprint, [&](std::span<std::byte const> at) {
                return detail::liftEach<K, V>([&]<std::size_t I, typename U>() {
                           return TypeOf<U>::load(lifting, Entry::template fieldAt<I>(at));
                       })
                    .transform([&](std::tuple<K, V> entry) {
                        entries.insert_or_assign(std::move(std::get<0>(entry)),
                                                 std::move(std::get<1>(entry)));
                    });
            });
        if (!lifted)
            return std::unexpected { std::move(lifted.error()) };
        return entries;
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 std::map<K, V> const& value,
                                                                 detail::FlatWriter& out)
    {
        return lowerMap(lowering, value).transform([&](auto pair) { detail::lowerPair(out, pair); });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 std::map<K, V> const& value,
                                                                 std::span<std::byte> at)
    {
        return lowerMap(lowering, value).transform([&](auto pair) { detail::storePair(at, pair); });
    }

    [[nodiscard]] static std::expected<std::map<K, V>, detail::Trap> lift(detail::Lifting& lifting,
                                                                          detail::FlatReader& in)
    {
        auto const [pointer, length] = detail::liftPair(in);
        return liftMap(lifting, pointer, length);
    }

    [[nodiscard]] static std::expected<std::map<K, V>, detail::Trap> load(detail::Lifting& lifting,
                                                                          std::span<std::byte const> at)
    {
        auto const [pointer, length] = detail::loadPair(at);
        return liftMap(lifting, pointer, length);
    }

    static void write(canonical::ValueBuilder& builder, std::map<K, V> const& value)
    {
        builder.begin(detail::countOf(value.size()));
        for (auto const& [key, mapped]: value)
        {
            TypeOf<K>::write(builder, key);
            TypeOf<V>::write(builder, mapped);
        }
        builder.end();
    }

    [[nodiscard]] static std::optional<std::map<K, V>> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Map)
            return std::nullopt;
        auto entries = std::map<K, V> {};
        auto children = view.children();
        for (auto at = children.begin(); at != children.end(); ++at)
        {
            auto key = TypeOf<K>::read(*at);
            auto mapped = TypeOf<V>::read(*++at);
            if (!key || !mapped)
                return std::nullopt;
            entries.insert_or_assign(std::move(*key), std::move(*mapped));
        }
        return entries;
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<K, V>(arena, type, types::ValueKind::Map);
    }
};

/// Whether @p T is a record: Record<T> is specialized.
template <typename T>
concept IsRecord = requires { Record<T>::Fields; };

/// Whether @p E is an enum with labels.
template <typename E>
concept IsEnum = std::is_enum_v<E> && requires { Enum<E>::Labels; };

/// Whether @p F is a flags type: labels, and a `uint32_t bits` member.
template <typename F>
concept IsFlags = requires(F const& value) {
    Flags<F>::Labels;
    { value.bits } -> std::convertible_to<uint32_t>;
};

namespace detail
{
    template <typename Fields>
    struct FieldTypes;

    /// The types of a Record's fields, as a tuple.
    template <typename Class, typename... Members>
    struct FieldTypes<std::tuple<FieldRow<Class, Members>...>>
    {
        using Tuple = std::tuple<Members...>;

        static constexpr bool HoldsOwn = (TypeOf<Members>::HoldsOwn || ...);
        /// Whether every field lowers and lifts directly.
        static constexpr bool IsDirect = (IsDirectRow<Members> && ...);
        /// The fields' footprints, offsets and flattening, for the direct route.
        using Direct = FieldsRow<Members...>;

        /// Lifts one value per field in order (liftEach()).
        template <typename LiftOne>
        [[nodiscard]] static std::expected<Tuple, Trap> liftAll(LiftOne const& liftOne)
        {
            return liftEach<Members...>(liftOne);
        }

        template <typename Context>
        [[nodiscard]] static std::expected<TypeId, LinkerError> type(Context& context,
                                                                     std::span<std::string_view const> labels)
        {
            return compoundType<Members...>(context, ValueKind::Record, labels);
        }

        template <typename Match>
        [[nodiscard]] static bool matches(Match const& arena, TypeId type)
        {
            return compoundMatches<Members...>(arena, type, ValueKind::Record);
        }

        [[nodiscard]] static std::optional<Tuple> read(canonical::ValueView view)
        {
            return readSequence<Members...>(view.children());
        }
    };

    /// A record's labels, in its fields' order.
    template <typename T>
    inline constexpr auto RecordLabels = std::apply(
        [](auto const&... fields) {
            return std::array<std::string_view, sizeof...(fields)> { fields.name... };
        },
        Record<T>::Fields);
} // namespace detail

/// A record (Record<T>).
template <IsRecord T>
struct TypeOf<T>
{
    using Fields = detail::FieldTypes<std::remove_cvref_t<decltype(Record<T>::Fields)>>;

    static constexpr bool HoldsOwn = Fields::HoldsOwn;

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        std::apply(
            [&](auto const&... fields) {
                (detail::forEachOwn<typename std::remove_cvref_t<decltype(fields)>::Value>(
                     value.*fields.member, visit),
                 ...);
            },
            Record<T>::Fields);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return Fields::type(context, detail::RecordLabels<T>);
    }

    /// The type of the field at @p Index.
    template <std::size_t Index>
    using FieldType = std::remove_cvref_t<decltype(std::get<Index>(Record<T>::Fields))>::Value;

    static constexpr auto FieldCount = std::tuple_size_v<typename Fields::Tuple>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires Fields::IsDirect
    {
        return Fields::Direct::Footprint;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return Fields::Direct::Flattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        return std::apply(
            [](auto const&... fields) {
                return std::max(
                    { std::size_t { 0 },
                      TypeOf<typename std::remove_cvref_t<decltype(fields)>::Value>::scratchDepth()... });
            },
            Record<T>::Fields);
    }

    /// Its node and its fields'.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept
    {
        return std::apply(
            [](auto const&... fields) {
                return (detail::NodeBytes + ...
                        + TypeOf<typename std::remove_cvref_t<decltype(fields)>::Value>::valueBytes());
            },
            Record<T>::Fields);
    }

    [[nodiscard]] static bool isValid(T const& value) noexcept
    {
        return std::apply(
            [&](auto const&... fields) {
                return (TypeOf<typename std::remove_cvref_t<decltype(fields)>::Value>::isValid(
                            value.*fields.member)
                        && ...);
            },
            Record<T>::Fields);
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 T const& value,
                                                                 detail::FlatWriter& out)
    {
        return detail::forEachIndex<FieldCount>([&]<std::size_t I>() {
            return TypeOf<FieldType<I>>::lower(lowering, value.*std::get<I>(Record<T>::Fields).member, out);
        });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 T const& value,
                                                                 std::span<std::byte> at)
    {
        return detail::forEachIndex<FieldCount>([&]<std::size_t I>() {
            return TypeOf<FieldType<I>>::store(lowering,
                                               value.*std::get<I>(Record<T>::Fields).member,
                                               Fields::Direct::template fieldAt<I>(at));
        });
    }

    /// The record of @p values, one per field.
    [[nodiscard]] static T recordOf(Fields::Tuple values)
    {
        auto record = T {};
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            ((record.*std::get<Index>(Record<T>::Fields).member = std::move(std::get<Index>(values))), ...);
        }(std::make_index_sequence<FieldCount> {});
        return record;
    }

    [[nodiscard]] static std::expected<T, detail::Trap> lift(detail::Lifting& lifting, detail::FlatReader& in)
    {
        return Fields::liftAll([&]<std::size_t, typename U>() { return TypeOf<U>::lift(lifting, in); })
            .transform(&recordOf);
    }

    [[nodiscard]] static std::expected<T, detail::Trap> load(detail::Lifting& lifting,
                                                             std::span<std::byte const> at)
    {
        return Fields::liftAll([&]<std::size_t I, typename U>() {
                   return TypeOf<U>::load(lifting, Fields::Direct::template fieldAt<I>(at));
               })
            .transform(&recordOf);
    }

    static void write(canonical::ValueBuilder& builder, T const& value)
    {
        builder.begin(std::tuple_size_v<typename Fields::Tuple>);
        std::apply(
            [&](auto const&... fields) {
                (TypeOf<typename std::remove_cvref_t<decltype(fields)>::Value>::write(builder,
                                                                                      value.*fields.member),
                 ...);
            },
            Record<T>::Fields);
        builder.end();
    }

    [[nodiscard]] static std::optional<T> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Record
            || view.childCount() != std::tuple_size_v<typename Fields::Tuple>)
            return std::nullopt;
        auto values = Fields::read(view);
        if (!values)
            return std::nullopt;
        auto record = T {};
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            ((record.*std::get<Index>(Record<T>::Fields).member = std::move(std::get<Index>(*values))), ...);
        }(std::make_index_sequence<std::tuple_size_v<typename Fields::Tuple>> {});
        return record;
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return Fields::matches(arena, type) && detail::labelsAre(arena[type], detail::RecordLabels<T>);
    }
};

/// An enum (Enum<E>): its case is its enumerator's value.
template <IsEnum E>
struct TypeOf<E>
{
    static constexpr bool HoldsOwn = false;

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<>(context, types::ValueKind::Enum, Enum<E>::Labels);
    }

    static constexpr auto Count = Enum<E>::Labels.size();
    static constexpr auto DiscriminantBytes = detail::discriminantBytes(Count);

    [[nodiscard]] static consteval detail::Shape shape() noexcept
    {
        return detail::Shape { .size = DiscriminantBytes, .alignment = DiscriminantBytes };
    }

    [[nodiscard]] static consteval auto flattening() noexcept
    {
        return std::array { detail::CoreValueKind::I32 };
    }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept { return 0; }

    /// Its node.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    [[nodiscard]] static bool isValid(E value) noexcept
    {
        return static_cast<uint64_t>(std::to_underlying(value)) < Count;
    }

    /// The enumerator of case @p index, checked against the cases.
    [[nodiscard]] static std::expected<E, detail::Trap> caseOf(uint64_t index)
    {
        if (index >= Count)
            return std::unexpected { detail::invalidDiscriminant(index, Count) };
        return static_cast<E>(index);
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering&,
                                                                 E value,
                                                                 detail::FlatWriter& out)
    {
        out.push(detail::CoreValueKind::I32, static_cast<uint64_t>(std::to_underlying(value)));
        return {};
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering&,
                                                                 E value,
                                                                 std::span<std::byte> at)
    {
        detail::putLittleEndian(at.first(DiscriminantBytes),
                                static_cast<uint64_t>(std::to_underlying(value)));
        return {};
    }

    [[nodiscard]] static std::expected<E, detail::Trap> lift(detail::Lifting&, detail::FlatReader& in)
    {
        return caseOf(static_cast<uint32_t>(in.next()));
    }

    [[nodiscard]] static std::expected<E, detail::Trap> load(detail::Lifting&, std::span<std::byte const> at)
    {
        return caseOf(detail::littleEndianBits(at.first(DiscriminantBytes)));
    }

    static void write(canonical::ValueBuilder& builder, E value)
    {
        builder.scalar(static_cast<uint64_t>(std::to_underlying(value)));
    }

    [[nodiscard]] static std::optional<E> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Enum)
            return std::nullopt;
        return static_cast<E>(view.caseIndex());
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return arena[type].kind == types::ValueKind::Enum && detail::labelsAre(arena[type], Enum<E>::Labels);
    }
};

/// A flags type (Flags<F>).
template <IsFlags F>
struct TypeOf<F>
{
    static_assert(Flags<F>::Labels.size() <= canonical::MaxFlagLabels, "a flags type has at most 32 labels");

    static constexpr bool HoldsOwn = false;

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<>(context, types::ValueKind::Flags, Flags<F>::Labels);
    }

    static constexpr auto Count = Flags<F>::Labels.size();
    /// The bits its labels have.
    static constexpr auto Mask = static_cast<uint32_t>((uint64_t { 1 } << Count) - 1);

    [[nodiscard]] static consteval detail::Shape shape() noexcept
    {
        if constexpr (Count == 0)
            return detail::Shape {};
        else if constexpr (Count <= 8)
            return detail::Shape { .size = 1, .alignment = 1 };
        else if constexpr (Count <= 16)
            return detail::Shape { .size = 2, .alignment = 2 };
        else
            return detail::Shape { .size = 4, .alignment = 4 };
    }

    [[nodiscard]] static consteval auto flattening() noexcept
    {
        if constexpr (Count == 0)
            return std::array<detail::CoreValueKind, 0> {};
        else
            return std::array { detail::CoreValueKind::I32 };
    }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept { return 0; }

    /// Its node.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    [[nodiscard]] static bool isValid(F const& value) noexcept
    {
        return (uint64_t { value.bits } >> Count) == 0;
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering&,
                                                                 F const& value,
                                                                 detail::FlatWriter& out)
    {
        if constexpr (Count != 0)
            out.push(detail::CoreValueKind::I32, value.bits);
        return {};
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering&,
                                                                 F const& value,
                                                                 std::span<std::byte> at)
    {
        detail::putLittleEndian(at.first(shape().size), value.bits);
        return {};
    }

    /// Unknown flag bits are ignored (definitions.py's unpack_flags_from_int).
    [[nodiscard]] static std::expected<F, detail::Trap> lift(detail::Lifting&, detail::FlatReader& in)
    {
        if constexpr (Count == 0)
            return F { 0 };
        else
            return F { static_cast<uint32_t>(in.next()) & Mask };
    }

    [[nodiscard]] static std::expected<F, detail::Trap> load(detail::Lifting&, std::span<std::byte const> at)
    {
        return F { static_cast<uint32_t>(detail::littleEndianBits(at.first(shape().size))) & Mask };
    }

    static void write(canonical::ValueBuilder& builder, F const& value) { builder.scalar(value.bits); }

    [[nodiscard]] static std::optional<F> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Flags)
            return std::nullopt;
        return F { view.flagBits() };
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return arena[type].kind == types::ValueKind::Flags
               && detail::labelsAre(arena[type], Flags<F>::Labels);
    }
};

/// A variant of Cases (Variant<V>).
template <typename... Cases>
    requires(IsCase<Cases> && ...)
struct TypeOf<std::variant<Cases...>>
{
    using Value = std::variant<Cases...>;

    static constexpr bool HoldsOwn = (TypeOf<typename Cases::Payload>::HoldsOwn || ...);

    template <typename Held, typename F>
    static void visitOwns(Held& value, F& visit)
    {
        std::visit(
            [&](auto& alternative) {
                detail::forEachOwn<typename std::remove_cvref_t<decltype(alternative)>::Payload>(
                    alternative.value, visit);
            },
            value);
    }

    template <typename Context>
    [[nodiscard]] static std::expected<types::TypeId, LinkerError> type(Context& context)
    {
        return detail::compoundType<typename Cases::Payload...>(
            context, types::ValueKind::Variant, Variant<Value>::Labels);
    }

    using Row = detail::CasesRow<typename Cases::Payload...>;

    /// The alternative at @p Index.
    template <std::size_t Index>
    using Alternative = std::variant_alternative_t<Index, Value>;

    [[nodiscard]] static consteval detail::Shape shape() noexcept
        requires(detail::IsDirectPayload<typename Cases::Payload> && ...)
    {
        return Row::Footprint;
    }

    [[nodiscard]] static consteval auto flattening() noexcept { return Row::Flattening; }

    [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
    {
        return std::max({ std::size_t { 0 }, detail::payloadScratchDepth<typename Cases::Payload>()... });
    }

    /// Its node; a payload is charged with its case.
    [[nodiscard]] static consteval uint64_t valueBytes() noexcept { return detail::NodeBytes; }

    /// The payload of case @p I, which @p value holds: every caller dispatched on value.index() first.
    /// Spelled so the compiler knows the alternative is there (no -Wnull-dereference from std::get_if),
    /// and with no check or throw on the direct route, as std::get would add.
    /// @param value A variant whose index() is @p I.
    /// @return The case's payload.
    template <std::size_t I>
    [[nodiscard]] static auto const& heldPayload(Value const& value) noexcept
    {
        auto const* const alternative = std::get_if<I>(&value);
        if (alternative == nullptr)
            std::unreachable(); // uncovered(unreachable)
        return alternative->value;
    }

    [[nodiscard]] static bool isValid(Value const& value) noexcept
    {
        // By its index, as the direct route's lowering dispatches: no visit through a table of functions.
        return !value.valueless_by_exception() && Row::withCase(value.index(), [&]<std::size_t I>() {
            return detail::isValidPayload<typename Alternative<I>::Payload>(heldPayload<I>(value));
        });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> lower(detail::Lowering& lowering,
                                                                 Value const& value,
                                                                 detail::FlatWriter& out)
    {
        return Row::withCase(value.index(), [&]<std::size_t I>() {
            return Row::template lowerCase<I>(out, [&] {
                return detail::lowerPayload<typename Alternative<I>::Payload>(
                    lowering, heldPayload<I>(value), out);
            });
        });
    }

    [[nodiscard]] static std::expected<void, detail::Trap> store(detail::Lowering& lowering,
                                                                 Value const& value,
                                                                 std::span<std::byte> at)
    {
        return Row::store(value.index(), at, [&](std::span<std::byte> payload) {
            return Row::withCase(value.index(), [&]<std::size_t I>() {
                using Payload = Alternative<I>::Payload;
                return detail::storePayload<Payload>(
                    lowering, heldPayload<I>(value), payload.first(detail::payloadShape<Payload>().size));
            });
        });
    }

    /// The value of case @p index, whose payload @p payloadOf gives for the case it is called with.
    template <typename PayloadOf>
    [[nodiscard]] static std::expected<Value, detail::Trap> valueOfCase(std::size_t index,
                                                                        PayloadOf const& payloadOf)
    {
        return Row::withCase(index, [&]<std::size_t I>() -> std::expected<Value, detail::Trap> {
            return payloadOf.template operator()<I>().transform([](auto payload) {
                return Value { std::in_place_index<I>, Alternative<I> { std::move(payload) } };
            });
        });
    }

    [[nodiscard]] static std::expected<Value, detail::Trap> lift(detail::Lifting& lifting,
                                                                 detail::FlatReader& in)
    {
        auto const index = Row::liftedCase(in);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        return valueOfCase(*index, [&]<std::size_t I>() { return Row::template liftCase<I>(lifting, in); });
    }

    [[nodiscard]] static std::expected<Value, detail::Trap> load(detail::Lifting& lifting,
                                                                 std::span<std::byte const> at)
    {
        auto const index = Row::loadedCase(at);
        if (!index)
            return std::unexpected { std::move(index.error()) };
        return valueOfCase(*index, [&]<std::size_t I>() { return Row::template loadCase<I>(lifting, at); });
    }

    static void write(canonical::ValueBuilder& builder, Value const& value)
    {
        Require(!value.valueless_by_exception());
        builder.begin(static_cast<uint32_t>(value.index()));
        std::visit(
            [&](auto const& alternative) {
                detail::writePayload<typename std::remove_cvref_t<decltype(alternative)>::Payload>(
                    builder, alternative.value);
            },
            value);
        builder.end();
    }

    [[nodiscard]] static std::optional<Value> read(canonical::ValueView view)
    {
        if (view.kind() != types::ValueKind::Variant)
            return std::nullopt;
        auto const index = view.caseIndex();
        auto value = std::optional<Value> {};
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            auto const readCase = [&]<std::size_t I>() {
                if (index != I)
                    return;
                using Alternative = std::variant_alternative_t<I, Value>;
                auto payload = detail::readPayload<typename Alternative::Payload>(view);
                if (payload)
                    value.emplace(std::in_place_index<I>, Alternative { std::move(*payload) });
            };
            (readCase.template operator()<Index>(), ...);
        }(std::index_sequence_for<Cases...> {});
        return value;
    }

    template <typename Match>
    [[nodiscard]] static bool matches(Match const& arena, types::TypeId type)
    {
        return detail::compoundMatches<typename Cases::Payload...>(arena, type, types::ValueKind::Variant)
               && detail::labelsAre(arena[type], Variant<Value>::Labels);
    }
};

/// Whether @p T is a component value type: TypeOf<T> has a row.
template <typename T>
concept IsValueType = !std::is_same_v<T, Unit> && requires { TypeOf<T>::HoldsOwn; };

template <typename R>
class TypedCompletion;

namespace detail
{
    /// Whether a call operator's type is declared noexcept.
    template <typename Operator>
    inline constexpr bool IsNoexceptOperator = false;

    // clang-format off
    template <typename R, typename C, typename... A> inline constexpr bool IsNoexceptOperator<R (C::*)(A...) noexcept> = true;
    template <typename R, typename C, typename... A> inline constexpr bool IsNoexceptOperator<R (C::*)(A...) const noexcept> = true;
    template <typename R, typename... A> inline constexpr bool IsNoexceptOperator<R (*)(A...) noexcept> = true;
    // clang-format on

    /// Whether calling @p F is noexcept: its one call operator's declaration says so (the arguments' own
    /// construction aside, which may throw where a standard container's move allocates, as MSVC's
    /// std::map does); else, for a generic or overloaded one, the call with @p Args is noexcept.
    template <typename F, typename... Args>
    [[nodiscard]] consteval bool isNoexceptCall() noexcept
    {
        if constexpr (requires { &F::operator(); })
            return IsNoexceptOperator<decltype(&F::operator())>;
        else
            return std::is_nothrow_invocable_v<F&, Args...>;
    }

    template <typename Signature>
    struct SignatureTraits;

    /// A function type `Result(Params...)`; a void or Unit Result is no result.
    template <typename Result, typename... Params>
    struct SignatureTraits<Result(Params...)>
    {
        static_assert((IsValueType<Params> && ...), "every parameter must be a component value type");
        static_assert(std::is_void_v<Result> || std::is_same_v<Result, Unit> || IsValueType<Result>,
                      "the result must be void, Unit or a component value type");

        static constexpr bool HasResult = !std::is_void_v<Result> && !std::is_same_v<Result, Unit>;

        /// Whether its values lower and lift directly, without a canonical::Values (TypedAbi.hpp): every
        /// parameter and the result of a direct row, and a parameter tuple or result that spills to memory
        /// no larger than a scratch buffer, through which it is written or read.
        [[nodiscard]] static consteval bool isDirect() noexcept
        {
            if constexpr (!(IsDirectRow<Params> && ...))
                return false;
            else if constexpr (!HasResult)
                return parametersFit();
            else if constexpr (!IsDirectRow<Result>)
                return false;
            else
                return parametersFit()
                       && (TypeOf<Result>::flattening().size() <= canonical::MaxFlatResults
                           || TypeOf<Result>::shape().size <= canonical::ScratchPool::BufferBytes);
        }

        /// Whether the parameters fit flat, or their tuple a scratch buffer.
        [[nodiscard]] static consteval bool parametersFit() noexcept
        {
            return parameterFlattening().size() <= canonical::MaxFlatParams
                   || FieldsRow<Params...>::Footprint.size <= canonical::ScratchPool::BufferBytes;
        }

        /// The parameters' flattenings, concatenated.
        [[nodiscard]] static consteval auto parameterFlattening() noexcept
        {
            return concatenated(TypeOf<Params>::flattening()...);
        }

        /// The core signature a `canon lift` of it has (definitions.py's flatten_functype): the parameters
        /// flat up to MaxFlatParams, else one pointer; the result flat up to MaxFlatResults, else one
        /// pointer. For a direct signature only.
        /// @throws std::bad_alloc When it cannot be stored.
        [[nodiscard]] static canonical::CoreSignature coreSignature()
        {
            auto signature = canonical::CoreSignature {};
            constexpr auto Parameters = parameterFlattening();
            if constexpr (Parameters.size() > canonical::MaxFlatParams)
                signature.params = { CoreValueKind::I32 };
            else
                signature.params.assign(Parameters.begin(), Parameters.end());
            if constexpr (HasResult)
            {
                constexpr auto Results = TypeOf<Result>::flattening();
                if constexpr (Results.size() > canonical::MaxFlatResults)
                    signature.results = { CoreValueKind::I32 };
                else
                    signature.results.assign(Results.begin(), Results.end());
            }
            return signature;
        }

        /// The core arguments a `canon lift` of it takes: its flattened parameters, or one pointer.
        [[nodiscard]] static consteval std::size_t coreParameterCount() noexcept
        {
            constexpr auto Count = parameterFlattening().size();
            return Count > canonical::MaxFlatParams ? 1 : Count;
        }

        /// The core results a `canon lift` of it returns: its flattened result, one pointer, or none.
        [[nodiscard]] static consteval std::size_t coreResultCount() noexcept
        {
            if constexpr (HasResult)
                return std::min<std::size_t>(TypeOf<Result>::flattening().size(), canonical::MaxFlatResults);
            else
                return 0;
        }

        /// The scratch buffers one call leases at once at most: what its values lease, and one more for a
        /// parameter tuple or a result in memory. For a direct signature only.
        [[nodiscard]] static consteval std::size_t scratchDepth() noexcept
        {
            [[maybe_unused]] constexpr auto Spills =
                parameterFlattening().size() > canonical::MaxFlatParams ? 1U : 0U;
            auto depth = std::max({ std::size_t { 0 }, (TypeOf<Params>::scratchDepth() + Spills)... });
            if constexpr (HasResult)
            {
                constexpr auto ResultSpills =
                    TypeOf<Result>::flattening().size() > canonical::MaxFlatResults ? 1U : 0U;
                depth = std::max(depth, TypeOf<Result>::scratchDepth() + ResultSpills);
            }
            return depth;
        }

        /// The bytes a lift of the parameters charges besides what they hold: each one's value and root, as a
        /// Values of them takes (TypedAbi.hpp's NodeBytes). For a direct signature only.
        [[nodiscard]] static consteval uint64_t parameterValueBytes() noexcept
        {
            return (uint64_t { 0 } + ... + (TypeOf<Params>::valueBytes() + RootBytes));
        }

        /// Whether @p X is what a host body may return: the result, or it or a HostFailure.
        template <typename X>
        static constexpr bool IsBodyResult =
            std::is_same_v<X, Result> || std::is_same_v<X, std::expected<Result, isoline::api::HostFailure>>;

        /// Whether @p F, invocable with @p Args, is noexcept and returns what a host body may.
        template <typename F, typename... Args>
        [[nodiscard]] static consteval bool returnsResult() noexcept
        {
            if constexpr (std::is_invocable_v<F&, Args...>)
                return isNoexceptCall<F, Args...>() && IsBodyResult<std::invoke_result_t<F&, Args...>>;
            else
                return false;
        }

        /// Whether @p F is a host body: called with the context first, or without it.
        template <typename F>
        static constexpr bool IsBody =
            returnsResult<F, HostComponentContext&, Params...>() || returnsResult<F, Params...>();

        /// Whether @p F, invocable with @p Args and then the call's TypedCompletion, is noexcept and returns
        /// what an asynchronous host body does: nothing, or a HostFailure.
        template <typename F, typename... Args>
        [[nodiscard]] static consteval bool startsCall() noexcept
        {
            if constexpr (std::is_invocable_v<F&, Args..., TypedCompletion<Result>>)
                return isNoexceptCall<F, Args..., TypedCompletion<Result>>()
                       && std::is_same_v<std::invoke_result_t<F&, Args..., TypedCompletion<Result>>,
                                         std::expected<void, isoline::api::HostFailure>>;
            else
                return false;
        }

        /// Whether @p F is an asynchronous host body: called with the context first, or without it.
        template <typename F>
        static constexpr bool IsAsyncBody =
            startsCall<F, HostComponentContext&, Params...>() || startsCall<F, Params...>();

        /// Whether a function type of another arena is this one's, labels aside.
        template <typename Match>
        [[nodiscard]] static bool matches(Match const& arena, types::FunctionTypeInfo const& type)
        {
            if (type.params.size() != sizeof...(Params))
                return false;
            [[maybe_unused]] auto param = type.params.begin();
            if (!(TypeOf<Params>::matches(arena, (param++)->second) && ...))
                return false;
            if constexpr (HasResult)
                return type.result.has_value() && TypeOf<Result>::matches(arena, *type.result);
            else
                return !type.result.has_value();
        }

        /// The function type, in @p linker's arena.
        template <typename... Resources>
        [[nodiscard]] static std::expected<FunctionTypeSpec, LinkerError> spec(
            Linker& linker,
            ResourceTypes<Resources...> const& resources,
            std::span<std::string_view const> names)
        {
            Require(names.empty() || names.size() == sizeof...(Params));
            auto context = TypeContext<Resources...> { linker, resources };
            auto params = childTypes<Params...>(context);
            if (!params)
                return std::unexpected { std::move(params.error()) };
            auto spec = FunctionTypeSpec {};
            for (auto const& param: *params)
            {
                auto const index = spec.params.size();
                spec.params.emplace_back(
                    names.empty() ? std::format("p{}", index) : std::string { names[index] }, *param);
            }
            if constexpr (!HasResult)
                return spec;
            else
            {
                auto result = TypeOf<Result>::type(context);
                if (!result)
                    return std::unexpected { std::move(result.error()) };
                spec.result = *result;
                return spec;
            }
        }
    };

    /// A host function of @p Signature running @p F.
    template <typename Signature, typename F>
    class TypedHostFunction;

    template <typename Result, typename... Params, typename F>
    class TypedHostFunction<Result(Params...), F> final:
        public IHostComponentFunction,
        public IDirectHostComponentFunction
    {
      public:
        using Traits = SignatureTraits<Result(Params...)>;

        explicit TypedHostFunction(F body): _body { std::move(body) } {}

        /// The direct route (D7's rule), for a signature whose values all lower and lift directly.
        [[nodiscard]] IDirectHostComponentFunction* direct() noexcept override
        {
            if constexpr (Traits::isDirect())
                return this;
            else
                return nullptr;
        }

        [[nodiscard]] bool takes(types::TypeArena const& arena,
                                 types::FunctionTypeInfo const& type) const override
        {
            return Traits::isDirect() && Traits::matches(StructuralMatch { arena }, type);
        }

        /// Lifts the arguments straight into Params, runs the body, and lowers its result straight into the
        /// caller; a result that is no value of its type (a surrogate char, text that is not UTF-8) is
        /// HostFailure{ResultMismatch}, as the Values route's builder finds it.
        [[nodiscard]] ISOLINE_HOT std::expected<void, runtime::CallError> call(
            HostComponentContext& context, runtime::DirectHostCall& call) noexcept override
        {
            if constexpr (Traits::isDirect())
            {
                auto lifting = Lifting { call.context, call.budget, call.callCap };
                lifting.count(Traits::parameterValueBytes());
                auto values = liftParameters(lifting, call.args);
                if (!values)
                    return std::unexpected { runtime::CallError { std::move(values.error()) } };
                if (auto settled = lifting.settle(); !settled)
                    return std::unexpected { runtime::CallError { std::move(settled.error()) } };
                auto outcome = std::apply(
                    [&](auto&... value) { return outcomeOf(context, std::move(value)...); }, *values);
                if (!outcome)
                    return std::unexpected { runtime::CallError { outcome.error() } };
                // A host that swallowed a trap of a nested call must not lower into a store that locked down.
                if (auto checked = runtime::recheckStore(call.store); !checked)
                    return checked;
                // The body may have run guest code, which may have grown and moved the caller's memory.
                if (call.context.memory != nullptr)
                    call.context.memory->dropView();
                if constexpr (Traits::HasResult)
                {
                    if (!TypeOf<Result>::isValid(*outcome))
                        return std::unexpected { runtime::CallError {
                            isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::ResultMismatch,
                                                        .code = 0,
                                                        .mismatch = std::nullopt } } };
                    auto lowering = Lowering { call.context };
                    return lowerResult(lowering, call, *outcome).transform_error([](Trap&& trap) {
                        return runtime::CallError { std::move(trap) };
                    });
                }
                else
                    return {};
            }
            else
            // uncovered-begin(unreachable)
            {
                std::ignore = context;
                std::ignore = call;
                Require(false); // direct() gave no route
                return {};
            }
            // uncovered-end(unreachable)
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> call(
            HostComponentContext& context,
            canonical::Values const& args,
            canonical::ValueBuilder& results) noexcept override
        {
            if (args.rootCount() != sizeof...(Params))
                return std::unexpected { argumentMismatch() };
            auto values = readSequence<Params...>(RootRange { args });
            if (!values)
                return std::unexpected { argumentMismatch() };
            return std::apply([&](auto&... value) { return run(context, results, std::move(value)...); },
                              *values);
        }

      private:
        [[nodiscard]] static isoline::api::HostFailure argumentMismatch() noexcept
        {
            return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::ArgumentMismatch,
                                               .code = 0,
                                               .mismatch = std::nullopt };
        }

        /// Calls the body, with the context when it takes it.
        [[nodiscard]] decltype(auto) invoke(HostComponentContext& context, Params&&... values) noexcept
        {
            if constexpr (Traits::template returnsResult<F, HostComponentContext&, Params...>())
                return std::invoke(_body, context, std::move(values)...);
            else
                return std::invoke(_body, std::move(values)...);
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> run(HostComponentContext& context,
                                                                         canonical::ValueBuilder& results,
                                                                         Params&&... values) noexcept
        {
            // Every branch returns, so that no statement after the chain is dead to MSVC (C4702).
            using Outcome = decltype(invoke(context, std::move(values)...));
            if constexpr (std::is_void_v<Outcome>)
            {
                invoke(context, std::move(values)...);
                return {};
            }
            else if constexpr (!std::is_same_v<Outcome, Result>)
            {
                auto outcome = invoke(context, std::move(values)...);
                if (!outcome)
                    return std::unexpected { outcome.error() };
                if constexpr (Traits::HasResult)
                    return writeResult(results, *outcome);
                else
                    return {};
            }
            else if constexpr (Traits::HasResult)
                return writeResult(results, invoke(context, std::move(values)...));
            else
            {
                std::ignore = invoke(context, std::move(values)...);
                return {};
            }
        }

        /// What the body returns, without the Values route's builder: the result (Unit for none), or its
        /// failure.
        using Stored = std::conditional_t<Traits::HasResult, Result, Unit>;

        [[nodiscard]] std::expected<Stored, isoline::api::HostFailure> outcomeOf(
            HostComponentContext& context, Params&&... values) noexcept
        {
            // Every branch returns, so that no statement after the chain is dead to MSVC (C4702).
            using Outcome = decltype(invoke(context, std::move(values)...));
            if constexpr (std::is_void_v<Outcome>)
            {
                invoke(context, std::move(values)...);
                return Stored {};
            }
            else if constexpr (!std::is_same_v<Outcome, Result>)
            {
                auto outcome = invoke(context, std::move(values)...);
                if (!outcome)
                    return std::unexpected { outcome.error() };
                if constexpr (Traits::HasResult)
                    return std::move(*outcome);
                else
                    return Stored {};
            }
            else if constexpr (Traits::HasResult)
                return invoke(context, std::move(values)...);
            else
            {
                std::ignore = invoke(context, std::move(values)...);
                return Stored {};
            }
        }

        /// The parameters laid out as a tuple, as they spill to memory past MaxFlatParams core values.
        using ParameterFields = FieldsRow<Params...>;

        /// Lifts the arguments (lift_flat_values): flat, or from the tuple the one core value points at.
        [[nodiscard]] static std::expected<std::tuple<Params...>, Trap> liftParameters(
            Lifting& lifting, std::span<isoline::api::Value const> args)
        {
            if constexpr (Traits::parameterFlattening().size() <= canonical::MaxFlatParams)
            {
                auto in = FlatReader { args };
                return liftEach<Params...>(
                    [&]<std::size_t, typename U>() { return TypeOf<U>::lift(lifting, in); });
            }
            else
            {
                constexpr auto Footprint = ParameterFields::Footprint;
                auto& context = lifting.context();
                auto const address = static_cast<uint32_t>(bitsOfCore(args[0]));
                if (auto inRange = canonical::checkRange(
                        address, Footprint.size, Footprint.alignment, context.memory->size());
                    !inRange)
                    return std::unexpected { std::move(inRange.error()) };
                return withBuffer<Footprint.size>(
                    context.scratch, [&] ISOLINE_ALWAYS_INLINE(std::span<std::byte> buffer) {
                        return readBlock(lifting, address, buffer).and_then([&] {
                            return liftEach<Params...>([&]<std::size_t I, typename U>() {
                                return TypeOf<U>::load(lifting,
                                                       std::span<std::byte const> {
                                                           ParameterFields::template fieldAt<I>(buffer) });
                            });
                        });
                    });
            }
        }

        /// Lowers @p result into the caller (lower_flat_values): flat, or at the result pointer, checked.
        [[nodiscard]] static std::expected<void, Trap> lowerResult(Lowering& lowering,
                                                                   runtime::DirectHostCall const& call,
                                                                   Stored const& result)
            requires Traits::HasResult
        {
            if (!call.resultPointer)
            {
                auto out = FlatWriter { call.results };
                return TypeOf<Result>::lower(lowering, result, out);
            }
            constexpr auto Footprint = TypeOf<Result>::shape();
            auto& context = lowering.context;
            if (auto inRange = canonical::checkRange(
                    *call.resultPointer, Footprint.size, Footprint.alignment, context.memory->size());
                !inRange)
                return inRange;
            return withBuffer<Footprint.size>(
                context.scratch, [&] ISOLINE_ALWAYS_INLINE(std::span<std::byte> buffer) {
                    return TypeOf<Result>::store(lowering, result, buffer).and_then([&] {
                        return writeBlock(lowering, *call.resultPointer, buffer);
                    });
                });
        }

        /// Writes the body's result; one holding an empty own is no value of its type.
        template <typename T>
        [[nodiscard]] static std::expected<void, isoline::api::HostFailure> writeResult(
            canonical::ValueBuilder& results, T const& value)
        {
            if (holdsEmptyOwn<Result>(value))
                return std::unexpected { isoline::api::HostFailure {
                    .kind = isoline::api::HostFailureKind::ResultMismatch,
                    .code = 0,
                    .mismatch = std::nullopt } };
            TypeOf<Result>::write(results, value);
            return {};
        }

        F _body;
    };
} // namespace detail

/// Whether makeTypedHostFunction<Signature>() takes @p F: a callable declared noexcept, called with the
/// parameters (by value, as rvalues), optionally preceded by the HostComponentContext&, and returning the
/// result type, or it or a HostFailure (std::expected<Result, isoline::api::HostFailure>).
template <typename Signature, typename F>
concept canMakeTypedHostFunction = detail::SignatureTraits<Signature>::template IsBody<F>;

/// A host function of @p Signature, `Result(Params...)`, for Linker::defineFunction() with
/// functionType<Signature>(). Each call reads the arguments as Params (a HostFailure{ArgumentMismatch}
/// when one is not of its type), runs @p function, and writes its result, which the call checks (a
/// HostFailure{ResultMismatch} when it is not of the type). The owns among the arguments are the host's;
/// the owns it returns pass to the guest.
/// @param function The body (canMakeTypedHostFunction).
/// @return The host function.
/// @throws std::bad_alloc When it cannot be stored.
template <typename Signature, typename F>
    requires canMakeTypedHostFunction<Signature, F>
[[nodiscard]] std::shared_ptr<IHostComponentFunction> makeTypedHostFunction(F function)
{
    return std::make_shared<detail::TypedHostFunction<Signature, F>>(std::move(function));
}

/// The function type of @p Signature in @p linker's arena, for Linker::defineFunction().
/// @param linker The linker.
/// @param resources The host resource types its Own and Borrow parameters name.
/// @param names The parameters' labels, kebab-case; or none, for `p0`, `p1`, … (checked: one per
///              parameter when given).
/// @return The type; or TypeLimit when the arena refuses one of its types.
/// @throws std::bad_alloc When the types cannot be stored.
template <typename Signature, typename... Resources>
[[nodiscard]] std::expected<FunctionTypeSpec, LinkerError> functionType(
    Linker& linker,
    ResourceTypes<Resources...> const& resources = {},
    std::span<std::string_view const> names = {})
{
    return detail::SignatureTraits<Signature>::spec(linker, resources, names);
}

/// The host's end of one call of a typed asynchronous host function (makeTypedAsyncHostFunction()): an
/// IHostCompletion that takes the result as @p R. Its copies share the one call, and any thread may settle
/// it; exactly one of resolve(), fail() and cancelled() does, once (checked, as IHostCompletion's). Its
/// last copy ended unsettled abandons the call.
/// @tparam R The function's result type; void or Unit for none.
template <typename R>
class TypedCompletion
{
  public:
    /// Whether the function has a result.
    static constexpr bool HasResult = !std::is_void_v<R> && !std::is_same_v<R, Unit>;

    /// What resolve() takes: the result, or nothing (Unit) for none.
    using Result = std::conditional_t<HasResult, R, Unit>;

    /// The typed end of @p completion.
    /// @param completion The call's end; not null (checked).
    explicit TypedCompletion(std::shared_ptr<IHostCompletion> completion):
        _completion { std::move(completion) }
    {
        Require(_completion != nullptr);
    }

    /// The call returned @p value, which is written into its results on the store's thread, once the
    /// call still runs: one holding an empty own, or no value of its type (a surrogate char, text that is
    /// not UTF-8), fails the call HostFailure{ResultMismatch}, as a synchronous typed host function's.
    /// The owns it holds pass to the guest.
    /// @param value The result.
    /// @throws std::bad_alloc When it cannot be kept until then.
    void resolve(Result value) const
        requires HasResult
    {
        if constexpr (std::is_copy_constructible_v<Result>)
            _completion->resolve([value = std::move(value)](canonical::ValueBuilder& results) {
                return write(results, value);
            });
        else
            _completion->resolve([held = std::make_shared<Result const>(std::move(value))](
                                     canonical::ValueBuilder& results) { return write(results, *held); });
    }

    /// The call returned, with no result.
    void resolve() const
        requires(!HasResult)
    {
        _completion->resolve(
            [](canonical::ValueBuilder&) noexcept -> std::expected<void, isoline::api::HostFailure> {
                return {};
            });
    }

    /// The call failed: IHostCompletion::fail().
    /// @param failure Why.
    void fail(isoline::api::HostFailure failure) const noexcept { _completion->fail(failure); }

    /// The call was cancelled, as its caller asked: IHostCompletion::cancelled().
    void cancelled() const noexcept { _completion->cancelled(); }

    /// Has @p callback run when the caller asks for the call's cancellation: IHostCompletion::onCancel().
    /// @param callback What to run, on the store's thread.
    void onCancel(std::function<void()> callback) const noexcept
    {
        _completion->onCancel(std::move(callback));
    }

  private:
    /// Writes @p value as the call's result; one holding an empty own is no value of its type.
    [[nodiscard]] static std::expected<void, isoline::api::HostFailure> write(
        canonical::ValueBuilder& results, Result const& value)
    {
        if (detail::holdsEmptyOwn<Result>(value))
            return std::unexpected { isoline::api::HostFailure {
                .kind = isoline::api::HostFailureKind::ResultMismatch,
                .code = 0,
                .mismatch = std::nullopt } };
        TypeOf<Result>::write(results, value);
        return {};
    }

    std::shared_ptr<IHostCompletion> _completion; ///< The call's end; never null.
};

namespace detail
{
    /// An asynchronous host function of @p Signature running @p F.
    template <typename Signature, typename F>
    class TypedAsyncHostFunction;

    template <typename Result, typename... Params, typename F>
    class TypedAsyncHostFunction<Result(Params...), F> final: public IAsyncHostComponentFunction
    {
      public:
        using Traits = SignatureTraits<Result(Params...)>;

        explicit TypedAsyncHostFunction(F body): _body { std::move(body) } {}

        /// Reads the arguments as Params (HostFailure{ArgumentMismatch} when one is not of its type) and
        /// starts the body with them and the call's typed end, which keeps what they are charged until the
        /// call settles: the body may hold them as long.
        [[nodiscard]] std::expected<void, isoline::api::HostFailure> start(
            HostComponentContext& context,
            canonical::Values args,
            std::shared_ptr<IHostCompletion> completion) noexcept override
        {
            if (args.rootCount() != sizeof...(Params))
                return std::unexpected { argumentMismatch() };
            auto values = readSequence<Params...>(RootRange { args });
            if (!values)
                return std::unexpected { argumentMismatch() };
            completion->holdArguments(std::move(args).takeCharge());
            auto typed = TypedCompletion<Result> { std::move(completion) };
            return std::apply(
                [&](auto&... value) {
                    if constexpr (Traits::template startsCall<F, HostComponentContext&, Params...>())
                        return std::invoke(_body, context, std::move(value)..., std::move(typed));
                    else
                        return std::invoke(_body, std::move(value)..., std::move(typed));
                },
                *values);
        }

      private:
        [[nodiscard]] static isoline::api::HostFailure argumentMismatch() noexcept
        {
            return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::ArgumentMismatch,
                                               .code = 0,
                                               .mismatch = std::nullopt };
        }

        F _body;
    };
} // namespace detail

/// Whether makeTypedAsyncHostFunction<Signature>() takes @p F: a callable declared noexcept, called with the
/// parameters (by value, as rvalues), optionally preceded by the HostComponentContext&, and then the call's
/// TypedCompletion<Result>, and returning nothing or a HostFailure (std::expected<void,
/// isoline::api::HostFailure>).
template <typename Signature, typename F>
concept canMakeTypedAsyncHostFunction = detail::SignatureTraits<Signature>::template IsAsyncBody<F>;

/// An asynchronous host function of @p Signature, `Result(Params...)`, for Linker::defineAsyncFunction()
/// with asyncFunctionType<Signature>() (P12 D11). Each call reads the arguments as Params (a
/// HostFailure{ArgumentMismatch} when one is not of its type) and starts @p function with them and the
/// call's TypedCompletion, which it settles then or later, from any thread; a failure it returns ends the
/// call and locks the store down. The owns among the arguments are the host's; the owns it resolves with
/// pass to the guest. As Wasmtime 51's func_wrap_concurrent.
/// @param function The body (canMakeTypedAsyncHostFunction).
/// @return The host function.
/// @throws std::bad_alloc When it cannot be stored.
template <typename Signature, typename F>
    requires canMakeTypedAsyncHostFunction<Signature, F>
[[nodiscard]] std::shared_ptr<IAsyncHostComponentFunction> makeTypedAsyncHostFunction(F function)
{
    return std::make_shared<detail::TypedAsyncHostFunction<Signature, F>>(std::move(function));
}

/// The async function type of @p Signature in @p linker's arena, for Linker::defineAsyncFunction():
/// functionType<Signature>(), async (FunctionTypeSpec::asyncness).
/// @param linker The linker.
/// @param resources The host resource types its Own and Borrow parameters name.
/// @param names The parameters' labels, as functionType()'s.
/// @return The type; or TypeLimit when the arena refuses one of its types.
/// @throws std::bad_alloc When the types cannot be stored.
template <typename Signature, typename... Resources>
[[nodiscard]] std::expected<FunctionTypeSpec, LinkerError> asyncFunctionType(
    Linker& linker,
    ResourceTypes<Resources...> const& resources = {},
    std::span<std::string_view const> names = {})
{
    return functionType<Signature>(linker, resources, names).transform([](FunctionTypeSpec spec) {
        spec.asyncness = binary::Asyncness::Async;
        return spec;
    });
}

/// An own of a host resource, which the host then holds: ComponentStore::hostResource().
/// @param store The store.
/// @param resources The resource types, @p R's among them.
/// @param rep The host's representation of the resource.
/// @return The own; or WrongResource when no instantiation of the store imported @p R's type.
/// @throws std::bad_alloc When the trap's message or the held own cannot be stored.
template <typename R, typename... Resources>
[[nodiscard]] std::expected<Own<R>, canonical::Trap> hostOwn(ComponentStore& store,
                                                             ResourceTypes<Resources...> const& resources,
                                                             uint32_t rep)
{
    return store.hostResource(resources.template get<R>(), rep, canonical::Ownership::Own)
        .transform([](canonical::ResourceValue value) { return detail::HandleAccess::own<R>(value); });
}

/// A borrow of a host resource, to lend to one call: ComponentStore::hostResource().
/// @param store The store.
/// @param resources The resource types, @p R's among them.
/// @param rep The host's representation of the resource.
/// @return The borrow; or WrongResource when no instantiation of the store imported @p R's type.
/// @throws std::bad_alloc When the trap's message cannot be stored.
template <typename R, typename... Resources>
[[nodiscard]] std::expected<Borrow<R>, canonical::Trap> hostBorrow(
    ComponentStore& store, ResourceTypes<Resources...> const& resources, uint32_t rep)
{
    return store.hostResource(resources.template get<R>(), rep, canonical::Ownership::Borrow)
        .transform([](canonical::ResourceValue value) { return detail::HandleAccess::borrow<R>(value); });
}

namespace detail
{
    /// The refusal of an own that is empty: moved from, passed on or dropped already.
    [[nodiscard]] inline ComponentCallError emptyOwn()
    {
        return callError(
            ComponentCallFailure::ArgumentMismatch,
            canonical::ValueError { .code = canonical::ValueErrorCode::TypeMismatch,
                                    .path = {},
                                    .detail = "an empty own: moved from, passed on or dropped already" });
    }

    /// Whether @p A passes an argument of the parameter type @p P: anything for a type that holds no own;
    /// else a non-const rvalue of exactly @p P, which the call may consume.
    template <typename P, typename A>
    inline constexpr bool IsArgumentFor =
        !TypeOf<P>::HoldsOwn
        || (std::is_same_v<std::remove_cvref_t<A>, P> && !std::is_reference_v<A> && !std::is_const_v<A>);
} // namespace detail

/// Drops @p own: ComponentStore::drop(). The own is consumed when the store no longer holds it after the
/// drop (it ran, or a guest destructor failed after taking it), and left as it was when the drop was refused.
/// An empty own is refused before the store sees it, so no own is dropped twice.
/// @param store The store.
/// @param own The own.
/// @return As ComponentStore::drop(); or ArgumentMismatch for an empty own.
template <typename R>
[[nodiscard]] std::expected<void, ComponentCallError> drop(ComponentStore& store, Own<R>& own) noexcept
{
    if (own.isEmpty())
        return std::unexpected { detail::emptyOwn() };
    auto const value = detail::HandleAccess::value(own);
    auto const before = store.hostHolds(value);
    auto dropped = store.drop(value);
    if (store.hostHolds(value) < before)
        detail::HandleAccess::consume(own);
    return dropped;
}

namespace detail
{
    /// A direct call's step that ended in @p trap, out of line and apart from the hot code, as every
    /// failure of the direct route (TypedFunction's invalidArgument()).
    /// @param trap The trap.
    /// @return The step's error.
    [[nodiscard]] ISOLINE_COLD inline std::expected<void, runtime::CallError> trapped(Trap&& trap)
    {
        return std::unexpected { runtime::CallError { std::move(trap) } };
    }
} // namespace detail

/// A function an instance exports, called with C++ values: on the direct route
/// (ComponentInstance::callDirect()) for a signature without handles, else ComponentInstance::call() through
/// Values.
template <typename Signature>
class TypedFunction;

/// A function of the type `Result(Params...)`.
template <typename Result, typename... Params>
class TypedFunction<Result(Params...)>
{
  public:
    using Traits = detail::SignatureTraits<Result(Params...)>;

    /// The function @p instance exports at @p path, if it is of the signature: one parameter per Params
    /// and the result, each of its TypeOf row's type, labels of parameters aside. An Own<R> or Borrow<R>
    /// whose R is bound in @p resources must name that host resource type in the store; one of an unbound
    /// R (a resource the guest defines) matches any resource, which each call's handle check still holds
    /// to the function's own.
    /// @param instance The instance; its store must outlive the calls.
    /// @param path As ComponentInstance::function().
    /// @param resources The host resource types the signature's handles name.
    /// @return The typed function; none for no such function, another type, or a store that is gone.
    template <typename... Resources>
    [[nodiscard]] static std::optional<TypedFunction> bind(ComponentInstance& instance,
                                                           std::string_view path,
                                                           ResourceTypes<Resources...> const& resources = {})
    {
        auto found = instance.function(path);
        if (!found || !found->has_value())
            return std::nullopt;
        auto const& function = **found;
        auto const* const type = function.type();
        auto const* const arena = function.types();
        Require(type != nullptr && arena != nullptr);
        if (!Traits::matches(BoundMatch<Resources...> { *arena, instance, function, resources }, *type))
            return std::nullopt;
        auto typed = TypedFunction { instance, function };
        // The lowering plan, decided once: a call of a direct signature to a lifted function checks it alone.
        if constexpr (Traits::isDirect())
            typed._plan = instance.planDirect(function, Traits::coreSignature(), Traits::scratchDepth());
        return typed;
    }

    /// Calls the function with @p args, each converted to its parameter's type. An argument holding an own
    /// is a non-const rvalue of its parameter's type (anything else does not compile). After the call each
    /// own the store no longer holds is consumed, emptied in the caller's object: all of them after a call
    /// that ran, those its lowering took after one that failed, none after a refusal.
    /// @param args One per parameter.
    /// @return The result (none for a void or Unit result); or how the call failed: as
    ///         ComponentInstance::call(), and ArgumentMismatch when an argument holds an empty own or cannot
    ///         be built (a surrogate char, the live-bytes budget).
    template <typename... Args>
        requires(sizeof...(Args) == sizeof...(Params) && (detail::IsArgumentFor<Params, Args> && ...))
    [[nodiscard]] ISOLINE_HOT std::expected<Result, ComponentCallError> operator()(Args&&... args)
    {
        if constexpr (Traits::isDirect())
        {
            if (_plan)
                return callDirect(*_plan, std::forward<Args>(args)...);
        }
        return callValues(std::forward<Args>(args)...);
    }

  private:
    TypedFunction(ComponentInstance instance, ComponentFunction function) noexcept:
        _instance { std::move(instance) }, _function { std::move(function) }
    {
    }

    /// A call on the canonical::Values route: the arguments built into Values, the result read back. Out
    /// of line, as a call with a plan never takes it.
    template <typename... Args>
    [[nodiscard]] ISOLINE_COLD std::expected<Result, ComponentCallError> callValues(Args&&... args)
    {
        auto arguments = std::forward_as_tuple(std::forward<Args>(args)...);
        auto const anyEmpty = [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            return (detail::holdsEmptyOwn<Params>(std::get<Index>(arguments)) || ...);
        }(std::index_sequence_for<Params...> {});
        if (anyEmpty)
            return std::unexpected { detail::emptyOwn() };
        auto builder = _instance.argumentsFor(_function);
        if (!builder)
            return std::unexpected { std::move(builder.error()) };
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            (writeArgument<Params>(*builder, std::get<Index>(arguments)), ...);
        }(std::index_sequence_for<Params...> {});
        auto built = builder->finish();
        if (!built)
            return std::unexpected { callError(ComponentCallFailure::ArgumentMismatch,
                                               std::move(built.error())) };
        // What the host holds of each own's resource before the call: after it, as many of the owns passed as
        // the store took (before - after) are consumed, as typed::drop() does, so passing one of two owns of
        // one resource consumes that one and leaves the other.
        [[maybe_unused]] auto taken = std::map<std::pair<uint32_t, uint64_t>, uint32_t> {};
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            [[maybe_unused]] auto const countBefore = [&](auto const& own) {
                auto const& value = detail::HandleAccess::value(own);
                auto const key = std::pair { value.type.value, value.rep };
                if (!taken.contains(key))
                    taken.emplace(key, _instance.hostHolds(value));
            };
            (detail::forEachOwn<Params>(std::get<Index>(arguments), countBefore), ...);
        }(std::index_sequence_for<Params...> {});
        auto called = _instance.call(_function, *built);
        for (auto& [key, count]: taken)
        {
            auto const after = _instance.hostHolds(canonical::ResourceValue {
                .type = { .value = key.first }, .rep = key.second, .ownership = canonical::Ownership::Own });
            count = count > after ? count - after : 0;
        }
        [&]<std::size_t... Index>(std::index_sequence<Index...>) {
            [[maybe_unused]] auto const consumeTaken = [&](auto& own) {
                auto const& value = detail::HandleAccess::value(own);
                if (auto& count = taken.at(std::pair { value.type.value, value.rep }); count > 0)
                {
                    --count;
                    detail::HandleAccess::consume(own);
                }
            };
            (detail::forEachOwn<Params>(std::get<Index>(arguments), consumeTaken), ...);
        }(std::index_sequence_for<Params...> {});
        if (!called)
            return std::unexpected { std::move(called.error()) };
        if constexpr (Traits::HasResult)
        {
            auto result = TypeOf<Result>::read(called->root(0));
            if (!result)
                // uncovered-begin(bound-result-reads)
                return std::unexpected { callError(
                    ComponentCallFailure::ArgumentMismatch,
                    canonical::ValueError { .code = canonical::ValueErrorCode::TypeMismatch,
                                            .path = "[0]",
                                            .detail = "the result does not read as the bound type" }) };
            // uncovered-end(bound-result-reads)
            return std::move(*result);
        }
        else if constexpr (std::is_void_v<Result>)
            return {};
        else
            return Result {};
    }

    template <typename T>
    static void writeArgument(canonical::ValueBuilder& builder, T const& value)
    {
        TypeOf<T>::write(builder, value);
    }

    /// An argument as its parameter's type: a reference to one of that type, else converted once.
    template <typename P, typename A>
    using Converted = std::conditional_t<std::is_same_v<std::remove_cvref_t<A>, P>, P const&, P>;

    /// The parameters' tuple, laid out as a tuple type is.
    using ParameterFields = detail::FieldsRow<Params...>;

    /// A call on the direct route (D7's rule): the arguments checked as the Values route's builder checks
    /// them, then lowered straight into the callee's core values and memory, and the result lifted straight
    /// out of them, as @p plan says.
    template <typename... Args>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<Result, ComponentCallError> callDirect(
        runtime::DirectPlan const& plan, Args&&... args)
    {
        auto const arguments = std::tuple<Converted<Params, Args>...> { std::forward<Args>(args)... };
        auto const valid = std::apply(
            [](auto const&... argument) { return (TypeOf<Params>::isValid(argument) && ...); }, arguments);
        if (!valid)
            return invalidArgument();
        auto coreArgs = std::array<isoline::api::Value, Traits::coreParameterCount()> {};
        auto coreResults = std::array<isoline::api::Value, Traits::coreResultCount()> {};
        // The steps are inlined into the call, which runs each once; each takes the canonical::LiftContext&.
        auto lower = [&] ISOLINE_ALWAYS_INLINE(auto& context) -> std::expected<void, runtime::CallError> {
            auto lowering = detail::Lowering { context };
            if (auto lowered = lowerArguments(lowering, plan, arguments, coreArgs); !lowered)
                return detail::trapped(std::move(lowered.error()));
            return {};
        };
        auto result = std::optional<std::conditional_t<Traits::HasResult, Result, Unit>> {};
        auto lift = [&] ISOLINE_ALWAYS_INLINE(
                        [[maybe_unused]] auto& context) -> std::expected<void, runtime::CallError> {
            if constexpr (Traits::HasResult)
            {
                auto lifting = detail::Lifting { context, *context.budget };
                lifting.count(TypeOf<Result>::valueBytes() + detail::RootBytes);
                auto lifted = liftResult(lifting, plan, coreResults);
                if (!lifted)
                    return detail::trapped(std::move(lifted.error()));
                if (auto settled = lifting.settle(); !settled)
                    return detail::trapped(std::move(settled.error()));
                result.emplace(std::move(*lifted));
                return {};
            }
            else
                return {};
        };
        if (auto called =
                _instance.callDirect(_function,
                                     plan,
                                     runtime::DirectValues { .args = coreArgs, .results = coreResults },
                                     lower,
                                     lift);
            !called)
            return failedCall(std::move(called.error()));
        if constexpr (Traits::HasResult)
            return std::move(*result);
        else if constexpr (std::is_void_v<Result>)
            return {};
        else
            return Result {};
    }

    /// The direct route's ArgumentMismatch for an argument no value of its parameter's type is. Out of line
    /// and apart from the hot code, as every failure of the direct route: the lines a call fetches are its
    /// own (Task 23b).
    /// @return The error.
    [[nodiscard]] ISOLINE_COLD static std::expected<Result, ComponentCallError> invalidArgument()
    {
        return std::unexpected { callError(
            ComponentCallFailure::ArgumentMismatch,
            canonical::ValueError { .code = canonical::ValueErrorCode::InvalidValue,
                                    .path = {},
                                    .detail = "an argument no value of its parameter's type is" }) };
    }

    /// The direct route's result for a call that failed with @p error, out of line as invalidArgument().
    /// @param error How it failed.
    /// @return The error.
    [[nodiscard]] ISOLINE_COLD static std::expected<Result, ComponentCallError> failedCall(
        ComponentCallError&& error)
    {
        return std::unexpected { std::move(error) };
    }

    /// Lowers @p arguments: flat, or as a tuple in a block the callee's `realloc` allocates, whose
    /// address is the one core value (lower_flat_values).
    template <typename Arguments>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE static std::expected<void, detail::Trap> lowerArguments(
        detail::Lowering& lowering,
        runtime::DirectPlan const& plan,
        Arguments const& arguments,
        std::span<isoline::api::Value> flat)
    {
        // No parameter, no core value: nothing to lower, and no flat[0] for GCC's -Wnull-dereference to see.
        if constexpr (sizeof...(Params) == 0)
        {
            std::ignore = lowering;
            std::ignore = plan;
            std::ignore = arguments;
            std::ignore = flat;
            return {};
        }
        else
        {
            if (plan.parameters() == runtime::Passing::Flat)
            {
                auto out = detail::FlatWriter { flat };
                return detail::forEachIndex<sizeof...(Params)>([&]<std::size_t I>() {
                    return TypeOf<std::tuple_element_t<I, std::tuple<Params...>>>::lower(
                        lowering, std::get<I>(arguments), out);
                });
            }
            if constexpr (ParameterFields::Footprint.size <= canonical::ScratchPool::BufferBytes)
            {
                constexpr auto Footprint = ParameterFields::Footprint;
                auto const block = detail::allocate(lowering, Footprint.size, Footprint.alignment);
                if (!block)
                    return std::unexpected { block.error() };
                flat[0] = isoline::api::I32 { *block };
                return detail::withBuffer<Footprint.size>(
                    lowering.context.scratch, [&] ISOLINE_ALWAYS_INLINE(std::span<std::byte> buffer) {
                        return detail::forEachIndex<sizeof...(Params)>([&]<std::size_t I>() {
                                   return TypeOf<std::tuple_element_t<I, std::tuple<Params...>>>::store(
                                       lowering,
                                       std::get<I>(arguments),
                                       ParameterFields::template fieldAt<I>(buffer));
                               })
                            .and_then([&] { return detail::writeBlock(lowering, *block, buffer); });
                    });
            }
            else
            // uncovered-begin(unreachable)
            {
                Require(false); // isDirect() holds every spilled tuple to a scratch buffer
                return {};
            }
            // uncovered-end(unreachable)
        }
    }

    /// Lifts the result: flat, or from the tuple the one core value points at (lift_flat_values).
    [[nodiscard]] ISOLINE_ALWAYS_INLINE static std::expected<Result, detail::Trap> liftResult(
        detail::Lifting& lifting, runtime::DirectPlan const& plan, std::span<isoline::api::Value const> flat)
        requires Traits::HasResult
    {
        if (plan.result() == runtime::Passing::Flat)
        {
            auto in = detail::FlatReader { flat };
            return TypeOf<Result>::lift(lifting, in);
        }
        constexpr auto Footprint = TypeOf<Result>::shape();
        auto const address = static_cast<uint32_t>(detail::bitsOfCore(flat[0]));
        // Aligned, then in bounds: the read checks those as checkRange() does, with its trap.
        if (address % Footprint.alignment != 0)
            return std::unexpected { canonical::trapOf(
                canonical::TrapCode::UnalignedPointer, address, Footprint.alignment) };
        return detail::withBuffer<Footprint.size>(
            lifting.context().scratch, [&] ISOLINE_ALWAYS_INLINE(std::span<std::byte> buffer) {
                return detail::readUnchecked(lifting, address, buffer).and_then([&] {
                    return TypeOf<Result>::load(lifting, std::span<std::byte const> { buffer });
                });
            });
    }

    ComponentInstance _instance;
    ComponentFunction _function;
    /// The lowering plan of the direct route; none for the canonical::Values route: a signature holding a
    /// handle, or a host function an instance re-exports.
    std::optional<runtime::DirectPlan> _plan {};
};

/// The host's own table of the objects its resources stand for: each insert gives a representation (a
/// rep) for hostOwn(), and the object is found by it. A rep holds its slot and the slot's generation, so
/// a rep whose object was erased finds nothing, however its slot is reused. A slot whose generations run
/// out is retired, never reused, so no stale rep ever finds a new object.
template <typename T>
class HostResourceTable
{
  public:
    /// An empty table of at most @p capacity objects (checked: 1 to 2^31).
    explicit HostResourceTable(uint32_t capacity):
        _capacity { capacity }, _slotBits { static_cast<uint32_t>(std::bit_width(capacity - 1)) }
    {
        Require(capacity >= 1 && capacity <= uint32_t { 1 } << 31);
    }

    /// Takes @p value in.
    /// @return Its rep; or a Handles trap when @p capacity objects are held, or their slots retired.
    /// @throws std::bad_alloc When the slot cannot be stored.
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> insert(T value)
    {
        auto slot = uint32_t { 0 };
        if (!_free.empty())
        {
            slot = _free.back();
            _free.pop_back();
        }
        else if (_slots.size() < _capacity)
        {
            slot = static_cast<uint32_t>(_slots.size());
            _slots.emplace_back();
        }
        else
            return std::unexpected { canonical::trapOf(canonical::TrapCode::Handles, _capacity) };
        _slots[slot].value.emplace(std::move(value));
        ++_held;
        return repOf(slot);
    }

    /// The object of @p rep: valid until it is erased (an insert moves no object).
    /// @return It; or null for a rep the table did not give, or whose object was erased.
    [[nodiscard]] T* find(uint32_t rep) noexcept
    {
        auto const slot = slotOf(rep);
        if (slot >= _slots.size() || !_slots[slot].value || repOf(slot) != rep)
            return nullptr;
        return &*_slots[slot].value;
    }

    /// Erases the object of @p rep, destroying it; nothing for a rep find() finds nothing for.
    void erase(uint32_t rep) noexcept
    {
        if (find(rep) == nullptr)
            return;
        auto const slot = slotOf(rep);
        auto& entry = _slots[slot];
        entry.value.reset();
        --_held;
        if (entry.generation == maxGeneration())
            return;
        ++entry.generation;
        _free.push_back(slot);
    }

    /// How many objects it holds: those inserted and not erased since.
    [[nodiscard]] std::size_t size() const noexcept { return _held; }

    /// The slot @p rep names.
    [[nodiscard]] uint32_t slotOf(uint32_t rep) const noexcept
    {
        return static_cast<uint32_t>(rep & ((uint64_t { 1 } << _slotBits) - 1));
    }

  private:
    struct Slot
    {
        std::optional<T> value {};
        uint32_t generation = 0;
    };

    [[nodiscard]] uint32_t maxGeneration() const noexcept
    {
        return static_cast<uint32_t>((uint64_t { 1 } << (32 - _slotBits)) - 1);
    }

    [[nodiscard]] uint32_t repOf(uint32_t slot) const noexcept
    {
        return static_cast<uint32_t>((uint64_t { _slots[slot].generation } << _slotBits) | slot);
    }

    uint32_t _capacity;
    uint32_t _slotBits;             ///< The rep's low bits that name the slot: enough for capacity slots.
    std::deque<Slot> _slots {};     ///< A deque: growing it moves no object, so find()'s pointers hold.
    std::vector<uint32_t> _free {}; ///< The slots erased and not retired, reused last-erased first.
    std::size_t _held = 0;          ///< The objects held: what size() reports.
};

} // namespace isoline::component::api::typed
