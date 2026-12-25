// SPDX-License-Identifier: Apache-2.0
// isoline_wasi_http_fields_fuzzer (P14b Task 19): runs each input as a program of wasi:http `fields`
// operations (constructor, from-list, get, has, set, delete, get-and-delete, append, copy-all, clone, drop)
// and of the requests that take fields as their headers and hand out immutable children (get-headers),
// against a model of what each must answer. Small limits put every bound within reach of a short input. A
// finding is an answer the model does not expect, and a fields whose entries differ from the model's, after
// any operation, on any handle: a name or value with CR, LF, NUL or another control character accepted, a
// mutation of an immutable child that took, a size or count past the limits, or a child whose entries changed
// or went away when its parent was dropped. A crash, a sanitizer report, or growth past libFuzzer's
// -rss_limit_mb or -timeout is a finding too.
#include <core/async/Task.hpp>
#include <core/http/Framing.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/NetError.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "ComponentFuzzTargets.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/http/HostFields.hpp>
#include <isoline/wasi/http/HostMessages.hpp>
#include <isoline/wasi/http/WasiHttp.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

namespace
{

namespace api = isoline::component::api;
namespace http = isoline::wasi::http;
namespace typed = isoline::component::api::typed;
using Fields = isoline::wasi::generated::http::types::IFields;
using Request = isoline::wasi::generated::http::types::IRequest;

/// The limits the fuzzed fields are held to: small, so that short inputs reach each.
[[nodiscard]] core::http::HttpLimits fuzzLimits()
{
    auto limits = core::http::HttpLimits {};
    limits.maxHeadBytes = 512;
    limits.maxFieldBytes = 128;
    limits.maxFields = 12;
    return limits;
}

/// The most operations one input runs, and the most handles of each kind it holds at once.
constexpr auto MaxOperations = std::size_t { 512 };
constexpr auto MaxFieldsHandles = std::size_t { 8 };
constexpr auto MaxRequests = std::size_t { 4 };

/// A guest that imports wasi:http/types' resources and nothing else: its store holds the host's objects.
constexpr auto HttpTypesGuest = std::string_view { R"((component
  (import "wasi:http/types@0.3.3" (instance $http
    (export "fields" (type (sub resource)))
    (export "request" (type (sub resource)))
    (export "request-options" (type (sub resource)))
    (export "response" (type (sub resource))))))
)" };

/// A connector that refuses every dial: nothing here dials.
class RefusingConnector final: public core::net::IConnector
{
  public:
    [[nodiscard]] core::async::Task<core::net::SocketResult> connect(
        std::string /*host*/, std::uint16_t /*port*/, core::net::DialOptions /*options*/) override
    {
        co_return std::unexpected { core::net::makeNetError(core::net::NetErrorCode::PermissionDenied) };
    }
};

// ---------------------------------------------------------------------------------------------------------
// The model: what WASI and RFC 9110 say a fields holds and answers, written apart from the host's code.

/// One entry of the model.
struct ModelEntry
{
    std::string name;  ///< As given.
    std::string value; ///< Its bytes.
};

using Model = std::vector<ModelEntry>;

/// Whether @p octet is a tchar (RFC 9110 section 5.6.2).
[[nodiscard]] bool isTchar(char octet) noexcept
{
    constexpr auto Symbols = std::string_view { "!#$%&'*+-.^_`|~" };
    return (octet >= '0' && octet <= '9') || (octet >= 'a' && octet <= 'z') || (octet >= 'A' && octet <= 'Z')
           || Symbols.contains(octet);
}

/// Whether @p name is a field name: one or more tchar.
[[nodiscard]] bool isValidName(std::string_view name) noexcept
{
    return !name.empty() && std::ranges::all_of(name, isTchar);
}

