// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>

#include <isoline/binary/Module.hpp>
#include <isoline/text/TextLimits.hpp>

// The text format's writer, the inverse of ModuleReader: binary::Module → `.wat`. It prints the flat
// form, one instruction per line, so that neither writing nor reading the result back has a depth
// limit; compileText of what it writes encodes to the module it was given, canonically
// (binary::canonicalize), names and annotations included where they can be re-synthesized.
namespace isoline::text
{

/// How a ModuleWriter writes a module's name section.
enum class NameSectionForm : uint8_t
{
    /// As identifiers and `@name` annotations wherever reading them back re-synthesizes the section.
    Identifiers,
    /// Always as its raw `(@custom "name" …)`: P11 nests core modules in component text, where an
    /// identifier on `(core module …)` would name the module in the component's name section too.
    Custom,
};

/// How a ModuleWriter lays out its text, and the most text it may produce.
struct WriterOptions
{
    /// The spaces of one indentation level.
    uint32_t indentWidth = 2;

    /// The deepest indentation level printed: a line nested deeper is indented as deep as this, so that
    /// a module of deeply nested blocks costs at most indentWidth × maxIndentLevel bytes of indentation
    /// per line, not bytes quadratic in its nesting.
    uint32_t maxIndentLevel = 32;

    /// The most text a module may be written as, in bytes. Text is linear in the module but where the
    /// text format has no shorthand for what a few bytes of binary say, each a few bytes of binary asking
    /// for far more text:
    /// - a compact import group's module name, which every import of the group repeats (as long as the
    ///   name per one-byte item);
    /// - a run of locals, which declares each local by its type (about four bytes per local, up to
    ///   DecodeLimits::maxLocals of them per run of two bytes);
    /// - a named parameter, which forces the whole signature inline beside `(type N)`, as only an inline
    ///   parameter can carry a name (every parameter of the type, per function or import or tag);
    /// - deep nesting, each line indented up to indentWidth × maxIndentLevel (about 47 bytes of text per
    ///   byte of `block` and `end` with the defaults).
    /// The writer refuses a module as its text reaches this limit. 1 GiB: the reader accepts no larger
    /// source (TextLimits::maxSourceBytes).
    std::size_t maxTextBytes = TextLimits {}.maxSourceBytes;
    /// How the name section is written.
    NameSectionForm nameSection = NameSectionForm::Identifiers;
};

/// Why a ModuleWriter refused to write a module.
enum class WriteError : uint8_t
{
    TextTooLarge,        ///< Its text would exceed WriterOptions::maxTextBytes.
    PageSizeNotWritable, ///< A memory's page size is 2^32 or more, which the text format cannot say.
};

/// The last WriteError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastWriteError = WriteError::PageSizeNotWritable;

namespace testing
{
    struct InstructionPrinterAccess;
} // namespace testing

/// Why an instruction has no text.
enum class InstructionTextError : uint8_t
{
    NoSuchFunction,    ///< The module has no function of the index.
    ImportedFunction,  ///< The function is imported, so it has no instructions.
    NoSuchInstruction, ///< The function's body has fewer instructions.
    TextTooLarge,      ///< The text would exceed WriterOptions::maxTextBytes.
};

/// Writes single instructions of one module, each as ModuleWriter writes its line: the mnemonic, a block's
/// label where the name section gives one and the writer prints it, and the immediates; no indentation, no
/// line break, no branch hint annotation. A body's final end, which the writer writes as the function's
/// `)`, reads `end`.
///
/// What the writer decides for a whole module, whether the name section is written as identifiers, is
/// decided once, at construction, in time linear in the module; each instruction then costs what its own
/// text does. Immutable, so any thread may use it.
class InstructionPrinter
{
  public:
    /// A printer of @p module's instructions.
    /// @param module The module: any one binary::decodeModule produced, valid or not. It must outlive the
    ///               printer.
    /// @param options Of these, nameSection says how the writer would write the name section, and
    ///                maxTextBytes is the most text of one instruction.
    InstructionPrinter(binary::Module const& module, WriterOptions options);
    /// A temporary would be gone before the first textOf().
    InstructionPrinter(binary::Module const&& module, WriterOptions options) = delete;
    ~InstructionPrinter();
    InstructionPrinter(InstructionPrinter&&) noexcept;
    InstructionPrinter& operator=(InstructionPrinter&&) noexcept;
    InstructionPrinter(InstructionPrinter const&) = delete;
    InstructionPrinter& operator=(InstructionPrinter const&) = delete;

