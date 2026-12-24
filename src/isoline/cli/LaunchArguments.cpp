// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/LaunchArguments.hpp>

#include <core/Utf8Path.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/GrantOptions.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/wasi/Grants.hpp>

namespace isoline::cli
{

namespace
{
    /// What reading a key of a launch gives: nothing, or what is wrong.
    using Reading = std::expected<void, std::string>;

    /// What a value of an option names in the host's file system.
    enum class HostPath : uint8_t
    {
        None,      ///< Nothing.
        Whole,     ///< It is a path.
        NotSystem, ///< It is a path unless it is `system`.
    };

    /// How an option differs in a launch from what its row in VerbOptions says.
    struct LaunchOptionRow
    {
        VerbOption option;    ///< The option.
        std::string_view key; ///< Its key; empty: its long name in camel case.
        HostPath path;        ///< What its value names.
        FileUse use;          ///< What is done with that.
    };

    /// The options that differ; every other one is its camel-cased name and names no path. Those that grant
    /// a directory or a variable are read as values (LaunchPlan::grants).
    constexpr auto LaunchOptionRows = std::to_array<LaunchOptionRow>({
        { .option = VerbOption::WorkingDirectory,
          .key = "guestCwd",
          .path = HostPath::None,
          .use = FileUse::None },
        { .option = VerbOption::WasiCallLog, .key = {}, .path = HostPath::Whole, .use = FileUse::Written },
        { .option = VerbOption::TlsTrust, .key = {}, .path = HostPath::NotSystem, .use = FileUse::Read },
    });

    /// `--tls-trust`'s value that is no file.
    constexpr auto SystemTrust = std::string_view { "system" };

    /// @return The row of @p option; null where it does not differ.
    [[nodiscard]] LaunchOptionRow const* differenceOf(VerbOption option) noexcept
    {
        auto const row = std::ranges::find(LaunchOptionRows, option, &LaunchOptionRow::option);
        return row == LaunchOptionRows.end() ? nullptr : &*row;
    }

    [[nodiscard]] std::unexpected<std::string> notA(std::string_view key, std::string_view what)
    {
        return std::unexpected { std::format("`{}` must be {}", key, what) };
    }

    [[nodiscard]] std::expected<std::string, std::string> stringOf(std::string_view key,
                                                                   json::Value const& value)
    {
        if (auto const text = value.asString(); text.has_value())
            return std::string { *text };
        return notA(key, "a string");
    }

    [[nodiscard]] std::expected<std::vector<std::string>, std::string> stringsOf(std::string_view key,
                                                                                 json::Value const& value)
    {
        auto const* const array = value.asArray();
        if (array == nullptr)
            return notA(key, "an array of strings");
        auto strings = std::vector<std::string> {};
        for (auto const& each: *array)
        {
            auto const text = each.asString();
            if (!text.has_value())
                return notA(key, "an array of strings");
            strings.emplace_back(*text);
        }
        return strings;
    }

    /// The paths of one key, as the tool opens them: from the launch's directory, where it names one. Every
    /// file is noted in the plan as it is read here, so that no key can keep one to itself.
    class HostPaths
    {
      public:
        /// @param base The launch's `cwd`; none: the server's own directory. @param plan Where files are
        /// noted. Both outlive this.
        /// @param use What is done with the key's files. One of a key that should have none counts as read,
        /// which protects it.
        HostPaths(std::optional<std::filesystem::path> const& base, LaunchPlan& plan, FileUse use):
            _base { &base }, _files { use == FileUse::Written ? &plan.writtenFiles : &plan.readFiles }
        {
        }

        /// @param text A path of the launch.
        /// @return It, for the tool's file access, where `-` would be a standard stream: that is the
        /// client's.
        [[nodiscard]] std::string of(std::string_view text) const
        {
            return _files->emplace_back(resolved(text));
        }

        /// @param text An option's value. @param kind What it names.
        /// @return It, with the path it names replaced.
        [[nodiscard]] std::string within(std::string const& text, HostPath kind) const
        {
            switch (kind)
            {
                case HostPath::None: return text;
                case HostPath::Whole: return of(text);
                case HostPath::NotSystem: break;
            }
            return text == SystemTrust ? text : of(text);
        }

        /// @param path A directory of the launch.
        /// @return Where it is.
        [[nodiscard]] std::filesystem::path directoryAt(std::filesystem::path const& path) const
        {
            return _base->has_value() ? **_base / path : path;
        }

      private:
        [[nodiscard]] std::string resolved(std::string_view text) const
        {
            auto const path = core::pathFromUtf8(text);
            if (_base->has_value() && path.has_value() && !text.empty())
                return core::pathToUtf8(**_base / *path);
            return text == StandardStreamPath ? std::format("./{}", text) : std::string { text };
        }

