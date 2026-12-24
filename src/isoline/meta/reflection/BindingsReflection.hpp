// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <meta>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/component/api/Typed.hpp>
#include <isoline/meta/reflection/EnumReflection.hpp>

// C++26 reflection checks of the bindings isoline-wit-generator writes (P19 Task 14): each generated
// record, enum, flags and variant against the descriptor the generator writes beside it, `<Type>Fields`, its
// members', enumerators', flags' or cases' names in WIT order. The generator's checked-in output is the
// source, and the test that regenerates it (wasi-bindings-up-to-date) the fallback; what these add is that a
// hand edit of a generated type fails the build where reflection is native, naming the type and the
// member. Only compiled there, and never installed.

namespace isoline::meta::reflection
{

/// The suffix of a descriptor's name: `DescriptorStatFields` describes `DescriptorStat`.
inline constexpr auto DescriptorSuffix = std::string_view { "Fields" };

namespace detail
{
    /// The names of @p entities, in order.
    /// @param entities Reflections that have an identifier.
    /// @return Their identifiers.
    [[nodiscard]] consteval std::vector<std::string_view> identifiersOf(
        std::span<std::meta::info const> entities)
    {
        auto names = std::vector<std::string_view> {};
        for (auto const entity: entities)
            names.push_back(std::meta::identifier_of(entity));
        return names;
    }

    /// Why @p actual is not @p expected, entry by entry, each a @p what of @p typeName.
    /// @return The first difference, naming the entry; empty when there is none.
    [[nodiscard]] consteval std::string namesProblem(std::string_view typeName,
                                                     std::string_view what,
                                                     std::span<std::string_view const> expected,
                                                     std::span<std::string_view const> actual)
    {
        auto const type = std::string { typeName };
        for (auto const index: std::views::iota(std::size_t { 0 }, std::min(expected.size(), actual.size())))
            if (expected[index] != actual[index])
                return type + "'s " + std::string { what } + " " + decimal(index) + " is "
                       + std::string { actual[index] } + ", where its descriptor names "
                       + std::string { expected[index] };
        if (expected.size() != actual.size())
            return type + " has " + decimal(actual.size()) + " " + std::string { what } + "s, its descriptor "
                   + decimal(expected.size());
        return {};
    }

    /// Whether the class template @p traits (component::api::typed's Record or Flags) is specialized for
    /// @p type.
    [[nodiscard]] consteval bool isSpecializedFor(std::meta::info traits, std::meta::info type)
    {
        return std::meta::is_complete_type(std::meta::substitute(traits, { type }));
    }

    /// Whether @p type, dealiased, is a std::variant.
    [[nodiscard]] consteval bool isVariant(std::meta::info type)
    {
        auto const target = std::meta::dealias(type);
        return std::meta::has_template_arguments(target) && std::meta::template_of(target) == ^^std::variant;
    }
} // namespace detail

/// Why the generated type @p type is not what its descriptor @p fields says:
/// - a record (a class component::api::typed::Record is specialized for): its non-static data members, by
///   name, in order;
/// - flags (a class Flags is specialized for): its static constants, by name, in order, constant i being
///   bit i, and its one non-static member `bits`;
/// - an enum: its enumerators, by name, in order;
/// - a variant (an alias of a std::variant): each alternative a component::api::typed::Case, whose label is
///   the descriptor's entry.
/// @param type The type's reflection.
/// @param fields The descriptor's entries, in WIT order.
/// @return The first problem, naming the type and the member; empty when there is none.
[[nodiscard]] consteval std::string bindingProblem(std::meta::info type,
                                                   std::span<std::string_view const> fields)
{
    // An alias is shown as what it names; its name is its namespace's and its identifier.
    auto const name = std::meta::is_type_alias(type)
                          ? std::string { std::meta::display_string_of(std::meta::parent_of(type)) }
                                + "::" + std::string { std::meta::identifier_of(type) }
                          : std::string { std::meta::display_string_of(type) };
    auto const unchecked = std::meta::access_context::unchecked();
    if (std::meta::is_type_alias(type) && detail::isVariant(type))
    {
        auto labels = std::vector<std::string_view> {};
        for (auto const alternative: std::meta::template_arguments_of(std::meta::dealias(type)))
        {
            if (!std::meta::has_template_arguments(alternative)
                || std::meta::template_of(alternative) != ^^component::api::typed::Case)
                return name + "'s alternative " + detail::decimal(labels.size()) + ", "
                       + std::string { std::meta::display_string_of(alternative) } + ", is no typed::Case";
            for (auto const member: std::meta::static_data_members_of(alternative, unchecked))
                if (std::meta::identifier_of(member) == "Label")
                    labels.push_back(std::meta::extract<std::string_view const&>(member));
        }
        return detail::namesProblem(name, "case", fields, labels);
    }
    if (std::meta::is_enum_type(type))
        return detail::namesProblem(
            name, "enumerator", fields, detail::identifiersOf(std::meta::enumerators_of(type)));
    if (!std::meta::is_class_type(type))
        return name + " is neither a record, flags, an enum nor a variant";
    if (detail::isSpecializedFor(^^component::api::typed::Record, type))
        return detail::namesProblem(
            name,
            "member",
            fields,
            detail::identifiersOf(std::meta::nonstatic_data_members_of(type, unchecked)));
    if (!detail::isSpecializedFor(^^component::api::typed::Flags, type))
        return name + " is a class no typed::Record or typed::Flags describes";
    auto const constants = std::meta::static_data_members_of(type, unchecked);
    if (auto problem = detail::namesProblem(name, "flag", fields, detail::identifiersOf(constants));
        !problem.empty())
        return problem;
    for (auto const& [index, constant]: core::views::enumerate(constants))
        if (std::meta::extract<uint32_t>(constant) != (uint32_t { 1 } << static_cast<uint32_t>(index)))
            return name + "::" + std::string { std::meta::identifier_of(constant) } + " is not bit "
                   + detail::decimal(static_cast<std::size_t>(index));
    auto const members = std::meta::nonstatic_data_members_of(type, unchecked);
    if (members.size() != 1 || std::meta::identifier_of(members.front()) != "bits")
        return name + " holds other members than its bits";
    return {};
}

/// Whether @p entity is a WIT type the generator writes a descriptor for: an enum, or a class
/// component::api::typed::Record or Flags is specialized for. A variant is an alias, which a type alias of
/// it cannot be told from, so a variant is checked from its descriptor alone.
/// @param entity A namespace member.
/// @return Whether it is.
[[nodiscard]] consteval bool isDescribedType(std::meta::info entity)
{
    if (!std::meta::is_type(entity) || std::meta::is_type_alias(entity))
        return false;
    return std::meta::is_enum_type(entity)
           || (std::meta::is_class_type(entity)
               && (detail::isSpecializedFor(^^component::api::typed::Record, entity)
                   || detail::isSpecializedFor(^^component::api::typed::Flags, entity)));
}

/// Whether @p member is a descriptor: a variable named `<Type>Fields`.
/// @param member A namespace member.
/// @return Whether it is.
[[nodiscard]] consteval bool isDescriptor(std::meta::info member)
{
    return std::meta::is_variable(member) && std::meta::has_identifier(member)
           && std::meta::identifier_of(member).ends_with(DescriptorSuffix)
           && std::meta::identifier_of(member).size() > DescriptorSuffix.size();
}

namespace detail
{
    /// The member of @p space named @p identifier, or a null reflection.
    [[nodiscard]] consteval std::meta::info memberNamed(std::meta::info space, std::string_view identifier)
    {
        for (auto const member: std::meta::members_of(space, std::meta::access_context::unchecked()))
            if (std::meta::has_identifier(member) && std::meta::identifier_of(member) == identifier)
                return member;
        return {};
    }

