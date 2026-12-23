// SPDX-License-Identifier: Apache-2.0
#pragma once
// Host descriptors over the native file system (P14a Task 16): a temporary root holding `granted/` and
// `outside/secret`, the grant opened as a preopen, and its wasi:filesystem calls driven on the calling thread
// over the test loop and the native file system's executors.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>
#include <isoline/wasi/filesystem/ErrorMapping.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/testing/FilesystemGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

namespace isoline::wasi::testing
{

/// What `outside/secret` holds: no byte of it may reach the guest.
inline constexpr auto OutsideSecret = std::string_view { "SECRET" };

/// A native temporary root with `granted/` and `outside/secret`, and a store whose instance imports the
/// descriptor type, in which the grant is a host descriptor.
class NativeDescriptorWorld
{
  public:
    NativeDescriptorWorld(): _rig { _fixture, FilesystemGuest }, _context { _rig.store() }
    {
        std::filesystem::create_directories(granted());
        std::filesystem::create_directories(outside());
        writeFile(outside() / "secret", OutsideSecret);
    }

    /// The temporary root.
    [[nodiscard]] std::filesystem::path const& root() const noexcept { return _temporary.path(); }

    /// The granted directory.
    [[nodiscard]] std::filesystem::path granted() const { return root() / "granted"; }

    /// The directory outside the grant.
    [[nodiscard]] std::filesystem::path outside() const { return root() / "outside"; }

    /// Writes @p text to @p path.
    static void writeFile(std::filesystem::path const& path, std::string_view text)
    {
        auto file = std::ofstream { path, std::ios::binary };
        file << text;
    }

    /// The grant as a preopen of @p flags, the store holding its own.
    [[nodiscard]] component::api::typed::Own<filesystem::types::IDescriptor> grant(
        core::fs::DescriptorFlags flags = core::fs::DescriptorFlags::Read
                                          | core::fs::DescriptorFlags::MutateDirectory)
    {
        auto opened = _native.run(_native.fileSystem().openPreopen(granted(), flags));
        REQUIRE(opened.has_value());
        auto environment =
            filesystem::descriptorEnvironment(_fixture.services(), _limits, _rig.host().resourceTypes());
        environment.pathPolicy = &core::fs::nativePathPolicy();
        auto call = component::api::typed::HostCall { _context };
        auto made = call.adopt<filesystem::types::IDescriptor>(
            _rig.host().resourceTypes().filesystemTypesDescriptor,
            std::make_unique<filesystem::HostDescriptor>(
                std::shared_ptr<core::fs::IDescriptor> { std::move(*opened) }, environment));
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    /// The host descriptor @p handle names.
    template <typename Handle>
    [[nodiscard]] filesystem::HostDescriptor& host(Handle const& handle)
    {
        auto call = component::api::typed::HostCall { _context };
        auto* const object = call.object<filesystem::types::IDescriptor>(
            _rig.host().resourceTypes().filesystemTypesDescriptor, handle);
        auto* const descriptor = dynamic_cast<filesystem::HostDescriptor*>(object);
        REQUIRE(descriptor != nullptr);
        return *descriptor;
    }

    /// Drops @p descriptor from the store, which closes its handle (REQUIREd).
    void drop(component::api::typed::Own<filesystem::types::IDescriptor>& descriptor)
    {
        REQUIRE(component::api::typed::drop(_rig.store(), descriptor).has_value());
    }

    /// A call's HostCall.
    [[nodiscard]] component::api::typed::HostCall call()
    {
        return component::api::typed::HostCall { _context };
    }

    /// Drives @p task, which may hop onto the event loop, to its end.
    template <typename T>
    [[nodiscard]] T drive(core::async::Task<component::api::typed::HostResult<T>> task)
    {
        task.handle().resume();
        for ([[maybe_unused]] auto const round: std::views::iota(0, 100'000))
        {
            if (task.done())
                break;
            auto moved = _fixture.loop().drain();
            while (_native.step())
                ++moved;
            if (moved == 0)
                break;
        }
        REQUIRE(task.done());
        auto result = task.result();
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    /// Runs a core-cpp task of the native file system to its end.
    template <typename T>
    [[nodiscard]] T run(core::async::Task<T> task)
    {
        return _native.run(std::move(task));
    }

  private:
    core::testing::ScopedTempDir _temporary { "isoline-wasi-escape" };
    /// Before the store, so destroyed after it: the store's descriptors close through it.
    isoline::testing::NativeFileSystemFixture _native {};
    WasiFixture _fixture {};
    WasiLimits _limits {};
    GuestRig _rig;
    component::api::HostComponentContext _context;
};

/// The error case of @p result's label (REQUIREd: an error).
template <typename T>
[[nodiscard]] std::size_t errorCaseOf(std::expected<T, filesystem::ErrorCode> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error().index();
}

/// The case index of @p label.
[[nodiscard]] inline std::size_t caseOf(std::string_view label)
{
    return filesystem::caseIndexOf(label);
}

/// Flags of @p bits.
template <typename Flags>
[[nodiscard]] Flags flagsOf(uint32_t bits)
{
    return Flags { .bits = bits };
}

} // namespace isoline::wasi::testing