    /// The text of one instruction.
    /// @param function The function's index, the imported functions first.
    /// @param instruction The instruction, counted from 0 in the order of the function's body.
    /// @return Its text, or why there is none.
    [[nodiscard]] std::expected<std::string, InstructionTextError> textOf(uint32_t function,
                                                                          uint32_t instruction) const;

  private:
    /// Reads how much textOf() writes before it gives up.
    friend struct testing::InstructionPrinterAccess;

    struct Prepared; ///< The module, and what was decided about its names.

    /// textOf(), which also counts into @p pieces the pieces of text it offered to the output, those
    /// the limit refused included.
    [[nodiscard]] std::expected<std::string, InstructionTextError> textOf(uint32_t function,
                                                                          uint32_t instruction,
                                                                          std::size_t& pieces) const;

    std::unique_ptr<Prepared const> _prepared; ///< What textOf() reads.
};

/// The text of one instruction, as InstructionPrinter gives it. It prepares the whole module each time: one
/// who asks for several instructions of one module keeps an InstructionPrinter.
/// @param module The module.
/// @param function The function's index, the imported functions first.
/// @param instruction The instruction, counted from 0 in the order of the function's body.
/// @return Its text, or why there is none.
[[nodiscard]] std::expected<std::string, InstructionTextError> instructionText(binary::Module const& module,
                                                                               uint32_t function,
                                                                               uint32_t instruction);

/// Writes core modules in the text format.
///
/// The text is the flat form: one field per line, one instruction per line, `block`/`end` indented.
/// Every immediate is spelled by its ImmediateKind; every index, branch target included, is printed
/// numerically, so that no name can be shadowed or name nothing; every type use is an explicit
/// `(type N)`, so that reading it back never re-derives an implicit type. Floats are exact hex floats
/// (`0x1.8p+1`), NaNs `nan:0x…` with their payload, and `v128.const` four `i32x4` lanes in hex. Locals
/// are printed as their runs, imports one field each, and a data count section not at all, as reading
/// the text back derives it.
///
/// The name and branch hint sections are printed as identifiers and annotations only where reading the
/// text back re-synthesizes the identical section at the identical place: the section decodes, every
/// entry names an entity the module has, and its place is the one binary::SynthesizedSections gives
/// it. A name that is no identifier is written `$"…"`, and one an identifier cannot hold (the empty
/// name, a later duplicate in one scope) `(@name "…")`. Every other custom section, and those two when
/// they cannot be re-synthesized, is written `(@custom "name" (after X) "…")`.
///
/// Writing is one pass over the module, without recursion, linear in the module and its text.
class ModuleWriter
{
  public:
    /// A writer of the given layout and output limit.
    /// @param options How to lay out the text, and the most it may be.
    explicit ModuleWriter(WriterOptions options) noexcept: _options { options } {}

    /// Writes a module: any one binary::decodeModule produced, valid or not.
    /// @param module The module.
    /// @return Its text, a `(module …)` form, or the WriteError that refuses it.
    [[nodiscard]] std::expected<std::string, WriteError> write(binary::Module const& module) const;

    /// Writes a module as write(module) does, its form starting at @p indentLevel: P11 nests core
    /// modules in components.
    /// @param module The module.
    /// @param indentLevel The indentation level of the `(module` line; its fields are one deeper.
    /// @return Its text, or the WriteError that refuses it.
    [[nodiscard]] std::expected<std::string, WriteError> write(binary::Module const& module,
                                                               uint32_t indentLevel) const;

  private:
    WriterOptions _options; ///< The layout and the output limit.
};

} // namespace isoline::text