    /// The type @p descriptor describes: the member beside it named as it is but for DescriptorSuffix.
    [[nodiscard]] consteval std::meta::info describedBy(std::meta::info descriptor)
    {
        auto const identifier = std::meta::identifier_of(descriptor);
        return memberNamed(std::meta::parent_of(descriptor),
                           identifier.substr(0, identifier.size() - DescriptorSuffix.size()));
    }

    /// Appends @p problem, when there is one, to @p problems as a line of its own.
    consteval void addProblem(std::string& problems, std::string const& problem)
    {
        if (problem.empty())
            return;
        if (!problems.empty())
            problems += "\n";
        problems += problem;
    }
} // namespace detail

/// Why the generated bindings in the namespace @p Space are not what their descriptors say: every variable
/// `<Type>Fields` there describes the type `<Type>` beside it (bindingProblem()), and every enum, record and
/// flags type there (isDescribedType()) has its descriptor.
/// @return Every problem, one per line; empty when there is none.
template <std::meta::info Space>
[[nodiscard]] consteval std::string bindingsProblem()
{
    auto problems = std::string {};
    template for (constexpr auto member: std::define_static_array(
                      std::meta::members_of(Space, std::meta::access_context::unchecked())))
    {
        if constexpr (isDescriptor(member))
        {
            constexpr auto described = detail::describedBy(member);
            if constexpr (described == std::meta::info {})
                detail::addProblem(problems,
                                   std::string { std::meta::display_string_of(member) }
                                       + " describes no type beside it");
            else
                detail::addProblem(
                    problems, bindingProblem(described, std::span<std::string_view const> {[:member:] }));
        }
        else if constexpr (isDescribedType(member))
        {
            if constexpr (detail::memberNamed(Space,
                                              std::string { std::meta::identifier_of(member) }
                                                  + std::string { DescriptorSuffix })
                          == std::meta::info {})
                detail::addProblem(problems,
                                   std::string { std::meta::display_string_of(member) }
                                       + " has no descriptor "
                                       + std::string { std::meta::identifier_of(member) }
                                       + std::string { DescriptorSuffix });
        }
    }
    return problems;
}

/// bindingsProblem() of @p Root and of every namespace under it that discovery walks (a `testing` one is
/// skipped), so that a package's interfaces, each a namespace, are all read.
/// @return Every problem, one per line; empty when there is none.
template <std::meta::info Root>
[[nodiscard]] consteval std::string generatedBindingsProblem()
{
    auto problems = std::string {};
    template for (constexpr auto space: std::define_static_array(detail::walkedNamespaces(Root)))
        detail::addProblem(problems, bindingsProblem<space>());
    return problems;
}

} // namespace isoline::meta::reflection
