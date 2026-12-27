// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/Debugger.hpp>

/// The source behind a module's code, for a debugger's client: files and lines, functions, the logical call
/// stack, and variables. ISymbolSource is the interface; DwarfSymbols reads all of it from DWARF.
namespace isoline::symbols
{

class IGuest;
class IStack;

/// Why a question about the source, or a change of a value, was refused.
///
/// The enumerators are the rows of SymbolErrorTable, in the same order; adding an error is adding an
/// enumerator here and a row there.
enum class SymbolErrorCode : uint8_t
{
    /// The module has no debug information.
    NoDebugInformation,
    /// The module names another file that has it: SymbolError::files holds that name, a path or a URL as the
    /// linker was given it. A client that has the file opens its sections itself.
    ExternalDebugInformation,
    /// No file of the debug information has that path.
    NoSuchFile,
    /// The path fits several files equally well: SymbolError::files lists them.
    AmbiguousFile,
    /// Neither the line nor any later one of the file has code that can be reached.
    NoCode,
    /// No function with code has that name.
    NoSuchFunction,
    /// The value cannot be changed: it is computed, a structure, or not available.
    NotWritable,
    /// The value's type does not hold what was to be written, or the text is no value of that type.
    OutOfRange,
    /// The debug information is damaged: SymbolError::detail says where.
    Damaged,
    /// The answer needs more memory than the source may keep.
    TooLarge,
};

/// The last SymbolErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSymbolErrorCode = SymbolErrorCode::TooLarge;

/// One row of SymbolErrorTable: an error and what to tell a person about it.
struct SymbolErrorRow
{
    SymbolErrorCode code;     ///< The error this row describes; equal to the row's index.
    std::string_view message; ///< What is wrong.
};

/// Every error, one row per SymbolErrorCode enumerator, in enumerator order.
inline constexpr auto SymbolErrorTable = std::to_array<SymbolErrorRow>({
    { .code = SymbolErrorCode::NoDebugInformation, .message = "the module has no debug information" },
    { .code = SymbolErrorCode::ExternalDebugInformation,
      .message = "the debug information is in another file" },
    { .code = SymbolErrorCode::NoSuchFile, .message = "the debug information has no such file" },
    { .code = SymbolErrorCode::AmbiguousFile, .message = "several files have such a path" },
    { .code = SymbolErrorCode::NoCode, .message = "there is no code at this line or below it" },
    { .code = SymbolErrorCode::NoSuchFunction, .message = "there is no such function" },
    { .code = SymbolErrorCode::NotWritable, .message = "the value cannot be changed" },
    { .code = SymbolErrorCode::OutOfRange, .message = "this is no value of the variable's type" },
    { .code = SymbolErrorCode::Damaged, .message = "the debug information is damaged" },
    { .code = SymbolErrorCode::TooLarge, .message = "the debug information is too large" },
});

// As many rows as enumerators, whose codes only rise: each row is at its enumerator's index.
static_assert(SymbolErrorTable.size() == static_cast<std::size_t>(std::to_underlying(LastSymbolErrorCode)) + 1
                  && std::ranges::adjacent_find(SymbolErrorTable,
                                                std::ranges::greater_equal {},
                                                &SymbolErrorRow::code)
                         == SymbolErrorTable.end(),
              "SymbolErrorTable must hold one row per SymbolErrorCode, at the index of its enumerator");

/// A refused question or change: why.
struct SymbolError
{
    SymbolErrorCode code = SymbolErrorCode::NoDebugInformation; ///< Why.

    /// For AmbiguousFile the files that fit, in the client's form, and for ExternalDebugInformation the file
    /// that has the debug information; else empty.
    std::vector<std::string> files {};

    /// What could not be read and where, for a person, in the words of the source; empty if there is nothing
    /// to say. It is the reason for Damaged, and for any other code a hint that the answer may be missing
    /// because of it.
    std::string detail {};

    /// Equal when all are.
    [[nodiscard]] bool operator==(SymbolError const&) const = default;
};

/// Describes a failure for a person.
/// @param error The failure.
/// @return Its message, with its files and its detail: "several files have such a path: a/x.c,
///         b/x.c".
[[nodiscard]] std::string describe(SymbolError const& error);

/// A place in the source.
struct SourcePosition
{
    std::string path;    ///< The file, in the client's form (ISymbolSource::files()).
    uint32_t line = 0;   ///< The line, from 1.
    uint32_t column = 0; ///< The column, from 1; 0 if it is not known, or if the whole line is meant.

    /// Equal when all are.
    [[nodiscard]] bool operator==(SourcePosition const&) const = default;
};

/// Brings a path into the one form in which paths are compared.
///
/// Separators become `/`, whichever of the two were used, as the compiler may have run on Windows and the
/// client not, or the reverse. `.` and empty parts go, `..` takes the part before it with it, and nothing
/// goes above the root. A drive letter becomes upper case; other letters stay as they are. The file system is
/// not asked, so links are not followed.
///
/// A byte that is part of no character becomes U+FFFD. So two files of a directory whose names differ in such
/// bytes alone are taken for one, and a breakpoint in it is one in both.
/// @param path The path, absolute or not.
/// @return Its form; empty for a path that names no file.
[[nodiscard]] std::string normalizedPath(std::string_view path);

/// How the files of a source fit a path that a client names. A path is often not the one of the debug
/// information, as the program was compiled elsewhere: then the file that shares most of its end is meant.
struct FileFit
{
    /// `sharedParts` of a file that has the path itself.
    static constexpr auto SamePath = std::numeric_limits<std::size_t>::max();

