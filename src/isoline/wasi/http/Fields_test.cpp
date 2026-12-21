// SPDX-License-Identifier: Apache-2.0
// wasi:http's fields (P14b Task 11, D5): case-insensitive names that keep their case, validation before any
// change, WASI's forbidden set, immutable children, and the size limits.

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <ranges>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::http::testing::bytesOf;
using isoline::wasi::http::testing::HttpRig;
using isoline::wasi::http::testing::textOf;

namespace
{

/// The label of @p error's case.
[[nodiscard]] std::string_view labelOf(HeaderError const& error)
{
    return std::visit(
        [](auto const& alternative) { return std::remove_cvref_t<decltype(alternative)>::Label; }, error);
}

/// The label of the error @p result holds, or "ok".
template <typename T>
[[nodiscard]] std::string_view outcomeOf(typed::HostResult<std::expected<T, HeaderError>> const& result)
{
    REQUIRE(result.has_value());
    if (result->has_value())
        return "ok";
    return labelOf(result->error());
}

} // namespace

TEST_CASE("Fields.caseInsensitiveKeepsCasing")
{
    auto rig = HttpRig {};
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    CHECK(outcomeOf(fields.append(rig.call(), "Content-Type", bytesOf("text/plain"))) == "ok");
    auto const values = fields.get(rig.call(), "content-type");
    REQUIRE(values.has_value());
    REQUIRE(values->size() == 1);
    CHECK(textOf(values->front()) == "text/plain");
    CHECK(fields.has(rig.call(), "CONTENT-TYPE").value_or(false));
    auto const all = fields.copyAll(rig.call());
    REQUIRE(all.has_value());
    REQUIRE(all->size() == 1);
    CHECK(std::get<0>(all->front()) == "Content-Type");
    // An invalid name is no entry: get answers nothing.
    CHECK(fields.get(rig.call(), "bad name").value_or(std::vector<FieldValue> { {} }).empty());
}

TEST_CASE("Fields.setValidatesBeforeErasing")
{
    auto rig = HttpRig {};
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    REQUIRE(outcomeOf(fields.append(rig.call(), "x", bytesOf("old"))) == "ok");
    CHECK(outcomeOf(fields.set(rig.call(), "x", { bytesOf("ok"), bytesOf("bad\r\n") })) == "invalid-syntax");
    auto const kept = fields.get(rig.call(), "x");
    REQUIRE(kept.has_value());
    REQUIRE(kept->size() == 1);
    CHECK(textOf(kept->front()) == "old");
    CHECK(outcomeOf(fields.set(rig.call(), "X", { bytesOf("a"), bytesOf("b") })) == "ok");
    auto const replaced = fields.get(rig.call(), "x");
    REQUIRE(replaced.has_value());
    CHECK(replaced->size() == 2);
    CHECK(outcomeOf(fields.append(rig.call(), "bad name", bytesOf("v"))) == "invalid-syntax");
    CHECK(outcomeOf(fields.append(rig.call(), "y", bytesOf("bad\x7f"))) == "invalid-syntax");
    auto const removed = fields.getAndDelete(rig.call(), "x");
    REQUIRE(removed.has_value());
    REQUIRE(removed->has_value());
    CHECK((*removed)->size() == 2);
    CHECK_FALSE(fields.has(rig.call(), "x").value_or(true));
    CHECK(fields.data()->bytes == 0);
}

TEST_CASE("Fields.forbiddenRows")
{
    auto rig = HttpRig {};
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    for (auto const& row: ForbiddenFieldRows)
    {
        INFO(row.name);
        CHECK(outcomeOf(fields.append(rig.call(), std::string { row.name }, bytesOf("v"))) == "forbidden");
        CHECK(outcomeOf(fields.set(rig.call(), std::string { row.name }, { bytesOf("v") })) == "forbidden");
        CHECK(outcomeOf(fields.deleteFunction(rig.call(), std::string { row.name })) == "forbidden");
        auto const listed =
            rig.types().fieldsFromList(rig.call(), { { std::string { row.name }, bytesOf("v") } });
        REQUIRE(listed.has_value());
        REQUIRE_FALSE(listed->has_value());
        CHECK(labelOf(listed->error()) == "forbidden");
    }
    CHECK(outcomeOf(fields.append(rig.call(), "Connection", bytesOf("close"))) == "forbidden");
    // content-length becomes the body's known length at send (D5); te is stripped from the head there.
    CHECK(outcomeOf(fields.append(rig.call(), "content-length", bytesOf("3"))) == "ok");
    CHECK(outcomeOf(fields.append(rig.call(), "te", bytesOf("trailers"))) == "ok");
}

