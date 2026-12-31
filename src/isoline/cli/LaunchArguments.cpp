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
            // uncovered-begin(non-utf8-path)
            return std::unexpected { std::format("`{}`: {} is no path", key, *host) };
        // uncovered-end(non-utf8-path)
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

    /// What the documentation says of a key, beside its name.
    struct KeyWords
    {
        std::string_view type;     ///< What its value is.
        std::string_view fallback; ///< What holds without it.
        std::string_view does;     ///< What it means.
        std::string_view example;  ///< A value of it.
    };

    /// One key of a launch that is no option of `run`.
    struct LaunchKeyRow
    {
        std::string_view key;        ///< The key.
        KeyReader read;              ///< What reads it.
        KeyWords words;              ///< What the documentation says of it.
        FileUse use = FileUse::None; ///< What is done with the files it names.
    };

    /// The key the program is named by, which is `run`'s operand.
    constexpr auto ProgramKey = std::string_view { "program" };

    /// The key relative paths are taken from.
    constexpr auto DirectoryKey = std::string_view { "cwd" };

    /// The keys that are no options of `run`, but for ProgramKey. The session reads SessionKeyRows itself.
    constexpr auto LaunchKeyRows = std::to_array<LaunchKeyRow>({
        { .key = DirectoryKey,
          .read = &readNothing,
          .words = { .type = "string",
                     .fallback = "the server's directory",
                     .does = "A directory of the host: the launch's relative paths are taken from it.",
                     .example = R"("/home/me/shop")" } },
        { .key = "args",
          .read = &readArguments,
          .words = { .type = "array of strings",
                     .fallback = "none",
                     .does = "A component's arguments.",
                     .example = R"(["--verbose", "apples"])" } },
        { .key = "invokeArgs",
          .read = &readStrings<&LaunchPlan::invokeArguments>,
          .words = { .type = "array of strings",
                     .fallback = "none",
                     .does = "The arguments of the export a core module is run by.",
                     .example = R"(["2", "3"])" } },
        { .key = "stdin",
          .read = &readPath<&LaunchPlan::input>,
          .words = { .type = "string",
                     .fallback = "empty: the input is at its end",
                     .does = "The file a component reads as its standard input.",
                     .example = R"("input.txt")" },
          .use = FileUse::Read },
        { .key = "stdout",
          .read = &readPath<&LaunchPlan::output>,
          .words = { .type = "string",
                     .fallback = "the editor's console",
                     .does = "The file the standard output is written to.",
                     .example = R"("output.txt")" },
          .use = FileUse::Written },
        { .key = "stderr",
          .read = &readPath<&LaunchPlan::error>,
          .words = { .type = "string",
                     .fallback = "the editor's console",
                     .does = "The file a component's standard error is written to.",
                     .example = R"("errors.txt")" },
          .use = FileUse::Written },
        { .key = "formatters",
          .read = &readPaths<&LaunchPlan::formatters>,
          .words = { .type = "array of strings",
                     .fallback = "none",
                     .does = "Files of rules that say how values of your types are shown.",
                     .example = R"(["rules.json"])" },
          .use = FileUse::Read },
        { .key = "symbolFiles",
          .read = &readPaths<&LaunchPlan::symbolFiles>,
          .words = { .type = "array of strings",
                     .fallback = "none",
                     .does = "Files with the debug information that a module names but does not hold.",
                     .example = R"(["shop.debug.wasm"])" },
          .use = FileUse::Read },
        { .key = "sourceMap",
          .read = &readSourceMap,
          .words = { .type = "object, or array of pairs",
                     .fallback = "none",
                     .does = "Where a directory that the debug information names is on your machine.",
                     .example = R"({ "/build": "/home/me/shop" })" } },
        { .key = "dispatch",
          .read = &readDispatch,
          .words = { .type = "string",
                     .fallback = "the build's default",
                     .does = "How the interpreter runs the code. It changes only the speed.",
                     .example = R"("switch")" } },
        { .key = "maxSteps",
          .read = &readNumber<&LaunchPlan::maxSteps>,
          .words = { .type = "number",
                     .fallback = "no limit",
                     .does = "The most steps the program may run before it is stopped.",
                     .example = "1000000000" } },
        { .key = "maxCompileBytes",
          .read = &readNumber<&LaunchPlan::maxCompileBytes>,
          .words = { .type = "number",
                     .fallback = "`268435456`",
                     .does = "The most memory that loading one module may take. Raise it for a very large "
                             "program.",
                     .example = "536870912" } },
    });

    /// A key that is no LaunchKeyRow: the program, and those the session reads.
    struct SessionKeyRow
    {
        std::string_view key; ///< The key.
        KeyWords words;       ///< What the documentation says of it.
    };

    /// They, the program first.
    constexpr auto SessionKeyRows = std::to_array<SessionKeyRow>({
        { .key = ProgramKey,
          .words = { .type = "string",
                     .fallback = "required",
                     .does = "The module (`.wasm`, `.wat`) or component to debug.",
                     .example = R"("shop.wasm")" } },
        { .key = "stopOnEntry",
          .words = { .type = "true or false",
                     .fallback = "`false`",
                     .does =
                         "Stops at the first instruction. To stop in `main`, set a breakpoint on it instead.",
                     .example = "true" } },
        { .key = "noDebug",
          .words = { .type = "true or false",
                     .fallback = "`false`",
                     .does = "Runs the program without stopping it anywhere.",
                     .example = "true" } },
        { .key = "builtInFormatters",
          .words = { .type = "true or false",
                     .fallback = "`true`",
                     .does = "Whether the built-in rules for the types of the C++ library and of Rust's are "
                             "used.",
                     .example = "false" } },
    });

    /// What an option of `run` that a launch takes is in the documentation, where its row does not say it.
    struct OptionWordsRow
    {
        VerbOption option;     ///< The option.
        std::string_view type; ///< What the key's value is.
        std::string_view
            does; ///< What it means, in a launch's words: the option's help is the command line's.
        std::string_view example; ///< A value of it.
    };

    constexpr auto OptionWordsRows = std::to_array<OptionWordsRow>({
        { .option = VerbOption::Features,
          .type = "string",
          .does = "The proposals the program may use: `all` or `wasm3`.",
          .example = R"("wasm3")" },
        { .option = VerbOption::Invoke,
          .type = "string",
          .does = "The export of a core module to call.",
          .example = R"("add")" },
        { .option = VerbOption::Directory,
          .type = "array of strings or objects",
          .does = "Grants a component a directory, read and write. A string is HOST[::GUEST]; an object "
                  "has `host` and `guest`, and can say any path.",
          .example = R"(["data::/data", { "host": "out", "guest": "/out" }])" },
        { .option = VerbOption::ReadOnlyDirectory,
          .type = "array of strings or objects",
          .does = "As `dir`, but the component may only read.",
          .example = R"([{ "host": "assets", "guest": "/assets" }])" },
        { .option = VerbOption::Environment,
          .type = "object",
          .does = "A component's environment variables. A value of `null` passes the server's own value.",
          .example = R"({ "LANG": null, "MODE": "test" })" },
        { .option = VerbOption::WorkingDirectory,
          .type = "string",
          .does = "A component's initial working directory, by its guest path.",
          .example = R"("/data")" },
        { .option = VerbOption::WasiCallLog,
          .type = "string",
          .does = "A file that gets one line for each WASI function the component reached.",
          .example = R"("calls.log")" },
        { .option = VerbOption::AllowConnect,
          .type = "array of strings",
          .does = "Where a component may connect to: ADDRESS[/PREFIX]:PORT[-PORT], `*` for any. TCP, UDP and "
                  "HTTP.",
          .example = R"(["127.0.0.1:5432"])" },
        { .option = VerbOption::AllowBind,
          .type = "array of strings",
          .does = "Where a component may bind a socket: ADDRESS[/PREFIX]:PORT[-PORT].",
          .example = R"(["127.0.0.1:8080"])" },
        { .option = VerbOption::AllowListen,
          .type = "array of strings",
          .does = "Where a component may listen: ADDRESS[/PREFIX]:PORT[-PORT].",
          .example = R"(["127.0.0.1:8080"])" },
        { .option = VerbOption::AllowLookup,
          .type = "array of strings",
          .does = "The names a component may look up: NAME, *.SUFFIX or `*`.",
          .example = R"(["*.example.com"])" },
        { .option = VerbOption::InheritNetwork,
          .type = "true or false",
          .does = "Lets a component connect, bind, listen and look up anything that the server could.",
          .example = "true" },
        { .option = VerbOption::TlsTrust,
          .type = "string",
          .does = "What a component's TLS connections trust: `system`, or the certificates of a PEM file. "
                  "Never nothing.",
          .example = R"("system")" },
    });

    static_assert(std::ranges::all_of(RunOptions,
                                      [](VerbOption option) {
                                          return std::ranges::contains(OptionsNoLaunchTakes, option)
                                                 != std::ranges::contains(
                                                     OptionWordsRows, option, &OptionWordsRow::option);
                                      }),
                  "OptionWordsRows must hold a row for every option of `run` that a launch takes");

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