    /// The most files that are listed.
    static constexpr auto MostFiles = std::size_t { 100 };

    /// How many parts of the path the best files share with it, counted from the file's name backwards; 0
    /// where none shares even the name; nothing where the source cannot tell, as it does not know all its
    /// files: placesOf() may find one all the same.
    std::optional<std::size_t> sharedParts {};

    /// Those files, as the source names them and sorted, MostFiles at most: more than one is what placesOf()
    /// calls AmbiguousFile.
    std::vector<std::string> files {};

    /// Equal when both are.
    [[nodiscard]] bool operator==(FileFit const&) const = default;
};

/// Where one breakpoint goes.
struct BreakpointPlace
{
    debug::CodeLocation location {}; ///< The instruction to stop before.

    /// The line it is for, with its file, of column 0. For a function it is the line that the function, or
    /// the inlined copy of it, stands on there, which LogicalFrame::entry tells a client to look for; empty
    /// if the place has no line.
    SourcePosition position {};

    /// Equal when both are.
    [[nodiscard]] bool operator==(BreakpointPlace const&) const = default;
};

/// Where the breakpoints for a line or a function go. Each place is one the debugger can stop at
/// (debug::Debugger::setBreakpoint()), none is there twice, and they are in the order of the code.
///
/// One place may be that of two lines, or of a function and a line: a function's first line, moved behind
/// what sets its variables up, and its first statement. So a client counts its breakpoints at a place, and
/// removes the debugger's with the last of them; a stop there is a hit of each.
struct BreakpointPlaces
{
    /// The line really used, with its file, of column 0, for all places together. The line is the one asked
    /// for, or the next one if that has no code or none that can be reached. The file may be another than the
    /// client meant: a path that is not in the debug information is matched by its end. For a function it is
    /// the line at which its places stop; the line is 0 where they stop at several, and the path empty where
    /// these are in several files.
    SourcePosition position {};
    std::vector<BreakpointPlace> places {}; ///< The places, at least one.

    /// What could not be read, as SymbolError::detail: places may be missing, or be more than needed, because
    /// of it. Empty if nothing was lost.
    std::string detail {};

    /// Equal when all are.
    [[nodiscard]] bool operator==(BreakpointPlaces const&) const = default;
};

/// What a source needs to find a frame again. Only the source that made it reads it.
struct FrameToken
{
    uint64_t first = 0;  ///< The source's own.
    uint64_t second = 0; ///< The source's own.

    /// Equal when both are.
    [[nodiscard]] bool operator==(FrameToken const&) const = default;
};

/// What a source needs to find a scope again. Only the source that made it reads it.
struct ScopeToken
{
    uint64_t first = 0;  ///< The source's own.
    uint64_t second = 0; ///< The source's own.

    /// Equal when both are.
    [[nodiscard]] bool operator==(ScopeToken const&) const = default;
};

/// Whether a frame has begun to run.
enum class FrameEntry : uint8_t
{
    Inside, ///< It has, or it is not known.
    /// It is that of an inlined call whose first instruction is the next to run: seen from its caller, the
    /// guest stands on the line of the call. One whose call has no line is Inside from the start, as there
    /// is nothing to show in its caller. See LogicalFrame::entry for what a client does with it.
    AtEntry,
};

/// A frame as the source has it: a function, a call that the compiler inlined, or whatever an interpreter's
/// language calls a frame.
struct LogicalFrame
{
    std::string function {};                   ///< The function's name; empty if it is not known.
    std::optional<SourcePosition> position {}; ///< Where it stands; nothing for code without source.
    uint32_t physicalFrame = 0;                ///< The frame of the IStack its variables are read through.
    uint32_t inlineDepth = 0; ///< How many inlined calls deep it is in that frame; 0 for none.
    std::vector<debug::OffsetRange> ranges {}; ///< Its own code: of an inlined call, that of the copy.

    /// Whether the call has begun. The frames that are AtEntry are the innermost ones of the stack, if any.
    ///
    /// An inlined call has no instruction of its own that calls it, so a stop on its line is already in it.
    /// A client therefore hides the frames that are AtEntry, behind a step, a prologue, and whatever else
    /// stops the guest but a trap or a throw, which the instruction there makes: that call has begun.
    /// shownFrames() and StepDriver do what follows
    /// for it. The innermost frame it shows is then the caller, on the line of the call, and that is
    /// the frame it asks stepPlan() with. It shows hidden frames after all, from the outermost of them on,
    /// - at a breakpoint: down to the innermost one that stands on the breakpoint's line
    ///   (BreakpointPlace::position);
    /// - for a step in at a stop with hidden frames, which runs nothing: one more;
    /// - behind a step in that ran, but comes to the line it began at in the frame it began in
    ///   (isSameFrame()): one more.
    ///
    /// Where a step in would show a hidden frame that has no position, there is nothing to show yet: the
    /// client goes on with stepPlan() of that frame instead.
    FrameEntry entry = FrameEntry::Inside;
    /// What the source that gave the frame finds it again by. To another source of the same module it means
    /// nothing: a client that shows two of them, as WasmSymbols beside DwarfSymbols, asks each for its own
    /// stack, and takes the frames of the same physicalFrame.
    FrameToken token {};

