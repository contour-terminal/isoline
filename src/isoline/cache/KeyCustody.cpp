// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/KeyCustody.hpp>

#include <core/Assert.hpp>
#include <core/Utf8Path.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/PathPolicy.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cache/detail/FileTime.hpp>
#include <isoline/cache/detail/Hex.hpp>
#include <isoline/cache/detail/OwnerOnlyDirectory.hpp>
#include <isoline/cache/detail/PathNames.hpp>
#include <isoline/cache/detail/Secret.hpp>
#include <isoline/cache/detail/StaleTemporaries.hpp>

namespace isoline::cache
{

namespace
{
    using core::async::Task;
    using core::fs::DescriptorFlags;
    using core::fs::DescriptorType;
    using core::fs::FsError;
    using core::fs::FsErrorCode;
    using core::fs::IDescriptor;
    using core::fs::OpenFlags;
    using core::fs::SymlinkPolicy;
    using detail::joined;

    /// What the key directory and each directory made on the way to it are opened with.
    constexpr auto DirectoryRights = DescriptorFlags::Read | DescriptorFlags::MutateDirectory;

    /// How many random bytes a temporary's name holds, spelled as twice as many hex digits.
    constexpr auto TemporaryNameBytes = std::size_t { 16 };

    /// The secret as it is read from or written to the key file, wiped however its frame ends.
    using Secret = detail::SecretBytes<MacKey::Bytes>;

    /// An open that failed with @c code is refused with @c error.
    struct OpenRefusal
    {
        FsErrorCode code; ///< What the open answered.
        KeyError error;   ///< What the key is refused with.
    };

    /// What one kind of object of the key's custody must be, decided on its open handle.
    struct ObjectRule
    {
        DescriptorType type;                     ///< What it must be.
        KeyError wrongType;                      ///< The refusal where it is something else.
        std::uint64_t size;                      ///< The size it must have.
        std::span<OpenRefusal const> openErrors; ///< How a failed open of it is refused; Unreadable else.
    };

    /// The key file: a link in its place is refused as no regular file.
    constexpr auto KeyFileOpenErrors = std::to_array<OpenRefusal>({
        { .code = FsErrorCode::Loop, .error = KeyError::NotARegularFile },
        { .code = FsErrorCode::IsDirectory, .error = KeyError::NotARegularFile },
    });

    constexpr auto KeyFileRule = ObjectRule {
        .type = DescriptorType::RegularFile,
        .wrongType = KeyError::NotARegularFile,
        .size = MacKey::Bytes,
        .openErrors = KeyFileOpenErrors,
    };

    [[nodiscard]] std::unexpected<KeyFailure> refuse(KeyError error,
                                                     std::string path,
                                                     std::optional<FsError> cause = std::nullopt)
    {
        return std::unexpected { KeyFailure {
            .error = error, .path = std::move(path), .cause = std::move(cause) } };
    }

    /// @return The refusal for a failed open of an object of @p rule.
    [[nodiscard]] KeyError openRefusalOf(ObjectRule const& rule, FsErrorCode code) noexcept
    {
        auto const row = std::ranges::find(rule.openErrors, code, &OpenRefusal::code);
        return row == rule.openErrors.end() ? KeyError::Unreadable : row->error;
    }

    /// How a refusal of the shared walk (and of the shared access decision) is a key error.
    struct DirectoryRefusalRow
    {
        detail::DirectoryRefusal refusal; ///< The shared refusal; equal to the row's index.
        KeyError error;                   ///< What key custody reports.
    };

    constexpr auto DirectoryRefusals = std::to_array<DirectoryRefusalRow>({
        { .refusal = detail::DirectoryRefusal::Exposed, .error = KeyError::Exposed },
        { .refusal = detail::DirectoryRefusal::ForeignOwner, .error = KeyError::ForeignOwner },
        { .refusal = detail::DirectoryRefusal::AccessUnknown, .error = KeyError::AccessUnknown },
        { .refusal = detail::DirectoryRefusal::NotADirectory, .error = KeyError::NotADirectory },
        { .refusal = detail::DirectoryRefusal::Unopenable, .error = KeyError::Unreadable },
        { .refusal = detail::DirectoryRefusal::Uncreatable, .error = KeyError::Unwritable },
        { .refusal = detail::DirectoryRefusal::Unstatable, .error = KeyError::Unreadable },
    });