TEST_CASE("Fields.immutableChildren")
{
    auto rig = HttpRig {};
    auto headers = std::make_shared<FieldsData>();
    headers->entries.push_back(FieldEntry { .name = "a", .value = bytesOf("1") });
    auto request = rig.newRequest({}, headers);
    auto& host = rig.objectOf<HostRequest>(rig.resourceTypes().httpTypesRequest, request);
    auto child = host.getHeaders(rig.call());
    REQUIRE(child.has_value());
    auto& fields = rig.fieldsOf(*child);
    CHECK(fields.mutability() == FieldsMutability::Immutable);
    CHECK(outcomeOf(fields.append(rig.call(), "b", bytesOf("2"))) == "immutable");
    CHECK(outcomeOf(fields.set(rig.call(), "a", {})) == "immutable");
    CHECK(outcomeOf(fields.deleteFunction(rig.call(), "a")) == "immutable");
    CHECK(outcomeOf(fields.getAndDelete(rig.call(), "a")) == "immutable");
    auto clone = fields.clone(rig.call());
    REQUIRE(clone.has_value());
    auto& copy = rig.fieldsOf(*clone);
    CHECK(copy.mutability() == FieldsMutability::Mutable);
    CHECK(outcomeOf(copy.append(rig.call(), "b", bytesOf("2"))) == "ok");
    // The copy is the clone's own: the request's headers are unchanged.
    CHECK(headers->entries.size() == 1);
}

TEST_CASE("Fields.sizeExceeded")
{
    auto limits = core::http::HttpLimits {};
    limits.maxHeadBytes = 256;
    limits.maxFieldBytes = 64;
    auto rig = HttpRig { limits };
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    // One line past maxFieldBytes.
    CHECK(outcomeOf(fields.append(rig.call(), "long", FieldValue(64, 'x'))) == "size-exceeded");
    // Lines that each fit, summing past maxHeadBytes.
    auto appended = std::size_t { 0 };
    while (outcomeOf(fields.append(rig.call(), "v", FieldValue(40, 'x'))) == "ok")
        ++appended;
    CHECK(appended == 256 / lineBytes("v", 40));
    CHECK(fields.data()->bytes <= limits.maxHeadBytes);
    CHECK(outcomeOf(fields.set(rig.call(), "w", { FieldValue(40, 'y') })) == "size-exceeded");
    // Replacing what is there is measured net of it.
    CHECK(outcomeOf(fields.set(rig.call(), "v", { FieldValue(40, 'z') })) == "ok");
    CHECK(fields.data()->bytes == lineBytes("v", 40));
    auto many = std::vector<std::tuple<FieldName, FieldValue>> {};
    for (auto const index: std::views::iota(0, 10))
        many.emplace_back("n" + std::to_string(index), FieldValue(40, 'x'));
    auto const listed = rig.types().fieldsFromList(rig.call(), std::move(many));
    REQUIRE(listed.has_value());
    REQUIRE_FALSE(listed->has_value());
    CHECK(labelOf(listed->error()) == "size-exceeded");
}

TEST_CASE("Fields.entriesBounded")
{
    // Empty values take five bytes a line, far within maxHeadBytes: the entry count stops them at maxFields,
    // as core::http stops a head's field lines.
    auto limits = core::http::HttpLimits {};
    limits.maxFields = 8;
    auto rig = HttpRig { limits };
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, limits.maxFields))
        CHECK(outcomeOf(fields.append(rig.call(), "a", FieldValue {})) == "ok");
    CHECK(outcomeOf(fields.append(rig.call(), "b", FieldValue {})) == "size-exceeded");
    CHECK(fields.data()->entries.size() == limits.maxFields);
    // Replacing what is there is counted net of it.
    CHECK(outcomeOf(fields.set(rig.call(), "a", std::vector<FieldValue>(limits.maxFields))) == "ok");
    CHECK(outcomeOf(fields.set(rig.call(), "a", std::vector<FieldValue>(limits.maxFields + 1)))
          == "size-exceeded");
    CHECK(fields.data()->entries.size() == limits.maxFields);
    auto many = std::vector<std::tuple<FieldName, FieldValue>>(limits.maxFields + 1, { "c", FieldValue {} });
    auto const listed = rig.types().fieldsFromList(rig.call(), std::move(many));
    REQUIRE(listed.has_value());
    REQUIRE_FALSE(listed->has_value());
    CHECK(labelOf(listed->error()) == "size-exceeded");
}

