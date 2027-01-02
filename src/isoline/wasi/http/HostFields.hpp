// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:http's `fields` (P14b D5, Task 11): a handle over entries shared by every handle onto them, with its
// own mutability. `request.get-headers`, `response.get-headers` and an incoming message hand out immutable
// children that share the data, not the parent object, so they stay valid after `consume-body` moved the
// message or the guest dropped it. Every mutation validates first, then applies.

#include <core/http/Framing.hpp>
#include <core/http/Message.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/generated/http/types.hpp>
#include <isoline/wasi/http/ErrorMapping.hpp>

namespace isoline::wasi::http
{

namespace typed = ::isoline::component::api::typed;
using generated::http::types::FieldName;
using generated::http::types::FieldValue;

/// Whether a fields handle may change its entries (D5).
enum class FieldsMutability : uint8_t
{
    Immutable, ///< A child of a message: every mutation is `immutable`.
    Mutable,   ///< Made by the guest (`fields`, `from-list`, `clone`).
};

/// One field name the guest may not set (D5: WASI's set, the suite's list).
struct ForbiddenFieldRow
{
    std::string_view name; ///< The name, lower case; compared without regard to case.
};

/// The names a guest's fields refuse with `forbidden`. `content-length` is not among them: it becomes the
/// body's known length at send (D5).
inline constexpr auto ForbiddenFieldRows = std::to_array<ForbiddenFieldRow>({
    { .name = "connection" },
    { .name = "keep-alive" },
    { .name = "proxy-authenticate" },
    { .name = "proxy-authorization" },
    { .name = "proxy-connection" },
    { .name = "transfer-encoding" },
    { .name = "upgrade" },
    { .name = "http2-settings" },
    { .name = "host" },
});

/// Whether @p name is one of ForbiddenFieldRows, compared without regard to case. A bool because it asks.
[[nodiscard]] bool isForbiddenField(std::string_view name) noexcept;

/// One entry: a name as the guest gave it, and its value's bytes.
struct FieldEntry
{
    std::string name; ///< The name, its case kept.
    FieldValue value; ///< The value.
};

/// The entries every handle onto one fields shares (D5), and the bytes they count against the limits.
/// Move-only: a copy is a new fields, charged anew (copyOf()).
struct FieldsData
{
    std::vector<FieldEntry> entries; ///< In order.
    std::size_t bytes = 0;           ///< Their lines' bytes together (`name: value` and CRLF each).
    /// What they hold against the store's WasiLimits::maxHttpHostBytes, whether the guest made them or a peer
    /// sent them: the guest decides how long it keeps either, and how often it clones them.
    HostBytesCharge charge {};
};

/// The host bytes a fields of @p bytes in @p entries entries holds: its lines, its entries and itself.
[[nodiscard]] constexpr std::size_t heldBytesOf(std::size_t bytes, std::size_t entries) noexcept
{
    return sizeof(FieldsData) + bytes + (entries * sizeof(FieldEntry));
}

/// @p data as fields a guest holds, charged against @p budget.
/// @return Them, shared; or null when the budget refuses them.
[[nodiscard]] std::shared_ptr<FieldsData> chargedFieldsData(FieldsData data,
                                                            std::shared_ptr<HostByteBudget> budget);

/// A copy of @p data's entries, charged against the budget @p data is charged against (if any).
/// @return It, shared; or null when the budget refuses it.
[[nodiscard]] std::shared_ptr<FieldsData> copyOf(FieldsData const& data);

/// The bounds a fields is held to: core::http's head limits (D5). The entry count is bounded as well as the
/// bytes, as core::http bounds a head's field lines: each entry is a host object that the bytes alone do not
/// count, so a guest's empty values would otherwise hold some ten times the section's bytes.
struct FieldsLimits
{
    std::size_t maxSectionBytes = std::size_t { 64 } * 1024; ///< HttpLimits::maxHeadBytes.
    std::size_t maxLineBytes = std::size_t { 16 } * 1024;    ///< HttpLimits::maxFieldBytes.
    std::size_t maxEntries = 100;                            ///< HttpLimits::maxFields.

    /// The limits of @p limits.
    [[nodiscard]] static FieldsLimits of(core::http::HttpLimits const& limits) noexcept
    {
        return FieldsLimits { .maxSectionBytes = limits.maxHeadBytes,
                              .maxLineBytes = limits.maxFieldBytes,
                              .maxEntries = limits.maxFields };
    }
};

/// What every fields handle needs: its resource type (for `clone`) and its limits.
struct FieldsEnvironment
{
    component::api::HostResourceType type; ///< `wasi:http/types#fields`.
    FieldsLimits limits;                   ///< The bounds.
};

/// The bytes one line of @p name and @p value takes: `name: value` and CRLF.
[[nodiscard]] constexpr std::size_t lineBytes(std::string_view name, std::size_t valueBytes) noexcept
{
    return name.size() + 2 + valueBytes + 2;
}

/// Validates @p entries as a new fields' contents: syntax, forbidden names and size.
/// @return Their data; or the first refusal.
[[nodiscard]] std::expected<FieldsData, HeaderRefusal> fieldsDataOf(
    std::vector<std::tuple<FieldName, FieldValue>> entries, FieldsLimits const& limits);

/// @p data's entries as core::http fields; one core::http refuses is left out (none is, after
/// fieldsDataOf()).
[[nodiscard]] core::http::Fields toHttpFields(FieldsData const& data);

/// @p value as a message head carries it: without its leading and trailing SP and HTAB (RFC 9110
/// section 5.5).
[[nodiscard]] std::string wireValueOf(FieldValue const& value);

/// @p fields as fields data (an incoming message's head or trailers, which core::http validated).
[[nodiscard]] FieldsData fieldsDataOf(core::http::Fields const& fields);

/// One `fields` handle.
class HostFields final: public generated::http::types::IFields
{
  public:
    /// @param data The entries, shared with every other handle onto them.
    /// @param mutability Whether this handle may change them.
    /// @param environment The resource type and the limits.
    HostFields(std::shared_ptr<FieldsData> data, FieldsMutability mutability, FieldsEnvironment environment);

    [[nodiscard]] typed::HostResult<std::vector<FieldValue>> get(typed::HostCall& call,
                                                                 FieldName name) noexcept override;
    [[nodiscard]] typed::HostResult<bool> has(typed::HostCall& call, FieldName name) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, HeaderError>> set(
        typed::HostCall& call, FieldName name, std::vector<FieldValue> value) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, HeaderError>> deleteFunction(
        typed::HostCall& call, FieldName name) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<std::vector<FieldValue>, HeaderError>> getAndDelete(
        typed::HostCall& call, FieldName name) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, HeaderError>> append(
        typed::HostCall& call, FieldName name, FieldValue value) noexcept override;
    [[nodiscard]] typed::HostResult<std::vector<std::tuple<FieldName, FieldValue>>> copyAll(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<typed::Own<generated::http::types::IFields>> clone(
        typed::HostCall& call) noexcept override;

    /// The shared entries.
    [[nodiscard]] std::shared_ptr<FieldsData> const& data() const noexcept { return _data; }

    /// Whether this handle may change them.
    [[nodiscard]] FieldsMutability mutability() const noexcept { return _mutability; }

  private:
    /// Refuses a mutation of @p name: immutable, then syntax, then forbidden.
    [[nodiscard]] std::expected<void, HeaderRefusal> admitsName(std::string_view name) const;

    std::shared_ptr<FieldsData> _data;
    FieldsMutability _mutability;
    FieldsEnvironment _environment;
};

} // namespace isoline::wasi::http