/// Whether @p value is a field value: VCHAR, obs-text, SP and HTAB only (RFC 9110 section 5.5), whitespace at
/// either end included (a head carries the value without it, wireValueOf()).
[[nodiscard]] bool isValidValue(std::string_view value) noexcept
{
    return std::ranges::all_of(value, [](char octet) {
        auto const code = static_cast<unsigned char>(octet);
        return code == ' ' || code == '\t' || (code >= 0x21 && code <= 0x7e) || code >= 0x80;
    });
}

/// @p text in lower case (ASCII).
[[nodiscard]] std::string lowerOf(std::string_view text)
{
    auto lower = std::string { text };
    for (auto& octet: lower)
        if (octet >= 'A' && octet <= 'Z')
            octet = static_cast<char>(octet - 'A' + 'a');
    return lower;
}

/// Whether the guest may not set @p name: WASI's forbidden set.
[[nodiscard]] bool isForbidden(std::string_view name)
{
    constexpr auto Names = std::to_array<std::string_view>({ "connection",
                                                             "keep-alive",
                                                             "proxy-authenticate",
                                                             "proxy-authorization",
                                                             "proxy-connection",
                                                             "transfer-encoding",
                                                             "upgrade",
                                                             "http2-settings",
                                                             "host" });
    return std::ranges::contains(Names, lowerOf(name));
}

/// The bytes a line of @p name and @p value takes in a head: `name: value` and CRLF.
[[nodiscard]] std::size_t lineOf(std::string_view name, std::string_view value) noexcept
{
    return name.size() + 2 + value.size() + 2;
}

/// The bytes @p model's lines take.
[[nodiscard]] std::size_t bytesOf(Model const& model) noexcept
{
    auto bytes = std::size_t { 0 };
    for (auto const& entry: model)
        bytes += lineOf(entry.name, entry.value);
    return bytes;
}

/// Whether @p entry is named @p name, without regard to case.
[[nodiscard]] bool isNamed(ModelEntry const& entry, std::string_view name)
{
    return lowerOf(entry.name) == lowerOf(name);
}

/// The spelling an entry named @p name takes in @p model when appended or set: the first entry's of that
/// name, compared without regard to case; else @p name.
[[nodiscard]] std::string spellingOf(Model const& model, std::string const& name)
{
    auto const first =
        std::ranges::find_if(model, [&name](ModelEntry const& entry) { return isNamed(entry, name); });
    return first == model.end() ? name : first->name;
}

/// The values of @p model's entries named @p name, in order.
[[nodiscard]] std::vector<std::string> valuesNamed(Model const& model, std::string_view name)
{
    auto values = std::vector<std::string> {};
    for (auto const& entry: model)
        if (isNamed(entry, name))
            values.push_back(entry.value);
    return values;
}

/// Whether @p model, with @p removed taken away and @p added put in, keeps within @p limits.
[[nodiscard]] bool fits(Model const& model,
                        std::string_view removed,
                        Model const& added,
                        core::http::HttpLimits const& limits)
{
    auto kept = Model {};
    for (auto const& entry: model)
        if (removed.empty() || !isNamed(entry, removed))
            kept.push_back(entry);
    for (auto const& entry: added)
    {
        if (lineOf(entry.name, entry.value) > limits.maxFieldBytes)
            return false;
        kept.push_back(entry);
    }
    return bytesOf(kept) <= limits.maxHeadBytes && kept.size() <= limits.maxFields;
}

/// The outcome the model expects of a mutation: "ok" or a header-error's label.
using Expected = std::string_view;

// ---------------------------------------------------------------------------------------------------------
// The host side: a store per input over one engine, WasiHost and wasi:http host built once.