TEST_CASE("Fields.fromListAndCoreFields")
{
    auto rig = HttpRig {};
    auto listed = rig.types().fieldsFromList(rig.call(), { { "A", bytesOf("1") }, { "b", bytesOf("2") } });
    REQUIRE(listed.has_value());
    REQUIRE(listed->has_value());
    auto& fields = rig.fieldsOf(**listed);
    auto const http = toHttpFields(*fields.data());
    REQUIRE(http.entries().size() == 2);
    CHECK(http.entries()[0].name == "A");
    auto const back = fieldsDataOf(http);
    CHECK(back.bytes == fields.data()->bytes);
    auto const invalid = rig.types().fieldsFromList(rig.call(), { { "a b", bytesOf("1") } });
    REQUIRE(invalid.has_value());
    REQUIRE_FALSE(invalid->has_value());
    CHECK(labelOf(invalid->error()) == "invalid-syntax");
}

// A field value is RFC 9110's field-value bytes, as the pinned suite's http-fields holds them: SP, HTAB,
// VCHAR and obs-text, kept as given (leading and trailing whitespace included); a head carries it without
// that whitespace.
TEST_CASE("Fields.valueBytesOfRfc9110")
{
    auto rig = HttpRig {};
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    for (auto const byte: std::views::iota(0, 256))
    {
        auto const isValid = byte == ' ' || byte == '\t' || (byte >= 0x21 && byte <= 0x7e) || byte >= 0x80;
        INFO(byte);
        auto const value = FieldValue { static_cast<uint8_t>(byte) };
        CHECK(outcomeOf(fields.set(rig.call(), "foo", { value })) == (isValid ? "ok" : "invalid-syntax"));
    }
    REQUIRE(outcomeOf(fields.set(rig.call(), "foo", { bytesOf(" \t padded \t") })) == "ok");
    REQUIRE(outcomeOf(fields.append(rig.call(), "bar", bytesOf(""))) == "ok");
    auto const kept = fields.get(rig.call(), "foo");
    REQUIRE(kept.has_value());
    REQUIRE(kept->size() == 1);
    CHECK(textOf(kept->front()) == " \t padded \t");
    auto const http = toHttpFields(*fields.data());
    CHECK(http.get("foo") == std::vector<std::string_view> { "padded" });
    CHECK(http.get("bar") == std::vector<std::string_view> { "" });
    auto const head = headFieldsOf(*fields.data());
    CHECK(head.get("foo") == std::vector<std::string_view> { "padded" });
}

// An entry appended or set under a name the fields already hold takes that name's first spelling, as the
// pinned suite's http-fields holds it (wasmtime's header map); a name of its own keeps its own.
TEST_CASE("Fields.laterEntriesTakeFirstCasing")
{
    auto rig = HttpRig {};
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    REQUIRE(outcomeOf(fields.append(rig.call(), "foo", bytesOf("val1"))) == "ok");
    REQUIRE(outcomeOf(fields.append(rig.call(), "FOO", bytesOf("val2"))) == "ok");
    REQUIRE(outcomeOf(fields.append(rig.call(), "Bar", bytesOf("x"))) == "ok");
    auto const all = fields.copyAll(rig.call());
    REQUIRE(all.has_value());
    REQUIRE(all->size() == 3);
    CHECK(std::get<0>((*all)[0]) == "foo");
    CHECK(std::get<0>((*all)[1]) == "foo");
    CHECK(std::get<0>((*all)[2]) == "Bar");
    REQUIRE(outcomeOf(fields.set(rig.call(), "BAR", { bytesOf("y") })) == "ok");
    auto const replaced = fields.copyAll(rig.call());
    REQUIRE(replaced.has_value());
    REQUIRE(replaced->size() == 3);
    CHECK(std::get<0>((*replaced)[2]) == "Bar");
}

TEST_CASE("Fields.hostBudgetRefuses")
{
    // Within every limit of a head, the store's own budget of host bytes for wasi:http stops the fields.
    auto wasiLimits = isoline::wasi::WasiLimits {};
    wasiLimits.maxHttpHostBytes = 4096;
    auto rig = HttpRig { {}, wasiLimits };
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    auto appended = std::size_t { 0 };
    while (appended < 8 && outcomeOf(fields.append(rig.call(), "v", FieldValue(1000, 'x'))) == "ok")
        ++appended;
    CHECK(appended < 4);
    auto many = std::vector<std::tuple<FieldName, FieldValue>>(4, { "w", FieldValue(1000, 'y') });
    auto const listed = rig.types().fieldsFromList(rig.call(), std::move(many));
    REQUIRE(listed.has_value());
    REQUIRE_FALSE(listed->has_value());
    CHECK(labelOf(listed->error()) == "size-exceeded");

    // A budget of nothing makes no fields at all: the host is out of memory.
    wasiLimits.maxHttpHostBytes = 0;
    auto empty = HttpRig { {}, wasiLimits };
    CHECK_FALSE(empty.types().makeFields(empty.call()).has_value());
}
