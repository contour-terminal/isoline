// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/HostFields.hpp>

#include <algorithm>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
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

    /// Whether @p byte may be in a field value: SP, HTAB, VCHAR or obs-text (RFC 9110 section 5.5).
    [[nodiscard]] constexpr bool isFieldValueByte(uint8_t byte) noexcept
    {
        return byte == ' ' || byte == '\t' || (byte >= 0x21 && byte <= 0x7e) || byte >= 0x80;
    }

    /// Whether @p name with @p value is a field line a guest's fields may hold: a token (core::http's check),
    /// and RFC 9110's field-value bytes, leading and trailing whitespace included (a head carries the value
    /// without it, wireValueOf()), as wasmtime and the pinned suite's http-fields take them.
    [[nodiscard]] bool isValidLine(std::string_view name, FieldValue const& value)
    {
        auto scratch = core::http::Fields {};
        return scratch.append(std::string { name }, std::string {}).has_value()
               && std::ranges::all_of(value, isFieldValueByte);
    }

    /// The spelling an entry named @p name takes in @p data: the first entry's of that name, compared without
    /// regard to case, as a header map keeps one name (and the pinned suite's http-fields holds it); else @p
    /// name.
    [[nodiscard]] std::string spellingOf(FieldsData const& data, std::string name)
    {
        auto const first = std::ranges::find_if(
            data.entries, [&name](FieldEntry const& entry) { return equalsIgnoringCase(entry.name, name); });
        if (first == data.entries.end())
            return name;
        return first->name;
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

    /// The entries @p data has named @p name.
    [[nodiscard]] std::size_t countNamed(FieldsData const& data, std::string_view name) noexcept
    {
        return static_cast<std::size_t>(std::ranges::count_if(
            data.entries, [name](FieldEntry const& entry) { return equalsIgnoringCase(entry.name, name); }));
    }

    /// A change to a fields' entries: what it takes away and what it adds.
    struct FieldsChange
    {
        std::size_t removedBytes = 0;   ///< The bytes of the entries it removes.
        std::size_t removedEntries = 0; ///< The entries it removes.
        std::size_t addedBytes = 0;     ///< The bytes of the lines it adds.
        std::size_t addedEntries = 0;   ///< The lines it adds.
        std::size_t longestLine = 0;    ///< The longest of them.
    };

    /// Whether @p data may take @p change: no line past the line limit, the bytes within the section's, the
    /// entries within the count, and what it then holds within its store's budget, which is charged for it.
    /// @return The bytes after it; or SizeExceeded.
    [[nodiscard]] std::expected<std::size_t, HeaderRefusal> sizeAfter(FieldsData& data,
                                                                      FieldsChange const& change,
                                                                      FieldsLimits const& limits) noexcept
    {
        auto const bytes = data.bytes - change.removedBytes + change.addedBytes;
        auto const entries = data.entries.size() - change.removedEntries + change.addedEntries;
        if (change.longestLine > limits.maxLineBytes || bytes > limits.maxSectionBytes
            || entries > limits.maxEntries)
            return std::unexpected { HeaderRefusal::SizeExceeded };
        if (data.charge.resize(heldBytesOf(bytes, entries)) == BudgetAnswer::Refused)
            return std::unexpected { HeaderRefusal::SizeExceeded };
        return bytes;
    }

    /// The change one line of @p bytes adds.
    [[nodiscard]] FieldsChange oneLine(std::size_t bytes) noexcept
    {
        return FieldsChange { .addedBytes = bytes, .addedEntries = 1, .longestLine = bytes };
    }

    /// Removes @p data's entries named @p name, and the room they took: their charge is given back, and a
    /// guest may keep the fields, and thousands like it.
    /// @return Their values, in order.
    std::vector<FieldValue> eraseNamed(FieldsData& data, std::string_view name)
    {
        auto const count = countNamed(data, name);
        auto values = std::vector<FieldValue> {};
        if (count == 0)
            return values;
        // Both at their size first, so that nothing can fail once an entry has moved.
        values.reserve(count);
        auto kept = std::vector<FieldEntry> {};
        kept.reserve(data.entries.size() - count);
        data.bytes -= bytesNamed(data, name);
        for (auto& entry: data.entries)
            if (equalsIgnoringCase(entry.name, name))
                values.push_back(std::move(entry.value));
            else
                kept.push_back(std::move(entry));
        data.entries = std::move(kept);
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
        auto const bytes = sizeAfter(data, oneLine(line), limits);
        if (!bytes)
            return std::unexpected { bytes.error() };
        data.bytes = *bytes;
        data.entries.push_back(FieldEntry { .name = std::move(name), .value = std::move(value) });
    }
    return data;
}

std::string wireValueOf(FieldValue const& value)
{
    auto const isWhitespace = [](uint8_t byte) {
        return byte == ' ' || byte == '\t';
    };
    auto const first = std::ranges::find_if_not(value, isWhitespace);
    auto const last = std::ranges::find_if_not(value | std::views::reverse, isWhitespace).base();
    return first < last ? std::string { first, last } : std::string {};
}

core::http::Fields toHttpFields(FieldsData const& data)
{
    auto fields = core::http::Fields {};
    for (auto const& entry: data.entries)
        std::ignore = fields.append(entry.name, wireValueOf(entry.value));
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

std::shared_ptr<FieldsData> chargedFieldsData(FieldsData data, std::shared_ptr<HostByteBudget> budget)
{
    data.charge = HostBytesCharge { std::move(budget) };
    if (data.charge.resize(heldBytesOf(data.bytes, data.entries.size())) == BudgetAnswer::Refused)
        return nullptr;
    return std::make_shared<FieldsData>(std::move(data));
}

std::shared_ptr<FieldsData> copyOf(FieldsData const& data)
{
    return chargedFieldsData(FieldsData { .entries = data.entries, .bytes = data.bytes },
                             data.charge.budget());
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
        auto const change = FieldsChange { .removedBytes = bytesNamed(*_data, name),
                                           .removedEntries = countNamed(*_data, name),
                                           .addedBytes = added,
                                           .addedEntries = value.size(),
                                           .longestLine = longest };
        auto const bytes = sizeAfter(*_data, change, _environment.limits);
        if (!bytes)
            return Result { refused(bytes.error()) };
        auto const spelling = spellingOf(*_data, std::move(name));
        std::ignore = eraseNamed(*_data, spelling);
        for (auto& each: value)
            _data->entries.push_back(FieldEntry { .name = spelling, .value = std::move(each) });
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
        auto values = eraseNamed(*_data, name);
        std::ignore = _data->charge.resize(heldBytesOf(_data->bytes, _data->entries.size())); // It shrank.
        return Result { std::move(values) };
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
        auto const bytes = sizeAfter(*_data, oneLine(line), _environment.limits);
        if (!bytes)
            return Result { refused(bytes.error()) };
        _data->entries.push_back(
            FieldEntry { .name = spellingOf(*_data, std::move(name)), .value = std::move(value) });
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
        // The guest may clone any number of times: each copy is charged against the store's budget.
        auto data = copyOf(*_data);
        if (data == nullptr)
            return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
        auto copy = std::make_unique<HostFields>(std::move(data), FieldsMutability::Mutable, _environment);
        return call.adopt<generated::http::types::IFields>(_environment.type, std::move(copy));
    });
}

} // namespace isoline::wasi::http
