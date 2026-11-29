// SPDX-License-Identifier: Apache-2.0
//
// isoline_inspect: what the compiler generates for a module, for a person to read, until the isoline CLI's
// `compile --dump` verb takes it over (P5 Task 18b, step 4): it compiles a module (binary, or text when its
// name ends in .wat) for this host's target, its CPU's features and Production mode, and prints one of the
// dumps compiler/CodeDump.hpp's DumpFormats name, of every region or of one function. Its options are rows
// of InspectOptions, which the usage text is made from. Exits 0 on success, 1 when the module does not load
// or compile, 2 on a command-line error.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <fstream>
#include <iterator>
#include <memory_resource>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/compiler/CodeDump.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace
{

/// A dump's lines, straight to standard output: the dump is never held whole.
class StandardOutputSink final: public isoline::compiler::IDumpSink
{
  public:
    [[nodiscard]] std::expected<void, isoline::compiler::DumpError> write(std::string_view line) override
    {
        if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size())
            return std::unexpected { isoline::compiler::DumpError::SinkRefused };
        return {};
    }
};

/// An option of the command line.
enum class InspectOption : uint8_t
{
    Dump,     ///< `--dump=FORMAT`: the dump to print.
    Function, ///< `--function=NAME|INDEX`: print one function's.
};

/// One option: its spelling and its line of the usage text.
struct InspectOptionRow
{
    InspectOption option;         ///< The option, at its enumerator's index.
    std::string_view name;        ///< Its spelling after `--`.
    std::string_view placeholder; ///< What its value is called.
    std::string_view help;        ///< Its line in the usage text.
};

/// Every option. Adding one is adding a row.
constexpr auto InspectOptions = std::to_array<InspectOptionRow>({
    { .option = InspectOption::Dump,
      .name = "dump",
      .placeholder = "FORMAT",
      .help = "The dump to print (below); map by default." },
    { .option = InspectOption::Function,
      .name = "function",
      .placeholder = "NAME|INDEX",
      .help = "Print one function's: by its name-section name, func[N], or its function index." },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: InspectOptions)
            if (static_cast<std::size_t>(row.option) != index++)
                return false;
        return index == static_cast<std::size_t>(InspectOption::Function) + 1;
    }(),
    "InspectOptions must hold one row per InspectOption, at the index of its enumerator");

/// The command line, parsed: the module and each option's value, by index.
struct Arguments
{
    std::string input;
    std::array<std::optional<std::string>, InspectOptions.size()> options {};

    [[nodiscard]] std::optional<std::string> const& option(InspectOption option) const
    {
        return options[static_cast<std::size_t>(option)];
    }
};

/// The usage text, from InspectOptions and DumpFormats.
[[nodiscard]] std::string usage()
{
    auto text = std::string { "usage: isoline_inspect <module.wasm|module.wat> [options]\n\noptions:\n" };
    for (auto const& row: InspectOptions)
        std::format_to(
            std::back_inserter(text), "  --{}={}\n      {}\n", row.name, row.placeholder, row.help);
    text += "\ndumps:\n";
    for (auto const& row: isoline::compiler::DumpFormats)
        std::format_to(std::back_inserter(text), "  {:<6}{}\n", row.name, row.help);
    return text;
}

/// @p arguments parsed; or the error to report.
[[nodiscard]] std::expected<Arguments, std::string> parse(std::span<char const* const> arguments)
{
    auto parsed = Arguments {};
    for (auto const argument: arguments)
    {
        auto const text = std::string_view { argument };
        if (!text.starts_with("--"))
        {
            if (!parsed.input.empty())
                return std::unexpected { std::format("more than one module: {}", text) };
            parsed.input = text;
            continue;
        }
        auto const equals = text.find('=');
        auto const name =
            text.substr(2, equals == std::string_view::npos ? std::string_view::npos : equals - 2);
        auto const row = std::ranges::find(InspectOptions, name, &InspectOptionRow::name);
        if (row == InspectOptions.end() || equals == std::string_view::npos)
            return std::unexpected { std::format("unknown option, or one without its =value: {}", text) };
        parsed.options[static_cast<std::size_t>(row->option)] = std::string { text.substr(equals + 1) };
    }
    if (parsed.input.empty())
        return std::unexpected { std::string { "no module given" } };
    return parsed;
}

