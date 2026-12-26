// SPDX-License-Identifier: Apache-2.0
//
// The instruction level: listings of code, bytes of memory, and what a client is told of modules and files.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Disassembly.hpp>
#include <isoline/dap/detail/Memories.hpp>
#include <isoline/dap/testing/BreakpointsRequest.hpp>
#include <isoline/dap/testing/Editor.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>

using namespace isoline::dap;
using isoline::dap::testing::atFunctions;
using isoline::dap::testing::Editor;
using isoline::dap::testing::isSuccess;
using isoline::dap::testing::stopAt;
using isoline::dap::testing::textAt;
using isoline::dap::testing::threadOne;
namespace json = isoline::json;

namespace
{

using Texts = std::vector<std::string>;

/// Runs @p program up to its first instruction.
void stopAtEntry(Editor& editor, std::string_view program)
{
    editor.run(program, { { "stopOnEntry", true } });
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "entry");
}

/// The instruction at which the guest stands.
[[nodiscard]] std::string addressIn(Editor& editor)
{
    auto const answer = editor.ask("stackTrace", threadOne());
    auto const* const frames = answer["body"]["stackFrames"].asArray();
    REQUIRE(frames != nullptr);
    return textAt(frames->front(), { "instructionPointerReference" });
}

/// The arguments of `disassemble`.
[[nodiscard]] json::Object listing(std::string_view reference, int64_t skipped, int64_t count)
{
    return { { "memoryReference", reference },
             { "instructionOffset", skipped },
             { "instructionCount", count } };
}

/// The rows of a listing, one text each.
[[nodiscard]] Texts listed(Editor& editor, json::Object arguments)
{
    auto const answer = editor.ask("disassemble", std::move(arguments));
    INFO(json::write(answer));
    CHECK(isSuccess(answer));
    auto const* const rows = answer["body"]["instructions"].asArray();
    REQUIRE(rows != nullptr);
    auto texts = Texts {};
    for (auto const& row: *rows)
        texts.push_back(json::write(row));
    return texts;
}

/// The row of a listing where there is no instruction.
[[nodiscard]] std::string noCode(std::string_view address)
{
    return std::format(R"({{"address":"{}","instruction":"no code","presentationHint":"invalid"}})", address);
}

/// The row of an instruction.
/// @param symbol Its function, where that is told; else empty.
/// @param line Its line of inlined.cpp, where that is told; else 0.
[[nodiscard]] std::string rowText(std::string_view address,
                                  std::string_view instruction,
                                  std::string_view symbol = "",
                                  int line = 0)
{
    auto row = json::Object { { "address", address }, { "instruction", instruction } };
    if (!symbol.empty())
        row.set("symbol", symbol);
    if (line != 0)
    {
        row.set("location", json::Object { { "name", "inlined.cpp" }, { "path", "/guest/inlined.cpp" } });
        row.set("line", line);
    }
    return json::write(row);
}

/// Asks with arguments, and gives the body of the answer, or what a person is told of why there is none.
[[nodiscard]] std::string outcome(Editor& editor, std::string_view command, json::Object arguments)
{
    auto const answer = editor.ask(command, std::move(arguments));
    return isSuccess(answer) ? json::write(answer["body"]) : textAt(answer, { "message" });
}

/// The first memory's byte 0, and one of another.
constexpr auto Memory = std::string_view { "0x10000000000000" };

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Addresses.

TEST_CASE("dap.Address: a byte of a memory has a number between those of code and 2^53", "[dap]")
{
    CHECK(referenceTo(DataAddress { .memory = 0, .address = 0 }) == Memory);
    CHECK(referenceTo(DataAddress { .memory = 255, .address = DataAddress::MostAddresses - 1 })
          == "0x1fffffffffffff");
    CHECK(referenceTo(DataAddress { .memory = 256, .address = 0 }) == std::nullopt);
    CHECK(referenceTo(DataAddress { .memory = 0, .address = DataAddress::MostAddresses }) == std::nullopt);
    for (auto const& address: { DataAddress { .memory = 0, .address = 0 },
                                DataAddress { .memory = 3, .address = 0x1234'5678'9ABC },
                                DataAddress { .memory = 255, .address = DataAddress::MostAddresses - 1 } })
        if (auto const reference = referenceTo(address); reference.has_value())
        {
            CHECK(dataAddressOf(*reference) == address);
            CHECK(!codeAddressOf(*reference).has_value());
        }
    // Code, what is beyond 2^53, and no numbers.
    for (auto const text:
         { "0x100000012", "0x20000000000000", "0x30000000000000", "0xffffffffffffffff", "0x", "x", "" })
    {
        INFO(text);
        CHECK(!dataAddressOf(text).has_value());
    }
}

