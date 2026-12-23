// SPDX-License-Identifier: Apache-2.0
//
// Compiled exception handling and vector code through the object format (P5b D19): code that throws and
// catches, and code that reads a pool of vector constants, encoded into a payload, decoded from its bytes,
// held to the structure checks a load makes, sealed and run, ends as the reference interpreter does. The
// round trip goes through the payload, the part of an object the compiler writes and a load reads, as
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
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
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

TEST_CASE("CacheRoundTrip.simdModuleRunsFromArtifact")
{
    // P5b Task 28 (D11, D19): vector code whose constants lie in its pool runs from its artifact, for the
    // baseline target and for the CPU features the host has (its widest selection), as it ran when compiled.
    using isoline::execution::testing::CompiledInstance;
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto const wat = isoline::object::testing::SimdModule;
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const moduleHash = isoline::cache::hashModule(*bytes);
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto const hostFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
    for (auto const features: { isoline::compiler::machine::CpuFeatures {}, hostFeatures })
    {
        auto const config =
            isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, features);
        auto const payload = [&] {
            auto const code = isoline::object::testing::compiled(*module, config);
            REQUIRE(code.constantPoolBytes != 0);
            return isoline::object::encodePayload(code, moduleHash);
        }();
        auto decoded = isoline::object::decodePayload(payload, config, isoline::object::PayloadLimits {});
        REQUIRE(decoded.has_value());
        CHECK(decoded->moduleHash == moduleHash);
        CHECK(decoded->code.constantPoolBytes != 0);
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
        for (auto const codeIndex: { uint32_t { 0 }, uint32_t { 1 } })
        {
            for (auto const argument: { 0, 5, -1, 0x7fffffff })
            {
                INFO("function " << codeIndex << ", argument " << argument);
                auto const arguments = std::vector<isoline::runtime::Value> { isoline::runtime::I32 {
                    static_cast<uint32_t>(argument) } };
                auto const fromArtifact = instance->call(codeIndex, arguments);
                auto const reference =
                    isoline::execution::testing::runReference(module, codeIndex, arguments);
                REQUIRE(fromArtifact.has_value());
                CHECK(fromArtifact == reference.outcome);
            }
        }
        // run(4) = (4 + 3) * 7, mix(0) = 0x0f0f0f0f.
        CHECK(instance->call(0, std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 4 } })
              == std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 49 } });
        CHECK(instance->call(1, std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 0 } })
              == std::vector<isoline::runtime::Value> { isoline::runtime::I32 { 0x0f0f0f0f } });
    }
}

TEST_CASE("CacheRoundTrip.gcModuleRunsFromArtifact")
{
    // P20b Task 25: code with garbage collection (allocations inline and through the runtime, moving roots in
    // stack maps at every call and allocation) through its payload: its stack maps decoded as they were
    // written, held to the structure checks, sealed and run, ends as the reference interpreter does.
    using isoline::execution::testing::CompiledInstance;
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto const wat = isoline::compiler::testing::GcModule;
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const moduleHash = isoline::cache::hashModule(*bytes);
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto const config = isoline::object::testing::withGarbageCollection(
        isoline::execution::testing::hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}));

    auto const code = isoline::object::testing::compiledWithGc(*module, config);
    REQUIRE_FALSE(code.stackMapSlots.empty());
    auto const payload = isoline::object::encodePayload(code, moduleHash);

    auto decoded = isoline::object::decodePayload(payload, config, isoline::object::PayloadLimits {});
    REQUIRE(decoded.has_value());
    CHECK(decoded->code.stackMaps == code.stackMaps);
    CHECK(decoded->code.stackMapSlots == code.stackMapSlots);
    CHECK(decoded->code.frames == code.frames);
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

    for (auto const codeIndex: isoline::compiler::testing::GcFunctions)
        for (auto const argument: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 0x4000'0001 } })
        {
            INFO("function " << codeIndex << " of " << argument);
            auto const arguments =
                std::vector<isoline::runtime::Value> { isoline::runtime::I32 { argument } };
            auto const fromArtifact = instance->call(codeIndex, arguments);
            auto const reference = isoline::execution::testing::runReference(module, codeIndex, arguments);
            CHECK(fromArtifact == reference.outcome);
        }
}
