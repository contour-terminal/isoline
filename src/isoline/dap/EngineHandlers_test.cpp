// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/EngineHandlers.hpp>
#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/Sections.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using namespace isoline::dap;
using isoline::dap::detail::shownName;
using isoline::dap::detail::shownThreadName;

namespace
{
struct NameCase
{
    std::string_view name;
    std::string_view shown;
};

constexpr auto NameCases = std::to_array<NameCase>({
    { "", "" },
    { "main", "main" },
    { "a\nb\x1B[m\x7F", "a?b?[m?" },
    { "12345678", "12345678" },
    { "123456789", "12345678..." },
    // Never cut within a character.
    { "1234567\xC3\xA4", "1234567..." },
});

/// A program that is loaded and never runs.
class IdleProgram final: public IDebuggee
{
  public:
    explicit IdleProgram(isoline::api::Module const& module,
                         ModuleRole role = ModuleRole::Program,
                         isoline::dwarf::Sections const& sections = {}):
        _modules { ModuleEntry {
            .name = "a.wasm", .module = module, .role = role, .externalSections = sections } }
    {
    }
    explicit IdleProgram(std::vector<ModuleEntry> modules): _modules { std::move(modules) } {}

    [[nodiscard]] std::span<ModuleEntry const> modules() const noexcept override { return _modules; }
    [[nodiscard]] GuestEnd run(IGuestGate& /*gate*/) override { return {}; }
    void wake() noexcept override {}
    void end() noexcept override {}
    [[nodiscard]] std::vector<ThreadEntry> threads() const override { return {}; }
    [[nodiscard]] std::string trapText() const override { return {}; }

  private:
    std::vector<ModuleEntry> _modules;
};

/// An empty module, of an engine with debug code or without.
isoline::api::Module emptyModule(isoline::api::DebugCode debugCode)
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .engine = isoline::api::ExecutionEngine::Interpreter, .debugCode = debugCode } };
    // The magic number and the version.
    constexpr auto Empty = std::to_array<unsigned char>({ 0, 'a', 's', 'm', 1, 0, 0, 0 });
    auto const module = engine.load(std::as_bytes(std::span { Empty }));
    REQUIRE(module.has_value());
    return *module;
}

/// There is no guest.
class NoGuest final:
    public detail::IGuestAccess,
    public detail::IRequestWatch,
    public isoline::debug::IDebugHandler
{
  public:
    [[nodiscard]] isoline::debug::Resume onStop(isoline::debug::PausedGuest& /*guest*/) override
    {
        return {};
    }
    [[nodiscard]] isoline::debug::PausedGuest* pausedGuest() override { return nullptr; }
    [[nodiscard]] bool isCancelled(int64_t /*seq*/) override { return false; }
    [[nodiscard]] bool isClientGone() override { return false; }
};

/// What the console says of @p program once it is loaded; nothing where it says nothing.
std::string toldOf(IdleProgram& program)
{
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto told = std::string {};
    for (auto const& each: handlers.introduction())
        if (auto const event = isoline::json::Value { each }; event["event"].asString() == "output")
            told += event["body"]["output"].asString().value_or("");
    return told;
}
} // namespace

TEST_CASE("dap.EngineHandlers: a function's name is shown without what a terminal obeys, and not endlessly",
          "[dap]")
{
    for (auto const& row: NameCases)
        CHECK(shownName(row.name, 8) == row.shown);
}

TEST_CASE("dap.EngineHandlers: a thread's name that is cut is told apart by the thread's number", "[dap]")
{
    CHECK(shownThreadName({ .id = 1, .name = "main" }, 8) == "main");
    CHECK(shownThreadName({ .id = 3, .name = "an-export, thread 3" }, 9) == "an-export..., thread 3");
    CHECK(shownThreadName({ .id = 4, .name = "an-export, thread 4" }, 9) == "an-export..., thread 4");
}

TEST_CASE("dap.EngineHandlers: the thread that is told to have stopped is one of those listed", "[dap]")
{
    auto threads = std::vector<ThreadEntry> { { .id = 3, .state = ThreadState::Waits },
                                              { .id = 4, .state = ThreadState::Runs },
                                              { .id = 5, .state = ThreadState::Ready } };
    CHECK(detail::stoppedThreadOf(threads) == 4);
    threads[1].state = ThreadState::Suspended;
    CHECK(detail::stoppedThreadOf(threads) == 3);
}