    /// Equal when all are.
    [[nodiscard]] bool operator==(LogicalFrame const&) const = default;
};

/// Whether two stacks have the same innermost frame, as far as a client can tell: there are as many frames,
/// and the frame is of the same function or the same inlined copy of one. Tokens do not tell, as they change
/// with every instruction. A function that returned and was called again from the same depth looks the same.
/// @param left The frames shown at one stop, the innermost first, without the hidden ones.
/// @param right Those shown at another.
/// @return true if they have; two empty stacks have not.
[[nodiscard]] bool isSameFrame(std::span<LogicalFrame const> left, std::span<LogicalFrame const> right);

/// What the variables of a scope are: a hint for how a client shows it. A source names its scopes as it
/// likes.
enum class ScopeKind : uint8_t
{
    Arguments, ///< The function's arguments.
    Locals,    ///< Variables of the function or a block in it.
    Statics,   ///< Variables that live outside of frames; there may be many.
    Other,     ///< Anything else.
};

/// A group of variables of a frame.
struct Scope
{
    std::string name {};               ///< What to call it.
    ScopeKind kind = ScopeKind::Other; ///< What it is.
    ScopeToken token {};               ///< What the source finds it again by.

    /// Equal when all are.
    [[nodiscard]] bool operator==(Scope const&) const = default;
};

/// How to go on for a step in the source: the answer for debug::IDebugHandler::onStop().
using StepPlan = debug::Resume;

/// What has become of the physical frame that a step is in: the one it began in, or the one it came back to
/// since.
enum class SteppedFrame : uint8_t
{
    Stands, ///< It is on the stack yet: whatever the step comes to is that frame's own next code.
    /// It has just returned, or an exception unwound it: the stack is shallower. A step is told so once for
    /// each time it comes back.
    Ended,
};

/// Why a page of children ends where it does.
///
/// The enumerators are the rows of WalkEndTable, in the same order.
enum class WalkEnd : uint8_t
{
    Complete,      ///< The last child was reached.
    PageFull,      ///< There may be more: ask for the children behind these.
    SizeReached,   ///< The container goes on, but has as many children as it says it has.
    StepLimit,     ///< Finding the next child took too many steps.
    Cycle,         ///< The container leads back to a child given before.
    OutsideMemory, ///< The next child is outside of the memory.
    Damaged,       ///< What should lead to the next child, or back from it, does not.
    NotReadable,   ///< The guest does not give the values behind these.
};

/// The last WalkEnd enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastWalkEnd = WalkEnd::NotReadable;

/// One row of WalkEndTable: an end and what to tell a person about it.
struct WalkEndRow
{
    WalkEnd end;              ///< The end this row describes; equal to the row's index.
    std::string_view message; ///< What to show behind the last child; empty where nothing is wrong.
};

/// Every end, one row per WalkEnd enumerator, in enumerator order.
inline constexpr auto WalkEndTable = std::to_array<WalkEndRow>({
    { .end = WalkEnd::Complete, .message = "" },
    { .end = WalkEnd::PageFull, .message = "" },
    { .end = WalkEnd::SizeReached, .message = "there are more elements than the container's size says" },
    { .end = WalkEnd::StepLimit, .message = "stopped after too many steps" },
    { .end = WalkEnd::Cycle, .message = "the elements lead in a circle" },
    { .end = WalkEnd::OutsideMemory, .message = "the next element is outside of the memory" },
    { .end = WalkEnd::Damaged, .message = "the elements are not linked as they should be" },
    { .end = WalkEnd::NotReadable, .message = "the values cannot be read here" },
});

// As many rows as enumerators, whose ends only rise: each row is at its enumerator's index.
static_assert(WalkEndTable.size() == static_cast<std::size_t>(std::to_underlying(LastWalkEnd)) + 1
                  && std::ranges::adjacent_find(WalkEndTable, std::ranges::greater_equal {}, &WalkEndRow::end)
                         == WalkEndTable.end(),
              "WalkEndTable must hold one row per WalkEnd, at the index of its enumerator");

/// How many children a value has: 0 for none, nothing where only a walk over them can tell.
using ChildCount = std::optional<uint64_t>;

struct Children;
struct Lookup;
class Value;

/// Where a pointer leads to.
struct Address
{
    uint64_t value = 0; ///< The address, 0 for a null pointer.