/// What every input shares: the engine, the component, the WASI and wasi:http hosts, and the linker.
class Host
{
  public:
    Host():
        _loader { _engine },
        _validator { _engine },
        _host { _fixture.services(), isoline::wasi::WasiLimits {} },
        _http { _host, http::WasiHttpServices { .connector = _connector, .limits = fuzzLimits() } },
        _types { _host, http::WasiHttpServices { .connector = _connector, .limits = fuzzLimits() } }
    {
        auto bytes = isoline::text::compileText(
            HttpTypesGuest, isoline::text::TextLimits {}, isoline::component::text::Forms);
        if (!bytes)
            return;
        auto component = api::Component::load(_engine, *bytes, api::ComponentConfig {}, _loader, _validator);
        if (!component || !_http.define(_linker))
            return;
        _component.emplace(std::move(*component));
    }

    /// Whether it was built: the guest loaded and the wasi:http host defined.
    [[nodiscard]] bool ready() const noexcept { return _component.has_value(); }

    /// A new store of the guest, instantiated.
    /// @return It and its instance; or none.
    [[nodiscard]] std::optional<std::pair<std::unique_ptr<api::ComponentStore>, api::ComponentInstance>>
    newStore()
    {
        auto context = _fixture.run(isoline::wasi::WasiContext::create(
            _fixture.services(), isoline::wasi::Grants {}, isoline::wasi::WasiLimits {}, nullptr));
        if (!context)
            return std::nullopt;
        auto store = std::make_unique<api::ComponentStore>(
            _engine, _allocator, api::ComponentConfig {}, std::move(*context));
        auto instance = store->instantiate(*_component, _linker);
        if (!instance)
            return std::nullopt;
        return std::pair { std::move(store), std::move(*instance) };
    }

    /// The types host: the constructors and static functions.
    [[nodiscard]] http::HostHttpTypes& types() noexcept { return _types; }

    /// The resource types.
    [[nodiscard]] isoline::wasi::generated::ResourceTypes const& resourceTypes() const noexcept
    {
        return _host.resourceTypes();
    }

  private:
    isoline::api::Engine _engine { isoline::api::EngineConfig {} };
    api::EngineCoreModuleLoader _loader;
    api::EngineCoreModuleValidator _validator;
    isoline::api::HeapMemoryAllocator _allocator {};
    isoline::wasi::testing::WasiFixture _fixture {};
    RefusingConnector _connector {};
    isoline::wasi::WasiHost _host;
    http::WasiHttp _http;
    http::HostHttpTypes _types;
    api::Linker _linker { api::ComponentConfig {} };
    std::optional<api::Component> _component {};
};

/// The host every input runs in.
[[nodiscard]] Host& host()
{
    static auto instance = Host {};
    return instance;
}

// ---------------------------------------------------------------------------------------------------------
// The program: operations decoded from the input.

/// The input, read a byte at a time; zero past its end.
class Reader
{
  public:
    explicit Reader(std::span<std::byte const> bytes) noexcept: _bytes { bytes } {}

    [[nodiscard]] bool done() const noexcept { return _at >= _bytes.size(); }

    [[nodiscard]] uint8_t next() noexcept
    {
        if (done())
            return 0;
        return static_cast<uint8_t>(_bytes[_at++]);
    }

    /// The next @p count bytes as text (fewer at the end).
    [[nodiscard]] std::string text(std::size_t count)
    {
        auto result = std::string {};
        while (result.size() < count && !done())
            result.push_back(static_cast<char>(next()));
        return result;
    }

  private:
    std::span<std::byte const> _bytes;
    std::size_t _at = 0;
};

/// Names a program picks from: valid ones that differ in case only, forbidden ones, and invalid ones.
constexpr auto NameTable = std::to_array<std::string_view>({
    "a",
    "A",
    "b",
    "x-name",
    "X-Name",
    "content-type",
    "Content-Length",
    "host",
    "Connection",
    "TRANSFER-ENCODING",
    "te",
    "bad name",
    "",
    "a:b",
    "x\r\ny",
    std::string_view { "x\0y", 3 },
    "\xc3\xa9",
    "upgrade",
});