        std::optional<std::filesystem::path> const* _base;
        std::vector<std::string>* _files;
    };

    /// Adds one option of `run`, as the launch gives it, to a command line.
    /// @param option The option. @param value The launch's value for it. @param paths Its paths.
    /// @param tokens The command line.
    [[nodiscard]] Reading addOption(VerbOption option,
                                    json::Value const& value,
                                    HostPaths const& paths,
                                    std::vector<std::string>& tokens)
    {
        auto const key = launchKeyOf(option);
        auto const& row = rowOf(option);
        auto const* const difference = differenceOf(option);
        auto const path = difference == nullptr ? HostPath::None : difference->path;
        auto const add = [&](std::string const& text) {
            tokens.push_back(std::format("--{}={}", row.name, paths.within(text, path)));
        };
        switch (row.kind)
        {
            case OptionKind::Flag:
                if (value.kind() != json::Kind::Boolean)
                    return notA(key, "true or false");
                if (value.isTrue())
                    tokens.push_back(std::format("--{}", row.name));
                return {};
            case OptionKind::Value: return stringOf(key, value).transform(add);
            case OptionKind::Repeated: break;
        }
        return stringsOf(key, value).transform([&](std::vector<std::string> const& each) {
            std::ranges::for_each(each, add);
        });
    }

    /// The directory one element of `dir` or `readOnlyDir` names: HOST[::GUEST], as on `run`'s command line,
    /// or an object, whose two paths may have any character in them.
    /// @param key Which key. @param value The element. @param paths The launch's paths.
    /// @param access What the guest may do there.
    [[nodiscard]] std::expected<wasi::DirectoryGrant, std::string> directoryOf(std::string_view key,
                                                                               json::Value const& value,
                                                                               HostPaths const& paths,
                                                                               wasi::DirectoryAccess access)
    {
        constexpr auto What = std::string_view { "an array of directories, each a string HOST[::GUEST] or an "
                                                 "object with the strings `host` and `guest`" };
        constexpr auto HostKey = std::string_view { "host" };
        constexpr auto GuestKey = std::string_view { "guest" };
        auto host = std::optional<std::string_view> {};
        auto guest = std::optional<std::string_view> {};
        if (auto const text = value.asString(); text.has_value())
        {
            auto const separator = text->find(GuestPathSeparator);
            host = text->substr(0, separator);
            guest = separator == std::string_view::npos ? host
                                                        : text->substr(separator + GuestPathSeparator.size());
        }
        else if (auto const* const members = value.asObject(); members != nullptr)
        {
            for (auto const& member: *members)
                if ((member.name != HostKey && member.name != GuestKey) || !member.value.asString())
                    return notA(key, What);
            host = value[HostKey].asString();
            guest = members->find(GuestKey) == nullptr ? host : value[GuestKey].asString();
        }
        if (!host.has_value() || !guest.has_value())
            return notA(key, What);
        if (host->empty())
            return std::unexpected { std::format("`{}` names no host directory", key) };
        if (guest->empty())
            return std::unexpected { std::format("`{}` names no guest path for {}", key, *host) };
        auto const path = core::pathFromUtf8(*host);
        if (!path)
            return std::unexpected { std::format("`{}`: {} is no path", key, *host) };
        // The guest's name for it is the launch's, not the resolved path.
        return wasi::DirectoryGrant { .hostDirectory = paths.directoryAt(*path),
                                      .guestPath = std::string { *guest },
                                      .access = access };
    }

    /// Adds the directories of `dir` or `readOnlyDir`.
    [[nodiscard]] Reading addDirectories(std::string_view key,
                                         json::Value const& value,
                                         HostPaths const& paths,
                                         wasi::DirectoryAccess access,
                                         std::vector<wasi::DirectoryGrant>& directories)
    {
        auto const* const array = value.asArray();
        if (array == nullptr)
            return notA(key, "an array of directories");
        for (auto const& each: *array)
        {
            auto directory = directoryOf(key, each, paths, access);
            if (!directory)
                return std::unexpected { std::move(directory).error() };
            directories.push_back(*std::move(directory));
        }
        return {};
    }

