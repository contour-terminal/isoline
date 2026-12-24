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
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/DwarfSymbols.hpp>

namespace isoline::cli
{

namespace
{
    /// What reading a key of a launch gives: nothing, or what is wrong.
    using Reading = std::expected<void, std::string>;

    /// What a value of an option names in the host's file system.
    enum class HostPath : uint8_t
    {
        None,        ///< Nothing.
        Whole,       ///< It is a path.
        BeforeGuest, ///< What stands before `::` is, and the guest's name for it unless one follows.
        NotSystem,   ///< It is a path unless it is `system`.
    };

    /// How an option differs in a launch from what its row in VerbOptions says.
    struct LaunchOptionRow
    {
        VerbOption option;    ///< The option.
        std::string_view key; ///< Its key; empty: its long name in camel case.
        HostPath path;        ///< What its value names.
    };

    /// The options that differ; every other one is its camel-cased name and names no path.
    constexpr auto LaunchOptionRows = std::to_array<LaunchOptionRow>({
        { .option = VerbOption::WorkingDirectory, .key = "guestCwd", .path = HostPath::None },
        { .option = VerbOption::Directory, .key = {}, .path = HostPath::BeforeGuest },
        { .option = VerbOption::ReadOnlyDirectory, .key = {}, .path = HostPath::BeforeGuest },
        { .option = VerbOption::WasiCallLog, .key = {}, .path = HostPath::Whole },
        { .option = VerbOption::TlsTrust, .key = {}, .path = HostPath::NotSystem },
    });

    /// What separates a directory grant's host path from the guest's.
    constexpr auto GuestPathSeparator = std::string_view { "::" };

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

    /// Paths as the tool opens them: from the launch's directory, where it names one.
    class HostPaths
    {
      public:
        /// @param base The launch's `cwd`; none: the server's own directory.
        explicit HostPaths(std::optional<std::filesystem::path> base): _base { std::move(base) } {}

        /// @param text A path of the launch.
        /// @return It, for the tool's file access, where `-` would be a standard stream: that is the
        /// client's.
        [[nodiscard]] std::string of(std::string_view text) const
        {
            auto const path = core::pathFromUtf8(text);
            if (_base.has_value() && path.has_value() && !text.empty())
                return core::pathToUtf8(*_base / *path);
            return text == StandardStreamPath ? std::format("./{}", text) : std::string { text };
        }

        /// @param text An option's value. @param kind What it names.
        /// @return It, with the path it names replaced.
        [[nodiscard]] std::string within(std::string const& text, HostPath kind) const
        {
            switch (kind)
            {
                case HostPath::None: return text;
                case HostPath::Whole: return of(text);
                case HostPath::NotSystem: return text == SystemTrust ? text : of(text);
                case HostPath::BeforeGuest: break;
            }
            auto const separator = text.find(GuestPathSeparator);
            auto const host = std::string_view { text }.substr(0, separator);
            auto const guest = separator == std::string::npos
                                   ? host
                                   : std::string_view { text }.substr(separator + GuestPathSeparator.size());
            // Both are written out, so that the guest's name for it is the launch's, not the resolved path;
            // an empty one is refused as `run` refuses it.
            return host.empty() ? text : std::format("{}{}{}", of(host), GuestPathSeparator, guest);
        }

      private:
        std::optional<std::filesystem::path> _base;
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

    /// Adds `env`, an object as every editor writes it.
    [[nodiscard]] Reading addEnvironment(json::Value const& value, std::vector<std::string>& tokens)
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
                tokens.push_back(std::format("--env={}", name));
            else if (auto const string = text.asString(); string.has_value())
                tokens.push_back(std::format("--env={}={}", name, *string));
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
        plan.*Member = *number;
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
        std::string_view key; ///< The key.
        KeyReader read;       ///< What reads it.
    };

    /// The key the program is named by, which is `run`'s operand.
    constexpr auto ProgramKey = std::string_view { "program" };

    /// The key relative paths are taken from.
    constexpr auto DirectoryKey = std::string_view { "cwd" };

    /// The keys that are no options of `run`, but for ProgramKey. The session reads `noDebug` and
    /// `stopOnEntry` itself.
    constexpr auto LaunchKeyRows = std::to_array<LaunchKeyRow>({
        { .key = DirectoryKey, .read = &readNothing },
        { .key = "args", .read = &readStrings<&LaunchPlan::arguments> },
        { .key = "invokeArgs", .read = &readStrings<&LaunchPlan::invokeArguments> },
        { .key = "stdin", .read = &readPath<&LaunchPlan::input> },
        { .key = "stdout", .read = &readPath<&LaunchPlan::output> },
        { .key = "stderr", .read = &readPath<&LaunchPlan::error> },
        { .key = "formatters", .read = &readPaths<&LaunchPlan::formatters> },
        { .key = "symbolFiles", .read = &readPaths<&LaunchPlan::symbolFiles> },
        { .key = "sourceMap", .read = &readSourceMap },
        { .key = "dispatch", .read = &readDispatch },
        { .key = "maxSteps", .read = &readNumber<&LaunchPlan::maxSteps> },
        { .key = "maxCompileBytes", .read = &readNumber<&LaunchPlan::maxCompileBytes> },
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

std::expected<LaunchPlan, std::string> launchPlanFrom(json::Value const& arguments)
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
    auto const paths = HostPaths { std::move(directory) };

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
        if (auto done = read(row.key,
                             [&](json::Value const& value) { return row.read(row.key, value, paths, plan); });
            !done)
            return std::unexpected { std::move(done).error() };
    for (auto const option: RunOptions)
    {
        if (std::ranges::contains(OptionsNoLaunchTakes, option))
            continue;
        if (auto done = read(launchKeyOf(option),
                             [&](json::Value const& value) {
                                 return option == VerbOption::Environment
                                            ? addEnvironment(value, tokens)
                                            : addOption(option, value, paths, tokens);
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
    tokens.push_back(paths.of(*name));
    auto const views = std::vector<std::string_view>(tokens.begin(), tokens.end());
    auto command = parseVerbArguments(
        VerbSyntax { .verb = "launch", .options = RunOptions, .trailing = TrailingArguments::Refused },
        views);
    if (!command)
        return std::unexpected { std::move(command).error() };
    plan.command = *std::move(command);
    return plan;
}

} // namespace isoline::cli
