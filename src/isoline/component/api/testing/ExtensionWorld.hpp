// SPDX-License-Identifier: Apache-2.0
#pragma once

// The extension world's own types (tests/component/extension/extension.wit) beside Contour's status-line
// world's (StatuslineWorld.hpp): the host-owned surface's tag and the control interface's shapes, with their
// typed-binding rows. What the world's host (Extension_test.cpp) and the extension benchmark
// (benchmarks/component) share.

#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/StatuslineWorld.hpp>

namespace isoline::component::api::testing
{

/// host.surface's C++ tag.
struct Surface
{
};

/// control.tab-info.
struct TabInfo
{
    std::string id {};
    std::string title {};
    bool isActive = false;

    bool operator==(TabInfo const&) const = default;
};

/// control.pane.
struct Pane
{
    std::string id {};
    std::optional<std::string> title {};
    std::vector<TabInfo> tabs {};

    bool operator==(Pane const&) const = default;
};

/// control.control-error.
using ControlError = std::variant<Case<"bad-request", std::string>,
                                  Case<"not-found", std::string>,
                                  Case<"forbidden", Unit>,
                                  Case<"failed", std::string>>;

/// What control.list-panes answers.
using PaneList = std::expected<std::vector<Pane>, ControlError>;

} // namespace isoline::component::api::testing

namespace isoline::component::api::typed
{

template <>
struct Record<testing::TabInfo>
{
    static constexpr auto Fields = std::tuple { field("id", &testing::TabInfo::id),
                                                field("title", &testing::TabInfo::title),
                                                field("is-active", &testing::TabInfo::isActive) };
};

template <>
struct Record<testing::Pane>
{
    static constexpr auto Fields = std::tuple { field("id", &testing::Pane::id),
                                                field("title", &testing::Pane::title),
                                                field("tabs", &testing::Pane::tabs) };
};

} // namespace isoline::component::api::typed
