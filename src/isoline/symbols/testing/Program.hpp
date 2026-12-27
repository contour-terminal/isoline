// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/dwarf/Constants.hpp>
#include <isoline/dwarf/Entry.hpp>
#include <isoline/dwarf/testing/SectionBuilder.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

namespace isoline::symbols::testing
{

/// Bytes of a function's body, from the first up to the second.
struct Part
{
    uint32_t function = 0;
    uint32_t begin = 0;
    uint32_t end = 0;
};

/// A made-up module whose functions have names, and calls inlined in them.
///
/// Entries that something is in (scope(), code(), inlined()) stay open until end().
class Program: public MadeUp
{
  public:
    /// The file and line of a call.
    struct Call
    {
        uint32_t file = 0;
        uint32_t line = 0;
    };

    explicit Program(std::vector<std::vector<uint8_t>> const& bodies):
        MadeUp { bodies }, _functions { static_cast<uint32_t>(bodies.size()) }
    {
        using dwarf::At;
        using dwarf::Form;
        using dwarf::HasChildren;
        using dwarf::Tag;
        auto const name = dwarf::testing::Specification { .name = At::Name, .form = Form::String };
        auto const low = dwarf::testing::Specification { .name = At::LowPc, .form = Form::Addr };
        auto const high = dwarf::testing::Specification { .name = At::HighPc, .form = Form::Data4 };
        auto const origin =
            dwarf::testing::Specification { .name = At::AbstractOrigin, .form = Form::RefAddr };
        auto& builder = this->builder();
        builder.abbreviation(Namespace, Tag::Namespace, HasChildren::Yes, { name });
        builder.abbreviation(InlineNamespace,
                             Tag::Namespace,
                             HasChildren::Yes,
                             { name, { .name = At::ExportSymbols, .form = Form::FlagPresent } });
        builder.abbreviation(NamelessNamespace, Tag::Namespace, HasChildren::Yes);
        builder.abbreviation(Class, Tag::ClassType, HasChildren::Yes, { name });
        builder.abbreviation(NamelessClass, Tag::ClassType, HasChildren::Yes);
        builder.abbreviation(Declared, Tag::Subprogram, HasChildren::Yes, { name });
        builder.abbreviation(Named, Tag::Subprogram, HasChildren::Yes, { name, low, high });
        builder.abbreviation(Linked,
                             Tag::Subprogram,
                             HasChildren::Yes,
                             { { .name = At::LinkageName, .form = Form::String }, low, high });
        builder.abbreviation(Copied, Tag::Subprogram, HasChildren::Yes, { origin, low, high });
        builder.abbreviation(Inlined,
                             Tag::InlinedSubroutine,
                             HasChildren::Yes,
                             { origin,
                               low,
                               high,
                               { .name = At::CallFile, .form = Form::Data1 },
                               { .name = At::CallLine, .form = Form::Data4 },
                               { .name = At::CallColumn, .form = Form::Data1 } });
        builder.abbreviation(InlinedInParts,
                             Tag::InlinedSubroutine,
                             HasChildren::Yes,
                             { origin,
                               { .name = At::Ranges, .form = Form::SecOffset },
                               { .name = At::CallFile, .form = Form::Data1 },
                               { .name = At::CallLine, .form = Form::Data4 },
                               { .name = At::CallColumn, .form = Form::Data1 } });
        builder.abbreviation(Block, Tag::LexicalBlock, HasChildren::Yes);
        builder.abbreviation(Root,
                             Tag::CompileUnit,
                             HasChildren::Yes,
                             { { .name = At::StmtList, .form = Form::SecOffset },
                               { .name = At::CompDir, .form = Form::String },
                               low,
                               high });
    }

    /// Adds a unit with a line table of the files, number 1 first, that names the code of the module.
    void source(std::initializer_list<std::string_view> files, LineProgram const& program)
    {
        sourceWithTable(lineTable(builder(), files, program));
    }

    /// Adds a unit with the line table at @p table that names the code of the module.
    void sourceWithTable(uint32_t table)
    {
        auto const last = _functions - 1;
        openUnit(Root,
                 addTo(dwarf::testing::Bytes {}.u32(table).string("/work"),
                       { .function = 0,
                         .begin = 0,
                         .end = static_cast<uint32_t>(at(last, whole(last).end) - at(0, 0)) }));
    }

