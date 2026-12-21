// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/HostFields.hpp>

#include <algorithm>
#include <ranges>
#include <utility>

#include <isoline/wasi/http/Guarded.hpp>

namespace isoline::wasi::http
{

namespace
{
    /// Whether @p left and @p right are equal without regard to ASCII case.
    [[nodiscard]] bool equalsIgnoringCase(std::string_view left, std::string_view right) noexcept
    {
        auto const lower = [](char character) {
            return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a')
                                                          : character;
        };
        return left.size() == right.size()
               && std::ranges::equal(left, right, [&](char a, char b) { return lower(a) == lower(b); });
    }

    /// @p value's bytes as text.
    [[nodiscard]] std::string textOf(FieldValue const& value)
    {
        return std::string { value.begin(), value.end() };
    }

    /// Whether core::http takes @p name with @p value as a field line: a token, and a value with no CR, LF,
    /// NUL or other control character but HTAB, nor leading or trailing whitespace. core::http's fields are
    /// the one validator, so that what a guest's fields hold is what a message head may carry.
    [[nodiscard]] bool isValidLine(std::string_view name, FieldValue const& value)
    {
        auto scratch = core::http::Fields {};
        return scratch.append(std::string { name }, textOf(value)).has_value();
    }

    /// Whether @p name is a token (an empty value is valid for every name).
    [[nodiscard]] bool isValidName(std::string_view name)
    {
        return isValidLine(name, FieldValue {});
    }

    /// The bytes @p data's entries named @p name take.
    [[nodiscard]] std::size_t bytesNamed(FieldsData const& data, std::string_view name) noexcept
    {
        auto bytes = std::size_t { 0 };
        for (auto const& entry: data.entries)
            if (equalsIgnoringCase(entry.name, name))
                bytes += lineBytes(entry.name, entry.value.size());
        return bytes;
    }

    /// Whether @p data, its entries named @p name taking @p removed bytes, may take lines of @p added bytes,
    /// none past the line limit.
    [[nodiscard]] std::expected<std::size_t, HeaderRefusal> sizeAfter(FieldsData const& data,
                                                                      std::size_t removed,
                                                                      std::size_t added,
                                                                      std::size_t longestLine,
                                                                      FieldsLimits const& limits) noexcept
    {
        auto const bytes = data.bytes - removed + added;
        if (longestLine > limits.maxLineBytes || bytes > limits.maxSectionBytes)
            return std::unexpected { HeaderRefusal::SizeExceeded };
        return bytes;
    }

    /// Removes @p data's entries named @p name.
    /// @return Their values, in order.
    std::vector<FieldValue> eraseNamed(FieldsData& data, std::string_view name)
    {
        data.bytes -= bytesNamed(data, name);
        auto values = std::vector<FieldValue> {};
        for (auto& entry: data.entries)
            if (equalsIgnoringCase(entry.name, name))
                values.push_back(std::move(entry.value));
        std::erase_if(data.entries,
                      [name](FieldEntry const& entry) { return equalsIgnoringCase(entry.name, name); });
        return values;
    }