    /// Equal when the addresses are.
    [[nodiscard]] bool operator==(Address const&) const = default;
};

/// The number a value is, of the type that its language gives it.
///
/// An integer, a character or an enumerator is of 8, 16, 32 or 64 bits, with a sign or without, as its type
/// is. A bit field of another width has 32 and a sign, as C makes an `int` of it, or 64.
using AnyNumber = std::variant<bool,
                               int8_t,
                               uint8_t,
                               int16_t,
                               uint16_t,
                               int32_t,
                               uint32_t,
                               int64_t,
                               uint64_t,
                               float,
                               double,
                               Address>;

/// What the type of a number says that AnyNumber does not, for one who computes with it.
enum class NumberRole : uint8_t
{
    Plain,      ///< Nothing. Of an Address: nothing tells what the pointer is to its language.
    Wide,       ///< An integer of more than 64 bits, which AnyNumber holds as it is small enough.
    RawPointer, ///< An address to its language: `*const T` and `*mut T` of Rust.
    Reference,  ///< It stands for what it leads to: `&T` and `&mut T` of Rust.
    Box,        ///< The same of what it owns: `Box<T>` of Rust.
    Held, ///< The pointer in an object that a formatter shows as one, such as a `shared_ptr` or an `Rc`. What
          ///< the object's own comparison compares nobody tells.
};

/// The language that code was written in, as far as its numbers behave by it.
enum class SourceLanguage : uint8_t
{
    Unknown,
    C, ///< C, C++ or Objective-C.
    Rust,
};

/// Whether a text is all there is.
enum class TextExtent : uint8_t
{
    Cut, ///< There is more, or nobody can tell whether there is.
    Whole,
};

/// A string of the guest.
struct QuotedString
{
    std::string text {}; ///< Its characters, escaped as Value::text() writes them, without quotes.
    TextExtent extent = TextExtent::Cut; ///< Whether these are all.

