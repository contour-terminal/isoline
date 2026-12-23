// SPDX-License-Identifier: Apache-2.0
//
// The installed symbol library, isoline::symbols, used through its headers (mode include-symbols of
// ConsumerModes.cmake): the consumer asks find_package() for component symbols alone, which brings core,
// dwarf and json. Finds a file by a path of another system. Exits 0 if and only if each step gave what it
// should; otherwise it names the check that failed.

#include <array>
#include <cstdio>

#include <isoline/symbols/SourceFiles.hpp>

namespace
{

/// Reports the failed @p check on stderr.
/// @param check The check, as the source spells it.
/// @return The exit status of a failed run.
int fail(char const* check)
{
    std::fputs("symbols-consumer: check failed: ", stderr);
    std::fputs(check, stderr);
    std::fputs("\n", stderr);
    return 1;
}

} // namespace

int main()
{
    auto const prefixes = std::to_array<isoline::symbols::PathPrefix>(
        { { .debugInformation = "/guest", .client = R"(C:\work)" } });
    auto files = isoline::symbols::SourceFiles { prefixes };
    files.add("/guest/src/a.c", { .table = 0, .number = 1 });
    auto const file = files.find(R"(c:\work\src\a.c)");
    if (!file.has_value())
        return fail("files.find(...).has_value()");
    if (file->path != R"(C:\work\src\a.c)")
        return fail(R"(file->path == "C:\work\src\a.c")");
    if (files.find("b.c").has_value())
        return fail(R"(!files.find("b.c").has_value())");
    return 0;
}