TEST_CASE("dap.Address: an offset stays within its module", "[dap]")
{
    CHECK(codeAddressOf("0x100000012", 2) == CodeAddress { .module = 1, .offset = 0x14 });
    CHECK(codeAddressOf("0x100000012", -0x12) == CodeAddress { .module = 1, .offset = 0 });
    CHECK(!codeAddressOf("0x100000012", -0x13).has_value());
    CHECK(!codeAddressOf("0x1ffffffff", 1).has_value());
    CHECK(!codeAddressOf("0x100000012", std::numeric_limits<int64_t>::min()).has_value());
    CHECK(!codeAddressOf("0x100000012", std::numeric_limits<int64_t>::max()).has_value());
}

// ---------------------------------------------------------------------------------------------------------------
// Listings.

TEST_CASE("dap.Disassembly: every instruction of a program is listed once, wherever a listing begins",
          "[dap]")
{
    auto const guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto const listing = detail::Disassembly { 1, map, 1'000 };
    auto const& functions = map.module().code;
    auto offsets = std::vector<uint32_t> {};
    for (auto const& each: functions)
        offsets.insert(offsets.end(), each.instructionOffsets.begin(), each.instructionOffsets.end());
    auto const all = listing.list(offsets.front(), 0, offsets.size());
    REQUIRE(all.size() == offsets.size());
    CHECK(std::ranges::equal(all, offsets, {}, [](auto const& row) { return row.location.value().offset; }));
    CHECK(std::ranges::none_of(all, &std::string::empty, &detail::ListedInstruction::text));

    // From every byte of the code: the instruction there is the row that was asked for.
    auto wrong = std::size_t { 0 };
    auto place = std::size_t { 0 };
    for (auto const offset: std::views::iota(offsets.front(), offsets.back() + 1))
    {
        // Within an instruction it is that one; between two functions, the next.
        while (place + 1 < offsets.size() && offsets[place + 1] <= offset)
            ++place;
        auto const isLast = std::ranges::any_of(
            functions, [&](auto const& each) { return each.instructionOffsets.back() == offsets[place]; });
        auto const expected = isLast && offset > offsets[place] ? place + 1 : place;
        // One row alone: a listing of any other place is a sum.
        if (offset % 97 == 0 || offset == offsets[place])
            wrong += listing.list(offset, 0, 1).front().location->offset == offsets[expected] ? 0 : 1;
    }
    CHECK(wrong == 0);
}

TEST_CASE("dap.Disassembly: beyond the code are rows without an instruction, whose addresses rise by one",
          "[dap]")
{
    auto const guest = isoline::symbols::testing::LiveGuest { "stack-o0-v5" };
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto const listing = detail::Disassembly { 1, map, 1'000 };
    auto const first = map.module().code.front().instructionOffsets.front();
    auto const last = map.module().code.back().instructionOffsets.back();
    constexpr auto Base = uint64_t { 1 } << 32U;

    auto const before = listing.list(first, -3, 5);
    CHECK(before[0].address == Base + first - 3);
    CHECK(before[2].address == Base + first - 1);
    CHECK(!before[2].location.has_value());
    CHECK(before[3].address == Base + first);
    CHECK(before[4].location.has_value());

    auto const behind = listing.list(last, 0, 3);
    CHECK(behind[0].location.has_value());
    CHECK(behind[1].address == Base + last + 1);
    CHECK(behind[2].address == Base + last + 2);
    CHECK(behind[2].text.empty());

    // A client goes on from the address of such a row.
    CHECK(listing.list(first - 2, 0, 4)[2].address == Base + first);
    CHECK(listing.list(last + 3, -3, 1).front().address == Base + last);

    // Whatever the client says, no row has an address of another module, and each address leads back to one.
    auto const second = detail::Disassembly { 2, map, 1'000 };
    for (auto const skipped:
         { std::numeric_limits<int64_t>::min(), -int64_t { first } - 2, std::numeric_limits<int64_t>::max() })
    {
        auto const rows = second.list(first, skipped, 4);
        for (auto const& row: rows)
        {
            CHECK(row.address >> 32U == 2);
            CHECK(!row.location.has_value());
            CHECK(second.list(static_cast<uint32_t>(row.address), 0, 1).front().address == row.address);
        }
    }
    CHECK(second.list(first, -int64_t { first } - 2, 4)[3].address == (2 * Base) + 1);
}

TEST_CASE("dap.Disassembly: an instruction whose text is too long says so", "[dap]")
{
    auto const guest = isoline::symbols::testing::LiveGuest { "stack-o0-v5" };
    auto const map = isoline::debug::CodeMap::of(guest.module()).value();
    auto const rows =
        detail::Disassembly { 1, map, 4 }.list(map.module().code.front().instructionOffsets.front(), 0, 20);
    CHECK(std::ranges::contains(
        rows, std::string_view { "(an instruction too long to show)" }, &detail::ListedInstruction::text));
}

TEST_CASE("dap.Session: a listing goes over functions and beyond the code, word for word", "[dap]")
{
    auto editor = Editor {};
    stopAtEntry(editor, "remembers.wat");
    auto const here = addressIn(editor);
    CHECK(listed(editor, listing(here, -4, 9))
          == Texts { noCode("0x10000003c"),
                     rowText("0x10000003d", "i32.const 16", "first"),
                     rowText("0x10000003f", "i32.load8_u"),
                     rowText("0x100000042", "end"),
                     rowText("0x100000045", "nop", "run"),
                     rowText("0x100000046", "call 1"),
                     rowText("0x100000048", "end"),
                     noCode("0x100000049"),
                     noCode("0x10000004a") });
    // None is none.
    CHECK(listed(editor, listing(here, 0, 0)).empty());
}

TEST_CASE("dap.Session: a listing has the source's lines, and its rows take breakpoints", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "inlined-o2-v5.wasm", atFunctions({ "outer" }));
    auto const rows = listed(editor, listing(addressIn(editor), 0, 8));
    CHECK(rows
          == Texts { rowText("0x1000000a0", "i32.const 0", "outer(int)", 30),
                     rowText("0x1000000a2", "local.get 0", "", 29),
                     rowText("0x1000000a4", "i32.const 3"),
                     rowText("0x1000000a6", "i32.mul"),
                     rowText("0x1000000a7", "local.tee 1"),
                     rowText("0x1000000a9", "i32.const 300"),
                     rowText("0x1000000ac", "i32.add"),
                     rowText("0x1000000ad", "i32.store offset=65544", "", 30) });

    // The fourth instruction, as a client's view of the listing sends it back.
    auto const answer = editor.ask("disassemble", listing(addressIn(editor), 3, 1));
    auto const* const fourth = answer["body"]["instructions"].asArray();
    REQUIRE(fourth != nullptr);
    auto const address = textAt(fourth->front(), { "address" });
    CHECK(isSuccess(editor.ask(
        "setInstructionBreakpoints",
        json::Object {
            { "breakpoints", json::Array { json::Object { { "instructionReference", address } } } } })));
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(textAt(editor.event("stopped"), { "reason" }) == "instruction breakpoint");
    CHECK(addressIn(editor) == address);
}

TEST_CASE("dap.Session: a listing that cannot be is refused", "[dap]")
{
    auto editor = Editor { { .limits = { .instructionsOfAnswer = 10 } } };
    stopAtEntry(editor, "remembers.wat");
    auto const here = addressIn(editor);
    CHECK(outcome(editor, "disassemble", listing(Memory, 0, 1))
          == std::format("`{}` is no address of the program's code", Memory));
    CHECK(outcome(editor, "disassemble", listing("0x200000000", 0, 1))
          == "`0x200000000` is no address of the program's code");
    for (auto const count: { -1, 11 })
        CHECK(outcome(editor, "disassemble", listing(here, 0, count))
              == "the `instructionCount` is to be from 0 to 10");
}

// ---------------------------------------------------------------------------------------------------------------
// Memory.

TEST_CASE("dap.Memories: there is an end of them, and one that is not there is told", "[dap]")
{
    auto guest = isoline::symbols::testing::LiveGuest { "shapes-o0-v4" };
    guest.breakAt(guest.symbols().placesOfFunction("sumOf").value());
    auto said = Texts {};
    guest.onStopped = [&](isoline::debug::PausedGuest& paused) {
        auto const instance = paused.frames().front().instance;
        auto memories = detail::Memories { 100 };
        for (auto const index: std::views::iota(1U, 1 + DataAddress::MostMemories))
            if (!memories.referenceTo(instance, index, 0).has_value())
                said.emplace_back("too few");
        said.emplace_back(memories.referenceTo(instance, 0, 0).value_or("no reference"));
        auto const written =
            memories.write(paused, json::Object { { "memoryReference", Memory }, { "data", "AAAA" } });
        said.push_back(written.has_value() ? "written" : written.error().detail);
        return isoline::debug::Resume {};
    };
    CHECK(guest.call("run").has_value());
    REQUIRE(said.size() >= 2);
    CHECK(said[0] == "no reference");
    CHECK(said[1] == "the memory is gone");
}

TEST_CASE("dap.Session: bytes of a memory are read, and those that are not there are counted", "[dap]")
{
    for (auto const program: { "remembers.wat", "remembers64.wat" })
    {
        INFO(program);
        auto editor = Editor { { .limits = { .memoryBytesOfAnswer = 65'536 } } };
        stopAtEntry(editor, program);
        struct Row
        {
            std::string_view reference;
            json::Value offset;
            int64_t count;
            std::string_view outcome;
        };
        for (auto const& row: std::vector<Row> {
                 { Memory, 16, 5, R"({"address":"0x10000000000010","data":"aGVsbG8="})" },
                 { "0x10000000000018", -8, 2, R"({"address":"0x10000000000010","data":"aGU="})" },
                 { Memory, {}, 0, R"({"address":"0x10000000000000"})" },
                 // The memory's 65,536 bytes end within, and before.
                 { Memory, 65'534, 4, R"({"address":"0x1000000000fffe","data":"AAA=","unreadableBytes":2})" },
                 { Memory, 65'536, 4, R"({"address":"0x10000000010000","unreadableBytes":4})" },
                 { Memory, int64_t { 1 } << 40, 4, R"({"address":"0x10010000000000","unreadableBytes":4})" },
                 { Memory, -1, 4, "there is no address -1 bytes from `0x10000000000000`" },
                 { Memory,
                   std::numeric_limits<int64_t>::max(),
                   4,
                   "there is no address 9223372036854775807 bytes from `0x10000000000000`" },
                 { Memory, 0, 65'537, "the `count` is to be from 0 to 65536" },
                 { Memory, 0, -1, "the `count` is to be from 0 to 65536" },
                 { "0x10100000000000", 0, 1, "`0x10100000000000` is no address of the program's memory" },
                 { "0x100000012", 0, 1, "`0x100000012` is no address of the program's memory" } })
        {
            auto arguments = json::Object { { "memoryReference", row.reference }, { "count", row.count } };
            if (!row.offset.isNull())
                arguments.set("offset", row.offset);
            auto const answer = outcome(editor, "readMemory", std::move(arguments));
            CHECK(answer == row.outcome);
        }
    }
}

TEST_CASE("dap.Session: bytes are written whole, or in part where the client allows it", "[dap]")
{
    for (auto const program: { "remembers.wat", "remembers64.wat" })
    {
        INFO(program);
        auto editor = Editor {};
        static_cast<void>(editor.ask(
            "initialize", json::Object { { "adapterID", "isoline" }, { "supportsInvalidatedEvent", true } }));
        static_cast<void>(
            editor.send("launch", json::Object { { "program", program }, { "stopOnEntry", true } }));
        static_cast<void>(editor.event("initialized"));
        CHECK(isSuccess(editor.ask("configurationDone")));
        static_cast<void>(editor.event("stopped"));
        auto const write = [&](int64_t offset, std::string_view data, bool isPartAllowed) {
            return outcome(editor,
                           "writeMemory",
                           json::Object { { "memoryReference", Memory },
                                          { "offset", offset },
                                          { "data", data },
                                          { "allowPartial", isPartAllowed } });
        };
        auto const read = [&](int64_t offset, int64_t count) {
            return outcome(
                editor,
                "readMemory",
                json::Object { { "memoryReference", Memory }, { "offset", offset }, { "count", count } });
        };
        // "jell", over the end, by a client that allows a part and by one that does not.
        CHECK(write(65'533, "amVsbA==", false)
              == "the memory has 3 of these 4 bytes, and nothing was written");
        CHECK(write(65'536, "amVsbA==", true)
              == "the memory has 0 of these 4 bytes, and nothing was written");
        CHECK(write(16, "no base64", false) == "the `data` is no text in base64");
        CHECK(write(16, "amV", false) != "null");
        CHECK(write(16, "", false) == "null");
        CHECK(!editor.hasEvent("invalidated"));
        CHECK(read(65'533, 3) == R"({"address":"0x1000000000fffd","data":"AAAA"})");

        CHECK(write(65'533, "amVsbA==", true) == R"({"offset":0,"bytesWritten":3})");
        CHECK(json::write(editor.event("invalidated")) == R"({"areas":["variables"]})");
        CHECK(read(65'533, 3) == R"({"address":"0x1000000000fffd","data":"amVs"})");

        // What the program reads is what was written: "j" is its exit code. Without padding, too.
        CHECK(write(16, "ag", false) == "null");
        CHECK(json::write(editor.event("invalidated")) == R"({"areas":["variables"]})");
        CHECK(isSuccess(editor.ask("continue", threadOne())));
        auto const exited = editor.event("exited");
        CHECK(exited["exitCode"].asInteger() == 'j');
    }
}

TEST_CASE("dap.Session: a client that knows no invalidated event is sent none", "[dap]")
{
    auto editor = Editor {};
    stopAtEntry(editor, "remembers.wat");
    CHECK(outcome(editor, "writeMemory", { { "memoryReference", Memory }, { "data", "ag==" } }) == "null");
    CHECK(isSuccess(editor.ask("threads")));
    CHECK(!editor.hasEvent("invalidated"));
}

TEST_CASE("dap.Session: a memory that grew is read up to its new end", "[dap]")
{
    auto editor = Editor {};
    stopAtEntry(editor, "grows.wat");
    auto const arguments =
        json::Object { { "memoryReference", Memory }, { "offset", 65'536 }, { "count", 2 } };
    CHECK(outcome(editor, "readMemory", arguments)
          == R"({"address":"0x10000000010000","unreadableBytes":2})");
    // Over the constant and the growth.
    for ([[maybe_unused]] auto const step: std::views::iota(0, 2))
    {
        CHECK(isSuccess(editor.ask("next", threadOne())));
        static_cast<void>(editor.event("stopped"));
    }
    CHECK(outcome(editor, "readMemory", arguments) == R"({"address":"0x10000000010000","data":"AAA="})");
}

TEST_CASE("dap.Session: a shared memory is read and written", "[dap]")
{
    auto editor = Editor {};
    stopAtEntry(editor, "waits.wat");
    CHECK(outcome(editor,
                  "writeMemory",
                  { { "memoryReference", Memory }, { "offset", 8 }, { "data", "aGVsbG8=" } })
          == "null");
    CHECK(outcome(editor, "readMemory", { { "memoryReference", Memory }, { "offset", 7 }, { "count", 6 } })
          == R"({"address":"0x10000000000007","data":"AGhlbGxv"})");
}

TEST_CASE("dap.Session: each instance has a memory of its own, and each module a listing", "[dap]")
{
    auto editor = Editor {};
    stopAt(editor, "loops-o2-v5+loops-o0-v4.wasm", atFunctions({ "run" }));
    constexpr auto Second = std::string_view { "0x10100000000000" };
    auto const read = [&](std::string_view memory) {
        return outcome(editor, "readMemory", { { "memoryReference", memory }, { "count", 2 } });
    };
    // The second is not known before its code was stopped in.
    CHECK(read(Second).ends_with("is no address of the program's memory"));
    CHECK(outcome(editor, "writeMemory", { { "memoryReference", Memory }, { "data", "aGU=" } }) == "null");
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    static_cast<void>(editor.event("stopped"));
    auto const here = addressIn(editor);
    CHECK(here.starts_with("0x2"));
    CHECK(read(Memory) == R"({"address":"0x10000000000000","data":"aGU="})");
    CHECK(read(Second) == R"({"address":"0x10100000000000","data":"AAA="})");
    auto const rows = listed(editor, listing(here, 0, 1));
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().starts_with(std::format(R"({{"address":"{}",)", here)));
    CHECK(rows.front().contains(R"("symbol":"run")"));
}

TEST_CASE("dap.Session: while the program runs its code is listed, but its memory is left alone", "[dap]")
{
    auto editor = Editor {};
    stopAtEntry(editor, "works.wat");
    auto const here = addressIn(editor);
    CHECK(isSuccess(editor.ask("continue", threadOne())));
    CHECK(listed(editor, listing(here, 0, 2)).size() == 2);
    CHECK(outcome(editor, "modules", {}).contains(R"("totalModules":1)"));
    CHECK(outcome(editor, "loadedSources", {}) == R"({"sources":[]})");
    CHECK(outcome(editor, "readMemory", { { "memoryReference", Memory }, { "count", 1 } }) == "notStopped");
    CHECK(outcome(editor, "writeMemory", { { "memoryReference", Memory }, { "data", "ag==" } })
          == "notStopped");
    CHECK(!editor.hasEvent("stopped"));
}

// ---------------------------------------------------------------------------------------------------------------
// Modules and files.

TEST_CASE("dap.Session: the modules, with what is known of their source", "[dap]")
{
    auto editor = Editor {};
    editor.launch("shapes-o0-v4.wasm");
    CHECK(json::write(editor.event("module"))
          == R"({"reason":"new","module":{"id":1,"name":"shapes-o0-v4.wasm","symbolStatus":"DWARF 4"}})");
    CHECK(
        outcome(editor, "modules", {})
        == R"({"modules":[{"id":1,"name":"shapes-o0-v4.wasm","symbolStatus":"DWARF 4"}],"totalModules":1})");

    auto component = Editor {};
    component.launch("command");
    // Nothing is missing: the glue is made without a source.
    CHECK(!component.hasEvent("output"));
    CHECK(outcome(component, "modules", {})
          == R"({"modules":[{"id":1,"name":"module 1","symbolStatus":"DWARF 4"},)"
             R"({"id":2,"name":"module 2","symbolStatus":"component glue"},)"
             R"({"id":3,"name":"module 3","symbolStatus":"component glue"}],"totalModules":3})");
    CHECK(outcome(component, "modules", { { "startModule", 1 }, { "moduleCount", 1 } })
          == R"({"modules":[{"id":2,"name":"module 2","symbolStatus":"component glue"}],"totalModules":3})");
    CHECK(outcome(component, "modules", { { "startModule", 9 } }) == R"({"modules":[],"totalModules":3})");
}

TEST_CASE("dap.Session: the files of all modules, each once, and no more than the limit", "[dap]")
{
    auto editor = Editor {};
    editor.launch("linked-o0-v5.wasm");
    CHECK(
        outcome(editor, "loadedSources", {})
        == R"({"sources":[{"name":"linked-other.cpp","path":"/guest/linked-other.cpp"},)"
           R"({"name":"linked.cpp","path":"/guest/linked.cpp"},{"name":"linked.hpp","path":"/guest/linked.hpp"}]})");

    auto few = Editor { { .limits = { .sourcesOfAnswer = 1 } } };
    few.launch("linked-o0-v5.wasm");
    CHECK(outcome(few, "loadedSources", {})
          == R"({"sources":[{"name":"linked-other.cpp","path":"/guest/linked-other.cpp"}]})");
    few.awaitOutput("console", "source files, of which the first 1 are listed");

    auto none = Editor {};
    none.launch("returns.wat");
    CHECK(outcome(none, "loadedSources", {}) == R"({"sources":[]})");
}
