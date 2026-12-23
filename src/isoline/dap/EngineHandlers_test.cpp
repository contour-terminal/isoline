// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/EngineHandlers.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>

using namespace isoline::dap;
using isoline::dap::detail::shownName;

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
    explicit IdleProgram(isoline::api::Module const& module):
        _modules { ModuleEntry { .name = "a.wasm", .module = module } }
    {
    }

    [[nodiscard]] std::span<ModuleEntry const> modules() const noexcept override { return _modules; }
    [[nodiscard]] GuestEnd run(IGuestGate& /*gate*/) override { return {}; }
    void wake() noexcept override {}
    void end() noexcept override {}
    [[nodiscard]] std::vector<ThreadEntry> threads() const override { return {}; }
    [[nodiscard]] std::string trapText() const override { return {}; }

  private:
    std::vector<ModuleEntry> _modules;
};

/// Gives the handlers a program without a guest.
class IdleAccess final: public detail::IGuestAccess
{
  public:
    explicit IdleAccess(IDebuggee& program) noexcept: _program { &program } {}
    [[nodiscard]] IDebuggee* debuggee() noexcept override { return _program; }
    [[nodiscard]] isoline::debug::PausedGuest* pausedGuest() override { return nullptr; }

  private:
    IDebuggee* _program;
};
} // namespace

TEST_CASE("dap.EngineHandlers: a function's name is shown without what a terminal obeys, and not endlessly",
          "[dap]")
{
    for (auto const& row: NameCases)
        CHECK(shownName(row.name, 8) == row.shown);
}

TEST_CASE("dap.EngineHandlers: a module without debug code is named, since nothing in it stops", "[dap]")
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    // An empty module: the magic number and the version.
    constexpr auto Empty = std::to_array<unsigned char>({ 0, 'a', 's', 'm', 1, 0, 0, 0 });
    auto const module = engine.load(std::as_bytes(std::span { Empty }));
    REQUIRE(module.has_value());
    auto program = IdleProgram { *module };
    auto access = IdleAccess { program };
    auto handlers = detail::EngineHandlers { access, Limits {} };
    auto const events = handlers.programLoaded({});
    // Without a thread there is still one to show.
    REQUIRE(handlers.threads().size() == 1);
    CHECK(handlers.threads().front().state == ThreadState::Ready);
    REQUIRE(events.size() == 2);
    CHECK(isoline::json::write(events.front())
          == R"({"type":"event","event":"output","body":{"category":"console",)"
             R"("output":"a.wasm: made without debug code, so nothing in it stops\n"}})");
}

TEST_CASE("dap.EngineHandlers: a step that the person has continued from stops nothing", "[dap]")
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    constexpr auto Empty = std::to_array<unsigned char>({ 0, 'a', 's', 'm', 1, 0, 0, 0 });
    auto const module = engine.load(std::as_bytes(std::span { Empty }));
    REQUIRE(module.has_value());
    auto program = IdleProgram { *module };
    auto access = IdleAccess { program };
    auto handlers = detail::EngineHandlers { access, Limits {} };
    // A guest that waited for the host in the middle of a step was continued, and the engine keeps the step.
    handlers.continued();
    auto const verdict = handlers.decide(isoline::debug::StopReason::Step);
    auto const* const resume = std::get_if<isoline::debug::Resume>(&verdict);
    REQUIRE(resume != nullptr);
    CHECK(resume->kind == isoline::debug::ResumeKind::Continue);
}