std::vector<LaunchKeyDescription> describeLaunchKeys()
{
    auto all = std::vector<LaunchKeyDescription> {};
    auto const add = [&](std::string_view key, KeyWords const& words) {
        all.push_back({ .key = std::string { key },
                        .type = words.type,
                        .fallback = std::string { words.fallback },
                        .does = words.does,
                        .example = words.example });
    };
    for (auto const& row: SessionKeyRows)
        add(row.key, row.words);
    for (auto const& row: LaunchKeyRows)
        add(row.key, row.words);
    for (auto const& row: OptionWordsRows)
    {
        auto const& option = rowOf(row.option);
        // A flag is off unless the launch says true.
        auto fallback = std::string { option.kind == OptionKind::Flag ? "`false`" : "none" };
        if (!option.defaultValue.empty())
            fallback = std::format("`{}`", option.defaultValue);
        add(launchKeyOf(row.option),
            { .type = row.type, .fallback = fallback, .does = row.does, .example = row.example });
    }
    return all;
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
            // uncovered-begin(non-utf8-path)
            return std::unexpected { std::format("`{}` is no path: {}", DirectoryKey, *text) };
        // uncovered-end(non-utf8-path)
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
    auto const guest = guestArgumentsOf(plan.command, plan.command.input);
    plan.grants.arguments.insert(plan.grants.arguments.begin(), guest.begin(), guest.end());
    plan.grants.initialWorkingDirectory = plan.command.option(VerbOption::WorkingDirectory);
    return plan;
}

} // namespace isoline::cli