    /// The `header-error` result of @p refusal.
    [[nodiscard]] std::unexpected<HeaderError> refused(HeaderRefusal refusal)
    {
        return std::unexpected { headerErrorOf(refusal) };
    }
} // namespace

bool isForbiddenField(std::string_view name) noexcept
{
    return std::ranges::any_of(ForbiddenFieldRows, [name](ForbiddenFieldRow const& row) {
        return equalsIgnoringCase(row.name, name);
    });
}

std::expected<FieldsData, HeaderRefusal> fieldsDataOf(std::vector<std::tuple<FieldName, FieldValue>> entries,
                                                      FieldsLimits const& limits)
{
    auto data = FieldsData {};
    for (auto& [name, value]: entries)
    {
        if (!isValidLine(name, value))
            return std::unexpected { HeaderRefusal::InvalidSyntax };
        if (isForbiddenField(name))
            return std::unexpected { HeaderRefusal::Forbidden };
        auto const line = lineBytes(name, value.size());
        auto const bytes = sizeAfter(data, 0, line, line, limits);
        if (!bytes)
            return std::unexpected { bytes.error() };
        data.bytes = *bytes;
        data.entries.push_back(FieldEntry { .name = std::move(name), .value = std::move(value) });
    }
    return data;
}

core::http::Fields toHttpFields(FieldsData const& data)
{
    auto fields = core::http::Fields {};
    for (auto const& entry: data.entries)
        std::ignore = fields.append(entry.name, textOf(entry.value));
    return fields;
}

FieldsData fieldsDataOf(core::http::Fields const& fields)
{
    auto data = FieldsData {};
    for (auto const& field: fields.entries())
    {
        data.bytes += lineBytes(field.name, field.value.size());
        data.entries.push_back(FieldEntry { .name = field.name,
                                            .value = FieldValue { field.value.begin(), field.value.end() } });
    }
    return data;
}

HostFields::HostFields(std::shared_ptr<FieldsData> data,
                       FieldsMutability mutability,
                       FieldsEnvironment environment):
    _data { std::move(data) }, _mutability { mutability }, _environment { std::move(environment) }
{
}

std::expected<void, HeaderRefusal> HostFields::admitsName(std::string_view name) const
{
    if (_mutability == FieldsMutability::Immutable)
        return std::unexpected { HeaderRefusal::Immutable };
    if (!isValidName(name))
        return std::unexpected { HeaderRefusal::InvalidSyntax };
    if (isForbiddenField(name))
        return std::unexpected { HeaderRefusal::Forbidden };
    return {};
}

typed::HostResult<std::vector<FieldValue>> HostFields::get(typed::HostCall& /*call*/, FieldName name) noexcept
{
    return guarded([&] {
        auto values = std::vector<FieldValue> {};
        for (auto const& entry: _data->entries)
            if (equalsIgnoringCase(entry.name, name))
                values.push_back(entry.value);
        return typed::HostResult<std::vector<FieldValue>> { std::move(values) };
    });
}

typed::HostResult<bool> HostFields::has(typed::HostCall& /*call*/, FieldName name) noexcept
{
    return std::ranges::any_of(
        _data->entries, [&name](FieldEntry const& entry) { return equalsIgnoringCase(entry.name, name); });
}

typed::HostResult<std::expected<typed::Unit, HeaderError>> HostFields::set(
    typed::HostCall& /*call*/, FieldName name, std::vector<FieldValue> value) noexcept
{
    using Result = std::expected<typed::Unit, HeaderError>;
    return guarded([&]() -> typed::HostResult<Result> {
        if (auto const admitted = admitsName(name); !admitted)
            return Result { refused(admitted.error()) };
        // Every value is checked, and the size, before an entry is erased (D5).
        auto added = std::size_t { 0 };
        auto longest = std::size_t { 0 };
        for (auto const& each: value)
        {
            if (!isValidLine(name, each))
                return Result { refused(HeaderRefusal::InvalidSyntax) };
            auto const line = lineBytes(name, each.size());
            added += line;
            longest = std::max(longest, line);
        }
        auto const bytes = sizeAfter(*_data, bytesNamed(*_data, name), added, longest, _environment.limits);
        if (!bytes)
            return Result { refused(bytes.error()) };
        std::ignore = eraseNamed(*_data, name);
        for (auto& each: value)
            _data->entries.push_back(FieldEntry { .name = name, .value = std::move(each) });
        _data->bytes = *bytes;
        return Result { typed::Unit {} };
    });
}

typed::HostResult<std::expected<typed::Unit, HeaderError>> HostFields::deleteFunction(typed::HostCall& call,
                                                                                      FieldName name) noexcept
{
    using Result = std::expected<typed::Unit, HeaderError>;
    return getAndDelete(call, std::move(name)).transform([](auto&& removed) -> Result {
        if (!removed)
            return std::unexpected { std::move(removed.error()) };
        return typed::Unit {};
    });
}

typed::HostResult<std::expected<std::vector<FieldValue>, HeaderError>> HostFields::getAndDelete(
    typed::HostCall& /*call*/, FieldName name) noexcept
{
    using Result = std::expected<std::vector<FieldValue>, HeaderError>;
    return guarded([&]() -> typed::HostResult<Result> {
        if (auto const admitted = admitsName(name); !admitted)
            return Result { refused(admitted.error()) };
        return Result { eraseNamed(*_data, name) };
    });
}

typed::HostResult<std::expected<typed::Unit, HeaderError>> HostFields::append(typed::HostCall& /*call*/,
                                                                              FieldName name,
                                                                              FieldValue value) noexcept
{
    using Result = std::expected<typed::Unit, HeaderError>;
    return guarded([&]() -> typed::HostResult<Result> {
        if (auto const admitted = admitsName(name); !admitted)
            return Result { refused(admitted.error()) };
        if (!isValidLine(name, value))
            return Result { refused(HeaderRefusal::InvalidSyntax) };
        auto const line = lineBytes(name, value.size());
        auto const bytes = sizeAfter(*_data, 0, line, line, _environment.limits);
        if (!bytes)
            return Result { refused(bytes.error()) };
        _data->entries.push_back(FieldEntry { .name = std::move(name), .value = std::move(value) });
        _data->bytes = *bytes;
        return Result { typed::Unit {} };
    });
}

typed::HostResult<std::vector<std::tuple<FieldName, FieldValue>>> HostFields::copyAll(
    typed::HostCall& /*call*/) noexcept
{
    using Entries = std::vector<std::tuple<FieldName, FieldValue>>;
    return guarded([&] {
        auto entries = Entries {};
        entries.reserve(_data->entries.size());
        for (auto const& entry: _data->entries)
            entries.emplace_back(entry.name, entry.value);
        return typed::HostResult<Entries> { std::move(entries) };
    });
}

typed::HostResult<typed::Own<generated::http::types::IFields>> HostFields::clone(
    typed::HostCall& call) noexcept
{
    using Result = typed::Own<generated::http::types::IFields>;
    return guarded([&]() -> typed::HostResult<Result> {
        auto copy = std::make_unique<HostFields>(
            std::make_shared<FieldsData>(*_data), FieldsMutability::Mutable, _environment);
        return call.adopt<generated::http::types::IFields>(_environment.type, std::move(copy));
    });
}

} // namespace isoline::wasi::http