TEST_CASE("dap.EngineHandlers: a module without debug code is named, since nothing in it stops", "[dap]")
{
    auto program = IdleProgram { emptyModule(isoline::api::DebugCode::Omitted) };
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto const events = handlers.introduction();
    // Without a thread there is still one to show.
    REQUIRE(handlers.threads().size() == 1);
    CHECK(handlers.threads().front().state == ThreadState::Ready);
    REQUIRE(events.size() == 2);
    CHECK(isoline::json::write(events.front())
          == R"({"type":"event","event":"output","body":{"category":"console",)"
             R"("output":"a.wasm: made without debug code, so nothing in it stops\n"}})");
}

TEST_CASE("dap.EngineHandlers: a person is told what source is missing, but not of a component's glue",
          "[dap]")
{
    auto const module = emptyModule(isoline::api::DebugCode::Emitted);
    auto plain = IdleProgram { module };
    CHECK(toldOf(plain)
          == "a.wasm: the module has no debug information, so its code is shown without its source\n");
    auto glue = IdleProgram { module, ModuleRole::Glue };
    CHECK(toldOf(glue).empty());

    // What the launch names in the module's place is read, and is no debug information here.
    auto sections = isoline::dwarf::Sections {};
    constexpr auto Bytes = std::to_array<unsigned char>({ 1, 2, 3 });
    sections[isoline::dwarf::SectionId::Info] = std::as_bytes(std::span { Bytes });
    auto external = IdleProgram { module, ModuleRole::Program, sections };
    CHECK(!toldOf(external).empty());
    CHECK(!toldOf(external).contains("has no debug information"));
}

TEST_CASE("dap.EngineHandlers: code that was made without debug code has no listing", "[dap]")
{
    auto program = IdleProgram { emptyModule(isoline::api::DebugCode::Omitted) };
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto const answer =
        handlers.answer(Command::Disassemble,
                        { .arguments = isoline::json::Object { { "memoryReference", "0x100000008" },
                                                               { "instructionCount", 1 } } });
    REQUIRE(!answer.body.has_value());
    CHECK(answer.body.error().detail
          == "the module was made without debug code, so its instructions are not known");
}

TEST_CASE("dap.EngineHandlers: a module that is listed twice is known by the first", "[dap]")
{
    auto const module = emptyModule(isoline::api::DebugCode::Emitted);
    auto program = IdleProgram { std::vector<ModuleEntry> { { .name = "one", .module = module },
                                                            { .name = "two", .module = module } } };
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto const modules = handlers.answer(Command::Modules, {});
    REQUIRE(modules.body.has_value());
    CHECK(
        isoline::json::write(*modules.body)
        == R"({"modules":[{"id":1,"name":"one","symbolStatus":"the module has no debug information"},)"
           R"({"id":2,"name":"two","symbolStatus":"the module has no debug information"}],"totalModules":2})");

    // Without a function a listing has rows all the same.
    auto const listed =
        handlers.answer(Command::Disassemble,
                        { .arguments = isoline::json::Object { { "memoryReference", "0x100000008" },
                                                               { "instructionOffset", -1 },
                                                               { "instructionCount", 2 } } });
    REQUIRE(listed.body.has_value());
    CHECK(
        isoline::json::write(*listed.body)
        == R"({"instructions":[{"address":"0x100000007","instruction":"no code","presentationHint":"invalid"},)"
           R"({"address":"0x100000008","instruction":"no code","presentationHint":"invalid"}]})");
}

TEST_CASE("dap.EngineHandlers: the frames of a thread that did not stop are not known", "[dap]")
{
    auto program = IdleProgram { emptyModule(isoline::api::DebugCode::Emitted) };
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto const answer =
        handlers.answer(Command::StackTrace, { .arguments = isoline::json::Object { { "threadId", 7 } } });
    REQUIRE(!answer.body.has_value());
    CHECK(answer.body.error().detail == "there is no thread 7");
}

TEST_CASE("dap.EngineHandlers: a command that is the session's own is not answered here", "[dap]")
{
    auto program = IdleProgram { emptyModule(isoline::api::DebugCode::Emitted) };
    auto guest = NoGuest {};
    auto debugger = isoline::debug::Debugger { guest };
    auto handlers = detail::EngineHandlers { program, debugger, guest, guest, Limits {}, {}, {} };
    auto const answer = handlers.answer(Command::Initialize, { .command = "initialize" });
    REQUIRE(!answer.body.has_value());
    CHECK(answer.body.error().code == RequestErrorCode::Unsupported);
    CHECK(answer.body.error().detail == "initialize");
}