    static_assert(detail::coversEveryRefusal(DirectoryRefusals),
                  "DirectoryRefusals must hold one row per DirectoryRefusal, at the index of its enumerator");

    /// @return @p refusal as key custody reports it.
    [[nodiscard]] constexpr KeyError keyErrorOf(detail::DirectoryRefusal refusal) noexcept
    {
        return DirectoryRefusals[static_cast<std::size_t>(std::to_underlying(refusal))].error;
    }

    static_assert(std::ranges::all_of(KeyRefusalRows,
                                      [](KeyRefusalRow const& row) {
                                          auto const refusal = detail::accessRefusalOf(row.scope);
                                          return refusal && keyErrorOf(*refusal) == row.error;
                                      }),
                  "KeyRefusalRows must say what the shared access decision and DirectoryRefusals decide");

    // The coroutines below take what they borrow by pointer, as core-cpp's do: a reference parameter of a
    // coroutine reads as a copy at the call site, yet must outlive the frame like a pointer. Each pointer
    // is non-null and outlives the task it is passed to.

    /// Decides on the open @p handle whether it is what @p rule requires, and reachable by its owner alone.
    [[nodiscard]] Task<std::expected<void, KeyFailure>> checkHandle(IDescriptor* handle,
                                                                    ObjectRule rule,
                                                                    std::string path)
    {
        auto const stat = co_await handle->stat();
        if (!stat)
            co_return refuse(KeyError::Unreadable, path, stat.error());
        if (stat->type != rule.type)
            co_return refuse(rule.wrongType, path);
        if (auto const refusal = detail::accessRefusalOf(stat->access))
            co_return refuse(keyErrorOf(*refusal), path);
        if (stat->size != rule.size)
            co_return refuse(KeyError::WrongSize, path);
        co_return std::expected<void, KeyFailure> {};
    }

    /// @return @p failure as key custody reports it.
    [[nodiscard]] std::unexpected<KeyFailure> refusalOf(detail::DirectoryFailure failure)
    {
        return refuse(keyErrorOf(failure.refusal), std::move(failure.path), std::move(failure.cause));
    }

    /// @return Whether @p name is a temporary key file's: KeyFileName, a dot, the hex digits, the suffix.
    [[nodiscard]] bool isTemporaryName(std::string_view name) noexcept
    {
        auto const prefixLength = KeyFileName.size() + 1;
        if (name.size() != prefixLength + (2 * TemporaryNameBytes) + KeyTemporarySuffix.size())
            return false;
        if (!name.starts_with(KeyFileName) || name[KeyFileName.size()] != '.'
            || !name.ends_with(KeyTemporarySuffix))
            return false;
        return detail::isLowerHex(name.substr(prefixLength, 2 * TemporaryNameBytes));
    }

    [[nodiscard]] std::string temporaryNameOf(std::span<std::byte const, TemporaryNameBytes> random)
    {
        auto name = std::string { KeyFileName };
        name += '.';
        detail::appendLowerHex(name, random);
        name += KeyTemporarySuffix;
        return name;
    }

    /// Reads the key file in @p directory, deciding on its handle.
    /// @return The key; nullopt where there is no key file; or why it is refused.
    [[nodiscard]] Task<std::expected<std::optional<MacKey>, KeyFailure>> readKey(IDescriptor* directory,
                                                                                 std::string directoryPath)
    {
        auto const path = joined(directoryPath, KeyFileName);
        auto opened = co_await directory->openAt(
            SymlinkPolicy::NoFollow, std::string { KeyFileName }, OpenFlags::None, DescriptorFlags::Read);
        if (!opened && opened.error().code == FsErrorCode::NoEntry)
            co_return std::optional<MacKey> {};
        if (!opened)
            co_return refuse(openRefusalOf(KeyFileRule, opened.error().code), path, opened.error());
        auto* const handle = opened->get();
        if (auto checked = co_await checkHandle(handle, KeyFileRule, path); !checked)
            co_return std::unexpected { std::move(checked).error() };

        auto secret = Secret {};
        auto filled = std::size_t { 0 };
        while (filled < secret.bytes().size())
        {
            auto chunk = co_await handle->read(secret.bytes().size() - filled, filled);
            if (!chunk)
                co_return refuse(KeyError::Unreadable, path, chunk.error());
            auto const received = detail::SecretBuffer { std::move(chunk->bytes) };
            auto const taken = std::min(received.bytes().size(), secret.bytes().size() - filled);
            std::ranges::copy(received.bytes().first(taken), secret.bytes().subspan(filled).begin());
            filled += taken;
            // Shorter than its stat said: it shrank since.
            if (taken == 0)
                co_return refuse(KeyError::WrongSize, path);
        }
        co_return std::optional<MacKey> { MacKey::fromBytes(secret.bytes()).value() };
    }