/// Values a program picks from: valid ones, ones with whitespace at an end, and control characters.
constexpr auto ValueTable = std::to_array<std::string_view>({
    "",
    "v",
    "text/plain",
    "a\tb",
    "a b",
    " lead",
    "trail ",
    "\tx",
    "x\r\ny",
    "x\ny",
    "x\ry",
    std::string_view { "nul\0", 4 },
    "\x7f",
    "\x80\xff",
    "\x01",
    "ok",
});

/// The next name of @p input.
[[nodiscard]] std::string nameOf(Reader& input)
{
    auto const kind = input.next();
    switch (kind % 3)
    {
        case 0: return std::string { NameTable.at(input.next() % NameTable.size()) };
        case 1: return input.text(input.next() % 16);
        default: return "n" + std::to_string(input.next() % 32);
    }
}

/// The next value of @p input.
[[nodiscard]] std::string valueOf(Reader& input)
{
    auto const kind = input.next();
    switch (kind % 3)
    {
        case 0: return std::string { ValueTable.at(input.next() % ValueTable.size()) };
        case 1: return input.text(input.next() % 64);
        default: return std::string(std::size_t { input.next() } * 2, 'v');
    }
}

/// @p text as a field value.
[[nodiscard]] http::FieldValue bytesOf(std::string_view text)
{
    auto bytes = http::FieldValue {};
    for (auto const octet: text)
        bytes.push_back(static_cast<uint8_t>(octet));
    return bytes;
}

/// @p value as text.
[[nodiscard]] std::string textOf(http::FieldValue const& value)
{
    return std::string { value.begin(), value.end() };
}

/// The label of a header-error.
[[nodiscard]] std::string_view labelOf(http::HeaderError const& error)
{
    return std::visit(
        [](auto const& alternative) { return std::remove_cvref_t<decltype(alternative)>::Label; }, error);
}

/// @p text with its control characters escaped, for a finding's message.
[[nodiscard]] std::string shown(std::string_view text)
{
    auto result = std::string {};
    for (auto const octet: text)
    {
        auto const code = static_cast<unsigned char>(octet);
        if (code < 0x20 || code >= 0x7f || octet == '\\')
            result += std::format("\\x{:02x}", code);
        else
            result.push_back(octet);
    }
    return result;
}

/// One live fields handle and what the model says it holds.
struct FieldsSlot
{
    typed::Own<Fields> own;                                              ///< The handle.
    Model model;                                                         ///< Its entries.
    http::FieldsMutability mutability = http::FieldsMutability::Mutable; ///< Whether it may change them.
};

/// One live request and what the model says its headers hold.
struct RequestSlot
{
    typed::Own<Request> own; ///< The handle.
    Model model;             ///< Its headers.
};

/// One input's run: its store, its handles, and the model of each.
class Program
{
  public:
    Program(Host& host, std::unique_ptr<api::ComponentStore> store, api::ComponentInstance instance):
        _host { &host },
        _store { std::move(store) },
        _instance { std::move(instance) },
        _context { *_store },
        _call { _context }
    {
    }

    Program(Program const&) = delete;
    Program& operator=(Program const&) = delete;
    Program(Program&&) = delete;
    Program& operator=(Program&&) = delete;
    ~Program() = default;

