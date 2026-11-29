// SPDX-License-Identifier: Apache-2.0
//
// The one walk key custody and the cache directory share (detail/OwnerOnlyDirectory.hpp): what only it
// decides, beyond what each subsystem's own cases reach through it.
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <utility>

#include <isoline/cache/detail/OwnerOnlyDirectory.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::detail::DirectoryRefusal;
using isoline::cache::detail::walkOwnerOnlyDirectories;
using isoline::cache::testing::MemoryFileSystemFixture;

TEST_CASE("OwnerOnlyDirectory.refusesABaseThatIsNoDirectory")
{
    // With no components below it, the base is the directory the walk ends at, and is decided on its own
    // handle: a file the caller opened as the base is no directory, however owner-only it is.
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addFile("notADirectory", "");
    fixture.makeOwnerOnly("notADirectory", 0600);
    auto root = fixture.root();
    auto base = fixture.run(
        root->openAt(SymlinkPolicy::NoFollow, "notADirectory", OpenFlags::None, DescriptorFlags::Read));
    REQUIRE(base.has_value());
    auto const walked = fixture.run(walkOwnerOnlyDirectories(base->get(), {}));
    REQUIRE_FALSE(walked.has_value());
    CHECK(walked.error().refusal == DirectoryRefusal::NotADirectory);
}

TEST_CASE("OwnerOnlyDirectory.acceptsAnOwnerOnlyBase")
{
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory("key");
    fixture.makeOwnerOnly("key", 0700);
    auto root = fixture.root();
    auto base = fixture.run(root->openAt(SymlinkPolicy::NoFollow,
                                         "key",
                                         OpenFlags::Directory,
                                         DescriptorFlags::Read | DescriptorFlags::MutateDirectory));
    REQUIRE(base.has_value());
    auto const walked = fixture.run(walkOwnerOnlyDirectories(base->get(), {}));
    REQUIRE(walked.has_value());
    CHECK(walked->handle == base->get());
    CHECK(walked->path.empty());
}