    /// Adds `env`, an object as every editor writes it.
    [[nodiscard]] Reading addEnvironment(json::Value const& value,
                                         ::core::Environment const* environment,
                                         std::vector<wasi::EnvironmentVariable>& granted)
    {
        constexpr auto What = std::string_view { "an object of strings, or null for the server's own value" };
        auto const* const variables = value.asObject();
        if (variables == nullptr)
            return notA("env", What);
        for (auto const& [name, text, position]: *variables)
        {
            if (name.empty() || name.contains('='))
                return std::unexpected { std::format("`env` has a variable called \"{}\"", name) };
            if (text.isNull())
            {
                // The guest has none where the server has none.
                if (auto own = environment == nullptr ? std::nullopt : environment->get(name); own)
                    granted.push_back({ .name = std::string { name }, .value = *std::move(own) });
            }
            else if (auto const string = text.asString(); string.has_value())
                granted.push_back({ .name = std::string { name }, .value = std::string { *string } });
            else
                return notA("env", What);
        }
        return {};
    }

    /// Reads a key that is no option of `run`.
    /// @param key The key. @param value Its value. @param paths The launch's. @param plan Where it goes.
    using KeyReader = Reading (*)(std::string_view key,
                                  json::Value const& value,
                                  HostPaths const& paths,
                                  LaunchPlan& plan);

    /// Reads strings as they are.
    template <std::vector<std::string> LaunchPlan::* Member>
    [[nodiscard]] Reading readStrings(std::string_view key,
                                      json::Value const& value,
                                      HostPaths const& /*paths*/,
                                      LaunchPlan& plan)
    {
        return stringsOf(key, value).transform([&](std::vector<std::string> strings) {
            plan.*Member = std::move(strings);
        });
    }

    /// Reads `args`.
    [[nodiscard]] Reading readArguments(std::string_view key,
                                        json::Value const& value,
                                        HostPaths const& /*paths*/,
                                        LaunchPlan& plan)
    {
        return stringsOf(key, value).transform([&](std::vector<std::string> strings) {
            plan.grants.arguments = std::move(strings);
        });
    }

    /// Reads a list of files.
    template <std::vector<std::string> LaunchPlan::* Member>
    [[nodiscard]] Reading readPaths(std::string_view key,
                                    json::Value const& value,
                                    HostPaths const& paths,
                                    LaunchPlan& plan)
    {
        return stringsOf(key, value).transform([&](std::vector<std::string> const& files) {
            for (auto const& file: files)
                (plan.*Member).push_back(paths.of(file));
        });
    }

    /// Reads a file.
    template <std::optional<std::string> LaunchPlan::* Member>
    [[nodiscard]] Reading readPath(std::string_view key,
                                   json::Value const& value,
                                   HostPaths const& paths,
                                   LaunchPlan& plan)
    {
        return stringOf(key, value).transform([&](std::string const& file) {
            plan.*Member = paths.of(file);
        });
    }

    /// Reads a limit.
    template <std::optional<uint64_t> LaunchPlan::* Member>
    [[nodiscard]] Reading readNumber(std::string_view key,
                                     json::Value const& value,
                                     HostPaths const& /*paths*/,
                                     LaunchPlan& plan)
    {
        auto const number = value.asUnsigned();
        if (!number.has_value())
            return notA(key, "a whole number that is not negative");
        plan.*Member = number;
        return {};
    }

    /// Reads `cwd`, which launchPlanFrom() took before every other key.
    [[nodiscard]] Reading readNothing(std::string_view /*key*/,
                                      json::Value const& /*value*/,
                                      HostPaths const& /*paths*/,
                                      LaunchPlan& /*plan*/)
    {
        return {};
    }

    [[nodiscard]] Reading readDispatch(std::string_view key,
                                       json::Value const& value,
                                       HostPaths const& /*paths*/,
                                       LaunchPlan& plan)
    {
        auto const name = stringOf(key, value);
        if (!name)
            return std::unexpected { name.error() };
        plan.dispatch = interpreter::dispatchNamed(*name);
        if (!plan.dispatch.has_value() || !interpreter::isAvailable(*plan.dispatch))
            return std::unexpected { std::format("this build has no dispatch '{}' (`{}`)", *name, key) };
        return {};
    }

    /// Reads `sourceMap`: an object from a directory in the debug information to the client's, or an array of
    /// such pairs, whose order then counts.
    [[nodiscard]] Reading readSourceMap(std::string_view key,
                                        json::Value const& value,
                                        HostPaths const& /*paths*/,
                                        LaunchPlan& plan)
    {
        constexpr auto What = std::string_view {
            "an object of strings, or an array of pairs of strings: a directory as the debug "
            "information has it, and as the editor has it"
        };
        auto const add = [&](std::optional<std::string_view> from, std::optional<std::string_view> to) {
            if (!from.has_value() || !to.has_value())
                return Reading { notA(key, What) };
            plan.sourceMap.push_back(
                { .debugInformation = std::string { *from }, .client = std::string { *to } });
            return Reading {};
        };
        if (auto const* const object = value.asObject(); object != nullptr)
        {
            for (auto const& [from, to, position]: *object)
                if (auto added = add(from, to.asString()); !added)
                    return added;
            return {};
        }
        auto const* const pairs = value.asArray();
        if (pairs == nullptr)
            return notA(key, What);
        for (auto const& each: *pairs)
        {
            auto const* const pair = each.asArray();
            if (pair == nullptr || pair->size() != 2)
                return notA(key, What);
            if (auto added = add(pair->front().asString(), pair->back().asString()); !added)
                return added;
        }
        return {};
    }

