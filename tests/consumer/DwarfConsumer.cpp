// SPDX-License-Identifier: Apache-2.0
//
// The installed DWARF reader, isoline::dwarf, used through its headers (mode include-dwarf of
// ConsumerModes.cmake): the consumer asks find_package() for component dwarf alone, which needs no other of
// Isoline's. Opens the debug information of one unit and reads its root. Exits 0 if and only if each step
// gave what it should; otherwise it names the check that failed.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>

#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/DebugInfo.hpp>
#include <isoline/dwarf/Sections.hpp>

namespace
{

/// Reports the failed @p check on stderr.
/// @param check The check, as the source spells it.
/// @return The exit status of a failed run.
int fail(char const* check)
{
    std::fputs("dwarf-consumer: check failed: ", stderr);
    std::fputs(check, stderr);
    std::fputs("\n", stderr);
    return 1;
}

} // namespace

int main()
{
    // Number 1: a unit without children, whose name is a string in the entry.
    constexpr auto Abbreviations = std::to_array<uint8_t>({ 1, 0x11, 0, 0x03, 0x08, 0, 0, 0 });
    // A unit of version 4 with 4-byte addresses.
    constexpr auto Info = std::to_array<uint8_t>({ 12, 0, 0, 0, 4, 0, 0, 0, 0, 0, 4, 1, 'a', '.', 'c', 0 });
    auto sections = isoline::dwarf::Sections {};
    sections[isoline::dwarf::SectionId::Abbrev] = std::as_bytes(std::span { Abbreviations });
    sections[isoline::dwarf::SectionId::Info] = std::as_bytes(std::span { Info });

    auto const info = isoline::dwarf::DebugInfo::of(sections);
    if (!info.has_value())
        return fail("DebugInfo::of(sections).has_value()");
    if (info->units().size() != 1)
        return fail("info->units().size() == 1");
    auto const root = info->units().front().root();
    if (!root.has_value() || root->tag() != isoline::dwarf::Tag::CompileUnit)
        return fail("root->tag() == Tag::CompileUnit");
    auto const name = root->attribute(isoline::dwarf::At::Name);
    if (!name.has_value() || !name->has_value() || (*name)->asString() != "a.c")
        return fail(R"((*name)->asString() == "a.c")");
    return 0;
}