    /// Equal when both are.
    [[nodiscard]] bool operator==(QuotedString const&) const = default;
};

/// The most characters that Value::quoted() gives.
inline constexpr auto LongestQuoted = uint32_t { 65'536 };

/// Whether an answer about a name can be another than the one given.
enum class Certainty : uint8_t
{
    Uncertain, ///< It can: Lookup::detail says why.
    Certain,
};

/// How many values a walk over them looks at for a name: Value::child() and ISymbolSource::lookup(), where a
/// source has no better way.
inline constexpr auto MostSearchedForName = uint64_t { 10'000 };

/// How many values all walks for the names in one expression look at together. That is a tenth of a second's
/// work, which a breakpoint's condition may cost at every hit.
inline constexpr auto MostSearchedInExpression = uint64_t { 100'000 };

/// What the walks for the names of one question may take together. One expression asks for hundreds of names,
/// and each may be a walk over MostSearchedForName values.
class NameWalk
{
  public:
    /// Begins a question.
    /// @param most How many values all of its walks may look at.
    /// @param isGivenUp Whether nobody waits for the answer any more. It is asked now and then in a walk; one
    ///                  that is null is never true.
    explicit NameWalk(uint64_t most = MostSearchedForName, std::function<bool()> isGivenUp = {}):
        _most { most }, _left { most }, _isGivenUp { std::move(isGivenUp) }
    {
    }

    /// How many values may be looked at in all.
    [[nodiscard]] uint64_t most() const noexcept { return _most; }

    /// How many values may still be looked at.
    [[nodiscard]] uint64_t left() const noexcept { return _left; }

    /// Counts values that were looked at.
    /// @param count How many.
    void take(uint64_t count) noexcept { _left -= std::min(_left, count); }

    /// Whether to end without an answer. Once it is so it stays so.
    [[nodiscard]] bool isGivenUp()
    {
        _wasGivenUp = _wasGivenUp || (_isGivenUp != nullptr && _isGivenUp());
        return _wasGivenUp;
    }

  private:
    uint64_t _most;
    uint64_t _left;
    std::function<bool()> _isGivenUp;
    bool _wasGivenUp = false;
};

/// Where a value is, to tell whether the child that is at one number of one container now is the one that was
/// there before.
///
/// Equal places are not one variable in general. Two members of a union with one type have the same, as have
/// a bit field and an equal type laid over it, an array and its first row, a local of this number in another
/// frame, and an address in the memory of another module. For a value in several parts it is that of the
/// first.
struct ValuePlace
{
    /// What a value is kept in.
    enum class Space : uint8_t
    {
        Memory,  ///< The guest's memory.
        Local,   ///< A Wasm local of the frame.
        Global,  ///< A Wasm global.
        Operand, ///< An operand of the frame.
    };

    Space space = Space::Memory; ///< What it is kept in: for one in several parts, its first.
    uint64_t at = 0;             ///< The address or the number there.
    uint64_t bit = 0;            ///< Its first bit from there on.
    uint64_t type = 0;           ///< Which type it has: a number that means nothing but itself.

    /// Equal when all are.
    [[nodiscard]] bool operator==(ValuePlace const&) const noexcept = default;
};

/// What stands behind a Value: a source's own kind of value, or a formatter's view of one.
class IValue
{
  public:
    IValue() = default;
    IValue(IValue const&) = delete;
    IValue& operator=(IValue const&) = delete;
    IValue(IValue&&) = delete;
    IValue& operator=(IValue&&) = delete;
    virtual ~IValue() = default;

    /// Value::name().
    [[nodiscard]] virtual std::string name() const = 0;
    /// Value::typeName().
    [[nodiscard]] virtual std::string typeName() const = 0;
    /// Value::text().
    [[nodiscard]] virtual std::string text() = 0;
    /// Value::childCount().
    [[nodiscard]] virtual ChildCount childCount() = 0;
    /// Value::children().
    [[nodiscard]] virtual Children children(uint64_t first, uint32_t count) = 0;
    /// Value::write().
    [[nodiscard]] virtual std::expected<void, SymbolError> write(std::string_view text) = 0;
    /// Value::raw(): nothing where no formatter is at work.
    [[nodiscard]] virtual std::optional<Value> raw() = 0;
    /// Value::explanation().
    [[nodiscard]] virtual std::string explanation() { return {}; }

    // A source need not have the functions below: the defaults know no more than those above.

    /// Value::number(): nothing.
    [[nodiscard]] virtual std::optional<AnyNumber> number() { return std::nullopt; }
    /// Value::numberRole(): Plain.
    [[nodiscard]] virtual NumberRole numberRole() { return NumberRole::Plain; }
    /// Value::quoted(): nothing.
    [[nodiscard]] virtual std::optional<QuotedString> quoted(uint32_t longest);
    /// Value::child(): a walk over the children, by their names.
    /// @param walk What the walk may take.
    [[nodiscard]] virtual Lookup child(std::string_view name, NameWalk& walk);
    /// The same as a question of its own.
    [[nodiscard]] Lookup child(std::string_view name);
    /// Value::element(): nothing.
    [[nodiscard]] virtual std::optional<Value> elementAt(int64_t index);
    /// Value::place(): nothing.
    [[nodiscard]] virtual std::optional<ValuePlace> place() { return std::nullopt; }
    /// Value::address(): nothing.
    [[nodiscard]] virtual std::optional<uint64_t> address() { return std::nullopt; }
};

/// A variable, or a part of one: a name, a type, a text, and children.
///
/// It reads the guest through the IGuest it came from, and is used no longer than that: at the latest until
/// debug::IDebugHandler::onStop() returns. Copies are the same value.
///
/// It shows what was read when it was asked for, or when it was written through itself. After a write by
/// another way, such as through another value, and after a call of the guest, a client asks
/// ISymbolSource::variables() again: what a value given before shows then may be either.
///
/// It uses its source, too, for the names of types and functions. So the values of one source are used by one
/// thread at a time, even those of guests that are stopped at once in two threads.
///
/// Every text it gives is valid UTF-8. What cannot be read is no failure: the text says so.
class Value
{
  public:
    /// A value a source gives.
    /// @param value What stands behind it; not null.
    explicit Value(std::shared_ptr<IValue> value) noexcept: _value { std::move(value) } {}

    /// What the source calls it.
    /// @return The name of the variable or member, `[3]` for an element, or `*` for what a pointer leads to.
    [[nodiscard]] std::string name() const { return _value->name(); }

    /// Its type, as the source's language writes it.
    /// @return The type's name.
    [[nodiscard]] std::string typeName() const { return _value->typeName(); }

    /// The value for a person.
    /// @return The text, or why there is none: `not available`.
    [[nodiscard]] std::string text() const { return _value->text(); }

    /// How many children it has.
    /// @return Their count; nothing where only children() can tell.
    [[nodiscard]] ChildCount childCount() const { return _value->childCount(); }

    /// Some of its children. Reading them one page behind the other costs no walk from the start each time.
    /// @param first The first one, counted from 0.
    /// @param count How many at most. The source may give fewer, with WalkEnd::PageFull.
    /// @return The children and why they end; none past the last one.
    [[nodiscard]] Children children(uint64_t first, uint32_t count) const;

    /// Changes it in the guest, which reads the new value from then on. What it has read already stays as it
    /// was: compilers count some of the instructions that load a line's variables for the line before, so at
    /// a breakpoint the line itself may still go on with the old value.
    /// @param text The new value, as text() writes one: a number, `true`, `'x'`, an enumerator, `null`.
    /// @return Nothing; NotWritable, with the reason in SymbolError::detail, or OutOfRange, and nothing was
    ///         changed.
    [[nodiscard]] std::expected<void, SymbolError> write(std::string_view text) const
    {
        return _value->write(text);
    }

    /// The value as the language has it, where a formatter shows it as something else, such as a container by
    /// its elements. It is no child: a client shows it beside them.
    /// @return It; the value itself where no formatter is at work.
    [[nodiscard]] Value raw() const { return _value->raw().value_or(*this); }

    /// Whether this and another are the same value: copies of one, as raw() gives where no formatter is at
    /// work. Two that were read apart are not, though they show the same.
    /// @param other The other one.
    /// @return true if they are.
    [[nodiscard]] bool isSameAs(Value const& other) const noexcept { return _value == other._value; }

    /// Why it is shown the way it is, for a person. Of a value that is not available as an optimiser may have
    /// put another one in its place it says that, which concerns everybody who looks at it. Of any other it
    /// tells who writes a formatter which rule is for its type, and what became of each of the rule's
    /// variants.
    /// @return Some lines of text; empty where the source has nothing to say.
    [[nodiscard]] std::string explanation() const { return _value->explanation(); }

    /// The number it is, for one who computes with it instead of reading text().
    ///
    /// A character is its code, an enumerator its number, and a pointer an Address.
    /// @return It; nothing for a structure or an array, for what cannot be read (text() says why), and for a
    ///         number that none of these types holds.
    [[nodiscard]] std::optional<AnyNumber> number() const { return _value->number(); }

    /// What its type says of the number beyond number(). It is known where the number cannot be read, too.
    /// @return It; Plain where there is nothing to say, as for every pointer of C.
    [[nodiscard]] NumberRole numberRole() const { return _value->numberRole(); }

    /// The string it is: one of characters up to a zero that a pointer leads to, or what a formatter shows as
    /// a string. It is for one who compares it, as text() cuts a long one.
    /// @param longest How many characters are wanted, LongestQuoted at most.
    /// @return It, or its beginning; nothing for a value that is no string, or that cannot be read as one.
    [[nodiscard]] std::optional<QuotedString> quoted(uint32_t longest) const
    {
        return _value->quoted(std::min(longest, LongestQuoted));
    }

    /// The child of a name, however many there are before it: a member, `[3]` for an element, `[key]` with
    /// the text() of a key for what it leads to, and `*` for what a pointer leads to.
    ///
    /// Beyond children() it finds the members that a structure has from its bases and unnamed members, and of
    /// a value that a formatter shows as something else those that it hides, raw()'s.
    /// @param name The name.
    /// @return It, the first one if there are several; or none.
    [[nodiscard]] Lookup child(std::string_view name) const;

    /// The child of a name, as one of several that a question is about.
    /// @param name The name.
    /// @param walk What the walks of the question may take. Where that is spent before all children were
    ///             looked at, a child that was not found is Uncertain.
    /// @return As the other.
    [[nodiscard]] Lookup child(std::string_view name, NameWalk& walk) const;

    /// What lies beside what a pointer leads to, as if it led into an array: `p[index]`. For an array it is
    /// the element.
    /// @param index How many elements behind it, or before it for a negative one.
    /// @return It, named `[index]`; nothing for any other value, a null pointer, one to `void` or to a
    ///         function, and outside of an array's bounds. Whether anything is there its text() tells.
    [[nodiscard]] std::optional<Value> element(int64_t index) const;

    /// Where it is in the guest's memory.
    /// @return Its first byte, for a reference that of what it refers to; nothing for what is not in memory,
    ///         such as a variable in a local, and for a bit field.
    [[nodiscard]] std::optional<uint64_t> address() const { return _value->address(); }

    /// Where write() would write. A client that wrote elsewhere since it read this can tell by it whether
    /// what it finds under the same name and number is still the same variable.
    /// @return The place; nothing for what is kept nowhere, or where the source does not tell it.
    [[nodiscard]] std::optional<ValuePlace> place() const { return _value->place(); }

  private:
    std::shared_ptr<IValue> _value; ///< Never null.
};

/// A page of a value's children.
struct Children
{
    std::vector<Value> values {};    ///< The children, in their order.
    WalkEnd end = WalkEnd::Complete; ///< Why there are no more of them.
};

/// What was found for a name.
struct Lookup
{
    std::optional<Value> value {};            ///< The value; nothing if none was found.
    Certainty certainty = Certainty::Certain; ///< Whether it is this one, or none, for sure.
    std::string detail {}; ///< For a person: why it is Uncertain, or why a pointer has no `*`; else empty.
};

inline Children Value::children(uint64_t first, uint32_t count) const
{
    return _value->children(first, count);
}

/// The source behind one module, which a debugger's client asks. Every path it gives is in the client's form,
/// and every code location is one of the module's.
///
/// Frames, scopes, places and positions are plain data, good as long as the source lives. A Value is not (see
/// there). A source is used by one thread at a time.
///
/// Not covered are breakpoints and steps of an interpreted language: a line of a script is no code location.
/// It needs a place in the interpreter with a condition on its memory, and a step a decision at every stop. A
/// source for such a language gives its frames and variables here, and NoSuchFile for its lines.
class ISymbolSource
{
  public:
    ISymbolSource() = default;
    ISymbolSource(ISymbolSource const&) = delete;
    ISymbolSource& operator=(ISymbolSource const&) = delete;
    ISymbolSource(ISymbolSource&&) = delete;
    ISymbolSource& operator=(ISymbolSource&&) = delete;
    virtual ~ISymbolSource() = default;

    /// The source files, also those that turn out to have no code. What cannot be read is left out, without
    /// a word: an empty list may also mean that all of it is too large or damaged, which placesOf() tells.
    /// @return Their paths, sorted, each once.
    [[nodiscard]] virtual std::vector<std::string> files() = 0;

    /// Which file a path means, and how well it fits: placesOf() and linesWithCode() take that file. One who
    /// asks the sources of several modules takes those alone whose files fit best.
    /// @param path The path, as the client has it.
    /// @return The files that fit best; an error that placesOf() would answer with too, but neither
    /// NoSuchFile nor
    ///         AmbiguousFile. Unless overridden, they are looked for among files(), and where none of those
    ///         fits, it is not known: files() leaves out without a word what cannot be read.
    [[nodiscard]] virtual std::expected<FileFit, SymbolError> fitOf(std::string_view path);

    /// Where to stop for lines of a file. All lines of a file are best asked for together, as a client sets
    /// its breakpoints: the file is looked for in the debug information once for all.
    ///
    /// A breakpoint at these places misses no line that runs: whatever way a function takes over the line, it
    /// passes a place, before the line or as it gets there. And it stops as often as the line runs, where the
    /// compiler tells by the columns what is a copy of what: each copy of the line's code has a place, in
    /// each function that holds it, such as each instance of a template, in each copy of an inlined function,
    /// and in a loop that was unrolled, split or begun outside of itself.
    ///
    /// The head of a loop has one place, before the loop, where its parts have columns of their own; in
    /// optimised code they often have one column, and it stops at every turn. A line that is left and come
    /// back to within one of the source's passes may stop twice in it. Of several statements on a line the
    /// first is meant. No place is in the part of a function that sets its variables up: it is behind it
    /// instead.
    /// @param path The file, as the client has it.
    /// @param lines The lines, from 1, in any order.
    /// @return An answer for each line, in the order of @p lines: the places, and the line they are of, which
    ///         is the first one with code from there on. NoSuchFile, AmbiguousFile, NoCode or TooLarge.
    ///         NoDebugInformation from a source that has no files at all.
    [[nodiscard]] virtual std::vector<std::expected<BreakpointPlaces, SymbolError>> placesOf(
        std::string_view path, std::span<uint32_t const> lines) = 0;

    /// Where to stop for a function: behind the part of it that sets its variables up.
    /// @param name Its name, with or without what it is in (`length`, `Point::length`).
    /// @return A place in each function of that name; NoSuchFunction or TooLarge.
    [[nodiscard]] virtual std::expected<BreakpointPlaces, SymbolError> placesOfFunction(
        std::string_view name) = 0;

    /// The lines placesOf() takes as they are, for a client that offers them.
    /// @param path The file, as the client has it.
    /// @param firstLine The first line to look at.
    /// @param lastLine The last one.
    /// @return A position for each line with code, by line, of column 0; none if there are none. NoSuchFile,
    ///         AmbiguousFile or TooLarge, or NoCode if the debug information has no lines at all.
    ///         NoDebugInformation from a source that has no files at all.
    [[nodiscard]] virtual std::expected<std::vector<SourcePosition>, SymbolError> linesWithCode(
        std::string_view path, uint32_t firstLine, uint32_t lastLine) = 0;

    /// The source of a code location, for a client that shows code outside of the stack: a breakpoint set by
    /// its address, or a disassembly.
    /// @param where The location, not only of an instruction's first byte.
    /// @return The position; nothing for code without source.
    [[nodiscard]] virtual std::optional<SourcePosition> positionOf(debug::CodeLocation const& where) = 0;

    /// The source of many code locations, such as those of a listing. A source that has to walk its lines for
    /// each answer overrides this to walk them once.
    /// @param where The locations, in any order.
    /// @return For each what positionOf() gives, but where reading for all together takes too long, nothing
    /// for some.
    [[nodiscard]] virtual std::vector<std::optional<SourcePosition>> positionsOf(
        std::span<debug::CodeLocation const> where);

    /// The call stack as the source has it, in which a client hides the frames that are only about to begin
    /// (LogicalFrame::entry). A physical frame may stand for several, one for each call inlined
    /// where it stands; a source for an interpreted language makes them of the interpreter's data.
    ///
    /// It begins a stop: a source may bound what the questions at one stop read together
    /// (SymbolOptions::locationBudget), and begins to count anew here. So a client asks for the stack each
    /// time the guest stops, and again if it goes on asking for variables at one stop for long.
    /// @param physical The engine's frames.
    /// @return The frames, the innermost first. A physical frame without source, a host function's included,
    ///         is one without a position.
    [[nodiscard]] virtual std::vector<LogicalFrame> stack(IStack& physical) = 0;

    /// The part of a function that sets its variables up, if a place lies in it. For a client that stops at
    /// an address its user gave, which steps over the range before it shows variables; finishStep() has it
    /// for steps, and the places of lines and functions are behind it.
    /// @param where The place.
    /// @return The range; nothing for a place outside of any.
    [[nodiscard]] virtual std::optional<debug::OffsetRange> prologueAt(debug::CodeLocation const& where) = 0;

    /// How to step by a line.
    ///
    /// What a client does for a step, whose kind stays the one its user asked for, and what StepDriver does
    /// for it:
    /// 1. it answers its debugger with stepPlan() of the innermost frame it shows (LogicalFrame::entry);
    /// 2. at the next stop, if that is for the step's end (debug::StopReason::Step), it asks finishStep()
    ///    and tells it whether the stack is shallower than at 1, or than where the step last came back to
    ///    (SteppedFrame::Ended);
    /// 3. it answers with the plan it gets, and goes on with 2;
    /// 4. where there is none the step is done, and it shows the stop.
    ///
    /// It bounds the turns of 2 and 3 itself, or a guest that never comes to a line keeps its user waiting. A
    /// step that begins in code without source is of one instruction, or out, and done without 2 and 3 where
    /// it ends in such code, too.
    /// @param frame The innermost frame shown, which the step is seen from. One that does not stand at
    ///              @p where counts as the innermost one there.
    /// @param where Where the guest stands.
    /// @param kind StepIn, StepOver or StepOut.
    /// @return The answer for the debugger, whose kind may be another: leaving an inlined call is a StepOver
    ///         within its code. Without source it is a step of one instruction, or out.
    [[nodiscard]] virtual StepPlan stepPlan(LogicalFrame const& frame,
                                            debug::CodeLocation const& where,
                                            debug::ResumeKind kind) = 0;

    /// Whether a step that stopped is done: see stepPlan(). It is not where a person would be shown a place
    /// that is not being run: in the part of a function that sets its variables up, behind a call that
    /// returned to code of another line, for a step in, in a function without source, and in one that the
    /// compiler made to call another, such as that which adjusts `this` for a virtual function. Nor is a
    /// step over or out done that came back from the function it began in to a piece of another inlined
    /// call, which the optimiser put there: it goes on to the next statement of the code that made the call.
    ///
    /// A StepIn within exactly the body of the function at @p where (debug::CodeMap::bodyOf()), in one range,
    /// says that the function has nothing to show. StepDriver takes it for code without a source then: a step
    /// in that only came through such functions is not done where it is back on the line it began at, but
    /// goes on to the next. With any other range it is shown on that line once more.
    /// @param where Where the guest stopped.
    /// @param kind What the step is: StepIn, StepOver or StepOut.
    /// @param frame What became of the frame it was in.
    /// @return How to go on; nothing if the stop is one to show.
    [[nodiscard]] virtual std::optional<StepPlan> finishStep(debug::CodeLocation const& where,
                                                             debug::ResumeKind kind,
                                                             SteppedFrame frame) = 0;

    /// The groups of variables a frame has.
    /// @param frame The frame, as stack() gave it.
    /// @return The scopes, in the order to show them; none for a frame of which the source knows nothing. One
    ///         that has no position may have some, as a function that the compiler made has the program's
    ///         statics. One may turn out to be empty: what only the guest can tell, such as how many operands
    ///         there are, is seen when variables() is asked.
    [[nodiscard]] virtual std::vector<Scope> scopes(LogicalFrame const& frame) = 0;

    /// Some of the variables of a scope, page by page as Value::children(): a program may have thousands of
    /// statics.
    /// @param frame The frame, as stack() gave it.
    /// @param scope One of its scopes().
    /// @param guest What to read them through: IStack::guest() of LogicalFrame::physicalFrame.
    /// @param first The first one, counted from 0.
    /// @param count How many at most. The source may give fewer, with WalkEnd::PageFull.
    /// @return The variables, in the order of the source, and why they end; none past the last one.
    [[nodiscard]] virtual Children variables(
        LogicalFrame const& frame, Scope const& scope, IGuest& guest, uint64_t first, uint32_t count) = 0;

    /// What a name means where a frame stands, as the source's language finds it: the innermost variable of
    /// that name that is declared there, then what is outside of the function. It may be one that variables()
    /// does not list, such as an enumerator or a member of the object whose function it is.
    ///
    /// The default knows no language: it looks for the name in the frame's scopes, in their order, and finds
    /// nothing else.
    /// @param frame The frame, as stack() gave it.
    /// @param name The name, of a program's own way to write it: `count`, `geometry::origin`,
    /// `State::Running`.
    /// @param guest What to read it through, as for variables().
    /// @return The value, or none. It is Certain only if everything nearer was looked through and has
    /// nothing:
    ///         it is Uncertain where another one may be meant, and where one of that name may exist that was
    ///         not found. It cannot know of what the debug information does not tell. Of C++ clang leaves out
    ///         what `using enum E` and `using E::Off` bring, that a friend defined within a class sees the
    ///         class's statics, and the constants and enumerations that a source file does not use. Where a
    ///         variable further out has such a name, that one is given as Certain.
    /// @param walk What walks may take, as for Value::child().
    [[nodiscard]] virtual Lookup lookup(LogicalFrame const& frame,
                                        std::string_view name,
                                        IGuest& guest,
                                        NameWalk& walk);

    /// The same as a question of its own.
    [[nodiscard]] Lookup lookup(LogicalFrame const& frame, std::string_view name, IGuest& guest);

    /// The language of the function that a frame is in.
    /// @param frame The frame, as stack() gave it.
    /// @return It; Unknown for any that is not among SourceLanguage, and where the source cannot tell.
    [[nodiscard]] virtual SourceLanguage languageOf(LogicalFrame const& /*frame*/)
    {
        return SourceLanguage::Unknown;
    }

    /// How many bits an address of the module has: also those of C's `long` and Rust's `usize`.
    /// @return 32 or 64.
    [[nodiscard]] virtual uint32_t addressBits() const noexcept { return 32; }
};

} // namespace isoline::symbols