    /// Writes @p secret to the new owner-only temporary @p handle, times from @p clock, synced, and
    /// decides on the handle that it is a key no other user can reach.
    [[nodiscard]] Task<std::expected<void, KeyFailure>> writeTemporary(
        IDescriptor* handle, Secret const* secret, core::platform::IWallClock const* clock, std::string path)
    {
        auto const written =
            co_await handle->write(std::vector<std::byte>(secret->bytes().begin(), secret->bytes().end()), 0);
        if (!written)
            co_return refuse(KeyError::Unwritable, path, written.error());
        if (*written != secret->bytes().size())
            co_return refuse(KeyError::Unwritable, path);
        auto const now = detail::fileTimeOf(clock->now());
        if (auto const timed = co_await handle->setTimes(now, now); !timed)
            co_return refuse(KeyError::Unwritable, path, timed.error());
        if (auto const synced = co_await handle->sync(); !synced)
            co_return refuse(KeyError::Unwritable, path, synced.error());
        co_return co_await checkHandle(handle, KeyFileRule, path);
    }

    /// Creates the key file in @p directory race-free (D6): a temporary owner-only file is written, then
    /// linked to KeyFileName, which never replaces, then unlinked. Where another creator linked first,
    /// its key is read instead.
    [[nodiscard]] Task<std::expected<MacKey, KeyFailure>> createKey(IDescriptor* directory,
                                                                    std::string directoryPath,
                                                                    core::IRandom* random,
                                                                    core::platform::IWallClock const* clock)
    {
        auto nameRandom = std::array<std::byte, TemporaryNameBytes> {};
        random->fill(nameRandom);
        auto const temporary = temporaryNameOf(nameRandom);
        auto const temporaryPath = joined(directoryPath, temporary);
        auto opened =
            co_await directory->openAt(SymlinkPolicy::NoFollow,
                                       temporary,
                                       OpenFlags::Create | OpenFlags::Exclusive | OpenFlags::OwnerOnly,
                                       DescriptorFlags::Read | DescriptorFlags::Write);
        if (!opened)
            co_return refuse(KeyError::Unwritable, temporaryPath, opened.error());

        auto secret = Secret {};
        random->fill(secret.bytes());
        auto outcome = co_await writeTemporary(opened->get(), &secret, clock, temporaryPath);
        opened->reset();
        auto linked = std::expected<void, FsError> {};
        if (outcome)
            linked = co_await directory->linkAt(
                SymlinkPolicy::NoFollow, temporary, directory, std::string { KeyFileName });
        // Whether it was linked or not, the temporary's name goes: the key file, where there is one, keeps
        // it.
        (void) co_await directory->unlinkFileAt(temporary);
        if (!outcome)
            co_return std::unexpected { std::move(outcome).error() };
        if (linked)
            co_return MacKey::fromBytes(secret.bytes()).value();
        if (linked.error().code != FsErrorCode::Exist)
            co_return refuse(KeyError::Unwritable, joined(directoryPath, KeyFileName), linked.error());
        // Another creator won: its key is the key, read through the same checks.
        auto winner = co_await readKey(directory, directoryPath);
        if (!winner)
            co_return std::unexpected { std::move(winner).error() };
        if (!*winner)
            co_return refuse(
                KeyError::Unreadable,
                joined(directoryPath, KeyFileName),
                FsError { .code = FsErrorCode::NoEntry, .systemCode = 0, .context = "removed after linkAt" });
        co_return std::move(**winner);
    }
} // namespace

std::string KeyFailure::describe() const
{
    auto text = path;
    text += ": ";
    text += reasonOf(error);
    if (cause)
    {
        text += " (";
        text += cause->toString();
        text += ')';
    }
    return text;
}

namespace
{
    [[nodiscard]] Task<std::expected<MacKey, KeyFailure>> loadOrCreateKeyIn(
        core::fs::IDescriptor* base,
        std::vector<std::string> keyDirectory,
        core::IRandom* random,
        core::platform::IWallClock const* clock,
        KeyCustodyConfig config)
    {
        // Every directory below the base is opened to create in: a base that cannot grant it can hold no
        // key this call may make.
        if (!core::fs::hasFlag(base->flags(), DescriptorFlags::MutateDirectory))
            co_return refuse(KeyError::Unwritable,
                             keyDirectory.empty() ? std::string { KeyFileName } : keyDirectory.front(),
                             FsError { .code = FsErrorCode::NotPermitted,
                                       .systemCode = 0,
                                       .context = "the base directory was opened without MutateDirectory" });
        auto directory = co_await detail::walkOwnerOnlyDirectories(base, std::move(keyDirectory));
        if (!directory)
            co_return refusalOf(std::move(directory).error());
        // Housekeeping: what cannot be listed or removed is left for the next load, and never fails this one.
        [[maybe_unused]] auto const swept = co_await detail::removeStaleTemporaries(
            directory->handle, detail::fileTimeOf(clock->now() - config.staleTemporaryAge), isTemporaryName);
        auto existing = co_await readKey(directory->handle, directory->path);
        if (!existing)
            co_return std::unexpected { std::move(existing).error() };
        if (*existing)
            co_return std::move(**existing);
        co_return co_await createKey(directory->handle, directory->path, random, clock);
    }
} // namespace

namespace
{
    [[nodiscard]] Task<std::expected<KeyLocation, KeyFailure>> openUserDirectoryIn(
        core::fs::IDescriptorFileSystem* fileSystem,
        std::filesystem::path userDirectory,
        std::vector<std::string> keyDirectory)
    {
        // The user's directory comes from the environment (an embedder's, or the tool's XDG_*, HOME,
        // LOCALAPPDATA): a relative one, or one that is only rooted (`/home/j` on Windows), is input to
        // refuse, never a contract violation (isoline#193). A key below the working directory is worse
        // than none.
        if (!userDirectory.is_absolute())
            co_return refuse(KeyError::NotAbsolute, core::pathToUtf8(userDirectory));
        // Not folded: the system resolves `..` and links in the part that exists. A trailing separator
        // names no component of its own.
        auto path = std::move(userDirectory);
        if (!path.has_filename() && path.has_relative_path())
            path = path.parent_path();
        // The names of the user's directory that do not exist yet, innermost first.
        auto missing = std::vector<std::string> {};
        while (true)
        {
            auto opened = co_await fileSystem->openPreopen(path, DirectoryRights);
            if (opened)
            {
                auto components = std::vector<std::string>(missing.rbegin(), missing.rend());
                components.insert(components.end(),
                                  std::make_move_iterator(keyDirectory.begin()),
                                  std::make_move_iterator(keyDirectory.end()));
                co_return KeyLocation { .base = std::move(*opened),
                                        .baseDirectory = std::move(path),
                                        .keyDirectory = std::move(components) };
            }
            // A name of the user's path that does not open (a backslash is a POSIX name's own character)
            // and is none this system can create a directory by is refused by its path, whatever the open
            // answered: it is never passed on as a component.
            auto name = core::pathToUtf8(path.filename());
            if (path.has_relative_path() && !detail::isSingleName(name, core::fs::nativePathPolicy()))
                co_return refuse(KeyError::NotAName, core::pathToUtf8(path), opened.error());
            if (opened.error().code != FsErrorCode::NoEntry || !path.has_relative_path())
                co_return refuse(keyErrorOf(detail::openRefusalOf(opened.error().code)),
                                 core::pathToUtf8(path),
                                 opened.error());
            missing.push_back(std::move(name));
            path = path.parent_path();
        }
    }

} // namespace

Task<std::expected<KeyLocation, KeyFailure>> openUserDirectory(core::fs::IDescriptorFileSystem& fileSystem,
                                                               std::filesystem::path userDirectory,
                                                               std::vector<std::string> keyDirectory)
{
    Require(std::ranges::all_of(keyDirectory, detail::isNativeName));
    return openUserDirectoryIn(&fileSystem, std::move(userDirectory), std::move(keyDirectory));
}

Task<std::expected<MacKey, KeyFailure>> loadOrCreateKey(core::fs::IDescriptor& base,
                                                        std::vector<std::string> keyDirectory,
                                                        core::IRandom& random,
                                                        core::platform::IWallClock const& clock,
                                                        KeyCustodyConfig config)
{
    Require(std::ranges::all_of(keyDirectory, detail::isNativeName));
    return loadOrCreateKeyIn(&base, std::move(keyDirectory), &random, &clock, config);
}

} // namespace isoline::cache