    /// Runs the operations of @p input.
    /// @return Nothing, or the first finding.
    [[nodiscard]] std::expected<void, std::string> run(Reader& input)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, MaxOperations))
        {
            if (input.done())
                break;
            _step = index;
            if (auto const stepped = step(input); !stepped)
                return stepped;
            if (auto const checked = checkAll(); !checked)
                return checked;
        }
        return {};
    }

  private:
    using Step = std::expected<void, std::string>;

    /// A finding at the current operation.
    template <typename... Args>
    [[nodiscard]] std::unexpected<std::string> finding(std::format_string<Args...> format,
                                                       Args&&... args) const
    {
        return std::unexpected { std::format(
            "operation {}: {}", _step, std::format(format, std::forward<Args>(args)...)) };
    }

    /// The fields object @p slot names.
    [[nodiscard]] http::HostFields* fieldsOf(FieldsSlot const& slot)
    {
        return dynamic_cast<http::HostFields*>(
            _call.object<Fields>(_host->resourceTypes().httpTypesFields, slot.own));
    }

    /// The live fields slot @p selector picks, or none.
    [[nodiscard]] FieldsSlot* pickFields(uint8_t selector)
    {
        if (_fields.empty())
            return nullptr;
        return &_fields[selector % _fields.size()];
    }

    /// Adopts @p fields as a new slot with @p model.
    [[nodiscard]] Step adoptFields(std::unique_ptr<Fields> fields,
                                   Model model,
                                   http::FieldsMutability mutability)
    {
        auto own = _call.adopt(_host->resourceTypes().httpTypesFields, std::move(fields));
        if (!own)
            return finding("the store refused to adopt a fields");
        return keep(std::move(*own), std::move(model), mutability);
    }

    /// Keeps @p own as a new slot, or drops it when the slots are full.
    [[nodiscard]] Step keep(typed::Own<Fields> own, Model model, http::FieldsMutability mutability)
    {
        if (_fields.size() >= MaxFieldsHandles)
        {
            if (!_call.release(_host->resourceTypes().httpTypesFields, own))
                return finding("the store refused to drop a fields");
            return {};
        }
        _fields.push_back(
            FieldsSlot { .own = std::move(own), .model = std::move(model), .mutability = mutability });
        return {};
    }

    /// Compares a mutation's result with what the model expected.
    template <typename T>
    [[nodiscard]] Step compare(std::string_view operation,
                               typed::HostResult<std::expected<T, http::HeaderError>> const& result,
                               Expected expected,
                               std::string_view name)
    {
        if (!result)
            return finding("{}('{}') failed in the host", operation, shown(name));
        auto const actual = result->has_value() ? std::string_view { "ok" } : labelOf(result->error());
        if (actual != expected)
            return finding("{}('{}') answered {}, the model {}", operation, shown(name), actual, expected);
        return {};
    }

    /// What a mutation of @p slot's @p name expects before its values: immutable, invalid-syntax, forbidden.
    [[nodiscard]] static std::optional<Expected> refusalOfName(FieldsSlot const& slot, std::string_view name)
    {
        if (slot.mutability == http::FieldsMutability::Immutable)
            return "immutable";
        if (!isValidName(name))
            return "invalid-syntax";
        if (isForbidden(name))
            return "forbidden";
        return std::nullopt;
    }

    [[nodiscard]] Step step(Reader& input)
    {
        switch (input.next() % 14)
        {
            case 0: return newFields();
            case 1: return fromList(input);
            case 2: return append(input);
            case 3: return set(input);
            case 4: return remove(input, Removal::Delete);
            case 5: return remove(input, Removal::GetAndDelete);
            case 6: return get(input);
            case 7: return has(input);
            case 8: return clone(input);
            case 9: return dropFields(input);
            case 10: return newRequest(input);
            case 11: return getHeaders(input);
            case 12: return dropRequest(input);
            default: return copyAll(input);
        }
    }

    [[nodiscard]] Step newFields()
    {
        auto made = _host->types().makeFields(_call);
        if (!made)
            return finding("the fields constructor failed in the host");
        return adoptFields(std::move(*made), {}, http::FieldsMutability::Mutable);
    }

    [[nodiscard]] Step fromList(Reader& input)
    {
        auto const count = input.next() % 16;
        auto entries = std::vector<std::tuple<http::FieldName, http::FieldValue>> {};
        auto model = Model {};
        auto expected = Expected { "ok" };
        for ([[maybe_unused]] auto const index: std::views::iota(0, count))
        {
            auto name = nameOf(input);
            auto value = valueOf(input);
            entries.emplace_back(name, bytesOf(value));
            if (expected != "ok")
                continue;
            // Each entry in turn: its syntax, then the forbidden set, then the size with it. The added entry
            // is named, not a temporary: GCC 16 reads a temporary bound to fits()'s reference as dangling
            // here.
            auto const added = Model { ModelEntry { .name = name, .value = value } };
            if (!isValidName(name) || !isValidValue(value))
                expected = "invalid-syntax";
            else if (isForbidden(name))
                expected = "forbidden";
            else if (!fits(model, {}, added, fuzzLimits()))
                expected = "size-exceeded";
            else
                model.push_back(ModelEntry { .name = std::move(name), .value = std::move(value) });
        }
        auto listed = _host->types().fieldsFromList(_call, std::move(entries));
        if (auto const compared = compare("from-list", listed, expected, {}); !compared)
            return compared;
        if (!listed->has_value())
            return {};
        return keep(std::move(**listed), std::move(model), http::FieldsMutability::Mutable);
    }

    [[nodiscard]] Step append(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        auto const name = nameOf(input);
        auto const value = valueOf(input);
        if (slot == nullptr)
            return {};
        auto expected = refusalOfName(*slot, name).value_or("ok");
        if (expected == "ok" && !isValidValue(value))
            expected = "invalid-syntax";
        auto const added = Model { ModelEntry { .name = name, .value = value } };
        if (expected == "ok" && !fits(slot->model, {}, added, fuzzLimits()))
            expected = "size-exceeded";
        auto const result = fieldsOf(*slot)->append(_call, name, bytesOf(value));
        if (auto const compared = compare("append", result, expected, name); !compared)
            return compared;
        if (expected == "ok")
            slot->model.push_back(ModelEntry { .name = spellingOf(slot->model, name), .value = value });
        return {};
    }

    [[nodiscard]] Step set(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        auto const name = nameOf(input);
        auto values = std::vector<std::string> {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, input.next() % 4))
            values.push_back(valueOf(input));
        if (slot == nullptr)
            return {};
        auto added = Model {};
        auto const spelling = spellingOf(slot->model, name);
        for (auto const& value: values)
            added.push_back(ModelEntry { .name = spelling, .value = value });
        auto expected = refusalOfName(*slot, name).value_or("ok");
        if (expected == "ok" && !std::ranges::all_of(values, isValidValue))
            expected = "invalid-syntax";
        if (expected == "ok" && !fits(slot->model, name, added, fuzzLimits()))
            expected = "size-exceeded";
        auto host = std::vector<http::FieldValue> {};
        for (auto const& value: values)
            host.push_back(bytesOf(value));
        auto const result = fieldsOf(*slot)->set(_call, name, std::move(host));
        if (auto const compared = compare("set", result, expected, name); !compared)
            return compared;
        if (expected == "ok")
        {
            std::erase_if(slot->model, [&name](ModelEntry const& entry) { return isNamed(entry, name); });
            std::ranges::move(added, std::back_inserter(slot->model));
        }
        return {};
    }

    /// Which of the two removals.
    enum class Removal : uint8_t
    {
        Delete,       ///< `delete`: nothing back.
        GetAndDelete, ///< `get-and-delete`: the values removed, in order.
    };

    [[nodiscard]] Step remove(Reader& input, Removal removal)
    {
        auto* const slot = pickFields(input.next());
        auto const name = nameOf(input);
        if (slot == nullptr)
            return {};
        auto const expected = refusalOfName(*slot, name).value_or("ok");
        auto const values = valuesNamed(slot->model, name);
        if (removal == Removal::Delete)
        {
            if (auto const compared =
                    compare("delete", fieldsOf(*slot)->deleteFunction(_call, name), expected, name);
                !compared)
                return compared;
        }
        else
        {
            auto const result = fieldsOf(*slot)->getAndDelete(_call, name);
            if (auto const compared = compare("get-and-delete", result, expected, name); !compared)
                return compared;
            if (result->has_value()
                && !std::ranges::equal(
                    **result, values, {}, [](http::FieldValue const& value) { return textOf(value); }))
                return finding("get-and-delete('{}') answered values the model does not hold", shown(name));
        }
        if (expected == "ok")
            std::erase_if(slot->model, [&name](ModelEntry const& entry) { return isNamed(entry, name); });
        return {};
    }

    [[nodiscard]] Step get(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        auto const name = nameOf(input);
        if (slot == nullptr)
            return {};
        auto const result = fieldsOf(*slot)->get(_call, name);
        if (!result)
            return finding("get('{}') failed in the host", shown(name));
        if (!std::ranges::equal(
                *result, valuesNamed(slot->model, name), {}, [](http::FieldValue const& value) {
                    return textOf(value);
                }))
            return finding("get('{}') answered {} values, the model {}",
                           shown(name),
                           result->size(),
                           valuesNamed(slot->model, name).size());
        return {};
    }

    [[nodiscard]] Step has(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        auto const name = nameOf(input);
        if (slot == nullptr)
            return {};
        auto const result = fieldsOf(*slot)->has(_call, name);
        if (!result)
            return finding("has('{}') failed in the host", shown(name));
        if (*result == valuesNamed(slot->model, name).empty())
            return finding("has('{}') answered {}", shown(name), *result);
        return {};
    }

    [[nodiscard]] Step clone(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        if (slot == nullptr)
            return {};
        auto model = slot->model;
        auto cloned = fieldsOf(*slot)->clone(_call);
        if (!cloned)
            return finding("clone failed in the host");
        return keep(std::move(*cloned), std::move(model), http::FieldsMutability::Mutable);
    }

    [[nodiscard]] Step dropFields(Reader& input)
    {
        if (_fields.empty())
            return {};
        auto const index = input.next() % _fields.size();
        if (!_call.release(_host->resourceTypes().httpTypesFields, _fields[index].own))
            return finding("the store refused to drop a fields");
        _fields.erase(_fields.begin() + static_cast<std::ptrdiff_t>(index));
        return {};
    }

    /// `request.new` with a fields slot as its headers: the request takes the fields' entries, the handle is
    /// gone, and a child of either keeps them.
    [[nodiscard]] Step newRequest(Reader& input)
    {
        if (_fields.empty() || _requests.size() >= MaxRequests)
            return {};
        auto const index = input.next() % _fields.size();
        auto released = _call.release(_host->resourceTypes().httpTypesFields, _fields[index].own);
        if (!released)
            return finding("the store refused to hand over a fields");
        auto* const fields = dynamic_cast<http::HostFields*>(released->get());
        if (fields == nullptr)
            return finding("a fields handle held another object");
        auto model = std::move(_fields[index].model);
        _fields.erase(_fields.begin() + static_cast<std::ptrdiff_t>(index));
        auto request = std::make_unique<http::HostRequest>(http::RequestLine {},
                                                           fields->data(),
                                                           nullptr,
                                                           http::ConsumedBody {},
                                                           _host->types().environment(),
                                                           isoline::wasi::HostBytesCharge {});
        auto own = _call.adopt<Request>(_host->resourceTypes().httpTypesRequest, std::move(request));
        if (!own)
            return finding("the store refused to adopt a request");
        _requests.push_back(RequestSlot { .own = std::move(*own), .model = std::move(model) });
        return {};
    }

    [[nodiscard]] Step getHeaders(Reader& input)
    {
        if (_requests.empty())
            return {};
        auto& request = _requests[input.next() % _requests.size()];
        auto* const object = _call.object<Request>(_host->resourceTypes().httpTypesRequest, request.own);
        if (object == nullptr)
            return finding("a live request has no object");
        auto child = object->getHeaders(_call);
        if (!child)
            return finding("get-headers failed in the host");
        return keep(std::move(*child), request.model, http::FieldsMutability::Immutable);
    }

    [[nodiscard]] Step dropRequest(Reader& input)
    {
        if (_requests.empty())
            return {};
        auto const index = input.next() % _requests.size();
        if (!_call.release(_host->resourceTypes().httpTypesRequest, _requests[index].own))
            return finding("the store refused to drop a request");
        _requests.erase(_requests.begin() + static_cast<std::ptrdiff_t>(index));
        return {};
    }

    [[nodiscard]] Step copyAll(Reader& input)
    {
        auto* const slot = pickFields(input.next());
        if (slot == nullptr)
            return {};
        return checkFields(*slot);
    }

    /// Holds @p slot's fields to its model and to the limits.
    [[nodiscard]] Step checkFields(FieldsSlot& slot)
    {
        auto* const fields = fieldsOf(slot);
        if (fields == nullptr)
            return finding("a live fields handle has no object");
        if (fields->mutability() != slot.mutability)
            return finding("a fields' mutability changed");
        auto const all = fields->copyAll(_call);
        if (!all)
            return finding("copy-all failed in the host");
        if (all->size() != slot.model.size())
            return finding("a fields holds {} entries, the model {}", all->size(), slot.model.size());
        for (auto const& [entry, model]: std::views::zip(*all, slot.model))
        {
            auto const& [name, value] = entry;
            if (name != model.name || textOf(value) != model.value)
                return finding("a fields holds '{}: {}', the model '{}: {}'",
                               shown(name),
                               shown(textOf(value)),
                               shown(model.name),
                               shown(model.value));
            if (!isValidName(name) || !isValidValue(textOf(value)))
                return finding("a fields holds an invalid line '{}: {}'", shown(name), shown(textOf(value)));
        }
        auto const limits = fuzzLimits();
        auto const& data = *fields->data();
        if (data.bytes != bytesOf(slot.model))
            return finding("a fields counts {} bytes, its lines take {}", data.bytes, bytesOf(slot.model));
        if (data.bytes > limits.maxHeadBytes || data.entries.size() > limits.maxFields)
            return finding(
                "a fields is past the limits: {} bytes, {} entries", data.bytes, data.entries.size());
        return {};
    }

    /// Holds every handle to its model.
    [[nodiscard]] Step checkAll()
    {
        for (auto& slot: _fields)
            if (auto const checked = checkFields(slot); !checked)
                return checked;
        for (auto const& request: _requests)
        {
            auto const* const object = dynamic_cast<http::HostRequest const*>(
                _call.object<Request>(_host->resourceTypes().httpTypesRequest, request.own));
            if (object == nullptr)
                return finding("a live request has no object");
            auto const& entries = object->headers()->entries;
            if (!std::ranges::equal(
                    entries, request.model, [](http::FieldEntry const& entry, ModelEntry const& model) {
                        return entry.name == model.name && textOf(entry.value) == model.value;
                    }))
                return finding("a request's headers differ from the model");
        }
        return {};
    }

    Host* _host;
    std::unique_ptr<api::ComponentStore> _store;
    api::ComponentInstance _instance;
    api::HostComponentContext _context;
    typed::HostCall _call;
    std::vector<FieldsSlot> _fields {};
    std::vector<RequestSlot> _requests {};
    std::size_t _step = 0;
};

/// wasi_http_fields: runs @p input's program against the model (the file's comment).
[[nodiscard]] std::expected<void, std::string> runFields(std::span<std::byte const> input)
{
    auto& shared = host();
    if (!shared.ready())
        return std::unexpected { std::string { "the wasi:http host could not be built" } };
    auto made = shared.newStore();
    if (!made)
        return std::unexpected { std::string { "a store of the guest could not be made" } };
    auto reader = Reader { input };
    auto program = Program { shared, std::move(made->first), std::move(made->second) };
    return program.run(reader);
}

} // namespace

isoline::fuzz::component::ComponentFuzzTarget const isoline::fuzz::component::thisTarget {
    .name = "isoline_wasi_http_fields_fuzzer",
    .run = &runFields,
};