/// The bytes of the module in @p path: compiled from text when it ends in .wat.
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> moduleBytesOf(std::string const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::unexpected { std::format("{}: cannot be read", path) };
    auto const contents =
        std::string { std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {} };
    if (!path.ends_with(".wat"))
    {
        auto const bytes = std::as_bytes(std::span { contents });
        return std::vector<std::byte> { bytes.begin(), bytes.end() };
    }
    auto bytes = isoline::text::compileText(contents, isoline::text::TextLimits {});
    if (!bytes)
        return std::unexpected { std::format("{}: not a module's text", path) };
    return std::move(*bytes);
}

/// Compiles the module, then prints the dump @p arguments ask for.
[[nodiscard]] int inspect(Arguments const& arguments)
{
    auto const format =
        isoline::compiler::dumpFormatNamed(arguments.option(InspectOption::Dump).value_or("map"));
    if (!format)
    {
        std::print(stderr,
                   "isoline_inspect: no such dump: {}\n\n{}",
                   *arguments.option(InspectOption::Dump),
                   usage());
        return 2;
    }
    auto const bytes = moduleBytesOf(arguments.input);
    if (!bytes)
    {
        std::println(stderr, "isoline_inspect: {}", bytes.error());
        return 1;
    }
    auto const module = isoline::validate::ValidatedModule::load(
        *bytes, isoline::FeatureSet::all(), isoline::binary::DecodeLimits {});
    if (!module || !isoline::HostArchitecture)
    {
        std::println(stderr, "isoline_inspect: {}: does not load on this host", arguments.input);
        return 1;
    }
    auto const description = isoline::compiler::machine::TargetDescription {
        .architecture = *isoline::HostArchitecture,
        .abi = isoline::HostOperatingSystemAbi,
        .features = isoline::execution::HostCpuFeatureProbe {}.features()
    };
    auto const target = isoline::compiler::machine::createTarget(description);
    if (!target)
    {
        std::println(stderr, "isoline_inspect: no compiled backend for this host");
        return 1;
    }
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const compiled =
        isoline::compiler::Compiler { isoline::compiler::CompileConfig {
                                          description, isoline::runtime::ExecutionMode::Production },
                                      **target,
                                      arena,
                                      cancellation }
            .compile(**module);
    if (!compiled)
    {
        std::println(stderr,
                     "isoline_inspect: {}: the compiler refused it: {}",
                     arguments.input,
                     isoline::compiler::describe(compiled.error()));
        return 1;
    }
    auto const map =
        isoline::compiler::codeMapOf(*compiled, isoline::compiler::functionNamesOf((*module)->module()));
    auto selection = std::span<isoline::compiler::CodeRegion const> { map };
    if (auto const& function = arguments.option(InspectOption::Function))
    {
        auto const found = isoline::compiler::findFunction(map, *function);
        if (!found)
        {
            std::println(stderr, "isoline_inspect: {}: no compiled function {}", arguments.input, *function);
            return 2;
        }
        selection = selection.subspan(*found, 1);
    }
    auto sink = StandardOutputSink {};
    if (auto const dumped = isoline::compiler::dump(
            *format,
            isoline::compiler::DumpInput { .code = *compiled, .map = map, .selection = selection },
            sink);
        !dumped)
    {
        std::println(stderr, "isoline_inspect: {}", isoline::compiler::describe(dumped.error()));
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = parse(std::span { argv, static_cast<std::size_t>(argc) }.subspan(1));
    if (!arguments)
    {
        std::print(stderr, "isoline_inspect: {}\n\n{}", arguments.error(), usage());
        return 2;
    }
    return inspect(*arguments);
}