    /// One key of a launch that is no option of `run`.
    struct LaunchKeyRow
    {
        std::string_view key;        ///< The key.
        KeyReader read;              ///< What reads it.
        FileUse use = FileUse::None; ///< What is done with the files it names.
    };

    /// The key the program is named by, which is `run`'s operand.
    constexpr auto ProgramKey = std::string_view { "program" };

    /// The key relative paths are taken from.
    constexpr auto DirectoryKey = std::string_view { "cwd" };

    /// The keys that are no options of `run`, but for ProgramKey. The session reads `noDebug` and
    /// `stopOnEntry` itself.
    constexpr auto LaunchKeyRows = std::to_array<LaunchKeyRow>({
        { .key = DirectoryKey, .read = &readNothing },
        { .key = "args", .read = &readArguments },
        { .key = "invokeArgs", .read = &readStrings<&LaunchPlan::invokeArguments> },
        { .key = "stdin", .read = &readPath<&LaunchPlan::input>, .use = FileUse::Read },
        { .key = "stdout", .read = &readPath<&LaunchPlan::output>, .use = FileUse::Written },
        { .key = "stderr", .read = &readPath<&LaunchPlan::error>, .use = FileUse::Written },
        { .key = "formatters", .read = &readPaths<&LaunchPlan::formatters>, .use = FileUse::Read },
        { .key = "symbolFiles", .read = &readPaths<&LaunchPlan::symbolFiles>, .use = FileUse::Read },
        { .key = "sourceMap", .read = &readSourceMap },
        { .key = "dispatch", .read = &readDispatch },
        { .key = "maxSteps", .read = &readNumber<&LaunchPlan::maxSteps> },
        { .key = "maxCompileBytes", .read = &readNumber<&LaunchPlan::maxCompileBytes> },
    });

    /// The options that a core module has no use for, as it reaches nothing of the host.
    constexpr auto ComponentOptions = std::to_array<VerbOption>({ VerbOption::Directory,
                                                                  VerbOption::ReadOnlyDirectory,
                                                                  VerbOption::Environment,
                                                                  VerbOption::WorkingDirectory,
                                                                  VerbOption::WasiCallLog,
                                                                  VerbOption::AllowConnect,
                                                                  VerbOption::AllowBind,
                                                                  VerbOption::AllowListen,
                                                                  VerbOption::AllowLookup,
                                                                  VerbOption::InheritNetwork,
                                                                  VerbOption::TlsTrust });