    /// Kinds of scopes, by their abbreviations.
    enum ScopeKind : uint8_t
    {
        Namespace = 10,
        InlineNamespace,
        NamelessNamespace,
        Class,
        NamelessClass,
        Block,
    };

    /// Begins a scope; @p name is that of the kinds that have one.
    /// @return Its place.
    uint32_t scope(ScopeKind kind, std::string_view name = {})
    {
        auto const isNamed = kind == Namespace || kind == InlineNamespace || kind == Class;
        return builder().entry(kind,
                               isNamed ? dwarf::testing::Bytes {}.string(name) : dwarf::testing::Bytes {});
    }

    /// Adds a function without code: a declaration, or what copies of it have in common.
    /// @return Its place.
    uint32_t declared(std::string_view name)
    {
        auto const place = builder().entry(Declared, dwarf::testing::Bytes {}.string(name));
        end();
        return place;
    }

    /// Begins a function.
    /// @return Its place.
    uint32_t code(std::string_view name, Part const& part)
    {
        return builder().entry(Named, addTo(dwarf::testing::Bytes {}.string(name), part));
    }

    /// Begins a function that has the linker's name alone.
    uint32_t linked(std::string_view name, Part const& part)
    {
        return builder().entry(Linked, addTo(dwarf::testing::Bytes {}.string(name), part));
    }

    /// Begins a function whose name another entry has.
    uint32_t code(uint32_t origin, Part const& part)
    {
        return builder().entry(Copied, addTo(dwarf::testing::Bytes {}.u32(origin), part));
    }

    /// Begins an inlined copy of a function.
    /// @return Its place.
    uint32_t inlined(uint32_t origin, Part const& part, Call const& call)
    {
        return builder().entry(
            Inlined, addTo(dwarf::testing::Bytes {}.u32(origin), part).u8(call.file).u32(call.line).u8(7));
    }

    /// Begins an inlined copy whose code lies in several parts.
    /// @return Its place.
    uint32_t inlined(uint32_t origin, std::initializer_list<Part> parts, Call const& call)
    {
        // A base of 0 comes first: else they would count from where the unit begins.
        auto& lists = builder().section(dwarf::SectionId::Ranges);
        auto const offset = lists.size();
        lists.u32(0xffffffff).u32(0);
        for (auto const& part: parts)
            lists.u32(at(part.function, part.begin)).u32(at(part.function, part.end));
        lists.u32(0).u32(0);
        return builder().entry(
            InlinedInParts,
            dwarf::testing::Bytes {}.u32(origin).u32(offset).u8(call.file).u32(call.line).u8(7));
    }

    /// Ends what was begun last.
    void end() { builder().endChildren(); }

    /// A whole body.
    [[nodiscard]] Part whole(uint32_t function) const
    {
        auto const body = map().bodyOf(function).value();
        return { .function = function, .begin = 0, .end = body.end - body.begin };
    }

    /// An instruction.
    [[nodiscard]] debug::CodeLocation place(uint32_t function, uint32_t byte) const
    {
        return { .function = function, .offset = map().bodyOf(function).value().begin + byte };
    }

    /// Module offsets as bytes of a body.
    [[nodiscard]] std::vector<std::pair<uint32_t, uint32_t>> bytes(
        uint32_t function, std::vector<debug::OffsetRange> const& ranges) const
    {
        auto const begin = map().bodyOf(function).value().begin;
        auto result = std::vector<std::pair<uint32_t, uint32_t>> {};
        for (auto const& range: ranges)
            result.emplace_back(range.begin - begin, range.end - begin);
        return result;
    }

  private:
    enum FunctionKind : uint8_t
    {
        Declared = 20,
        Named,
        Linked,
        Copied,
        Inlined,
        InlinedInParts,
        Root,
    };

    [[nodiscard]] dwarf::testing::Bytes addTo(dwarf::testing::Bytes bytes, Part const& part) const
    {
        return bytes.u32(at(part.function, part.begin)).u32(part.end - part.begin);
    }

    uint32_t _functions; ///< How many the module has.
};

} // namespace isoline::symbols::testing
