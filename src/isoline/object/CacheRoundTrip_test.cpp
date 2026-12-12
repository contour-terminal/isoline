// SPDX-License-Identifier: Apache-2.0
//
// Compiled exception handling through the object format (P5b D19): code that throws and catches, encoded into
// a payload, decoded from its bytes, held to the structure checks a load makes, sealed and run, ends as the
// reference interpreter does. Until exception handling flips to Compiled (P5b Task 17's gate), no engine
// offers it, so no identity names it and no object envelope carries its code (StagedFeatures.*): the round
// trip goes through the payload, the part of an object the compiler writes and a load reads, as
// Engine::loadPrecompiled() decodes and checks it.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

/// The code indices of ExceptionModule's exports.
enum class Export : uint8_t
{
    Run = 2,     ///< run(x): x + 1, thrown twice and caught twice.
    Rethrow = 3, ///< rethrow(x): x, caught by catch_all_ref and thrown again with throw_ref.
};

} // namespace

TEST_CASE("CacheRoundTrip.exceptionModuleRunsFromArtifact")
{
    using isoline::execution::testing::CompiledInstance;
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto const wat = isoline::object::testing::ExceptionModule;
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const moduleHash = isoline::cache::hashModule(*bytes);
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto const config = isoline::object::testing::withExceptionHandling(
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}));

    // Compiled, then written: the code does not outlive its payload.
    auto const payload = [&] {
        auto const code = isoline::object::testing::compiled(*module, config);
        REQUIRE_FALSE(code.exceptionSites.empty());
        REQUIRE_FALSE(code.handlers.empty());
        REQUIRE_FALSE(code.landingPads.empty());
        REQUIRE_FALSE(code.stackMapSlots.empty());
        return isoline::object::encodePayload(code, moduleHash);
    }();

    // Loaded from the payload's bytes alone, as a load does: decoded, its module matched, its structure
    // checked, then sealed.
    auto decoded = isoline::object::decodePayload(payload, config, isoline::object::PayloadLimits {});
    REQUIRE(decoded.has_value());
    CHECK(decoded->moduleHash == moduleHash);
    auto const checked = isoline::object::checkStructure(decoded->code, *module, config.target);
    if (!checked)
        FAIL("refused with " << isoline::object::toString(checked.error()));
    auto sealed = isoline::execution::CompiledModuleCode::create(
        std::make_shared<isoline::compiler::CompiledCode const>(std::move(decoded->code)),
        isoline::execution::testing::systemCodeMemory(),
        nullptr,
        isoline::execution::memorySharingOf(module->module()));
    REQUIRE(sealed.has_value());
    auto const instance = CompiledInstance::fromCode(module, std::move(*sealed));

    auto const calls = std::to_array<std::pair<Export, int32_t>>({
        { Export::Run, 5 },
        { Export::Run, -1 },
        { Export::Rethrow, 7 },
    });
    for (auto const& [function, argument]: calls)
    {
        auto const codeIndex = std::to_underlying(function);
        INFO("function " << codeIndex << ", argument " << argument);
        auto const arguments = std::vector<isoline::runtime::Value> { isoline::runtime::I32 {
            static_cast<uint32_t>(argument) } };
        auto const fromArtifact = instance->call(codeIndex, arguments);
        auto const reference = isoline::execution::testing::runReference(module, codeIndex, arguments);
        REQUIRE(fromArtifact.has_value());
        CHECK(fromArtifact == reference.outcome);
    }
    auto const five = std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 5 } };
    CHECK(instance->call(std::to_underlying(Export::Run), five)
          == std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 6 } });
}