    /// The keys that are no options of `run` and speak to one kind of program alone.
    struct KindKeyRow
    {
        std::string_view key; ///< The key.
        ProgramKind kind;     ///< The kind that has a use for it.
    };
    constexpr auto KindKeyRows = std::to_array<KindKeyRow>({
        { .key = "args", .kind = ProgramKind::Component },
        { .key = "stdin", .kind = ProgramKind::Component },
        { .key = "stderr", .kind = ProgramKind::Component },
        { .key = "invokeArgs", .kind = ProgramKind::Module },
    });
} // namespace

std::string launchKeyOf(VerbOption option)
{
    if (auto const* const difference = differenceOf(option);
        difference != nullptr && !difference->key.empty())
        return std::string { difference->key };
    auto key = std::string {};
    auto isAfterDash = false;
    for (auto const character: rowOf(option).name)
    {
        if (character != '-')
            // The names are ASCII, and a letter follows each dash.
            key += static_cast<char>(
                isAfterDash && character >= 'a' && character <= 'z' ? character - 'a' + 'A' : character);
        isAfterDash = character == '-';
    }
    return key;
}

std::vector<std::string> launchKeys()
{
    auto keys = std::vector<std::string> { std::string { ProgramKey } };
    for (auto const& row: LaunchKeyRows)
        keys.emplace_back(row.key);
    for (auto const option: RunOptions)
        if (!std::ranges::contains(OptionsNoLaunchTakes, option))
            keys.push_back(launchKeyOf(option));
    return keys;
}

std::vector<std::string> launchKeysWith(FileUse use)
{
    auto keys = std::vector<std::string> {};
    if (use == FileUse::Read)
        keys.emplace_back(ProgramKey);
    for (auto const& row: LaunchKeyRows)
        if (row.use == use)
            keys.emplace_back(row.key);
    for (auto const& row: LaunchOptionRows)
        if (row.use == use)
            keys.push_back(launchKeyOf(row.option));
    return keys;
}

std::vector<std::string> keysWithoutEffect(LaunchPlan const& plan, ProgramKind kind)
{
    auto others = std::vector<std::string> {};
    for (auto const& row: KindKeyRows)
        if (row.kind != kind)
            others.emplace_back(row.key);
    if (kind == ProgramKind::Module)
        for (auto const option: ComponentOptions)
            others.push_back(launchKeyOf(option));
    std::erase_if(others, [&](std::string const& key) { return !std::ranges::contains(plan.usedKeys, key); });
    return others;
}

std::expected<LaunchPlan, std::string> launchPlanFrom(json::Value const& arguments,
                                                      ::core::Environment const* environment)
{
    auto const* const keys = arguments.asObject();
    if (keys == nullptr)
        return std::unexpected { std::string { "the launch has no arguments" } };
    auto directory = std::optional<std::filesystem::path> {};
    if (auto const* const given = keys->find(DirectoryKey); given != nullptr)
    {
        auto const text = stringOf(DirectoryKey, *given);
        if (!text)
            return std::unexpected { text.error() };
        auto path = core::pathFromUtf8(*text);
        if (!path)
            return std::unexpected { std::format("`{}` is no path: {}", DirectoryKey, *text) };
        if (!path->empty())
            directory = *std::move(path);
    }
    auto plan = LaunchPlan {};
    auto tokens = std::vector<std::string> { "--engine=interpreter" };
    auto const read = [&](std::string_view key, auto const& reader) -> Reading {
        auto const* const value = keys->find(key);
        if (value == nullptr)
            return {};
        plan.usedKeys.emplace_back(key);
        return reader(*value);
    };
    for (auto const& row: LaunchKeyRows)
        if (auto done =
                read(row.key,
                     [&](json::Value const& value) {
                         return row.read(row.key, value, HostPaths { directory, plan, row.use }, plan);
                     });
            !done)
            return std::unexpected { std::move(done).error() };
    for (auto const option: RunOptions)
    {
        if (std::ranges::contains(OptionsNoLaunchTakes, option))
            continue;
        auto const key = launchKeyOf(option);
        auto const* const difference = differenceOf(option);
        auto const paths =
            HostPaths { directory, plan, difference == nullptr ? FileUse::None : difference->use };
        if (auto done =
                read(key,
                     [&](json::Value const& value) -> Reading {
                         if (option == VerbOption::Environment)
                             return addEnvironment(value, environment, plan.grants.environment);
                         if (auto const access = accessOf(option); access.has_value())
                             return addDirectories(key, value, paths, *access, plan.grants.directories);
                         return addOption(option, value, paths, tokens);
                     });
            !done)
            return std::unexpected { std::move(done).error() };
    }

    auto const* const program = keys->find(ProgramKey);
    if (program == nullptr)
        return std::unexpected { std::format("`{}` is missing: the module or component to run", ProgramKey) };
    auto const name = stringOf(ProgramKey, *program);
    if (!name)
        return std::unexpected { name.error() };
    if (name->empty())
        return notA(ProgramKey, "the path of a module or a component");
    plan.usedKeys.emplace_back(ProgramKey);

    // Read as `run` reads its own command line, so that a value is refused as there. A path like an option's
    // name stands behind the `--`.
    tokens.emplace_back("--");
    tokens.push_back(HostPaths { directory, plan, FileUse::Read }.of(*name));
    auto const views = std::vector<std::string_view>(tokens.begin(), tokens.end());
    auto command = parseVerbArguments(
        VerbSyntax { .verb = "launch", .options = RunOptions, .trailing = TrailingArguments::Refused },
        views);
    if (!command)
        return std::unexpected { std::move(command).error() };
    plan.command = *std::move(command);
    // What of the grants is a command line's too: the guest's name, and its directory.
    auto const rest = grantsFrom(plan.command, environment, plan.command.input);
    if (!rest)
        return std::unexpected { rest.error() };
    plan.grants.arguments.insert(
        plan.grants.arguments.begin(), rest->arguments.begin(), rest->arguments.end());
    plan.grants.initialWorkingDirectory = rest->initialWorkingDirectory;
    return plan;
}

} // namespace isoline::cli
